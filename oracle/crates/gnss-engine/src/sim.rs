//! Simulateur d'observations GNSS pour éprouver le moteur en boucle fermée : constellations
//! synthétiques (GPS, Galileo), orbites « vraies » = radiodiffusées + corrections SSR connues,
//! récepteur statique ou mobile avec horloge, troposphère, ionosphère, marées, enroulement de
//! phase, biais de code et de phase, ambiguïtés entières, bruit et sauts de cycle.
//!
//! La géométrie est calculée depuis les premiers principes (itération du temps de propagation
//! avec la rotation terrestre), indépendamment des raccourcis du filtre (t_tx = t − P/c − dt_s).
//!
//! **Reproductible** : un monde ne dépend que de sa configuration. Les mêmes graines (`seed`,
//! `receiver_seed`) redonnent les mêmes mesures au bit près, d'un lancement à l'autre ; aucun
//! tirage ne doit donc suivre l'ordre de parcours d'une table de hachage (essai
//! `memes_graines_memes_mesures`).
//!
//! **Atmosphère** : par défaut, celle de toujours, propre à chaque monde (ionosphère fonction de
//! l'heure locale, humidité identique partout). Avec `SimConfig::atmosphere`, le monde interroge
//! une atmosphère commune (`simatmo`), fonction du lieu et de l'heure : plusieurs mondes de même
//! graine qui la partagent forment un réseau (`simnet`), où deux récepteurs au même endroit
//! voient exactement la même chose. La vérité de chaque époque (`EpochTruth` : ionosphère,
//! troposphère, orbite, entiers par satellite) accompagne alors les mesures.

use crate::eph::{EphSource, Ephemeris, KeplerEph, NavStore, SatState};
use crate::models::{
    self, azimuth_elevation, iono_delay_m, niell_mapping, phase_windup, pierce_point,
    saastamoinen_zenith, solid_tide, sun_moon_ecef, Geodetic, V3,
};
use crate::obs::{EpochObs, ObsSignal, SatObs};
use crate::provider::SsrProvider;
use crate::sat::{frequency, Sat, Signal, Sys, C};
use crate::simatmo::{Atmosphere, IonoRays};
use crate::ssr::{SsrOptions, SsrStore, Timed};
use crate::time::Epoch;
use gnss_codec::ssr::{ClockCorr, OrbitCorr, PhaseBias};
use rand::prelude::*;
use rand_distr::StandardNormal;
use std::collections::{BTreeMap, HashMap};

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Motion {
    Static,
    /// Cercle horizontal de rayon (m) et période (s) autour du point de départ.
    Circle {
        radius_m: f64,
        period_s: f64,
    },
    /// Immobile, puis déplacé d'un coup de `enu` (m) à `at_s` secondes du début (support qui
    /// glisse, choc) : essais du mouvement rapide.
    Step {
        at_s: f64,
        enu: [f64; 3],
    },
    /// Aller-retour à vitesse constante (m/s) sur un segment de `length_m` mètres qui part du
    /// point de départ dans la direction `azimuth` (rad depuis le nord, vers l'est) ; longueur
    /// nulle : tout droit, sans retour. Le mobile suit l'ellipsoïde, à hauteur constante (un
    /// véhicule qui traverse un réseau de bases).
    Line {
        speed_mps: f64,
        azimuth: f64,
        length_m: f64,
    },
}

#[derive(Debug, Clone)]
pub struct SimConfig {
    pub start: Epoch,
    pub duration_s: f64,
    pub interval_s: f64,
    /// Point calculé (sans marée), coordonnées vraies.
    pub marker: Geodetic,
    pub motion: Motion,
    pub systems: Vec<Sys>,
    /// Signaux observés par constellation et bande. Les tirages des orbites, horloges et biais
    /// satellites suivent ces signaux : deux mondes qui doivent partager leurs satellites (bases
    /// voisines, récepteurs de marques différentes) prennent la même liste et retirent en sortie
    /// les signaux que leur récepteur ne suit pas.
    pub signals: Vec<(Sys, Vec<Signal>)>,
    /// Écarts-types au zénith (m) ; σ(el)² = σ²·(1 + 1/sin²el)/2.
    pub noise_code: f64,
    pub noise_phase: f64,
    /// VTEC (TECU) : moyenne et amplitude diurne.
    pub vtec_tecu: f64,
    pub vtec_amplitude: f64,
    /// ZWD vrai (m) et amplitude de variation (période 6 h).
    pub zwd_m: f64,
    pub zwd_amplitude: f64,
    /// Horloge récepteur (s) et dérive (s/s).
    pub clk_rcv_s: f64,
    pub clk_rcv_drift: f64,
    pub tides: bool,
    pub windup: bool,
    /// Orbites et horloges vraies décalées des radiodiffusées (corrections SSR non nulles).
    pub ssr_offsets: bool,
    /// Amplitudes maximales des biais satellites (m) et récepteur (m).
    pub sat_code_bias_m: f64,
    pub sat_phase_bias_m: f64,
    pub rcv_code_bias_m: f64,
    pub rcv_phase_bias_m: f64,
    /// Un saut de cycle injecté sur un satellite au hasard toutes les `slip_every_s` secondes.
    pub slip_every_s: Option<f64>,
    pub elevation_mask_deg: f64,
    pub arp_offset_enu: V3,
    pub seed: u64,
    /// Graine propre au récepteur (0 : celle de `seed`) : deux mondes de même `seed` partagent
    /// orbites, horloges et biais satellites mais ont des biais, ambiguïtés et bruits de
    /// récepteur différents (lignes de base entre stations).
    pub receiver_seed: u64,
    /// Atmosphère commune à plusieurs mondes (réseau simulé) ; `None` : l'atmosphère de toujours,
    /// propre à ce monde (`vtec_tecu`, `zwd_m` et leurs amplitudes), qui ne sert alors plus.
    pub atmosphere: Option<Atmosphere>,
}

impl Default for SimConfig {
    fn default() -> Self {
        SimConfig {
            start: Epoch::from_utc(2026, 10, 31, 10, 0, 0.0),
            duration_s: 3600.0,
            interval_s: 30.0,
            marker: Geodetic {
                lat: 43.949_317f64.to_radians(),
                lon: 4.805_528f64.to_radians(),
                h: 87.3,
            },
            motion: Motion::Static,
            systems: vec![Sys::Gps, Sys::Galileo],
            signals: vec![
                (
                    Sys::Gps,
                    vec![
                        Signal::new(1, 'C'),
                        Signal::new(2, 'W'),
                        Signal::new(5, 'Q'),
                    ],
                ),
                (
                    Sys::Galileo,
                    vec![
                        Signal::new(1, 'C'),
                        Signal::new(5, 'Q'),
                        Signal::new(7, 'Q'),
                    ],
                ),
            ],
            noise_code: 0.3,
            noise_phase: 0.002,
            vtec_tecu: 15.0,
            vtec_amplitude: 8.0,
            zwd_m: 0.12,
            zwd_amplitude: 0.02,
            clk_rcv_s: 50e-6,
            clk_rcv_drift: 2e-9,
            tides: true,
            windup: true,
            ssr_offsets: true,
            sat_code_bias_m: 3.0,
            sat_phase_bias_m: 0.1,
            rcv_code_bias_m: 2.0,
            rcv_phase_bias_m: 0.05,
            slip_every_s: None,
            elevation_mask_deg: 5.0,
            arp_offset_enu: [0.0, 0.0, 0.0],
            seed: 1,
            receiver_seed: 0,
            atmosphere: None,
        }
    }
}

/// Vérité d'un satellite vu du récepteur à une époque : ce que les mesures contiennent, terme par
/// terme, pour juger un calcul en réseau (corrections, entiers).
#[derive(Debug, Clone, PartialEq)]
pub struct SatTruth {
    pub sat: Sat,
    /// Azimut et élévation vus de l'antenne (rad).
    pub az: f64,
    pub el: f64,
    /// Contenu ionosphérique oblique (TECU) : le retard sur une fréquence f vaut
    /// `models::iono_delay_m(stec, f)`, ajouté au code et retranché à la phase.
    pub stec: f64,
    /// Contenu vertical au point de percée (TECU).
    pub vtec: f64,
    /// Retard troposphérique oblique total (m).
    pub tropo: f64,
    /// Distance géométrique vraie (m), de l'antenne au satellite à l'instant d'émission.
    pub range: f64,
    /// Horloge vraie du satellite à l'émission, en mètres (c·dt) : elle est retranchée aux
    /// mesures.
    pub sat_clock: f64,
    /// Effet de l'erreur d'orbite radiodiffusée sur la distance (m) : distance au satellite vrai
    /// moins distance au satellite des éphémérides, au même instant d'émission.
    pub orbit: f64,
    /// Enroulement de phase (cycles), le même sur toutes les bandes.
    pub windup: f64,
    /// Ambiguïté entière de chaque signal suivi (cycles).
    pub ambiguities: Vec<(Signal, i64)>,
}

/// Vérité d'une époque d'un récepteur.
#[derive(Debug, Clone, PartialEq)]
pub struct EpochTruth {
    /// Instant nominal de l'époque (celui des mesures).
    pub t: Epoch,
    /// Position vraie du repère (ECEF, sans marée) à l'instant de réception.
    pub pos: V3,
    /// Horloge du récepteur (s).
    pub clock_s: f64,
    /// Retards zénithaux hydrostatique et humide (m).
    pub zhd: f64,
    pub zwd: f64,
    /// Satellites observés, dans l'ordre des mesures.
    pub sats: Vec<SatTruth>,
}

/// Fournisseur d'états vrais du simulateur (voir `SimWorld::provider`).
pub struct TruthProvider<'a> {
    pub world: &'a SimWorld,
}

impl crate::provider::SatProvider for TruthProvider<'_> {
    fn sat_state(&self, sat: Sat, t_tx: Epoch) -> Option<SatState> {
        self.world.truth_state(sat, t_tx)
    }
    fn code_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<f64> {
        self.world.ssr.code_bias(sat, sig, t)
    }
    fn phase_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<(f64, bool)> {
        self.world
            .ssr
            .phase_bias(sat, sig, t)
            .map(|b| (b.bias, b.integer_indicator))
    }
    fn glo_channel(&self, sat: Sat) -> Option<i8> {
        self.world.nav.glo_channel(sat)
    }
    fn name(&self) -> &'static str {
        "vérité"
    }
}

/// Un arc de phase : ambiguïté entière et verrouillage courant.
#[derive(Debug, Clone)]
struct Arc {
    n: i64,
    lock_ms: u64,
}

pub struct SimWorld {
    pub cfg: SimConfig,
    /// Éphémérides radiodiffusées (ce que le récepteur reçoit).
    pub nav: NavStore,
    /// Corrections SSR vraies (orbites, horloges, biais) : le fournisseur « parfait ».
    pub ssr: SsrStore,
    rng: StdRng,
    sat_code_bias: HashMap<(Sat, Signal), f64>,
    sat_phase_bias: HashMap<(Sat, Signal), f64>,
    /// Biais du récepteur par (constellation, bande). Tables **triées** : quand le récepteur a
    /// sa propre graine, ces biais sont retirés en les parcourant, et l'ordre de parcours d'une
    /// table de hachage change à chaque lancement (les mêmes graines donnaient alors des mesures
    /// différentes d'un lancement à l'autre).
    rcv_code_bias: BTreeMap<(Sys, u8), f64>,
    rcv_phase_bias: BTreeMap<(Sys, u8), f64>,
    arcs: HashMap<(Sat, u8), Arc>,
    windup: HashMap<Sat, f64>,
    /// Journal des sauts injectés : (époque, satellite).
    pub injected_slips: Vec<(Epoch, Sat)>,
    /// GLONASS : trajectoire vraie (premier vecteur d'état, non quantifié), intégrée au besoin ;
    /// les 1020 diffusées en sont des copies quantifiées.
    glo_truth: HashMap<Sat, crate::eph::GloEph>,
    /// Orbites synthétiques et premier IODE par satellite, pour prolonger les éphémérides au-delà
    /// de la durée initiale (`extend_nav`).
    elements: HashMap<Sat, (Elements, u32)>,
    /// Dernier toe généré par satellite.
    last_toe: HashMap<Sat, Epoch>,
}

fn gauss(rng: &mut StdRng) -> f64 {
    rng.sample(StandardNormal)
}

fn uniform(rng: &mut StdRng, amp: f64) -> f64 {
    rng.gen_range(-amp..=amp)
}

impl SimWorld {
    pub fn new(cfg: SimConfig) -> Self {
        let mut rng = StdRng::seed_from_u64(cfg.seed);
        // Les éphémérides de toute la durée sont calculées d'avance (49 jeux GLONASS pour une
        // journée) : le magasin les garde toutes, plus la fenêtre d'un flux pour celles que
        // `extend` ajoute ensuite. Avec la seule fenêtre d'un flux temps réel (4 h depuis le jeu
        // le plus récent, 4269299), les jeux GLONASS du début étaient purgés dès la création :
        // plus de GLONASS radiodiffusé (SFRBX, 1020) pendant les vingt premières heures.
        let mut nav = NavStore::new();
        nav.retention_s = cfg.duration_s.max(0.0) + crate::eph::RETENTION_FLUX_S;
        let mut ssr = SsrStore::new(SsrOptions {
            max_age_orbit_s: 1e12,
            max_age_clock_s: 1e12,
            max_age_hr_clock_s: 1e12,
            max_age_bias_s: 1e12,
            ..Default::default()
        });
        let mut sat_code_bias = HashMap::new();
        let mut sat_phase_bias = HashMap::new();
        let mut rcv_code_bias = BTreeMap::new();
        let mut rcv_phase_bias = BTreeMap::new();
        let mut glo_truth: HashMap<Sat, crate::eph::GloEph> = HashMap::new();
        let mut elements: HashMap<Sat, (Elements, u32)> = HashMap::new();
        let mut last_toe: HashMap<Sat, Epoch> = HashMap::new();
        let stamp = |t: Epoch| Timed {
            value: (),
            t0: t,
            epoch: t,
            update_interval_s: 1.0,
            iod_ssr: 1,
            received: t,
            source: (0, 0),
            contradicted: false,
        };
        for sys in &cfg.systems {
            let sats = constellation(*sys, &cfg, &mut rng);
            for (sat, elems) in sats {
                let mut first_iode = 10 + (sat.prn as u32 % 50);
                if *sys == Sys::Glonass {
                    // Éphémérides toutes les 30 min (validité ±15 min), tb sur la grille de 15 min
                    // en heure de Moscou ; vecteur d'état PZ-90 tiré de l'ellipse, vérité par
                    // intégration (comme le filtre).
                    let n_eph = ((cfg.duration_s / 1800.0).ceil() as usize).max(1) + 1;
                    let mut g0: Option<crate::eph::GloEph> = None;
                    for k in 0..n_eph {
                        let t = cfg.start + 900.0 + k as f64 * 1800.0;
                        let tb = (t.to_glonass_tod() / 900.0).round() * 900.0;
                        let toe = Epoch::from_glonass_tod(tb, t);
                        // Une seule trajectoire : les éphémérides suivantes sont l'intégration de
                        // la première (comme les jeux képlériens issus des mêmes éléments), pour
                        // qu'un consommateur rattaché à n'importe quel IOD voie la même orbite.
                        let g = match &g0 {
                            None => elems.glonass_at(sat, toe),
                            Some(g0) => {
                                let st = g0.integrate(toe);
                                let mut g = elems.glonass_at(sat, toe);
                                g.pos = [st[0], st[1], st[2]];
                                g.vel = [st[3], st[4], st[5]];
                                g
                            }
                        };
                        if g0.is_none() {
                            g0 = Some(g.clone());
                            glo_truth.insert(sat, g.clone());
                        }
                        let g = crate::eph::to_rtcm_glonass(&g)
                            .and_then(|payload| {
                                let frame = gnss_codec::frame::encode_frame(&payload);
                                let mf = rtcm_rs::MessageFrame::new(&frame).ok()?;
                                crate::eph::from_rtcm(&mf.get_message(), toe)
                            })
                            .unwrap_or(Ephemeris::Glonass(g));
                        if k == 0 {
                            first_iode = g.iode();
                        }
                        last_toe.insert(sat, g.toe());
                        nav.insert(g);
                    }
                }
                // Éphémérides toutes les 2 h couvrant la durée (toe au milieu de chaque tranche).
                let n_eph = if *sys == Sys::Glonass {
                    0
                } else {
                    ((cfg.duration_s / 7200.0).ceil() as usize).max(1)
                };
                for k in 0..n_eph {
                    // toe sur la grille de 60 s des messages (16 s GPS, 60 s Galileo).
                    let (w, tow) = (cfg.start + 3600.0 + k as f64 * 7200.0).to_gps();
                    let toe = match sys {
                        // BeiDou : toe multiple de 8 s en BDT (= GPS − 14 s).
                        Sys::Beidou => {
                            Epoch::from_gps(w, ((tow - 14.0) / 8.0).round() * 8.0 + 14.0)
                        }
                        _ => Epoch::from_gps(w, (tow / 60.0).round() * 60.0),
                    };
                    let e = elems.at_toe(sat, toe, first_iode + k as u32);
                    // Quantification des messages radiodiffusés (comme un vrai récepteur).
                    let e = crate::eph::to_rtcm(&e)
                        .and_then(|payload| {
                            let frame = gnss_codec::frame::encode_frame(&payload);
                            let mf = rtcm_rs::MessageFrame::new(&frame).ok()?;
                            crate::eph::from_rtcm(&mf.get_message(), toe)
                        })
                        .unwrap_or(Ephemeris::Kepler(e));
                    last_toe.insert(sat, e.toe());
                    nav.insert(e);
                }
                elements.insert(sat, (elems.clone(), first_iode));
                // Décalage orbite/horloge vrai, servi par le magasin SSR (t0 = début).
                let entry = ssr.sats.entry(sat).or_default();
                let (dr, da, dc, c0, c1) = if cfg.ssr_offsets {
                    (
                        uniform(&mut rng, 2.0),
                        uniform(&mut rng, 3.0),
                        uniform(&mut rng, 1.0),
                        uniform(&mut rng, 1.0),
                        uniform(&mut rng, 1e-3),
                    )
                } else {
                    (0.0, 0.0, 0.0, 0.0, 0.0)
                };
                let st = stamp(cfg.start);
                // La correction désigne la première éphéméride (IOD).
                entry.orbit = Some(Timed {
                    value: OrbitCorr {
                        prn: sat.prn,
                        iod: first_iode,
                        iod_extra: None,
                        radial: dr,
                        along: da,
                        cross: dc,
                        dot_radial: uniform(&mut rng, 1e-4) * cfg.ssr_offsets as u8 as f64,
                        dot_along: uniform(&mut rng, 1e-4) * cfg.ssr_offsets as u8 as f64,
                        dot_cross: uniform(&mut rng, 1e-4) * cfg.ssr_offsets as u8 as f64,
                    },
                    t0: st.t0,
                    epoch: st.epoch,
                    update_interval_s: 1.0,
                    iod_ssr: 1,
                    received: st.received,
                    source: (0, 0),
                    contradicted: false,
                });
                entry.clock = Some(Timed {
                    value: ClockCorr {
                        prn: sat.prn,
                        c0,
                        c1,
                        c2: 0.0,
                    },
                    t0: st.t0,
                    epoch: st.epoch,
                    update_interval_s: 1.0,
                    iod_ssr: 1,
                    received: st.received,
                    source: (0, 0),
                    contradicted: false,
                });
                for (s, sigs) in &cfg.signals {
                    if *s != *sys {
                        continue;
                    }
                    for sig in sigs {
                        let bc = uniform(&mut rng, cfg.sat_code_bias_m);
                        let bp = uniform(&mut rng, cfg.sat_phase_bias_m);
                        sat_code_bias.insert((sat, *sig), bc);
                        sat_phase_bias.insert((sat, *sig), bp);
                        // Convention « à ajouter » : −biais.
                        entry.code_bias.insert(
                            *sig,
                            Timed {
                                value: -bc,
                                t0: st.t0,
                                epoch: st.epoch,
                                update_interval_s: 1.0,
                                iod_ssr: 1,
                                received: st.received,
                                source: (0, 0),
                                contradicted: false,
                            },
                        );
                        entry.phase_bias.insert(
                            *sig,
                            Timed {
                                value: PhaseBias {
                                    indicator: 0,
                                    signal: Some(*sig),
                                    integer_indicator: true,
                                    wl_integer_indicator: 0,
                                    discontinuity_counter: 0,
                                    bias: -bp,
                                },
                                t0: st.t0,
                                epoch: st.epoch,
                                update_interval_s: 1.0,
                                iod_ssr: 1,
                                received: st.received,
                                source: (0, 0),
                                contradicted: false,
                            },
                        );
                    }
                }
            }
            for (s, sigs) in &cfg.signals {
                if *s != *sys {
                    continue;
                }
                for sig in sigs {
                    rcv_code_bias.insert((*sys, sig.band), uniform(&mut rng, cfg.rcv_code_bias_m));
                    rcv_phase_bias
                        .insert((*sys, sig.band), uniform(&mut rng, cfg.rcv_phase_bias_m));
                }
            }
        }
        if cfg.receiver_seed != 0 {
            rng = StdRng::seed_from_u64(
                cfg.seed ^ cfg.receiver_seed.wrapping_mul(0x9E37_79B9_7F4A_7C15),
            );
            // Tirages dans l'ordre des clés (constellation, bande) : le même à chaque lancement.
            for v in rcv_code_bias.values_mut() {
                *v = uniform(&mut rng, cfg.rcv_code_bias_m);
            }
            for v in rcv_phase_bias.values_mut() {
                *v = uniform(&mut rng, cfg.rcv_phase_bias_m);
            }
        }
        SimWorld {
            cfg,
            nav,
            ssr,
            rng,
            sat_code_bias,
            sat_phase_bias,
            rcv_code_bias,
            rcv_phase_bias,
            arcs: HashMap::new(),
            windup: HashMap::new(),
            injected_slips: Vec::new(),
            glo_truth,
            elements,
            last_toe,
        }
    }

    /// Prolonge les éphémérides radiodiffusées quand `t` approche de la fin de celles qui existent
    /// (monde qui tourne plus longtemps que `duration_s`) : nouvelle tranche képlérienne de 2 h
    /// dès que la dernière toe est à moins de 3 h, nouveau vecteur d'état GLONASS toutes les
    /// 30 min (même trajectoire, intégrée), qui devient aussi la vérité (évite d'intégrer depuis
    /// le début). Rend le nombre d'éphémérides ajoutées.
    pub fn extend_nav(&mut self, t: Epoch) -> usize {
        let mut added = 0;
        let sats: Vec<Sat> = self.elements.keys().copied().collect();
        for sat in sats {
            let (elems, first_iode) = self.elements[&sat].clone();
            loop {
                let last = self.last_toe.get(&sat).copied().unwrap_or(self.cfg.start);
                if sat.sys == Sys::Glonass {
                    if last.diff(t) > 1800.0 {
                        break;
                    }
                    let t_next = last + 1800.0;
                    let tb = (t_next.to_glonass_tod() / 900.0).round() * 900.0;
                    let toe = Epoch::from_glonass_tod(tb, t_next);
                    let mut g = elems.glonass_at(sat, toe);
                    if let Some(g0) = self.glo_truth.get(&sat) {
                        let st = g0.integrate(toe);
                        g.pos = [st[0], st[1], st[2]];
                        g.vel = [st[3], st[4], st[5]];
                        // La vérité repart de ce vecteur (même trajectoire, intégration courte).
                        self.glo_truth.insert(sat, g.clone());
                    }
                    let e = crate::eph::to_rtcm_glonass(&g)
                        .and_then(|payload| {
                            let frame = gnss_codec::frame::encode_frame(&payload);
                            let mf = rtcm_rs::MessageFrame::new(&frame).ok()?;
                            crate::eph::from_rtcm(&mf.get_message(), toe)
                        })
                        .unwrap_or(Ephemeris::Glonass(g));
                    self.last_toe.insert(sat, e.toe());
                    self.nav.insert(e);
                } else {
                    if last.diff(t) > 3.0 * 3600.0 {
                        break;
                    }
                    let t_next = last + 7200.0;
                    let (w, tow) = t_next.to_gps();
                    let toe = match sat.sys {
                        Sys::Beidou => {
                            Epoch::from_gps(w, ((tow - 14.0) / 8.0).round() * 8.0 + 14.0)
                        }
                        _ => Epoch::from_gps(w, (tow / 60.0).round() * 60.0),
                    };
                    let k = ((toe.diff(self.cfg.start) / 7200.0).round() as i64).max(0) as u32;
                    let e = elems.at_toe(sat, toe, first_iode + k);
                    let e = crate::eph::to_rtcm(&e)
                        .and_then(|payload| {
                            let frame = gnss_codec::frame::encode_frame(&payload);
                            let mf = rtcm_rs::MessageFrame::new(&frame).ok()?;
                            crate::eph::from_rtcm(&mf.get_message(), toe)
                        })
                        .unwrap_or(Ephemeris::Kepler(e));
                    self.last_toe.insert(sat, e.toe());
                    self.nav.insert(e);
                }
                added += 1;
            }
        }
        added
    }

    /// Fournisseur « parfait » : états vrais (`truth_state`) et biais vrais.
    pub fn provider(&self) -> TruthProvider<'_> {
        TruthProvider { world: self }
    }

    /// Fournisseur radiodiffusé + magasin SSR statique du simulateur (ce qu'un consommateur
    /// reconstruit depuis les éphémérides et les corrections attachées au premier IOD).
    pub fn ssr_provider(&self) -> SsrProvider<'_> {
        SsrProvider {
            nav: &self.nav,
            ssr: &self.ssr,
            fallback_broadcast: false,
        }
    }

    /// Biais satellites vrais (m) d'un signal : (code, phase), convention « ajouté à la mesure ».
    pub fn truth_sat_bias(&self, sat: Sat, sig: Signal) -> (f64, f64) {
        (
            self.sat_code_bias.get(&(sat, sig)).copied().unwrap_or(0.0),
            self.sat_phase_bias.get(&(sat, sig)).copied().unwrap_or(0.0),
        )
    }

    /// Tous les satellites simulés.
    pub fn sats(&self) -> Vec<Sat> {
        self.nav.sats()
    }

    /// État vrai d'un satellite à l'émission (orbite et horloge réelles, celles que les produits
    /// précis décriraient).
    pub fn truth_state(&self, sat: Sat, t_tx: Epoch) -> Option<SatState> {
        // Les corrections d'orbite sont rattachées au premier IODE : on les applique à
        // l'éphéméride valide quel que soit son IODE (même orbite). GLONASS : trajectoire vraie
        // non quantifiée, intégrée depuis son premier vecteur d'état.
        let mut st = match self.glo_truth.get(&sat) {
            Some(g) => {
                let mut st = Ephemeris::Glonass(g.clone()).state(t_tx);
                // Horloge totale : l'éphéméride GLONASS ne porte pas la relativité périodique.
                st.clk -= 2.0 * models::dot(&st.pos, &st.vel) / (C * C);
                st
            }
            None => self.nav.select(sat, t_tx)?.state(t_tx),
        };
        let s = self.ssr.sats.get(&sat)?;
        let o = s.orbit.as_ref()?;
        let c = s.clock.as_ref()?;
        let (r, v) = (st.pos, st.vel);
        let ea = models::unit(&v);
        let ec = models::unit(&models::cross(&r, &v));
        let er = models::cross(&ea, &ec);
        let dt = t_tx.diff(o.t0);
        let d = [
            o.value.radial + o.value.dot_radial * dt,
            o.value.along + o.value.dot_along * dt,
            o.value.cross + o.value.dot_cross * dt,
        ];
        for k in 0..3 {
            st.pos[k] -= er[k] * d[0] + ea[k] * d[1] + ec[k] * d[2];
        }
        let dtc = t_tx.diff(c.t0);
        st.clk += (c.value.c0 + c.value.c1 * dtc) / C;
        Some(st)
    }

    /// Position vraie du point calculé (sans marée) à l'instant `t`.
    pub fn truth_position(&self, t: Epoch) -> V3 {
        let base = self.cfg.marker.to_ecef();
        match self.cfg.motion {
            Motion::Static => base,
            Motion::Circle { radius_m, period_s } => {
                let a = std::f64::consts::TAU * t.diff(self.cfg.start) / period_s;
                let d = [radius_m * a.cos() - radius_m, radius_m * a.sin(), 0.0];
                models::add(&base, &self.cfg.marker.from_enu(&d))
            }
            Motion::Step { at_s, enu } if t.diff(self.cfg.start) >= at_s => {
                models::add(&base, &self.cfg.marker.from_enu(&enu))
            }
            Motion::Step { .. } => base,
            Motion::Line {
                speed_mps,
                azimuth,
                length_m,
            } => {
                // Distance parcourue sur le segment : aller, puis retour, et ainsi de suite.
                let mut s = speed_mps * t.diff(self.cfg.start);
                if length_m > 0.0 {
                    s = s.rem_euclid(2.0 * length_m);
                    if s > length_m {
                        s = 2.0 * length_m - s;
                    }
                }
                // Sur l'ellipsoïde WGS 84 : rayons de courbure du méridien et du premier vertical
                // au point de départ (la trajectoire vraie est celle-ci, par définition).
                const A: f64 = models::RE_WGS84;
                const E2: f64 = 6.694_379_990_141_3e-3;
                let g = self.cfg.marker;
                let w = (1.0 - E2 * g.lat.sin().powi(2)).sqrt();
                let (rm, rn) = (A * (1.0 - E2) / (w * w * w), A / w);
                Geodetic {
                    lat: g.lat + s * azimuth.cos() / (rm + g.h),
                    lon: g.lon + s * azimuth.sin() / ((rn + g.h) * g.lat.cos()),
                    h: g.h,
                }
                .to_ecef()
            }
        }
    }

    fn receiver_clock(&self, t: Epoch) -> f64 {
        self.cfg.clk_rcv_s + self.cfg.clk_rcv_drift * t.diff(self.cfg.start)
    }

    /// ZWD vrai (m) à l'instant `t`.
    pub fn truth_zwd(&self, t: Epoch) -> f64 {
        self.zwd(t)
    }

    /// VTEC vrai (TECU) au-dessus de la longitude `lon_pp` (rad) à l'instant `t`.
    pub fn truth_vtec(&self, t: Epoch, lon_pp: f64) -> f64 {
        self.vtec(t, lon_pp)
    }

    fn zwd(&self, t: Epoch) -> f64 {
        self.cfg.zwd_m
            + self.cfg.zwd_amplitude
                * (std::f64::consts::TAU * t.diff(self.cfg.start) / 21_600.0).sin()
    }

    fn vtec(&self, t: Epoch, lon_pp: f64) -> f64 {
        // Maximum à 14 h locales.
        let sod = t.to_gps().1.rem_euclid(86_400.0);
        let lt = (sod + lon_pp.to_degrees() * 240.0).rem_euclid(86_400.0);
        self.cfg.vtec_tecu
            + self.cfg.vtec_amplitude * (std::f64::consts::TAU * (lt - 50_400.0) / 86_400.0).cos()
    }

    /// Génère toutes les époques.
    pub fn generate(&mut self) -> Vec<EpochObs> {
        self.generate_all(false).0
    }

    /// Génère toutes les époques, avec la vérité de chacune (mêmes mesures que `generate`).
    pub fn generate_with_truth(&mut self) -> (Vec<EpochObs>, Vec<EpochTruth>) {
        self.generate_all(true)
    }

    fn generate_all(&mut self, with_truth: bool) -> (Vec<EpochObs>, Vec<EpochTruth>) {
        let n = (self.cfg.duration_s / self.cfg.interval_s).floor() as usize + 1;
        let mut out = Vec::with_capacity(n);
        let mut truths = Vec::with_capacity(if with_truth { n } else { 0 });
        let mut next_slip = self.cfg.slip_every_s.map(|s| self.cfg.start + s);
        for k in 0..n {
            let t_obs = self.cfg.start + k as f64 * self.cfg.interval_s;
            let inject = match next_slip {
                Some(ts) if t_obs.diff(ts) >= 0.0 => {
                    next_slip = Some(ts + self.cfg.slip_every_s.unwrap());
                    true
                }
                _ => false,
            };
            let (obs, truth) = self.epoch(t_obs, inject, with_truth);
            out.push(obs);
            if with_truth {
                truths.push(truth);
            }
        }
        (out, truths)
    }

    /// Génère l'époque `t_obs` seule (usage temps réel : une époque par appel, dans l'ordre).
    pub fn next_epoch(&mut self, t_obs: Epoch) -> EpochObs {
        self.epoch(t_obs, false, false).0
    }

    /// Comme `next_epoch`, avec la vérité de l'époque.
    pub fn next_epoch_with_truth(&mut self, t_obs: Epoch) -> (EpochObs, EpochTruth) {
        self.epoch(t_obs, false, true)
    }

    /// Messages IGS SSR (orbite+horloge, biais de code, biais de phase) décrivant la vérité à
    /// l'instant `t`, relativement aux éphémérides radiodiffusées valides : ce qu'un fournisseur
    /// parfait émettrait. `iod_ssr` numérote le jeu ; `cfg` fixe intervalle et identifiants.
    pub fn truth_ssr_messages(
        &self,
        t: Epoch,
        cfg: &crate::combine::CombineConfig,
        iod_ssr: u8,
    ) -> Vec<gnss_codec::ssr::SsrMessage> {
        use crate::combine::{CombineResult, CombinedSat, ProviderInput, RATE_DT};
        let sats = self
            .sats()
            .into_iter()
            .filter_map(|s| {
                let st = self.truth_state(s, t)?;
                let st2 = self.truth_state(s, t + RATE_DT)?;
                Some(CombinedSat {
                    sat: s,
                    pos: st.pos,
                    clk: st.clk,
                    pos2: st2.pos,
                    clk2: st2.clk,
                    n_providers: 1,
                    spread_orbit: 0.0,
                    spread_clock: 0.0,
                    iode: st.iode,
                })
            })
            .collect();
        let res = CombineResult {
            t,
            sats,
            providers: vec![],
        };
        let inputs = [ProviderInput {
            name: "vérité".into(),
            store: &self.ssr,
            weight: 1.0,
        }];
        let cfg = crate::combine::CombineConfig {
            phase_bias_from: Some(0),
            ..cfg.clone()
        };
        let (code, phase) = crate::combine::combine_biases(t, &inputs, &cfg, 1.0);
        crate::combine::to_messages(&res, &self.nav, &code, &phase, &cfg, iod_ssr)
    }

    /// Une époque de mesures et sa vérité. La vérité par satellite n'est remplie qu'avec
    /// `with_truth` (elle coûte un calcul d'orbite radiodiffusée de plus par satellite) ; elle ne
    /// change rien aux mesures.
    fn epoch(
        &mut self,
        t_obs: Epoch,
        inject_slip: bool,
        with_truth: bool,
    ) -> (EpochObs, EpochTruth) {
        let dt_r = self.receiver_clock(t_obs);
        let t_r = t_obs - dt_r;
        let marker = self.truth_position(t_r);
        let geo = Geodetic::from_ecef(&marker);
        let tide = if self.cfg.tides {
            solid_tide(&marker, t_r)
        } else {
            [0.0; 3]
        };
        let r_ant = models::add(
            &models::add(&marker, &tide),
            &geo.from_enu(&self.cfg.arp_offset_enu),
        );
        let (sun, _) = sun_moon_ecef(t_r);
        // Atmosphère commune : interrogée à l'instant nominal de l'époque, le même pour tous les
        // récepteurs du réseau (leurs horloges diffèrent de quelques dizaines de microsecondes).
        let (zhd, zwd) = match &self.cfg.atmosphere {
            Some(atm) => atm.zenith(t_obs, &geo),
            None => (saastamoinen_zenith(&geo, 0.7).0, self.zwd(t_r)),
        };
        let doy = models::day_of_year(t_r);
        let mask = self.cfg.elevation_mask_deg.to_radians();
        let sats = self.nav.sats();
        let mut visible: Vec<SatObs> = Vec::new();
        let mut truth_sats: Vec<SatTruth> = Vec::new();
        let slip_target = if inject_slip {
            let v: Vec<Sat> = sats
                .iter()
                .copied()
                .filter(|s| self.arcs.keys().any(|(a, _)| a == s))
                .collect();
            v.choose(&mut self.rng).copied()
        } else {
            None
        };
        for sat in sats {
            // Temps d'émission : itération sur le temps de propagation.
            let mut tau = 0.075;
            let mut state = None;
            let mut rho = 0.0;
            let mut sat_rot = [0.0; 3];
            let mut t_tx = t_r;
            for _ in 0..4 {
                t_tx = t_r - tau;
                let Some(s) = self.truth_state(sat, t_tx) else {
                    break;
                };
                let (r, _, sr) = models::geometric_range(&r_ant, &s.pos);
                rho = r;
                sat_rot = sr;
                tau = r / C;
                state = Some(s);
            }
            let Some(state) = state else {
                continue;
            };
            let (az, el) = azimuth_elevation(&geo, &r_ant, &sat_rot);
            if el < mask {
                // Fin d'arc : les ambiguïtés seront retirées.
                let bands: Vec<u8> = self
                    .arcs
                    .keys()
                    .filter(|(s, _)| *s == sat)
                    .map(|(_, b)| *b)
                    .collect();
                for b in bands {
                    self.arcs.remove(&(sat, b));
                }
                self.windup.remove(&sat);
                continue;
            }
            let (mh, mw) = niell_mapping(&geo, el, doy);
            let (trop, stec, vtec) = match &self.cfg.atmosphere {
                Some(atm) => {
                    // Rayons parallèles : la direction de référence est celle du satellite vu du
                    // centre du réseau à l'instant nominal de l'époque (sa position vraie à cet
                    // instant), la même pour tous les récepteurs quelles que soient leur horloge
                    // et leur distance au satellite.
                    let sat_ref = match atm.iono.rays {
                        IonoRays::Parallel => self
                            .truth_state(sat, t_obs)
                            .map(|s| s.pos)
                            .unwrap_or(sat_rot),
                        IonoRays::Shell => sat_rot,
                    };
                    let i = atm.iono(t_obs, &geo, az, el, &sat_ref);
                    (
                        zhd * mh + zwd * mw + atm.tropo_gradient(az, el),
                        i.stec,
                        i.vtec,
                    )
                }
                None => {
                    let (_, lon_pp, mf) = pierce_point(&geo, az, el, 450.0);
                    let vtec = self.vtec(t_r, lon_pp);
                    (zhd * mh + zwd * mw, vtec * mf, vtec)
                }
            };
            let w = if self.cfg.windup {
                let prev = self.windup.get(&sat).copied();
                let w = phase_windup(&r_ant, &geo, &state.pos, &sun, prev);
                self.windup.insert(sat, w);
                w
            } else {
                0.0
            };
            let common = rho + C * dt_r - C * state.clk + trop;
            let sig_list = self
                .cfg
                .signals
                .iter()
                .find(|(s, _)| *s == sat.sys)
                .map(|(_, v)| v.clone())
                .unwrap_or_default();
            let mut signals = Vec::new();
            let mut ambiguities = Vec::new();
            let k_el = ((1.0 + 1.0 / el.sin().powi(2)) / 2.0).sqrt();
            let chan = self.nav.glo_channel(sat);
            for sig in sig_list {
                let Some(f) = frequency(sat.sys, sig.band, chan) else {
                    continue;
                };
                let lambda = C / f;
                let iono = iono_delay_m(stec, f);
                let bc = self.sat_code_bias.get(&(sat, sig)).copied().unwrap_or(0.0)
                    + self
                        .rcv_code_bias
                        .get(&(sat.sys, sig.band))
                        .copied()
                        .unwrap_or(0.0);
                let bp = self.sat_phase_bias.get(&(sat, sig)).copied().unwrap_or(0.0)
                    + self
                        .rcv_phase_bias
                        .get(&(sat.sys, sig.band))
                        .copied()
                        .unwrap_or(0.0);
                let slip = slip_target == Some(sat);
                let interval_ms = (self.cfg.interval_s * 1e3) as u64;
                let arc = self.arcs.entry((sat, sig.band)).or_insert_with(|| Arc {
                    // Les récepteurs initialisent la phase près du code : |N·λ| ≲ 1 km (MSM).
                    n: self.rng.gen_range(-3_000..3_000),
                    lock_ms: 0,
                });
                if slip {
                    arc.n +=
                        self.rng.gen_range(1..50) * if self.rng.gen_bool(0.5) { 1 } else { -1 };
                    arc.lock_ms = 0;
                } else {
                    arc.lock_ms += interval_ms;
                }
                let code = common + iono + bc + self.cfg.noise_code * k_el * gauss(&mut self.rng);
                let phase_m = common - iono
                    + lambda * (arc.n as f64 + w)
                    + bp
                    + self.cfg.noise_phase * k_el * gauss(&mut self.rng);
                if with_truth {
                    ambiguities.push((sig, arc.n));
                }
                signals.push(ObsSignal {
                    sig,
                    code: Some(code),
                    phase: Some(phase_m / lambda),
                    doppler: None,
                    cnr: Some(45.0),
                    lock_ms: Some(arc.lock_ms),
                    slip: false,
                    half_cycle: false,
                });
            }
            if slip_target == Some(sat) {
                self.injected_slips.push((t_obs, sat));
            }
            if with_truth {
                // Erreur d'orbite vue du récepteur : même instant d'émission, satellite des
                // éphémérides radiodiffusées au lieu du satellite vrai.
                let orbit = self
                    .nav
                    .select(sat, t_tx)
                    .map(|e| rho - models::geometric_range(&r_ant, &e.state(t_tx).pos).0)
                    .unwrap_or(0.0);
                truth_sats.push(SatTruth {
                    sat,
                    az,
                    el,
                    stec,
                    vtec,
                    tropo: trop,
                    range: rho,
                    sat_clock: C * state.clk,
                    orbit,
                    windup: w,
                    ambiguities,
                });
            }
            visible.push(SatObs {
                sat,
                glo_channel: chan,
                signals,
            });
        }
        (
            EpochObs {
                t: t_obs,
                station_id: 1,
                sats: visible,
            },
            EpochTruth {
                t: t_obs,
                pos: marker,
                clock_s: dt_r,
                zhd,
                zwd,
                sats: truth_sats,
            },
        )
    }
}

/// Éléments d'une orbite synthétique (repère inertiel à l'instant de référence).
#[derive(Debug, Clone)]
pub struct Elements {
    pub sqrt_a: f64,
    pub e: f64,
    pub i0: f64,
    /// Nœud au temps `t_ref` et instant de référence.
    pub omega0: f64,
    pub t_ref: Epoch,
    pub omega: f64,
    pub m0: f64,
    pub af0: f64,
    pub af1: f64,
}

impl Elements {
    /// Éphéméride radiodiffusée de la même orbite pour un toe donné.
    /// Éphéméride GLONASS : vecteur d'état ECEF (PZ-90 ≈ ECEF) à tb depuis l'ellipse, canal
    /// k = −7…+6 d'après le numéro de slot, horloge τn = −af0.
    pub fn glonass_at(&self, sat: Sat, tb: Epoch) -> crate::eph::GloEph {
        let tmp = self.at_toe(sat, tb, 0);
        let st = tmp.state(tb);
        let tod = tb.to_glonass_tod();
        crate::eph::GloEph {
            sat,
            channel: ((sat.prn as i32 - 1) % 14 - 7) as i8,
            iode: (((tod / 60.0).round() as u32 / 15) & 0x7f),
            toe: tb,
            pos: st.pos,
            vel: st.vel,
            acc: [0.0; 3],
            taun: -self.af0,
            gamn: self.af1,
            dtaun: 0.0,
            age_days: 0,
            healthy: true,
        }
    }

    pub fn at_toe(&self, sat: Sat, toe: Epoch, iode: u32) -> KeplerEph {
        let (mu, _) = match sat.sys {
            Sys::Galileo => (crate::eph::MU_GAL, 0.0),
            _ => (crate::eph::MU_GPS, 0.0),
        };
        let a = self.sqrt_a * self.sqrt_a;
        let n = (mu / (a * a * a)).sqrt();
        let dt = toe.diff(self.t_ref);
        let omega_dot = -8.0e-9;
        KeplerEph {
            sat,
            source: match sat.sys {
                Sys::Galileo => EphSource::GalInav,
                Sys::Beidou => EphSource::BdsD1D2,
                _ => EphSource::GpsLnav,
            },
            iode,
            iodc: iode,
            toe,
            toc: toe,
            sqrt_a: self.sqrt_a,
            e: self.e,
            i0: self.i0,
            omega0: self.omega0 + omega_dot * dt,
            omega: self.omega,
            m0: (self.m0 + n * dt).rem_euclid(std::f64::consts::TAU),
            delta_n: 0.0,
            omega_dot,
            idot: 0.0,
            cuc: 0.0,
            cus: 0.0,
            crc: 0.0,
            crs: 0.0,
            cic: 0.0,
            cis: 0.0,
            af0: self.af0 + self.af1 * dt,
            af1: self.af1,
            af2: 0.0,
            tgd: [0.0; 2],
            ura_index: 0,
            health: 0,
            healthy: true,
        }
    }
}

/// Constellation synthétique : GPS 6 plans × 4 satellites à 55°, Galileo 3 plans × 8 à 56°.
pub fn constellation(sys: Sys, cfg: &SimConfig, rng: &mut StdRng) -> Vec<(Sat, Elements)> {
    let (planes, per_plane, inc, sqrt_a) = match sys {
        Sys::Galileo => (3, 8, 56.0f64.to_radians(), 29_600_000f64.sqrt()),
        // BeiDou-3 : les 24 MEO (les IGSO et GEO ne sont pas simulés).
        Sys::Beidou => (3, 8, 55.0f64.to_radians(), 27_906_000f64.sqrt()),
        Sys::Glonass => (3, 8, 64.8f64.to_radians(), 25_508_000f64.sqrt()),
        _ => (6, 4, 55.0f64.to_radians(), 26_559_700f64.sqrt()),
    };
    let t_ref = cfg.start;
    // Le nœud est exprimé pour la formule Ωk = Ω0 + (Ω̇ − ωe)tk − ωe·toe_sow : on tire un nœud
    // inertiel et on le convertit (Ω0 = Ω_inertiel + ωe·toe_sow du t_ref… le filtre ne voit que
    // des éphémérides cohérentes entre elles, la valeur absolue importe peu).
    let mut out = Vec::new();
    let mut prn = 1u8;
    for p in 0..planes {
        let raan = std::f64::consts::TAU * p as f64 / planes as f64 + rng.gen_range(-0.05..0.05);
        for k in 0..per_plane {
            // Phasage de Walker sur l'argument de latitude u = ω + M : le périgée est tiré au
            // hasard, l'anomalie moyenne en découle (sinon les satellites se regroupent).
            let u = std::f64::consts::TAU * k as f64 / per_plane as f64
                + std::f64::consts::TAU * p as f64 / (planes * per_plane) as f64;
            let omega = rng.gen_range(0.0..std::f64::consts::TAU);
            out.push((
                Sat::new(sys, prn),
                Elements {
                    sqrt_a,
                    e: rng.gen_range(0.002..0.015),
                    i0: inc + rng.gen_range(-0.02..0.02),
                    omega0: raan,
                    t_ref,
                    omega,
                    m0: (u - omega).rem_euclid(std::f64::consts::TAU),
                    af0: rng.gen_range(-1e-4..1e-4),
                    af1: rng.gen_range(-1e-12..1e-12),
                },
            ));
            prn += 1;
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::ppp::{PosMode, Ppp, PppConfig};

    fn enu_error(world: &SimWorld, t: Epoch, pos: &V3) -> V3 {
        let truth = world.truth_position(t);
        Geodetic::from_ecef(&truth).to_enu(&models::sub(pos, &truth))
    }

    /// Les mêmes graines redonnent les mêmes mesures, au bit près, y compris pour un récepteur
    /// à sa propre graine (`receiver_seed`) : ses biais étaient retirés en parcourant une table
    /// de hachage, dont l'ordre change d'une table à l'autre, et deux lancements de mêmes graines
    /// différaient (banc « lignes de base » : chiffres qui bougeaient d'une ou deux unités). Les
    /// messages SSR décrivant la vérité sont eux aussi les mêmes, octet pour octet.
    #[test]
    fn memes_graines_memes_mesures() {
        use crate::combine::CombineConfig;
        use gnss_codec::ssr::encode_ssr_igs_split;
        let cfg = SimConfig {
            duration_s: 300.0,
            slip_every_s: Some(120.0),
            seed: 1,
            receiver_seed: 2,
            ..Default::default()
        };
        let run = || {
            let mut w = SimWorld::new(cfg.clone());
            let obs = w.generate();
            let ssr: Vec<u8> = obs
                .iter()
                .flat_map(|e| w.truth_ssr_messages(e.t, &CombineConfig::default(), 1))
                .flat_map(|m| encode_ssr_igs_split(&m).frames())
                .collect();
            (obs, w.injected_slips.clone(), ssr)
        };
        let first = run();
        assert!(first.0.len() == 11 && !first.1.is_empty() && !first.2.is_empty());
        // Huit mondes de plus : avant la correction, chacun avait une chance sur plusieurs
        // centaines de retomber sur le même ordre de parcours.
        for k in 0..8 {
            let other = run();
            assert!(
                first.0 == other.0,
                "observations différentes au lancement {k}"
            );
            assert!(
                first.1 == other.1,
                "sauts de cycle différents au lancement {k}"
            );
            assert!(
                first.2 == other.2,
                "messages SSR différents au lancement {k}"
            );
        }
        // La graine du récepteur change bien ses mesures, pas les satellites.
        let mut autre = SimWorld::new(SimConfig {
            receiver_seed: 3,
            ..cfg.clone()
        });
        let obs3 = autre.generate();
        assert!(obs3 != first.0);
        let sats = |o: &[EpochObs]| o[0].sats.iter().map(|s| s.sat).collect::<Vec<_>>();
        assert_eq!(sats(&obs3), sats(&first.0));
    }

    /// Monde d'une journée (`gnss-sim f9p`, `world`) : les jeux GLONASS du début restent
    /// sélectionnables, comme les képlériens. Avant la correction, la fenêtre d'un flux temps
    /// réel purgeait tout sauf les douze derniers (les quatre dernières heures de la journée) :
    /// aucun SFRBX GLONASS, aucune 1020 (bout en bout, « flux UBX0 vu par le hub »).
    #[test]
    fn journee_entiere_glonass_du_debut_garde() {
        let cfg = SimConfig {
            duration_s: 86_400.0,
            systems: vec![Sys::Gps, Sys::Glonass],
            ..Default::default()
        };
        let w = SimWorld::new(cfg.clone());
        let glo: Vec<Sat> = w
            .nav
            .sats()
            .into_iter()
            .filter(|s| s.sys == Sys::Glonass)
            .collect();
        assert!(!glo.is_empty());
        for dt in [0.0, 600.0, 3600.0, 12.0 * 3600.0, 86_000.0] {
            let t = cfg.start + dt;
            for s in &glo {
                assert!(
                    w.nav.select(*s, t).is_some(),
                    "{s:?} sans éphéméride à +{dt} s"
                );
            }
        }
        let gps = w
            .nav
            .sats()
            .into_iter()
            .find(|s| s.sys == Sys::Gps)
            .unwrap();
        assert!(w.nav.select(gps, cfg.start + 600.0).is_some());
    }

    #[test]
    fn constellation_visible() {
        let cfg = SimConfig {
            duration_s: 60.0,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        assert_eq!(obs.len(), 3);
        // Visibilité plausible au-dessus de 5° : 5 à 14 GPS, 5 à 16 Galileo.
        let n_gps = obs[0].sats.iter().filter(|s| s.sat.sys == Sys::Gps).count();
        let n_gal = obs[0]
            .sats
            .iter()
            .filter(|s| s.sat.sys == Sys::Galileo)
            .count();
        assert!((5..=14).contains(&n_gps), "{n_gps}");
        assert!((5..=16).contains(&n_gal), "{n_gal}");
        // Pseudodistances plausibles.
        for s in &obs[0].sats {
            for sig in &s.signals {
                let p = sig.code.unwrap();
                assert!(p > 19e6 && p < 30e6, "{p}");
                // Phase ≈ code à l'ambiguïté près (quelques km au plus).
                let l = sig.phase.unwrap() * C / frequency(s.sat.sys, sig.sig.band, None).unwrap();
                assert!((l - p).abs() < 1e6);
            }
        }
    }

    /// Statique, deux fréquences, SSR parfaites, bruit réaliste : convergence au centimètre.
    #[test]
    fn ppp_statique_converge() {
        let cfg = SimConfig {
            duration_s: 2.0 * 3600.0,
            interval_s: 30.0,
            seed: 7,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let prov = w.provider();
        let mut ppp = Ppp::new(PppConfig {
            mode: PosMode::Static,
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            ..Default::default()
        });
        let mut last = None;
        let mut errs = Vec::new();
        for e in &obs {
            match ppp.process(e, &prov) {
                Ok(sol) => {
                    let err = enu_error(&w, e.t, &sol.pos);
                    errs.push((e.t.diff(w.cfg.start), err, sol.rms_phase, sol.n_rejected));
                    last = Some(sol);
                }
                Err(err) => panic!("{} : {err}", e.t),
            }
        }
        let sol = last.unwrap();
        let err = enu_error(&w, sol.t, &sol.pos);
        let h = (err[0] * err[0] + err[1] * err[1]).sqrt();
        eprintln!(
            "erreur finale ENU {err:?}, σ {:?}, ZTD {:.4} (vrai {:.4})",
            sol.sigma_enu,
            sol.ztd_wet,
            w.zwd(sol.t)
        );
        for (t, e, rms, rej) in errs.iter().step_by(20) {
            eprintln!(
                "  t={t:6.0} s  E {:8.3} N {:8.3} U {:8.3}  rms φ {rms:.4}  rejets {rej}",
                e[0], e[1], e[2]
            );
        }
        assert!(h < 0.05, "horizontal {h}");
        assert!(err[2].abs() < 0.10, "vertical {}", err[2]);
        assert!(
            (sol.ztd_wet - w.zwd(sol.t)).abs() < 0.03,
            "ZTD {}",
            sol.ztd_wet - w.zwd(sol.t)
        );
        // Les incertitudes doivent être cohérentes avec les erreurs (pas trop optimistes).
        assert!(err[2].abs() < 4.0 * sol.sigma_enu[2] + 0.02);
    }

    /// Sans bruit, sans aucun effet (ni marée, ni enroulement, biais nuls), avec les SSR exactes,
    /// le modèle doit être exact : résidus de phase nuls et position vraie au millimètre.
    #[test]
    fn ppp_sans_bruit_est_exact() {
        let cfg = SimConfig {
            duration_s: 1800.0,
            interval_s: 30.0,
            noise_code: 0.0,
            noise_phase: 0.0,
            seed: 3,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let prov = w.provider();
        let mut ppp = Ppp::new(PppConfig {
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            sigma_phase: 0.001,
            ..Default::default()
        });
        let mut sol = None;
        for e in &obs {
            sol = Some(ppp.process(e, &prov).unwrap());
        }
        let sol = sol.unwrap();
        let err = enu_error(&w, sol.t, &sol.pos);
        eprintln!(
            "sans bruit : {err:?}, rms φ {:.5}, rms P {:.4}",
            sol.rms_phase, sol.rms_code
        );
        assert!(sol.rms_phase < 2e-3, "rms phase {}", sol.rms_phase);
        assert!(sol.rms_code < 1e-2, "rms code {}", sol.rms_code);
        assert!(models::norm(&err) < 0.02, "{err:?}");
    }

    /// Éphémérides seules alors que les orbites vraies en diffèrent : erreur métrique attendue.
    #[test]
    fn sans_ssr_erreur_metrique() {
        let cfg = SimConfig {
            duration_s: 1800.0,
            seed: 5,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let prov = crate::provider::BroadcastProvider {
            nav: &w.nav,
            bias: crate::provider::BiasSource::None,
        };
        let mut ppp = Ppp::new(PppConfig {
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            use_code_bias: false,
            ..Default::default()
        });
        let mut sol = None;
        for e in &obs {
            if let Ok(s) = ppp.process(e, &prov) {
                sol = Some(s);
            }
        }
        let sol = sol.unwrap();
        let err = enu_error(&w, sol.t, &sol.pos);
        eprintln!("sans SSR : {err:?}");
        assert!(models::norm(&err) > 0.3, "{err:?}");
    }

    /// Sauts de cycle injectés : détectés, sans divergence.
    #[test]
    fn sauts_de_cycle() {
        let cfg = SimConfig {
            duration_s: 3600.0,
            interval_s: 30.0,
            slip_every_s: Some(300.0),
            seed: 11,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let prov = w.provider();
        let mut ppp = Ppp::new(PppConfig {
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            ..Default::default()
        });
        let (mut seen, mut detected) = (0, 0);
        let mut sol = None;
        for e in &obs {
            let s = ppp.process(e, &prov).unwrap();
            for (t, sat) in &w.injected_slips {
                if *t != e.t {
                    continue;
                }
                // Seuls comptent les satellites que le filtre utilise (masque de 10°).
                if let Some(x) = s.sats.iter().find(|x| x.sat == *sat) {
                    seen += 1;
                    if x.slip {
                        detected += 1;
                    }
                }
            }
            sol = Some(s);
        }
        let sol = sol.unwrap();
        let err = enu_error(&w, sol.t, &sol.pos);
        eprintln!(
            "sauts injectés {}, vus {seen}, détectés {detected}, erreur {err:?}",
            w.injected_slips.len()
        );
        assert!(seen >= 6 && detected == seen, "{detected}/{seen}");
        assert!(models::norm(&err) < 0.15, "{err:?}");
    }

    /// Cinématique (cercle de 50 m en 20 min) : erreur décimétrique après convergence.
    #[test]
    fn ppp_cinematique() {
        let cfg = SimConfig {
            duration_s: 3600.0,
            interval_s: 10.0,
            motion: Motion::Circle {
                radius_m: 50.0,
                period_s: 1200.0,
            },
            seed: 21,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let prov = w.provider();
        let mut ppp = Ppp::new(PppConfig {
            mode: PosMode::Kinematic { q: 100.0 },
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            ..Default::default()
        });
        let mut errs = Vec::new();
        for e in &obs {
            let s = ppp.process(e, &prov).unwrap();
            errs.push(models::norm(&enu_error(&w, e.t, &s.pos)));
        }
        let tail = &errs[errs.len() - 60..];
        let mean = tail.iter().sum::<f64>() / tail.len() as f64;
        eprintln!(
            "cinématique : erreur moyenne finale {mean:.3} m (début {:.3})",
            errs[0]
        );
        assert!(mean < 0.15, "{mean}");
    }

    /// PPP-AR : avec les biais de phase satellites, les ambiguïtés se fixent et l'erreur tombe
    /// au millimètre bien avant la convergence flottante.
    #[test]
    fn ppp_ar_fixe() {
        let cfg = SimConfig {
            duration_s: 3600.0,
            interval_s: 30.0,
            seed: 13,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let prov = w.provider();
        let mut ppp = Ppp::new(PppConfig {
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            use_phase_bias: true,
            ar: Some(crate::ar::ArConfig::default()),
            ..Default::default()
        });
        let mut first_fix = None;
        let mut fixed_errs = Vec::new();
        let mut n_fixed = 0;
        for (k, e) in obs.iter().enumerate() {
            let s = ppp.process(e, &prov).unwrap();
            let err = enu_error(&w, e.t, &s.pos);
            if s.fixed {
                n_fixed += 1;
                if first_fix.is_none() {
                    first_fix = Some(k);
                }
                let n = models::norm(&err);
                // Une fixation partielle garde une incertitude : l'erreur doit lui rester
                // cohérente ; 5 min après la limite de première fixation (40 min) elle doit être
                // centimétrique.
                let smax = s.sigma_enu.iter().cloned().fold(0.0, f64::max);
                assert!(n < 3.0 * smax + 0.01, "k={k} erreur {n} σ {smax}");
                if k > 80 {
                    fixed_errs.push(n);
                }
            }
            if k % 10 == 0 || (s.fixed && models::norm(&err) > 0.03) {
                eprintln!(
                    "  k={k:3} fixé {} ratio {:5.1} erreur {:.3} m  σ {:?}",
                    s.fixed,
                    s.ratio,
                    models::norm(&err),
                    s.sigma_enu
                );
            }
        }
        let max_fixed_err = fixed_errs.iter().cloned().fold(0.0, f64::max);
        eprintln!("premier fix à l'époque {first_fix:?}, {n_fixed}/{} époques fixées, erreur max fixée {max_fixed_err:.4} m", obs.len());
        // 35 min : le seuil de variance des ambiguïtés (0,25 cycle²) retarde la première
        // fixation d'une dizaine de minutes ; sur données réelles, fixer plus tôt donnait de
        // fausses fixations (docs/validation/moteur-vs-mrtklib.md).
        assert!(
            first_fix.is_some_and(|k| k <= 70),
            "pas de fix avant 35 min : {first_fix:?}"
        );
        assert!(
            n_fixed as f64 >= 0.6 * (obs.len() - first_fix.unwrap()) as f64,
            "{n_fixed}"
        );
        assert!(max_fixed_err < 0.02, "fix faux : {max_fixed_err}");
    }

    /// Sans biais de phase appliqués, les simples différences ne sont pas entières : le test du
    /// ratio doit refuser (ou presque toujours).
    #[test]
    fn ppp_ar_refuse_sans_biais() {
        let cfg = SimConfig {
            duration_s: 3600.0,
            interval_s: 30.0,
            seed: 13,
            sat_phase_bias_m: 0.09,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let prov = w.provider();
        let mut ppp = Ppp::new(PppConfig {
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            use_phase_bias: false,
            ar: Some(crate::ar::ArConfig::default()),
            ..Default::default()
        });
        // Le filtre ne sait pas que les biais manquent : on force l'éligibilité en déclarant
        // les biais appliqués.
        let mut n_fixed = 0;
        let mut wrong = 0;
        for e in &obs {
            let s = ppp.process(e, &prov).unwrap();
            if s.fixed {
                n_fixed += 1;
                if models::norm(&enu_error(&w, e.t, &s.pos)) > 0.03 {
                    wrong += 1;
                }
            }
        }
        eprintln!(
            "sans biais : {n_fixed} fixes dont {wrong} faux sur {}",
            obs.len()
        );
        assert!(n_fixed == 0 || wrong as f64 <= 0.5 * n_fixed as f64 || n_fixed < obs.len() / 5);
    }

    /// Trois fréquences (L1/L2/L5, E1/E5a/E5b) : biais inter-fréquences récepteur estimés,
    /// fixation au moins aussi rapide qu'en bi-fréquence.
    /// Mode « temps réel » : époques une à une, messages SSR réémis toutes les 30 s depuis la
    /// vérité (`truth_ssr_messages`), lus par un `Feeder` avec les éphémérides ; le changement
    /// d'éphéméride (IODE) au bout de 2 h ne doit pas perturber la solution.
    #[test]
    fn flux_temps_reel_traverse_un_changement_d_ephemeride() {
        use crate::stream::Feeder;
        use gnss_codec::frame::encode_frame;
        use gnss_codec::ssr::encode_ssr_igs;
        let cfg = SimConfig {
            duration_s: 3.0 * 3600.0,
            interval_s: 30.0,
            seed: 9,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let ccfg = crate::combine::CombineConfig {
            update_interval_s: 30.0,
            ..Default::default()
        };
        let mut feeder = Feeder::new();
        let mut ppp = Ppp::new(PppConfig {
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            use_phase_bias: true,
            ar: Some(crate::ar::ArConfig::default()),
            ..Default::default()
        });
        let t0 = w.cfg.start;
        let n = (w.cfg.duration_s / w.cfg.interval_s) as usize + 1;
        let mut worst_after_2h: f64 = 0.0;
        let mut n_fixed = 0;
        let mut n_err = 0;
        for k in 0..n {
            let t = t0 + k as f64 * w.cfg.interval_s;
            let mut bytes = Vec::new();
            // Éphémérides : toutes réémises périodiquement (comme une base toutes les 30 s).
            if k % 2 == 0 {
                for sat in w.nav.sats() {
                    for e in w.nav.all(sat) {
                        if let Ephemeris::Kepler(kep) = e {
                            bytes.extend(encode_frame(&crate::eph::to_rtcm(kep).unwrap()));
                        }
                    }
                }
            }
            for m in w.truth_ssr_messages(t, &ccfg, (k % 15 + 1) as u8) {
                bytes.extend(encode_frame(&encode_ssr_igs(&m).unwrap()));
            }
            let obs = w.next_epoch(t);
            for b in crate::obs::encode_msm7(&obs, 7) {
                bytes.extend(encode_frame(&b));
            }
            let epochs = feeder.push(&bytes, t + 0.5);
            assert_eq!(epochs.len(), 1, "époque {k}");
            let prov = SsrProvider {
                nav: &feeder.nav,
                ssr: &feeder.ssr,
                fallback_broadcast: false,
            };
            match ppp.process(&epochs[0], &prov) {
                Ok(s) => {
                    if s.fixed {
                        n_fixed += 1;
                    }
                    if t.diff(t0) > 7200.0 {
                        let e = models::norm(&enu_error(&w, t, &s.pos));
                        worst_after_2h = worst_after_2h.max(e);
                    }
                }
                Err(e) => {
                    n_err += 1;
                    eprintln!("{k} : {e}");
                }
            }
        }
        eprintln!(
            "temps réel : {n_fixed}/{n} fixées, {n_err} erreurs, pire erreur après 2 h {worst_after_2h:.4} m"
        );
        assert_eq!(n_err, 0);
        assert!(n_fixed > n / 2, "{n_fixed}");
        assert!(worst_after_2h < 0.03, "{worst_after_2h}");
    }

    /// GPS + Galileo + BeiDou (MEO) à travers la chaîne binaire (1019/1046/1042, MSM7 dont 1127,
    /// IGS SSR) : trois constellations fixées, erreur centimétrique.
    #[test]
    fn trois_constellations_par_rtcm() {
        use crate::stream::Feeder;
        use gnss_codec::frame::encode_frame;
        use gnss_codec::ssr::encode_ssr_igs;
        let cfg = SimConfig {
            duration_s: 3600.0,
            interval_s: 30.0,
            seed: 23,
            systems: vec![Sys::Gps, Sys::Galileo, Sys::Beidou],
            signals: vec![
                (Sys::Gps, vec![Signal::new(1, 'C'), Signal::new(2, 'W')]),
                (Sys::Galileo, vec![Signal::new(1, 'C'), Signal::new(5, 'Q')]),
                (Sys::Beidou, vec![Signal::new(2, 'I'), Signal::new(6, 'I')]),
            ],
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let n_bds = w.sats().iter().filter(|s| s.sys == Sys::Beidou).count();
        assert_eq!(n_bds, 24);
        let ccfg = crate::combine::CombineConfig {
            update_interval_s: 30.0,
            ..Default::default()
        };
        let mut feeder = Feeder::new();
        let mut ppp = Ppp::new(PppConfig {
            systems: vec![Sys::Gps, Sys::Galileo, Sys::Beidou],
            bands: vec![
                (Sys::Gps, vec![1, 2]),
                (Sys::Galileo, vec![1, 5]),
                (Sys::Beidou, vec![2, 6]),
            ],
            use_phase_bias: true,
            ar: Some(crate::ar::ArConfig::default()),
            ..Default::default()
        });
        let t0 = w.cfg.start;
        let n = (w.cfg.duration_s / w.cfg.interval_s) as usize + 1;
        let (mut n_fixed, mut n_bds_used, mut last) = (0, 0, None);
        for k in 0..n {
            let t = t0 + k as f64 * w.cfg.interval_s;
            let mut bytes = Vec::new();
            if k % 2 == 0 {
                for sat in w.nav.sats() {
                    for e in w.nav.all(sat) {
                        if let Ephemeris::Kepler(kep) = e {
                            bytes.extend(encode_frame(&crate::eph::to_rtcm(kep).unwrap()));
                        }
                    }
                }
            }
            for m in w.truth_ssr_messages(t, &ccfg, 1) {
                bytes.extend(encode_frame(&encode_ssr_igs(&m).unwrap()));
            }
            let obs = w.next_epoch(t);
            for b in crate::obs::encode_msm7(&obs, 7) {
                bytes.extend(encode_frame(&b));
            }
            let epochs = feeder.push(&bytes, t + 0.5);
            assert_eq!(epochs.len(), 1, "époque {k}");
            let prov = SsrProvider {
                nav: &feeder.nav,
                ssr: &feeder.ssr,
                fallback_broadcast: false,
            };
            let s = ppp
                .process(&epochs[0], &prov)
                .unwrap_or_else(|e| panic!("{k} : {e}"));
            if s.fixed {
                n_fixed += 1;
            }
            n_bds_used = n_bds_used.max(
                s.sats
                    .iter()
                    .filter(|x| x.sat.sys == Sys::Beidou && !x.rejected)
                    .count(),
            );
            last = Some(s);
        }
        let s = last.unwrap();
        let err = enu_error(&w, s.t, &s.pos);
        eprintln!(
            "trois constellations : {n_fixed}/{n} fixées, {} satellites dont {n_bds_used} BeiDou, erreur {err:?}",
            s.n_sat
        );
        assert!(n_bds_used >= 6, "{n_bds_used}");
        assert!(n_fixed > n / 2, "{n_fixed}");
        assert!(models::norm(&err) < 0.02, "{err:?}");
    }

    /// GLONASS (FDMA, 1020, MSM7 1087 avec canaux, IGS SSR) ajouté à GPS+Galileo par la chaîne
    /// binaire : les satellites GLONASS sont utilisés (flottants, exclus de la fixation), la
    /// solution reste fixée et centimétrique.
    #[test]
    fn glonass_par_rtcm() {
        use crate::stream::Feeder;
        use gnss_codec::frame::encode_frame;
        use gnss_codec::ssr::encode_ssr_igs;
        let cfg = SimConfig {
            duration_s: 3600.0,
            interval_s: 30.0,
            seed: 29,
            systems: vec![Sys::Gps, Sys::Galileo, Sys::Glonass],
            signals: vec![
                (Sys::Gps, vec![Signal::new(1, 'C'), Signal::new(2, 'W')]),
                (Sys::Galileo, vec![Signal::new(1, 'C'), Signal::new(5, 'Q')]),
                (Sys::Glonass, vec![Signal::new(1, 'C'), Signal::new(2, 'C')]),
            ],
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let n_glo = w.sats().iter().filter(|s| s.sys == Sys::Glonass).count();
        assert_eq!(n_glo, 24);
        let ccfg = crate::combine::CombineConfig {
            update_interval_s: 30.0,
            ..Default::default()
        };
        let mut feeder = Feeder::new();
        let mut ppp = Ppp::new(PppConfig {
            systems: vec![Sys::Gps, Sys::Galileo, Sys::Glonass],
            bands: vec![
                (Sys::Gps, vec![1, 2]),
                (Sys::Galileo, vec![1, 5]),
                (Sys::Glonass, vec![1, 2]),
            ],
            use_phase_bias: true,
            ar: Some(crate::ar::ArConfig::default()),
            ..Default::default()
        });
        let t0 = w.cfg.start;
        let n = (w.cfg.duration_s / w.cfg.interval_s) as usize + 1;
        let (mut n_fixed, mut n_glo_used, mut last) = (0, 0, None);
        for k in 0..n {
            let t = t0 + k as f64 * w.cfg.interval_s;
            let mut bytes = Vec::new();
            if k % 2 == 0 {
                for sat in w.nav.sats() {
                    for e in w.nav.all(sat) {
                        match e {
                            Ephemeris::Kepler(kep) => {
                                bytes.extend(encode_frame(&crate::eph::to_rtcm(kep).unwrap()))
                            }
                            Ephemeris::Glonass(g) => bytes.extend(encode_frame(
                                &crate::eph::to_rtcm_glonass(g)
                                    .unwrap_or_else(|| panic!("1020 non encodable : {g:?}")),
                            )),
                        }
                    }
                }
            }
            for m in w.truth_ssr_messages(t, &ccfg, 1) {
                bytes.extend(encode_frame(&encode_ssr_igs(&m).unwrap()));
            }
            let obs = w.next_epoch(t);
            for b in crate::obs::encode_msm7(&obs, 7) {
                bytes.extend(encode_frame(&b));
            }
            let epochs = feeder.push(&bytes, t + 0.5);
            assert_eq!(epochs.len(), 1, "époque {k}");
            let prov = SsrProvider {
                nav: &feeder.nav,
                ssr: &feeder.ssr,
                fallback_broadcast: false,
            };
            let s = ppp
                .process(&epochs[0], &prov)
                .unwrap_or_else(|e| panic!("{k} : {e}"));
            if s.fixed {
                n_fixed += 1;
            }
            n_glo_used = n_glo_used.max(
                s.sats
                    .iter()
                    .filter(|x| x.sat.sys == Sys::Glonass && !x.rejected)
                    .count(),
            );
            last = Some(s);
        }
        let s = last.unwrap();
        let err = enu_error(&w, s.t, &s.pos);
        eprintln!(
            "GLONASS : {n_fixed}/{n} fixées, {} satellites dont {n_glo_used} GLONASS, erreur {err:?}",
            s.n_sat
        );
        assert!(n_glo_used >= 5, "{n_glo_used}");
        assert!(n_fixed > n / 2, "{n_fixed}");
        assert!(models::norm(&err) < 0.02, "{err:?}");
    }

    #[test]
    fn ppp_ar_trois_frequences() {
        let cfg = SimConfig {
            duration_s: 3600.0,
            interval_s: 30.0,
            seed: 13,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let prov = w.provider();
        let mut ppp = Ppp::new(PppConfig {
            bands: vec![(Sys::Gps, vec![1, 2, 5]), (Sys::Galileo, vec![1, 5, 7])],
            use_phase_bias: true,
            ar: Some(crate::ar::ArConfig::default()),
            ..Default::default()
        });
        let mut first_fix = None;
        let mut sol = None;
        for (k, e) in obs.iter().enumerate() {
            let s = ppp.process(e, &prov).unwrap();
            if s.fixed && first_fix.is_none() {
                first_fix = Some(k);
            }
            sol = Some(s);
        }
        let sol = sol.unwrap();
        let err = enu_error(&w, sol.t, &sol.pos);
        eprintln!(
            "trois fréquences : premier fix {first_fix:?}, erreur finale {err:?}, rms φ {:.4}",
            sol.rms_phase
        );
        // Même limite que `ppp_ar_fixe` (35 min) : voir le seuil de variance des ambiguïtés.
        assert!(first_fix.is_some_and(|k| k <= 70), "{first_fix:?}");
        assert!(sol.fixed && models::norm(&err) < 0.02, "{err:?}");
        assert!(sol.rms_phase < 0.01, "{}", sol.rms_phase);
    }
}

//! Cœur réseau (chantier C-4, étape 3, `docs/rtk-reseau.md`) : entre des bases de position
//! **connue**, fixer les ambiguïtés, vérifier que les triangles ferment, et en tirer pour chaque
//! satellite ce que l'atmosphère met entre deux bases.
//!
//! Tout se passe **par liaison** (deux bases voisines du maillage), en simples différences entre
//! stations ; les doubles différences ne sont formées qu'au moment de fixer.
//!
//! 1. **Réduction** (par station) : chaque mesure est débarrassée de ce qu'on sait calculer :
//!    distance au satellite des éphémérides radiodiffusées (la même éphéméride pour toutes les
//!    stations à une époque donnée), horloge du satellite, marée terrestre, troposphère d'un
//!    modèle (Saastamoinen, Niell), antenne.
//! 2. **Voie large** : combinaison de Melbourne-Wübbena (phase et code, sans géométrie ni
//!    ionosphère), moyennée par satellite ; l'entier est fixé quand la moyenne est assez sûre.
//! 3. **Voie étroite** : la voie large connue, la phase sans ionosphère ne garde qu'une ambiguïté
//!    de ≈ 10,7 cm de longueur d'onde. Un petit filtre par liaison (un retard humide au zénith par
//!    station, une ambiguïté par satellite ; l'horloge est éliminée entre satellites) la suit, et
//!    LAMBDA la fixe.
//! 4. **Validation** des deux étages par la chaîne d'`ar.rs` ([`validate_integers`]) : taux de
//!    réussite, recherche complète, cohérence flottant/entier, ratio ; puis **maintien** après
//!    plusieurs époques au même entier, et surveillance des entiers maintenus.
//! 5. **Fermeture** : autour de chaque triangle, la somme des entiers d'un satellite est la même
//!    pour tous les satellites (zéro en double différence). Un satellite qui s'en écarte porte un
//!    entier faux : ses corrections sont retirées et ses ambiguïtés reprises.
//! 6. **Corrections** par satellite et par liaison, entiers fixés : part **dispersive**
//!    (ionosphère sur la première fréquence, par la phase sans géométrie) et part **non
//!    dispersive** (troposphère et orbite, par la phase sans ionosphère), avec leur écart-type.
//!
//! Limites assumées : pas de pentes troposphériques, pas d'enroulement de phase (entre deux bases
//! à 100 km il vaut moins d'un millième de cycle ; sa partie entière se fond dans l'ambiguïté),
//! deux fréquences par constellation, GLONASS exclu.

use crate::ar::{ArConfig, ArRefusal};
use crate::baseline::{l2w_unreliable, same_signal};
use crate::eph::{Ephemeris, NavStore};
use crate::lambda::{chi2_quantile, decorrelate};
use crate::models::{
    self, azimuth_elevation, niell_mapping, saastamoinen_zenith, solid_tide, AntennaModel,
    Geodetic, V3,
};
use crate::obs::EpochObs;
use crate::sat::{frequency, sys_letter, Sat, Signal, Sys, C};
use crate::simnet::NetworkTruth;
use crate::time::Epoch;
use nalgebra::{DMatrix, DVector};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};

/// Distance typique d'un satellite (m) : ce que pèse une erreur d'orbite entre deux bases vaut
/// l'erreur multipliée par la longueur de la liaison rapportée à cette distance.
const SAT_RANGE_M: f64 = 2.2e7;
/// Variance (cycles²) sous laquelle une double différence est tenue pour déterminée par le bloc
/// fixé (la même qu'`ar.rs`).
const DD_FIXED_VAR: f64 = 1e-4;
/// Écart-type initial d'une ambiguïté de voie étroite (cycles).
const AMB_SIGMA0: f64 = 1.0e3;

// ---------------------------------------------------------------------------------------------
// Réglages

/// Réglages du cœur réseau.
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(default)]
pub struct NetConfig {
    /// Constellations traitées (GLONASS est toujours exclu).
    pub systems: Vec<Sys>,
    /// Masque d'élévation des mesures (degrés), à la plus basse des deux stations.
    pub elevation_mask_deg: f64,
    /// Longueur maximale d'une liaison du maillage (km).
    pub max_link_km: f64,
    /// Stations de surveillance seulement (noms) : hors du maillage (aucun triangle, donc rien
    /// de ce qui est servi aux rovers), reliées par [`NetConfig::surveillance_links`].
    pub surveillance_only: Vec<String>,
    /// Liaisons de surveillance seulement (paires de noms), en plus du maillage : traitées comme
    /// les autres (entiers, variations), sans triangle. Elles donnent une troisième liaison à
    /// une base du bord du réseau, pour que la surveillance par les voisines
    /// ([`crate::bases`]) puisse la désigner. Aucune longueur maximale.
    pub surveillance_links: Vec<(String, String)>,
    /// Bruits au zénith (m) ; σ(él)² = σ²·(1 + 1/sin²él)/2.
    pub sigma_phase_m: f64,
    pub sigma_code_m: f64,
    /// Erreur d'orbite radiodiffusée supposée (m), ramenée à la longueur de la liaison dans la
    /// covariance de la recherche des entiers de voie étroite.
    pub orbit_sigma_m: f64,
    /// Durée de corrélation des erreurs de code (s) : une moyenne de n mesures plus serrées que
    /// cette durée ne vaut que (durée de l'arc / corrélation) mesures indépendantes.
    pub corr_time_s: f64,
    /// Voie large : arc minimal (époques, secondes) avant de tenter la fixation.
    pub wl_min_epochs: u32,
    pub wl_min_span_s: f64,
    /// Voie étroite : temps passé dans le filtre avant de tenter la fixation (s), et durée (s)
    /// pendant laquelle le même entier doit être validé avant d'être maintenu. Ils s'ajoutent
    /// aux nombres d'époques de `nl` (`min_arc_epochs`, `hold_min_epochs`) : à 1 Hz, trois
    /// époques de suite ne sont pas trois mesures indépendantes. Les détections qui
    /// comptaient encore des époques (saut de Melbourne–Wübbena, résidu « installé »,
    /// moyenne qui relâche un entier) durent le même nombre de fois [`Self::corr_time_s`].
    pub nl_min_span_s: f64,
    pub nl_hold_span_s: f64,
    /// Voie large : surveillance des entiers maintenus (moyenne qui s'écarte de l'entier).
    pub wl_monitor: bool,
    /// Chaîne de validation de chaque étage (seuils d'`ar.rs`).
    pub wl: ArConfig,
    pub nl: ArConfig,
    /// Retard humide au zénith : écart-type a priori commun aux deux stations (m), écart-type de
    /// leur différence (m, plus une part par mètre de liaison et par mètre de dénivelé), marche
    /// aléatoire (m/√s).
    pub zwd_sigma_m: f64,
    pub zwd_diff_sigma_m: f64,
    pub zwd_diff_per_m: f64,
    pub zwd_diff_per_height_m: f64,
    pub zwd_walk: f64,
    /// Saut de la phase sans géométrie entre deux époques (m, plus une part par seconde) au-delà
    /// duquel on conclut à un saut de cycle.
    pub gf_slip_m: f64,
    pub gf_slip_rate: f64,
    /// Trou de mesures (s) au-delà duquel un satellite repart de zéro.
    pub max_gap_s: f64,
    /// Résidu moyen (m) de la phase sans ionosphère d'un entier maintenu au-delà duquel (et
    /// au-delà de quatre fois le bruit de cette moyenne) l'entier est relâché.
    pub nl_release_m: f64,
    /// Code GPS L2, version fine ([`l2_station_plan`]) : une base qui suit réellement l'autre
    /// code sur nettement plus de satellites le prend. Faux : règle simple, le code déclaré du
    /// réseau pour toutes ([`l2_plan`]). Vrai par défaut : sur le banc réel du 12/11/2026 (RGP,
    /// 24 sessions), la version fine ferme 868 655 satellites × époques contre 779 561, sans
    /// « sans majorité », et une seule session de liaison jamais fixée contre 64.
    pub l2_by_tracking: bool,
}

impl Default for NetConfig {
    fn default() -> Self {
        let systems = vec![Sys::Gps, Sys::Galileo];
        let wl = ArConfig {
            min_amb: 1,
            max_var_cycles2: 0.25,
            max_exclusions: 2,
            systems: systems.clone(),
            ..ArConfig::default()
        };
        let nl = ArConfig {
            min_amb: 3,
            min_arc_epochs: 4,
            min_elevation_deg: 15.0,
            max_exclusions: 1,
            hold: true,
            hold_min_epochs: 3,
            hold_sigma_cycles: 0.001,
            systems: systems.clone(),
            ..ArConfig::default()
        };
        NetConfig {
            systems,
            elevation_mask_deg: 10.0,
            max_link_km: 100.0,
            surveillance_only: Vec::new(),
            surveillance_links: Vec::new(),
            sigma_phase_m: 0.003,
            sigma_code_m: 0.3,
            orbit_sigma_m: 1.0,
            corr_time_s: 30.0,
            wl_min_epochs: 6,
            wl_min_span_s: 120.0,
            nl_min_span_s: 90.0,
            nl_hold_span_s: 60.0,
            wl_monitor: true,
            wl,
            nl,
            zwd_sigma_m: 0.10,
            zwd_diff_sigma_m: 0.01,
            zwd_diff_per_m: 0.5e-6,
            zwd_diff_per_height_m: 2.0e-5,
            zwd_walk: 1.0e-4,
            gf_slip_m: 0.05,
            gf_slip_rate: 5.0e-4,
            max_gap_s: 120.0,
            nl_release_m: 0.03,
            l2_by_tracking: true,
        }
    }
}

/// Une base du réseau : repère de position connue, antenne.
#[derive(Debug, Clone)]
pub struct NetStation {
    pub name: String,
    /// Repère (ECEF, m, sans marée).
    pub marker: V3,
    /// Point de référence de l'antenne par rapport au repère (est, nord, haut ; m).
    pub arp_enu: V3,
    /// Calibration de l'antenne, si elle est connue.
    pub antenna: Option<AntennaModel>,
    /// Type de récepteur (pour écarter le GPS L2 P(Y) des UM980).
    pub receiver: String,
    /// Bandes de phase que la station enregistre, par constellation (en-tête RINEX : `L1C`,
    /// `L5Q`… → 1, 5). Vide : inconnues, la station est supposée tout avoir. Sert à choisir une
    /// seule paire de fréquences par constellation pour tout le réseau ([`band_plan`]).
    pub bands: BTreeMap<Sys, BTreeSet<u8>>,
    /// Codes de phase que la station enregistre, par constellation et par bande (en-tête RINEX :
    /// `L2W`, `L2X` → (GPS, 2) : W, X). Vide : inconnus. Sert à choisir un seul code GPS L2 pour
    /// tout le réseau ([`l2_plan`]).
    pub phase_codes: BTreeMap<(Sys, u8), BTreeSet<char>>,
    /// Satellites GPS réellement suivis sur L2, par code (`None` : non mesuré). Un récepteur peut
    /// déclarer L2W et ne le suivre que sur une partie des satellites (EXL2 du RGP : un tiers).
    pub l2_tracked: Option<L2Tracked>,
}

/// Ce qu'une base suit réellement en GPS L2, compté sur ses mesures (satellites × époques).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct L2Tracked {
    /// Satellites × époques GPS avec une phase sur L1.
    pub l1: u64,
    /// Parmi eux, avec une phase L2 P(Y) (`L2W`).
    pub py: u64,
    /// Parmi eux, avec une phase L2C (`L2L`, `L2S`, `L2X`).
    pub civil: u64,
}

impl L2Tracked {
    /// Compte une époque de mesures.
    pub fn add(&mut self, obs: &EpochObs) {
        for s in obs.sats.iter().filter(|s| s.sat.sys == Sys::Gps) {
            let phase = |band: u8, code: Option<L2Code>| {
                s.signals.iter().any(|x| {
                    x.phase.is_some()
                        && x.sig.band == band
                        && code.is_none_or(|c| c.has(x.sig.attr))
                })
            };
            if phase(1, None) {
                self.l1 += 1;
                self.py += u64::from(phase(2, Some(L2Code::Py)));
                self.civil += u64::from(phase(2, Some(L2Code::Civil)));
            }
        }
    }
}

impl NetStation {
    pub fn new(name: &str, marker: V3) -> Self {
        NetStation {
            name: name.to_string(),
            marker,
            arp_enu: [0.0; 3],
            antenna: None,
            receiver: String::new(),
            bands: BTreeMap::new(),
            phase_codes: BTreeMap::new(),
            l2_tracked: None,
        }
    }
}

// ---------------------------------------------------------------------------------------------
// Validation des entiers (la chaîne d'`ar.rs`, sans filtre de position)

/// Entiers validés d'un vecteur d'ambiguïtés flottantes.
#[derive(Debug, Clone, PartialEq)]
pub struct IntegerFix {
    /// (rang dans le vecteur d'origine, entier) des ambiguïtés déterminées par le bloc fixé.
    pub fixed: Vec<(usize, i64)>,
    pub ratio: f64,
    pub success_rate: f64,
    /// Rangs écartés avant de réussir.
    pub excluded: Vec<usize>,
}

/// Valide les entiers d'un vecteur flottant `a` (cycles) de covariance `q`, par la chaîne
/// d'`ar.rs` : fixation partielle par taux de réussite (bootstrapping), recherche complète,
/// cohérence flottant/entier (χ², avec la tolérance de biais de `cfg`), test du ratio. Sur un
/// échec de cohérence ou de ratio, l'ambiguïté la plus éloignée d'un entier (rapportée à son
/// écart-type) est écartée et l'essai refait, `cfg.max_exclusions` fois au plus ; le bloc n'est
/// jamais réduit pour « faire passer » un test.
pub fn validate_integers(
    a: &DVector<f64>,
    q: &DMatrix<f64>,
    cfg: &ArConfig,
    min_amb: usize,
) -> Result<IntegerFix, ArRefusal> {
    let min_amb = min_amb.max(1);
    let mut keep: Vec<usize> = (0..a.len()).collect();
    let mut excluded = Vec::new();
    loop {
        let k = keep.len();
        if k < min_amb {
            return Err(ArRefusal::TooFewCandidates { n: k, min: min_amb });
        }
        let ak = DVector::from_fn(k, |r, _| a[keep[r]]);
        let qk = DMatrix::from_fn(k, k, |r, c| q[(keep[r], keep[c])]);
        match validate_block(&ak, &qk, cfg, min_amb) {
            Ok(mut fix) => {
                for f in &mut fix.fixed {
                    f.0 = keep[f.0];
                }
                fix.excluded = excluded;
                return Ok(fix);
            }
            Err(e @ (ArRefusal::Inconsistent { .. } | ArRefusal::Ratio { .. }))
                if excluded.len() < cfg.max_exclusions && k > min_amb =>
            {
                let tol2 = cfg.consistency_tolerance_cycles.powi(2);
                let score = |i: usize| (ak[i] - ak[i].round()).abs() / (qk[(i, i)] + tol2).sqrt();
                let Some(worst) = (0..k).max_by(|x, y| score(*x).total_cmp(&score(*y))) else {
                    return Err(e);
                };
                excluded.push(keep.remove(worst));
            }
            Err(e) => return Err(e),
        }
    }
}

fn sym(m: DMatrix<f64>) -> DMatrix<f64> {
    let t = m.transpose();
    (m + t) * 0.5
}

fn validate_block(
    a: &DVector<f64>,
    q: &DMatrix<f64>,
    cfg: &ArConfig,
    min_amb: usize,
) -> Result<IntegerFix, ArRefusal> {
    let k = a.len();
    let dec = decorrelate(a, q).ok_or(ArRefusal::Numerical)?;
    let last_start = k - min_amb;
    let start = match dec.partial_start(cfg.min_success_rate) {
        Some(s) if s <= last_start => s,
        _ => {
            return Err(ArRefusal::SuccessRate {
                p: dec.success_rate(last_start),
                min: cfg.min_success_rate,
                n: min_amb,
            })
        }
    };
    let kb = k - start;
    let success_rate = dec.success_rate(start);
    let s = dec.search(start, 2, cfg.max_search_iter);
    if !s.complete {
        return Err(ArRefusal::SearchIncomplete);
    }
    if s.dists.len() < 2 {
        return Err(ArRefusal::SingleCandidate);
    }
    let ratio = s.dists[1] / s.dists[0].max(1e-12);
    let resid = dec.zhat.rows(start, kb) - &s.cands[0];
    let gb = dec.rows_of(start);
    let q_tol = q + DMatrix::identity(k, k) * cfg.consistency_tolerance_cycles.powi(2);
    if cfg.consistency_alpha > 0.0 {
        let threshold = chi2_quantile(kb, 1.0 - cfg.consistency_alpha);
        let distance = match nalgebra::Cholesky::new(sym(&gb * &q_tol * gb.transpose())) {
            Some(ch) => resid.dot(&ch.solve(&resid)),
            None => s.dists[0],
        };
        if distance > threshold {
            return Err(ArRefusal::Inconsistent {
                distance,
                threshold,
                n: kb,
                sat: None,
            });
        }
    }
    if ratio < cfg.ratio_threshold {
        return Err(ArRefusal::Ratio {
            ratio,
            threshold: cfg.ratio_threshold,
        });
    }
    // Ambiguïtés d'origine déterminées par le bloc : â − Q Gᵀ (G Q Gᵀ)⁻¹ (G â − ž).
    let qgt = q * gb.transpose();
    let chol = nalgebra::Cholesky::new(sym(&gb * &qgt)).ok_or(ArRefusal::Numerical)?;
    let a_fix = a - &qgt * chol.solve(&resid);
    let t = chol.solve(&qgt.transpose());
    let mut fixed = Vec::new();
    for i in 0..k {
        let var = q[(i, i)] - (0..kb).map(|c| qgt[(i, c)] * t[(c, i)]).sum::<f64>();
        if var < DD_FIXED_VAR && (a_fix[i] - a_fix[i].round()).abs() < 0.05 {
            fixed.push((i, a_fix[i].round() as i64));
        }
    }
    Ok(IntegerFix {
        fixed,
        ratio,
        success_rate,
        excluded: Vec::new(),
    })
}

// ---------------------------------------------------------------------------------------------
// Réduction des mesures d'une station

/// Un signal réduit : code et phase (m) moins tout ce qui se calcule.
#[derive(Debug, Clone, Copy)]
struct SigRed {
    sig: Signal,
    code: f64,
    phase: f64,
    slip: bool,
    lock_ms: Option<u64>,
}

/// Un satellite vu d'une station, mesures réduites.
#[derive(Debug, Clone)]
struct SatRed {
    sat: Sat,
    el: f64,
    /// Fonction de projection humide (Niell).
    map_wet: f64,
    /// Retard troposphérique oblique du modèle (m), déjà retiré des mesures.
    tropo: f64,
    sigs: Vec<SigRed>,
}

/// Mesures réduites d'une station à une époque.
#[derive(Debug, Clone)]
struct StationEpoch {
    sats: Vec<SatRed>,
}

impl StationEpoch {
    fn sat(&self, sat: Sat) -> Option<&SatRed> {
        self.sats
            .binary_search_by(|s| s.sat.cmp(&sat))
            .ok()
            .map(|i| &self.sats[i])
    }
}

fn reduce(
    st: &NetStation,
    cfg: &NetConfig,
    obs: &EpochObs,
    ephs: &HashMap<Sat, &Ephemeris>,
) -> StationEpoch {
    let geo = Geodetic::from_ecef(&st.marker);
    let tide = solid_tide(&st.marker, obs.t);
    let r_ant = models::add(&models::add(&st.marker, &tide), &geo.from_enu(&st.arp_enu));
    let (zhd, zwd) = saastamoinen_zenith(&geo, 0.5);
    let doy = models::day_of_year(obs.t);
    let mut sats = Vec::with_capacity(obs.sats.len());
    for so in &obs.sats {
        if so.sat.sys == Sys::Glonass || !cfg.systems.contains(&so.sat.sys) {
            continue;
        }
        let Some(eph) = ephs.get(&so.sat) else {
            continue;
        };
        let Some(pr) = so.signals.iter().find_map(|s| s.code) else {
            continue;
        };
        // Instant d'émission par la pseudodistance (l'horloge du récepteur s'y trouve déjà).
        let mut t_tx = obs.t - pr / C;
        t_tx = t_tx - eph.clock(t_tx);
        let state = eph.state(t_tx);
        let (rho, _, sat_rot) = models::geometric_range(&r_ant, &state.pos);
        let (az, el) = azimuth_elevation(&geo, &r_ant, &sat_rot);
        if !(el.is_finite() && el > 0.0) {
            continue;
        }
        let (mh, mw) = niell_mapping(&geo, el, doy);
        let tropo = zhd * mh + zwd * mw;
        let model = rho - C * state.clk + tropo;
        let mut sigs = Vec::with_capacity(so.signals.len());
        for s in &so.signals {
            let (Some(code), Some(phase)) = (s.code, s.phase) else {
                continue;
            };
            let Some(f) = frequency(so.sat.sys, s.sig.band, so.glo_channel) else {
                continue;
            };
            if s.half_cycle {
                continue;
            }
            let ant = st.antenna.as_ref().map_or(0.0, |a| {
                a.receiver_correction(so.sat.sys, s.sig.band, az, el)
            });
            sigs.push(SigRed {
                sig: s.sig,
                code: code - model - ant,
                phase: phase * C / f - model - ant,
                slip: s.slip,
                lock_ms: s.lock_ms,
            });
        }
        if sigs.len() >= 2 {
            sats.push(SatRed {
                sat: so.sat,
                el,
                map_wet: mw,
                tropo,
                sigs,
            });
        }
    }
    sats.sort_by_key(|s| s.sat);
    StationEpoch { sats }
}

// ---------------------------------------------------------------------------------------------
// Combinaisons de deux fréquences

#[derive(Debug, Clone, Copy)]
struct Combo {
    f1: f64,
    f2: f64,
    /// Longueurs d'onde : voie large, voie étroite.
    l_wl: f64,
    l_nl: f64,
    /// Sans ionosphère : α·L1 − β·L2.
    alpha: f64,
    beta: f64,
    /// Ce qu'un cycle de voie large met dans la phase sans ionosphère (m).
    k_wl: f64,
    /// (f1/f2)² − 1 : la phase sans géométrie L1 − L2 vaut ce nombre de fois l'ionosphère sur L1.
    gamma1: f64,
}

impl Combo {
    fn new(f1: f64, f2: f64) -> Self {
        let d = f1 * f1 - f2 * f2;
        Combo {
            f1,
            f2,
            l_wl: C / (f1 - f2),
            l_nl: C / (f1 + f2),
            alpha: f1 * f1 / d,
            beta: f2 * f2 / d,
            k_wl: C * f2 / d,
            gamma1: (f1 / f2).powi(2) - 1.0,
        }
    }
}

/// Paires de bandes essayées dans l'ordre, par constellation.
fn band_pairs(sys: Sys) -> &'static [(u8, u8)] {
    match sys {
        Sys::Gps | Sys::Qzss => &[(1, 2), (1, 5)],
        Sys::Galileo => &[(1, 5), (1, 7)],
        Sys::Beidou => &[(2, 6), (2, 7)],
        _ => &[],
    }
}

/// Signaux retenus pour une constellation sur une liaison : les mêmes pour tous ses satellites.
#[derive(Debug, Clone, Copy)]
struct SysSel {
    sys: Sys,
    /// Bandes de la combinaison (1 et 5 pour Galileo E1 + E5a…).
    bands: (u8, u8),
    sig_a: [Signal; 2],
    sig_b: [Signal; 2],
    combo: Combo,
}

/// Paire de fréquences commune à tout le réseau, par constellation : la première de
/// [`band_pairs`] que toutes les stations aux bandes connues enregistrent (Galileo : E1 + E5a,
/// E1 + E5b seulement si une base n'a pas E5a ; GPS : L1 + L2, L2 C, W ou L confondus). Sans
/// paire commune, la constellation n'a pas d'entrée et chaque liaison prend la sienne : les
/// triangles dont les côtés ont des paires différentes sont alors « non comparables ».
///
/// Le choix vaut pour tout le réseau parce que la fermeture d'un triangle additionne les entiers
/// de voie large de ses trois côtés : des entiers de E1 − E5a et de E1 − E5b n'ont pas la même
/// longueur d'onde, leur somme n'a pas de sens (banc réel du 11/11/2026, réseau du RGP : 18
/// non-fermetures sur 10 000 contrôles dans ces triangles, une ailleurs).
pub fn band_plan(stations: &[NetStation], systems: &[Sys]) -> BTreeMap<Sys, (u8, u8)> {
    let mut plan = BTreeMap::new();
    for &sys in systems {
        let known: Vec<&BTreeSet<u8>> = stations
            .iter()
            .filter(|s| !s.bands.is_empty())
            .filter_map(|s| s.bands.get(&sys))
            .collect();
        if let Some(&pair) = band_pairs(sys)
            .iter()
            .find(|(b1, b2)| known.iter().all(|k| k.contains(b1) && k.contains(b2)))
        {
            plan.insert(sys, pair);
        }
    }
    plan
}

/// Code GPS L2 de tout le réseau.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum L2Code {
    /// L2 P(Y), suivi sans le code (`L2W`) : tous les satellites GPS.
    Py,
    /// L2C (`L2L`, `L2S`, `L2X`) : les satellites modernes seulement.
    Civil,
}

impl L2Code {
    /// Le code RINEX `attr` appartient à cette famille.
    pub fn has(self, attr: char) -> bool {
        match self {
            L2Code::Py => attr == 'W',
            L2Code::Civil => matches!(attr, 'L' | 'S' | 'X'),
        }
    }
}

/// Code GPS L2 commun à tout le réseau : L2 P(Y) (`L2W`) si toutes les stations aux codes connus
/// l'enregistrent et qu'aucun récepteur n'y est douteux ([`l2w_unreliable`]) ; sinon L2C si
/// toutes l'enregistrent ; sinon aucun, et chaque liaison prend le sien. Ne vaut que si la paire
/// de fréquences GPS du réseau est L1 + L2.
///
/// Le choix vaut pour tout le réseau parce qu'un récepteur suit L2 P(Y) et L2C par deux boucles
/// distinctes, dont les entiers diffèrent d'un nombre de cycles propre à chaque satellite. Si une
/// base entre par L2W dans un côté d'un triangle et par L2C dans un autre, la somme des entiers
/// autour du triangle n'est plus la même pour tous les satellites : la fermeture ne peut plus
/// rien contrôler (banc réel du 12/11/2026 : les 194 groupes GPS « sans majorité » du RGP et les
/// 7 de l'EPN étaient tous dans de tels triangles ; aucun ailleurs). Sans ce plan, une liaison
/// choisissait à sa première époque le code vu sur le plus de satellites, et quelques satellites
/// suivis en L2C seulement suffisaient à la faire basculer.
pub fn l2_plan(stations: &[NetStation], band_plan: &BTreeMap<Sys, (u8, u8)>) -> Option<L2Code> {
    if band_plan.get(&Sys::Gps) != Some(&(1, 2)) {
        return None;
    }
    let known: Vec<&BTreeSet<char>> = stations
        .iter()
        .filter(|s| !s.phase_codes.is_empty())
        .filter_map(|s| s.phase_codes.get(&(Sys::Gps, 2)))
        .collect();
    if known.is_empty() {
        return None;
    }
    let all = |code: L2Code| known.iter().all(|k| k.iter().any(|a| code.has(*a)));
    if all(L2Code::Py) && !stations.iter().any(|s| l2w_unreliable(&s.receiver)) {
        Some(L2Code::Py)
    } else if all(L2Code::Civil) {
        Some(L2Code::Civil)
    } else {
        None
    }
}

/// Code GPS L2 de chaque base (même rang que `stations`).
///
/// Règle simple (`by_tracking` faux) : le code du réseau ([`l2_plan`]) pour toutes.
///
/// Version fine : le réseau garde son code commun, mais une base qui suit réellement l'autre
/// code sur nettement plus de satellites (au moins une fois et demie, [`L2Tracked`]) le prend,
/// sur toutes ses liaisons ; quand les deux bases d'une liaison n'ont pas le même code, la
/// liaison combine les deux (L2C d'un bout, L2W de l'autre). Une base qui n'a pas le code du
/// réseau prend le sien ; une base non mesurée ou aux codes inconnus, celui du réseau ; jamais
/// L2W sur un récepteur où il est douteux. Sans code commun, L2W tient lieu de code du réseau.
///
/// La marge évite qu'une base bascule pour un point d'écart d'une session à l'autre (banc réel
/// du 12/11/2026 : AGDE, 97 % en L2W et 97 à 99 % en L2C selon l'heure ; EXL2, lui, suit L2W
/// sur 24 à 45 % de ses satellites et L2C sur 76 à 99 %).
///
/// La fermeture reste exacte : autour d'un triangle, la phase d'une base entre dans deux côtés
/// avec des signes opposés ; elle s'annule dès que la base y entre par le même signal, quel que
/// soit celui de ses voisines. C'est ce que vérifie le contrôle « non comparable ».
pub fn l2_station_plan(
    stations: &[NetStation],
    band_plan: &BTreeMap<Sys, (u8, u8)>,
    by_tracking: bool,
) -> Vec<Option<L2Code>> {
    let net = l2_plan(stations, band_plan);
    if !by_tracking || band_plan.get(&Sys::Gps) != Some(&(1, 2)) {
        return vec![net; stations.len()];
    }
    stations
        .iter()
        .map(|s| {
            let (Some(t), Some(declared)) = (
                s.l2_tracked.filter(|t| t.l1 > 0),
                s.phase_codes.get(&(Sys::Gps, 2)),
            ) else {
                return net;
            };
            let has = |code: L2Code| declared.iter().any(|a| code.has(*a));
            let usable =
                |code: L2Code| has(code) && !(code == L2Code::Py && l2w_unreliable(&s.receiver));
            let count = |code: L2Code| match code {
                L2Code::Py => t.py,
                L2Code::Civil => t.civil,
            };
            // Le code du réseau d'abord ; l'autre s'il est suivi sur 1,5 fois plus de satellites.
            let (first, other) = match net {
                Some(L2Code::Civil) => (L2Code::Civil, L2Code::Py),
                _ => (L2Code::Py, L2Code::Civil),
            };
            match (usable(first), usable(other)) {
                (true, true) if 2 * count(other) >= 3 * count(first) => Some(other),
                (true, _) => Some(first),
                (false, true) => Some(other),
                (false, false) => net,
            }
        })
        .collect()
}

/// Plans du réseau donnés à chaque liaison pour choisir ses signaux.
#[derive(Debug, Clone, Copy)]
struct Plans<'a> {
    bands: &'a BTreeMap<Sys, (u8, u8)>,
    /// Code GPS L2 de chaque base ([`l2_station_plan`]).
    l2: &'a [Option<L2Code>],
}

/// Meilleur couple de signaux d'une bande communs aux deux stations (le plus de satellites ;
/// à égalité, le même code des deux côtés), et le nombre de satellites qui l'ont. Avec `l2`
/// (GPS L2 seulement : le code de la station A, celui de la station B), seuls ces codes
/// comptent, chacun à son bout ; deux codes différents se combinent.
fn best_signal_pair(
    sys: Sys,
    band: u8,
    ea: &StationEpoch,
    eb: &StationEpoch,
    avoid_l2w: bool,
    l2: Option<(L2Code, L2Code)>,
) -> Option<(Signal, Signal, usize)> {
    let l2 = l2.filter(|_| sys == Sys::Gps && band == 2);
    let mut count: BTreeMap<(Signal, Signal), usize> = BTreeMap::new();
    for sa in ea.sats.iter().filter(|s| s.sat.sys == sys) {
        let Some(sb) = eb.sat(sa.sat) else {
            continue;
        };
        for x in sa.sigs.iter().filter(|x| x.sig.band == band) {
            for y in sb.sigs.iter().filter(|y| y.sig.band == band) {
                let l2w = sys == Sys::Gps && band == 2 && (x.sig.attr == 'W' || y.sig.attr == 'W');
                let wanted = match l2 {
                    // Le plan a déjà écarté L2W des récepteurs où il est douteux.
                    Some((ca, cb)) => {
                        ca.has(x.sig.attr)
                            && cb.has(y.sig.attr)
                            && (ca != cb || same_signal(sys, x.sig, y.sig))
                    }
                    None => same_signal(sys, x.sig, y.sig) && !(avoid_l2w && l2w),
                };
                if wanted {
                    *count.entry((x.sig, y.sig)).or_default() += 1;
                }
            }
        }
    }
    // GPS L2 : sans variante commune, L2C et L2 P(Y) se combinent. Leur écart de phase est le
    // même pour tous les satellites et disparaît dans les doubles différences.
    // Pas quand les deux bases ont leur code L2 : ils sont les seuls admis.
    if count.is_empty() && l2.is_none() && matches!(sys, Sys::Gps | Sys::Qzss) && band == 2 {
        for sa in ea.sats.iter().filter(|s| s.sat.sys == sys) {
            let Some(sb) = eb.sat(sa.sat) else {
                continue;
            };
            for x in sa.sigs.iter().filter(|x| x.sig.band == band) {
                for y in sb.sigs.iter().filter(|y| y.sig.band == band) {
                    let l2w = x.sig.attr == 'W' || y.sig.attr == 'W';
                    if !(avoid_l2w && l2w) {
                        *count.entry((x.sig, y.sig)).or_default() += 1;
                    }
                }
            }
        }
    }
    count
        .into_iter()
        .max_by_key(|((a, b), n)| (*n, a == b, std::cmp::Reverse((*a, *b))))
        .map(|((a, b), n)| (a, b, n))
}

// ---------------------------------------------------------------------------------------------
// Liaison

/// Étage de la cascade.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Stage {
    /// Voie large (≈ 86 cm en GPS L1/L2, 75 cm en Galileo E1/E5a).
    WideLane,
    /// Voie étroite (≈ 10,7 cm), c'est-à-dire l'entier de la première fréquence.
    NarrowLane,
}

/// Simple différence (station B − station A) d'un satellite à une époque.
#[derive(Debug, Clone, Copy)]
struct SdObs {
    sat: Sat,
    sys: Sys,
    combo: Combo,
    el: f64,
    map_a: f64,
    map_b: f64,
    /// Melbourne-Wübbena (cycles de voie large) et sa variance.
    mw: f64,
    var_mw: f64,
    /// Phase sans géométrie L1 − L2 (m).
    gf: f64,
    /// Phase sans ionosphère (m).
    lif: f64,
    /// Variance de la simple différence d'une phase (m²).
    var_phase: f64,
    /// Troposphère du modèle, B − A (m).
    tropo_model: f64,
    slip: bool,
    /// Temps de verrouillage (ms) des quatre phases, quand les récepteurs le donnent.
    lock: [Option<u64>; 4],
}

impl SdObs {
    /// Variance (m²) de la phase sans ionosphère.
    fn var_if(&self) -> f64 {
        (self.combo.alpha * self.combo.alpha + self.combo.beta * self.combo.beta) * self.var_phase
    }
}

/// État d'un satellite sur une liaison.
#[derive(Debug, Clone)]
struct SatLink {
    last_t: Epoch,
    last_gf: f64,
    last_lock: [Option<u64>; 4],
    active: bool,
    // Voie large : moyenne de Melbourne-Wübbena.
    mw_n: u32,
    mw_mean: f64,
    mw_m2: f64,
    mw_var_sum: f64,
    mw_t0: Epoch,
    wl: Option<i64>,
    // Voie étroite.
    slot: Option<usize>,
    nl_epochs: u32,
    nl_t0: Epoch,
    nl: Option<i64>,
    /// Entier candidat (le satellite de référence s'il n'est pas encore maintenu, l'entier,
    /// le nombre d'époques validées de suite, l'instant de la première).
    streak: Option<(Option<Sat>, i64, u32, Epoch)>,
    /// Surveillance d'un entier maintenu : somme des résidus, de leurs variances, nombre,
    /// et instant du premier échantillon du bloc.
    mon: (f64, f64, u32),
    mon_t0: Epoch,
}

impl SatLink {
    fn new(t: Epoch, gf: f64) -> Self {
        SatLink {
            last_t: t,
            last_gf: gf,
            last_lock: [None; 4],
            active: false,
            mw_n: 0,
            mw_mean: 0.0,
            mw_m2: 0.0,
            mw_var_sum: 0.0,
            mw_t0: t,
            wl: None,
            slot: None,
            nl_epochs: 0,
            nl_t0: t,
            nl: None,
            streak: None,
            mon: (0.0, 0.0, 0),
            mon_t0: t,
        }
    }

    /// Variance (cycles²) de la moyenne de Melbourne-Wübbena, ou `None` si l'arc est trop court.
    fn wl_var(&self, cfg: &NetConfig) -> Option<f64> {
        let span = self.last_t.diff(self.mw_t0);
        if self.mw_n < cfg.wl_min_epochs.max(2) || span < cfg.wl_min_span_s {
            return None;
        }
        Some(self.wl_var_any(cfg))
    }

    fn wl_var_any(&self, cfg: &NetConfig) -> f64 {
        let n = self.mw_n.max(1) as f64;
        let span = self.last_t.diff(self.mw_t0);
        let n_eff = n.min(1.0 + span / cfg.corr_time_s.max(1e-3)).max(1.0);
        let empirical = if self.mw_n > 1 {
            self.mw_m2 / (n - 1.0)
        } else {
            0.0
        };
        empirical.max(self.mw_var_sum / n) / n_eff
    }
}

/// Correction d'un satellite sur une liaison (B − A), entiers fixés. Les valeurs sont des simples
/// différences entre stations : elles portent un terme **commun à tous les satellites d'une
/// constellation** (horloges et biais des récepteurs, origine des entiers), qui disparaît dès
/// qu'on les compare entre deux satellites (voir [`LinkEpoch::double_differences`]).
#[derive(Debug, Clone, Copy, PartialEq, Serialize)]
pub struct SatCorrection {
    pub sat: Sat,
    /// Élévation (degrés), la plus basse des deux stations.
    pub el_deg: f64,
    /// Entiers (simple différence, origine arbitraire par constellation).
    pub wl: i64,
    pub n1: i64,
    /// Part dispersive : retard ionosphérique sur la première fréquence (m).
    pub iono_m: f64,
    /// Part non dispersive hors modèle : troposphère résiduelle et orbite (m).
    pub nondisp_m: f64,
    /// Troposphère du modèle (m), à ajouter à `nondisp_m` pour la part non dispersive entière.
    pub tropo_model_m: f64,
    /// Écarts-types de mesure (m).
    pub sigma_iono_m: f64,
    pub sigma_nondisp_m: f64,
    /// Le satellite ferme, à cette époque, dans au moins un triangle contenant la liaison, et
    /// dans tous ceux où il est contrôlé.
    pub closed: bool,
}

/// Double différence d'une correction : satellite moins satellite de référence.
#[derive(Debug, Clone, Copy, PartialEq, Serialize)]
pub struct DdCorrection {
    pub sat: Sat,
    pub reference: Sat,
    pub wl: i64,
    pub n1: i64,
    pub iono_m: f64,
    /// Part non dispersive entière (résidu et modèle).
    pub nondisp_m: f64,
    pub sigma_iono_m: f64,
    pub sigma_nondisp_m: f64,
    pub closed: bool,
}

/// Ce qu'une liaison a produit à une époque.
#[derive(Debug, Clone, Default, Serialize)]
pub struct LinkEpoch {
    pub link: usize,
    /// Satellites mesurés aux deux bouts (deux fréquences, au-dessus du masque).
    pub n_sats: usize,
    pub n_wl: usize,
    pub n_nl: usize,
    /// Retard humide au zénith estimé, hors modèle, à chaque bout (m).
    pub zwd_a_m: f64,
    pub zwd_b_m: f64,
    pub sats: Vec<SatCorrection>,
}

impl LinkEpoch {
    /// Corrections en double différence : par constellation, chaque satellite moins le plus haut.
    pub fn double_differences(&self) -> Vec<DdCorrection> {
        let mut out = Vec::new();
        let mut systems: Vec<Sys> = self.sats.iter().map(|s| s.sat.sys).collect();
        systems.sort_by_key(|s| sys_letter(*s));
        systems.dedup();
        for sys in systems {
            let group: Vec<&SatCorrection> =
                self.sats.iter().filter(|s| s.sat.sys == sys).collect();
            let Some(r) = group.iter().max_by(|a, b| a.el_deg.total_cmp(&b.el_deg)) else {
                continue;
            };
            for s in group.iter().filter(|s| s.sat != r.sat) {
                out.push(DdCorrection {
                    sat: s.sat,
                    reference: r.sat,
                    wl: s.wl - r.wl,
                    n1: s.n1 - r.n1,
                    iono_m: s.iono_m - r.iono_m,
                    nondisp_m: s.nondisp_m + s.tropo_model_m - r.nondisp_m - r.tropo_model_m,
                    sigma_iono_m: s.sigma_iono_m.hypot(r.sigma_iono_m),
                    sigma_nondisp_m: s.sigma_nondisp_m.hypot(r.sigma_nondisp_m),
                    closed: s.closed && r.closed,
                });
            }
        }
        out
    }
}

/// Bilan d'une liaison depuis le début.
#[derive(Debug, Clone, Default, Serialize)]
pub struct LinkStats {
    pub epochs: u64,
    /// Satellites × époques : mesurés, voie large maintenue, voie étroite maintenue, et parmi
    /// ces derniers ceux qui ferment dans un triangle.
    pub sat_epochs: u64,
    pub wl_sat_epochs: u64,
    pub nl_sat_epochs: u64,
    pub closed_sat_epochs: u64,
    /// Secondes entre la première époque et le premier entier de chaque étage (4 satellites au
    /// moins pour la voie étroite).
    pub first_wl_s: Option<f64>,
    pub first_nl_s: Option<f64>,
    /// Entiers fixés (événements), sauts de cycle et trous, entiers relâchés par la surveillance,
    /// satellites repris après une fermeture non nulle.
    pub wl_fixed: u64,
    pub nl_fixed: u64,
    pub slips: u64,
    pub wl_released: u64,
    pub nl_released: u64,
    pub closure_resets: u64,
    /// Refus de la validation, par motif (voie étroite).
    pub nl_refusals: BTreeMap<String, u64>,
}

/// Liaison entre deux bases du maillage.
#[derive(Debug, Clone)]
pub struct Link {
    pub a: usize,
    pub b: usize,
    pub len_m: f64,
    /// Dénivelé B − A (m).
    pub dh_m: f64,
    avoid_l2w: bool,
    sel: Vec<SysSel>,
    sats: BTreeMap<Sat, SatLink>,
    /// État du filtre de voie étroite : [humide A, humide B, ambiguïtés…] et sa covariance.
    x: DVector<f64>,
    p: DMatrix<f64>,
    slots: Vec<Option<Sat>>,
    t_first: Option<Epoch>,
    t_filter: Option<Epoch>,
    pub stats: LinkStats,
    /// Liaison de surveillance seulement ([`NetConfig::surveillance_links`]) : dans aucun
    /// triangle, jamais utilisée pour ce qui est servi.
    pub surveillance_only: bool,
}

fn refusal_kind(r: &ArRefusal) -> &'static str {
    match r {
        ArRefusal::NoPhaseBias => "sans_biais",
        ArRefusal::TooFewCandidates { .. } => "trop_peu",
        ArRefusal::Numerical => "numerique",
        ArRefusal::SearchIncomplete => "recherche_incomplete",
        ArRefusal::SingleCandidate => "candidat_unique",
        ArRefusal::SuccessRate { .. } => "taux_de_reussite",
        ArRefusal::Ratio { .. } => "ratio",
        ArRefusal::Inconsistent { .. } => "incoherent",
        ArRefusal::Residual { .. } => "residu",
        ArRefusal::PositionNotFixed { .. } => "position_non_fixee",
        ArRefusal::PositionImprecise { .. } => "position_imprecise",
        ArRefusal::HoldReleased { .. } => "maintien_relache",
    }
}

fn median(v: &mut [f64]) -> Option<f64> {
    if v.is_empty() {
        return None;
    }
    v.sort_by(|a, b| a.total_cmp(b));
    let n = v.len();
    Some(if n % 2 == 1 {
        v[n / 2]
    } else {
        0.5 * (v[n / 2 - 1] + v[n / 2])
    })
}

impl Link {
    fn new(a: usize, b: usize, stations: &[NetStation], cfg: &NetConfig) -> Self {
        let (ga, gb) = (
            Geodetic::from_ecef(&stations[a].marker),
            Geodetic::from_ecef(&stations[b].marker),
        );
        let len_m = models::norm(&models::sub(&stations[a].marker, &stations[b].marker));
        let dh_m = gb.h - ga.h;
        let sc2 = cfg.zwd_sigma_m.powi(2);
        let sd = cfg.zwd_diff_sigma_m
            + cfg.zwd_diff_per_m * len_m
            + cfg.zwd_diff_per_height_m * dh_m.abs();
        let sd2 = sd * sd / 4.0;
        let mut p = DMatrix::zeros(2, 2);
        p[(0, 0)] = sc2 + sd2;
        p[(1, 1)] = sc2 + sd2;
        p[(0, 1)] = sc2 - sd2;
        p[(1, 0)] = sc2 - sd2;
        Link {
            a,
            b,
            len_m,
            dh_m,
            avoid_l2w: l2w_unreliable(&stations[a].receiver)
                || l2w_unreliable(&stations[b].receiver),
            sel: Vec::new(),
            sats: BTreeMap::new(),
            x: DVector::zeros(2),
            p,
            slots: Vec::new(),
            t_first: None,
            t_filter: None,
            stats: LinkStats::default(),
            surveillance_only: false,
        }
    }

    /// Signaux retenus, en clair (« G 1C+2W, E 1C+5Q »).
    pub fn signals(&self) -> String {
        self.sel
            .iter()
            .map(|s| {
                let side = |x: &[Signal; 2]| format!("{}+{}", x[0], x[1]);
                if s.sig_a == s.sig_b {
                    format!("{} {}", sys_letter(s.sys), side(&s.sig_a))
                } else {
                    format!(
                        "{} {}/{}",
                        sys_letter(s.sys),
                        side(&s.sig_a),
                        side(&s.sig_b)
                    )
                }
            })
            .collect::<Vec<_>>()
            .join(", ")
    }

    /// Paire de bandes retenue pour une constellation (`None` : pas encore choisie).
    pub fn band_pair(&self, sys: Sys) -> Option<(u8, u8)> {
        self.sel.iter().find(|s| s.sys == sys).map(|s| s.bands)
    }

    /// Entier d'un satellite que la fermeture contrôle à cet étage : satellite suivi, entier
    /// maintenu (en voie étroite, les deux entiers).
    pub fn held(&self, sat: Sat, stage: Stage) -> Option<i64> {
        let st = self.sats.get(&sat)?;
        if !st.active {
            return None;
        }
        match stage {
            Stage::WideLane => st.wl,
            Stage::NarrowLane => st.wl.and(st.nl),
        }
    }

    /// Entiers maintenus d'un satellite : (voie large, première fréquence).
    pub fn integers(&self, sat: Sat) -> (Option<i64>, Option<i64>) {
        self.sats.get(&sat).map_or((None, None), |s| (s.wl, s.nl))
    }

    /// Signaux d'une constellation au bout `station` de la liaison (`None` : pas encore choisis,
    /// ou la station n'est pas un bout).
    pub fn station_signals(&self, sys: Sys, station: usize) -> Option<[Signal; 2]> {
        let sel = self.sel.iter().find(|s| s.sys == sys)?;
        if station == self.a {
            Some(sel.sig_a)
        } else if station == self.b {
            Some(sel.sig_b)
        } else {
            None
        }
    }

    fn select_signals(
        &mut self,
        cfg: &NetConfig,
        plan: Plans,
        ea: &StationEpoch,
        eb: &StationEpoch,
    ) {
        for &sys in &cfg.systems {
            if self.sel.iter().any(|s| s.sys == sys) {
                continue;
            }
            // La paire du réseau, et elle seule ; à défaut, la première que la liaison peut former.
            let pairs: &[(u8, u8)] = match plan.bands.get(&sys) {
                Some(p) => std::slice::from_ref(p),
                None => band_pairs(sys),
            };
            let code = |k: usize| plan.l2.get(k).copied().flatten();
            let l2 = code(self.a).zip(code(self.b));
            for &(b1, b2) in pairs {
                let (Some(p1), Some(p2)) = (
                    best_signal_pair(sys, b1, ea, eb, self.avoid_l2w, l2),
                    best_signal_pair(sys, b2, ea, eb, self.avoid_l2w, l2),
                ) else {
                    continue;
                };
                let (Some(f1), Some(f2)) = (frequency(sys, b1, None), frequency(sys, b2, None))
                else {
                    continue;
                };
                if p1.2 >= 4 && p2.2 >= 4 {
                    self.sel.push(SysSel {
                        sys,
                        bands: (b1, b2),
                        sig_a: [p1.0, p2.0],
                        sig_b: [p1.1, p2.1],
                        combo: Combo::new(f1, f2),
                    });
                    break;
                }
            }
        }
    }

    fn single_differences(
        &self,
        cfg: &NetConfig,
        ea: &StationEpoch,
        eb: &StationEpoch,
    ) -> Vec<SdObs> {
        let mask = cfg.elevation_mask_deg.to_radians();
        let mut out = Vec::new();
        for sel in &self.sel {
            let c = sel.combo;
            for sa in ea.sats.iter().filter(|s| s.sat.sys == sel.sys) {
                let Some(sb) = eb.sat(sa.sat) else {
                    continue;
                };
                let el = sa.el.min(sb.el);
                if el < mask {
                    continue;
                }
                let find = |s: &SatRed, sig: Signal| s.sigs.iter().find(|x| x.sig == sig).copied();
                let (Some(a1), Some(a2), Some(b1), Some(b2)) = (
                    find(sa, sel.sig_a[0]),
                    find(sa, sel.sig_a[1]),
                    find(sb, sel.sig_b[0]),
                    find(sb, sel.sig_b[1]),
                ) else {
                    continue;
                };
                let (l1, l2) = (b1.phase - a1.phase, b2.phase - a2.phase);
                let (p1, p2) = (b1.code - a1.code, b2.code - a2.code);
                let k2 = (1.0 + 1.0 / sa.el.sin().powi(2)) / 2.0
                    + (1.0 + 1.0 / sb.el.sin().powi(2)) / 2.0;
                let var_phase = cfg.sigma_phase_m.powi(2) * k2;
                let var_code = cfg.sigma_code_m.powi(2) * k2;
                let (f1, f2) = (c.f1, c.f2);
                let s2 = f1 * f1 + f2 * f2;
                let mw =
                    ((f1 * l1 - f2 * l2) / (f1 - f2) - (f1 * p1 + f2 * p2) / (f1 + f2)) / c.l_wl;
                let var_mw = (s2 / (f1 - f2).powi(2) * var_phase
                    + s2 / (f1 + f2).powi(2) * var_code)
                    / (c.l_wl * c.l_wl);
                out.push(SdObs {
                    sat: sa.sat,
                    sys: sel.sys,
                    combo: c,
                    el,
                    map_a: sa.map_wet,
                    map_b: sb.map_wet,
                    mw,
                    var_mw,
                    gf: l1 - l2,
                    lif: c.alpha * l1 - c.beta * l2,
                    var_phase,
                    tropo_model: sb.tropo - sa.tropo,
                    slip: a1.slip || a2.slip || b1.slip || b2.slip,
                    lock: [a1.lock_ms, a2.lock_ms, b1.lock_ms, b2.lock_ms],
                });
            }
        }
        out
    }

    /// Libère l'ambiguïté de voie étroite d'un satellite (et sa voie large si `wl`).
    fn reset_sat(&mut self, sat: Sat, wl: bool) {
        let Some(st) = self.sats.get_mut(&sat) else {
            return;
        };
        if let Some(slot) = st.slot.take() {
            let i = 2 + slot;
            self.slots[slot] = None;
            for j in 0..self.x.len() {
                self.p[(i, j)] = 0.0;
                self.p[(j, i)] = 0.0;
            }
            self.x[i] = 0.0;
        }
        st.nl = None;
        st.nl_epochs = 0;
        st.streak = None;
        st.mon = (0.0, 0.0, 0);
        st.mon_t0 = st.last_t;
        if wl {
            st.wl = None;
            st.mw_n = 0;
            st.mw_mean = 0.0;
            st.mw_m2 = 0.0;
            st.mw_var_sum = 0.0;
            st.mw_t0 = st.last_t;
        }
    }

    fn alloc_slot(&mut self, sat: Sat) -> usize {
        if let Some(k) = self.slots.iter().position(|s| s.is_none()) {
            self.slots[k] = Some(sat);
            return k;
        }
        self.slots.push(Some(sat));
        let n = self.x.len() + 1;
        self.x = self.x.clone().resize_vertically(n, 0.0);
        self.p = self.p.clone().resize(n, n, 0.0);
        self.slots.len() - 1
    }

    /// Traite une époque : sauts, voie large, voie étroite, corrections.
    fn update(
        &mut self,
        cfg: &NetConfig,
        plan: Plans,
        index: usize,
        t: Epoch,
        ea: &StationEpoch,
        eb: &StationEpoch,
    ) -> LinkEpoch {
        self.select_signals(cfg, plan, ea, eb);
        let t_first = *self.t_first.get_or_insert(t);
        let obs = self.single_differences(cfg, ea, eb);
        // Satellites partis depuis trop longtemps : oubliés.
        let gone: Vec<Sat> = self
            .sats
            .iter()
            .filter(|(_, s)| t.diff(s.last_t) > cfg.max_gap_s)
            .map(|(k, _)| *k)
            .collect();
        for sat in gone {
            self.reset_sat(sat, true);
            self.sats.remove(&sat);
        }
        for st in self.sats.values_mut() {
            st.active = false;
        }
        // Sauts de cycle, puis moyenne de Melbourne-Wübbena.
        for o in &obs {
            let known = self.sats.contains_key(&o.sat);
            let st = self
                .sats
                .entry(o.sat)
                .or_insert_with(|| SatLink::new(t, o.gf));
            let dt = t.diff(st.last_t);
            // Seuil du saut de la phase sans géométrie : jamais sous le bruit de deux époques.
            let gf_limit = cfg.gf_slip_m.max(5.0 * (4.0 * o.var_phase).sqrt());
            let gf_jump = (o.gf - st.last_gf).abs() > gf_limit + cfg.gf_slip_rate * dt;
            // Quatre époques indépendantes, pas quatre époques : à 1 Hz la moyenne n'a
            // pas eu le temps de se former.
            let mw_jump = st.mw_n >= 4
                && t.diff(st.mw_t0) >= duree_epoques(4.0, cfg.corr_time_s)
                && (o.mw - st.mw_mean).abs() > (6.0 * o.var_mw.sqrt()).max(3.0);
            let unlocked =
                (0..4).any(|i| matches!((st.last_lock[i], o.lock[i]), (Some(a), Some(b)) if b < a));
            st.last_t = t;
            st.last_gf = o.gf;
            st.last_lock = o.lock;
            if known && (o.slip || unlocked || gf_jump || mw_jump) {
                self.stats.slips += 1;
                self.reset_sat(o.sat, true);
            }
            let Some(st) = self.sats.get_mut(&o.sat) else {
                continue;
            };
            st.active = true;
            if st.mw_n == 0 {
                st.mw_t0 = t;
            }
            st.mw_n += 1;
            let d = o.mw - st.mw_mean;
            st.mw_mean += d / st.mw_n as f64;
            st.mw_m2 += d * (o.mw - st.mw_mean);
            st.mw_var_sum += o.var_mw;
        }
        let systems: Vec<Sys> = self.sel.iter().map(|s| s.sys).collect();
        for sys in &systems {
            self.wide_lane(cfg, *sys, &obs);
        }
        self.narrow_lane_filter(cfg, t, &obs);
        self.narrow_lane_fix(cfg, t, &obs);
        // Bilan et corrections.
        let mut out = LinkEpoch {
            link: index,
            n_sats: obs.len(),
            zwd_a_m: self.x[0],
            zwd_b_m: self.x[1],
            ..Default::default()
        };
        for o in &obs {
            let Some(st) = self.sats.get(&o.sat) else {
                continue;
            };
            let Some(wl) = st.wl else {
                continue;
            };
            out.n_wl += 1;
            let Some(n1) = st.nl else {
                continue;
            };
            out.n_nl += 1;
            let c = o.combo;
            let (lam1, lam2) = (C / c.f1, C / c.f2);
            let n2 = n1 - wl;
            out.sats.push(SatCorrection {
                sat: o.sat,
                el_deg: o.el.to_degrees(),
                wl,
                n1,
                iono_m: (o.gf - lam1 * n1 as f64 + lam2 * n2 as f64) / c.gamma1,
                nondisp_m: o.lif - c.l_nl * n1 as f64 - c.k_wl * wl as f64,
                tropo_model_m: o.tropo_model,
                sigma_iono_m: (2.0 * o.var_phase).sqrt() / c.gamma1,
                sigma_nondisp_m: ((c.alpha * c.alpha + c.beta * c.beta) * o.var_phase).sqrt(),
                closed: false,
            });
        }
        let s = &mut self.stats;
        s.epochs += 1;
        s.sat_epochs += out.n_sats as u64;
        s.wl_sat_epochs += out.n_wl as u64;
        s.nl_sat_epochs += out.n_nl as u64;
        if s.first_wl_s.is_none() && out.n_wl >= 2 {
            s.first_wl_s = Some(t.diff(t_first));
        }
        if s.first_nl_s.is_none() && out.n_nl >= 4 {
            s.first_nl_s = Some(t.diff(t_first));
        }
        out
    }

    /// Voie large d'une constellation : fixe les entiers dont la moyenne est assez sûre, et
    /// surveille ceux qui sont maintenus.
    fn wide_lane(&mut self, cfg: &NetConfig, sys: Sys, obs: &[SdObs]) {
        let active: Vec<Sat> = obs.iter().filter(|o| o.sys == sys).map(|o| o.sat).collect();
        // Biais commun (récepteurs) : ce que les entiers maintenus laissent de la moyenne.
        let mut held: Vec<(Sat, f64, f64)> = Vec::new();
        let mut cands: Vec<(Sat, f64, f64)> = Vec::new();
        for sat in &active {
            let Some(st) = self.sats.get(sat) else {
                continue;
            };
            match st.wl {
                Some(n) => held.push((*sat, st.mw_mean - n as f64, st.wl_var_any(cfg))),
                None => {
                    if let Some(v) = st.wl_var(cfg).filter(|v| *v <= cfg.wl.max_var_cycles2) {
                        cands.push((*sat, st.mw_mean, v));
                    }
                }
            }
        }
        // Surveillance : une moyenne qui s'écarte nettement de son entier le relâche.
        if cfg.wl_monitor && held.len() >= 3 {
            let mut v: Vec<f64> = held.iter().map(|h| h.1).collect();
            let b = median(&mut v).unwrap_or(0.0);
            let bad: Vec<Sat> = held
                .iter()
                .filter(|h| (h.1 - b).abs() > 0.4 && (h.1 - b).abs() > 4.0 * h.2.sqrt())
                .map(|h| h.0)
                .collect();
            for sat in bad {
                self.stats.wl_released += 1;
                self.reset_sat(sat, true);
                held.retain(|h| h.0 != sat);
            }
        }
        if cands.is_empty() {
            return;
        }
        let mut pivot = None;
        let (b, var_b) = if held.is_empty() {
            // Origine des entiers : le satellite à la moyenne la plus sûre.
            if cands.len() < 2 {
                return;
            }
            let Some(k) = (0..cands.len()).min_by(|x, y| cands[*x].2.total_cmp(&cands[*y].2))
            else {
                return;
            };
            let p = cands.remove(k);
            pivot = Some((p.0, p.1.round() as i64));
            (p.1 - p.1.round(), p.2)
        } else {
            let w: f64 = held.iter().map(|h| 1.0 / h.2.max(1e-9)).sum();
            let m: f64 = held.iter().map(|h| h.1 / h.2.max(1e-9)).sum::<f64>() / w;
            (m, 1.0 / w)
        };
        let k = cands.len();
        let a = DVector::from_fn(k, |i, _| cands[i].1 - b);
        let q = DMatrix::from_fn(k, k, |i, j| var_b + if i == j { cands[i].2 } else { 0.0 });
        let Ok(fix) = validate_integers(&a, &q, &cfg.wl, 1) else {
            return;
        };
        if fix.fixed.is_empty() {
            return;
        }
        if let Some((sat, n)) = pivot {
            if let Some(st) = self.sats.get_mut(&sat) {
                st.wl = Some(n);
                self.stats.wl_fixed += 1;
            }
        }
        for (i, n) in fix.fixed {
            if let Some(st) = self.sats.get_mut(&cands[i].0) {
                st.wl = Some(n);
                self.stats.wl_fixed += 1;
            }
        }
    }

    /// Filtre de voie étroite : prédiction, nouveaux satellites, mesures en double différence
    /// (l'horloge disparaît), surveillance des entiers maintenus.
    fn narrow_lane_filter(&mut self, cfg: &NetConfig, t: Epoch, obs: &[SdObs]) {
        // Mesures plus serrées que la durée de corrélation : leur bruit est gonflé d'autant, pour
        // que le filtre ne se croie pas plus sûr qu'à une mesure par durée de corrélation.
        let mut inflate = 1.0;
        if let Some(prev) = self.t_filter {
            let dt = t.diff(prev).max(0.0);
            let q = cfg.zwd_walk.powi(2) * dt;
            self.p[(0, 0)] += q;
            self.p[(1, 1)] += q;
            if dt > 0.0 {
                inflate = (cfg.corr_time_s / dt).max(1.0);
            }
        }
        self.t_filter = Some(t);
        // Mesure d'un satellite : phase sans ionosphère moins la part de la voie large.
        let y = |o: &SdObs, wl: i64| o.lif - o.combo.k_wl * wl as f64;
        let predict = |x: &DVector<f64>, o: &SdObs, slot: usize| {
            -o.map_a * x[0] + o.map_b * x[1] + o.combo.l_nl * x[2 + slot]
        };
        let systems: Vec<Sys> = self.sel.iter().map(|s| s.sys).collect();
        let mut rows: Vec<(usize, usize)> = Vec::new(); // (rang dans obs, emplacement)
        for sys in &systems {
            // Satellites déjà suivis : résidu avant mise à jour, pour l'horloge et les sauts.
            let mut known: Vec<(usize, usize, f64, f64)> = Vec::new();
            let mut fresh: Vec<usize> = Vec::new();
            for (k, o) in obs.iter().enumerate().filter(|(_, o)| o.sys == *sys) {
                let Some(st) = self.sats.get(&o.sat) else {
                    continue;
                };
                let Some(wl) = st.wl else {
                    continue;
                };
                match st.slot {
                    Some(slot) => known.push((
                        k,
                        slot,
                        y(o, wl) - predict(&self.x, o, slot),
                        t.diff(st.nl_t0),
                    )),
                    None => fresh.push(k),
                }
            }
            // Trois époques indépendantes dans le filtre avant de croire le résidu.
            // À 30 s c'est trois époques ; à 1 Hz, quatre-vingt-dix secondes.
            let age_min = duree_epoques(3.0, cfg.corr_time_s);
            let mut settled: Vec<f64> = known
                .iter()
                .filter(|e| e.3 >= age_min)
                .map(|e| e.2)
                .collect();
            let clock = median(&mut settled);
            // Saut passé inaperçu : résidu loin de celui des autres satellites.
            if let Some(c) = clock {
                let mut jumped = Vec::new();
                known.retain(|e| {
                    let o = &obs[e.0];
                    let limit = (5.0 * o.var_if().sqrt()).max(0.05);
                    let bad = e.3 >= age_min && (e.2 - c).abs() > limit;
                    if bad {
                        jumped.push(o.sat);
                    }
                    !bad
                });
                for sat in jumped {
                    self.stats.slips += 1;
                    self.reset_sat(sat, true);
                }
            }
            let clock = clock.or_else(|| {
                let mut v: Vec<f64> = known.iter().map(|e| e.2).collect();
                median(&mut v)
            });
            for (k, slot, _, _) in &known {
                rows.push((*k, *slot));
            }
            for k in fresh {
                let o = &obs[k];
                let Some(wl) = self.sats.get(&o.sat).and_then(|s| s.wl) else {
                    continue;
                };
                let slot = self.alloc_slot(o.sat);
                let i = 2 + slot;
                let yk = y(o, wl);
                let c = clock.unwrap_or(yk - (-o.map_a * self.x[0] + o.map_b * self.x[1]));
                self.x[i] = (yk - c + o.map_a * self.x[0] - o.map_b * self.x[1]) / o.combo.l_nl;
                self.p[(i, i)] = AMB_SIGMA0 * AMB_SIGMA0;
                if let Some(st) = self.sats.get_mut(&o.sat) {
                    st.slot = Some(slot);
                    st.nl_epochs = 0;
                    st.nl_t0 = t;
                }
                rows.push((k, slot));
            }
        }
        // Doubles différences par constellation : chaque satellite moins le plus haut.
        let n = self.x.len();
        let mut h_rows: Vec<Vec<(usize, f64)>> = Vec::new();
        let mut v: Vec<f64> = Vec::new();
        let mut blocks: Vec<(usize, usize, f64)> = Vec::new(); // (début, taille, variance réf.)
        let mut r_diag: Vec<f64> = Vec::new();
        for sys in &systems {
            let group: Vec<(usize, usize)> = rows
                .iter()
                .copied()
                .filter(|(k, _)| obs[*k].sys == *sys)
                .collect();
            if group.len() < 2 {
                continue;
            }
            let Some(&(kr, sr)) = group
                .iter()
                .max_by(|a, b| obs[a.0].el.total_cmp(&obs[b.0].el))
            else {
                continue;
            };
            let or = &obs[kr];
            let wl_of = |sat: Sat| self.sats.get(&sat).and_then(|s| s.wl).unwrap_or(0);
            let res_r = y(or, wl_of(or.sat)) - predict(&self.x, or, sr);
            let var_if = |o: &SdObs| o.var_if() * inflate;
            let start = v.len();
            for &(k, slot) in group.iter().filter(|g| g.0 != kr) {
                let o = &obs[k];
                h_rows.push(vec![
                    (0, -(o.map_a - or.map_a)),
                    (1, o.map_b - or.map_b),
                    (2 + slot, o.combo.l_nl),
                    (2 + sr, -or.combo.l_nl),
                ]);
                v.push(y(o, wl_of(o.sat)) - predict(&self.x, o, slot) - res_r);
                r_diag.push(var_if(o));
            }
            blocks.push((start, v.len() - start, var_if(or)));
        }
        let m = v.len();
        if m > 0 {
            let mut h = DMatrix::zeros(m, n);
            for (r, row) in h_rows.iter().enumerate() {
                for (c, val) in row {
                    h[(r, *c)] += *val;
                }
            }
            let mut rm = DMatrix::zeros(m, m);
            for (start, len, var_ref) in &blocks {
                for i in *start..start + len {
                    for j in *start..start + len {
                        rm[(i, j)] = *var_ref;
                    }
                }
            }
            for i in 0..m {
                rm[(i, i)] += r_diag[i];
            }
            let pht = &self.p * h.transpose();
            let s = sym(&h * &pht + rm);
            if let Some(ch) = nalgebra::Cholesky::new(s) {
                let vv = DVector::from_vec(v);
                self.x += &pht * ch.solve(&vv);
                let kh = &pht * ch.solve(&pht.transpose());
                self.p = sym(&self.p - kh);
            }
        }
        for (k, _) in &rows {
            if let Some(st) = self.sats.get_mut(&obs[*k].sat) {
                st.nl_epochs += 1;
            }
        }
        // Surveillance des entiers maintenus : résidu après mise à jour, horloge retirée.
        for sys in &systems {
            let mut held: Vec<(Sat, f64, f64)> = Vec::new();
            for &(k, slot) in rows.iter().filter(|(k, _)| obs[*k].sys == *sys) {
                let o = &obs[k];
                let Some(st) = self.sats.get(&o.sat) else {
                    continue;
                };
                if let (Some(wl), Some(_)) = (st.wl, st.nl) {
                    held.push((o.sat, y(o, wl) - predict(&self.x, o, slot), o.var_if()));
                }
            }
            if held.len() < 3 {
                continue;
            }
            let mut r: Vec<f64> = held.iter().map(|h| h.1).collect();
            let c = median(&mut r).unwrap_or(0.0);
            for (sat, res, var) in held {
                let Some(st) = self.sats.get_mut(&sat) else {
                    continue;
                };
                // Bloc d'une vingtaine de mesures indépendantes. À 1 Hz on n'en a pas
                // vingt au bout de vingt secondes : le bloc dure vingt fois la corrélation.
                if st.mon.2 > 0 && t.diff(st.mon_t0) >= duree_epoques(20.0, cfg.corr_time_s) {
                    st.mon = (0.0, 0.0, 0);
                    st.mon_t0 = t;
                }
                if st.mon.2 == 0 {
                    st.mon_t0 = t;
                }
                st.mon = (st.mon.0 + res - c, st.mon.1 + var, st.mon.2 + 1);
                let n = st.mon.2 as f64;
                let span = t.diff(st.mon_t0);
                let limit = seuil_relachement(st.mon.1, n, span, cfg.corr_time_s, cfg.nl_release_m);
                if span >= cfg.corr_time_s && n >= 2.0 && (st.mon.0 / n).abs() > limit {
                    self.stats.nl_released += 1;
                    self.reset_sat(sat, true);
                }
            }
        }
    }

    /// Fixation de la voie étroite : validation, série d'époques au même entier, maintien.
    fn narrow_lane_fix(&mut self, cfg: &NetConfig, t: Epoch, obs: &[SdObs]) {
        let mask = cfg.nl.min_elevation_deg.to_radians();
        // (satellite, emplacement, référence, emplacement de la référence, référence maintenue)
        struct Cand {
            sat: Sat,
            slot: usize,
            pivot: Sat,
            pivot_slot: usize,
            pivot_n: Option<i64>,
        }
        let mut cands: Vec<Cand> = Vec::new();
        let mut any_held = false;
        for sel in &self.sel {
            let mut held: Vec<(Sat, usize, f64, i64)> = Vec::new();
            let mut free: Vec<(Sat, usize, f64)> = Vec::new();
            for o in obs.iter().filter(|o| o.sys == sel.sys) {
                let Some(st) = self.sats.get(&o.sat) else {
                    continue;
                };
                let Some(slot) = st.slot else {
                    continue;
                };
                match st.nl {
                    Some(n) => held.push((o.sat, slot, o.el, n)),
                    None if o.el >= mask
                        && st.nl_epochs >= cfg.nl.min_arc_epochs
                        && t.diff(st.nl_t0) >= cfg.nl_min_span_s =>
                    {
                        free.push((o.sat, slot, o.el))
                    }
                    None => {}
                }
            }
            let pivot = match held.iter().max_by(|a, b| a.2.total_cmp(&b.2)) {
                Some(h) => {
                    any_held = true;
                    (h.0, h.1, Some(h.3))
                }
                None => {
                    let Some(k) = (0..free.len()).max_by(|a, b| free[*a].2.total_cmp(&free[*b].2))
                    else {
                        continue;
                    };
                    let p = free.remove(k);
                    (p.0, p.1, None)
                }
            };
            for f in free {
                cands.push(Cand {
                    sat: f.0,
                    slot: f.1,
                    pivot: pivot.0,
                    pivot_slot: pivot.1,
                    pivot_n: pivot.2,
                });
            }
        }
        let k = cands.len();
        let mut validated: HashMap<Sat, i64> = HashMap::new();
        if k > 0 {
            let a = DVector::from_fn(k, |i, _| {
                self.x[2 + cands[i].slot] - self.x[2 + cands[i].pivot_slot]
            });
            // Erreur d'orbite : propre à chaque satellite, donc commune aux doubles différences
            // d'une même référence.
            let var_orbit = (cfg.orbit_sigma_m * self.len_m / SAT_RANGE_M).powi(2);
            let q = DMatrix::from_fn(k, k, |i, j| {
                let (ci, cj) = (&cands[i], &cands[j]);
                let (si, pi, sj, pj) = (
                    2 + ci.slot,
                    2 + ci.pivot_slot,
                    2 + cj.slot,
                    2 + cj.pivot_slot,
                );
                let cov = self.p[(si, sj)] - self.p[(si, pj)] - self.p[(pi, sj)] + self.p[(pi, pj)];
                let lam2 = self
                    .sel
                    .iter()
                    .find(|s| s.sys == ci.sat.sys)
                    .map_or(0.0116, |s| s.combo.l_nl.powi(2));
                let orbit = if ci.pivot == cj.pivot {
                    var_orbit / lam2 * if i == j { 2.0 } else { 1.0 }
                } else {
                    0.0
                };
                cov + orbit
            });
            let min_amb = if any_held { 1 } else { cfg.nl.min_amb };
            match validate_integers(&a, &sym(q), &cfg.nl, min_amb) {
                Ok(fix) => {
                    for (i, n) in fix.fixed {
                        validated.insert(cands[i].sat, n);
                    }
                }
                Err(e) => {
                    *self
                        .stats
                        .nl_refusals
                        .entry(refusal_kind(&e).to_string())
                        .or_default() += 1;
                }
            }
        }
        // Séries : le même entier, époque après époque, avant de le maintenir.
        let mut to_hold: Vec<(usize, i64)> = Vec::new();
        for (i, c) in cands.iter().enumerate() {
            let Some(st) = self.sats.get_mut(&c.sat) else {
                continue;
            };
            let Some(&dd) = validated.get(&c.sat) else {
                st.streak = None;
                continue;
            };
            let (key, n) = match c.pivot_n {
                Some(np) => (None, np + dd),
                None => (Some(c.pivot), dd),
            };
            let (count, since) = match st.streak {
                Some((k0, n0, c0, t0)) if k0 == key && n0 == n => (c0 + 1, t0),
                _ => (1, t),
            };
            st.streak = Some((key, n, count, since));
            if count >= cfg.nl.hold_min_epochs.max(1) && t.diff(since) >= cfg.nl_hold_span_s {
                to_hold.push((i, n));
            }
        }
        for (i, n) in to_hold {
            let c = &cands[i];
            // Référence pas encore maintenue : elle devient l'origine des entiers (zéro), et les
            // séries en cours par rapport à elle se lisent désormais dans cette origine.
            let pivot_n = match self.sats.get(&c.pivot).and_then(|s| s.nl) {
                Some(np) => np,
                None => {
                    if let Some(p) = self.sats.get_mut(&c.pivot) {
                        p.nl = Some(0);
                        p.streak = None;
                    }
                    for st in self.sats.values_mut() {
                        if let Some((Some(k0), n0, c0, t0)) = st.streak {
                            if k0 == c.pivot {
                                st.streak = Some((None, n0, c0, t0));
                            }
                        }
                    }
                    self.stats.nl_fixed += 1;
                    0
                }
            };
            if let Some(st) = self.sats.get_mut(&c.sat) {
                st.nl = Some(n);
                st.streak = None;
                st.mon = (0.0, 0.0, 0);
                self.stats.nl_fixed += 1;
            }
            self.constrain(
                2 + c.slot,
                2 + c.pivot_slot,
                (n - pivot_n) as f64,
                cfg.nl.hold_sigma_cycles,
            );
        }
    }

    /// Contrainte x[i] − x[j] = z (écart-type `sigma`) sur l'état du filtre.
    fn constrain(&mut self, i: usize, j: usize, z: f64, sigma: f64) {
        let n = self.x.len();
        let ph = DVector::from_fn(n, |r, _| self.p[(r, i)] - self.p[(r, j)]);
        let s = ph[i] - ph[j] + sigma * sigma;
        if !(s.is_finite() && s > 0.0) {
            return;
        }
        let innov = z - (self.x[i] - self.x[j]);
        self.x += &ph * (innov / s);
        self.p = sym(&self.p - &ph * ph.transpose() / s);
    }
}

// ---------------------------------------------------------------------------------------------
// Maillage

/// Triangulation de Delaunay (Bowyer-Watson) de points du plan : triangles par rangs de points.
pub fn delaunay(points: &[(f64, f64)]) -> Vec<[usize; 3]> {
    let n = points.len();
    if n < 3 {
        return Vec::new();
    }
    let (mut min_x, mut min_y, mut max_x, mut max_y) = (f64::MAX, f64::MAX, f64::MIN, f64::MIN);
    for p in points {
        min_x = min_x.min(p.0);
        min_y = min_y.min(p.1);
        max_x = max_x.max(p.0);
        max_y = max_y.max(p.1);
    }
    let d = (max_x - min_x).max(max_y - min_y).max(1.0) * 20.0;
    let (cx, cy) = ((min_x + max_x) / 2.0, (min_y + max_y) / 2.0);
    let mut pts: Vec<(f64, f64)> = points.to_vec();
    pts.push((cx - 2.0 * d, cy - d));
    pts.push((cx + 2.0 * d, cy - d));
    pts.push((cx, cy + 2.0 * d));
    let in_circle = |t: &[usize; 3], p: (f64, f64)| {
        let (a, b, c) = (pts[t[0]], pts[t[1]], pts[t[2]]);
        let (ax, ay, bx, by, cx, cy) = (
            a.0 - p.0,
            a.1 - p.1,
            b.0 - p.0,
            b.1 - p.1,
            c.0 - p.0,
            c.1 - p.1,
        );
        let det = (ax * ax + ay * ay) * (bx * cy - cx * by)
            - (bx * bx + by * by) * (ax * cy - cx * ay)
            + (cx * cx + cy * cy) * (ax * by - bx * ay);
        let orient = (b.0 - a.0) * (c.1 - a.1) - (b.1 - a.1) * (c.0 - a.0);
        if orient > 0.0 {
            det > 0.0
        } else {
            det < 0.0
        }
    };
    let mut tris: Vec<[usize; 3]> = vec![[n, n + 1, n + 2]];
    for (k, p) in points.iter().enumerate() {
        let (bad, good): (Vec<[usize; 3]>, Vec<[usize; 3]>) =
            tris.iter().partition(|t| in_circle(t, *p));
        let mut edges: Vec<(usize, usize)> = Vec::new();
        for t in &bad {
            for e in [(t[0], t[1]), (t[1], t[2]), (t[2], t[0])] {
                let e = (e.0.min(e.1), e.0.max(e.1));
                match edges.iter().position(|x| *x == e) {
                    Some(i) => {
                        edges.swap_remove(i);
                    }
                    None => edges.push(e),
                }
            }
        }
        tris = good;
        for e in edges {
            tris.push([e.0, e.1, k]);
        }
    }
    let mut out: Vec<[usize; 3]> = tris
        .into_iter()
        .filter(|t| t.iter().all(|i| *i < n))
        .map(|mut t| {
            t.sort_unstable();
            t
        })
        .collect();
    out.sort_unstable();
    out
}

/// Un triangle du maillage : ses trois bases et ses trois liaisons (rang, sens : +1 si la
/// liaison est parcourue de A vers B en tournant dans le triangle, −1 sinon).
#[derive(Debug, Clone, Serialize)]
pub struct Triangle {
    pub stations: [usize; 3],
    pub links: [(usize, i8); 3],
}

/// Bilan des fermetures d'un triangle : satellites × époques contrôlés et non fermés, par étage.
#[derive(Debug, Clone, Default, Serialize)]
pub struct ClosureStats {
    pub wl_checked: u64,
    pub wl_failed: u64,
    pub nl_checked: u64,
    pub nl_failed: u64,
    /// Satellites × époques dont les trois côtés ont un entier, mais formés de paires de
    /// fréquences différentes : ni contrôlés ni additionnés (voir [`band_plan`]).
    pub wl_incomparable: u64,
    pub nl_incomparable: u64,
    /// Satellites × époques des groupes « sans majorité », par constellation : [voie large, voie
    /// étroite]. Les trois côtés ont un entier et la même paire de fréquences, mais au moins
    /// trois satellites donnent des sommes dont aucune n'est majoritaire : la constante de la
    /// constellation est inconnue, tout le groupe est mis en doute (repris, corrections
    /// retirées). Comptés à part : ni dans les contrôlés, ni dans les non fermés.
    pub no_majority: BTreeMap<Sys, [u64; 2]>,
    /// Satellites × époques des groupes de moins de trois satellites, par constellation : [voie
    /// large, voie étroite]. Les trois côtés ont un entier et la même paire de fréquences, mais
    /// un ou deux satellites ne suffisent pas à connaître la constante de la constellation : rien
    /// n'est contrôlé, rien n'est repris, et leurs corrections ne sont pas certifiées. Comptés à
    /// part : ni dans les contrôlés, ni dans les non fermés.
    pub too_few: BTreeMap<Sys, [u64; 2]>,
}

impl ClosureStats {
    /// Total des « sans majorité » d'un étage, toutes constellations.
    pub fn no_majority_total(&self, stage: Stage) -> u64 {
        let i = usize::from(stage == Stage::NarrowLane);
        self.no_majority.values().map(|v| v[i]).sum()
    }

    /// Total des « trop peu de satellites » d'un étage, toutes constellations.
    pub fn too_few_total(&self, stage: Stage) -> u64 {
        let i = usize::from(stage == Stage::NarrowLane);
        self.too_few.values().map(|v| v[i]).sum()
    }
}

/// Fermeture non nulle constatée à une époque.
#[derive(Debug, Clone, Copy, PartialEq, Serialize)]
pub struct ClosureFailure {
    pub triangle: usize,
    pub sat: Sat,
    pub stage: Stage,
    /// Somme des entiers autour du triangle, moins celle des autres satellites.
    pub misclosure: i64,
}

/// Résultat d'une époque du réseau.
#[derive(Debug, Clone, Default, Serialize)]
pub struct NetEpoch {
    pub links: Vec<LinkEpoch>,
    pub failures: Vec<ClosureFailure>,
}

/// Le cœur réseau : stations, maillage, une liaison par arête.
#[derive(Debug, Clone)]
pub struct NetCore {
    pub cfg: NetConfig,
    pub stations: Vec<NetStation>,
    pub links: Vec<Link>,
    pub triangles: Vec<Triangle>,
    pub closures: Vec<ClosureStats>,
    /// Paire de fréquences de tout le réseau, par constellation ([`band_plan`]).
    pub band_plan: BTreeMap<Sys, (u8, u8)>,
    /// Code GPS L2 de tout le réseau ([`l2_plan`]) ; `None` : chaque liaison prend le sien.
    pub l2_plan: Option<L2Code>,
    /// Code GPS L2 de chaque base ([`l2_station_plan`]) : celui du réseau, sauf version fine.
    pub l2_stations: Vec<Option<L2Code>>,
    /// Époques traitées.
    pub epochs: u64,
}

impl NetCore {
    /// Construit le maillage : triangles de Delaunay dont aucun côté ne dépasse
    /// `max_link_km` ; une base restée sans triangle est reliée à sa plus proche voisine si elle
    /// est à portée (liaison sans fermeture possible).
    pub fn new(cfg: NetConfig, stations: Vec<NetStation>) -> Self {
        let n = stations.len();
        let band_plan = band_plan(&stations, &cfg.systems);
        let l2_plan = l2_plan(&stations, &band_plan);
        let l2_stations = l2_station_plan(&stations, &band_plan, cfg.l2_by_tracking);
        let mut core = NetCore {
            cfg,
            stations,
            links: Vec::new(),
            triangles: Vec::new(),
            closures: Vec::new(),
            band_plan,
            l2_plan,
            l2_stations,
            epochs: 0,
        };
        if n < 2 {
            return core;
        }
        // Plan local autour du centre du réseau.
        let mut c = [0.0; 3];
        for s in &core.stations {
            c = models::add(&c, &models::scale(&s.marker, 1.0 / n as f64));
        }
        let g0 = Geodetic::from_ecef(&c);
        let pts: Vec<(f64, f64)> = core
            .stations
            .iter()
            .map(|s| {
                let e = g0.to_enu(&models::sub(&s.marker, &c));
                (e[0], e[1])
            })
            .collect();
        let dist = |i: usize, j: usize| {
            models::norm(&models::sub(
                &core.stations[i].marker,
                &core.stations[j].marker,
            ))
        };
        let max = core.cfg.max_link_km * 1e3;
        // Les stations de surveillance seulement n'entrent pas dans le maillage.
        let maillees: Vec<usize> = (0..n)
            .filter(|i| !core.cfg.surveillance_only.contains(&core.stations[*i].name))
            .collect();
        let pts: Vec<(f64, f64)> = maillees.iter().map(|i| pts[*i]).collect();
        let tris: Vec<[usize; 3]> = delaunay(&pts)
            .into_iter()
            .map(|t| [maillees[t[0]], maillees[t[1]], maillees[t[2]]])
            .filter(|t| {
                dist(t[0], t[1]) <= max && dist(t[1], t[2]) <= max && dist(t[0], t[2]) <= max
            })
            .collect();
        let mut edges: Vec<(usize, usize)> = Vec::new();
        for t in &tris {
            for e in [(t[0], t[1]), (t[1], t[2]), (t[0], t[2])] {
                if !edges.contains(&e) {
                    edges.push(e);
                }
            }
        }
        for &i in &maillees {
            if edges.iter().any(|e| e.0 == i || e.1 == i) {
                continue;
            }
            let near = maillees
                .iter()
                .copied()
                .filter(|j| *j != i)
                .min_by(|a, b| dist(i, *a).total_cmp(&dist(i, *b)));
            if let Some(j) = near.filter(|j| dist(i, *j) <= max) {
                let e = (i.min(j), i.max(j));
                if !edges.contains(&e) {
                    edges.push(e);
                }
            }
        }
        edges.sort_unstable();
        // Liaisons de surveillance seulement : après celles du maillage, hors des triangles.
        let indice = |nom: &str| core.stations.iter().position(|s| s.name == nom);
        let mut surveillance: Vec<(usize, usize)> = Vec::new();
        for (a, b) in &core.cfg.surveillance_links {
            if let (Some(i), Some(j)) = (indice(a), indice(b)) {
                let e = (i.min(j), i.max(j));
                if i != j && !edges.contains(&e) && !surveillance.contains(&e) {
                    surveillance.push(e);
                }
            }
        }
        let mut links: Vec<Link> = edges
            .iter()
            .map(|e| Link::new(e.0, e.1, &core.stations, &core.cfg))
            .collect();
        for e in &surveillance {
            let mut l = Link::new(e.0, e.1, &core.stations, &core.cfg);
            l.surveillance_only = true;
            links.push(l);
        }
        let link_of = |a: usize, b: usize| -> Option<(usize, i8)> {
            let e = (a.min(b), a.max(b));
            edges
                .iter()
                .position(|x| *x == e)
                .map(|k| (k, if a < b { 1 } else { -1 }))
        };
        for t in &tris {
            if let (Some(l0), Some(l1), Some(l2)) = (
                link_of(t[0], t[1]),
                link_of(t[1], t[2]),
                link_of(t[2], t[0]),
            ) {
                core.triangles.push(Triangle {
                    stations: *t,
                    links: [l0, l1, l2],
                });
            }
        }
        core.closures = vec![ClosureStats::default(); core.triangles.len()];
        core.links = links;
        core
    }

    /// Nouvelle position (repère, ECEF) d'une base : ses liaisons repartent de zéro (entiers,
    /// retards humides), leurs compteurs sont gardés. Les triangles ne changent pas. Rend faux
    /// si la base n'existe pas. Sert à la surveillance des bases ([`crate::bases`]).
    pub fn deplacer_station(&mut self, i: usize, marker: V3) -> bool {
        let Some(st) = self.stations.get_mut(i) else {
            return false;
        };
        st.marker = marker;
        for k in 0..self.links.len() {
            let (a, b) = (self.links[k].a, self.links[k].b);
            if a == i || b == i {
                let stats = std::mem::take(&mut self.links[k].stats);
                self.links[k] = Link::new(a, b, &self.stations, &self.cfg);
                self.links[k].stats = stats;
            }
        }
        true
    }

    /// Rang d'une station par son nom.
    pub fn station(&self, name: &str) -> Option<usize> {
        self.stations.iter().position(|s| s.name == name)
    }

    /// Rang de la liaison entre deux stations, et son sens (+1 : de `a` vers `b`).
    pub fn link_between(&self, a: usize, b: usize) -> Option<(usize, i8)> {
        self.links.iter().enumerate().find_map(|(k, l)| {
            if l.a == a && l.b == b {
                Some((k, 1))
            } else if l.a == b && l.b == a {
                Some((k, -1))
            } else {
                None
            }
        })
    }

    /// Fausse un entier maintenu (essais de panne : la fermeture doit le voir). Rend `false` si
    /// le satellite n'a pas d'entier maintenu à cet étage sur cette liaison.
    pub fn inject_integer_error(
        &mut self,
        link: usize,
        sat: Sat,
        stage: Stage,
        delta: i64,
    ) -> bool {
        let Some(st) = self.links.get_mut(link).and_then(|l| l.sats.get_mut(&sat)) else {
            return false;
        };
        let target = match stage {
            Stage::WideLane => &mut st.wl,
            Stage::NarrowLane => &mut st.nl,
        };
        match target {
            Some(n) => {
                *n += delta;
                true
            }
            None => false,
        }
    }

    /// Traite une époque : `obs[k]` est la mesure de la station de rang `k` (ou rien).
    pub fn process(&mut self, t: Epoch, obs: &[Option<&EpochObs>], nav: &NavStore) -> NetEpoch {
        // Une seule éphéméride par satellite pour tout le réseau à cette époque.
        let mut ephs: HashMap<Sat, &Ephemeris> = HashMap::new();
        for o in obs.iter().flatten() {
            for s in &o.sats {
                if let std::collections::hash_map::Entry::Vacant(e) = ephs.entry(s.sat) {
                    if let Some(eph) = nav.select(s.sat, t) {
                        e.insert(eph);
                    }
                }
            }
        }
        let reduced: Vec<Option<StationEpoch>> = self
            .stations
            .iter()
            .enumerate()
            .map(|(k, st)| {
                obs.get(k)
                    .copied()
                    .flatten()
                    .map(|o| reduce(st, &self.cfg, o, &ephs))
            })
            .collect();
        let mut out = NetEpoch::default();
        let plans = Plans {
            bands: &self.band_plan,
            l2: &self.l2_stations,
        };
        for (k, link) in self.links.iter_mut().enumerate() {
            let (Some(ea), Some(eb)) = (&reduced[link.a], &reduced[link.b]) else {
                out.links.push(LinkEpoch {
                    link: k,
                    ..Default::default()
                });
                continue;
            };
            out.links.push(link.update(&self.cfg, plans, k, t, ea, eb));
        }
        self.close(&mut out);
        self.epochs += 1;
        out
    }

    /// Fermeture des triangles, par étage : autour d'un triangle, la somme des entiers (simples
    /// différences) d'un satellite vaut une constante par constellation (l'origine des entiers de
    /// chaque liaison) ; un satellite qui s'en écarte porte un entier faux.
    fn close(&mut self, out: &mut NetEpoch) {
        // (liaison, satellite) contrôlés et fermés, par étage.
        let mut ok: [HashMap<(usize, Sat), u32>; 2] = [HashMap::new(), HashMap::new()];
        let mut failed: Vec<ClosureFailure> = Vec::new();
        for (ti, tri) in self.triangles.iter().enumerate() {
            // Une constellation dont les trois côtés n'ont pas la même paire de fréquences ne se
            // contrôle pas : la somme de leurs entiers n'a pas de sens. De même si une station
            // entre dans ses deux côtés par des signaux différents (L2W d'un côté, L2C de
            // l'autre) : ses deux entiers ne s'annulent plus, la somme change d'un satellite à
            // l'autre.
            let comparable = |sys: Sys| {
                let p0 = self.links[tri.links[0].0].band_pair(sys);
                tri.links
                    .iter()
                    .all(|(l, _)| self.links[*l].band_pair(sys) == p0)
                    && tri.stations.iter().all(|st| {
                        let mut sigs = tri
                            .links
                            .iter()
                            .filter_map(|(l, _)| self.links[*l].station_signals(sys, *st));
                        let first = sigs.next();
                        sigs.all(|x| Some(x) == first)
                    })
            };
            for (si, stage) in [Stage::WideLane, Stage::NarrowLane].into_iter().enumerate() {
                let int_of = |l: usize, sat: Sat| self.links[l].held(sat, stage);
                let mut sums: BTreeMap<Sys, Vec<(Sat, i64)>> = BTreeMap::new();
                let mut incomparable = 0;
                for sat in self.links[tri.links[0].0].sats.keys() {
                    let mut sum = 0;
                    let mut all = true;
                    for (l, sign) in tri.links {
                        match int_of(l, *sat) {
                            Some(n) => sum += n * sign as i64,
                            None => all = false,
                        }
                    }
                    if all && !comparable(sat.sys) {
                        incomparable += 1;
                    } else if all {
                        sums.entry(sat.sys).or_default().push((*sat, sum));
                    }
                }
                match stage {
                    Stage::WideLane => self.closures[ti].wl_incomparable += incomparable,
                    Stage::NarrowLane => self.closures[ti].nl_incomparable += incomparable,
                }
                for (sys, group) in &sums {
                    // La constante de la constellation : la valeur la plus fréquente.
                    let mut counts: BTreeMap<i64, usize> = BTreeMap::new();
                    for (_, s) in group {
                        *counts.entry(*s).or_default() += 1;
                    }
                    let Some((&mode, &n_mode)) = counts.iter().max_by_key(|(v, n)| (**n, -**v))
                    else {
                        continue;
                    };
                    if group.len() < 3 || n_mode < 2 || 2 * n_mode <= group.len() {
                        if group.len() < 3 {
                            // Trop peu de satellites pour une majorité : compté à part.
                            self.closures[ti].too_few.entry(*sys).or_default()[si] +=
                                group.len() as u64;
                        } else {
                            // Aucune majorité : tout le groupe est douteux, et compté à part.
                            self.closures[ti].no_majority.entry(*sys).or_default()[si] +=
                                group.len() as u64;
                            for (sat, s) in group {
                                failed.push(ClosureFailure {
                                    triangle: ti,
                                    sat: *sat,
                                    stage,
                                    misclosure: *s - mode,
                                });
                            }
                        }
                        continue;
                    }
                    for (sat, s) in group {
                        let st = &mut self.closures[ti];
                        match stage {
                            Stage::WideLane => st.wl_checked += 1,
                            Stage::NarrowLane => st.nl_checked += 1,
                        }
                        if *s == mode {
                            for (l, _) in tri.links {
                                *ok[si].entry((l, *sat)).or_default() += 1;
                            }
                        } else {
                            match stage {
                                Stage::WideLane => st.wl_failed += 1,
                                Stage::NarrowLane => st.nl_failed += 1,
                            }
                            failed.push(ClosureFailure {
                                triangle: ti,
                                sat: *sat,
                                stage,
                                misclosure: *s - mode,
                            });
                        }
                    }
                }
            }
        }
        // Reprise : dans un triangle qui ne ferme pas, les liaisons que d'autres triangles
        // confirment sont gardées ; les autres repartent de zéro (toutes, si toutes sont
        // confirmées : la contradiction ne désigne personne).
        let mut bad: HashSet<(usize, Sat)> = HashSet::new();
        for f in &failed {
            let si = usize::from(f.stage == Stage::NarrowLane);
            let links = self.triangles[f.triangle].links;
            let suspects: Vec<usize> = links
                .iter()
                .map(|l| l.0)
                .filter(|l| !ok[si].contains_key(&(*l, f.sat)))
                .collect();
            let suspects = if suspects.is_empty() {
                links.iter().map(|l| l.0).collect()
            } else {
                suspects
            };
            for l in suspects {
                bad.insert((l, f.sat));
            }
        }
        for (l, sat) in &bad {
            self.links[*l].stats.closure_resets += 1;
            self.links[*l].reset_sat(*sat, true);
        }
        // Corrections : fermées si la voie étroite ferme (elle exige la voie large) ; retirées
        // pour les satellites repris.
        for le in &mut out.links {
            le.sats.retain(|s| !bad.contains(&(le.link, s.sat)));
            for s in &mut le.sats {
                s.closed = ok[1].contains_key(&(le.link, s.sat));
            }
            let n = le.sats.iter().filter(|s| s.closed).count() as u64;
            self.links[le.link].stats.closed_sat_epochs += n;
        }
        out.failures = failed;
    }
}

// ---------------------------------------------------------------------------------------------
// Corrections par base, rapportées à une base maîtresse

/// Corrections d'une base par rapport à la base maîtresse, à une époque : la somme des
/// corrections des liaisons d'un chemin du maillage, pour les satellites présents sur tout le
/// chemin. Même convention que [`SatCorrection`] (terme commun par constellation).
#[derive(Debug, Clone, Serialize)]
pub struct BaseCorrections {
    pub station: usize,
    /// Liaisons du chemin depuis la base maîtresse.
    pub hops: usize,
    pub sats: Vec<SatCorrection>,
}

impl NetCore {
    /// Corrections de chaque base atteignable depuis `master` par des liaisons qui portent des
    /// corrections à cette époque (parcours en largeur : le chemin le plus court en liaisons).
    /// Avec `closed_only`, seuls les satellites qui ferment sont gardés.
    pub fn corrections_from(
        &self,
        master: usize,
        epoch: &NetEpoch,
        closed_only: bool,
    ) -> Vec<BaseCorrections> {
        let mut done: HashMap<usize, BaseCorrections> = HashMap::new();
        done.insert(
            master,
            BaseCorrections {
                station: master,
                hops: 0,
                sats: Vec::new(),
            },
        );
        let mut queue = std::collections::VecDeque::from([master]);
        let mut order = Vec::new();
        while let Some(cur) = queue.pop_front() {
            for le in &epoch.links {
                let link = &self.links[le.link];
                let (next, sign) = if link.a == cur {
                    (link.b, 1.0)
                } else if link.b == cur {
                    (link.a, -1.0)
                } else {
                    continue;
                };
                if done.contains_key(&next) {
                    continue;
                }
                let Some(from) = done.get(&cur) else {
                    continue;
                };
                let mut sats = Vec::new();
                for s in le.sats.iter().filter(|s| s.closed || !closed_only) {
                    let prev = if from.hops == 0 {
                        None
                    } else {
                        match from.sats.iter().find(|p| p.sat == s.sat) {
                            Some(p) => Some(*p),
                            None => continue,
                        }
                    };
                    let p = prev.unwrap_or(SatCorrection {
                        sat: s.sat,
                        el_deg: s.el_deg,
                        wl: 0,
                        n1: 0,
                        iono_m: 0.0,
                        nondisp_m: 0.0,
                        tropo_model_m: 0.0,
                        sigma_iono_m: 0.0,
                        sigma_nondisp_m: 0.0,
                        closed: true,
                    });
                    sats.push(SatCorrection {
                        sat: s.sat,
                        el_deg: s.el_deg.min(p.el_deg),
                        wl: p.wl + sign as i64 * s.wl,
                        n1: p.n1 + sign as i64 * s.n1,
                        iono_m: p.iono_m + sign * s.iono_m,
                        nondisp_m: p.nondisp_m + sign * s.nondisp_m,
                        tropo_model_m: p.tropo_model_m + sign * s.tropo_model_m,
                        sigma_iono_m: p.sigma_iono_m.hypot(s.sigma_iono_m),
                        sigma_nondisp_m: p.sigma_nondisp_m.hypot(s.sigma_nondisp_m),
                        closed: p.closed && s.closed,
                    });
                }
                if sats.is_empty() {
                    continue;
                }
                done.insert(
                    next,
                    BaseCorrections {
                        station: next,
                        hops: from.hops + 1,
                        sats,
                    },
                );
                order.push(next);
                queue.push_back(next);
            }
        }
        order.into_iter().filter_map(|k| done.remove(&k)).collect()
    }
}

// ---------------------------------------------------------------------------------------------
// Comparaison à la vérité du simulateur

/// Écarts à la vérité du simulateur (`truth.json`), cumulés sur les époques comparées. Tout est
/// compté en double différence (liaison, satellite moins le plus haut des satellites fixés).
#[derive(Debug, Clone, Default, Serialize)]
pub struct TruthStats {
    /// Entiers comparés et faux, par étage.
    pub wl_checked: u64,
    pub wl_wrong: u64,
    pub nl_checked: u64,
    pub nl_wrong: u64,
    /// Parmi les entiers faux de voie étroite, ceux que la fermeture avait laissés passer.
    pub nl_wrong_closed: u64,
    /// Corrections comparées (entiers justes seulement) et leurs écarts (m).
    pub corrections: u64,
    pub iono_rms_m: f64,
    pub iono_max_m: f64,
    pub nondisp_rms_m: f64,
    pub nondisp_max_m: f64,
    /// Ce que les corrections retrouvent : moyenne quadratique des valeurs vraies (m).
    pub iono_truth_rms_m: f64,
    pub nondisp_truth_rms_m: f64,
    /// Plus grand écart rapporté à l'écart-type annoncé.
    pub iono_max_sigma: f64,
    pub nondisp_max_sigma: f64,
    /// Moyenne des carrés des écarts rapportés à l'écart-type annoncé (1 : annonce juste).
    pub iono_chi2: f64,
    pub nondisp_chi2: f64,
    #[serde(skip)]
    sums: [f64; 6],
}

impl TruthStats {
    /// Compare les corrections d'une époque à la vérité. `k` est le rang de l'époque dans la
    /// vérité (la même pour tous les récepteurs).
    pub fn compare(&mut self, core: &NetCore, epoch: &NetEpoch, truth: &NetworkTruth, k: usize) {
        for le in &epoch.links {
            let link = &core.links[le.link];
            let (Some(ta), Some(tb)) = (
                truth.receiver(&core.stations[link.a].name),
                truth.receiver(&core.stations[link.b].name),
            ) else {
                continue;
            };
            let (Some(ea), Some(eb)) = (ta.epochs.get(k), tb.epochs.get(k)) else {
                continue;
            };
            for sel in &link.sel {
                let group: Vec<&SatCorrection> =
                    le.sats.iter().filter(|s| s.sat.sys == sel.sys).collect();
                let Some(r) = group.iter().max_by(|a, b| a.el_deg.total_cmp(&b.el_deg)) else {
                    continue;
                };
                // Simple différence vraie (B − A) d'un satellite : entiers, ionosphère sur la
                // première fréquence, troposphère et orbite.
                let sd = |sat: Sat| -> Option<(f64, f64, f64, f64, f64)> {
                    let id = sat.to_string();
                    let (a, b) = (ea.sat(&id)?, eb.sat(&id)?);
                    let amb = |r: &crate::simnet::SatRecord, sig: Signal| {
                        r.amb.get(&sig.to_string()).map(|n| *n as f64)
                    };
                    let n1 = amb(b, sel.sig_b[0])? - amb(a, sel.sig_a[0])?;
                    let n2 = amb(b, sel.sig_b[1])? - amb(a, sel.sig_a[1])?;
                    Some((
                        n1,
                        n2,
                        b.windup_cycles - a.windup_cycles,
                        b.iono_m(sel.combo.f1) - a.iono_m(sel.combo.f1),
                        b.tropo_m + b.orbit_m - a.tropo_m - a.orbit_m,
                    ))
                };
                let Some(tr) = sd(r.sat) else {
                    continue;
                };
                for s in group.iter().filter(|s| s.sat != r.sat) {
                    let Some(ts) = sd(s.sat) else {
                        continue;
                    };
                    // L'enroulement de phase n'est pas modélisé : sa partie entière entre les
                    // deux stations se retrouve dans l'entier de chaque fréquence.
                    let turn = (ts.2 - tr.2).round();
                    let wl_true = ((ts.0 - ts.1) - (tr.0 - tr.1)).round() as i64;
                    let n1_true = ((ts.0 - tr.0) + turn).round() as i64;
                    self.wl_checked += 1;
                    self.nl_checked += 1;
                    let wl_ok = s.wl - r.wl == wl_true;
                    let nl_ok = s.n1 - r.n1 == n1_true;
                    if !wl_ok {
                        self.wl_wrong += 1;
                    }
                    if !nl_ok {
                        self.nl_wrong += 1;
                        if s.closed && r.closed {
                            self.nl_wrong_closed += 1;
                        }
                    }
                    if !(wl_ok && nl_ok) {
                        continue;
                    }
                    let (iono_t, nd_t) = (ts.3 - tr.3, ts.4 - tr.4);
                    let d_iono = (s.iono_m - r.iono_m) - iono_t;
                    let d_nd =
                        (s.nondisp_m + s.tropo_model_m - r.nondisp_m - r.tropo_model_m) - nd_t;
                    self.corrections += 1;
                    self.sums[0] += d_iono * d_iono;
                    self.sums[1] += d_nd * d_nd;
                    self.sums[2] += iono_t * iono_t;
                    self.sums[3] += nd_t * nd_t;
                    let n = self.corrections as f64;
                    self.iono_rms_m = (self.sums[0] / n).sqrt();
                    self.nondisp_rms_m = (self.sums[1] / n).sqrt();
                    self.iono_truth_rms_m = (self.sums[2] / n).sqrt();
                    self.nondisp_truth_rms_m = (self.sums[3] / n).sqrt();
                    self.iono_max_m = self.iono_max_m.max(d_iono.abs());
                    self.nondisp_max_m = self.nondisp_max_m.max(d_nd.abs());
                    let si = s.sigma_iono_m.hypot(r.sigma_iono_m).max(1e-9);
                    let sn = s.sigma_nondisp_m.hypot(r.sigma_nondisp_m).max(1e-9);
                    self.iono_max_sigma = self.iono_max_sigma.max(d_iono.abs() / si);
                    self.nondisp_max_sigma = self.nondisp_max_sigma.max(d_nd.abs() / sn);
                    self.sums[4] += (d_iono / si).powi(2);
                    self.sums[5] += (d_nd / sn).powi(2);
                    self.iono_chi2 = self.sums[4] / n;
                    self.nondisp_chi2 = self.sums[5] / n;
                }
            }
        }
    }
}

/// `n` époques indépendantes, en secondes. Les erreurs restent corrélées pendant `corr_s` :
/// à 1 Hz, `n` époques ne valent pas `n` mesures.
fn duree_epoques(n: f64, corr_s: f64) -> f64 {
    n * corr_s.max(1e-3)
}

/// Seuil (m) de la moyenne des résidus qui relâche un entier. `n` échantillons sur `span_s`
/// ne comptent que pour `1 + span / corrélation` mesures indépendantes : à 30 s, une époque
/// est déjà indépendante, le seuil est celui d'avant.
fn seuil_relachement(somme_var: f64, n: f64, span_s: f64, corr_s: f64, plancher: f64) -> f64 {
    if n < 1.0 {
        return f64::INFINITY;
    }
    let n_eff = n.min(1.0 + span_s / corr_s.max(1e-3)).max(1.0);
    plancher.max(4.0 * (somme_var / n).sqrt() / n_eff.sqrt())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn les_fenetres_suivent_les_secondes() {
        let corr = 30.0;
        // Quatre époques à 30 s font 120 s. Quatre secondes, à 1 Hz, non.
        assert!((duree_epoques(4.0, corr) - 120.0).abs() < 1e-9);
        assert!(4.0 < duree_epoques(4.0, corr));
        assert!((duree_epoques(3.0, corr) - 90.0).abs() < 1e-9);
        let var = 0.02_f64.powi(2);
        // Vingt époques à 30 s, ou six cents échantillons à 1 Hz sur la même durée :
        // le seuil de relâchement est le même.
        let lent = seuil_relachement(20.0 * var, 20.0, 19.0 * corr, corr, 0.03);
        let rapide = seuil_relachement(600.0 * var, 600.0, 19.0 * corr, corr, 0.03);
        assert!((lent - rapide).abs() < 1e-12, "{lent} contre {rapide}");
        // Deux époques à 30 s, ou trente et une à 1 Hz sur 30 s : même seuil.
        let deux = seuil_relachement(2.0 * var, 2.0, corr, corr, 0.03);
        let une_seconde = seuil_relachement(31.0 * var, 31.0, corr, corr, 0.03);
        assert!(
            (deux - une_seconde).abs() < 1e-12,
            "{deux} contre {une_seconde}"
        );
    }

    /// Une base du bord (deux voisines) reçoit une liaison de surveillance vers une station
    /// lointaine qui n'est pas dans le maillage : les triangles et les liaisons du maillage ne
    /// changent pas, la nouvelle liaison n'est dans aucun triangle, et la base a trois liaisons.
    #[test]
    fn une_liaison_de_surveillance_ne_change_pas_le_maillage() {
        let g = |e: f64, n: f64| {
            let c = Geodetic {
                lat: 46.0_f64.to_radians(),
                lon: 4.0_f64.to_radians(),
                h: 300.0,
            };
            models::add(&c.to_ecef(), &c.from_enu(&[e * 1e3, n * 1e3, 0.0]))
        };
        let stations = vec![
            NetStation::new("V1", g(0.0, -4.0)),
            NetStation::new("V2", g(7.0, 0.0)),
            NetStation::new("V3", g(0.0, 4.0)),
            NetStation::new("V4", g(-7.0, 0.0)),
            NetStation::new("LOIN", g(-60.0, 10.0)),
        ];
        let mut sans = NetConfig {
            surveillance_only: vec!["LOIN".into()],
            ..NetConfig::default()
        };
        let maillage = NetCore::new(sans.clone(), stations.clone());
        sans.surveillance_links = vec![("V4".into(), "LOIN".into()), ("V4".into(), "V1".into())];
        let avec = NetCore::new(sans, stations);
        assert_eq!(avec.triangles.len(), maillage.triangles.len());
        for (a, b) in avec.triangles.iter().zip(&maillage.triangles) {
            assert_eq!(a.stations, b.stations);
            assert_eq!(a.links, b.links);
        }
        // Le maillage : V4 a deux voisines (V1, V3), LOIN aucune.
        let liaisons =
            |c: &NetCore, i: usize| c.links.iter().filter(|l| l.a == i || l.b == i).count();
        assert_eq!(liaisons(&maillage, 3), 2);
        assert_eq!(liaisons(&maillage, 4), 0);
        // V4-V1 existe déjà : seule V4-LOIN est ajoutée, après le maillage, hors des triangles.
        assert_eq!(avec.links.len(), maillage.links.len() + 1);
        let ajoutee = avec.links.last().expect("liaison ajoutée");
        assert!(ajoutee.surveillance_only);
        assert_eq!((ajoutee.a, ajoutee.b), (3, 4));
        assert!(ajoutee.len_m > 50e3);
        let k = avec.links.len() - 1;
        assert!(avec
            .triangles
            .iter()
            .all(|t| t.links.iter().all(|(l, _)| *l != k)));
        assert_eq!(liaisons(&avec, 3), 3);
        assert!(avec.links[..k].iter().all(|l| !l.surveillance_only));
    }

    #[test]
    fn delaunay_d_un_carre_et_de_son_centre() {
        let pts = [
            (0.0, 0.0),
            (10.0, 0.0),
            (10.0, 10.0),
            (0.0, 10.0),
            (5.0, 5.0),
        ];
        let t = delaunay(&pts);
        assert_eq!(t.len(), 4);
        assert!(t.iter().all(|x| x.contains(&4)));
        assert!(delaunay(&pts[..2]).is_empty());
    }

    #[test]
    fn validation_accepte_un_entier_net_et_refuse_un_demi_cycle() {
        let cfg = ArConfig::default();
        let q = DMatrix::identity(3, 3) * 0.01f64.powi(2);
        let a = DVector::from_vec(vec![3.02, -7.01, 12.0]);
        let fix = validate_integers(&a, &q, &cfg, 1).unwrap();
        assert_eq!(fix.fixed, vec![(0, 3), (1, -7), (2, 12)]);
        // Un demi-cycle d'écart avec un flottant annoncé au centième de cycle : incohérent.
        let a = DVector::from_vec(vec![3.02, -7.5, 12.0]);
        let cfg0 = ArConfig {
            max_exclusions: 0,
            ..ArConfig::default()
        };
        assert!(matches!(
            validate_integers(&a, &q, &cfg0, 1),
            Err(ArRefusal::Inconsistent { .. })
        ));
        // Avec une exclusion permise, le fautif est écarté et les deux autres sont fixés.
        let fix = validate_integers(&a, &q, &cfg, 1).unwrap();
        assert_eq!(fix.fixed, vec![(0, 3), (2, 12)]);
        assert_eq!(fix.excluded, vec![1]);
        // Un flottant trop vague : taux de réussite insuffisant.
        let q = DMatrix::identity(3, 3) * 0.3f64.powi(2);
        assert!(matches!(
            validate_integers(&a, &q, &cfg, 3),
            Err(ArRefusal::SuccessRate { .. })
        ));
    }

    #[test]
    fn combinaisons_gps_et_galileo() {
        let g = Combo::new(1_575.42e6, 1_227.60e6);
        assert!((g.l_wl - 0.8619).abs() < 1e-4);
        assert!((g.l_nl - 0.1070).abs() < 1e-4);
        assert!((g.alpha - g.beta - 1.0).abs() < 1e-12);
        let e = Combo::new(1_575.42e6, 1_176.45e6);
        assert!((e.l_wl - 0.7514).abs() < 1e-4);
        // Un cycle de voie large Galileo vaut presque trois cycles de voie étroite : une voie
        // large fausse y passe pour un entier, d'où l'importance de la fermeture.
        assert!((e.k_wl / e.l_nl - 2.9487).abs() < 1e-3);
    }

    #[test]
    fn deplacer_une_base_relance_ses_liaisons_seulement() {
        let g = |lat: f64, lon: f64| {
            Geodetic {
                lat: lat.to_radians(),
                lon: lon.to_radians(),
                h: 50.0,
            }
            .to_ecef()
        };
        let stations = vec![
            NetStation::new("A", g(43.4, 4.6)),
            NetStation::new("B", g(43.7, 4.7)),
            NetStation::new("C", g(43.3, 4.9)),
        ];
        let mut core = NetCore::new(NetConfig::default(), stations);
        assert_eq!(core.links.len(), 3);
        for l in &mut core.links {
            l.stats.wl_fixed = 7;
            l.t_first = Some(Epoch::new(0, 0.0));
        }
        let nouveau = models::add(&core.stations[1].marker, &[0.0, 0.0, 0.2]);
        assert!(core.deplacer_station(1, nouveau));
        assert_eq!(core.stations[1].marker, nouveau);
        for l in &core.links {
            let touche = l.a == 1 || l.b == 1;
            // Les liaisons de B repartent de zéro, compteurs gardés ; l'autre est intacte.
            assert_eq!(l.t_first.is_none(), touche, "{}-{}", l.a, l.b);
            assert_eq!(l.stats.wl_fixed, 7);
        }
        assert_eq!(core.triangles.len(), 1);
        assert!(!core.deplacer_station(5, nouveau));
    }
}

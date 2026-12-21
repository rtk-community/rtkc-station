//! Réseau simulé (chantier C-4, étape 2, `docs/rtk-reseau.md`) : plusieurs bases et des rovers
//! qui voient les mêmes satellites et la **même atmosphère** (`simatmo`), avec la vérité de
//! chaque mesure. C'est le banc d'essai du futur cœur réseau : il doit y retrouver ce que le
//! simulateur a mis, terme par terme.
//!
//! Un réseau, c'est autant de mondes (`sim::SimWorld`) que de récepteurs : même graine (mêmes
//! orbites, mêmes horloges et biais de satellites, mêmes erreurs d'orbite radiodiffusée), une
//! graine de récepteur chacun (biais, ambiguïtés, bruit, horloge), et une seule atmosphère.
//! Rien d'autre n'est partagé : les récepteurs sont simulés l'un après l'autre et le résultat ne
//! dépend que de la configuration (mêmes graines, mêmes mesures et même vérité, au bit près).
//!
//! La vérité s'écrit dans un fichier JSON (`NetworkTruth`) : positions, horloges, retards
//! zénithaux, et pour chaque satellite de chaque époque le contenu ionosphérique oblique, le
//! retard troposphérique, l'effet de l'erreur d'orbite, l'enroulement de phase et les ambiguïtés
//! entières. `NetworkTruth::from_json` la relit.

use crate::eph::NavStore;
use crate::models::{self, iono_delay_m, Geodetic, V3};
use crate::obs::EpochObs;
use crate::sim::{EpochTruth, Motion, SimConfig, SimWorld};
use crate::simatmo::{Atmosphere, PLANE_RADIUS_KM};
use rand::prelude::*;
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

/// Version du fichier de vérité.
pub const TRUTH_FORMAT: &str = "gnss-sim-network/1";

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Role {
    Base,
    Rover,
}

/// Un récepteur du réseau.
#[derive(Debug, Clone, PartialEq)]
pub struct NetReceiver {
    /// Nom du repère (quatre caractères de préférence : il nomme le fichier RINEX).
    pub name: String,
    pub role: Role,
    /// Position vraie du repère (point de départ d'un rover mobile).
    pub marker: Geodetic,
    pub motion: Motion,
    /// Hauteur de l'antenne au-dessus du repère (m).
    pub arp_h: f64,
    /// Graine du récepteur ; 0 : son rang dans le réseau, à partir de 1.
    pub receiver_seed: u64,
    /// Horloge du récepteur au début (s) ; `None` : une valeur propre à chaque récepteur.
    pub clock_s: Option<f64>,
}

impl NetReceiver {
    pub fn base(name: &str, marker: Geodetic) -> Self {
        NetReceiver {
            name: name.to_string(),
            role: Role::Base,
            marker,
            motion: Motion::Static,
            arp_h: 0.0,
            receiver_seed: 0,
            clock_s: None,
        }
    }

    pub fn rover(name: &str, marker: Geodetic, motion: Motion) -> Self {
        NetReceiver {
            role: Role::Rover,
            motion,
            ..NetReceiver::base(name, marker)
        }
    }
}

/// Un réseau à simuler.
#[derive(Debug, Clone)]
pub struct NetworkConfig {
    /// Réglages communs à tous les récepteurs : début, durée, cadence, graine, constellations,
    /// signaux, bruits, marées, erreurs d'orbite (`ssr_offsets`)… La position, le mouvement, la
    /// graine de récepteur, l'antenne et l'atmosphère de ce modèle ne servent pas : ils viennent
    /// de chaque récepteur et de `atmosphere`.
    pub world: SimConfig,
    pub atmosphere: Atmosphere,
    pub receivers: Vec<NetReceiver>,
}

impl NetworkConfig {
    /// Réseau vide autour d'un centre, avec l'atmosphère par défaut (journée calme) qui part du
    /// début de la simulation.
    pub fn new(center: Geodetic, world: SimConfig) -> Self {
        NetworkConfig {
            atmosphere: Atmosphere::new(center, world.start),
            world,
            receivers: Vec::new(),
        }
    }

    /// Graine du récepteur de rang `k` : la sienne, ou son rang à partir de 1.
    pub fn receiver_seed(&self, k: usize) -> u64 {
        match self.receivers.get(k).map(|r| r.receiver_seed) {
            Some(s) if s != 0 => s,
            _ => k as u64 + 1,
        }
    }

    /// Configuration du monde du récepteur de rang `k`.
    pub fn receiver_config(&self, k: usize) -> Option<SimConfig> {
        let r = self.receivers.get(k)?;
        let seed = self.receiver_seed(k);
        Some(SimConfig {
            marker: r.marker,
            motion: r.motion,
            arp_offset_enu: [0.0, 0.0, r.arp_h],
            receiver_seed: seed,
            // Horloges toutes différentes (de 10 en 10 µs), comme de vrais récepteurs.
            clk_rcv_s: r
                .clock_s
                .unwrap_or(self.world.clk_rcv_s + 1.0e-5 * (seed % 64) as f64),
            atmosphere: Some(self.atmosphere),
            ..self.world.clone()
        })
    }

    /// Coordonnées planes du réseau (est, nord, km) d'un récepteur à son point de départ.
    pub fn plane_km(&self, r: &NetReceiver) -> (f64, f64) {
        self.atmosphere.plane_km(r.marker.lat, r.marker.lon)
    }
}

/// Mesures et vérité d'un récepteur.
#[derive(Debug, Clone)]
pub struct ReceiverRun {
    pub receiver: NetReceiver,
    /// Graine de récepteur utilisée.
    pub receiver_seed: u64,
    pub obs: Vec<EpochObs>,
    pub truth: Vec<EpochTruth>,
}

/// Résultat d'une simulation de réseau.
#[derive(Debug, Clone)]
pub struct NetworkRun {
    /// Éphémérides radiodiffusées, les mêmes pour tous les récepteurs.
    pub nav: NavStore,
    pub receivers: Vec<ReceiverRun>,
}

impl NetworkRun {
    pub fn receiver(&self, name: &str) -> Option<&ReceiverRun> {
        self.receivers.iter().find(|r| r.receiver.name == name)
    }
}

/// Simule tous les récepteurs du réseau.
pub fn simulate(cfg: &NetworkConfig) -> NetworkRun {
    let mut nav = NavStore::new();
    let mut receivers = Vec::with_capacity(cfg.receivers.len());
    for (k, r) in cfg.receivers.iter().enumerate() {
        let Some(wcfg) = cfg.receiver_config(k) else {
            continue;
        };
        let mut w = SimWorld::new(wcfg);
        let (obs, truth) = w.generate_with_truth();
        if k == 0 {
            nav = w.nav.clone();
        }
        receivers.push(ReceiverRun {
            receiver: r.clone(),
            receiver_seed: cfg.receiver_seed(k),
            obs,
            truth,
        });
    }
    NetworkRun { nav, receivers }
}

// ---------------------------------------------------------------------------------------------
// Dispositions de bases, en coordonnées planes du réseau (est, nord, km)

/// Triangle équilatéral de côté `side_km`, centré, un sommet au nord.
pub fn triangle(side_km: f64) -> Vec<(f64, f64)> {
    let r = side_km / 3f64.sqrt();
    (0..3)
        .map(|k| {
            let a = std::f64::consts::TAU * k as f64 / 3.0;
            (r * a.sin(), r * a.cos())
        })
        .collect()
}

/// Maillage régulier de `nx` × `ny` bases espacées de `spacing_km`, centré, rangé d'ouest en est
/// puis du sud au nord.
pub fn grid(nx: usize, ny: usize, spacing_km: f64) -> Vec<(f64, f64)> {
    let mut out = Vec::with_capacity(nx * ny);
    for j in 0..ny {
        for i in 0..nx {
            out.push((
                (i as f64 - (nx as f64 - 1.0) / 2.0) * spacing_km,
                (j as f64 - (ny as f64 - 1.0) / 2.0) * spacing_km,
            ));
        }
    }
    out
}

/// Maillage « réaliste » : le maillage régulier, chaque base déplacée au hasard (jusqu'à un quart
/// du pas dans chaque direction), puis une base sur cinq retirée au hasard (au moins une : un
/// réseau a des trous), sans descendre sous trois bases. Reproductible : mêmes arguments, mêmes
/// bases.
pub fn sparse(nx: usize, ny: usize, spacing_km: f64, seed: u64) -> Vec<(f64, f64)> {
    let mut rng = StdRng::seed_from_u64(seed ^ 0x5EED_5A7E_11E5);
    let mut out: Vec<(f64, f64)> = grid(nx, ny, spacing_km)
        .into_iter()
        .map(|(e, n)| {
            (
                e + spacing_km * rng.gen_range(-0.25..=0.25),
                n + spacing_km * rng.gen_range(-0.25..=0.25),
            )
        })
        .collect();
    let holes = (out.len() / 5).max(1).min(out.len().saturating_sub(3));
    for _ in 0..holes {
        let k = rng.gen_range(0..out.len());
        out.remove(k);
    }
    out
}

/// Distance (km) entre deux points, en ligne droite.
pub fn distance_km(a: &Geodetic, b: &Geodetic) -> f64 {
    models::norm(&models::sub(&a.to_ecef(), &b.to_ecef())) / 1000.0
}

/// Poids du plan passant par trois points : pour des valeurs `v` connues en `a`, `b` et `c`, la
/// valeur du plan en `p` est `w[0]·v_a + w[1]·v_b + w[2]·v_c` (la somme des poids vaut 1). Les
/// points sont en coordonnées planes (est, nord). `None` si les trois points sont alignés.
pub fn plane_weights(
    a: (f64, f64),
    b: (f64, f64),
    c: (f64, f64),
    p: (f64, f64),
) -> Option<[f64; 3]> {
    let (ux, uy) = (b.0 - a.0, b.1 - a.1);
    let (vx, vy) = (c.0 - a.0, c.1 - a.1);
    let det = ux * vy - uy * vx;
    let scale = (ux * ux + uy * uy).sqrt() * (vx * vx + vy * vy).sqrt();
    if scale == 0.0 || det.abs() < 1e-12 * scale {
        return None;
    }
    let (px, py) = (p.0 - a.0, p.1 - a.1);
    let wb = (px * vy - py * vx) / det;
    let wc = (ux * py - uy * px) / det;
    Some([1.0 - wb - wc, wb, wc])
}

// ---------------------------------------------------------------------------------------------
// Fichier de vérité

/// Vérité d'un satellite vu d'un récepteur à une époque (unités dans le nom de chaque champ).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct SatRecord {
    /// Identifiant RINEX (« G05 », « E11 »).
    pub sat: String,
    pub az_deg: f64,
    pub el_deg: f64,
    /// Contenu ionosphérique oblique (TECU). Retard sur la fréquence f (Hz) : 40,3·10¹⁶·STEC/f²
    /// mètres, ajouté au code et retranché à la phase (`iono_m`).
    pub stec_tecu: f64,
    /// Contenu vertical au point de percée (TECU).
    pub vtec_tecu: f64,
    /// Retard troposphérique oblique total (m).
    pub tropo_m: f64,
    /// Distance géométrique vraie de l'antenne au satellite (m).
    pub range_m: f64,
    /// Horloge vraie du satellite à l'émission (m), retranchée aux mesures.
    pub sat_clock_m: f64,
    /// Distance au satellite vrai moins distance au satellite des éphémérides radiodiffusées (m).
    pub orbit_m: f64,
    /// Enroulement de phase (cycles), le même sur toutes les bandes.
    pub windup_cycles: f64,
    /// Ambiguïté entière par signal (« 1C », « 5Q »), en cycles.
    pub amb: BTreeMap<String, i64>,
}

impl SatRecord {
    /// Retard ionosphérique (m) sur la fréquence `f_hz`.
    pub fn iono_m(&self, f_hz: f64) -> f64 {
        iono_delay_m(self.stec_tecu, f_hz)
    }
}

/// Vérité d'une époque d'un récepteur.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct EpochRecord {
    /// Secondes depuis le début de la simulation (instant nominal des mesures).
    pub t_s: f64,
    /// Position vraie du repère (ECEF, m, sans marée).
    pub ecef: V3,
    /// Horloge du récepteur (s).
    pub clock_s: f64,
    /// Retards zénithaux hydrostatique et humide (m).
    pub zhd_m: f64,
    pub zwd_m: f64,
    pub sats: Vec<SatRecord>,
}

impl EpochRecord {
    pub fn sat(&self, id: &str) -> Option<&SatRecord> {
        self.sats.iter().find(|s| s.sat == id)
    }
}

/// Un récepteur dans le fichier de vérité.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct ReceiverTruth {
    pub name: String,
    pub role: Role,
    /// Fichier RINEX d'observations de ce récepteur, à côté du fichier de vérité.
    pub obs: String,
    /// Position vraie du repère au début (pour un rover mobile : son point de départ).
    pub lat_deg: f64,
    pub lon_deg: f64,
    pub h_m: f64,
    pub ecef: V3,
    /// La même, en coordonnées planes du réseau (km).
    pub east_km: f64,
    pub north_km: f64,
    /// Hauteur de l'antenne au-dessus du repère (m), celle de l'en-tête RINEX.
    pub arp_h_m: f64,
    pub receiver_seed: u64,
    /// Le récepteur se déplace : sa position est à lire époque par époque.
    pub moving: bool,
    pub epochs: Vec<EpochRecord>,
}

impl ReceiverTruth {
    /// Coordonnées planes (est, nord, km) du récepteur à l'époque de rang `k`.
    pub fn plane_km(&self, atmosphere: &Atmosphere, k: usize) -> Option<(f64, f64)> {
        let g = Geodetic::from_ecef(&self.epochs.get(k)?.ecef);
        Some(atmosphere.plane_km(g.lat, g.lon))
    }
}

/// Centre du réseau, en degrés (le même point que `atmosphere.origin`, en radians).
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct Center {
    pub lat_deg: f64,
    pub lon_deg: f64,
    pub h_m: f64,
}

/// Fichier de vérité d'un réseau simulé.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct NetworkTruth {
    pub format: String,
    /// Début de la simulation : date UTC lisible, et semaine / seconde GPS.
    pub start_utc: String,
    pub start_gps_week: i64,
    pub start_gps_tow: f64,
    pub duration_s: f64,
    pub interval_s: f64,
    pub seed: u64,
    /// Orbites et horloges vraies décalées des radiodiffusées (erreurs communes à tous).
    pub orbit_errors: bool,
    /// Bruits de mesure au zénith (m).
    pub noise_code_m: f64,
    pub noise_phase_m: f64,
    pub center: Center,
    /// Coordonnées planes : est = R·cos(lat₀)·(lon − lon₀), nord = R·(lat − lat₀), R en km.
    pub plane_radius_km: f64,
    /// L'atmosphère commune (angles en radians, unités dans `simatmo`).
    pub atmosphere: Atmosphere,
    /// Fichier RINEX de navigation commun.
    pub nav: String,
    pub receivers: Vec<ReceiverTruth>,
}

impl NetworkTruth {
    /// Vérité d'une simulation ; les fichiers d'observations sont nommés `<NOM>.obs`, la
    /// navigation `brdc.nav`.
    pub fn from_run(cfg: &NetworkConfig, run: &NetworkRun) -> Self {
        let start = cfg.world.start;
        let (y, mo, d, h, mi, s) = start.to_utc();
        let (week, tow) = start.to_gps();
        let o = cfg.atmosphere.origin;
        let receivers = run
            .receivers
            .iter()
            .map(|r| {
                let g = r.receiver.marker;
                let (east_km, north_km) = cfg.atmosphere.plane_km(g.lat, g.lon);
                ReceiverTruth {
                    name: r.receiver.name.clone(),
                    role: r.receiver.role,
                    obs: format!("{}.obs", r.receiver.name),
                    lat_deg: g.lat.to_degrees(),
                    lon_deg: g.lon.to_degrees(),
                    h_m: g.h,
                    ecef: g.to_ecef(),
                    east_km,
                    north_km,
                    arp_h_m: r.receiver.arp_h,
                    receiver_seed: r.receiver_seed,
                    moving: r.receiver.motion != Motion::Static,
                    epochs: r.truth.iter().map(|e| epoch_record(e, start)).collect(),
                }
            })
            .collect();
        NetworkTruth {
            format: TRUTH_FORMAT.to_string(),
            start_utc: format!("{y:04}-{mo:02}-{d:02}T{h:02}:{mi:02}:{s:06.3}Z"),
            start_gps_week: week,
            start_gps_tow: tow,
            duration_s: cfg.world.duration_s,
            interval_s: cfg.world.interval_s,
            seed: cfg.world.seed,
            orbit_errors: cfg.world.ssr_offsets,
            noise_code_m: cfg.world.noise_code,
            noise_phase_m: cfg.world.noise_phase,
            center: Center {
                lat_deg: o.lat.to_degrees(),
                lon_deg: o.lon.to_degrees(),
                h_m: o.h,
            },
            plane_radius_km: PLANE_RADIUS_KM,
            atmosphere: cfg.atmosphere,
            nav: "brdc.nav".to_string(),
            receivers,
        }
    }

    /// Texte JSON du fichier : une ligne, tous les chiffres de chaque nombre (la vérité se relit
    /// à la précision de la machine, c'est-à-dire au dernier bit près).
    pub fn to_json(&self) -> Result<Vec<u8>, serde_json::Error> {
        let mut v = serde_json::to_vec(self)?;
        v.push(b'\n');
        Ok(v)
    }

    pub fn from_json(bytes: &[u8]) -> Result<Self, serde_json::Error> {
        serde_json::from_slice(bytes)
    }

    pub fn receiver(&self, name: &str) -> Option<&ReceiverTruth> {
        self.receivers.iter().find(|r| r.name == name)
    }
}

fn epoch_record(e: &EpochTruth, start: crate::time::Epoch) -> EpochRecord {
    EpochRecord {
        t_s: e.t.diff(start),
        ecef: e.pos,
        clock_s: e.clock_s,
        zhd_m: e.zhd,
        zwd_m: e.zwd,
        sats: e
            .sats
            .iter()
            .map(|s| SatRecord {
                sat: s.sat.to_string(),
                az_deg: s.az.to_degrees(),
                el_deg: s.el.to_degrees(),
                stec_tecu: s.stec,
                vtec_tecu: s.vtec,
                tropo_m: s.tropo,
                range_m: s.range,
                sat_clock_m: s.sat_clock,
                orbit_m: s.orbit,
                windup_cycles: s.windup,
                amb: s
                    .ambiguities
                    .iter()
                    .map(|(sig, n)| (sig.to_string(), *n))
                    .collect(),
            })
            .collect(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Dispositions : triangle équilatéral centré, maillage régulier, maillage à trous
    /// reproductible.
    #[test]
    fn dispositions() {
        let t = triangle(50.0);
        assert_eq!(t.len(), 3);
        let d = |a: (f64, f64), b: (f64, f64)| ((a.0 - b.0).powi(2) + (a.1 - b.1).powi(2)).sqrt();
        for (i, j) in [(0, 1), (1, 2), (2, 0)] {
            assert!((d(t[i], t[j]) - 50.0).abs() < 1e-9);
        }
        let (se, sn) = t.iter().fold((0.0, 0.0), |s, p| (s.0 + p.0, s.1 + p.1));
        assert!(se.abs() < 1e-9 && sn.abs() < 1e-9);
        assert!(t[0].0.abs() < 1e-9 && t[0].1 > 0.0, "un sommet au nord");

        let g = grid(3, 2, 40.0);
        assert_eq!(g.len(), 6);
        assert_eq!(g[0], (-40.0, -20.0));
        assert_eq!(g[5], (40.0, 20.0));
        assert!((d(g[0], g[1]) - 40.0).abs() < 1e-9 && (d(g[0], g[3]) - 40.0).abs() < 1e-9);

        let s = sparse(4, 4, 35.0, 7);
        assert_eq!(s, sparse(4, 4, 35.0, 7));
        assert!(s != sparse(4, 4, 35.0, 8));
        // Seize nœuds, trois trous.
        assert_eq!(s.len(), 13);
        // Chaque base reste à moins d'un quart de pas de son nœud, dans chaque direction.
        for p in &s {
            assert!(grid(4, 4, 35.0)
                .iter()
                .any(|q| (p.0 - q.0).abs() <= 8.75 + 1e-9 && (p.1 - q.1).abs() <= 8.75 + 1e-9));
        }
        // Petit maillage : un trou, jamais moins de trois bases.
        for seed in 0..20 {
            assert_eq!(sparse(2, 2, 30.0, seed).len(), 3);
            assert_eq!(sparse(3, 1, 30.0, seed).len(), 3);
        }
    }

    /// Poids du plan : exacts pour toute fonction plane, aux sommets comme en dehors du triangle.
    #[test]
    fn poids_du_plan() {
        let (a, b, c) = ((-20.0, -10.0), (30.0, -5.0), (0.0, 40.0));
        let f = |p: (f64, f64)| 3.0 + 0.2 * p.0 - 0.7 * p.1;
        for p in [a, b, c, (0.0, 0.0), (5.0, 12.0), (80.0, -60.0)] {
            let w = plane_weights(a, b, c, p).unwrap();
            assert!((w[0] + w[1] + w[2] - 1.0).abs() < 1e-12);
            let v = w[0] * f(a) + w[1] * f(b) + w[2] * f(c);
            assert!((v - f(p)).abs() < 1e-10, "{p:?} : {v} au lieu de {}", f(p));
        }
        assert_eq!(plane_weights(a, b, c, a).unwrap(), [1.0, 0.0, 0.0]);
        // Dans le triangle, tous les poids sont positifs ; dehors, l'un au moins est négatif.
        assert!(plane_weights(a, b, c, (5.0, 12.0))
            .unwrap()
            .iter()
            .all(|w| *w > 0.0));
        assert!(plane_weights(a, b, c, (80.0, -60.0))
            .unwrap()
            .iter()
            .any(|w| *w < 0.0));
        // Trois points alignés : pas de plan.
        assert!(plane_weights((0.0, 0.0), (10.0, 10.0), (20.0, 20.0), (1.0, 2.0)).is_none());
        assert!(plane_weights(a, a, c, (1.0, 2.0)).is_none());
    }
}

//! Positionnement ponctuel précis (PPP) : filtre de Kalman étendu non combiné, multi-fréquence
//! et multi-constellation.
//!
//! États : position (statique, cinématique ou fixée), horloge récepteur par constellation (bruit
//! blanc : réinitialisée à chaque époque), retard troposphérique zénithal humide (marche
//! aléatoire), retard ionosphérique oblique par satellite sur la bande de référence (marche
//! aléatoire), ambiguïté de phase par satellite et par bande (constante, remise à zéro sur saut
//! de cycle), biais inter-fréquences du récepteur par constellation pour les bandes au-delà de
//! la deuxième (constants).
//!
//! Équations d'observation (satellite s, bande j, γ_j = f_ref²/f_j²) :
//!
//! ```text
//! P_j = ρ − c·dt_s + c·dt_r + m_h·ZHD + m_w·ZWD + γ_j·I + A_rcv + A_sat − b_code,j + ε
//! L_j·λ_j = ρ − c·dt_s + c·dt_r + m_h·ZHD + m_w·ZWD − γ_j·I + A_rcv + A_sat + λ_j·(N_j + W) − b_phase,j + ε
//! ```
//!
//! où ρ est la distance géométrique (Sagnac appliqué) entre le centre de phase de l'antenne
//! (position + marée terrestre + décalage ARP) et le satellite au temps d'émission, A les
//! corrections d'antenne, W l'enroulement de phase (cycles), b les biais satellites fournis
//! (convention « à ajouter » : ils apparaissent donc en −b dans le modèle).
//!
//! Détection des sauts de cycle : indicateur de verrouillage, combinaison sans géométrie et
//! Melbourne–Wübbena. Observations aberrantes : test sur l'innovation normalisée.

use crate::eph::SatState;
use crate::models::{
    self, azimuth_elevation, geometric_range, iono_delay_m, niell_mapping, phase_windup,
    pierce_point, saastamoinen_zenith, solid_tide, sun_moon_ecef, AntennaModel, Geodetic, V3,
};
use crate::obs::{EpochObs, SatObs};
use crate::provider::SatProvider;
use crate::sat::{frequency, Sat, Signal, Sys, C};
use crate::time::Epoch;
use nalgebra::{DMatrix, DVector};
use serde::{Deserialize, Serialize};
use std::collections::HashMap;

/// Itérations maximales du test a posteriori (observations écartées par époque).
const MAX_POSTFIT_ITER: usize = 8;
/// Facteurs de variance : poids d'une époque dans la moyenne glissante et plafond.
const VF_ALPHA: f64 = 0.05;
const VF_MAX: f64 = 25.0;

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub enum PosMode {
    /// Position constante.
    Static,
    /// Marche aléatoire de densité `q` (m²/s) sur chaque composante.
    Kinematic { q: f64 },
    /// Position connue et maintenue (extraction d'atmosphère, contrôle d'une base).
    Fixed([f64; 3]),
}

/// Fonction de projection de la couche ionosphérique mince (350 km) à l'élévation `el` (rad).
pub fn iono_mapping(el: f64) -> f64 {
    let re = 6_371_000.0;
    let h = 350_000.0;
    let x = (re / (re + h)) * el.max(0.0).cos();
    1.0 / (1.0 - x * x).max(1e-6).sqrt()
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct PppConfig {
    pub mode: PosMode,
    pub systems: Vec<Sys>,
    /// Bandes par constellation, dans l'ordre ; la première est la référence pour l'ionosphère.
    pub bands: Vec<(Sys, Vec<u8>)>,
    pub elevation_mask_deg: f64,
    /// Écarts-types au zénith (m) ; pondération σ² = a²·(1 + 1/sin²el)/2.
    pub sigma_code: f64,
    pub sigma_phase: f64,
    /// Facteur sur le bruit de code GLONASS (biais inter-fréquences non modélisés).
    pub glonass_code_factor: f64,
    /// Densités de bruit de processus (m²/s).
    pub q_ztd: f64,
    pub q_iono: f64,
    /// Écarts-types initiaux : position (m), ZWD (m), ionosphère (m), ambiguïté (cycles).
    pub sigma0_pos: f64,
    pub sigma0_ztd: f64,
    pub sigma0_iono: f64,
    pub sigma0_amb: f64,
    /// Au-delà de ce délai sans observation, les états d'un satellite sont réinitialisés.
    pub max_gap_s: f64,
    /// Seuil de rejet sur l'innovation normalisée.
    pub outlier_sigma: f64,
    /// Seuils de saut de cycle : combinaison sans géométrie (m) et Melbourne–Wübbena (cycles).
    pub gf_slip_m: f64,
    pub mw_slip_cycles: f64,
    /// Temps de corrélation des erreurs de mesure (s) : à cadence plus rapide, les variances
    /// sont gonflées de corrélation/Δt pour que la covariance reste honnête (multitrajet,
    /// cadence des corrections SSR) ; 0 = indépendance supposée.
    pub noise_correlation_s: f64,
    pub tides: bool,
    /// Déplacements de station en plus de la marée solide, appliqués quand `tides` est vrai :
    /// surcharge océanique (BLQ) et marée polaire (EOP). Absents par défaut.
    #[serde(default)]
    pub station_tides: crate::tides::StationTides,
    pub windup: bool,
    pub rcv_antenna: Option<AntennaModel>,
    /// Décalage du point de référence de l'antenne par rapport au point calculé (E, N, U, m).
    pub arp_offset_enu: V3,
    pub humidity: f64,
    /// Appliquer les biais de code satellite du fournisseur.
    pub use_code_bias: bool,
    /// Appliquer les biais de phase satellite du fournisseur.
    pub use_phase_bias: bool,
    /// Résolution des ambiguïtés (PPP-AR) ; demande `use_phase_bias`.
    pub ar: Option<crate::ar::ArConfig>,
    /// Ionosphère en processus de Gauss–Markov plutôt qu'en marche aléatoire : (écart-type au
    /// zénith en m sur la bande 1, temps de corrélation en s). L'état part de zéro avec cet
    /// écart-type (agrandi par la fonction de projection de la couche ionosphérique) et y est
    /// ramené sans que l'information s'accumule : c'est la contrainte honnête d'une ionosphère
    /// différentielle faible (lignes de base courtes), là où une pseudo-observation « nulle »
    /// répétée à chaque époque rend le filtre trop sûr de lui et biaise la hauteur.
    #[serde(default)]
    pub iono_gm: Option<(f64, f64)>,
}

impl Default for PppConfig {
    fn default() -> Self {
        PppConfig {
            mode: PosMode::Static,
            systems: vec![Sys::Gps, Sys::Galileo],
            bands: vec![
                (Sys::Gps, vec![1, 2, 5]),
                (Sys::Galileo, vec![1, 5, 7]),
                (Sys::Glonass, vec![1, 2]),
                (Sys::Beidou, vec![2, 7, 6]),
                (Sys::Qzss, vec![1, 2, 5]),
            ],
            elevation_mask_deg: 10.0,
            sigma_code: 0.3,
            sigma_phase: 0.003,
            glonass_code_factor: 2.0,
            q_ztd: 3e-8,
            q_iono: 1e-3,
            sigma0_pos: 30.0,
            sigma0_ztd: 0.15,
            sigma0_iono: 10.0,
            sigma0_amb: 100.0,
            max_gap_s: 60.0,
            outlier_sigma: 4.0,
            gf_slip_m: 0.05,
            mw_slip_cycles: 2.0,
            noise_correlation_s: 5.0,
            tides: true,
            station_tides: crate::tides::StationTides::default(),
            windup: true,
            rcv_antenna: None,
            arp_offset_enu: [0.0; 3],
            humidity: 0.7,
            use_code_bias: true,
            use_phase_bias: false,
            ar: None,
            iono_gm: None,
        }
    }
}

/// Attributs de signal préférés par (constellation, bande).
pub fn signal_priority(sys: Sys, band: u8) -> &'static [char] {
    match (sys, band) {
        (Sys::Gps, 1) => &['C', 'W', 'P', 'X', 'S', 'L', 'Y', 'M'],
        (Sys::Gps, 2) => &['W', 'L', 'X', 'S', 'C', 'P', 'Y', 'M', 'D'],
        (Sys::Gps, 5) => &['Q', 'X', 'I'],
        (Sys::Glonass, 1) | (Sys::Glonass, 2) => &['C', 'P'],
        (Sys::Glonass, 3) => &['Q', 'X', 'I'],
        (Sys::Galileo, 1) | (Sys::Galileo, 6) => &['C', 'X', 'B', 'A', 'Z'],
        (Sys::Galileo, 5) | (Sys::Galileo, 7) | (Sys::Galileo, 8) => &['Q', 'X', 'I'],
        (Sys::Beidou, 2) | (Sys::Beidou, 7) | (Sys::Beidou, 6) => &['I', 'X', 'Q'],
        (Sys::Beidou, 1) | (Sys::Beidou, 5) => &['P', 'X', 'D'],
        (Sys::Qzss, 1) => &['C', 'X', 'S', 'L'],
        (Sys::Qzss, 2) => &['L', 'X', 'S'],
        (Sys::Qzss, 5) => &['Q', 'X', 'I'],
        (Sys::Qzss, 6) => &['X', 'L', 'S'],
        (Sys::Sbas, 1) => &['C'],
        (Sys::Sbas, 5) => &['Q', 'X', 'I'],
        _ => &[],
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum StateKey {
    Pos(u8),
    Clk(Sys),
    Ztd,
    Iono(Sat),
    Amb(Sat, u8),
    Ifb(Sys, u8),
}

/// Suivi d'un satellite entre les époques (sauts de cycle, enroulement).
#[derive(Debug, Clone, Default)]
struct SatTrack {
    last_t: Option<Epoch>,
    windup: Option<f64>,
    /// Par bande : dernier temps de verrouillage (ms) et dernière phase (cycles).
    lock_ms: HashMap<u8, u64>,
    /// Combinaison sans géométrie précédente (m) entre la bande de référence et la deuxième.
    gf: Option<f64>,
    /// Melbourne–Wübbena : moyenne, variance, nombre, instant du premier échantillon (cycles, s).
    mw: Option<(f64, f64, usize, Epoch)>,
    /// Numéro d'arc par bande (incrémenté à chaque saut).
    arc: HashMap<u8, u32>,
    /// Époques écoulées dans l'arc courant, par bande.
    arc_epochs: HashMap<u8, u32>,
    /// Début de l'arc courant, par bande.
    arc_t0: HashMap<u8, Epoch>,
    /// Un biais de phase satellite a été appliqué à la dernière époque, par bande.
    phase_bias_ok: HashMap<u8, bool>,
    /// Dernier indicateur de demi-cycle, par bande.
    half: HashMap<u8, bool>,
    /// Rejets consécutifs de la phase (nombre, instant du premier), par bande.
    rejects: HashMap<u8, (u32, Epoch)>,
    /// Bandes dont l'ambiguïté doit repartir à la prochaine époque (phase rejetée deux fois de
    /// suite : saut non détecté probable).
    force_slip: Vec<u8>,
    el_deg: f64,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SatSolution {
    pub sat: Sat,
    pub az_deg: f64,
    pub el_deg: f64,
    /// Résidus a posteriori (m) par bande : (bande, code, phase).
    pub residuals: Vec<(u8, Option<f64>, Option<f64>)>,
    pub iono_m: Option<f64>,
    pub slip: bool,
    pub rejected: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Solution {
    pub t: Epoch,
    pub pos: V3,
    /// Covariance ECEF (lignes).
    pub cov: [[f64; 3]; 3],
    /// Écarts-types Est, Nord, Haut (m).
    pub sigma_enu: V3,
    pub ztd_wet: f64,
    pub ztd_sigma: f64,
    pub zhd: f64,
    pub clk: Vec<(Sys, f64)>,
    pub n_sat: usize,
    pub n_obs: usize,
    pub n_rejected: usize,
    pub rms_code: f64,
    pub rms_phase: f64,
    pub epochs: u64,
    pub fixed: bool,
    pub ratio: f64,
    pub sats: Vec<SatSolution>,
    /// Bilan de la résolution des ambiguïtés (taux de réussite, raison d'un refus…) ; absent
    /// sans résolution.
    #[serde(default)]
    pub ar: Option<crate::ar::ArSummary>,
}

impl Solution {
    pub fn geodetic(&self) -> Geodetic {
        Geodetic::from_ecef(&self.pos)
    }
}

#[derive(Debug, thiserror::Error)]
pub enum PppError {
    #[error("pas assez de satellites utilisables ({0})")]
    NotEnoughSats(usize),
    #[error("initialisation impossible : {0}")]
    Init(String),
    #[error("mise à jour impossible : {0}")]
    Update(String),
}

/// Observation préparée d'un satellite à une époque.
struct Prepared {
    sat: Sat,
    sys: Sys,
    /// Par bande : (bande, signal, code m, phase cycles, λ, γ, verrouillage, saut signalé).
    bands: Vec<BandObs>,
    state: SatState,
    t_tx: Epoch,
}

#[derive(Debug, Clone, Copy)]
struct BandObs {
    band: u8,
    sig: Signal,
    code: Option<f64>,
    phase: Option<f64>,
    lambda: f64,
    gamma: f64,
    lock_ms: Option<u64>,
    slip_flag: bool,
    /// Le récepteur signale une ambiguïté de demi-cycle non résolue.
    half_cycle: bool,
}

pub struct Ppp {
    pub cfg: PppConfig,
    x: DVector<f64>,
    p: DMatrix<f64>,
    keys: Vec<StateKey>,
    index: HashMap<StateKey, usize>,
    tracks: HashMap<Sat, SatTrack>,
    last_t: Option<Epoch>,
    pub epochs: u64,
    pub solution: Option<Solution>,
    /// Résultat de l'ambiguïté fixée (renseigné par le module `ar`).
    pub fixed: bool,
    pub ratio: f64,
    /// Mémoire de la résolution (références, séries d'entiers, maintien).
    pub(crate) ar_mem: crate::ar::ArMemory,
    /// Facteurs de variance du code et de la phase estimés sur les innovations (≥ 1) : si le bruit
    /// réel dépasse le modèle configuré, les variances de mesure sont gonflées d'autant, pour que
    /// la covariance du filtre (et donc les tests de la résolution) reste honnête.
    vf_code: f64,
    vf_phase: f64,
}

impl Ppp {
    pub fn new(cfg: PppConfig) -> Self {
        let mut ppp = Ppp {
            cfg,
            x: DVector::zeros(0),
            p: DMatrix::zeros(0, 0),
            keys: Vec::new(),
            index: HashMap::new(),
            tracks: HashMap::new(),
            last_t: None,
            epochs: 0,
            solution: None,
            fixed: false,
            ratio: 0.0,
            ar_mem: Default::default(),
            vf_code: 1.0,
            vf_phase: 1.0,
        };
        if let PosMode::Fixed(p) = ppp.cfg.mode {
            for k in 0..3 {
                ppp.add_state(StateKey::Pos(k as u8), p[k], 1e-12);
            }
        }
        ppp
    }

    // ----------------------------------------------------------------------------------------
    // Gestion des états

    pub fn state(&self, key: StateKey) -> Option<f64> {
        self.index.get(&key).map(|&i| self.x[i])
    }

    pub fn variance(&self, key: StateKey) -> Option<f64> {
        self.index.get(&key).map(|&i| self.p[(i, i)])
    }

    pub fn keys(&self) -> &[StateKey] {
        &self.keys
    }

    pub fn covariance(&self) -> &DMatrix<f64> {
        &self.p
    }

    pub fn values(&self) -> &DVector<f64> {
        &self.x
    }

    fn add_state(&mut self, key: StateKey, value: f64, var: f64) -> usize {
        if let Some(&i) = self.index.get(&key) {
            self.x[i] = value;
            for j in 0..self.p.nrows() {
                self.p[(i, j)] = 0.0;
                self.p[(j, i)] = 0.0;
            }
            self.p[(i, i)] = var;
            return i;
        }
        let n = self.keys.len();
        self.keys.push(key);
        self.index.insert(key, n);
        let mut x = DVector::zeros(n + 1);
        x.rows_mut(0, n).copy_from(&self.x);
        x[n] = value;
        self.x = x;
        let mut p = DMatrix::zeros(n + 1, n + 1);
        p.view_mut((0, 0), (n, n)).copy_from(&self.p);
        p[(n, n)] = var;
        self.p = p;
        n
    }

    fn remove_state(&mut self, key: StateKey) {
        let Some(i) = self.index.remove(&key) else {
            return;
        };
        self.keys.remove(i);
        self.x = self.x.clone().remove_row(i);
        self.p = self.p.clone().remove_row(i).remove_column(i);
        for (k, idx) in self.index.iter_mut() {
            let _ = k;
            if *idx > i {
                *idx -= 1;
            }
        }
    }

    /// Réinitialise un état (valeur et variance, corrélations annulées).
    fn reset_state(&mut self, key: StateKey, value: f64, var: f64) {
        self.add_state(key, value, var);
    }

    pub fn position(&self) -> Option<V3> {
        Some([
            self.state(StateKey::Pos(0))?,
            self.state(StateKey::Pos(1))?,
            self.state(StateKey::Pos(2))?,
        ])
    }

    /// Oublie tout (nouvelle convergence).
    pub fn reset(&mut self) {
        let cfg = self.cfg.clone();
        *self = Ppp::new(cfg);
    }

    // ----------------------------------------------------------------------------------------
    // Préparation des observations

    fn bands_of(&self, sys: Sys) -> &[u8] {
        self.cfg
            .bands
            .iter()
            .find(|(s, _)| *s == sys)
            .map(|(_, b)| b.as_slice())
            .unwrap_or(&[])
    }

    /// Choisit par bande le meilleur signal disposant d'un code et d'une phase.
    fn select_bands(&self, so: &SatObs, chan: Option<i8>) -> Vec<BandObs> {
        let bands = self.bands_of(so.sat.sys);
        let Some(&ref_band) = bands.first() else {
            return vec![];
        };
        let Some(f_ref) = frequency(so.sat.sys, ref_band, chan) else {
            return vec![];
        };
        let mut out = Vec::new();
        for &band in bands {
            let Some(f) = frequency(so.sat.sys, band, chan) else {
                continue;
            };
            let prio = signal_priority(so.sat.sys, band);
            let best = prio.iter().find_map(|attr| {
                so.signals.iter().find(|s| {
                    s.sig.band == band
                        && s.sig.attr == *attr
                        && s.code.is_some()
                        && s.phase.is_some()
                })
            });
            // Repli : un signal avec au moins un code.
            let best = best.or_else(|| {
                so.signals
                    .iter()
                    .find(|s| s.sig.band == band && s.code.is_some())
            });
            let Some(s) = best else {
                continue;
            };
            out.push(BandObs {
                band,
                sig: s.sig,
                code: s.code,
                phase: s.phase,
                lambda: C / f,
                gamma: (f_ref / f) * (f_ref / f),
                lock_ms: s.lock_ms,
                slip_flag: s.slip,
                half_cycle: s.half_cycle,
            });
        }
        out
    }

    /// Temps d'émission et état satellite à partir de la pseudodistance de référence.
    fn sat_state(
        &self,
        prov: &dyn SatProvider,
        sat: Sat,
        t: Epoch,
        code: f64,
    ) -> Option<(Epoch, SatState)> {
        let mut t_tx = t - code / C;
        let s0 = prov.sat_state(sat, t_tx)?;
        t_tx = t_tx - s0.clk;
        let s = prov.sat_state(sat, t_tx)?;
        t_tx = t - code / C - s.clk;
        Some((t_tx, prov.sat_state(sat, t_tx)?))
    }

    fn prepare(&self, obs: &EpochObs, prov: &dyn SatProvider) -> Vec<Prepared> {
        let mut out = Vec::new();
        for so in &obs.sats {
            if !self.cfg.systems.contains(&so.sat.sys) {
                continue;
            }
            let chan = so.glo_channel.or_else(|| prov.glo_channel(so.sat));
            let bands = self.select_bands(so, chan);
            let Some(code_ref) = bands.first().and_then(|b| b.code) else {
                continue;
            };
            let Some((t_tx, state)) = self.sat_state(prov, so.sat, obs.t, code_ref) else {
                continue;
            };
            if !state.pos.iter().all(|v| v.is_finite()) {
                continue;
            }
            out.push(Prepared {
                sat: so.sat,
                sys: so.sat.sys,
                bands,
                state,
                t_tx,
            });
        }
        out
    }

    // ----------------------------------------------------------------------------------------
    // Position par les codes (initialisation)

    fn spp(&self, prep: &[Prepared], t: Epoch) -> Result<(V3, Vec<(Sys, f64)>), PppError> {
        let mut systems: Vec<Sys> = prep.iter().map(|p| p.sys).collect();
        systems.sort_by_key(|s| *s as u8);
        systems.dedup();
        let nx = 3 + systems.len();
        let mut x = DVector::zeros(nx);
        if let Some(p) = self.position() {
            x[0] = p[0];
            x[1] = p[1];
            x[2] = p[2];
        }
        for iter in 0..12 {
            let pos = [x[0], x[1], x[2]];
            let near_earth = models::norm(&pos) > 6.0e6;
            let geo = near_earth.then(|| Geodetic::from_ecef(&pos));
            let mut rows: Vec<(DVector<f64>, f64, f64)> = Vec::new();
            for p in prep {
                let (rho, e, _) = geometric_range(&pos, &p.state.pos);
                let mut el = std::f64::consts::FRAC_PI_2;
                let mut trop = 0.0;
                if let Some(g) = &geo {
                    let (_, el_) = azimuth_elevation(g, &pos, &p.state.pos);
                    el = el_;
                    if el < self.cfg.elevation_mask_deg.to_radians() {
                        continue;
                    }
                    let (zhd, zwd) = saastamoinen_zenith(g, self.cfg.humidity);
                    let (mh, mw) = niell_mapping(g, el, models::day_of_year(t));
                    trop = zhd * mh + zwd * mw;
                }
                // Combinaison sans ionosphère si deux codes, sinon code de référence.
                let b0 = p.bands[0];
                let (Some(p0), Some(f0)) = (
                    b0.code,
                    frequency(p.sys, b0.band, None).or(Some(C / b0.lambda)),
                ) else {
                    continue;
                };
                let code = match p
                    .bands
                    .get(1)
                    .and_then(|b1| b1.code.map(|c| (c, C / b1.lambda)))
                {
                    Some((p1, f1)) => (f0 * f0 * p0 - f1 * f1 * p1) / (f0 * f0 - f1 * f1),
                    None => p0,
                };
                let si = systems.iter().position(|s| *s == p.sys).unwrap();
                let mut h = DVector::zeros(nx);
                h[0] = -e[0];
                h[1] = -e[1];
                h[2] = -e[2];
                h[3 + si] = 1.0;
                let v = code - (rho - C * p.state.clk + x[3 + si] + trop);
                let w = (el.sin().max(0.1)).powi(2);
                rows.push((h, v, w));
            }
            if rows.len() < nx {
                return Err(PppError::NotEnoughSats(rows.len()));
            }
            let mut ata = DMatrix::zeros(nx, nx);
            let mut atb = DVector::zeros(nx);
            for (h, v, w) in &rows {
                ata += h * h.transpose() * *w;
                atb += h * (*v * *w);
            }
            let dx = ata
                .lu()
                .solve(&atb)
                .ok_or_else(|| PppError::Init("système singulier".into()))?;
            x += &dx;
            if dx.rows(0, 3).norm() < 1e-4 && iter > 0 {
                break;
            }
        }
        let pos = [x[0], x[1], x[2]];
        if models::norm(&pos) < 6.0e6 || models::norm(&pos) > 7.0e6 {
            return Err(PppError::Init(format!(
                "position aberrante ({:.0} m)",
                models::norm(&pos)
            )));
        }
        Ok((
            pos,
            systems
                .iter()
                .enumerate()
                .map(|(i, s)| (*s, x[3 + i]))
                .collect(),
        ))
    }

    // ----------------------------------------------------------------------------------------
    // Sauts de cycle

    /// Détecte un saut sur les bandes d'un satellite ; retourne les bandes touchées.
    fn detect_slips(&mut self, p: &Prepared, t: Epoch) -> Vec<u8> {
        let track = self.tracks.entry(p.sat).or_default();
        let mut slipped: Vec<u8> = Vec::new();
        let dt = track.last_t.map(|l| t.diff(l)).unwrap_or(f64::INFINITY);
        let gap = dt > self.cfg.max_gap_s;
        let forced = std::mem::take(&mut track.force_slip);
        for b in &p.bands {
            let mut slip = gap || b.slip_flag || forced.contains(&b.band);
            // Le récepteur lève (ou pose) l'indicateur de demi-cycle : la phase peut sauter
            // d'un demi-cycle, l'arc repart.
            if let Some(prev) = track.half.insert(b.band, b.half_cycle) {
                if prev != b.half_cycle {
                    slip = true;
                }
            }
            if let (Some(lock), Some(prev)) = (b.lock_ms, track.lock_ms.get(&b.band).copied()) {
                if lock < prev || (lock as f64) < dt * 1e3 * 0.9 {
                    slip = true;
                }
            } else if let Some(lock) = b.lock_ms {
                if dt.is_finite() && (lock as f64) < dt * 1e3 * 0.9 {
                    slip = true;
                }
            }
            if let Some(lock) = b.lock_ms {
                track.lock_ms.insert(b.band, lock);
            }
            if slip {
                slipped.push(b.band);
            }
        }
        // Combinaisons sans géométrie et de Melbourne–Wübbena sur les deux premières bandes.
        if p.bands.len() >= 2 {
            let (b0, b1) = (p.bands[0], p.bands[1]);
            if let (Some(l0), Some(l1)) = (b0.phase, b1.phase) {
                let gf = l0 * b0.lambda - l1 * b1.lambda;
                if let Some(prev) = track.gf {
                    // Le coefficient est celui d'une époque de 30 s. À cadence plus rapide,
                    // on garde cette tolérance : un écart de bruit d'une seconde n'est pas un saut.
                    // Un cycle (environ 19 cm sur L1) reste au-dessus.
                    let dt_eff = dt.max(30.0);
                    let thr = self.cfg.gf_slip_m * (1.0 + dt_eff / 30.0).min(10.0);
                    if (gf - prev).abs() > thr && !gap {
                        for b in [b0.band, b1.band] {
                            if !slipped.contains(&b) {
                                slipped.push(b);
                            }
                        }
                    }
                }
                track.gf = Some(gf);
                if let (Some(p0), Some(p1)) = (b0.code, b1.code) {
                    let (f0, f1) = (C / b0.lambda, C / b1.lambda);
                    let lam_wl = C / (f0 - f1);
                    let mw = (f0 * l0 * b0.lambda - f1 * l1 * b1.lambda) / (f0 - f1)
                        - (f0 * p0 + f1 * p1) / (f0 + f1);
                    let mw_cyc = mw / lam_wl;
                    match track.mw {
                        Some((mean, var, n, t0))
                            if !gap && n >= 2 && t.diff(t0) >= self.cfg.noise_correlation_s =>
                        {
                            let sd = var.sqrt().max(0.5);
                            if (mw_cyc - mean).abs() > self.cfg.mw_slip_cycles.max(4.0 * sd) {
                                for b in [b0.band, b1.band] {
                                    if !slipped.contains(&b) {
                                        slipped.push(b);
                                    }
                                }
                                track.mw = Some((mw_cyc, 1.0, 1, t));
                            } else {
                                let n1 = (n + 1) as f64;
                                let mean1 = mean + (mw_cyc - mean) / n1;
                                let var1 = var + ((mw_cyc - mean) * (mw_cyc - mean1) - var) / n1;
                                track.mw = Some((mean1, var1.max(0.01), n + 1, t0));
                            }
                        }
                        Some((mean, var, n, t0)) if !gap => {
                            let n1 = (n + 1) as f64;
                            let mean1 = mean + (mw_cyc - mean) / n1;
                            let var1 = var + ((mw_cyc - mean) * (mw_cyc - mean1) - var) / n1;
                            track.mw = Some((mean1, var1.max(0.01), n + 1, t0));
                        }
                        _ => track.mw = Some((mw_cyc, 1.0, 1, t)),
                    }
                }
            }
        }
        if !slipped.is_empty() {
            // Un saut sur une bande remet aussi MW/GF à zéro.
            track.mw = None;
            if slipped.len() >= 2 {
                track.gf = None;
            }
            for b in &slipped {
                *track.arc.entry(*b).or_default() += 1;
                track.arc_epochs.insert(*b, 0);
                track.arc_t0.insert(*b, t);
            }
        }
        for b in &p.bands {
            track.arc_t0.entry(b.band).or_insert(t);
            *track.arc_epochs.entry(b.band).or_default() += 1;
        }
        track.last_t = Some(t);
        slipped
    }

    // ----------------------------------------------------------------------------------------
    // Époque

    pub fn process(
        &mut self,
        obs: &EpochObs,
        prov: &dyn SatProvider,
    ) -> Result<Solution, PppError> {
        self.process_with(obs, prov, None)
    }

    /// Comme `process`, avec un modèle d'ionosphère externe (régional ou SSR) appliqué en
    /// pseudo-observation sur chaque état ionosphérique : contrainte PPP-RTK (module `atmo`).
    pub fn process_with(
        &mut self,
        obs: &EpochObs,
        prov: &dyn SatProvider,
        iono: Option<&dyn crate::atmo::IonoModel>,
    ) -> Result<Solution, PppError> {
        let t = obs.t;
        let prep = self.prepare(obs, prov);
        if prep.len() < 4 {
            return Err(PppError::NotEnoughSats(prep.len()));
        }

        // Position initiale.
        if self.position().is_none() {
            let (pos, clks) = self.spp(&prep, t)?;
            for k in 0..3 {
                self.add_state(StateKey::Pos(k as u8), pos[k], self.cfg.sigma0_pos.powi(2));
            }
            for (s, c) in clks {
                self.add_state(StateKey::Clk(s), c, 1e8);
            }
        }

        // Prédiction.
        let dt = self.last_t.map(|l| t.diff(l)).unwrap_or(0.0).max(0.0);
        // Gonflement des variances de mesure quand les époques sont plus rapprochées que le
        // temps de corrélation des erreurs.
        let infl = if dt > 0.0 && self.cfg.noise_correlation_s > 0.0 {
            (self.cfg.noise_correlation_s / dt).max(1.0)
        } else {
            1.0
        };
        match self.cfg.mode {
            PosMode::Static | PosMode::Fixed(_) => {}
            PosMode::Kinematic { q } => {
                for k in 0..3 {
                    let i = self.index[&StateKey::Pos(k)];
                    self.p[(i, i)] += q * dt;
                }
            }
        }
        if let Some(&i) = self.index.get(&StateKey::Ztd) {
            self.p[(i, i)] += self.cfg.q_ztd * dt;
        }
        let keys = self.keys.clone();
        for k in &keys {
            if let StateKey::Iono(sat) = k {
                let i = self.index[k];
                match self.cfg.iono_gm {
                    // Gauss–Markov : x ← φ·x, P ← Φ P Φᵀ + σ²(1 − φ²).
                    Some((sz, tau)) if tau > 0.0 => {
                        let phi = (-dt.max(0.0) / tau).exp();
                        let el = self.tracks.get(sat).map_or(0.5, |t| t.el_deg.to_radians());
                        let sd = sz * iono_mapping(el);
                        self.x[i] *= phi;
                        for j in 0..self.p.nrows() {
                            self.p[(i, j)] *= phi;
                            self.p[(j, i)] *= phi;
                        }
                        self.p[(i, i)] += sd * sd * (1.0 - phi * phi);
                    }
                    _ => self.p[(i, i)] += self.cfg.q_iono * dt,
                }
            }
        }
        // Horloges : bruit blanc.
        for k in &keys {
            if let StateKey::Clk(_) = k {
                let i = self.index[k];
                for j in 0..self.p.nrows() {
                    self.p[(i, j)] = 0.0;
                    self.p[(j, i)] = 0.0;
                }
                self.p[(i, i)] = 1e8;
            }
        }
        // États des satellites absents trop longtemps.
        let absent: Vec<Sat> = self
            .tracks
            .iter()
            .filter(|(s, tr)| {
                !prep.iter().any(|p| p.sat == **s)
                    && tr.last_t.is_some_and(|l| t.diff(l) > self.cfg.max_gap_s)
            })
            .map(|(s, _)| *s)
            .collect();
        for s in absent {
            self.drop_sat(s);
        }

        // Géométrie commune.
        let pos = self.position().unwrap();
        let geo = Geodetic::from_ecef(&pos);
        let (sun, _) = sun_moon_ecef(t);
        let tide = if self.cfg.tides {
            models::add(
                &solid_tide(&pos, t),
                &self.cfg.station_tides.displacement(&geo, t),
            )
        } else {
            [0.0; 3]
        };
        let arp = geo.from_enu(&self.cfg.arp_offset_enu);
        let r_ant = models::add(&models::add(&pos, &tide), &arp);
        let (zhd, zwd0) = saastamoinen_zenith(&geo, self.cfg.humidity);
        let doy = models::day_of_year(t);
        if !self.index.contains_key(&StateKey::Ztd) {
            self.add_state(StateKey::Ztd, zwd0, self.cfg.sigma0_ztd.powi(2));
        }
        let mask = self.cfg.elevation_mask_deg.to_radians();

        // Sauts de cycle et initialisation des états.
        let mut slips: HashMap<Sat, Vec<u8>> = HashMap::new();
        let mut usable: Vec<usize> = Vec::new();
        let mut geom: Vec<(f64, f64, V3, f64, f64, f64)> = Vec::new(); // az, el, e, rho, mh, mw
        for (i, p) in prep.iter().enumerate() {
            let (_, el) = azimuth_elevation(&geo, &r_ant, &p.state.pos);
            if el < mask {
                geom.push((0.0, el, [0.0; 3], 0.0, 0.0, 0.0));
                continue;
            }
            let (rho, e, sat_rot) = geometric_range(&r_ant, &p.state.pos);
            let (az, el) = azimuth_elevation(&geo, &r_ant, &sat_rot);
            let (mh, mw) = niell_mapping(&geo, el, doy);
            geom.push((az, el, e, rho, mh, mw));
            usable.push(i);
            let s = self.detect_slips(p, t);
            if !s.is_empty() {
                slips.insert(p.sat, s);
            }
            if !self.cfg.systems.contains(&p.sys) {
                continue;
            }
            if !self.index.contains_key(&StateKey::Clk(p.sys)) {
                self.add_state(StateKey::Clk(p.sys), 0.0, 1e8);
            }
        }
        if usable.len() < 4 {
            return Err(PppError::NotEnoughSats(usable.len()));
        }

        // Horloges : estimation préalable par la médiane des résidus de code de référence
        // (le test d'innovation en a besoin).
        for sys in self.cfg.systems.clone() {
            let mut res: Vec<f64> = Vec::new();
            for &i in &usable {
                let p = &prep[i];
                if p.sys != sys {
                    continue;
                }
                let (_, _, _, rho, mh, mw) = geom[i];
                let b0 = p.bands[0];
                let Some(code) = b0.code else { continue };
                let iono = self.state(StateKey::Iono(p.sat)).unwrap_or(0.0);
                let ztd = self.state(StateKey::Ztd).unwrap_or(zwd0);
                let bias = if self.cfg.use_code_bias {
                    prov.code_bias(p.sat, b0.sig, t).unwrap_or(0.0)
                } else {
                    0.0
                };
                res.push(
                    code - (rho - C * p.state.clk + mh * zhd + mw * ztd + b0.gamma * iono - bias),
                );
            }
            if !res.is_empty() {
                res.sort_by(|a, b| a.total_cmp(b));
                let med = res[res.len() / 2];
                if let Some(&i) = self.index.get(&StateKey::Clk(sys)) {
                    self.x[i] = med;
                }
            }
        }

        // Construction des observations.
        struct Row {
            key_sat: Sat,
            band: u8,
            is_phase: bool,
            h: Vec<(usize, f64)>,
            v: f64,
            r: f64,
            fresh: bool,
        }
        let mut rows: Vec<Row> = Vec::new();
        let mut sat_info: Vec<(Sat, f64, f64, bool)> = Vec::new();
        for &i in &usable {
            let p = &prep[i];
            let (az, el, e, rho, mh, mw) = geom[i];
            let slipped = slips.get(&p.sat).cloned().unwrap_or_default();
            sat_info.push((p.sat, az, el, !slipped.is_empty()));
            if let Some(tr) = self.tracks.get_mut(&p.sat) {
                tr.el_deg = el.to_degrees();
            }
            let clk_i = self.index[&StateKey::Clk(p.sys)];
            let ztd_i = self.index[&StateKey::Ztd];
            let pos_i = [
                self.index[&StateKey::Pos(0)],
                self.index[&StateKey::Pos(1)],
                self.index[&StateKey::Pos(2)],
            ];
            let w_el = (1.0 + 1.0 / el.sin().powi(2)) / 2.0;
            let code_fact = if p.sys == Sys::Glonass {
                self.cfg.glonass_code_factor
            } else {
                1.0
            };
            let rcv_antenna = self.cfg.rcv_antenna.clone();
            let ant_rcv = |band: u8| {
                rcv_antenna
                    .as_ref()
                    .map(|a| a.receiver_correction(p.sys, band, az, el))
                    .unwrap_or(0.0)
            };
            // Enroulement de phase.
            let windup = if self.cfg.windup {
                let prev = self.tracks.get(&p.sat).and_then(|tr| tr.windup);
                let w = phase_windup(&r_ant, &geo, &p.state.pos, &sun, prev);
                if let Some(tr) = self.tracks.get_mut(&p.sat) {
                    tr.windup = Some(w);
                }
                w
            } else {
                0.0
            };
            // Ionosphère : initialisation par les codes si nécessaire.
            let iono_key = StateKey::Iono(p.sat);
            let mut fresh_iono = false;
            if !self.index.contains_key(&iono_key) {
                let (init, var) = match self.cfg.iono_gm {
                    // Ionosphère faible connue a priori : zéro et l'écart-type du processus.
                    Some((sz, _)) => (0.0, (sz * iono_mapping(el)).powi(2)),
                    None => (
                        match (
                            p.bands.first().and_then(|b| b.code),
                            p.bands.get(1).and_then(|b| b.code),
                        ) {
                            (Some(p0), Some(p1)) => (p1 - p0) / (p.bands[1].gamma - 1.0),
                            _ => 0.0,
                        },
                        self.cfg.sigma0_iono.powi(2),
                    ),
                };
                self.add_state(iono_key, init.clamp(-100.0, 100.0), var);
                fresh_iono = true;
            }
            let iono_i = self.index[&iono_key];
            let base = rho - C * p.state.clk + self.x[clk_i] + mh * zhd + mw * self.x[ztd_i];
            // Biais de code satellite connus pour la bande de référence ? Si oui, le code d'une
            // autre bande sans biais publié (GPS C5, Galileo C7 chez CODE) est écarté : son biais
            // propre au satellite passerait dans l'ionosphère estimée et fausserait la partie
            // fractionnaire de toutes ses ambiguïtés.
            let ref_code_bias = self.cfg.use_code_bias
                && p.bands
                    .first()
                    .is_some_and(|b0| prov.code_bias(p.sat, b0.sig, t).is_some());
            // De même pour la phase : avec des biais de phase publiés pour la bande de référence,
            // une bande qui n'en a pas (GPS L5 chez CODE) est écartée tout entière. Ses horloges ne
            // s'y rapportent pas (biais d'horloge inter-fréquences variable des GPS IIF sur L5) :
            // gardée, elle fausse la position et produit de fausses fixations.
            let ref_phase_bias = self.cfg.use_phase_bias
                && p.bands
                    .first()
                    .is_some_and(|b0| prov.phase_bias(p.sat, b0.sig, t).is_some());
            for (bi, b) in p.bands.iter().enumerate() {
                if ref_phase_bias && bi > 0 && prov.phase_bias(p.sat, b.sig, t).is_none() {
                    continue;
                }
                let a_rcv = ant_rcv(b.band);
                let ifb_key = StateKey::Ifb(p.sys, b.band);
                // Biais inter-fréquences de code du récepteur : bandes 3 et suivantes ; aussi la
                // bande 2 quand l'ionosphère est contrainte (Gauss–Markov) : l'écart de biais de
                // code entre bandes ne peut plus se loger dans une ionosphère libre.
                let ifb_i = if bi >= 2 || (bi == 1 && self.cfg.iono_gm.is_some()) {
                    Some(match self.index.get(&ifb_key) {
                        Some(&i) => i,
                        None => self.add_state(ifb_key, 0.0, 100.0),
                    })
                } else {
                    None
                };
                let ifb = ifb_i.map(|i| self.x[i]).unwrap_or(0.0);
                // Centre de phase satellite propre à la bande (SP3 : rapporté au centre de masse).
                let d_pco = prov
                    .sat_pco_delta(p.sat, b.band, p.t_tx)
                    .map(|d| e[0] * d[0] + e[1] * d[1] + e[2] * d[2])
                    .unwrap_or(0.0);
                let r_code = self.cfg.sigma_code.powi(2)
                    * w_el
                    * code_fact
                    * code_fact
                    * infl
                    * self.vf_code;
                let r_phase = self.cfg.sigma_phase.powi(2) * w_el * infl * self.vf_phase;
                let code_bias = if self.cfg.use_code_bias {
                    prov.code_bias(p.sat, b.sig, t)
                } else {
                    None
                };
                let code_usable = !(ref_code_bias && bi > 0 && code_bias.is_none());
                if let Some(code) = b.code.filter(|_| code_usable) {
                    let bias = code_bias.unwrap_or(0.0);
                    let hval = base + d_pco + b.gamma * self.x[iono_i] + a_rcv - bias + ifb;
                    let mut h = vec![
                        (pos_i[0], -e[0]),
                        (pos_i[1], -e[1]),
                        (pos_i[2], -e[2]),
                        (clk_i, 1.0),
                        (ztd_i, mw),
                        (iono_i, b.gamma),
                    ];
                    if let Some(i) = ifb_i {
                        h.push((i, 1.0));
                    }
                    rows.push(Row {
                        key_sat: p.sat,
                        band: b.band,
                        is_phase: false,
                        h,
                        v: code - hval,
                        r: r_code,
                        fresh: fresh_iono,
                    });
                }
                if let Some(phase) = b.phase {
                    let amb_key = StateKey::Amb(p.sat, b.band);
                    let pb = if self.cfg.use_phase_bias {
                        prov.phase_bias(p.sat, b.sig, t)
                    } else {
                        None
                    };
                    let bias = pb.map(|(v, _)| v).unwrap_or(0.0);
                    if let Some(tr) = self.tracks.get_mut(&p.sat) {
                        tr.phase_bias_ok
                            .insert(b.band, pb.is_some_and(|(_, int)| int) && !b.half_cycle);
                    }
                    let h0 =
                        base + d_pco - b.gamma * self.x[iono_i] + a_rcv + b.lambda * windup - bias;
                    let y = phase * b.lambda;
                    let mut fresh = false;
                    let need_init = !self.index.contains_key(&amb_key) || slipped.contains(&b.band);
                    let amb_i = if need_init {
                        let n0 = (y - h0) / b.lambda;
                        fresh = true;
                        self.reset_state(amb_key, n0, self.cfg.sigma0_amb.powi(2));
                        self.index[&amb_key]
                    } else {
                        self.index[&amb_key]
                    };
                    let hval = h0 + b.lambda * self.x[amb_i];
                    let h = vec![
                        (pos_i[0], -e[0]),
                        (pos_i[1], -e[1]),
                        (pos_i[2], -e[2]),
                        (clk_i, 1.0),
                        (ztd_i, mw),
                        (iono_i, -b.gamma),
                        (amb_i, b.lambda),
                    ];
                    rows.push(Row {
                        key_sat: p.sat,
                        band: b.band,
                        is_phase: true,
                        h,
                        v: y - hval,
                        r: r_phase,
                        fresh: fresh || fresh_iono,
                    });
                }
            }
        }

        // Contrainte ionosphérique externe (PPP-RTK) : pseudo-observations sur les **différences
        // entre satellites** des états ionosphériques (référence : le plus haut de la
        // constellation), ce qui laisse libre le biais de code du récepteur, commun à tous.
        if let Some(model) = iono {
            // Troposphère : ZWD du modèle en pseudo-observation sur l'état ZWD.
            if let Some((zwd, sigma)) = model.zwd_m(geo.lat, geo.lon, geo.h, t) {
                let ztd_i = self.index[&StateKey::Ztd];
                rows.push(Row {
                    key_sat: prep[usable[0]].sat,
                    band: 0,
                    is_phase: false,
                    h: vec![(ztd_i, 1.0)],
                    v: zwd - self.x[ztd_i],
                    r: sigma.max(0.001).powi(2),
                    fresh: true,
                });
            }
            let mut by_sys: HashMap<Sys, Vec<(usize, f64, f64, f64)>> = HashMap::new(); // idx état, el, valeur m, σ m
            for &i in &usable {
                let p = &prep[i];
                let (az, el, _, _, _, _) = geom[i];
                let Some(f1) = p.bands.first().map(|b| C / b.lambda) else {
                    continue;
                };
                let (lat_pp, lon_pp, mf) = pierce_point(&geo, az, el, crate::atmo::H_IONO_KM);
                let Some((stec_tecu, sigma_tecu)) = model.stec_tecu(p.sat, lat_pp, lon_pp, mf, t)
                else {
                    continue;
                };
                let Some(&iono_i) = self.index.get(&StateKey::Iono(p.sat)) else {
                    continue;
                };
                by_sys.entry(p.sys).or_default().push((
                    iono_i,
                    el,
                    iono_delay_m(stec_tecu, f1),
                    iono_delay_m(sigma_tecu, f1).max(0.005),
                ));
            }
            for (_, v) in by_sys {
                let Some(r) = v.iter().max_by(|a, b| a.1.total_cmp(&b.1)).copied() else {
                    continue;
                };
                for o in &v {
                    if o.0 == r.0 {
                        continue;
                    }
                    rows.push(Row {
                        key_sat: prep[usable[0]].sat, // non rattachée à un satellite précis
                        band: 0,
                        is_phase: false,
                        h: vec![(o.0, 1.0), (r.0, -1.0)],
                        v: (o.2 - r.2) - (self.x[o.0] - self.x[r.0]),
                        r: o.3 * o.3 + r.3 * r.3,
                        fresh: true,
                    });
                }
            }
        }

        // Test d'innovation (itéré : on écarte la pire observation à chaque tour). L'horloge du
        // récepteur, bruit blanc, a une variance a priori énorme : ce test ne voit que les erreurs
        // grossières ; les sauts de cycle non détectés et les pics de multitrajet sont écartés
        // par le test a posteriori qui suit la mise à jour.
        let n = self.keys.len();
        let mut active: Vec<bool> = vec![true; rows.len()];
        let mut rejected = 0usize;
        loop {
            let mut worst: Option<(usize, f64)> = None;
            for (k, row) in rows.iter().enumerate() {
                if !active[k] || row.fresh {
                    continue;
                }
                // s² = h P hᵀ + r
                let mut hph = 0.0;
                for (i, hi) in &row.h {
                    for (j, hj) in &row.h {
                        hph += hi * self.p[(*i, *j)] * hj;
                    }
                }
                let s = (hph + row.r).sqrt();
                let z = row.v.abs() / s;
                if z > self.cfg.outlier_sigma && worst.is_none_or(|(_, w)| z > w) {
                    worst = Some((k, z));
                }
            }
            match worst {
                Some((k, _)) => {
                    active[k] = false;
                    rejected += 1;
                }
                None => break,
            }
            if rejected > rows.len() / 3 {
                break;
            }
        }

        // Mise à jour de Kalman, itérée avec un test a posteriori : tant qu'un résidu dépasse
        // `outlier_sigma` écarts-types de sa mesure, la pire observation est écartée et la mise à
        // jour refaite depuis l'état prédit (comme RTKLIB en PPP).
        let x0 = self.x.clone();
        let p0 = self.p.clone();
        let mut postfit_iter = 0;
        let (dx, post, hm, r, kg, m_idx) = loop {
            let m: Vec<usize> = (0..rows.len()).filter(|k| active[*k]).collect();
            if m.len() < 4 {
                return Err(PppError::Update(format!(
                    "{} observations restantes",
                    m.len()
                )));
            }
            let mut hm = DMatrix::zeros(m.len(), n);
            let mut v = DVector::zeros(m.len());
            let mut r = DMatrix::zeros(m.len(), m.len());
            for (row_i, &k) in m.iter().enumerate() {
                for (i, hi) in &rows[k].h {
                    hm[(row_i, *i)] += hi;
                }
                v[row_i] = rows[k].v;
                r[(row_i, row_i)] = rows[k].r;
            }
            let pht = &p0 * hm.transpose();
            let s = &hm * &pht + &r;
            let chol = nalgebra::Cholesky::new(s).ok_or_else(|| {
                PppError::Update("covariance d'innovation non définie positive".into())
            })?;
            let kg = chol.solve(&pht.transpose()).transpose(); // K = P Hᵀ S⁻¹
            let dx = &kg * &v;
            // Résidus a posteriori.
            let post: Vec<f64> = (0..rows.len())
                .map(|k| {
                    let mut hdx = 0.0;
                    for (i, hi) in &rows[k].h {
                        hdx += hi * dx[*i];
                    }
                    rows[k].v - hdx
                })
                .collect();
            // Détection : un résidu dépasse `outlier_sigma` écarts-types de sa mesure. Sont
            // laissées hors du test les phases dont l'ambiguïté vient d'être créée (leur résidu y
            // passe tout entier) et les pseudo-observations externes (bande 0) ; un code neuf est
            // testé, car l'ionosphère neuve n'absorbe que l'écart entre ses deux bandes (#177).
            // Désignation : la ligne au plus grand résidu normé par son propre écart-type
            // (r²·(S⁻¹)ₖₖ, test w de Baarda). Normé par le seul bruit de mesure, le résidu accuse
            // les lignes saines qu'une phase fausse a tirées quand la position est peu contrainte
            // (cinématique), et la phase fausse reste.
            let mut worst: Option<(usize, f64)> = None;
            if postfit_iter < MAX_POSTFIT_ITER && rejected < rows.len() / 3 {
                let mut detected = false;
                for (k, row) in rows.iter().enumerate() {
                    if !active[k] || (row.fresh && (row.is_phase || row.band == 0)) {
                        continue;
                    }
                    if post[k].abs() / row.r.sqrt() > self.cfg.outlier_sigma {
                        detected = true;
                    }
                }
                if detected {
                    let sinv = chol.inverse();
                    for (row_i, &k) in m.iter().enumerate() {
                        let row = &rows[k];
                        if row.fresh && (row.is_phase || row.band == 0) {
                            continue;
                        }
                        let qv = row.r * row.r * sinv[(row_i, row_i)];
                        let w = post[k].abs() / qv.max(1e-30).sqrt();
                        if worst.is_none_or(|(_, x)| w > x) {
                            worst = Some((k, w));
                        }
                    }
                }
            }
            match worst {
                Some((k, _)) => {
                    active[k] = false;
                    rejected += 1;
                    postfit_iter += 1;
                    // Un code neuf rejeté : son satellite vient (re)naître et ses mesures se
                    // contredisent. Ses autres lignes neuves qui touchent son ionosphère neuve
                    // (code de la bande 0, phases) sont écartées pour cette époque : sinon le
                    // code de la bande 0, exempté, fixe seul l'ionosphère neuve avec l'erreur, et
                    // les bons codes des époques suivantes sont ensuite rejetés sans fin (#177).
                    // L'état garde sa valeur initiale et sa variance, et se règle à l'époque
                    // suivante.
                    if rows[k].fresh && !rows[k].is_phase {
                        if let Some(&ii) = self.index.get(&StateKey::Iono(rows[k].key_sat)) {
                            for (j, rj) in rows.iter().enumerate() {
                                if active[j]
                                    && rj.fresh
                                    && rj.key_sat == rows[k].key_sat
                                    && rj.h.iter().any(|&(i, _)| i == ii)
                                {
                                    active[j] = false;
                                    rejected += 1;
                                }
                            }
                        }
                    }
                }
                None => break (dx, post, hm, r, kg, m),
            }
        };
        self.x = &x0 + &dx;
        let ikh = DMatrix::identity(n, n) - &kg * &hm;
        self.p = &ikh * &p0 * ikh.transpose() + &kg * &r * kg.transpose();
        // Symétrisation.
        let pt = self.p.transpose();
        self.p = (&self.p + pt) * 0.5;

        // Facteurs de variance (estimation des composantes de variance) : sur les observations
        // retenues, Σ v̂² / Σ (r − h P⁺ hᵀ) estime le rapport entre le bruit réel et le bruit
        // modélisé, pour le code et pour la phase séparément (h est creux : le calcul est léger).
        // Moyenne glissante, jamais sous 1 : le modèle configuré reste un plancher.
        {
            let mut acc = [(0.0f64, 0.0f64, 0usize); 2]; // Σ v̂², Σ redondance, nombre
            for &k in &m_idx {
                let row = &rows[k];
                if row.fresh || row.band == 0 {
                    continue;
                }
                let mut hph = 0.0;
                for (i, hi) in &row.h {
                    for (j, hj) in &row.h {
                        hph += hi * self.p[(*i, *j)] * hj;
                    }
                }
                let red = row.r - hph;
                if red > 0.0 {
                    let a = &mut acc[row.is_phase as usize];
                    a.0 += post[k] * post[k];
                    a.1 += red;
                    a.2 += 1;
                }
            }
            for (i, vf) in [&mut self.vf_code, &mut self.vf_phase]
                .into_iter()
                .enumerate()
            {
                let (sv, sr, cnt) = acc[i];
                if cnt >= 4 && sr > 0.0 {
                    // Rapport au bruit configuré (les variances r sont déjà gonflées de vf).
                    let u = sv / sr * *vf;
                    *vf = (*vf + VF_ALPHA * (u - *vf)).clamp(1.0, VF_MAX);
                }
            }
        }

        // Phases écartées : un pic isolé peut être du multitrajet. Deux rejets qui durent
        // au moins le temps de corrélation, c'est un saut non détecté : l'ambiguïté repart.
        // À 30 s, le deuxième rejet est déjà assez loin. À 1 Hz, deux secondes ne suffisent pas.
        let corr = self.cfg.noise_correlation_s;
        for (k, row) in rows.iter().enumerate() {
            if !row.is_phase || row.band == 0 {
                continue;
            }
            let Some(tr) = self.tracks.get_mut(&row.key_sat) else {
                continue;
            };
            if active[k] {
                tr.rejects.remove(&row.band);
            } else {
                let (n, t0) = {
                    let e = tr.rejects.entry(row.band).or_insert((0, t));
                    e.0 += 1;
                    *e
                };
                if n >= 2 && t.diff(t0) >= corr {
                    tr.rejects.remove(&row.band);
                    if !tr.force_slip.contains(&row.band) {
                        tr.force_slip.push(row.band);
                    }
                }
            }
        }

        let (mut sc, mut nc, mut sp, mut np) = (0.0, 0, 0.0, 0);
        for (k, row) in rows.iter().enumerate() {
            if !active[k] {
                continue;
            }
            if row.is_phase {
                sp += post[k] * post[k];
                np += 1;
            } else {
                sc += post[k] * post[k];
                nc += 1;
            }
        }

        // Résolution des ambiguïtés, contrôlée par les résidus de phase de l'époque.
        let mut ar_result = None;
        if let Some(arcfg) = self.cfg.ar.clone() {
            if arcfg.enabled {
                let infos = self.amb_infos();
                let phase_rows: Vec<crate::ar::PhaseRow> = rows
                    .iter()
                    .enumerate()
                    .filter(|(_, row)| row.is_phase && row.band != 0)
                    .map(|(k, row)| crate::ar::PhaseRow {
                        sat: row.key_sat,
                        band: row.band,
                        h: row.h.clone(),
                        post: post[k],
                        r: row.r,
                        active: active[k],
                    })
                    .collect();
                ar_result = Some(crate::ar::resolve(self, &arcfg, &infos, &phase_rows));
            }
        }
        self.fixed = ar_result.as_ref().is_some_and(|r| r.fixed);
        self.ratio = ar_result.as_ref().map(|r| r.ratio).unwrap_or(0.0);

        // Solution.
        let mut pos = self.position().unwrap();
        let (i0, i1, i2) = (
            self.index[&StateKey::Pos(0)],
            self.index[&StateKey::Pos(1)],
            self.index[&StateKey::Pos(2)],
        );
        let idx = [i0, i1, i2];
        let mut cov = [[0.0; 3]; 3];
        for a in 0..3 {
            for b in 0..3 {
                cov[a][b] = self.p[(idx[a], idx[b])];
            }
        }
        if let Some(r) = &ar_result {
            // Solution contrainte par les entiers validés : fixée, ou fixation partielle qui ne
            // détermine pas la position (publiée sans le statut « fixée »).
            if r.constrained {
                pos = r.pos;
                cov = r.cov;
            }
        }
        let geo = Geodetic::from_ecef(&pos);
        let (ee, nn, uu) = geo.enu_axes();
        let var_dir = |d: &V3| {
            let mut s = 0.0;
            for a in 0..3 {
                for b in 0..3 {
                    s += d[a] * cov[a][b] * d[b];
                }
            }
            s.max(0.0).sqrt()
        };
        let ztd_i = self.index[&StateKey::Ztd];
        let mut sats: Vec<SatSolution> = Vec::new();
        for (sat, az, el, slip) in &sat_info {
            let mut residuals: Vec<(u8, Option<f64>, Option<f64>)> = Vec::new();
            let mut rej = false;
            for (k, row) in rows.iter().enumerate() {
                if row.key_sat != *sat {
                    continue;
                }
                if !active[k] {
                    rej = true;
                }
                let entry = match residuals.iter_mut().find(|r| r.0 == row.band) {
                    Some(e) => e,
                    None => {
                        residuals.push((row.band, None, None));
                        residuals.last_mut().unwrap()
                    }
                };
                if active[k] {
                    if row.is_phase {
                        entry.2 = Some(post[k]);
                    } else {
                        entry.1 = Some(post[k]);
                    }
                }
            }
            sats.push(SatSolution {
                sat: *sat,
                az_deg: az.to_degrees(),
                el_deg: el.to_degrees(),
                residuals,
                iono_m: self.state(StateKey::Iono(*sat)),
                slip: *slip,
                rejected: rej,
            });
        }
        self.epochs += 1;
        self.last_t = Some(t);
        let sol = Solution {
            t,
            pos,
            cov,
            sigma_enu: [var_dir(&ee), var_dir(&nn), var_dir(&uu)],
            ztd_wet: self.x[ztd_i],
            ztd_sigma: self.p[(ztd_i, ztd_i)].max(0.0).sqrt(),
            zhd,
            clk: self
                .keys
                .iter()
                .filter_map(|k| match k {
                    StateKey::Clk(s) => Some((*s, self.x[self.index[k]])),
                    _ => None,
                })
                .collect(),
            n_sat: usable.len(),
            n_obs: active.iter().filter(|a| **a).count(),
            n_rejected: rejected,
            rms_code: if nc > 0 { (sc / nc as f64).sqrt() } else { 0.0 },
            rms_phase: if np > 0 { (sp / np as f64).sqrt() } else { 0.0 },
            epochs: self.epochs,
            fixed: self.fixed,
            ratio: self.ratio,
            sats,
            ar: ar_result.as_ref().map(|r| r.summary()),
        };
        self.solution = Some(sol.clone());
        Ok(sol)
    }

    fn drop_sat(&mut self, sat: Sat) {
        let keys: Vec<StateKey> = self
            .keys
            .iter()
            .copied()
            .filter(|k| matches!(k, StateKey::Iono(s) | StateKey::Amb(s, _) if *s == sat))
            .collect();
        for k in keys {
            self.remove_state(k);
        }
        self.tracks.remove(&sat);
    }

    /// Description des ambiguïtés pour la résolution (élévation, âge d'arc, biais appliqué).
    pub fn amb_infos(&self) -> Vec<crate::ar::AmbInfo> {
        self.keys
            .iter()
            .enumerate()
            .filter_map(|(i, k)| match k {
                StateKey::Amb(s, b) => {
                    let tr = self.tracks.get(s)?;
                    Some(crate::ar::AmbInfo {
                        sat: *s,
                        band: *b,
                        idx: i,
                        el_deg: tr.el_deg,
                        arc_epochs: tr.arc_epochs.get(b).copied().unwrap_or(0),
                        arc_span_s: tr
                            .arc_t0
                            .get(b)
                            .zip(tr.last_t)
                            .map(|(t0, t)| t.diff(*t0))
                            .unwrap_or(0.0),
                        arc_id: tr.arc.get(b).copied().unwrap_or(0),
                        bias_ok: tr.phase_bias_ok.get(b).copied().unwrap_or(false),
                    })
                }
                _ => None,
            })
            .collect()
    }

    /// Ambiguïtés flottantes courantes : (satellite, bande, valeur en cycles, indice d'état).
    pub fn ambiguities(&self) -> Vec<(Sat, u8, f64, usize)> {
        self.keys
            .iter()
            .enumerate()
            .filter_map(|(i, k)| match k {
                StateKey::Amb(s, b) => Some((*s, *b, self.x[i], i)),
                _ => None,
            })
            .collect()
    }

    /// Applique une correction d'état (δx) et une nouvelle covariance (utilisé par le module AR
    /// pour une solution fixée).
    pub fn apply_update(&mut self, dx: &DVector<f64>, p: DMatrix<f64>) {
        self.x += dx;
        self.p = p;
    }

    /// Toutes les ambiguïtés repartent en flottant (valeur gardée, variance initiale, corrélations
    /// annulées) : retour arrière après un maintien contredit.
    pub(crate) fn reset_ambiguities(&mut self) {
        let var = self.cfg.sigma0_amb.powi(2);
        let keys: Vec<StateKey> = self
            .keys
            .iter()
            .copied()
            .filter(|k| matches!(k, StateKey::Amb(..)))
            .collect();
        for k in keys {
            let v = self.state(k).unwrap_or(0.0);
            self.reset_state(k, v, var);
        }
    }

    /// Desserre la position (variance ajoutée sur chaque composante, m²), sauf position imposée.
    pub(crate) fn inflate_position(&mut self, var: f64) {
        if matches!(self.cfg.mode, PosMode::Fixed(_)) {
            return;
        }
        for k in 0..3u8 {
            if let Some(&i) = self.index.get(&StateKey::Pos(k)) {
                self.p[(i, i)] += var;
            }
        }
    }

    /// Desserre le retard troposphérique zénithal (variance ajoutée, m²) : ligne de base dont
    /// le mobile s'éloigne de la référence ou change de hauteur.
    pub(crate) fn inflate_ztd(&mut self, var: f64) {
        if let Some(&i) = self.index.get(&StateKey::Ztd) {
            self.p[(i, i)] += var;
        }
    }

    /// Mémoire de la résolution des ambiguïtés (simples différences maintenues, retours arrière).
    pub fn ar_memory(&self) -> &crate::ar::ArMemory {
        &self.ar_mem
    }

    /// Facteurs de variance estimés (code, phase) : rapport entre le bruit observé et le modèle
    /// configuré (1 : modèle honnête ou pessimiste).
    pub fn variance_factors(&self) -> (f64, f64) {
        (self.vf_code, self.vf_phase)
    }

    /// Décale la position estimée de `d` (m, ECEF) sans toucher au reste de l'état ni à la
    /// covariance : quand la référence d'une ligne de base change de quelques centimètres.
    pub fn shift_position(&mut self, d: &V3) {
        for k in 0..3u8 {
            if let Some(&i) = self.index.get(&StateKey::Pos(k)) {
                self.x[i] += d[k as usize];
            }
        }
    }
}

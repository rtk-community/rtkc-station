//! Ligne de base RTK entre deux stations (contrôle d'une base par ses voisines, sans produits
//! précis ni SSR) : simples différences entre stations des observations, traitées par le filtre
//! PPP non combiné comme si elles étaient celles de la station contrôlée.
//!
//! Dans la simple différence B − A, les horloges et biais satellites s'annulent, les erreurs
//! d'orbite radiodiffusée ne pèsent que par le rapport ligne de base / distance au satellite
//! (1 m d'erreur d'orbite → 0,5 mm à 10 km), marées et enroulement de phase s'annulent, et il ne
//! reste que la géométrie de B, l'horloge relative des récepteurs, le retard troposphérique
//! relatif, l'ionosphère différentielle (faible, contrainte vers zéro selon la longueur de la
//! ligne) et les ambiguïtés de simple différence, dont les doubles différences sont entières :
//! le module `ar` les fixe exactement comme en PPP-AR, avec des biais de phase nuls.
//!
//! Pour que le filtre voie une observation « de B », on ajoute à la simple différence ce que le
//! modèle de B retranche et que celui de A contient : la distance géométrique de A, moins l'horloge
//! satellite (que le filtre retranche), plus la troposphère modélisée de A. Les marées et
//! l'enroulement sont désactivés dans le filtre (ils s'annulent dans la différence).

use crate::eph::NavStore;
use crate::models::{
    self, azimuth_elevation, geometric_range, niell_mapping, saastamoinen_zenith, AntennaModel,
    Geodetic, V3,
};
use crate::obs::{EpochObs, ObsSignal, SatObs};
use crate::ppp::{Ppp, PppConfig, PppError, Solution};
use crate::provider::{BiasSource, BroadcastProvider, SatProvider};
use crate::sat::{Sat, Signal, Sys, C};
use crate::time::Epoch;
use gnss_codec::sat::wavelength;
use std::collections::HashMap;

/// Fournisseur radiodiffusé pour les simples différences : états des satellites par les
/// éphémérides, pas de biais de code, biais de phase nuls « connus » (ils s'annulent entre stations),
/// ce qui autorise la résolution des ambiguïtés.
pub struct BaselineProvider<'a> {
    inner: BroadcastProvider<'a>,
}

impl<'a> BaselineProvider<'a> {
    pub fn new(nav: &'a NavStore) -> Self {
        BaselineProvider {
            inner: BroadcastProvider {
                nav,
                bias: BiasSource::None,
            },
        }
    }
}

impl SatProvider for BaselineProvider<'_> {
    fn sat_state(&self, sat: Sat, t_tx: Epoch) -> Option<crate::eph::SatState> {
        self.inner.sat_state(sat, t_tx)
    }
    fn code_bias(&self, _sat: Sat, _sig: Signal, _t: Epoch) -> Option<f64> {
        None
    }
    fn phase_bias(&self, _sat: Sat, _sig: Signal, _t: Epoch) -> Option<(f64, bool)> {
        Some((0.0, true))
    }
    fn glo_channel(&self, sat: Sat) -> Option<i8> {
        self.inner.glo_channel(sat)
    }
    fn name(&self) -> &'static str {
        "ligne de base (radiodiffusé)"
    }
}

#[derive(Debug, Clone)]
pub struct BaselineConfig {
    pub ppp: PppConfig,
    /// Ionosphère différentielle : écart-type au zénith (m sur la bande 1) proportionnel à la
    /// ligne de base, borné en dessous par `iono_min_m`, en processus de Gauss–Markov de temps de
    /// corrélation `iono_tau_s` (jamais en pseudo-observation répétée : elle biaisait la hauteur
    /// de plusieurs centimètres dès que l'ionosphère différentielle n'était pas nulle).
    pub iono_ppm: f64,
    pub iono_min_m: f64,
    pub iono_tau_s: f64,
    /// Troposphère relative : écart-type a priori du retard zénithal relatif (m),
    /// `ztd_min_m + ztd_ppm × longueur + ztd_height × |différence de hauteur|`, plafonné par
    /// `ppp.sigma0_ztd` (5 cm, l'ancien réglage quelle que soit la ligne). Deux antennes voisines
    /// voient la même atmosphère : laisser 5 cm de liberté à une ligne de base nulle rendait la
    /// hauteur des premières fixations incertaine et biaisée (voir `ZTD_MIN_M`). Si le mobile
    /// s'éloigne ou monte, la variance correspondante est ajoutée à l'état.
    pub ztd_ppm: f64,
    pub ztd_height: f64,
    pub ztd_min_m: f64,
    /// Humidité relative pour la troposphère modélisée de la station de référence.
    pub humidity: f64,
    /// Antenne de la station de référence A (PCO/PCV ANTEX), appliquée à son modèle. Celle de B
    /// se règle dans `ppp.rcv_antenna`. Deux antennes différentes non corrigées laissent un biais
    /// de quelques centimètres (surtout en hauteur) qui ne s'annule pas dans la différence.
    pub ref_antenna: Option<AntennaModel>,
    /// Éviter le code GPS L2 P(Y) (`2W`) de B, de A : récepteurs dont le biais de code L2W est
    /// propre à chaque unité et non calibré (UM980). La bande 2 GPS prend alors L2C (`2L`, `2X`,
    /// `2S`) dès qu'il est disponible, et ne retombe sur `2W` qu'en son absence.
    pub avoid_gps_l2w_b: bool,
    pub avoid_gps_l2w_a: bool,
}

/// Récepteurs dont le code GPS L2 P(Y) porte un biais propre à chaque unité, non calibré en usine
/// (UM980 ; le UM982 n'utilise pas P(Y)). Reconnaît la 1033 (« UNICORE UM980 ») comme le modèle
/// déclaré par la station (« um980 »).
pub fn l2w_unreliable(receiver: &str) -> bool {
    let u = receiver.to_ascii_uppercase();
    u.contains("UM980") || u.contains("UM-980")
}

/// Écart-type a priori de la troposphère relative d'une ligne de base nulle (m). Mesure sur le
/// banc du poste d’essai (trois récepteurs sur une antenne, 9 cas de 2 h, 10/11/2026), époques fixées :
/// avec 5 cm, écart moyen en hauteur de −4,0 à +0,9 mm, écart maximal 23,7 mm, écart-type
/// vertical annoncé jusqu'à 49 mm, première fixation entre 61 et 205 s ; avec 1 mm, −0,9 à
/// +1,4 mm, 4,7 mm, 10,6 mm, et entre 56 et 138 s.
pub const ZTD_MIN_M: f64 = 0.001;
/// Croissance de cet écart-type avec la longueur de la ligne (m par m : 2 cm à 10 km, comme
/// l'ionosphère différentielle) et avec la différence de hauteur (m par m : 1 cm pour 100 m).
/// Ordres de grandeur usuels de la décorrélation de la troposphère humide et de l'erreur du
/// modèle avec l'altitude, non mesurés ici : le plafond de 5 cm est atteint vers 25 km, au-delà
/// rien ne change.
pub const ZTD_PPM: f64 = 2.0e-6;
pub const ZTD_HEIGHT: f64 = 1.0e-4;

/// Rapport de variance au-delà duquel une fixation partielle ne détermine pas la position d'une
/// ligne de base (`ArConfig::max_pos_var_ratio`) : en ligne de base, la fixation est tentée dès
/// les premières dizaines de secondes, quand le flottant vaut encore ce que vaut le code (plusieurs
/// décimètres) ; une fixation partielle publiée comme fixée y était fausse de 5 cm à 1 m (banc de
/// ligne de base nulle du poste d’essai, 10/11/2026).
pub const MAX_POS_VAR_RATIO: f64 = 2.0;

/// Écarts-types au-delà desquels la position d'une ligne de base n'est pas déclarée fixée, même
/// avec toutes ses ambiguïtés fixées (`ArConfig::max_pos_sigma_h_m`, `max_pos_sigma_u_m`) : 5 cm
/// en plan, 10 cm en hauteur, la tolérance au-delà de laquelle une époque fixée est comptée
/// fausse. « Fixée » promet le centimètre ; avec quatre satellites d'une seule constellation et
/// une position libre à chaque époque, les entiers sont justes et la position vaut des décimètres
/// (banc « lignes de base », paire simulée à 8,7 km : jusqu'à 6,7 m en plan et 9,5 m en hauteur,
/// écart-type annoncé de 14 cm à 8 m en hauteur ; mesure et choix des seuils dans l'en-tête de
/// `ar`).
pub const MAX_POS_SIGMA_H_M: f64 = 0.05;
pub const MAX_POS_SIGMA_U_M: f64 = 0.10;

impl BaselineConfig {
    /// Écart-type a priori (m) de la troposphère relative pour une ligne de base de longueur
    /// `len_m` et de différence de hauteur `dh_m`.
    pub fn ztd_sigma(&self, len_m: f64, dh_m: f64) -> f64 {
        (self.ztd_min_m + self.ztd_ppm * len_m.abs() + self.ztd_height * dh_m.abs())
            .min(self.ppp.sigma0_ztd)
    }
}

impl Default for BaselineConfig {
    fn default() -> Self {
        let base = PppConfig::default();
        let ppp = PppConfig {
            tides: false,
            windup: false,
            use_code_bias: false,
            use_phase_bias: true,
            // La simple différence double le bruit de mesure.
            sigma_code: base.sigma_code * std::f64::consts::SQRT_2,
            sigma_phase: base.sigma_phase * std::f64::consts::SQRT_2,
            // Troposphère relative : petite et lente.
            sigma0_ztd: 0.05,
            q_ztd: 1e-9,
            sigma0_iono: 0.5,
            q_iono: 1e-5,
            ar: Some(crate::ar::ArConfig {
                max_pos_var_ratio: MAX_POS_VAR_RATIO,
                max_pos_sigma_h_m: MAX_POS_SIGMA_H_M,
                max_pos_sigma_u_m: MAX_POS_SIGMA_U_M,
                ..Default::default()
            }),
            ..base
        };
        BaselineConfig {
            ppp,
            iono_ppm: 2.0e-6,
            iono_min_m: 0.01,
            iono_tau_s: 600.0,
            ztd_ppm: ZTD_PPM,
            ztd_height: ZTD_HEIGHT,
            ztd_min_m: ZTD_MIN_M,
            humidity: 0.7,
            ref_antenna: None,
            avoid_gps_l2w_b: false,
            avoid_gps_l2w_a: false,
        }
    }
}

/// Ligne de base d'une station de référence A (coordonnées connues) vers une station B.
pub struct Baseline {
    cfg: BaselineConfig,
    ref_pos: V3,
    ref_geo: Geodetic,
    pub ppp: Ppp,
    /// Dernière époque de A retenue (synchronisation).
    pending_ref: Option<EpochObs>,
    pub n_epochs: u64,
    pub n_skipped: u64,
    /// Code de signal retenu par constellation et par bande (voir `harmonize_signals`).
    signal_choice: HashMap<(Sys, u8), (char, char)>,
    /// Écart-type a priori de la troposphère relative déjà accordé au filtre (m).
    ztd_sigma: Option<f64>,
}

impl Baseline {
    /// `ref_pos` : position ECEF du point de référence (ARP) de la station A.
    pub fn new(cfg: BaselineConfig, ref_pos: V3) -> Self {
        let ppp = Ppp::new(cfg.ppp.clone());
        Baseline {
            cfg,
            ref_pos,
            ref_geo: Geodetic::from_ecef(&ref_pos),
            ppp,
            pending_ref: None,
            n_epochs: 0,
            n_skipped: 0,
            signal_choice: HashMap::new(),
            ztd_sigma: None,
        }
    }

    /// Replis d'antenne servis jusqu'ici (bande absente de l'ANTEX remplacée par une bande GPS),
    /// pour l'antenne de A (`ref_antenna`) puis celle de B (`ppp.rcv_antenna`) : le diagnostic à
    /// afficher avec la solution RTK.
    pub fn antenna_fallbacks(&self) -> Vec<crate::models::AntennaFallback> {
        let mut v: Vec<_> = [
            self.cfg.ref_antenna.as_ref(),
            self.ppp.cfg.rcv_antenna.as_ref(),
        ]
        .into_iter()
        .flatten()
        .flat_map(|a| a.fallbacks_used())
        .collect();
        v.sort_unstable();
        v.dedup();
        v
    }

    pub fn reset(&mut self) {
        self.ppp.reset();
        self.pending_ref = None;
        self.signal_choice.clear();
        self.ztd_sigma = None;
    }

    /// Nouvelle position de la référence : la solution de B (relative à A) est décalée d'autant,
    /// sans réinitialiser le filtre (ambiguïtés et convergence conservées).
    pub fn move_reference(&mut self, ref_pos: V3) {
        let d = models::sub(&ref_pos, &self.ref_pos);
        self.ref_pos = ref_pos;
        self.ref_geo = Geodetic::from_ecef(&ref_pos);
        self.ppp.shift_position(&d);
    }

    pub fn reference(&self) -> V3 {
        self.ref_pos
    }

    /// Époque de la station de référence (gardée jusqu'à l'époque correspondante de B).
    pub fn push_reference(&mut self, obs: EpochObs) {
        self.pending_ref = Some(obs);
    }

    /// Époque de la station contrôlée : si l'époque de référence correspondante est disponible
    /// (même seconde, à 50 ms près), traite la ligne de base et rend la solution de B.
    pub fn push_rover(
        &mut self,
        obs: &EpochObs,
        nav: &NavStore,
    ) -> Option<Result<Solution, PppError>> {
        let r = self.pending_ref.as_ref()?;
        if r.t.diff(obs.t).abs() > 0.05 {
            self.n_skipped += 1;
            return None;
        }
        let r = self.pending_ref.take()?;
        Some(self.process_pair(&r, obs, nav))
    }

    /// Traite une paire d'époques synchrones (A, B).
    pub fn process_pair(
        &mut self,
        a: &EpochObs,
        b: &EpochObs,
        nav: &NavStore,
    ) -> Result<Solution, PppError> {
        let prov = BaselineProvider::new(nav);
        let (mut sd, pairs) = self.single_differences(a, b, &prov);
        self.harmonize_signals(&mut sd, &pairs);
        if sd.sats.len() < 4 {
            return Err(PppError::NotEnoughSats(sd.sats.len()));
        }
        // Longueur de ligne de base approchée (position courante de B ou la référence).
        let pos_b = self.ppp.position().unwrap_or(self.ref_pos);
        let len_km = models::norm(&models::sub(&pos_b, &self.ref_pos)) / 1000.0;
        let sigma_m = (self.cfg.iono_ppm * len_km * 1000.0).max(self.cfg.iono_min_m);
        self.ppp.cfg.iono_gm = Some((sigma_m, self.cfg.iono_tau_s));
        // Troposphère relative : a priori selon la ligne de base. Avant la première position
        // (longueur inconnue, prise nulle) l'état naît au plus serré ; dès l'époque suivante, et
        // chaque fois que le mobile s'éloigne ou monte, la variance manquante lui est ajoutée.
        let dh = Geodetic::from_ecef(&pos_b).h - self.ref_geo.h;
        let sigma_ztd = self.cfg.ztd_sigma(len_km * 1000.0, dh);
        let granted = self.ztd_sigma.unwrap_or(0.0);
        if sigma_ztd > granted {
            if self.ztd_sigma.is_some() {
                self.ppp
                    .inflate_ztd(sigma_ztd * sigma_ztd - granted * granted);
            }
            self.ppp.cfg.sigma0_ztd = sigma_ztd;
            self.ztd_sigma = Some(sigma_ztd);
        }
        self.n_epochs += 1;
        self.ppp.process_with(&sd, &prov, None)
    }

    /// Codes de signal retenus, triés : « G1C G2W E1C E5Q ».
    pub fn signal_codes(&self) -> String {
        let mut v: Vec<_> = self.signal_choice.iter().collect();
        v.sort_by_key(|((sys, band), _)| (*sys, *band));
        v.iter()
            .map(|((sys, band), (cb, ca))| {
                let l = crate::sat::sys_letter(*sys);
                if cb == ca {
                    format!("{l}{band}{cb}")
                } else {
                    format!("{l}{band}{cb}/{ca}")
                }
            })
            .collect::<Vec<_>>()
            .join(" ")
    }

    /// Un seul code de signal par constellation et par bande dans toute l'époque (L2W ou L2L,
    /// pas un mélange selon les satellites). Deux récepteurs de marques différentes n'alignent pas
    /// toujours de la même façon les phases de codes voisins (quart de cycle entre L2W et L2L,
    /// par exemple) : ce décalage s'annule entre satellites d'un même code, pas entre codes
    /// différents, et fausserait la fixation. Le choix est stable : on ne change de code que si
    /// le code retenu disparaît ou devient nettement minoritaire, et l'arc repart alors.
    fn harmonize_signals(&mut self, sd: &mut EpochObs, pairs: &[Vec<char>]) {
        // Paires (code de B, code de A) disponibles avec phase, par constellation et bande.
        let mut counts: HashMap<(Sys, u8), HashMap<(char, char), usize>> = HashMap::new();
        for (so, pa) in sd.sats.iter().zip(pairs) {
            for (x, ca) in so.signals.iter().zip(pa) {
                if x.phase.is_some() {
                    *counts
                        .entry((so.sat.sys, x.sig.band))
                        .or_default()
                        .entry((x.sig.attr, *ca))
                        .or_default() += 1;
                }
            }
        }
        let mut switched: Vec<(Sys, u8)> = Vec::new();
        let (avoid_b, avoid_a) = (self.cfg.avoid_gps_l2w_b, self.cfg.avoid_gps_l2w_a);
        let avoided = move |key: &(Sys, u8), pair: &(char, char)| {
            *key == (Sys::Gps, 2) && ((avoid_b && pair.0 == 'W') || (avoid_a && pair.1 == 'W'))
        };
        for (key, by_pair) in &counts {
            // Paires sans code évité d'abord ; le code évité ne sert qu'en l'absence de tout autre.
            let preferred: Vec<_> = by_pair.iter().filter(|(c, _)| !avoided(key, c)).collect();
            let pool: Vec<_> = if preferred.is_empty() {
                by_pair.iter().collect()
            } else {
                preferred
            };
            // Le plus fréquent ; à égalité, code identique des deux côtés, puis ordre fixe.
            let best = pool
                .into_iter()
                .max_by(|a, b| {
                    a.1.cmp(b.1)
                        .then((a.0 .0 == a.0 .1).cmp(&(b.0 .0 == b.0 .1)))
                        .then(b.0.cmp(a.0))
                })
                .map(|(c, n)| (*c, *n));
            let Some((best_pair, best_n)) = best else {
                continue;
            };
            match self.signal_choice.get(key) {
                Some(cur) => {
                    let n_cur = by_pair.get(cur).copied().unwrap_or(0);
                    // Retour au code préféré dès qu'assez de satellites le portent de nouveau.
                    let back = avoided(key, cur) && !avoided(key, &best_pair) && best_n >= 4;
                    if *cur != best_pair && (n_cur == 0 || back || best_n >= 2 * n_cur + 2) {
                        self.signal_choice.insert(*key, best_pair);
                        switched.push(*key);
                    }
                }
                None => {
                    self.signal_choice.insert(*key, best_pair);
                }
            }
        }
        for (so, pa) in sd.sats.iter_mut().zip(pairs) {
            let sys = so.sat.sys;
            let mut keep = pa.iter();
            so.signals.retain(|x| {
                let ca = keep.next().copied().unwrap_or(x.sig.attr);
                // Bande sans aucune phase : rien à harmoniser.
                match self.signal_choice.get(&(sys, x.sig.band)) {
                    Some(c) => *c == (x.sig.attr, ca),
                    None => true,
                }
            });
            for x in &mut so.signals {
                if switched.contains(&(sys, x.sig.band)) {
                    x.slip = true;
                }
            }
        }
        sd.sats.retain(|so| !so.signals.is_empty());
    }

    /// Observations « de B » équivalentes : B − A + (ρ_A − c·dt_sat + tropo_A + c·dt_A), où
    /// l'horloge du récepteur A (par constellation) est estimée sur ses résidus de code, pour que
    /// le temps d'émission déduit par le filtre de la pseudodistance reste exact (une erreur
    /// d'horloge de 100 µs déplacerait le satellite de 0,4 m).
    fn single_differences(
        &self,
        a: &EpochObs,
        b: &EpochObs,
        prov: &dyn SatProvider,
    ) -> (EpochObs, Vec<Vec<char>>) {
        let (zhd_a, zwd_a) = saastamoinen_zenith(&self.ref_geo, self.cfg.humidity);
        let doy = models::day_of_year(b.t);
        let mask = self.cfg.ppp.elevation_mask_deg.to_radians();
        // Première passe : modèle de A par satellite et résidus de code (horloge de A).
        struct Pre<'s> {
            sb: &'s SatObs,
            sa: &'s SatObs,
            corr_m: f64,
            az: f64,
            el: f64,
            res: Option<f64>,
        }
        let mut pre: Vec<Pre> = Vec::new();
        for sb in &b.sats {
            let Some(sa) = a.sat(sb.sat) else { continue };
            // État satellite au temps d'émission vu de A (horloge comprise).
            let Some(code_a) = sa.signals.iter().find_map(|s| s.code) else {
                continue;
            };
            let mut t_tx = a.t - code_a / C;
            let Some(s0) = prov.sat_state(sb.sat, t_tx) else {
                continue;
            };
            t_tx = t_tx - s0.clk;
            let Some(st) = prov.sat_state(sb.sat, t_tx) else {
                continue;
            };
            let (rho_a, _, sat_rot) = geometric_range(&self.ref_pos, &st.pos);
            let (az, el) = azimuth_elevation(&self.ref_geo, &self.ref_pos, &sat_rot);
            if el < mask {
                continue;
            }
            let (mh, mw) = niell_mapping(&self.ref_geo, el, doy);
            let corr_m = rho_a - C * st.clk + mh * zhd_a + mw * zwd_a;
            pre.push(Pre {
                sb,
                sa,
                corr_m,
                az,
                el,
                res: Some(code_a - corr_m),
            });
        }
        let mut clk_a: std::collections::HashMap<gnss_codec::sat::Sys, f64> = Default::default();
        for sys in pre
            .iter()
            .map(|p| p.sb.sat.sys)
            .collect::<std::collections::BTreeSet<_>>()
        {
            let mut r: Vec<f64> = pre
                .iter()
                .filter(|p| p.sb.sat.sys == sys)
                .filter_map(|p| p.res)
                .collect();
            if !r.is_empty() {
                r.sort_by(|x, y| x.total_cmp(y));
                clk_a.insert(sys, r[r.len() / 2]);
            }
        }
        let mut sats = Vec::new();
        let mut pairs: Vec<Vec<char>> = Vec::new();
        for Pre {
            sb,
            sa,
            corr_m,
            az,
            el,
            ..
        } in pre
        {
            let corr_m = corr_m + clk_a.get(&sb.sat.sys).copied().unwrap_or(0.0);
            let chan = sb.glo_channel.or(sa.glo_channel);
            let mut signals = Vec::new();
            let mut pair_a = Vec::new();
            for xb in &sb.signals {
                // Même code, sinon une autre variante du même signal (données, pilote ou
                // combinée) : décalage de phase constant, annulé par l'harmonisation.
                let Some(xa) = sa.signals.iter().find(|x| x.sig == xb.sig).or_else(|| {
                    let mut c: Vec<_> = sa
                        .signals
                        .iter()
                        .filter(|x| same_signal(sb.sat.sys, xb.sig, x.sig))
                        .collect();
                    c.sort_by_key(|x| x.sig.attr);
                    c.first().copied()
                }) else {
                    continue;
                };
                let lambda = wavelength(sb.sat.sys, xb.sig.band, chan);
                // Antenne de A : sa correction fait partie de son modèle, comme celle de B dans le filtre.
                let ant = self
                    .cfg
                    .ref_antenna
                    .as_ref()
                    .map(|m| m.receiver_correction(sb.sat.sys, xb.sig.band, az, el))
                    .unwrap_or(0.0);
                let code = match (xb.code, xa.code) {
                    (Some(cb), Some(ca)) => Some(cb - ca + corr_m + ant),
                    _ => None,
                };
                let phase = match (xb.phase, xa.phase, lambda) {
                    (Some(pb), Some(pa), Some(l)) => Some(pb - pa + (corr_m + ant) / l),
                    _ => None,
                };
                if code.is_none() && phase.is_none() {
                    continue;
                }
                signals.push(ObsSignal {
                    sig: xb.sig,
                    code,
                    phase,
                    doppler: None,
                    cnr: match (xb.cnr, xa.cnr) {
                        (Some(x), Some(y)) => Some(x.min(y)),
                        (x, y) => x.or(y),
                    },
                    lock_ms: match (xb.lock_ms, xa.lock_ms) {
                        (Some(x), Some(y)) => Some(x.min(y)),
                        (x, y) => x.or(y),
                    },
                    slip: xb.slip || xa.slip,
                    half_cycle: xb.half_cycle || xa.half_cycle,
                });
                pair_a.push(xa.sig.attr);
            }
            if !signals.is_empty() {
                sats.push(SatObs {
                    sat: sb.sat,
                    glo_channel: chan,
                    signals,
                });
                pairs.push(pair_a);
            }
        }
        (
            EpochObs {
                t: b.t,
                station_id: b.station_id,
                sats,
            },
            pairs,
        )
    }
}

/// Deux codes d'une même bande désignant le même signal porteur : composantes données, pilote ou
/// combinée (RINEX 3/4). Leurs phases ne diffèrent, côté récepteur, que d'un décalage constant
/// (quart de cycle au plus) : utilisables ensemble en simple différence si la paire de codes est
/// la même pour tous les satellites. Les signaux distincts (GPS C/A et L1C, L2C et L2P) ne sont
/// pas mélangés.
pub fn same_signal(sys: Sys, a: Signal, b: Signal) -> bool {
    if a.band != b.band {
        return false;
    }
    if a.attr == b.attr {
        return true;
    }
    let groups: &[&str] = match (sys, a.band) {
        (Sys::Gps | Sys::Qzss, 1 | 2) => &["SLX"],
        (Sys::Gps | Sys::Qzss | Sys::Sbas, 5) => &["IQX"],
        (Sys::Galileo, 1 | 6) => &["BCX"],
        (Sys::Galileo, 5 | 7 | 8) => &["IQX"],
        (Sys::Beidou, 2 | 6) => &["IQX"],
        (Sys::Beidou, 7) => &["IQX", "DPZ"],
        (Sys::Beidou, 1 | 5 | 8) => &["DPX"],
        _ => &[],
    };
    groups
        .iter()
        .any(|g| g.contains(a.attr) && g.contains(b.attr))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::sim::{SimConfig, SimWorld};
    use gnss_codec::sat::Sys;

    /// Deux mondes simulés partageant orbites, horloges et biais satellites (même graine), à 12 km
    /// l'un de l'autre ; rend l'écart ENU final de B à sa vérité et le nombre d'époques fixées.
    fn run_pair(cfg: BaselineConfig, n: usize) -> ([f64; 3], usize) {
        run_pair_with(cfg, n, None, |_| {})
    }

    thread_local! {
        /// Décalage de datation des époques de B (s) : 0 sauf essai dédié.
        static B_TAG_OFFSET_S: std::cell::Cell<f64> = const { std::cell::Cell::new(0.0) };
    }

    /// Époques de B datées 1 ms avant la seconde (horloge non asservie, X20P via RTKBase),
    /// appariées à celles de A à la seconde ronde : chaque station est modélisée à son propre
    /// instant, la solution doit rester au centimètre.
    #[test]
    fn epoques_decalees_d_une_milliseconde() {
        B_TAG_OFFSET_S.with(|c| c.set(-0.001));
        let (enu, fixed) = run_pair(BaselineConfig::default(), 400);
        B_TAG_OFFSET_S.with(|c| c.set(0.0));
        println!(
            "époques décalées : E {:.3} N {:.3} U {:.3} m ({fixed} fixées)",
            enu[0], enu[1], enu[2]
        );
        assert!(fixed > 200, "{fixed}");
        assert!(
            enu[0].abs() < 0.02 && enu[1].abs() < 0.02 && enu[2].abs() < 0.04,
            "{enu:?}"
        );
    }

    /// Mouvement rapide : B glisse de 5 cm vers l'est au bout de 300 s. Le suivi
    /// (`motion::Track`) des solutions fixées doit le voir en quelques secondes, sans fausse alerte
    /// avant ; rend (instant de détection, saut mesuré) pour un mode de position donné.
    fn step_detection(mode: crate::ppp::PosMode) -> (Option<usize>, Option<[f64; 3]>, usize) {
        use crate::sim::Motion;
        let start = Epoch::from_utc(2026, 10, 31, 10, 0, 0.0);
        let n = 420;
        let mk = |marker: Geodetic, seed_rcv: u64, clk: f64, motion: Motion| SimConfig {
            start,
            duration_s: n as f64,
            interval_s: 1.0,
            marker,
            motion,
            systems: vec![Sys::Gps, Sys::Galileo],
            seed: 7,
            receiver_seed: seed_rcv,
            clk_rcv_s: clk,
            ..Default::default()
        };
        let a_geo = Geodetic {
            lat: 45.0f64.to_radians(),
            lon: 3.0f64.to_radians(),
            h: 300.0,
        };
        let b_geo = Geodetic {
            lat: 45.02f64.to_radians(),
            lon: 3.01f64.to_radians(),
            h: 320.0,
        };
        let mut wa = SimWorld::new(mk(a_geo, 1, 1.2e-4, Motion::Static));
        let step = Motion::Step {
            at_s: 300.0,
            enu: [0.05, 0.0, 0.0],
        };
        let mut wb = SimWorld::new(mk(b_geo, 2, -3.7e-5, step));
        let mut cfg = BaselineConfig::default();
        cfg.ppp.mode = mode;
        let mut bl = Baseline::new(cfg, wa.truth_position(start));
        let declared = b_geo.to_ecef();
        let mut track = crate::motion::Track::default();
        let mut first = None;
        let mut fixed = 0;
        for k in 0..n {
            let t = start + k as f64;
            let oa = wa.next_epoch(t);
            let ob = wb.next_epoch(t);
            bl.push_reference(oa);
            let enu = match bl.push_rover(&ob, &wb.nav) {
                Some(Ok(s)) if s.fixed => {
                    fixed += 1;
                    Some(b_geo.to_enu(&models::sub(&s.pos, &declared)))
                }
                _ => None,
            };
            if track.push(k as i64 * 1000, enu) && first.is_none() {
                first = Some(k);
            }
        }
        (first, track.jump, fixed)
    }

    /// En mode statique, le filtre ne suit pas le saut (aucune détection en 120 s : 6/11) ; le
    /// contrôle continu (Station, hub) tourne donc en cinématique, q = 1e-4 m²/s.
    #[test]
    fn mouvement_rapide_vu_en_quelques_secondes() {
        use crate::ppp::PosMode;
        let (first, jump, fixed) = step_detection(PosMode::Kinematic { q: 1e-4 });
        println!("cinématique : détection {first:?}, saut {jump:?}, {fixed} fixées");
        assert!(fixed > 300, "{fixed}");
        let k = first.expect("mouvement non vu");
        assert!((300..310).contains(&k), "vu à {k} s");
        let j = jump.unwrap();
        assert!((j[0] - 0.05).abs() < 0.01 && j[1].abs() < 0.01, "{j:?}");
    }

    /// Variante : position de B imposée (ligne de base nulle) et filtre sur les observations de B
    /// (signaux que son récepteur ne transmet pas).
    fn run_pair_with(
        cfg: BaselineConfig,
        n: usize,
        b_at: Option<Geodetic>,
        filter_b: impl Fn(&mut EpochObs),
    ) -> ([f64; 3], usize) {
        let (enu, fixed, _) = run_pair_full(cfg, n, b_at, None, |o, is_b| {
            if is_b {
                filter_b(o)
            }
        });
        (enu, fixed)
    }

    /// `signals` : signaux simulés (sinon ceux par défaut) ; `filter(obs, est_b)` modifie les
    /// observations de A (`false`) ou de B (`true`).
    fn run_pair_full(
        cfg: BaselineConfig,
        n: usize,
        b_at: Option<Geodetic>,
        signals: Option<Vec<(Sys, Vec<Signal>)>>,
        filter: impl Fn(&mut EpochObs, bool),
    ) -> ([f64; 3], usize, String) {
        let start = Epoch::from_utc(2026, 10, 31, 10, 0, 0.0);
        let mk = |marker: Geodetic, seed_rcv: u64, clk: f64| SimConfig {
            start,
            duration_s: n as f64,
            interval_s: 1.0,
            marker,
            systems: vec![Sys::Gps, Sys::Galileo],
            seed: 7,
            receiver_seed: seed_rcv,
            clk_rcv_s: clk,
            signals: signals
                .clone()
                .unwrap_or_else(|| SimConfig::default().signals),
            ..Default::default()
        };
        let a_geo = Geodetic {
            lat: 45.0f64.to_radians(),
            lon: 3.0f64.to_radians(),
            h: 300.0,
        };
        let b_geo = b_at.unwrap_or(Geodetic {
            lat: 45.1f64.to_radians(),
            lon: 3.05f64.to_radians(),
            h: 420.0,
        });
        let mut wa = SimWorld::new(mk(a_geo, 1, 1.2e-4));
        let mut wb = SimWorld::new(mk(b_geo, 2, -3.7e-5));
        let b_dt = B_TAG_OFFSET_S.with(|c| c.get());
        let mut bl = Baseline::new(cfg, wa.truth_position(start));
        let mut last = None;
        let mut fixed_epochs = 0;
        for k in 0..n {
            let t = start + k as f64;
            let mut oa = wa.next_epoch(t);
            let mut ob = wb.next_epoch(t + b_dt);
            filter(&mut oa, false);
            filter(&mut ob, true);
            bl.push_reference(oa);
            if let Some(Ok(s)) = bl.push_rover(&ob, &wb.nav) {
                if s.fixed {
                    fixed_epochs += 1;
                }
                last = Some(s);
            }
        }
        let s = last.expect("solution");
        let truth = wb.truth_position(start + (n - 1) as f64 + b_dt);
        let d = models::sub(&s.pos, &truth);
        (
            Geodetic::from_ecef(&truth).to_enu(&d),
            fixed_epochs,
            bl.signal_codes(),
        )
    }

    #[test]
    fn ligne_de_base_fixee() {
        let (enu, fixed_epochs) = run_pair(BaselineConfig::default(), 600);
        println!(
            "ligne de base : écart E {:.3} N {:.3} U {:.3} m ({} époques fixées)",
            enu[0], enu[1], enu[2], fixed_epochs
        );
        assert!(fixed_epochs > 100, "fixations : {fixed_epochs}");
        assert!(
            enu[0].abs() < 0.02 && enu[1].abs() < 0.02 && enu[2].abs() < 0.04,
            "{enu:?}"
        );
    }

    /// Une ligne de base place B par rapport à A : une erreur de la position de référence de A se
    /// reporte telle quelle sur la position de B, sans rien changer à la ligne de base elle-même
    /// (mêmes fixations, même vecteur à mieux que le demi-millimètre), que la référence soit
    /// fausse dès le départ ou déplacée en route (`move_reference` : adoption d'une moyenne PPP
    /// par le hub). Géométrie de l'essai de bout en bout (SIM1 ← SIM0 : 10 km, 20 m de dénivelé)
    /// et erreur de la référence adoptée à la CI du 10/11/2026 (E −1,0 cm, U −4,7 cm, moyenne PPP
    /// à 49 mm de la vérité) : l'écart de B à sa position vraie sortait alors de la tolérance
    /// verticale d'une ligne de base (4 cm) sans que la ligne de base y soit pour rien. Qui
    /// contrôle une ligne de base retire donc d'abord l'erreur de sa référence.
    #[test]
    fn erreur_de_la_reference_reportee_sur_le_controle() {
        let start = Epoch::from_utc(2026, 11, 10, 17, 15, 0.0);
        let n = 160;
        let geo = |lat: f64, h: f64| Geodetic {
            lat: lat.to_radians(),
            lon: 3.0f64.to_radians(),
            h,
        };
        let (a_geo, b_geo) = (geo(45.0, 500.0), geo(45.09, 480.0));
        // Rend la position finale de B, sa vérité et le nombre d'époques fixées, pour une
        // référence décalée de `d0` au départ puis, à l'époque `at`, de `d1` (ECEF, m).
        let run = |d0: V3, moved: Option<(usize, V3)>| {
            let mk = |marker: Geodetic, seed_rcv: u64, clk: f64| SimConfig {
                start,
                duration_s: n as f64,
                interval_s: 1.0,
                marker,
                systems: vec![Sys::Gps, Sys::Galileo],
                seed: 7,
                receiver_seed: seed_rcv,
                clk_rcv_s: clk,
                ..Default::default()
            };
            let mut wa = SimWorld::new(mk(a_geo, 1, 1.2e-4));
            let mut wb = SimWorld::new(mk(b_geo, 2, -3.7e-5));
            let a_truth = wa.truth_position(start);
            let mut bl = Baseline::new(BaselineConfig::default(), models::add(&a_truth, &d0));
            let (mut last, mut fixed) = (None, 0);
            for k in 0..n {
                let t = start + k as f64;
                if let Some((_, d1)) = moved.filter(|(at, _)| *at == k) {
                    bl.move_reference(models::add(&a_truth, &d1));
                }
                let (oa, ob) = (wa.next_epoch(t), wb.next_epoch(t));
                if let Ok(s) = bl.process_pair(&oa, &ob, &wb.nav) {
                    fixed += usize::from(s.fixed);
                    last = Some(s);
                }
            }
            let s = last.expect("solution");
            assert!(s.fixed, "dernière époque non fixée");
            (s.pos, wb.truth_position(start + (n - 1) as f64), fixed)
        };
        let err_enu = [-0.010, 0.001, -0.047];
        let err = a_geo.from_enu(&err_enu);
        let (exact, truth, fixed) = run([0.0; 3], None);
        let (faux, _, fixed_faux) = run(err, None);
        let (deplace, _, fixed_deplace) = run([0.0; 3], Some((n / 2, err)));
        let to_b = Geodetic::from_ecef(&truth);
        let e_exact = to_b.to_enu(&models::sub(&exact, &truth));
        let e_faux = to_b.to_enu(&models::sub(&faux, &truth));
        println!(
            "référence exacte : {e_exact:.4?} ({fixed} fixées) ; référence fausse : {e_faux:.4?} \
             ({fixed_faux} fixées) ; déplacée en route : {fixed_deplace} fixées"
        );
        // La ligne de base elle-même est au niveau attendu (tolérances de l'essai de bout en bout).
        assert!(fixed > n / 3, "{fixed}");
        assert!(
            e_exact[0].abs() < 0.02 && e_exact[1].abs() < 0.02 && e_exact[2].abs() < 0.04,
            "{e_exact:?}"
        );
        // L'erreur de la référence est reportée à l'identique : départ faux ou déplacement en route.
        for (nom, pos, f) in [
            ("fausse", faux, fixed_faux),
            ("déplacée", deplace, fixed_deplace),
        ] {
            let ecart = models::norm(&models::sub(&models::sub(&pos, &exact), &err));
            assert!(ecart < 5e-4, "référence {nom} : {ecart} m");
            assert_eq!(f, fixed, "référence {nom} : fixations");
        }
        // Brut, l'écart vertical de B suit la référence ; net de son erreur, il est celui de la
        // ligne de base.
        assert!(
            (e_faux[2] - e_exact[2] - err_enu[2]).abs() < 5e-4,
            "{e_faux:?}"
        );
    }

    /// Banc réel : plusieurs récepteurs sur une même antenne (ligne de base nulle).
    #[test]
    fn ligne_de_base_nulle() {
        let a = Geodetic {
            lat: 45.0f64.to_radians(),
            lon: 3.0f64.to_radians(),
            h: 300.0,
        };
        let (enu, fixed) = run_pair_with(BaselineConfig::default(), 400, Some(a), |_| {});
        println!(
            "ligne de base nulle : E {:.4} N {:.4} U {:.4} m ({fixed} fixées)",
            enu[0], enu[1], enu[2]
        );
        assert!(fixed > 300, "{fixed}");
        assert!(
            enu[0].abs() < 0.01 && enu[1].abs() < 0.01 && enu[2].abs() < 0.02,
            "{enu:?}"
        );
    }

    /// Récepteurs de marques différentes : B ne transmet pas L2 ni L5 en GPS (seul L1 commun),
    /// Galileo complet. Seuls les signaux identiques sont différenciés ; la solution reste juste.
    #[test]
    fn signaux_differents() {
        let (enu, fixed) = run_pair_with(BaselineConfig::default(), 500, None, |ob| {
            for so in &mut ob.sats {
                if so.sat.sys == Sys::Gps {
                    so.signals.retain(|x| x.sig.band == 1);
                }
            }
        });
        println!(
            "signaux différents : E {:.3} N {:.3} U {:.3} m ({fixed} fixées)",
            enu[0], enu[1], enu[2]
        );
        assert!(fixed > 200, "{fixed}");
        assert!(
            enu[0].abs() < 0.02 && enu[1].abs() < 0.02 && enu[2].abs() < 0.04,
            "{enu:?}"
        );
    }

    /// Récepteur B qui signale des demi-cycles non résolus sur un tiers des satellites (phase
    /// décalée de 0,5 cycle), puis les résout au bout de 200 s (indicateur levé, décalage disparu,
    /// comme un récepteur réel). Ces phases doivent rester hors de la fixation tant que
    /// l'indicateur est posé, et l'arc doit repartir quand il est levé.
    #[test]
    fn demi_cycles_signales() {
        let k = std::cell::Cell::new(0usize);
        let (enu, fixed) = run_pair_with(BaselineConfig::default(), 500, None, |ob| {
            let flagged = k.get() < 200;
            k.set(k.get() + 1);
            for so in &mut ob.sats {
                if so.sat.prn % 3 != 0 {
                    continue;
                }
                for x in &mut so.signals {
                    if flagged {
                        x.half_cycle = true;
                        x.phase = x.phase.map(|p| p + 0.5);
                    }
                }
            }
        });
        println!(
            "demi-cycles : E {:.3} N {:.3} U {:.3} m ({fixed} fixées)",
            enu[0], enu[1], enu[2]
        );
        assert!(fixed > 200, "{fixed}");
        assert!(
            enu[0].abs() < 0.02 && enu[1].abs() < 0.02 && enu[2].abs() < 0.04,
            "{enu:?}"
        );
    }

    /// Les deux récepteurs fournissent L2W sur une moitié des satellites GPS et L2L sur l'autre ;
    /// B n'aligne pas L2L sur L2W (quart de cycle), A si. Mélanger les deux codes dans la bande 2
    /// donnerait des doubles différences non entières ; un seul code doit être retenu.
    #[test]
    fn codes_melanges_quart_de_cycle() {
        let signals = vec![
            (
                Sys::Gps,
                vec![
                    Signal::new(1, 'C'),
                    Signal::new(2, 'W'),
                    Signal::new(2, 'L'),
                ],
            ),
            (Sys::Galileo, vec![Signal::new(1, 'C'), Signal::new(5, 'Q')]),
        ];
        let (enu, fixed, _) = run_pair_full(
            BaselineConfig::default(),
            500,
            None,
            Some(signals),
            |o, is_b| {
                for so in &mut o.sats {
                    if so.sat.sys != Sys::Gps {
                        continue;
                    }
                    let drop = if so.sat.prn % 2 == 0 { 'W' } else { 'L' };
                    so.signals
                        .retain(|x| !(x.sig.band == 2 && x.sig.attr == drop));
                    if is_b {
                        for x in &mut so.signals {
                            if x.sig.band == 2 && x.sig.attr == 'L' {
                                x.phase = x.phase.map(|p| p + 0.25);
                            }
                        }
                    }
                }
            },
        );
        println!(
            "codes mélangés : E {:.3} N {:.3} U {:.3} m ({fixed} fixées)",
            enu[0], enu[1], enu[2]
        );
        assert!(fixed > 200, "{fixed}");
        assert!(
            enu[0].abs() < 0.02 && enu[1].abs() < 0.02 && enu[2].abs() < 0.04,
            "{enu:?}"
        );
    }

    /// B (comme un X20P) fournit les voies combinées G5X, E1X, E5X là où A fournit G5Q, E1C,
    /// E5Q, avec un quart de cycle de décalage propre au récepteur : ces variantes d'un même
    /// signal doivent être appariées (sinon seuls GPS L1/L2 restent), et la solution rester juste.
    #[test]
    fn variantes_d_un_meme_signal() {
        let (enu, fixed, codes) =
            run_pair_full(BaselineConfig::default(), 500, None, None, |o, is_b| {
                if !is_b {
                    return;
                }
                for so in &mut o.sats {
                    for x in &mut so.signals {
                        let renamed = match (so.sat.sys, x.sig.band, x.sig.attr) {
                            (Sys::Gps, 5, 'Q')
                            | (Sys::Galileo, 5, 'Q')
                            | (Sys::Galileo, 1, 'C') => Some('X'),
                            _ => None,
                        };
                        if let Some(attr) = renamed {
                            x.sig = Signal::new(x.sig.band, attr);
                            x.phase = x.phase.map(|p| p + 0.25);
                        }
                    }
                }
            });
        println!(
            "variantes : E {:.3} N {:.3} U {:.3} m ({fixed} fixées), {codes}",
            enu[0], enu[1], enu[2]
        );
        assert!(
            codes.contains("G5X/Q") && codes.contains("E1X/C") && codes.contains("E5X/Q"),
            "{codes}"
        );
        assert!(fixed > 200, "{fixed}");
        assert!(
            enu[0].abs() < 0.02 && enu[1].abs() < 0.02 && enu[2].abs() < 0.04,
            "{enu:?}"
        );
    }

    /// B est un UM980 : son code L2W porte un biais propre à l'unité (+1,5 m sur tous les
    /// satellites), L2C absent sur un tiers des satellites GPS (blocs anciens). Avec `avoid_gps_l2w_b`, la
    /// bande 2 GPS prend L2C malgré la majorité de L2W, et la solution reste juste.
    #[test]
    fn um980_l2c_prefere_a_l2w() {
        let signals = vec![
            (
                Sys::Gps,
                vec![
                    Signal::new(1, 'C'),
                    Signal::new(2, 'W'),
                    Signal::new(2, 'L'),
                ],
            ),
            (Sys::Galileo, vec![Signal::new(1, 'C'), Signal::new(5, 'Q')]),
        ];
        let filter = |o: &mut EpochObs, is_b: bool| {
            for so in &mut o.sats {
                if so.sat.sys != Sys::Gps {
                    continue;
                }
                if so.sat.prn % 3 == 0 {
                    so.signals
                        .retain(|x| !(x.sig.band == 2 && x.sig.attr == 'L'));
                }
                if is_b {
                    for x in &mut so.signals {
                        if x.sig.band == 2 && x.sig.attr == 'W' {
                            x.code = x.code.map(|c| c + 1.5);
                        }
                    }
                }
            }
        };
        let (_, _, codes_sans) = run_pair_full(
            BaselineConfig::default(),
            60,
            None,
            Some(signals.clone()),
            filter,
        );
        assert!(codes_sans.contains("G2W"), "{codes_sans}");
        let cfg = BaselineConfig {
            avoid_gps_l2w_b: true,
            ..Default::default()
        };
        let (enu, fixed, codes) = run_pair_full(cfg, 500, None, Some(signals), filter);
        println!(
            "UM980 : E {:.3} N {:.3} U {:.3} m ({fixed} fixées), {codes}",
            enu[0], enu[1], enu[2]
        );
        assert!(codes.contains("G2L") && !codes.contains("G2W"), "{codes}");
        assert!(fixed > 200, "{fixed}");
        assert!(
            enu[0].abs() < 0.02 && enu[1].abs() < 0.02 && enu[2].abs() < 0.04,
            "{enu:?}"
        );
        assert!(l2w_unreliable("UNICORE UM980") && l2w_unreliable("um980"));
        assert!(!l2w_unreliable("UNICORE UM982") && !l2w_unreliable("SEPT MOSAIC-X5"));
    }

    /// Bilan de démarrages à froid répétés sur une ligne de base nulle.
    #[derive(Debug, Default)]
    struct Froid {
        /// Époques fixées.
        fixed: usize,
        /// Époques fixées à plus de 5 cm en plan ou 10 cm en hauteur de la vérité (définition
        /// d'une fausse fixation du banc `bench/mrtklib`).
        false_fixes: usize,
        /// Tranches (démarrages) avec au moins une époque fixée, et avec une fausse fixation.
        segments_fixed: usize,
        segments_false: usize,
        /// Plus grands écarts des époques fixées, en plan et en hauteur (m).
        worst_h: f64,
        worst_u: f64,
    }

    /// Deux récepteurs sur la même antenne (ligne de base nulle), à 1 Hz : le filtre repart de
    /// zéro toutes les `len` époques, `segments` fois. `filter(obs, est_b)` modifie les
    /// observations de A (`false`) ou de B (`true`).
    fn cold_starts(
        cfg: BaselineConfig,
        segments: usize,
        len: usize,
        filter: impl Fn(&mut EpochObs, bool),
    ) -> Froid {
        let start = Epoch::from_utc(2026, 10, 31, 10, 0, 0.0);
        let geo = Geodetic {
            lat: 45.0f64.to_radians(),
            lon: 3.0f64.to_radians(),
            h: 300.0,
        };
        let mk = |seed_rcv: u64, clk: f64| SimConfig {
            start,
            duration_s: (segments * len) as f64,
            interval_s: 1.0,
            marker: geo,
            systems: vec![Sys::Gps, Sys::Galileo],
            seed: 7,
            receiver_seed: seed_rcv,
            clk_rcv_s: clk,
            ..Default::default()
        };
        let mut wa = SimWorld::new(mk(1, 1.2e-4));
        let mut wb = SimWorld::new(mk(2, -3.7e-5));
        let mut bl = Baseline::new(cfg, wa.truth_position(start));
        let mut out = Froid::default();
        for seg in 0..segments {
            bl.reset();
            let (mut any_fixed, mut any_false) = (false, false);
            for k in 0..len {
                let t = start + (seg * len + k) as f64;
                let mut oa = wa.next_epoch(t);
                let mut ob = wb.next_epoch(t);
                filter(&mut oa, false);
                filter(&mut ob, true);
                bl.push_reference(oa);
                let Some(Ok(s)) = bl.push_rover(&ob, &wb.nav) else {
                    continue;
                };
                if !s.fixed {
                    continue;
                }
                let truth = wb.truth_position(t);
                let enu = geo.to_enu(&models::sub(&s.pos, &truth));
                let (h, u) = (enu[0].hypot(enu[1]), enu[2].abs());
                out.fixed += 1;
                out.worst_h = out.worst_h.max(h);
                out.worst_u = out.worst_u.max(u);
                any_fixed = true;
                if h > 0.05 || u > 0.10 {
                    out.false_fixes += 1;
                    any_false = true;
                }
            }
            out.segments_fixed += any_fixed as usize;
            out.segments_false += any_false as usize;
        }
        out
    }

    /// Réglages d'avant les contrôles « position déterminée » et « position précise ».
    fn sans_controle_de_position() -> BaselineConfig {
        let mut cfg = sans_rapport_de_variance();
        if let Some(ar) = cfg.ppp.ar.as_mut() {
            ar.max_pos_sigma_h_m = 0.0;
            ar.max_pos_sigma_u_m = 0.0;
        }
        cfg
    }

    /// Sans le contrôle « position déterminée » (rapport de variance), mais avec le contrôle
    /// « position précise » (écart-type annoncé).
    fn sans_rapport_de_variance() -> BaselineConfig {
        let mut cfg = BaselineConfig::default();
        if let Some(ar) = cfg.ppp.ar.as_mut() {
            ar.max_pos_var_ratio = 0.0;
        }
        cfg
    }

    /// Erreurs de code de B corrélées dans le temps, propres à chaque satellite et à chaque
    /// bande : processus de Gauss–Markov d'écart-type `sigma` (m) et de temps de corrélation
    /// `tau` (s), tirage reproductible. Mesure sur le banc de ligne de base nulle du poste d’essai
    /// (10/11/2026, trois récepteurs de marques différentes sur une antenne, 182 séries
    /// satellite × signal × paire) : simples différences de code de 0,31 m d'écart-type à 1 Hz en
    /// médiane (0,16 à 0,60 m pour 80 % des séries), autocorrélation de 0,74 à 10 s (0,53 à
    /// 0,86), nulle à 60 s ; la moyenne sur 60 s garde 0,22 m, soit deux échantillons
    /// indépendants par minute là où le filtre en compte douze (`noise_correlation_s` = 5 s).
    fn code_correle(sigma: f64, tau: f64) -> impl Fn(&mut EpochObs, bool) {
        use rand::prelude::*;
        use rand_distr::StandardNormal;
        let rng = std::cell::RefCell::new(StdRng::seed_from_u64(54));
        let errs: std::cell::RefCell<HashMap<(Sat, u8), f64>> = Default::default();
        let phi = (-1.0 / tau).exp();
        move |o: &mut EpochObs, is_b: bool| {
            if !is_b {
                return;
            }
            let (mut rng, mut errs) = (rng.borrow_mut(), errs.borrow_mut());
            for so in &mut o.sats {
                for x in &mut so.signals {
                    let g: f64 = rng.sample(StandardNormal);
                    let e = errs
                        .entry((so.sat, x.sig.band))
                        .and_modify(|e| *e = phi * *e + (1.0 - phi * phi).sqrt() * sigma * g)
                        .or_insert(sigma * g);
                    x.code = x.code.map(|c| c + *e);
                }
            }
        }
    }

    /// Cause des fausses fixations du banc de ligne de base nulle du poste d’essai (63 époques sur les
    /// 9 cas, jusqu'à 1,06 m en hauteur, toutes dans la première minute) : une fixation
    /// partielle validée (voies larges, ou tout sauf la combinaison qui porte la hauteur) était
    /// publiée comme fixée alors que la position restait celle du flottant. Bruit blanc du
    /// simulateur, quatre démarrages à froid de 80 s : sans le contrôle « position déterminée »,
    /// des époques « fixées » sortent à plus de 5 cm en plan ou 10 cm en hauteur ; avec lui,
    /// aucune, et chaque démarrage fixe quand même, au centimètre.
    #[test]
    fn fixation_partielle_pas_publiee_comme_fixee() {
        let avant = cold_starts(sans_controle_de_position(), 4, 80, |_, _| {});
        let apres = cold_starts(BaselineConfig::default(), 4, 80, |_, _| {});
        println!("sans contrôle : {avant:?}\navec contrôle : {apres:?}");
        assert!(
            avant.false_fixes > 0,
            "le défaut n'est plus reproduit : {avant:?}"
        );
        assert_eq!(apres.false_fixes, 0, "{apres:?}");
        assert_eq!(apres.segments_fixed, 4, "{apres:?}");
        assert!(apres.fixed > 60, "{apres:?}");
        assert!(apres.worst_h < 0.02 && apres.worst_u < 0.05, "{apres:?}");
    }

    /// Troposphère relative : a priori au millimètre pour une ligne de base nulle, croissant avec
    /// la longueur et la différence de hauteur, plafonné par l'ancien réglage (5 cm).
    #[test]
    fn troposphere_relative_selon_la_ligne() {
        let cfg = BaselineConfig::default();
        assert!((cfg.ztd_sigma(0.0, 0.0) - 0.001).abs() < 1e-12);
        assert!((cfg.ztd_sigma(10_000.0, 0.0) - 0.021).abs() < 1e-12);
        assert!((cfg.ztd_sigma(1_000.0, -100.0) - 0.013).abs() < 1e-12);
        assert_eq!(cfg.ztd_sigma(100_000.0, 0.0), 0.05);
        assert_eq!(cfg.ztd_sigma(0.0, 2_000.0), 0.05);
        // Ligne de 12 km et 120 m de dénivelé des essais : 3,7 cm, proche de l'ancien réglage.
        assert!((cfg.ztd_sigma(12_000.0, 120.0) - 0.037).abs() < 1e-12);
    }

    /// Ligne de base nulle : avec l'ancien a priori (5 cm quelle que soit la ligne), la hauteur
    /// des premières époques fixées est incertaine de plusieurs centimètres (3 cm ici, 5 cm sur
    /// le banc du poste d’essai) ; avec l'a priori selon la ligne, elle est au centimètre dès la première
    /// fixation, qui ne vient pas plus tard.
    #[test]
    fn ligne_nulle_hauteur_fixee_au_centimetre() {
        // Rend (première époque fixée, plus grand écart-type vertical des époques fixées,
        // plus grand écart en hauteur des époques fixées).
        let run = |cfg: BaselineConfig| {
            let start = Epoch::from_utc(2026, 10, 31, 10, 0, 0.0);
            let geo = Geodetic {
                lat: 45.0f64.to_radians(),
                lon: 3.0f64.to_radians(),
                h: 300.0,
            };
            let mk = |seed_rcv: u64, clk: f64| SimConfig {
                start,
                duration_s: 150.0,
                interval_s: 1.0,
                marker: geo,
                systems: vec![Sys::Gps, Sys::Galileo],
                seed: 7,
                receiver_seed: seed_rcv,
                clk_rcv_s: clk,
                ..Default::default()
            };
            let mut wa = SimWorld::new(mk(1, 1.2e-4));
            let mut wb = SimWorld::new(mk(2, -3.7e-5));
            let mut bl = Baseline::new(cfg, wa.truth_position(start));
            let (mut first, mut sigma_u, mut worst_u) = (None, 0.0f64, 0.0f64);
            for k in 0..150 {
                let t = start + k as f64;
                let (oa, ob) = (wa.next_epoch(t), wb.next_epoch(t));
                let Ok(s) = bl.process_pair(&oa, &ob, &wb.nav) else {
                    continue;
                };
                if s.fixed {
                    first.get_or_insert(k);
                    sigma_u = sigma_u.max(s.sigma_enu[2]);
                    let enu = geo.to_enu(&models::sub(&s.pos, &wb.truth_position(t)));
                    worst_u = worst_u.max(enu[2].abs());
                }
            }
            (first, sigma_u, worst_u)
        };
        let ancien = run(BaselineConfig {
            ztd_min_m: 0.05,
            ..Default::default()
        });
        let nouveau = run(BaselineConfig::default());
        println!("a priori de 5 cm : {ancien:?} ; selon la ligne : {nouveau:?}");
        let (f0, f1) = (ancien.0.unwrap(), nouveau.0.unwrap());
        assert!(f1 <= f0, "{f1} {f0}");
        assert!(ancien.1 > 0.02 && nouveau.1 < ancien.1 / 2.0, "{ancien:?}");
        assert!(nouveau.1 < 0.015 && nouveau.2 < 0.01, "{nouveau:?}");
    }

    /// Seul le statut change : une fixation partielle qui ne détermine pas la position n'est
    /// pas déclarée fixée, mais sa position (contrainte par les entiers validés) reste publiée
    /// avec sa covariance, plus près de la vérité que le flottant du filtre.
    #[test]
    fn fixation_partielle_publiee_sans_le_statut() {
        let start = Epoch::from_utc(2026, 10, 31, 10, 0, 0.0);
        let geo = Geodetic {
            lat: 45.0f64.to_radians(),
            lon: 3.0f64.to_radians(),
            h: 300.0,
        };
        let mk = |seed_rcv: u64, clk: f64| SimConfig {
            start,
            duration_s: 80.0,
            interval_s: 1.0,
            marker: geo,
            systems: vec![Sys::Gps, Sys::Galileo],
            seed: 7,
            receiver_seed: seed_rcv,
            clk_rcv_s: clk,
            ..Default::default()
        };
        let mut wa = SimWorld::new(mk(1, 1.2e-4));
        let mut wb = SimWorld::new(mk(2, -3.7e-5));
        let mut bl = Baseline::new(BaselineConfig::default(), wa.truth_position(start));
        // (écart en plan de la position publiée, du flottant du filtre), époques concernées.
        let mut partial: Vec<(f64, f64)> = Vec::new();
        for k in 0..80 {
            let t = start + k as f64;
            let (oa, ob) = (wa.next_epoch(t), wb.next_epoch(t));
            let Ok(s) = bl.process_pair(&oa, &ob, &wb.nav) else {
                continue;
            };
            let ar = s.ar.clone().unwrap_or_default();
            if !matches!(
                ar.refusal,
                Some(crate::ar::ArRefusal::PositionNotFixed { .. })
            ) {
                continue;
            }
            assert!(!s.fixed && !ar.fixed, "{ar:?}");
            assert!(
                ar.n_fixed >= 4 && ar.pos_var_ratio > MAX_POS_VAR_RATIO,
                "{ar:?}"
            );
            assert!(ar.reason.is_some_and(|r| r.contains("pas encore fixée")));
            let truth = wb.truth_position(t);
            let plan = |p: &V3| {
                let e = geo.to_enu(&models::sub(p, &truth));
                e[0].hypot(e[1])
            };
            let float = bl.ppp.position().unwrap();
            assert!(models::norm(&models::sub(&s.pos, &float)) > 1e-4);
            partial.push((plan(&s.pos), plan(&float)));
        }
        let n = partial.len() as f64;
        let (published, float) = partial
            .iter()
            .fold((0.0, 0.0), |a, p| (a.0 + p.0 / n, a.1 + p.1 / n));
        println!(
            "{} époques de fixation partielle : écart moyen en plan {:.3} m publié, {:.3} m flottant",
            partial.len(),
            published,
            float
        );
        assert!(partial.len() >= 10, "{}", partial.len());
        assert!(published < float, "{published} {float}");
    }

    /// Même défaut, aggravé comme sur les vrais récepteurs : les erreurs de code entre deux
    /// récepteurs de marques différentes sont corrélées sur une trentaine de secondes (0,3 m), le
    /// filtre les croit indépendantes toutes les 5 s, et le flottant du début s'écarte de 3 à
    /// 4 fois son écart-type (EXA2 → EXA4, GPS seul, à 34 s : 0,95 m en hauteur pour σ 0,28 m).
    /// Sans le contrôle, les démarrages publient des époques « fixées » fausses de plusieurs
    /// décimètres ; avec lui, aucune.
    #[test]
    fn code_correle_sans_fausse_fixation() {
        let avant = cold_starts(sans_controle_de_position(), 4, 80, code_correle(0.3, 30.0));
        let apres = cold_starts(BaselineConfig::default(), 4, 80, code_correle(0.3, 30.0));
        println!("sans contrôle : {avant:?}\navec contrôle : {apres:?}");
        assert!(
            avant.segments_false >= 2,
            "le défaut n'est plus reproduit : {avant:?}"
        );
        assert!(avant.worst_h > 0.10 || avant.worst_u > 0.20, "{avant:?}");
        assert_eq!(apres.false_fixes, 0, "{apres:?}");
        assert_eq!(apres.segments_fixed, 4, "{apres:?}");
        assert!(apres.worst_h < 0.02 && apres.worst_u < 0.05, "{apres:?}");
        // Le contrôle « position précise » (écart-type annoncé) ne remplace pas celui-ci : il
        // arrête la plupart de ces époques, mais ici le flottant est trop sûr de lui (erreurs de
        // code corrélées), et une fixation partielle annoncée dans la tolérance reste fausse.
        let precise_seul = cold_starts(sans_rapport_de_variance(), 4, 80, code_correle(0.3, 30.0));
        println!("écart-type annoncé seul : {precise_seul:?}");
        assert!(precise_seul.false_fixes > 0, "{precise_seul:?}");
        assert!(
            precise_seul.false_fixes < avant.false_fixes,
            "{precise_seul:?}"
        );
    }

    /// Défaut du banc « lignes de base » (paire simulée à 8,7 km, GPS seul, position libre à
    /// chaque époque, 30 s) : quand il ne reste que quatre satellites, toutes les ambiguïtés sont
    /// fixées, et justes, mais sans redondance la position vaut des décimètres ; elle était
    /// pourtant déclarée « fixée ». Avec le contrôle « position précise », ces époques gardent
    /// leur solution contrainte et leur covariance, sans le statut ; les autres ne changent pas.
    #[test]
    fn fixee_veut_dire_position_precise() {
        use crate::ar::ArRefusal;
        use crate::ppp::PosMode;
        #[derive(Debug, Default)]
        struct Bilan {
            fixed: usize,
            false_fixes: usize,
            /// Époques fixées dont l'écart-type annoncé dépasse 5 cm en plan ou 10 cm en hauteur.
            fixed_imprecise: usize,
            /// Époques « position imprécise » : entiers fixés, statut refusé.
            refused: usize,
            four_sats_fixed: usize,
            worst_h: f64,
            worst_u: f64,
        }
        let run = |control: bool| {
            let start = Epoch::from_utc(2026, 10, 31, 10, 0, 0.0);
            let mk = |lat: f64, lon: f64, h: f64, seed_rcv: u64| SimConfig {
                start,
                duration_s: 7200.0,
                interval_s: 30.0,
                marker: Geodetic {
                    lat: lat.to_radians(),
                    lon: lon.to_radians(),
                    h,
                },
                seed: 1,
                receiver_seed: seed_rcv,
                ..Default::default()
            };
            let mut wa = SimWorld::new(mk(43.5607, 1.4809, 207.0, 1));
            let mut wb = SimWorld::new(mk(43.5746, 1.3751, 158.0, 2));
            let geo = wb.cfg.marker;
            let mut cfg = BaselineConfig::default();
            cfg.ppp.mode = PosMode::Kinematic { q: 1500.0 };
            cfg.ppp.systems = vec![Sys::Gps];
            cfg.ppp.elevation_mask_deg = 15.0;
            if let Some(ar) = cfg.ppp.ar.as_mut() {
                // Réglages de `gnss-ppp ppk` à 30 s.
                ar.min_arc_epochs = 2;
                ar.max_var_cycles2 = 1.0;
                if !control {
                    ar.max_pos_sigma_h_m = 0.0;
                    ar.max_pos_sigma_u_m = 0.0;
                }
            }
            let mut bl = Baseline::new(cfg, wa.truth_position(start));
            let mut out = Bilan::default();
            for (oa, ob) in wa.generate().iter().zip(wb.generate().iter()) {
                let Ok(s) = bl.process_pair(oa, ob, &wb.nav) else {
                    continue;
                };
                let ar = s.ar.clone().unwrap_or_default();
                let sigma_h = s.sigma_enu[0].hypot(s.sigma_enu[1]);
                let imprecise = sigma_h > MAX_POS_SIGMA_H_M || s.sigma_enu[2] > MAX_POS_SIGMA_U_M;
                if let Some(ArRefusal::PositionImprecise {
                    sigma_h_m,
                    sigma_u_m,
                    ..
                }) = &ar.refusal
                {
                    out.refused += 1;
                    // Entiers validés, solution contrainte publiée avec sa covariance, dite
                    // imprécise pour la raison annoncée.
                    assert!(!s.fixed && !ar.fixed && ar.n_fixed >= 4, "{ar:?}");
                    assert!(imprecise, "{:?}", s.sigma_enu);
                    assert!((sigma_h_m - sigma_h).abs() < 1e-9);
                    assert!((sigma_u_m - s.sigma_enu[2]).abs() < 1e-9);
                    assert!(ar
                        .reason
                        .is_some_and(|r| r.contains("géométrie trop faible")));
                }
                if !s.fixed {
                    continue;
                }
                let enu = geo.to_enu(&models::sub(&s.pos, &wb.truth_position(s.t)));
                let (h, u) = (enu[0].hypot(enu[1]), enu[2].abs());
                out.fixed += 1;
                out.false_fixes += (h > 0.05 || u > 0.10) as usize;
                out.fixed_imprecise += imprecise as usize;
                out.four_sats_fixed += (s.n_sat <= 4) as usize;
                out.worst_h = out.worst_h.max(h);
                out.worst_u = out.worst_u.max(u);
            }
            out
        };
        let avant = run(false);
        let apres = run(true);
        println!("sans contrôle : {avant:?}\navec contrôle : {apres:?}");
        // Le défaut : des époques fixées fausses, de plusieurs décimètres, toutes annoncées
        // imprécises par le moteur lui-même.
        assert!(
            avant.false_fixes >= 5,
            "le défaut n'est plus reproduit : {avant:?}"
        );
        assert!(avant.worst_u > 0.20, "{avant:?}");
        assert!(avant.fixed_imprecise >= avant.false_fixes, "{avant:?}");
        assert_eq!(avant.refused, 0, "{avant:?}");
        // Avec le contrôle : plus aucune, et seules les époques annoncées imprécises ont perdu
        // le statut.
        assert_eq!(apres.false_fixes, 0, "{apres:?}");
        assert_eq!(apres.fixed_imprecise, 0, "{apres:?}");
        assert_eq!(apres.refused, avant.fixed_imprecise, "{avant:?} {apres:?}");
        assert_eq!(
            apres.fixed + apres.refused,
            avant.fixed,
            "{avant:?} {apres:?}"
        );
        assert!(apres.fixed > 100, "{apres:?}");
        assert!(apres.worst_h < 0.05 && apres.worst_u < 0.10, "{apres:?}");
    }

    /// En statique, quatre satellites suffisent à garder une position déjà déterminée : le
    /// contrôle « position précise » porte sur l'écart-type annoncé, pas sur le nombre de
    /// satellites. Ligne de base GPS seul fixée, puis réduite à quatre satellites : le contrôle
    /// ne retire aucune des époques fixées, toutes au centimètre.
    #[test]
    fn quatre_satellites_en_statique_restent_fixes() {
        // Rend (époques fixées avec quatre satellites, pire écart en plan ou demi-écart en
        // hauteur de ces époques).
        let run = |control: bool| {
            let start = Epoch::from_utc(2026, 10, 31, 10, 0, 0.0);
            let mk = |lat: f64, seed_rcv: u64| SimConfig {
                start,
                duration_s: 1500.0,
                interval_s: 30.0,
                marker: Geodetic {
                    lat: lat.to_radians(),
                    lon: 3.0f64.to_radians(),
                    h: 300.0,
                },
                seed: 7,
                receiver_seed: seed_rcv,
                ..Default::default()
            };
            let mut wa = SimWorld::new(mk(45.0, 1));
            let mut wb = SimWorld::new(mk(45.05, 2));
            let geo = wb.cfg.marker;
            let mut cfg = BaselineConfig::default();
            cfg.ppp.systems = vec![Sys::Gps];
            if let (false, Some(ar)) = (control, cfg.ppp.ar.as_mut()) {
                ar.max_pos_sigma_h_m = 0.0;
                ar.max_pos_sigma_u_m = 0.0;
            }
            let mut bl = Baseline::new(cfg, wa.truth_position(start));
            let (obs_a, obs_b) = (wa.generate(), wb.generate());
            // Quatre satellites GPS vus par les deux stations du début à la fin : les seuls
            // gardés après dix minutes.
            let keep: Vec<Sat> = obs_b[0]
                .sats
                .iter()
                .map(|s| s.sat)
                .filter(|sat| {
                    sat.sys == Sys::Gps
                        && obs_a
                            .iter()
                            .chain(obs_b.iter())
                            .all(|e| e.sats.iter().any(|s| s.sat == *sat))
                })
                .take(4)
                .collect();
            assert_eq!(keep.len(), 4);
            let (mut fixed_four, mut worst) = (0, 0.0f64);
            for (k, (oa, ob)) in obs_a.iter().zip(obs_b.iter()).enumerate() {
                let (mut oa, mut ob) = (oa.clone(), ob.clone());
                if k >= 20 {
                    oa.sats.retain(|s| keep.contains(&s.sat));
                    ob.sats.retain(|s| keep.contains(&s.sat));
                }
                let Ok(s) = bl.process_pair(&oa, &ob, &wb.nav) else {
                    continue;
                };
                if k >= 20 && s.fixed {
                    assert_eq!(s.n_sat, 4);
                    fixed_four += 1;
                    let enu = geo.to_enu(&models::sub(&s.pos, &wb.truth_position(s.t)));
                    worst = worst.max(enu[0].hypot(enu[1])).max(enu[2].abs() / 2.0);
                }
            }
            (fixed_four, worst)
        };
        let (sans, avec) = (run(false), run(true));
        println!("quatre satellites, statique : {sans:?} sans contrôle, {avec:?} avec");
        assert!(sans.0 >= 10, "{sans:?}");
        assert_eq!(avec, sans);
        assert!(avec.1 < 0.03, "{avec:?}");
    }

    /// Hypothèse écartée sur le banc du poste d’essai (900 000 doubles différences de phase des trois
    /// paires de récepteurs, 17 couples de signaux : entières, écart-type de 0,004 à 0,012 cycle,
    /// aucun saut d'entier en 2 h), mais qui ne doit jamais donner de fixation fausse : B décale
    /// d'un quart de cycle la phase L2 de la moitié des satellites GPS, avec le même code des
    /// deux côtés (rien ne le signale). Les doubles différences ne sont plus entières : le moteur
    /// doit refuser, pas publier une position fixée fausse.
    #[test]
    fn quart_de_cycle_non_signale_jamais_fixe_faux() {
        let r = cold_starts(BaselineConfig::default(), 3, 150, |o, is_b| {
            if !is_b {
                return;
            }
            for so in &mut o.sats {
                if so.sat.sys == Sys::Gps && so.sat.prn % 2 == 1 {
                    for x in &mut so.signals {
                        if x.sig.band == 2 {
                            x.phase = x.phase.map(|p| p + 0.25);
                        }
                    }
                }
            }
        });
        println!("quart de cycle non signalé : {r:?}");
        assert_eq!(r.false_fixes, 0, "{r:?}");
    }

    #[test]
    fn variantes_reconnues() {
        let s = |b, a| Signal::new(b, a);
        assert!(same_signal(Sys::Galileo, s(1, 'C'), s(1, 'X')));
        assert!(same_signal(Sys::Gps, s(2, 'L'), s(2, 'X')));
        assert!(!same_signal(Sys::Gps, s(2, 'W'), s(2, 'L')));
        assert!(!same_signal(Sys::Gps, s(1, 'C'), s(1, 'X')));
        assert!(!same_signal(Sys::Beidou, s(7, 'I'), s(7, 'D')));
        assert!(same_signal(Sys::Beidou, s(5, 'P'), s(5, 'X')));
    }

    /// Replis d'antenne de A et de B visibles depuis la ligne de base : les corrections faites
    /// par le moteur (sur ses copies du modèle) se lisent par `antenna_fallbacks`.
    #[test]
    fn replis_d_antenne_visibles() {
        let mut ant = AntennaModel {
            name: "GPS SEUL".into(),
            ..Default::default()
        };
        ant.pco.insert(('G', 1), [0.0, 0.0, 0.1]);
        ant.pco.insert(('G', 2), [0.0, 0.0, 0.1]);
        let mut cfg = BaselineConfig {
            ref_antenna: Some(ant.clone()),
            ..Default::default()
        };
        cfg.ppp.rcv_antenna = Some(ant);
        let b = Baseline::new(cfg, [4_300_000.0, 100_000.0, 4_700_000.0]);
        assert!(b.antenna_fallbacks().is_empty());
        let a = b.cfg.ref_antenna.clone().unwrap();
        a.receiver_correction(Sys::Galileo, 1, 0.0, 1.0);
        a.receiver_correction(Sys::Gps, 1, 0.0, 1.0);
        let r = b.ppp.cfg.rcv_antenna.clone().unwrap();
        r.receiver_correction(Sys::Beidou, 2, 0.0, 1.0);
        let got: Vec<_> = b
            .antenna_fallbacks()
            .iter()
            .map(|f| (f.sys, f.band, f.used_sys, f.used_band))
            .collect();
        // B1I (C02, 1561 MHz) prend L1, la bande GPS la plus proche en fréquence.
        assert_eq!(got, vec![('C', 2, 'G', 1), ('E', 1, 'G', 1)]);
    }

    /// Antenne de la référence avec 10 cm de décalage vertical du centre de phase (les
    /// observations simulées n'en ont pas) : la correction appliquée au modèle de A doit relever B
    /// d'autant. Vérifie le signe et le branchement de `ref_antenna`.
    #[test]
    fn antenne_de_reference_appliquee() {
        let mut ant = AntennaModel {
            name: "TEST PCO".into(),
            ..Default::default()
        };
        for (s, bands) in [('G', [1u8, 2, 5]), ('E', [1, 5, 7])] {
            for b in bands {
                ant.pco.insert((s, b), [0.0, 0.0, 0.10]);
            }
        }
        let cfg = BaselineConfig {
            ref_antenna: Some(ant),
            ..Default::default()
        };
        let (enu, fixed) = run_pair(cfg, 400);
        println!(
            "antenne de référence : écart E {:.3} N {:.3} U {:.3} m ({fixed} fixées)",
            enu[0], enu[1], enu[2]
        );
        assert!(fixed > 50, "{fixed}");
        assert!(
            enu[0].abs() < 0.02 && enu[1].abs() < 0.02 && (enu[2] - 0.10).abs() < 0.03,
            "{enu:?}"
        );
    }
}

#[cfg(test)]
mod bench {
    use super::*;
    use crate::sim::{SimConfig, SimWorld};
    use gnss_codec::sat::Sys;

    /// Coût d'une liaison (`cargo test --release -p gnss-engine baseline_cout -- --ignored --nocapture`).
    #[test]
    #[ignore]
    fn baseline_cout() {
        let start = Epoch::from_utc(2026, 10, 31, 10, 0, 0.0);
        for systems in [
            vec![Sys::Gps, Sys::Galileo, Sys::Beidou],
            vec![Sys::Gps, Sys::Glonass, Sys::Galileo, Sys::Beidou],
        ] {
            let mk = |marker: Geodetic, seed_rcv: u64| SimConfig {
                start,
                duration_s: 900.0,
                interval_s: 1.0,
                marker,
                systems: systems.clone(),
                seed: 7,
                receiver_seed: seed_rcv,
                ..Default::default()
            };
            let mut wa = SimWorld::new(mk(
                Geodetic {
                    lat: 45f64.to_radians(),
                    lon: 3f64.to_radians(),
                    h: 300.0,
                },
                1,
            ));
            let mut wb = SimWorld::new(mk(
                Geodetic {
                    lat: 45.1f64.to_radians(),
                    lon: 3.05f64.to_radians(),
                    h: 420.0,
                },
                2,
            ));
            let epochs: Vec<_> = (0..900)
                .map(|k| {
                    (
                        wa.next_epoch(start + k as f64),
                        wb.next_epoch(start + k as f64),
                    )
                })
                .collect();
            let mut cfg = BaselineConfig::default();
            cfg.ppp.systems = systems.clone();
            let mut bl = Baseline::new(cfg, wa.truth_position(start));
            let t0 = std::time::Instant::now();
            let mut fixed = 0;
            for (a, b) in &epochs {
                if let Ok(s) = bl.process_pair(a, b, &wb.nav) {
                    fixed += s.fixed as u32;
                }
            }
            let dt = t0.elapsed().as_secs_f64();
            println!(
            "liaison {:?} : {:.2} ms par époque ({} satellites, {fixed}/900 fixées) → {:.0} liaisons à 1 Hz par cœur",
            systems,
            dt * 1000.0 / 900.0,
            epochs[0].1.sats.len(),
            900.0 / dt
        );
        }
    }
}

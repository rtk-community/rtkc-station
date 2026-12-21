//! Combinaison de plusieurs flux SSR en un seul : les corrections de chaque fournisseur sont
//! d'abord ramenées en positions et horloges absolues (chaque fournisseur peut désigner une
//! éphéméride différente), les datums d'horloge sont alignés par constellation (décalage commun
//! estimé par médiane itérée), puis une moyenne pondérée robuste par satellite écarte les
//! valeurs aberrantes. Le résultat est ré-exprimé en corrections (RAC + horloge) relatives à
//! l'éphéméride de référence la plus récente, encodable en IGS SSR.
//!
//! Les biais de code sont combinés de la même façon ; les biais de phase sont repris d'un seul
//! fournisseur (la combinaison casserait leur caractère entier) et restent approximatifs à
//! hauteur du bruit de combinaison des horloges.

use crate::eph::{NavStore, SatState};
use crate::models::{self, V3};
use crate::sat::{Sat, Signal, Sys, C};
use crate::ssr::{SsrStore, Timed};
use crate::time::Epoch;
use gnss_codec::msm::Constellation;
use gnss_codec::ssr::{
    update_interval_index, ClockCorr, CodeBias, CodeBiasEntry, OrbitCorr, PhaseBiasEntry, SsrBody,
    SsrFormat, SsrHeader, SsrKind, SsrMessage,
};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, HashMap};

/// Corrections d'orbite et d'horloge qui transforment un état radiodiffusé en l'état précis
/// donné (inverse de l'application : δO = Rᵀ(X_rd − X), δC = (dt − dt_rd)·c).
pub fn corrections_from_state(brdc: &SatState, precise: &SatState) -> ([f64; 3], f64) {
    let (r, v) = (brdc.pos, brdc.vel);
    let ea = models::unit(&v);
    let ec = models::unit(&models::cross(&r, &v));
    let er = models::cross(&ea, &ec);
    let d = models::sub(&r, &precise.pos);
    (
        [
            models::dot(&er, &d),
            models::dot(&ea, &d),
            models::dot(&ec, &d),
        ],
        (precise.clk - brdc.clk) * C,
    )
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CombineConfig {
    /// Écart maximal à la moyenne toléré (m) pour une horloge et pour une composante d'orbite.
    pub max_clock_dev_m: f64,
    pub max_orbit_dev_m: f64,
    /// Fournisseurs minimaux pour qu'un satellite soit combiné.
    pub min_providers: usize,
    /// Indice du fournisseur dont les biais de phase sont repris (aucun si `None`).
    pub phase_bias_from: Option<usize>,
    /// Intervalle de mise à jour annoncé (s) et identifiants du flux combiné.
    pub update_interval_s: f64,
    pub provider_id: u16,
    pub solution_id: u8,
}

impl Default for CombineConfig {
    fn default() -> Self {
        CombineConfig {
            max_clock_dev_m: 0.3,
            max_orbit_dev_m: 0.5,
            min_providers: 1,
            phase_bias_from: None,
            update_interval_s: 5.0,
            provider_id: 0,
            solution_id: 0,
        }
    }
}

pub struct ProviderInput<'a> {
    pub name: String,
    pub store: &'a SsrStore,
    /// Poids dans la moyenne ; 0 (ou moins) : **observateur**, comparé au combiné (décalage
    /// d'horloge, écarts RAC) sans jamais y entrer — un flux à contrôler avant de le mêler (Ginan).
    pub weight: f64,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ProviderStat {
    pub name: String,
    pub n_sats: usize,
    pub n_used: usize,
    pub n_rejected: usize,
    /// Satellites comparés au combiné, membres et observateurs (une source de poids 0 n'est
    /// jamais « utilisée » mais est comparée : c'est ce nombre qui dit si ses RMS valent).
    #[serde(default)]
    pub n_compared: usize,
    /// Décalage d'horloge estimé par constellation (m).
    pub clock_offset_m: Vec<(Sys, f64)>,
    /// RMS des écarts au combiné (m) après alignement : radial, tangentiel, normal, horloge.
    pub rms: [f64; 4],
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CombinedSat {
    pub sat: Sat,
    pub pos: V3,
    pub clk: f64,
    /// Position et horloge combinées `RATE_DT` secondes plus tard (mêmes membres), pour les
    /// vitesses des corrections.
    pub pos2: V3,
    pub clk2: f64,
    pub n_providers: usize,
    /// Dispersion entre fournisseurs (m) : orbite 3D et horloge.
    pub spread_orbit: f64,
    pub spread_clock: f64,
    pub iode: u32,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CombineResult {
    pub t: Epoch,
    pub sats: Vec<CombinedSat>,
    pub providers: Vec<ProviderStat>,
}

impl CombineResult {
    /// Magasin SSR du flux combiné (corrections relatives aux éphémérides de référence).
    pub fn to_store(&self, nav: &NavStore, cfg: &CombineConfig) -> SsrStore {
        let mut store = SsrStore::default();
        let stamp = Timed {
            value: (),
            t0: self.t,
            epoch: self.t,
            update_interval_s: cfg.update_interval_s,
            iod_ssr: 0,
            received: self.t,
            source: (0, 0),
            contradicted: false,
        };
        for s in &self.sats {
            let Some(eph) = nav.select_iode(s.sat, s.iode, self.t) else {
                continue;
            };
            let brdc = eph.state(self.t);
            let precise = SatState {
                pos: s.pos,
                vel: brdc.vel,
                clk: s.clk,
                clk_drift: brdc.clk_drift,
                var: 0.0,
                iode: s.iode,
            };
            let (d, dc) = corrections_from_state(&brdc, &precise);
            let (dot, c1) = rates(eph, self.t, s, &d, dc);
            let e = store.sats.entry(s.sat).or_default();
            e.orbit = Some(stamp.with(OrbitCorr {
                prn: s.sat.prn,
                iod: s.iode,
                iod_extra: None,
                radial: d[0],
                along: d[1],
                cross: d[2],
                dot_radial: dot[0],
                dot_along: dot[1],
                dot_cross: dot[2],
            }));
            e.clock = Some(stamp.with(ClockCorr {
                prn: s.sat.prn,
                c0: dc,
                c1,
                c2: 0.0,
            }));
        }
        store
    }
}

/// Vitesses des corrections (RAC m/s, horloge m/s) d'après l'état combiné `RATE_DT` plus tard.
fn rates(
    eph: &crate::eph::Ephemeris,
    t: Epoch,
    s: &CombinedSat,
    d: &[f64; 3],
    dc: f64,
) -> ([f64; 3], f64) {
    let brdc2 = eph.state(t + RATE_DT);
    let precise2 = SatState {
        pos: s.pos2,
        vel: brdc2.vel,
        clk: s.clk2,
        clk_drift: brdc2.clk_drift,
        var: 0.0,
        iode: s.iode,
    };
    let (d2, mut dc2) = corrections_from_state(&brdc2, &precise2);
    dc2 += glonass_relativity_m(s.sat, &brdc2);
    (
        [
            (d2[0] - d[0]) / RATE_DT,
            (d2[1] - d[1]) / RATE_DT,
            (d2[2] - d[2]) / RATE_DT,
        ],
        (dc2 - dc) / RATE_DT,
    )
}

/// GLONASS : l'horloge radiodiffusée ne contient pas la relativité périodique, que le
/// consommateur ajoute lui-même (`SsrOptions::glonass_relativity`) ; la correction transmise
/// doit donc en être exempte : +2 r·v/c (m) par rapport à l'écart d'horloges totales.
fn glonass_relativity_m(sat: Sat, brdc: &SatState) -> f64 {
    if sat.sys == Sys::Glonass {
        2.0 * models::dot(&brdc.pos, &brdc.vel) / C
    } else {
        0.0
    }
}

impl<T> Timed<T> {
    /// Même horodatage, autre valeur.
    pub fn with<U>(&self, value: U) -> Timed<U> {
        Timed {
            value,
            t0: self.t0,
            epoch: self.epoch,
            update_interval_s: self.update_interval_s,
            iod_ssr: self.iod_ssr,
            received: self.received,
            source: (0, 0),
            contradicted: false,
        }
    }
}

fn median(v: &mut [f64]) -> Option<f64> {
    if v.is_empty() {
        return None;
    }
    v.sort_by(|a, b| a.total_cmp(b));
    Some(v[v.len() / 2])
}

/// Écart (s) entre les deux instants d'évaluation servant aux vitesses des corrections.
pub const RATE_DT: f64 = 10.0;

/// Combine les fournisseurs à l'instant `t`.
pub fn combine(
    t: Epoch,
    nav: &NavStore,
    inputs: &[ProviderInput],
    cfg: &CombineConfig,
) -> CombineResult {
    // 1. États absolus par fournisseur et satellite.
    let mut sats: Vec<Sat> = Vec::new();
    for p in inputs {
        for s in p.store.sats.keys() {
            if !sats.contains(s) {
                sats.push(*s);
            }
        }
    }
    sats.sort();
    let mut states: HashMap<(usize, Sat), SatState> = HashMap::new();
    let mut states2: HashMap<(usize, Sat), SatState> = HashMap::new();
    for (pi, p) in inputs.iter().enumerate() {
        for &s in &sats {
            if let (Some(st), Some(st2)) = (
                p.store.precise_state(nav, s, t),
                p.store.precise_state(nav, s, t + RATE_DT),
            ) {
                states.insert((pi, s), st);
                states2.insert((pi, s), st2);
            }
        }
    }

    // 2. Alignement des datums d'horloge par constellation (médiane itérée des écarts à la
    //    moyenne, trois passes).
    let mut offsets: HashMap<(usize, Sys), f64> = HashMap::new();
    let systems: Vec<Sys> = {
        let mut v: Vec<Sys> = sats.iter().map(|s| s.sys).collect();
        v.sort_by_key(|s| *s as u8);
        v.dedup();
        v
    };
    for _ in 0..3 {
        // Moyenne courante par satellite avec les décalages courants.
        let mut mean: HashMap<Sat, f64> = HashMap::new();
        for &s in &sats {
            let mut sum = 0.0;
            let mut wsum = 0.0;
            for (pi, p) in inputs.iter().enumerate() {
                if let Some(st) = states.get(&(pi, s)) {
                    let off = offsets.get(&(pi, s.sys)).copied().unwrap_or(0.0);
                    sum += p.weight * (st.clk * C - off);
                    wsum += p.weight;
                }
            }
            if wsum > 0.0 {
                mean.insert(s, sum / wsum);
            }
        }
        for sys in &systems {
            for (pi, _) in inputs.iter().enumerate() {
                let off = offsets.get(&(pi, *sys)).copied().unwrap_or(0.0);
                let mut devs: Vec<f64> = sats
                    .iter()
                    .filter(|s| s.sys == *sys)
                    .filter_map(|s| {
                        let st = states.get(&(pi, *s))?;
                        let m = mean.get(s)?;
                        Some(st.clk * C - off - m)
                    })
                    .collect();
                if let Some(med) = median(&mut devs) {
                    let e = offsets.entry((pi, *sys)).or_insert(0.0);
                    *e += med;
                }
            }
        }
        // Les décalages sont définis à une constante près : on fixe leur moyenne pondérée à 0
        // par constellation pour garder un datum proche de celui des fournisseurs.
        for sys in &systems {
            let mut sum = 0.0;
            let mut wsum = 0.0;
            for (pi, p) in inputs.iter().enumerate() {
                if let Some(o) = offsets.get(&(pi, *sys)) {
                    sum += p.weight * o;
                    wsum += p.weight;
                }
            }
            if wsum > 0.0 {
                let m = sum / wsum;
                for (pi, _) in inputs.iter().enumerate() {
                    if let Some(o) = offsets.get_mut(&(pi, *sys)) {
                        *o -= m;
                    }
                }
            }
        }
    }

    // 3. Moyenne pondérée robuste par satellite.
    let mut out: Vec<CombinedSat> = Vec::new();
    let mut rejected: HashMap<usize, usize> = HashMap::new();
    let mut used: HashMap<usize, usize> = HashMap::new();
    let mut resid: HashMap<usize, Vec<[f64; 4]>> = HashMap::new();
    for &s in &sats {
        let (mut members, observers): (Vec<(usize, V3, f64, f64)>, Vec<_>) = inputs
            .iter()
            .enumerate()
            .filter_map(|(pi, p)| {
                let st = states.get(&(pi, s))?;
                let off = offsets.get(&(pi, s.sys)).copied().unwrap_or(0.0);
                Some((pi, st.pos, st.clk * C - off, p.weight))
            })
            .partition(|m| m.3 > 0.0);
        if members.len() < cfg.min_providers.max(1) {
            continue;
        }
        // Rejet itératif : on écarte le membre le plus éloigné tant qu'il dépasse le seuil.
        loop {
            let wsum: f64 = members.iter().map(|m| m.3).sum();
            let mean_pos = members.iter().fold([0.0; 3], |acc, m| {
                models::add(&acc, &models::scale(&m.1, m.3 / wsum))
            });
            let mean_clk: f64 = members.iter().map(|m| m.2 * m.3).sum::<f64>() / wsum;
            if members.len() < 3 {
                break;
            }
            let worst = members
                .iter()
                .enumerate()
                .map(|(i, m)| {
                    let dpos = models::norm(&models::sub(&m.1, &mean_pos));
                    let dclk = (m.2 - mean_clk).abs();
                    (
                        i,
                        (dpos / cfg.max_orbit_dev_m).max(dclk / cfg.max_clock_dev_m),
                    )
                })
                .max_by(|a, b| a.1.total_cmp(&b.1))
                .unwrap();
            if worst.1 > 1.0 {
                let pi = members[worst.0].0;
                *rejected.entry(pi).or_default() += 1;
                members.remove(worst.0);
            } else {
                break;
            }
        }
        let wsum: f64 = members.iter().map(|m| m.3).sum();
        let pos = members.iter().fold([0.0; 3], |acc, m| {
            models::add(&acc, &models::scale(&m.1, m.3 / wsum))
        });
        let clk_m: f64 = members.iter().map(|m| m.2 * m.3).sum::<f64>() / wsum;
        let (mut pos2, mut clk2) = ([0.0; 3], 0.0);
        for m in &members {
            if let Some(st2) = states2.get(&(m.0, s)) {
                let off = offsets.get(&(m.0, s.sys)).copied().unwrap_or(0.0);
                pos2 = models::add(&pos2, &models::scale(&st2.pos, m.3 / wsum));
                clk2 += (st2.clk * C - off) * m.3 / wsum;
            }
        }
        let spread_orbit = members
            .iter()
            .map(|m| models::norm(&models::sub(&m.1, &pos)))
            .fold(0.0, f64::max);
        let spread_clock = members
            .iter()
            .map(|m| (m.2 - clk_m).abs())
            .fold(0.0, f64::max);
        // Résidus par fournisseur dans le repère RAC du combiné.
        let vel = members
            .first()
            .and_then(|m| states.get(&(m.0, s)))
            .map(|st| st.vel)
            .unwrap_or([0.0; 3]);
        let ea = models::unit(&vel);
        let ec = models::unit(&models::cross(&pos, &vel));
        let er = models::cross(&ea, &ec);
        for m in &members {
            *used.entry(m.0).or_default() += 1;
        }
        // Écarts au combiné : fournisseurs retenus et observateurs (jamais comptés « utilisés »).
        for m in members.iter().chain(observers.iter()) {
            let d = models::sub(&m.1, &pos);
            resid.entry(m.0).or_default().push([
                models::dot(&er, &d),
                models::dot(&ea, &d),
                models::dot(&ec, &d),
                m.2 - clk_m,
            ]);
        }
        let iode = nav.select(s, t).map(|e| e.iode()).unwrap_or(0);
        out.push(CombinedSat {
            sat: s,
            pos,
            clk: clk_m / C,
            pos2,
            clk2: clk2 / C,
            n_providers: members.len(),
            spread_orbit,
            spread_clock,
            iode,
        });
    }

    let providers = inputs
        .iter()
        .enumerate()
        .map(|(pi, p)| {
            let r = resid.get(&pi).cloned().unwrap_or_default();
            let mut rms = [0.0; 4];
            if !r.is_empty() {
                for k in 0..4 {
                    rms[k] = (r.iter().map(|x| x[k] * x[k]).sum::<f64>() / r.len() as f64).sqrt();
                }
            }
            ProviderStat {
                name: p.name.clone(),
                n_sats: sats
                    .iter()
                    .filter(|s| states.contains_key(&(pi, **s)))
                    .count(),
                n_used: used.get(&pi).copied().unwrap_or(0),
                n_rejected: rejected.get(&pi).copied().unwrap_or(0),
                n_compared: r.len(),
                clock_offset_m: systems
                    .iter()
                    .filter_map(|s| offsets.get(&(pi, *s)).map(|o| (*s, *o)))
                    .collect(),
                rms,
            }
        })
        .collect();
    CombineResult {
        t,
        sats: out,
        providers,
    }
}

/// Biais de code combinés par (satellite, signal), en mètres « à ajouter ».
pub type CodeBiases = HashMap<(Sat, Signal), f64>;

/// Combine les biais de code par satellite et signal (moyenne pondérée, rejet au-delà de
/// `max_dev_m`), et reprend les biais de phase du fournisseur désigné.
pub fn combine_biases(
    t: Epoch,
    inputs: &[ProviderInput],
    cfg: &CombineConfig,
    max_dev_m: f64,
) -> (CodeBiases, Vec<(Sat, PhaseBiasEntry)>) {
    let mut acc: HashMap<(Sat, Signal), Vec<(f64, f64)>> = HashMap::new();
    for p in inputs {
        for (sat, e) in &p.store.sats {
            for (sig, b) in &e.code_bias {
                if p.weight > 0.0 && t.diff(b.epoch).abs() <= p.store.opts.max_age_bias_s {
                    acc.entry((*sat, *sig))
                        .or_default()
                        .push((b.value, p.weight));
                }
            }
        }
    }
    let mut code: CodeBiases = HashMap::new();
    for (k, mut v) in acc {
        loop {
            let w: f64 = v.iter().map(|x| x.1).sum();
            let m = v.iter().map(|x| x.0 * x.1).sum::<f64>() / w;
            if v.len() < 3 {
                code.insert(k, m);
                break;
            }
            let (wi, wd) = v
                .iter()
                .enumerate()
                .map(|(i, x)| (i, (x.0 - m).abs()))
                .max_by(|a, b| a.1.total_cmp(&b.1))
                .unwrap();
            if wd > max_dev_m {
                v.remove(wi);
            } else {
                code.insert(k, m);
                break;
            }
        }
    }
    let mut phase = Vec::new();
    if let Some(pi) = cfg.phase_bias_from {
        if let Some(p) = inputs.get(pi) {
            let mut sats: Vec<&Sat> = p.store.sats.keys().collect();
            sats.sort();
            for sat in sats {
                let e = &p.store.sats[sat];
                // Dans l'ordre des signaux (comme les biais de code dans `to_messages`) : celui
                // d'une table de hachage change à chaque lancement, et le message émis avec lui.
                let mut biases: Vec<_> = e
                    .phase_bias
                    .iter()
                    .filter(|(_, b)| t.diff(b.epoch).abs() <= p.store.opts.max_age_bias_s)
                    .map(|(sig, b)| (*sig, b.value))
                    .collect();
                biases.sort_by_key(|(sig, _)| *sig);
                let biases: Vec<_> = biases.into_iter().map(|(_, b)| b).collect();
                if !biases.is_empty() {
                    let (yaw, rate) = e.yaw.as_ref().map(|y| y.value).unwrap_or((0.0, 0.0));
                    phase.push((
                        *sat,
                        PhaseBiasEntry {
                            prn: sat.prn,
                            yaw_deg: yaw,
                            yaw_rate_deg_s: rate,
                            biases,
                        },
                    ));
                }
            }
        }
    }
    (code, phase)
}

pub fn header(
    kind: SsrKind,
    c: Option<Constellation>,
    t: Epoch,
    cfg: &CombineConfig,
    iod_ssr: u8,
) -> SsrHeader {
    SsrHeader {
        format: SsrFormat::Igs { version: 1 },
        kind,
        constellation: c,
        epoch_s: t.to_gps().1.floor() as u32,
        epoch_is_tod: false,
        update_interval: update_interval_index(cfg.update_interval_s),
        multiple_message: false,
        regional_crs: matches!(kind, SsrKind::Orbit | SsrKind::OrbitClock).then_some(false),
        iod_ssr,
        provider_id: cfg.provider_id,
        solution_id: cfg.solution_id,
        dispersive_bias_consistency: (kind == SsrKind::PhaseBias).then_some(false),
        mw_consistency: (kind == SsrKind::PhaseBias).then_some(false),
    }
}

/// Ajoute à `out` les éléments d'une constellation en autant de messages qu'il faut pour que
/// chacun tienne dans une trame RTCM 3 (1 023 octets de charge utile) et dans le compteur de
/// satellites (6 bits). Le drapeau « d'autres messages suivent » est posé sur tous sauf le
/// dernier. Une orbite+horloge IGS SSR pèse 205 bits par satellite : au-delà de 39 satellites
/// (BeiDou), un message unique dépassait la trame et `encode_frame` paniquait.
fn push_split<T: Clone>(
    out: &mut Vec<SsrMessage>,
    header: &SsrHeader,
    items: &[T],
    body: &dyn Fn(Vec<T>) -> SsrBody,
) {
    use gnss_codec::frame::MAX_PAYLOAD;
    let first = out.len();
    let mut start = 0;
    while start < items.len() {
        let mut n = (items.len() - start).min(63);
        let msg = loop {
            let m = SsrMessage {
                header: header.clone(),
                body: body(items[start..start + n].to_vec()),
            };
            // Non encodable (constellation sans sous-type IGS, valeur hors plage) : laissé tel
            // quel, l'encodeur découpé de l'appelant (`encode_ssr_igs_split`) écarte le message
            // ou le satellite fautif. Un seul élément trop gros ne se découpe pas davantage.
            let fits = gnss_codec::ssr::encode_ssr_igs(&m).map_or(true, |p| p.len() <= MAX_PAYLOAD);
            if fits || n == 1 {
                break m;
            }
            n = n.div_ceil(2);
        };
        out.push(msg);
        start += n;
    }
    let last = out.len().saturating_sub(1);
    for m in &mut out[first..last.max(first)] {
        m.header.multiple_message = true;
    }
}

/// Messages IGS SSR (orbite+horloge, biais de code, biais de phase) du flux combiné, un ou
/// plusieurs par constellation et par type (voir [`push_split`]).
pub fn to_messages(
    res: &CombineResult,
    nav: &NavStore,
    code: &CodeBiases,
    phase: &[(Sat, PhaseBiasEntry)],
    cfg: &CombineConfig,
    iod_ssr: u8,
) -> Vec<SsrMessage> {
    let mut by_sys: BTreeMap<u8, Vec<(OrbitCorr, ClockCorr)>> = BTreeMap::new();
    for s in &res.sats {
        let Some(eph) = nav.select_iode(s.sat, s.iode, res.t) else {
            continue;
        };
        let brdc = eph.state(res.t);
        let precise = SatState {
            pos: s.pos,
            vel: brdc.vel,
            clk: s.clk,
            clk_drift: brdc.clk_drift,
            var: 0.0,
            iode: s.iode,
        };
        let (d, mut dc) = corrections_from_state(&brdc, &precise);
        dc += glonass_relativity_m(s.sat, &brdc);
        let (dot, c1) = rates(eph, res.t, s, &d, dc);
        // Le récepteur rapporte les corrections à t0 = époque + ½ intervalle (standard) : les
        // valeurs transmises sont celles de t0, propagées par les vitesses.
        let half = cfg.update_interval_s / 2.0;
        let d = [
            d[0] + dot[0] * half,
            d[1] + dot[1] * half,
            d[2] + dot[2] * half,
        ];
        let dc = dc + c1 * half;
        // IGS SSR : IOD sur 8 bits (Galileo : IODnav mod 256).
        let iod = s.iode & 0xff;
        by_sys.entry(s.sat.sys as u8).or_default().push((
            OrbitCorr {
                prn: s.sat.prn,
                iod,
                iod_extra: None,
                radial: d[0],
                along: d[1],
                cross: d[2],
                dot_radial: dot[0],
                dot_along: dot[1],
                dot_cross: dot[2],
            },
            ClockCorr {
                prn: s.sat.prn,
                c0: dc,
                c1,
                c2: 0.0,
            },
        ));
    }
    let sys_of = |k: u8| Constellation::all().into_iter().find(|c| *c as u8 == k);
    let mut msgs = Vec::new();
    for (k, v) in &by_sys {
        let Some(c) = sys_of(*k) else { continue };
        let h = header(SsrKind::OrbitClock, Some(c), res.t, cfg, iod_ssr);
        push_split(&mut msgs, &h, v, &SsrBody::OrbitClock);
    }
    // Biais de code par constellation.
    let mut cb: BTreeMap<u8, BTreeMap<u8, Vec<CodeBias>>> = BTreeMap::new();
    for ((sat, sig), b) in code {
        cb.entry(sat.sys as u8)
            .or_default()
            .entry(sat.prn)
            .or_default()
            .push(CodeBias {
                indicator: 0,
                signal: Some(*sig),
                bias: *b,
            });
    }
    for (k, sats) in &cb {
        let Some(c) = sys_of(*k) else { continue };
        let entries: Vec<CodeBiasEntry> = sats
            .iter()
            .map(|(prn, biases)| {
                let mut biases = biases.clone();
                biases.sort_by_key(|b| b.signal);
                CodeBiasEntry { prn: *prn, biases }
            })
            .collect();
        let h = header(SsrKind::CodeBias, Some(c), res.t, cfg, iod_ssr);
        push_split(&mut msgs, &h, &entries, &SsrBody::CodeBias);
    }
    let mut pb: BTreeMap<u8, Vec<PhaseBiasEntry>> = BTreeMap::new();
    for (sat, e) in phase {
        pb.entry(sat.sys as u8).or_default().push(e.clone());
    }
    for (k, v) in &pb {
        let Some(c) = sys_of(*k) else { continue };
        let h = header(SsrKind::PhaseBias, Some(c), res.t, cfg, iod_ssr);
        push_split(&mut msgs, &h, v, &SsrBody::PhaseBias);
    }
    msgs
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::sim::{SimConfig, SimWorld};
    use crate::ssr::SsrOptions;
    use rand::prelude::*;
    use rand_distr::StandardNormal;

    /// Constellation de plus de 39 satellites (BeiDou) : l'orbite+horloge ne tient plus dans une
    /// trame RTCM. Avant, un seul message de plus de 1 023 octets sortait, et `encode_frame`
    /// paniquait dans le diffuseur SSR. Désormais plusieurs messages, tous encodables, chaque
    /// satellite une fois, drapeau « d'autres suivent » sur tous sauf le dernier.
    #[test]
    fn constellation_nombreuse_decoupee_en_trames() {
        use gnss_codec::frame::{encode_frame, MAX_PAYLOAD};
        use gnss_codec::ssr::{decode_ssr, encode_ssr_igs, PhaseBias};
        let cfg = CombineConfig::default();
        let t = Epoch::from_gps(2442, 302_400.0);
        let oc: Vec<(OrbitCorr, ClockCorr)> = (1..=62u8)
            .map(|prn| {
                (
                    OrbitCorr {
                        prn,
                        iod: prn as u32,
                        iod_extra: None,
                        radial: 0.1,
                        along: -0.2,
                        cross: 0.3,
                        dot_radial: 0.0,
                        dot_along: 0.0,
                        dot_cross: 0.0,
                    },
                    ClockCorr {
                        prn,
                        c0: 0.5,
                        c1: 0.0,
                        c2: 0.0,
                    },
                )
            })
            .collect();
        let h = header(SsrKind::OrbitClock, Some(Constellation::Beidou), t, &cfg, 1);
        let whole = SsrMessage {
            header: h.clone(),
            body: SsrBody::OrbitClock(oc.clone()),
        };
        assert!(
            encode_ssr_igs(&whole).unwrap().len() > MAX_PAYLOAD,
            "le message unique dépasse la trame : c'est le cas à corriger"
        );
        let mut msgs = Vec::new();
        push_split(&mut msgs, &h, &oc, &SsrBody::OrbitClock);
        assert!(msgs.len() >= 2);
        let mut seen = Vec::new();
        for (i, m) in msgs.iter().enumerate() {
            assert_eq!(m.header.multiple_message, i + 1 < msgs.len());
            let p = encode_ssr_igs(m).unwrap();
            assert!(p.len() <= MAX_PAYLOAD);
            let _ = encode_frame(&p);
            let SsrBody::OrbitClock(v) = decode_ssr(&p).unwrap().body else {
                panic!("orbite+horloge attendue");
            };
            seen.extend(v.iter().map(|(o, _)| o.prn));
        }
        assert_eq!(seen, (1..=62u8).collect::<Vec<_>>());
        // Biais de phase : 32 satellites à 8 signaux (284 bits chacun) dépassent aussi la trame.
        let pb: Vec<PhaseBiasEntry> = (1..=32u8)
            .map(|prn| PhaseBiasEntry {
                prn,
                yaw_deg: 0.0,
                yaw_rate_deg_s: 0.0,
                biases: (0..8u8)
                    .map(|i| PhaseBias {
                        indicator: i,
                        signal: None,
                        integer_indicator: true,
                        wl_integer_indicator: 2,
                        discontinuity_counter: 0,
                        bias: 0.01,
                    })
                    .collect(),
            })
            .collect();
        let h = header(SsrKind::PhaseBias, Some(Constellation::Gps), t, &cfg, 1);
        let mut msgs = Vec::new();
        push_split(&mut msgs, &h, &pb, &SsrBody::PhaseBias);
        assert!(msgs.len() >= 2);
        let n: usize = msgs.iter().map(|m| m.body.n_satellites()).sum();
        assert_eq!(n, 32);
        assert!(msgs
            .iter()
            .all(|m| encode_ssr_igs(m).unwrap().len() <= MAX_PAYLOAD));
        // Petit message : inchangé, sans drapeau.
        let mut one = Vec::new();
        push_split(&mut one, &h, &pb[..3], &SsrBody::PhaseBias);
        assert_eq!((one.len(), one[0].header.multiple_message), (1, false));
        // Aucun élément : aucun message (comme avant pour une constellation absente).
        let mut none = Vec::new();
        push_split(&mut none, &h, &pb[..0], &SsrBody::PhaseBias);
        assert!(none.is_empty());
    }

    #[test]
    fn corrections_inverses() {
        let w = SimWorld::new(SimConfig {
            duration_s: 60.0,
            ..Default::default()
        });
        let t = w.cfg.start + 30.0;
        let sat = Sat::new(Sys::Gps, 3);
        let brdc = w.nav.select(sat, t).unwrap().state(t);
        let truth = w.ssr.precise_state(&w.nav, sat, t).unwrap();
        let (d, dc) = corrections_from_state(&brdc, &truth);
        // Ré-application par le magasin : on retrouve l'état vrai.
        let mut store = SsrStore::new(SsrOptions::default());
        let e = store.sats.entry(sat).or_default();
        let stamp = Timed {
            value: (),
            t0: t,
            epoch: t,
            update_interval_s: 1.0,
            iod_ssr: 0,
            received: t,
            source: (0, 0),
            contradicted: false,
        };
        e.orbit = Some(stamp.with(OrbitCorr {
            prn: 3,
            iod: brdc.iode,
            iod_extra: None,
            radial: d[0],
            along: d[1],
            cross: d[2],
            dot_radial: 0.0,
            dot_along: 0.0,
            dot_cross: 0.0,
        }));
        e.clock = Some(stamp.with(ClockCorr {
            prn: 3,
            c0: dc,
            c1: 0.0,
            c2: 0.0,
        }));
        let back = store.precise_state(&w.nav, sat, t).unwrap();
        assert!(models::norm(&models::sub(&back.pos, &truth.pos)) < 1e-6);
        assert!((back.clk - truth.clk).abs() < 1e-15);
    }

    /// Un observateur (poids 0) est comparé au combiné sans le modifier, même seul pour un
    /// satellite, et même très décalé.
    #[test]
    fn observateur_compare_sans_meler() {
        let w = SimWorld::new(SimConfig {
            duration_s: 60.0,
            ..Default::default()
        });
        let t = w.cfg.start + 30.0;
        let mk = |clk_off_m: f64, skip: Option<Sat>| {
            let mut store = SsrStore::new(SsrOptions::default());
            for sat in w.nav.sats() {
                if Some(sat) == skip {
                    continue;
                }
                let brdc = w.nav.select(sat, t).unwrap().state(t);
                let mut truth = w.ssr.precise_state(&w.nav, sat, t).unwrap();
                truth.clk += clk_off_m / C;
                truth.pos[0] += clk_off_m;
                let (d, dc) = corrections_from_state(&brdc, &truth);
                let e = store.sats.entry(sat).or_default();
                let stamp = Timed {
                    value: (),
                    t0: t,
                    epoch: t,
                    update_interval_s: 5.0,
                    iod_ssr: 1,
                    received: t,
                    source: (0, 0),
                    contradicted: false,
                };
                e.orbit = Some(stamp.with(OrbitCorr {
                    prn: sat.prn,
                    iod: brdc.iode,
                    iod_extra: None,
                    radial: d[0],
                    along: d[1],
                    cross: d[2],
                    dot_radial: 0.0,
                    dot_along: 0.0,
                    dot_cross: 0.0,
                }));
                e.clock = Some(stamp.with(ClockCorr {
                    prn: sat.prn,
                    c0: dc,
                    c1: 0.0,
                    c2: 0.0,
                }));
            }
            store
        };
        let only_obs = Sat::new(Sys::Gps, 5);
        let a = mk(0.0, Some(only_obs));
        let obs = mk(3.0, None);
        let cfg = CombineConfig::default();
        let alone = combine(
            t,
            &w.nav,
            &[ProviderInput {
                name: "A".into(),
                store: &a,
                weight: 1.0,
            }],
            &cfg,
        );
        let with = combine(
            t,
            &w.nav,
            &[
                ProviderInput {
                    name: "A".into(),
                    store: &a,
                    weight: 1.0,
                },
                ProviderInput {
                    name: "OBS".into(),
                    store: &obs,
                    weight: 0.0,
                },
            ],
            &cfg,
        );
        // Mêmes satellites (celui que seul l'observateur porte n'est pas publié), mêmes valeurs.
        assert_eq!(alone.sats.len(), with.sats.len());
        assert!(!with.sats.iter().any(|x| x.sat == only_obs));
        for (x, y) in alone.sats.iter().zip(&with.sats) {
            assert_eq!(x.sat, y.sat);
            assert!(models::norm(&models::sub(&x.pos, &y.pos)) < 1e-9);
            assert!((x.clk - y.clk).abs() < 1e-18);
            assert_eq!(y.n_providers, 1);
        }
        // L'observateur est comparé : jamais « utilisé », écarts mesurés.
        let o = &with.providers[1];
        assert_eq!(o.n_used, 0);
        // Observateur jamais mêlé, mais comparé : ses RMS valent (relevé quotidien, audit du 8/11).
        assert!(o.n_compared > 0);
        assert!(o.rms[0] > 1.0, "{:?}", o.rms);
    }

    /// Trois fournisseurs bruités avec des datums d'horloge différents et une valeur aberrante :
    /// le combiné retrouve la vérité, le datum est aligné, l'aberrante est rejetée.
    #[test]
    fn combinaison_robuste() {
        let w = SimWorld::new(SimConfig {
            duration_s: 60.0,
            ..Default::default()
        });
        let t = w.cfg.start + 30.0;
        let mut rng = StdRng::seed_from_u64(9);
        let datums = [0.5, -0.3, 0.1];
        let mut stores: Vec<SsrStore> = Vec::new();
        for (pi, datum) in datums.iter().enumerate() {
            let mut store = SsrStore::new(SsrOptions::default());
            for sat in w.nav.sats() {
                let brdc = w.nav.select(sat, t).unwrap().state(t);
                let mut truth = w.ssr.precise_state(&w.nav, sat, t).unwrap();
                // Bruit : 2 cm par composante, 1 cm d'horloge, datum commun.
                for k in 0..3 {
                    truth.pos[k] += 0.02 * rng.sample::<f64, _>(StandardNormal);
                }
                truth.clk += (0.01 * rng.sample::<f64, _>(StandardNormal) + datum) / C;
                if pi == 1 && sat == Sat::new(Sys::Gps, 7) {
                    truth.clk += 1.0 / C; // aberrante
                }
                let (d, dc) = corrections_from_state(&brdc, &truth);
                let e = store.sats.entry(sat).or_default();
                let stamp = Timed {
                    value: (),
                    t0: t,
                    epoch: t,
                    update_interval_s: 5.0,
                    iod_ssr: 1,
                    received: t,
                    source: (0, 0),
                    contradicted: false,
                };
                e.orbit = Some(stamp.with(OrbitCorr {
                    prn: sat.prn,
                    iod: brdc.iode,
                    iod_extra: None,
                    radial: d[0],
                    along: d[1],
                    cross: d[2],
                    dot_radial: 0.0,
                    dot_along: 0.0,
                    dot_cross: 0.0,
                }));
                e.clock = Some(stamp.with(ClockCorr {
                    prn: sat.prn,
                    c0: dc,
                    c1: 0.0,
                    c2: 0.0,
                }));
            }
            stores.push(store);
        }
        let inputs: Vec<ProviderInput> = stores
            .iter()
            .enumerate()
            .map(|(i, s)| ProviderInput {
                name: format!("P{i}"),
                store: s,
                weight: 1.0,
            })
            .collect();
        let cfg = CombineConfig::default();
        let res = combine(t, &w.nav, &inputs, &cfg);
        assert_eq!(res.sats.len(), w.nav.sats().len());
        // Datums : la moyenne des décalages est 0, donc décalage estimé = datum − moyenne.
        let mean_datum = datums.iter().sum::<f64>() / 3.0;
        for (pi, p) in res.providers.iter().enumerate() {
            let off = p
                .clock_offset_m
                .iter()
                .find(|(s, _)| *s == Sys::Gps)
                .unwrap()
                .1;
            assert!(
                (off - (datums[pi] - mean_datum)).abs() < 0.01,
                "datum {pi} : {off}"
            );
        }
        assert!(res.providers[1].n_rejected >= 1, "{:?}", res.providers[1]);
        assert!(res.providers[0].n_rejected == 0 && res.providers[2].n_rejected == 0);
        // Précision du combiné (orbite) : bruit 2 cm / √3 ≈ 1,2 cm par composante.
        let mut sum = 0.0;
        for s in &res.sats {
            let truth = w.ssr.precise_state(&w.nav, s.sat, t).unwrap();
            sum += models::norm(&models::sub(&s.pos, &truth.pos)).powi(2);
        }
        let rms = (sum / res.sats.len() as f64).sqrt();
        assert!(rms < 0.03, "rms orbite {rms}");
        // Horloges combinées : à une constante près (datum moyen) de la vérité.
        let g7 = res
            .sats
            .iter()
            .find(|s| s.sat == Sat::new(Sys::Gps, 7))
            .unwrap();
        let truth7 = w.ssr.precise_state(&w.nav, g7.sat, t).unwrap();
        assert!(
            ((g7.clk - truth7.clk) * C - mean_datum).abs() < 0.03,
            "{}",
            (g7.clk - truth7.clk) * C
        );
        assert_eq!(g7.n_providers, 2);
        // Ré-expression en messages IGS et relecture : le magasin combiné rend les mêmes états.
        let store = res.to_store(&w.nav, &cfg);
        let back = store.precise_state(&w.nav, g7.sat, t).unwrap();
        assert!(models::norm(&models::sub(&back.pos, &g7.pos)) < 1e-6);
        let msgs = to_messages(&res, &w.nav, &HashMap::new(), &[], &cfg, 3);
        assert_eq!(msgs.len(), 2); // GPS et Galileo
        let bytes = gnss_codec::ssr::encode_ssr_igs(&msgs[0]).unwrap();
        let dec = gnss_codec::ssr::decode_ssr(&bytes).unwrap();
        assert_eq!(dec.body.n_satellites(), msgs[0].body.n_satellites());
    }
}

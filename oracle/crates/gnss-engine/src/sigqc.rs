//! Contrôle qualité par signal d'une base de référence, sur une fenêtre d'observations :
//! multitrajet de code (combinaison code moins phase, par bande), sauts de cycle (indicateurs de
//! verrouillage et sauts de la combinaison géométrie libre), complétude (observations vues sur
//! observations attendues). Les seuils sont ceux des lignes directrices IGS pour une station
//! permanente : multitrajet sous 0,30 m, moins d'un saut pour 1 000 observations, complétude
//! au-dessus de 95 %.

use crate::obs::EpochObs;
use crate::sat::{frequency, Sat};
use crate::time::Epoch;
use serde::Serialize;
use std::collections::{BTreeMap, HashMap};

/// Seuils IGS.
pub const MP_MAX_M: f64 = 0.30;
pub const SLIPS_PER_1000_MAX: f64 = 1.0;
pub const COMPLETENESS_MIN: f64 = 0.95;
/// Masque d'élévation de la complétude (°) : au-dessus, un satellite est attendu à chaque époque.
pub const COMPLETENESS_MASK_DEG: f64 = 10.0;
/// Saut de la combinaison géométrie libre (m, entre deux époques consécutives) compté comme saut
/// de cycle : au-delà de la dérive ionosphérique plausible à 1 Hz, en deçà d'un demi-cycle.
const GF_JUMP_M: f64 = 0.08;
/// Points au moins par segment pour un écart type de multitrajet.
const MIN_SEGMENT: usize = 5;

const C: f64 = 299_792_458.0;

#[derive(Default)]
struct BandSeries {
    /// (temps, code m, phase m, verrouillage ms)
    pts: Vec<(f64, f64, f64, Option<u64>)>,
}

/// Accumulateur d'une fenêtre.
#[derive(Default)]
pub struct SignalQc {
    series: HashMap<(Sat, u8), BandSeries>,
    /// Bande de référence par satellite pour la combinaison (la première bande vue).
    slips_flagged: u64,
    phases: u64,
    epochs: Vec<f64>,
    obs_by_sat: HashMap<Sat, u32>,
    /// Dernier instant compté par satellite : une époque rendue en deux parties au même instant
    /// (stations séparées, « more » à zéro trop tôt) ne compte qu'une fois (audit du 8/11).
    last_seen: HashMap<Sat, f64>,
    /// Canal GLONASS par satellite : fréquences FDMA des combinaisons (sans lui, multitrajet
    /// GLONASS en NaN).
    channels: HashMap<Sat, i8>,
}

/// Résultat d'une fenêtre.
#[derive(Debug, Clone, Serialize, Default, PartialEq)]
pub struct SigQcWindow {
    /// Multitrajet RMS (m) par système et bande, p. ex. « G1 », « G2 », « E5 ».
    pub mp_rms_m: BTreeMap<String, f64>,
    /// Multitrajet RMS (m) par système (toutes bandes).
    pub mp_rms_sys_m: BTreeMap<String, f64>,
    /// Sauts de cycle pour 1 000 observations de phase (indicateurs + sauts géométrie libre).
    pub slips_per_1000: Option<f64>,
    pub slips: u64,
    pub phases: u64,
    /// Complétude : observations vues / attendues (satellites au-dessus du masque, à chaque
    /// époque de la fenêtre).
    pub completeness: Option<f64>,
    pub epochs: u32,
    pub observed: u32,
    pub expected: u32,
    /// Verdict selon les seuils IGS, quand les trois mesures existent.
    pub igs_ok: Option<bool>,
}

impl SignalQc {
    pub fn new() -> Self {
        Self::default()
    }

    /// Une époque d'observations.
    pub fn push(&mut self, e: &EpochObs) {
        let t = e.t.diff(Epoch::new(0, 0.0));
        if self.epochs.last().is_none_or(|l| (l - t).abs() > 1e-3) {
            self.epochs.push(t);
        }
        for so in &e.sats {
            if let Some(k) = so.glo_channel {
                self.channels.insert(so.sat, k);
            }
            // Déjà compté à cet instant (seconde partie d'une même époque).
            let mut counted = self
                .last_seen
                .get(&so.sat)
                .is_some_and(|l| (l - t).abs() <= 1e-3);
            for sig in &so.signals {
                let (Some(code), Some(phase)) = (sig.code, sig.phase) else {
                    continue;
                };
                if !counted {
                    *self.obs_by_sat.entry(so.sat).or_default() += 1;
                    self.last_seen.insert(so.sat, t);
                    counted = true;
                }
                self.phases += 1;
                if sig.slip {
                    self.slips_flagged += 1;
                }
                let Some(f) = frequency(so.sat.sys, sig.sig.band, so.glo_channel) else {
                    continue;
                };
                let lambda = C / f;
                let s = self.series.entry((so.sat, sig.sig.band)).or_default();
                // Un signal par bande suffit (le premier attribut vu) : les combinaisons se font
                // entre bandes, pas entre codes d'une même bande.
                if s.pts.last().is_some_and(|p| p.0 == t) {
                    continue;
                }
                s.pts.push((t, code, phase * lambda, sig.lock_ms));
            }
        }
    }

    /// Clôt la fenêtre. `elevation` donne l'élévation (°) des satellites connus, pour la
    /// complétude ; sans elle, la complétude n'est pas calculée.
    pub fn close(&mut self, elevation: &dyn Fn(Sat) -> Option<f64>) -> SigQcWindow {
        let mut w = SigQcWindow {
            epochs: self.epochs.len() as u32,
            phases: self.phases,
            ..Default::default()
        };
        // Sauts : indicateurs de verrouillage, plus les sauts géométrie libre.
        let mut slips = self.slips_flagged;
        let mut mp_acc: HashMap<String, (f64, usize)> = HashMap::new();
        let mut sats: Vec<Sat> = self
            .series
            .keys()
            .map(|(s, _)| *s)
            .collect::<std::collections::BTreeSet<_>>()
            .into_iter()
            .collect();
        sats.sort();
        for sat in sats {
            let mut bands: Vec<u8> = self
                .series
                .keys()
                .filter(|(s, _)| *s == sat)
                .map(|(_, b)| *b)
                .collect();
            let chan = self.channels.get(&sat).copied();
            // Bandes à fréquence connue seulement (GLONASS FDMA : selon le canal).
            bands.retain(|b| frequency(sat.sys, *b, chan).is_some());
            bands.sort();
            if bands.len() < 2 {
                continue;
            }
            let fr = |b: u8| frequency(sat.sys, b, chan).unwrap_or(1.0);
            // Référence : l'autre bande la plus éloignée en fréquence de la bande étudiée.
            for &b in &bands {
                let r = bands
                    .iter()
                    .copied()
                    .filter(|x| *x != b)
                    .max_by(|x, y| {
                        (fr(*x) - fr(b))
                            .abs()
                            .partial_cmp(&(fr(*y) - fr(b)).abs())
                            .unwrap()
                    })
                    .unwrap();
                let sb = &self.series[&(sat, b)];
                let sr = &self.series[&(sat, r)];
                let alpha = (fr(b) / fr(r)).powi(2);
                if (alpha - 1.0).abs() < 1e-6 {
                    continue;
                }
                let k1 = (alpha + 1.0) / (alpha - 1.0);
                let k2 = 2.0 / (alpha - 1.0);
                // Points communs aux deux bandes, par temps.
                let by_t: HashMap<i64, (f64, f64, Option<u64>)> = sr
                    .pts
                    .iter()
                    .map(|p| ((p.0 * 1000.0).round() as i64, (p.1, p.2, p.3)))
                    .collect();
                let mut segment: Vec<f64> = Vec::new();
                let mut prev: Option<(f64, Option<u64>, Option<u64>)> = None; // (gf, lock_b, lock_r)
                let mut flush = |seg: &mut Vec<f64>| {
                    if seg.len() >= MIN_SEGMENT {
                        let mean = seg.iter().sum::<f64>() / seg.len() as f64;
                        let ss: f64 = seg.iter().map(|v| (v - mean).powi(2)).sum();
                        let key = format!("{}{}", crate::sat::sys_letter(sat.sys), b);
                        let e = mp_acc.entry(key).or_default();
                        e.0 += ss;
                        e.1 += seg.len();
                    }
                    seg.clear();
                };
                for p in &sb.pts {
                    let Some((_, phase_r, lock_r)) = by_t.get(&((p.0 * 1000.0).round() as i64))
                    else {
                        continue;
                    };
                    let gf = p.2 - phase_r;
                    let mut slip = false;
                    if let Some((gf0, lb0, lr0)) = prev {
                        if (gf - gf0).abs() > GF_JUMP_M {
                            slip = true;
                        }
                        // Verrouillage remis à zéro ou raccourci : saut.
                        if let (Some(a), Some(a0)) = (p.3, lb0) {
                            if a < a0 {
                                slip = true;
                            }
                        }
                        if let (Some(a), Some(a0)) = (*lock_r, lr0) {
                            if a < a0 {
                                slip = true;
                            }
                        }
                    }
                    if slip {
                        // Compté une fois par paire de bandes et par saut (la bande de
                        // référence verra le même saut : on ne compte que depuis la bande basse).
                        if b < r {
                            slips += 1;
                        }
                        flush(&mut segment);
                    }
                    let mp = p.1 - k1 * p.2 + k2 * phase_r;
                    segment.push(mp);
                    prev = Some((gf, p.3, *lock_r));
                }
                flush(&mut segment);
            }
        }
        // Les sauts géométrie libre ont pu compter deux fois le même saut (indicateur et GF) :
        // on garde le maximum des deux comptes plutôt que la somme.
        w.slips = slips.max(self.slips_flagged);
        if self.phases > 0 {
            w.slips_per_1000 = Some(w.slips as f64 * 1000.0 / self.phases as f64);
        }
        let mut by_sys: HashMap<String, (f64, usize)> = HashMap::new();
        for (k, (ss, n)) in &mp_acc {
            w.mp_rms_m.insert(
                k.clone(),
                ((ss / *n as f64).sqrt() * 1000.0).round() / 1000.0,
            );
            let e = by_sys.entry(k[..1].to_string()).or_default();
            e.0 += ss;
            e.1 += n;
        }
        for (k, (ss, n)) in by_sys {
            w.mp_rms_sys_m
                .insert(k, ((ss / n as f64).sqrt() * 1000.0).round() / 1000.0);
        }
        // Complétude : satellites au-dessus du masque, attendus à chaque époque.
        let n_epochs = self.epochs.len() as u32;
        if n_epochs > 0 {
            let mut expected = 0u32;
            let mut observed = 0u32;
            for (sat, n) in &self.obs_by_sat {
                if let Some(el) = elevation(*sat) {
                    if el >= COMPLETENESS_MASK_DEG {
                        expected += n_epochs;
                        observed += (*n).min(n_epochs);
                    }
                }
            }
            if expected > 0 {
                w.expected = expected;
                w.observed = observed;
                w.completeness =
                    Some(((observed as f64 / expected as f64) * 10_000.0).round() / 10_000.0);
            }
        }
        let worst_mp = w
            .mp_rms_sys_m
            .values()
            .cloned()
            .fold(None, |m: Option<f64>, v| Some(m.map_or(v, |m| m.max(v))));
        w.igs_ok = match (worst_mp, w.slips_per_1000, w.completeness) {
            (Some(mp), Some(sl), Some(c)) => {
                Some(mp < MP_MAX_M && sl < SLIPS_PER_1000_MAX && c > COMPLETENESS_MIN)
            }
            _ => None,
        };
        *self = SignalQc::default();
        w
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::obs::{ObsSignal, SatObs};
    use crate::sat::{Signal, Sys};

    /// Audit du 8/11 : une époque rendue en deux parties au même instant ne compte qu'une fois,
    /// et le multitrajet GLONASS (FDMA, canal connu) est un nombre, pas NaN.
    #[test]
    fn epoque_coupee_et_glonass() {
        let sig = |band: u8, f: f64, range: f64| ObsSignal {
            sig: Signal::new(band, 'C'),
            code: Some(range + 0.3 * (range * 1e-3).sin()),
            phase: Some(range * f / C + 1000.0 * band as f64),
            doppler: None,
            cnr: Some(45.0),
            lock_ms: Some(60_000),
            slip: false,
            half_cycle: false,
        };
        let r = Sat::new(Sys::Glonass, 7);
        let g = Sat::new(Sys::Gps, 3);
        let (f1, f2) = (
            frequency(Sys::Glonass, 1, Some(-4)).unwrap(),
            frequency(Sys::Glonass, 2, Some(-4)).unwrap(),
        );
        let (g1, g2) = (
            frequency(Sys::Gps, 1, None).unwrap(),
            frequency(Sys::Gps, 2, None).unwrap(),
        );
        let mut whole = SignalQc::new();
        let mut split = SignalQc::new();
        for k in 0..120 {
            let t = Epoch::new(1_000_000 + k, 0.0);
            let rr = 20_000_000.0 + 400.0 * k as f64;
            let rs = SatObs {
                sat: r,
                glo_channel: Some(-4),
                signals: vec![sig(1, f1, rr), sig(2, f2, rr)],
            };
            let gs = SatObs {
                sat: g,
                glo_channel: None,
                signals: vec![sig(1, g1, rr + 1e5), sig(2, g2, rr + 1e5)],
            };
            whole.push(&EpochObs {
                t,
                station_id: 1,
                sats: vec![rs.clone(), gs.clone()],
            });
            split.push(&EpochObs {
                t,
                station_id: 1,
                sats: vec![rs],
            });
            split.push(&EpochObs {
                t,
                station_id: 1,
                sats: vec![gs],
            });
        }
        let ww = whole.close(&|_| Some(45.0));
        let ws = split.close(&|_| Some(45.0));
        assert_eq!(ws.epochs, ww.epochs);
        assert_eq!(ws.epochs, 120);
        assert_eq!((ws.observed, ws.expected), (ww.observed, ww.expected));
        let mp = ww
            .mp_rms_sys_m
            .get("R")
            .copied()
            .expect("multitrajet GLONASS");
        assert!(mp.is_finite(), "{mp}");
    }

    fn epoch(t: f64, sats: &[(Sat, f64, bool)], noise: f64) -> EpochObs {
        // Distance qui varie lentement ; code bruité, phase propre, deux bandes.
        let mut e = EpochObs {
            t: Epoch::new(t as i64, t.fract()),
            station_id: 1,
            sats: vec![],
        };
        for (k, (sat, range0, slip)) in sats.iter().enumerate() {
            let range = range0 + 300.0 * t + (k as f64) * 10.0;
            let mut signals = vec![];
            for (band, attr) in [(1u8, 'C'), (2u8, 'W')] {
                let f = frequency(sat.sys, band, None).unwrap();
                let lambda = C / f;
                // bruit pseudo-aléatoire déterministe
                let n = ((t * 7.3 + band as f64 * 1.7 + k as f64).sin() * noise).abs()
                    * if ((t as i64 + k as i64) % 2) == 0 {
                        1.0
                    } else {
                        -1.0
                    };
                let after = t - 1_000_000.0 >= 30.0;
                let slip_cycles = if *slip && after { 3.0 } else { 0.0 };
                signals.push(ObsSignal {
                    sig: Signal::new(band, attr),
                    code: Some(range + n),
                    phase: Some(range / lambda + 1000.0 * band as f64 + slip_cycles),
                    doppler: None,
                    cnr: Some(45.0),
                    lock_ms: Some(if *slip && after { 1000 } else { 60_000 }),
                    slip: false,
                    half_cycle: false,
                });
            }
            e.sats.push(SatObs {
                sat: *sat,
                glo_channel: None,
                signals,
            });
        }
        e
    }

    #[test]
    fn multitrajet_sauts_et_completude() {
        let g1 = Sat::new(Sys::Gps, 1);
        let g2 = Sat::new(Sys::Gps, 2);
        let mut q = SignalQc::new();
        for i in 0..60 {
            let t = 1_000_000.0 + i as f64;
            // g2 n'est vu qu'une époque sur deux : complétude 75 % pour les deux.
            let sats: Vec<(Sat, f64, bool)> = if i % 2 == 0 {
                vec![(g1, 2.0e7, false), (g2, 2.1e7, true)]
            } else {
                vec![(g1, 2.0e7, false)]
            };
            q.push(&epoch(t, &sats, 0.2));
        }
        let w = q.close(&|s| if s == g1 || s == g2 { Some(45.0) } else { None });
        assert_eq!(w.epochs, 60);
        let mp1 = w.mp_rms_m["G1"];
        assert!(mp1 > 0.05 && mp1 < 0.6, "MP1 {mp1}");
        assert!(w.mp_rms_sys_m.contains_key("G"));
        // Un saut de 3 cycles sur g2 à t = 30 (indicateur de verrouillage et géométrie libre).
        assert_eq!(w.slips, 1, "{w:?}");
        assert_eq!(w.completeness, Some(0.75));
        assert_eq!((w.observed, w.expected), (90, 120));
        assert_eq!(w.igs_ok, Some(false)); // complétude insuffisante
                                           // Sans élévation : pas de complétude ni de verdict.
        let mut q = SignalQc::new();
        q.push(&epoch(1.0, &[(g1, 2.0e7, false)], 0.0));
        let w = q.close(&|_| None);
        assert_eq!(w.completeness, None);
        assert_eq!(w.igs_ok, None);
    }
}

//! Observations GNSS (pseudodistance, phase, Doppler, C/N0, verrouillage) par satellite et par
//! signal, et leur assemblage depuis les messages MSM4–MSM7 décodés par rtcm-rs.
//!
//! Conventions : pseudodistance en mètres, phase en cycles de même signe que la distance
//! (RINEX 3), Doppler en Hz (positif quand la distance diminue), temps de verrouillage en ms.
//! MSM : P = (ms entières + ms modulo 1 + fin) · c/1000 ; L (m) = (ms + fin phase) · c/1000,
//! en cycles L·f/c ; Doppler = −(taux grossier + fin) · f/c.

use crate::sat::{frequency, Sat, Signal, Sys, C};
use crate::time::Epoch;
use serde::{Deserialize, Serialize};
use std::collections::HashMap;

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct ObsSignal {
    pub sig: Signal,
    /// Pseudodistance (m).
    pub code: Option<f64>,
    /// Phase (cycles).
    pub phase: Option<f64>,
    /// Doppler (Hz).
    pub doppler: Option<f64>,
    /// C/N0 (dB-Hz).
    pub cnr: Option<f64>,
    /// Temps de verrouillage (ms) : `None` si inconnu.
    pub lock_ms: Option<u64>,
    /// Indicateur de perte de verrouillage (RINEX LLI bit 0) ou verrouillage remis à zéro.
    pub slip: bool,
    pub half_cycle: bool,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct SatObs {
    pub sat: Sat,
    /// Canal de fréquence GLONASS (k), si connu.
    pub glo_channel: Option<i8>,
    pub signals: Vec<ObsSignal>,
}

impl SatObs {
    pub fn signal(&self, sig: Signal) -> Option<&ObsSignal> {
        self.signals.iter().find(|s| s.sig == sig)
    }

    /// Fréquence (Hz) d'une bande pour ce satellite.
    pub fn frequency(&self, band: u8) -> Option<f64> {
        frequency(self.sat.sys, band, self.glo_channel)
    }
}

/// Toutes les observations d'une époque (temps récepteur).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct EpochObs {
    pub t: Epoch,
    pub station_id: u16,
    pub sats: Vec<SatObs>,
}

impl EpochObs {
    pub fn sat(&self, sat: Sat) -> Option<&SatObs> {
        self.sats.iter().find(|s| s.sat == sat)
    }
}

/// Temps de verrouillage (ms) de l'indicateur MSM4/5 sur 4 bits (DF402).
pub fn lock_ms_4bit(i: u8) -> u64 {
    if i == 0 {
        0
    } else {
        32u64 << (i.min(15) - 1)
    }
}

/// Temps de verrouillage (ms) de l'indicateur MSM6/7 sur 10 bits (DF407).
pub fn lock_ms_10bit(n: u16) -> u64 {
    let n = n as u64;
    if n < 64 {
        n
    } else {
        let k = n / 32 - 1;
        let k = k.min(21);
        (1u64 << k) * (n - 32 * (n / 32 - 1))
    }
}

/// Époque MSM (ms) → temps GPS, selon la constellation : GPS/Galileo/QZSS/SBAS en ms de la
/// semaine GPS (ou GST, identique) ; BeiDou en ms de la semaine BDT (+14 s) ; GLONASS en jour
/// de la semaine + ms du jour, heure de Moscou (UTC+3).
pub fn msm_epoch(sys: Sys, raw: u32, glo_dow: Option<u8>, near: Epoch) -> Epoch {
    match sys {
        Sys::Glonass => {
            let tod = (raw % 86_400_000) as f64 / 1e3;
            let e = Epoch::from_glonass_tod(tod, near);
            let _ = glo_dow;
            e
        }
        Sys::Beidou => {
            let tow = raw as f64 / 1e3 + crate::time::BDT_GPS_OFFSET_S as f64;
            near_tow(tow, near)
        }
        _ => near_tow(raw as f64 / 1e3, near),
    }
}

fn near_tow(tow: f64, near: Epoch) -> Epoch {
    let (week, _) = near.to_gps();
    let e = Epoch::from_gps(week, tow);
    let d = e.diff(near);
    let w = crate::time::WEEK_S as f64;
    if d > w / 2.0 {
        Epoch::from_gps(week - 1, tow)
    } else if d < -w / 2.0 {
        Epoch::from_gps(week + 1, tow)
    } else {
        e
    }
}

/// Un message MSM converti : époque, drapeau « d'autres messages suivent », observations.
#[derive(Debug, Clone)]
pub struct MsmBlock {
    pub t: Epoch,
    pub station_id: u16,
    pub more: bool,
    pub sats: Vec<SatObs>,
}

/// Accès uniforme aux champs d'un signal MSM (MSM4/5 : résolution standard, verrouillage sur
/// 4 bits ; MSM6/7 : résolution étendue, verrouillage sur 10 bits).
trait SigFields {
    fn fine_pr_ms(&self) -> Option<f64>;
    fn fine_ph_ms(&self) -> Option<f64>;
    fn lock_ms(&self) -> u64;
    fn cnr(&self) -> Option<f64>;
    fn half_cycle(&self) -> bool;
    fn fine_rate(&self) -> Option<f64>;
    fn sat_id(&self) -> u8;
    fn sig(&self) -> Signal;
}

/// Accès uniforme aux champs d'un satellite MSM.
trait SatFields {
    fn sat_id(&self) -> u8;
    fn rough_ms(&self) -> Option<f64>;
    fn rough_rate(&self) -> Option<f64>;
    fn channel(&self) -> Option<i8>;
}

macro_rules! impl_sig_fields {
    ($t:ty, $pr:ident, $ph:ident, $lock:ident, $lockfn:ident, $cnr:ident, $cnr_conv:expr, $rate:expr) => {
        impl SigFields for $t {
            fn fine_pr_ms(&self) -> Option<f64> {
                self.$pr
            }
            fn fine_ph_ms(&self) -> Option<f64> {
                self.$ph
            }
            fn lock_ms(&self) -> u64 {
                $lockfn(self.$lock)
            }
            fn cnr(&self) -> Option<f64> {
                self.$cnr.map($cnr_conv)
            }
            fn half_cycle(&self) -> bool {
                self.half_cycle_ambiguity_ind != 0
            }
            fn fine_rate(&self) -> Option<f64> {
                #[allow(clippy::redundant_closure_call)]
                ($rate)(self)
            }
            fn sat_id(&self) -> u8 {
                self.satellite_id
            }
            fn sig(&self) -> Signal {
                Signal::new(self.signal_id.band(), self.signal_id.attribute())
            }
        }
    };
}
macro_rules! sig4 {
    ($($t:ty),*) => { $(impl_sig_fields!($t, gnss_signal_fine_pseudorange_ms, gnss_signal_fine_phaserange_ms,
        gnss_phaserange_lock_time_ind, lock_ms_4bit, gnss_signal_cnr_dbhz, |c: u8| c as f64, |_s: &Self| None);)* };
}
macro_rules! sig5 {
    ($($t:ty),*) => { $(impl_sig_fields!($t, gnss_signal_fine_pseudorange_ms, gnss_signal_fine_phaserange_ms,
        gnss_phaserange_lock_time_ind, lock_ms_4bit, gnss_signal_cnr_dbhz, |c: u8| c as f64,
        |s: &Self| s.gnss_signal_fine_phaserange_rate_m_s);)* };
}
macro_rules! sig6 {
    ($($t:ty),*) => { $(impl_sig_fields!($t, gnss_signal_fine_pseudorange_ext_ms, gnss_signal_fine_phaserange_ext_ms,
        gnss_phaserange_lock_time_ext_ind, lock_ms_10bit, gnss_signal_cnr_ext_dbhz, |c: f64| c, |_s: &Self| None);)* };
}
macro_rules! sig7 {
    ($($t:ty),*) => { $(impl_sig_fields!($t, gnss_signal_fine_pseudorange_ext_ms, gnss_signal_fine_phaserange_ext_ms,
        gnss_phaserange_lock_time_ext_ind, lock_ms_10bit, gnss_signal_cnr_ext_dbhz, |c: f64| c,
        |s: &Self| s.gnss_signal_fine_phaserange_rate_m_s);)* };
}
use rtcm_rs::msg::*;
sig4!(Msg1074Sig, Msg1084Sig, Msg1094Sig, Msg1104Sig, Msg1114Sig, Msg1124Sig, Msg1134Sig);
sig5!(Msg1075Sig, Msg1085Sig, Msg1095Sig, Msg1105Sig, Msg1115Sig, Msg1125Sig, Msg1135Sig);
sig6!(Msg1076Sig, Msg1086Sig, Msg1096Sig, Msg1106Sig, Msg1116Sig, Msg1126Sig, Msg1136Sig);
sig7!(Msg1077Sig, Msg1087Sig, Msg1097Sig, Msg1107Sig, Msg1117Sig, Msg1127Sig, Msg1137Sig);

impl SatFields for Msm46Sat {
    fn sat_id(&self) -> u8 {
        self.satellite_id
    }
    fn rough_ms(&self) -> Option<f64> {
        self.gnss_satellite_rough_range_integer_ms
            .map(|i| i as f64 + self.gnss_satellite_rough_range_mod1ms_ms)
    }
    fn rough_rate(&self) -> Option<f64> {
        None
    }
    fn channel(&self) -> Option<i8> {
        None
    }
}
impl SatFields for Msm57Sat {
    fn sat_id(&self) -> u8 {
        self.satellite_id
    }
    fn rough_ms(&self) -> Option<f64> {
        self.gnss_satellite_rough_range_integer_ms
            .map(|i| i as f64 + self.gnss_satellite_rough_range_mod1ms_ms)
    }
    fn rough_rate(&self) -> Option<f64> {
        self.gnss_satellite_rough_phaserange_rates_m_s
            .map(|r| r as f64)
    }
    fn channel(&self) -> Option<i8> {
        None
    }
}
impl SatFields for Msm57GloSat {
    fn sat_id(&self) -> u8 {
        self.satellite_id
    }
    fn rough_ms(&self) -> Option<f64> {
        self.gnss_satellite_rough_range_integer_ms
            .map(|i| i as f64 + self.gnss_satellite_rough_range_mod1ms_ms)
    }
    fn rough_rate(&self) -> Option<f64> {
        self.gnss_satellite_rough_phaserange_rates_m_s
            .map(|r| r as f64)
    }
    fn channel(&self) -> Option<i8> {
        self.glonass_satellite_frequency_channel_number
    }
}

/// Convertit les données d'un message MSM en observations.
fn convert<S: SatFields, G: SigFields>(
    sys: Sys,
    t: Epoch,
    station_id: u16,
    more: bool,
    sat_data: &[S],
    sig_data: &[G],
    channels: &HashMap<Sat, i8>,
) -> MsmBlock {
    let mut by_sat: HashMap<u8, SatObs> = HashMap::new();
    let mut rough: HashMap<u8, (f64, Option<f64>)> = HashMap::new();
    for s in sat_data {
        let Some(rr) = s.rough_ms() else {
            continue;
        };
        let sat = msm_sat(sys, s.sat_id());
        let chan = s.channel().or_else(|| {
            if sys == Sys::Glonass {
                channels.get(&sat).copied()
            } else {
                None
            }
        });
        rough.insert(s.sat_id(), (rr, s.rough_rate()));
        by_sat.insert(
            s.sat_id(),
            SatObs {
                sat,
                glo_channel: chan,
                signals: Vec::new(),
            },
        );
    }
    for s in sig_data {
        let Some((rr, rate)) = rough.get(&s.sat_id()).copied() else {
            continue;
        };
        let Some(so) = by_sat.get_mut(&s.sat_id()) else {
            continue;
        };
        let sig = s.sig();
        let f = frequency(sys, sig.band, so.glo_channel);
        let code = s.fine_pr_ms().map(|fine| (rr + fine) * C / 1e3);
        let phase = match (s.fine_ph_ms(), f) {
            (Some(fine), Some(f)) => Some((rr + fine) * C / 1e3 * f / C),
            _ => None,
        };
        let doppler = match (rate, s.fine_rate(), f) {
            (Some(r), Some(fr), Some(f)) => Some(-(r + fr) * f / C),
            _ => None,
        };
        so.signals.push(ObsSignal {
            sig,
            code,
            phase,
            doppler,
            cnr: s.cnr(),
            lock_ms: Some(s.lock_ms()),
            slip: false,
            half_cycle: s.half_cycle(),
        });
    }
    let mut sats: Vec<SatObs> = by_sat
        .into_values()
        .filter(|s| !s.signals.is_empty())
        .collect();
    sats.sort_by_key(|s| s.sat);
    MsmBlock {
        t,
        station_id,
        more,
        sats,
    }
}

macro_rules! msm_convert {
    ($m:expr, $sys:expr, $epoch:expr, $channels:expr) => {{
        let m = $m;
        convert(
            $sys,
            $epoch,
            m.reference_station_id,
            m.msm_multiple_message_flag != 0,
            m.data_segment.satellite_data.as_slice(),
            m.data_segment.signal_data.as_slice(),
            $channels,
        )
    }};
}

/// Numéro de satellite RINEX depuis l'identifiant MSM : SBAS = id + 19 (PRN − 100), sinon id.
pub fn msm_sat(sys: Sys, id: u8) -> Sat {
    match sys {
        Sys::Sbas => Sat::new(sys, id + 19),
        _ => Sat::new(sys, id),
    }
}

/// Convertit un message MSM décodé par rtcm-rs. `near` lève l'ambiguïté de semaine/jour ;
/// `channels` fournit les canaux GLONASS quand le message ne les porte pas (MSM4/6).
pub fn msm_from_rtcm(
    msg: &rtcm_rs::Message,
    near: Epoch,
    channels: &HashMap<Sat, i8>,
) -> Option<MsmBlock> {
    use rtcm_rs::Message as M;
    Some(match msg {
        M::Msg1074(m) => msm_convert!(
            m,
            Sys::Gps,
            msm_epoch(Sys::Gps, m.gps_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1075(m) => msm_convert!(
            m,
            Sys::Gps,
            msm_epoch(Sys::Gps, m.gps_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1076(m) => msm_convert!(
            m,
            Sys::Gps,
            msm_epoch(Sys::Gps, m.gps_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1077(m) => msm_convert!(
            m,
            Sys::Gps,
            msm_epoch(Sys::Gps, m.gps_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1084(m) => msm_convert!(
            m,
            Sys::Glonass,
            msm_epoch(Sys::Glonass, m.glo_epoch_time_ms, m.glo_day_of_week, near),
            channels
        ),
        M::Msg1085(m) => msm_convert!(
            m,
            Sys::Glonass,
            msm_epoch(Sys::Glonass, m.glo_epoch_time_ms, m.glo_day_of_week, near),
            channels
        ),
        M::Msg1086(m) => msm_convert!(
            m,
            Sys::Glonass,
            msm_epoch(Sys::Glonass, m.glo_epoch_time_ms, m.glo_day_of_week, near),
            channels
        ),
        M::Msg1087(m) => msm_convert!(
            m,
            Sys::Glonass,
            msm_epoch(Sys::Glonass, m.glo_epoch_time_ms, m.glo_day_of_week, near),
            channels
        ),
        M::Msg1094(m) => msm_convert!(
            m,
            Sys::Galileo,
            msm_epoch(Sys::Galileo, m.gal_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1095(m) => msm_convert!(
            m,
            Sys::Galileo,
            msm_epoch(Sys::Galileo, m.gal_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1096(m) => msm_convert!(
            m,
            Sys::Galileo,
            msm_epoch(Sys::Galileo, m.gal_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1097(m) => msm_convert!(
            m,
            Sys::Galileo,
            msm_epoch(Sys::Galileo, m.gal_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1104(m) => msm_convert!(
            m,
            Sys::Sbas,
            msm_epoch(Sys::Sbas, m.gps_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1105(m) => msm_convert!(
            m,
            Sys::Sbas,
            msm_epoch(Sys::Sbas, m.gps_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1106(m) => msm_convert!(
            m,
            Sys::Sbas,
            msm_epoch(Sys::Sbas, m.gps_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1107(m) => msm_convert!(
            m,
            Sys::Sbas,
            msm_epoch(Sys::Sbas, m.gps_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1114(m) => msm_convert!(
            m,
            Sys::Qzss,
            msm_epoch(Sys::Qzss, m.qzss_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1115(m) => msm_convert!(
            m,
            Sys::Qzss,
            msm_epoch(Sys::Qzss, m.qzss_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1116(m) => msm_convert!(
            m,
            Sys::Qzss,
            msm_epoch(Sys::Qzss, m.qzss_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1117(m) => msm_convert!(
            m,
            Sys::Qzss,
            msm_epoch(Sys::Qzss, m.qzss_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1124(m) => msm_convert!(
            m,
            Sys::Beidou,
            msm_epoch(Sys::Beidou, m.bds_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1125(m) => msm_convert!(
            m,
            Sys::Beidou,
            msm_epoch(Sys::Beidou, m.bds_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1126(m) => msm_convert!(
            m,
            Sys::Beidou,
            msm_epoch(Sys::Beidou, m.bds_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1127(m) => msm_convert!(
            m,
            Sys::Beidou,
            msm_epoch(Sys::Beidou, m.bds_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1134(m) => msm_convert!(
            m,
            Sys::Navic,
            msm_epoch(Sys::Navic, m.navic_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1135(m) => msm_convert!(
            m,
            Sys::Navic,
            msm_epoch(Sys::Navic, m.navic_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1136(m) => msm_convert!(
            m,
            Sys::Navic,
            msm_epoch(Sys::Navic, m.navic_epoch_time_ms, None, near),
            channels
        ),
        M::Msg1137(m) => msm_convert!(
            m,
            Sys::Navic,
            msm_epoch(Sys::Navic, m.navic_epoch_time_ms, None, near),
            channels
        ),
        _ => return None,
    })
}

/// Assemble les blocs MSM successifs d'une même époque (plusieurs constellations) en une
/// `EpochObs`, rendue quand le dernier message de l'époque arrive (drapeau « d'autres messages
/// suivent » à zéro) ou quand l'époque change.
#[derive(Debug, Default)]
pub struct EpochAssembler {
    /// Époques ouvertes, une par identifiant de station (audit du 8/11 : avec une seule époque
    /// ouverte, des blocs entrelacés A1, B1, A2 coupaient la station A en deux époques au même
    /// instant, la seconde perdue par l'archive et le RINEX). Au plus [`MAX_OPEN`].
    open: Vec<EpochObs>,
    /// Époques closes, dans l'ordre de clôture, en attente d'être rendues.
    ready: std::collections::VecDeque<EpochObs>,
    /// Dernière époque close (instant, identifiant) : un bloc d'un autre identifiant au même
    /// instant compte aussi comme mélange, même si l'autre est déjà close.
    last_closed: Option<(Epoch, u16)>,
    /// Blocs d'un autre identifiant de station arrivés à la même époque (deux sources mêlées
    /// dans un flux) : chaque identifiant garde ses époques, jamais réunies.
    pub mixed_station_ids: u64,
}

/// Époques ouvertes à la fois au plus (flux hostile ou mêlé : mémoire bornée).
const MAX_OPEN: usize = 4;

impl EpochAssembler {
    pub fn new() -> Self {
        Self::default()
    }

    fn close(&mut self, i: usize) {
        let mut e = self.open.remove(i);
        e.sats.sort_by_key(|s| s.sat);
        self.last_closed = Some((e.t, e.station_id));
        self.ready.push_back(e);
    }

    /// Ajoute un bloc ; retourne une époque complète le cas échéant (les suivantes, s'il y en a
    /// plusieurs, par [`EpochAssembler::pop`] ou aux appels suivants).
    pub fn push(&mut self, block: MsmBlock) -> Option<EpochObs> {
        let same_t = |t: Epoch| t.diff(block.t).abs() <= 1e-3;
        // Une autre station au même instant : mélange (ouverte ou tout juste close).
        if self
            .open
            .iter()
            .any(|e| same_t(e.t) && e.station_id != block.station_id)
            || self
                .last_closed
                .is_some_and(|(t, id)| same_t(t) && id != block.station_id)
        {
            self.mixed_station_ids += 1;
        }
        // Époques d'un autre instant : la même station passe à l'époque suivante, et une époque
        // plus ancienne que ce bloc ne sera plus complétée.
        let mut i = 0;
        while i < self.open.len() {
            let e = &self.open[i];
            if !same_t(e.t) && (e.station_id == block.station_id || e.t.diff(block.t) < 0.0) {
                self.close(i);
            } else {
                i += 1;
            }
        }
        let idx = match self
            .open
            .iter()
            .position(|e| e.station_id == block.station_id)
        {
            Some(k) => k,
            None => {
                if self.open.len() >= MAX_OPEN {
                    self.close(0);
                }
                self.open.push(EpochObs {
                    t: block.t,
                    station_id: block.station_id,
                    sats: Vec::new(),
                });
                self.open.len() - 1
            }
        };
        let cur = &mut self.open[idx];
        for s in block.sats {
            if let Some(existing) = cur.sats.iter_mut().find(|x| x.sat == s.sat) {
                // Un signal déjà reçu pour ce satellite à cette époque n'est pas ajouté une
                // seconde fois : une source qui répète la même époque avec le drapeau « d'autres
                // suivent » (trame rejouée en boucle, MSM4 et MSM7 émis ensemble) faisait grossir
                // l'époque ouverte sans limite.
                for sg in s.signals {
                    if !existing.signals.iter().any(|x| x.sig == sg.sig) {
                        existing.signals.push(sg);
                    }
                }
                if existing.glo_channel.is_none() {
                    existing.glo_channel = s.glo_channel;
                }
            } else {
                cur.sats.push(s);
            }
        }
        if !block.more {
            self.close(idx);
        }
        self.ready.pop_front()
    }

    /// Époque close suivante, s'il en reste (plusieurs peuvent se clore sur un même bloc).
    pub fn pop(&mut self) -> Option<EpochObs> {
        self.ready.pop_front()
    }

    /// Clôture forcée (fin de flux, délai dépassé) : rend les époques une à une, les closes
    /// d'abord puis les ouvertes de la plus ancienne à la plus récente ; appeler jusqu'à `None`.
    pub fn flush(&mut self) -> Option<EpochObs> {
        if let Some(e) = self.ready.pop_front() {
            return Some(e);
        }
        if self.open.is_empty() {
            return None;
        }
        let i = (0..self.open.len())
            .min_by(|&a, &b| {
                self.open[a]
                    .t
                    .diff(self.open[b].t)
                    .partial_cmp(&0.0)
                    .unwrap_or(std::cmp::Ordering::Equal)
            })
            .unwrap_or(0);
        self.close(i);
        self.ready.pop_front()
    }
}

/// Distance grossière d'un satellite pour un message MSM : millisecondes entières (DF397) et
/// fraction au 1/1024 de milliseconde (DF398), arrondie **au plus près** de la pseudodistance
/// donnée. Les champs fins de chaque signal ne couvrent que ±2⁻¹⁰ ms (293 m) autour d'elle.
/// Arrondie vers le bas, elle laissait le premier signal entre 0 et 293 m au-dessus : un autre
/// signal du même satellite, plus long de quelques mètres (ionosphère, biais entre codes),
/// sortait de la plage quand le premier était près du haut, et son code était perdu (2 à 3 % des
/// codes L2 et E5 sur des mesures réelles). Au plus près, tous restent à ±147 m de marge.
fn rough_range_ms(code_m: f64) -> (f64, f64) {
    let pas = (code_m / C * 1e3 * 1024.0).round();
    let int_ms = (pas / 1024.0).floor();
    (int_ms, (pas - int_ms * 1024.0) / 1024.0)
}

/// Taux de distance grossier du satellite (DF399, m/s entiers, ±8191) tiré du premier signal qui
/// a un Doppler. Le taux fin de chaque signal (DF404, 0,0001 m/s sur 15 bits) ne couvre que
/// ±1,6383 m/s, et rtcm-rs tronque sans erreur au-delà : sans taux grossier, chaque Doppler
/// réel (des centaines de m/s) sortait faux (audit du 8/11).
fn rough_rate(s: &SatObs, glo_channel: Option<i8>) -> Option<f64> {
    s.signals
        .iter()
        .find_map(|x| {
            let f = frequency(s.sat.sys, x.sig.band, glo_channel)?;
            x.doppler.map(|d| (-d * C / f).round())
        })
        .filter(|r| r.is_finite() && r.abs() < 8191.0)
}

/// Taux fin d'un signal (DF404) : écart au taux grossier, dans la plage du champ ou absent.
fn fine_rate(doppler: Option<f64>, f: f64, rate0: Option<f64>) -> Option<f64> {
    doppler
        .zip(rate0)
        .map(|(d, r0)| -d * C / f - r0)
        .filter(|v| v.abs() < 1.638)
}

macro_rules! msm7_msg {
    ($variant:ident, $msg:ident, $sig:ident, $sigid:ident, $epoch_field:ident, $epoch_val:expr, $station:expr, $more:expr, $sats:expr, $enc:expr, $t:expr) => {{
        use rtcm_rs::Message;
        let mut m = $msg {
            reference_station_id: $station,
            $epoch_field: $epoch_val,
            msm_multiple_message_flag: $more,
            ..Default::default()
        };
        for s in $sats {
            let Some(code) = s.signals.iter().find_map(|x| x.code) else {
                continue;
            };
            let (int_ms, mod_ms) = rough_range_ms(code);
            let id = match s.sat.sys {
                Sys::Sbas => s.sat.prn.saturating_sub(19),
                _ => s.sat.prn,
            };
            let rate0 = rough_rate(s, None);
            m.data_segment.satellite_data.push(Msm57Sat {
                satellite_id: id,
                gnss_satellite_rough_range_integer_ms: Some(int_ms as u8),
                reserved_8_4: 0,
                gnss_satellite_rough_range_mod1ms_ms: mod_ms,
                gnss_satellite_rough_phaserange_rates_m_s: rate0.map(|r| r as i16),
            });
            for sig in &s.signals {
                let Some(f) = frequency(s.sat.sys, sig.sig.band, None) else {
                    continue;
                };
                let fine_pr = sig.code.map(|c| c / C * 1e3 - int_ms - mod_ms);
                let (fine_ph, lock) = $enc.phase_field($t, s.sat, sig, f, int_ms + mod_ms);
                m.data_segment.signal_data.push($sig {
                    satellite_id: id,
                    signal_id: $sigid::new(sig.sig.band, sig.sig.attr),
                    gnss_signal_fine_pseudorange_ext_ms: fine_pr
                        .filter(|v| v.abs() < 2.0f64.powi(-10)),
                    gnss_signal_fine_phaserange_ext_ms: fine_ph,
                    gnss_phaserange_lock_time_ext_ind: lock,
                    half_cycle_ambiguity_ind: sig.half_cycle as u8,
                    gnss_signal_cnr_ext_dbhz: sig.cnr,
                    gnss_signal_fine_phaserange_rate_m_s: fine_rate(sig.doppler, f, rate0),
                });
            }
        }
        Message::$variant(m)
    }};
}

/// Le signal a-t-il un numéro MSM pour sa constellation ? (GLONASS L3, NavIC… n'en ont pas ;
/// un seul signal inconnu ferait refuser tout le message.)
pub fn msm_signal_ok(sys: Sys, sig: Signal) -> bool {
    let (b, a) = (sig.band, sig.attr);
    match sys {
        Sys::Gps => GpsSigId::new(b, a).is_valid(),
        Sys::Glonass => GloSigId::new(b, a).is_valid(),
        Sys::Galileo => GalSigId::new(b, a).is_valid(),
        Sys::Sbas => SbasSigId::new(b, a).is_valid(),
        Sys::Qzss => QzssSigId::new(b, a).is_valid(),
        Sys::Beidou => BdsSigId::new(b, a).is_valid(),
        Sys::Navic => false,
    }
}

/// Encode une époque en messages MSM7 (charges utiles RTCM sans tramage), un ou plusieurs par
/// constellation (au plus 64 cellules signal par message, drapeau « d'autres suivent » posé sur
/// tous sauf le dernier). `glo_channels` complète les canaux GLONASS manquants.
///
/// Sans mémoire d'une époque à l'autre : une phase qui ne tient dans son champ qu'avec un
/// décalage entier de cycles est émise avec un indicateur de verrouillage nul (le décalage n'est
/// pas suivi). Pour un flux continu, garder un [`Msm7Encoder`].
pub fn encode_msm7(epoch: &EpochObs, station_id: u16) -> Vec<Vec<u8>> {
    Msm7Encoder::new().encode(epoch, station_id)
}

/// Étendue du champ « phase fine » du MSM7 (DF406) : ±2⁻⁸ ms, soit ≈ 1171 m.
const FINE_PHASE_LIMIT_MS: f64 = 1.0 / 256.0;
/// Position, dans la charge utile d'un MSM, du bit « d'autres messages suivent » (DF393) : après
/// le numéro de message (12 bits), la station (12) et l'heure de l'époque (30).
const MSM_MORE_BYTE: usize = 6;
const MSM_MORE_MASK: u8 = 0x02;

/// Décalage entier de cycles retranché à la phase d'un signal pour qu'elle tienne dans le champ.
#[derive(Debug, Clone, Copy, PartialEq)]
struct PhaseOffset {
    cycles: i64,
    /// Instant du dernier changement du décalage ; `None` tant qu'il est resté nul.
    since: Option<Epoch>,
}

/// Encodeur MSM7 avec mémoire, pour un flux continu d'un même récepteur.
///
/// La phase d'un MSM est transmise par son écart à la distance grossière (tirée du code), dans
/// un champ de ±2⁻⁸ ms (≈ 1171 m). Un récepteur dont la phase s'écarte davantage du code
/// (ambiguïté initiale arbitraire, sauts d'horloge d'une milliseconde appliqués au code seul…)
/// perdait jusqu'ici sa phase. Comme le font les récepteurs et RTKLIB, l'encodeur retranche à
/// chaque signal un nombre ENTIER de cycles : l'utilisateur l'absorbe dans l'ambiguïté. Ce
/// décalage reste constant tant que la phase tient dans le champ ; s'il doit changer, c'est
/// pour l'utilisateur un saut de cycles : l'indicateur de verrouillage (DF407) repart alors de
/// zéro et ne dépasse plus le temps écoulé depuis le changement. Une phase qui tient sans
/// décalage est émise telle quelle, comme avant.
#[derive(Debug, Clone, Default)]
pub struct Msm7Encoder {
    offsets: HashMap<(Sat, Signal), PhaseOffset>,
}

impl Msm7Encoder {
    pub fn new() -> Self {
        Self::default()
    }

    /// Décalage (cycles entiers) actuellement retranché à la phase d'un signal : la phase
    /// décodée vaut la phase d'origine moins ce nombre. `None` si le signal n'a jamais été émis.
    pub fn phase_offset_cycles(&self, sat: Sat, sig: Signal) -> Option<i64> {
        self.offsets.get(&(sat, sig)).map(|o| o.cycles)
    }

    /// Champ de phase fine (ms) et indicateur de verrouillage d'un signal, en tenant à jour son
    /// décalage entier. `rough_ms` : distance grossière du satellite (ms).
    fn phase_field(
        &mut self,
        t: Epoch,
        sat: Sat,
        sig: &ObsSignal,
        f: f64,
        rough_ms: f64,
    ) -> (Option<f64>, u16) {
        let lock_in = sig.lock_ms.unwrap_or(0);
        let Some(phase) = sig.phase.filter(|l| l.is_finite()) else {
            return (None, lock_10bit_from_ms(lock_in));
        };
        let fine = |n: i64| (phase - n as f64) / f * 1e3 - rough_ms;
        let st = self.offsets.entry((sat, sig.sig)).or_insert(PhaseOffset {
            cycles: 0,
            since: None,
        });
        if fine(st.cycles).abs() >= FINE_PHASE_LIMIT_MS {
            // Recentrage : la phase décalée retombe à moins d'un demi-cycle de la distance
            // grossière, d'où la plus grande marge avant le prochain changement.
            let n = (phase - rough_ms * f / 1e3).round();
            if !n.is_finite() || n.abs() > 9.0e15 {
                return (None, lock_10bit_from_ms(lock_in));
            }
            st.cycles = n as i64;
            st.since = Some(t);
        }
        let lock = match st.since {
            Some(t0) => lock_in.min((t.diff(t0).max(0.0) * 1e3) as u64),
            None => lock_in,
        };
        let v = fine(st.cycles);
        (
            (v.abs() < FINE_PHASE_LIMIT_MS).then_some(v),
            lock_10bit_from_ms(lock),
        )
    }

    /// Encode une époque (voir [`encode_msm7`]) en suivant les décalages de phase du flux.
    pub fn encode(&mut self, epoch: &EpochObs, station_id: u16) -> Vec<Vec<u8>> {
        use rtcm_rs::{Message, MessageBuilder};
        let sats: Vec<SatObs> = epoch
            .sats
            .iter()
            .map(|s| SatObs {
                sat: s.sat,
                glo_channel: s.glo_channel,
                signals: s
                    .signals
                    .iter()
                    .filter(|o| msm_signal_ok(s.sat.sys, o.sig))
                    .cloned()
                    .collect(),
            })
            .collect();
        let mut groups: Vec<(Sys, Vec<&SatObs>)> = Vec::new();
        for s in &sats {
            match groups.iter_mut().find(|(sys, _)| *sys == s.sat.sys) {
                Some((_, v)) => v.push(s),
                None => groups.push((s.sat.sys, vec![s])),
            }
        }
        // Découpage en messages d'au plus 64 cellules : le masque de cellules d'un MSM compte
        // satellites × signaux (union des signaux du message), pas la somme des signaux reçus.
        let mut chunks: Vec<(Sys, Vec<&SatObs>)> = Vec::new();
        for (sys, sats) in groups {
            let mut cur: Vec<&SatObs> = Vec::new();
            let mut sigs: std::collections::BTreeSet<Signal> = Default::default();
            for s in sats {
                let n = s.signals.len();
                if n == 0 || n > 32 {
                    continue;
                }
                let mut with: std::collections::BTreeSet<Signal> = sigs.clone();
                with.extend(s.signals.iter().map(|o| o.sig));
                if !cur.is_empty() && (cur.len() + 1) * with.len() > 64 {
                    chunks.push((sys, std::mem::take(&mut cur)));
                    with = s.signals.iter().map(|o| o.sig).collect();
                }
                sigs = with;
                cur.push(s);
            }
            if !cur.is_empty() {
                chunks.push((sys, cur));
            }
        }
        let total = chunks.len();
        let mut out: Vec<Vec<u8>> = Vec::new();
        let mut b = MessageBuilder::new();
        let (week, tow) = epoch.t.to_gps();
        let _ = week;
        let gps_ms = (tow * 1e3).round() as u32;
        for (k, (sys, sats)) in chunks.iter().enumerate() {
            let more = if k + 1 < total { 1 } else { 0 };
            let msg = match sys {
                Sys::Gps => msm7_msg!(
                    Msg1077,
                    Msg1077T,
                    Msg1077Sig,
                    GpsSigId,
                    gps_epoch_time_ms,
                    gps_ms,
                    station_id,
                    more,
                    sats,
                    self,
                    epoch.t
                ),
                Sys::Galileo => msm7_msg!(
                    Msg1097,
                    Msg1097T,
                    Msg1097Sig,
                    GalSigId,
                    gal_epoch_time_ms,
                    gps_ms,
                    station_id,
                    more,
                    sats,
                    self,
                    epoch.t
                ),
                Sys::Qzss => msm7_msg!(
                    Msg1117,
                    Msg1117T,
                    Msg1117Sig,
                    QzssSigId,
                    qzss_epoch_time_ms,
                    gps_ms,
                    station_id,
                    more,
                    sats,
                    self,
                    epoch.t
                ),
                Sys::Sbas => msm7_msg!(
                    Msg1107,
                    Msg1107T,
                    Msg1107Sig,
                    SbasSigId,
                    gps_epoch_time_ms,
                    gps_ms,
                    station_id,
                    more,
                    sats,
                    self,
                    epoch.t
                ),
                Sys::Beidou => {
                    let bds_ms = (((tow - crate::time::BDT_GPS_OFFSET_S as f64)
                        .rem_euclid(crate::time::WEEK_S as f64))
                        * 1e3)
                        .round() as u32;
                    msm7_msg!(
                        Msg1127,
                        Msg1127T,
                        Msg1127Sig,
                        BdsSigId,
                        bds_epoch_time_ms,
                        bds_ms,
                        station_id,
                        more,
                        sats,
                        self,
                        epoch.t
                    )
                }
                Sys::Glonass => {
                    let tod_ms = (epoch.t.to_glonass_tod() * 1e3).round() as u32;
                    let dow = ((epoch.t.to_unix_utc() + 3.0 * 3600.0) / 86_400.0).floor() as i64;
                    let dow = ((dow + 4).rem_euclid(7)) as u8; // 1970-01-01 était un jeudi (dimanche = 0)
                    let mut m = Msg1087T {
                        reference_station_id: station_id,
                        glo_day_of_week: Some(dow),
                        glo_epoch_time_ms: tod_ms,
                        msm_multiple_message_flag: more,
                        ..Default::default()
                    };
                    for s in sats {
                        let Some(code) = s.signals.iter().find_map(|x| x.code) else {
                            continue;
                        };
                        let (int_ms, mod_ms) = rough_range_ms(code);
                        let rate0 = rough_rate(s, s.glo_channel);
                        m.data_segment.satellite_data.push(Msm57GloSat {
                            satellite_id: s.sat.prn,
                            gnss_satellite_rough_range_integer_ms: Some(int_ms as u8),
                            glonass_satellite_frequency_channel_number: s.glo_channel,
                            gnss_satellite_rough_range_mod1ms_ms: mod_ms,
                            gnss_satellite_rough_phaserange_rates_m_s: rate0.map(|r| r as i16),
                        });
                        for sig in &s.signals {
                            let Some(f) = frequency(s.sat.sys, sig.sig.band, s.glo_channel) else {
                                continue;
                            };
                            let fine_pr = sig.code.map(|c| c / C * 1e3 - int_ms - mod_ms);
                            let (fine_ph, lock) =
                                self.phase_field(epoch.t, s.sat, sig, f, int_ms + mod_ms);
                            m.data_segment.signal_data.push(Msg1087Sig {
                                satellite_id: s.sat.prn,
                                signal_id: GloSigId::new(sig.sig.band, sig.sig.attr),
                                gnss_signal_fine_pseudorange_ext_ms: fine_pr
                                    .filter(|v| v.abs() < 2.0f64.powi(-10)),
                                gnss_signal_fine_phaserange_ext_ms: fine_ph,
                                gnss_phaserange_lock_time_ext_ind: lock,
                                half_cycle_ambiguity_ind: sig.half_cycle as u8,
                                gnss_signal_cnr_ext_dbhz: sig.cnr,
                                gnss_signal_fine_phaserange_rate_m_s: fine_rate(
                                    sig.doppler,
                                    f,
                                    rate0,
                                ),
                            });
                        }
                    }
                    Message::Msg1087(m)
                }
                Sys::Navic => continue,
            };
            if let Ok(bytes) = b.build_message(&msg) {
                // rtcm-rs rend la trame complète (D3, longueur, CRC) : on garde la charge utile.
                if bytes.len() > 6 {
                    out.push(bytes[3..bytes.len() - 3].to_vec());
                }
            }
        }
        // « D'autres messages suivent » : posé d'après les messages réellement émis. Si le dernier
        // message prévu n'a pas pu être construit, le précédent doit clore l'époque (sinon le
        // destinataire attend une suite qui ne vient pas et retarde ou perd l'époque).
        let emis = out.len();
        for (k, p) in out.iter_mut().enumerate() {
            if let Some(o) = p.get_mut(MSM_MORE_BYTE) {
                if k + 1 < emis {
                    *o |= MSM_MORE_MASK;
                } else {
                    *o &= !MSM_MORE_MASK;
                }
            }
        }
        out
    }
}

/// Indicateur de verrouillage 10 bits (DF407) le plus grand dont le temps n'excède pas `ms`.
pub fn lock_10bit_from_ms(ms: u64) -> u16 {
    let mut best = 0u16;
    for n in 0..=704u16 {
        if lock_ms_10bit(n) <= ms {
            best = n;
        } else {
            break;
        }
    }
    best
}

#[cfg(test)]
mod tests {
    use super::*;
    use rtcm_rs::{Message, MessageBuilder, MessageFrame};

    fn sat_simple(sys: Sys, prn: u8) -> SatObs {
        SatObs {
            sat: Sat::new(sys, prn),
            glo_channel: None,
            signals: vec![ObsSignal {
                sig: Signal::new(1, 'C'),
                code: Some(20_000_000.0),
                phase: Some(100_000_000.0),
                doppler: Some(0.0),
                cnr: Some(45.0),
                lock_ms: Some(10_000),
                slip: false,
                half_cycle: false,
            }],
        }
    }

    /// Même époque répétée sans fin avec « d'autres suivent » (trame rejouée en boucle par une
    /// source défaillante) : l'époque ouverte ne grossit pas (audit du 10/11 : elle gagnait un
    /// signal par bloc, sans limite de mémoire).
    #[test]
    fn epoque_repetee_ne_grossit_pas() {
        let t = Epoch::from_unix_utc(1_783_051_200.0);
        let mut a = EpochAssembler::new();
        for _ in 0..1000 {
            let mut blk = MsmBlock {
                t,
                station_id: 7,
                more: true,
                sats: vec![sat_simple(Sys::Glonass, 3)],
            };
            assert!(a.push(blk.clone()).is_none());
            // Le canal GLONASS connu seulement du second message complète le premier.
            blk.sats[0].glo_channel = Some(-2);
            blk.sats[0].signals[0].sig = Signal::new(2, 'C');
            assert!(a.push(blk).is_none());
        }
        let e = a.flush().expect("époque ouverte");
        assert_eq!(e.sats.len(), 1);
        assert_eq!(e.sats[0].signals.len(), 2, "un exemplaire par signal");
        assert_eq!(e.sats[0].glo_channel, Some(-2));
    }

    /// Reproduction d’un agent : GPS de la station 7, Galileo de la station 8, même époque.
    #[test]
    fn identifiants_de_station_jamais_reunis() {
        let t = Epoch::from_unix_utc(1_783_051_200.0);
        let blk = |id: u16, more: bool, sys: Sys, prn: u8| MsmBlock {
            t,
            station_id: id,
            more,
            sats: vec![sat_simple(sys, prn)],
        };
        let mut a = EpochAssembler::new();
        assert!(a.push(blk(7, true, Sys::Gps, 1)).is_none());
        let first = a
            .push(blk(8, false, Sys::Galileo, 1))
            .expect("station 8 close");
        assert_eq!(
            (first.station_id, first.sats.len(), first.sats[0].sat.sys),
            (8, 1, Sys::Galileo)
        );
        let second = a.flush().expect("station 7 rendue à la clôture forcée");
        assert_eq!(
            (second.station_id, second.sats.len(), second.sats[0].sat.sys),
            (7, 1, Sys::Gps)
        );
        assert!(a.flush().is_none());
        assert_eq!(a.mixed_station_ids, 1);
        // Témoin : même identifiant, une seule époque à deux satellites.
        let mut b = EpochAssembler::new();
        assert!(b.push(blk(7, true, Sys::Gps, 1)).is_none());
        let e = b.push(blk(7, false, Sys::Galileo, 1)).unwrap();
        assert_eq!((e.station_id, e.sats.len()), (7, 2));
        assert_eq!(b.mixed_station_ids, 0);
        // Cas réel d’un agent : chaque station en un seul message (« more » à zéro) : compté.
        let mut c = EpochAssembler::new();
        assert!(c.push(blk(7, false, Sys::Gps, 1)).is_some());
        assert!(c.push(blk(8, false, Sys::Galileo, 1)).is_some());
        assert_eq!(c.mixed_station_ids, 1);
    }

    /// Blocs entrelacés A1, B1, A2 au même instant (audit du 8/11) : A reste une seule époque
    /// complète, B la sienne ; puis l'époque suivante de A clôt ce qui restait.
    #[test]
    fn stations_entrelacees_au_meme_instant() {
        let t = Epoch::from_unix_utc(1_783_051_200.0);
        let blk = |t: Epoch, id: u16, more: bool, prn: u8| MsmBlock {
            t,
            station_id: id,
            more,
            sats: vec![sat_simple(Sys::Gps, prn)],
        };
        let mut a = EpochAssembler::new();
        assert!(a.push(blk(t, 1, true, 1)).is_none());
        let b = a.push(blk(t, 2, false, 5)).expect("B close");
        assert_eq!((b.station_id, b.sats.len()), (2, 1));
        let a_full = a.push(blk(t, 1, false, 2)).expect("A close, entière");
        assert_eq!((a_full.station_id, a_full.sats.len()), (1, 2));
        // Époque suivante de A sans « more » à zéro avant : rendue quand A passe à t + 1.
        assert!(a.push(blk(t + 1.0, 1, true, 1)).is_none());
        assert!(a.push(blk(t + 2.0, 1, false, 1)).is_some());
        assert_eq!(a.pop().map(|e| e.t.diff(t).round()), Some(2.0));
        // Flux hostile : beaucoup d'identifiants ouverts, mémoire bornée.
        let mut h = EpochAssembler::new();
        let mut n = 0;
        for id in 0..50u16 {
            n += usize::from(h.push(blk(t, id, true, 1)).is_some());
        }
        while h.pop().is_some() {
            n += 1;
        }
        assert_eq!(n, 46);
        let mut rest = 0;
        while h.flush().is_some() {
            rest += 1;
        }
        assert_eq!(rest, 4);
    }

    #[test]
    fn verrouillage() {
        assert_eq!(lock_ms_4bit(0), 0);
        assert_eq!(lock_ms_4bit(1), 32);
        assert_eq!(lock_ms_4bit(5), 512);
        assert_eq!(lock_ms_10bit(10), 10);
        assert_eq!(lock_ms_10bit(64), 64);
        assert_eq!(lock_ms_10bit(96), 128);
        assert_eq!(lock_ms_10bit(128), 256);
        assert_eq!(lock_ms_10bit(704), 67_108_864);
        // Monotone.
        let mut prev = 0;
        for n in 0..=704u16 {
            let l = lock_ms_10bit(n);
            assert!(l >= prev, "{n}");
            prev = l;
        }
    }

    /// Deux signaux d'un satellite dont les codes diffèrent de quelques mètres à quelques
    /// dizaines de mètres (ionosphère, biais entre codes) : les deux codes passent la trame,
    /// où que tombe la pseudodistance dans le pas de 293 m de la distance grossière.
    #[test]
    fn msm7_garde_le_code_du_second_signal() {
        use crate::stream::Feeder;
        use gnss_codec::frame::encode_frame;
        let t = Epoch::from_utc(2026, 10, 12, 8, 0, 0.0);
        let (f1, f2) = (1_575.42e6, 1_227.60e6);
        let mut essais = 0;
        for ecart_m in [-30.0, -8.0, 8.0, 30.0] {
            // 800 pseudodistances espacées de 0,37 m : plus d'un pas complet de 293 m.
            for k in 0..800 {
                let p1 = 21_234_000.0 + 0.37 * k as f64;
                let p2 = p1 + ecart_m;
                let signal = |bande: u8, attr: char, code: f64, f: f64| ObsSignal {
                    sig: Signal::new(bande, attr),
                    code: Some(code),
                    phase: Some(code * f / C - 1234.0),
                    doppler: None,
                    cnr: Some(45.0),
                    lock_ms: Some(60_000),
                    slip: false,
                    half_cycle: false,
                };
                let epoque = EpochObs {
                    t,
                    station_id: 3,
                    sats: vec![SatObs {
                        sat: Sat::new(Sys::Gps, 7),
                        glo_channel: None,
                        signals: vec![signal(1, 'C', p1, f1), signal(2, 'W', p2, f2)],
                    }],
                };
                let mut octets = Vec::new();
                for charge in encode_msm7(&epoque, 3) {
                    octets.extend(encode_frame(&charge));
                }
                let mut decodeur = Feeder::new();
                let recues = decodeur.push(&octets, t);
                assert_eq!(recues.len(), 1);
                let sat = &recues[0].sats[0];
                for (bande, attr, vrai) in [(1, 'C', p1), (2, 'W', p2)] {
                    let lu = sat
                        .signal(Signal::new(bande, attr))
                        .and_then(|x| x.code)
                        .unwrap_or_else(|| {
                            panic!("code {bande}{attr} perdu à {p1} m, écart {ecart_m} m")
                        });
                    assert!(
                        (lu - vrai).abs() < 1e-3,
                        "{bande}{attr} : {lu} au lieu de {vrai}"
                    );
                }
                essais += 1;
            }
        }
        assert_eq!(essais, 3200);
    }

    #[test]
    fn distance_grossiere_au_plus_pres() {
        // À la limite d'une milliseconde entière, la fraction retombe à zéro et l'entier monte.
        let ms = C / 1e3;
        let (entier, fraction) = rough_range_ms(71.0 * ms - 0.01);
        assert_eq!((entier, fraction), (71.0, 0.0));
        for code in [20_000_000.0, 21_234_567.891, 25_999_999.5] {
            let (entier, fraction) = rough_range_ms(code);
            let reste_m = code - (entier + fraction) * ms;
            assert!(reste_m.abs() <= ms / 2048.0 + 1e-6, "{reste_m} m");
            assert!((0.0..1.0).contains(&fraction));
        }
    }

    #[test]
    fn msm7_gps_aller_retour() {
        let near = Epoch::from_utc(2026, 10, 31, 12, 0, 0.0);
        let (week, _) = near.to_gps();
        let tow_ms = 302_400_000u32;
        let f1 = 1_575.42e6;
        let p_true = 21_234_567.891; // m
        let l_true_cycles = p_true * f1 / C - 1234.5;
        let rr_ms = p_true / C * 1e3;
        let int_ms = rr_ms.floor() as u8;
        let mod_ms = ((rr_ms - int_ms as f64) * 1024.0).floor() / 1024.0;
        let fine_pr_ms = rr_ms - int_ms as f64 - mod_ms;
        let fine_ph_ms = l_true_cycles / f1 * 1e3 - int_ms as f64 - mod_ms;
        let mut m = Msg1077T {
            reference_station_id: 7,
            gps_epoch_time_ms: tow_ms,
            msm_multiple_message_flag: 0,
            ..Default::default()
        };
        m.data_segment.satellite_data.push(Msm57Sat {
            satellite_id: 5,
            gnss_satellite_rough_range_integer_ms: Some(int_ms),
            reserved_8_4: 0,
            gnss_satellite_rough_range_mod1ms_ms: mod_ms,
            gnss_satellite_rough_phaserange_rates_m_s: Some(-300),
        });
        m.data_segment.signal_data.push(Msg1077Sig {
            satellite_id: 5,
            signal_id: GpsSigId::new(1, 'C'),
            gnss_signal_fine_pseudorange_ext_ms: Some(fine_pr_ms),
            gnss_signal_fine_phaserange_ext_ms: Some(fine_ph_ms),
            gnss_phaserange_lock_time_ext_ind: 300,
            half_cycle_ambiguity_ind: 0,
            gnss_signal_cnr_ext_dbhz: Some(45.5),
            gnss_signal_fine_phaserange_rate_m_s: Some(-0.25),
        });
        let mut b = MessageBuilder::new();
        let bytes = b.build_message(&Message::Msg1077(m)).unwrap().to_vec();
        let msg = MessageFrame::new(&bytes).unwrap().get_message();
        let block = msm_from_rtcm(&msg, near, &HashMap::new()).unwrap();
        assert_eq!(block.t.to_gps(), (week, 302_400.0));
        assert!(!block.more);
        let s = &block.sats[0];
        assert_eq!(s.sat, Sat::new(Sys::Gps, 5));
        let o = s.signal(Signal::new(1, 'C')).unwrap();
        // Résolutions : 2^-29 ms ≈ 0,6 mm (code), 2^-31 ms ≈ 0,14 mm (phase).
        assert!(
            (o.code.unwrap() - p_true).abs() < 1e-3,
            "{}",
            o.code.unwrap() - p_true
        );
        assert!(
            (o.phase.unwrap() - l_true_cycles).abs() < 2e-3,
            "{}",
            o.phase.unwrap() - l_true_cycles
        );
        assert!((o.doppler.unwrap() - 300.25 * f1 / C).abs() < 1e-3);
        assert_eq!(o.lock_ms, Some(lock_ms_10bit(300)));
        assert_eq!(o.cnr, Some(45.5));

        let mut a = EpochAssembler::new();
        let e = a.push(block).unwrap();
        assert_eq!(e.sats.len(), 1);
    }

    /// Doppler réalistes (centaines de m/s) : relus à 1 mHz près après MSM7, GPS et GLONASS
    /// (canal FDMA). Avant le 8/11, le taux grossier valait 0 et le taux fin débordait.
    #[test]
    fn msm7_doppler_aller_retour() {
        let t = Epoch::from_utc(2026, 11, 8, 10, 0, 0.0);
        let sig = |s: &str, code: f64, dop: f64| ObsSignal {
            sig: Signal::parse(s).unwrap(),
            code: Some(code),
            phase: None,
            doppler: Some(dop),
            cnr: Some(44.0),
            lock_ms: Some(60_000),
            slip: false,
            half_cycle: false,
        };
        let cases = [
            (
                Sys::Gps,
                5u8,
                None,
                vec![
                    sig("1C", 21_234_567.891, -2500.0),
                    sig("2W", 21_234_569.2, -1948.05),
                ],
            ),
            (Sys::Gps, 9, None, vec![sig("1C", 23_100_000.0, 3712.4)]),
            (
                Sys::Glonass,
                7,
                Some(-4i8),
                vec![
                    sig("1C", 19_800_000.0, -1834.5),
                    sig("2C", 19_800_001.0, -1426.8),
                ],
            ),
        ];
        for (sys, prn, chan, signals) in cases {
            let e = EpochObs {
                t,
                station_id: 3,
                sats: vec![SatObs {
                    sat: Sat::new(sys, prn),
                    glo_channel: chan,
                    signals: signals.clone(),
                }],
            };
            let msgs = encode_msm7(&e, 3);
            assert_eq!(msgs.len(), 1);
            let f = gnss_codec::frame::encode_frame(&msgs[0]);
            let msg = MessageFrame::new(&f).unwrap().get_message();
            let mut chans = HashMap::new();
            if let Some(k) = chan {
                chans.insert(Sat::new(sys, prn), k);
            }
            let b = msm_from_rtcm(&msg, t, &chans).unwrap();
            let got = &b.sats[0];
            for s in &signals {
                let d = got
                    .signal(s.sig)
                    .and_then(|o| o.doppler)
                    .expect("Doppler relu");
                assert!(
                    (d - s.doppler.unwrap()).abs() < 1e-3,
                    "{sys:?} {prn} {:?} : {d} au lieu de {}",
                    s.sig,
                    s.doppler.unwrap()
                );
            }
        }
    }

    /// Récepteur à beaucoup de signaux (mosaic : six signaux BeiDou) : chaque message garde au
    /// plus 64 cellules (satellites × union des signaux) et l'époque se relit entière.
    #[test]
    fn msm7_decoupage_64_cellules() {
        let t = Epoch::from_utc(2026, 11, 5, 12, 0, 0.0);
        let all = ["1P", "2I", "5P", "6I", "7D", "7I"].map(|x| Signal::parse(x).unwrap());
        let sats: Vec<SatObs> = (1..=16u8)
            .map(|prn| SatObs {
                sat: Sat::new(Sys::Beidou, prn + 18),
                glo_channel: None,
                signals: all
                    .iter()
                    .enumerate()
                    .filter(|(i, _)| !(prn as usize + i).is_multiple_of(3))
                    .map(|(i, &sig)| ObsSignal {
                        sig,
                        code: Some(22_000_000.0 + prn as f64 * 1000.0 + i as f64),
                        phase: None,
                        doppler: None,
                        cnr: Some(40.0),
                        lock_ms: None,
                        slip: false,
                        half_cycle: false,
                    })
                    .collect(),
            })
            .collect();
        let e = EpochObs {
            t,
            station_id: 1,
            sats,
        };
        let msgs = encode_msm7(&e, 1);
        assert!(msgs.len() >= 2);
        let mut a = EpochAssembler::new();
        let mut back = None;
        for pl in &msgs {
            let f = gnss_codec::frame::encode_frame(pl);
            let msg = MessageFrame::new(&f).unwrap().get_message();
            let b = msm_from_rtcm(&msg, t, &HashMap::new()).unwrap();
            let nsig: std::collections::BTreeSet<_> = b
                .sats
                .iter()
                .flat_map(|s| s.signals.iter().map(|o| o.sig))
                .collect();
            assert!(b.sats.len() * nsig.len() <= 64);
            if let Some(x) = a.push(b) {
                back = Some(x);
            }
        }
        let back = back.or_else(|| a.flush()).unwrap();
        for s in &e.sats {
            let g = back.sat(s.sat).unwrap();
            assert_eq!(g.signals.len(), s.signals.len(), "{:?}", s.sat);
        }
    }

    /// Un signal sans numéro MSM (GLONASS L3 d'un mosaic) est écarté seul : le reste de la
    /// constellation passe.
    #[test]
    fn msm7_signal_sans_numero() {
        let t = Epoch::from_utc(2026, 11, 5, 12, 0, 0.0);
        let sig = |x: &str| ObsSignal {
            sig: Signal::parse(x).unwrap(),
            code: Some(20_000_000.0),
            phase: None,
            doppler: None,
            cnr: Some(40.0),
            lock_ms: None,
            slip: false,
            half_cycle: false,
        };
        let e = EpochObs {
            t,
            station_id: 1,
            sats: vec![SatObs {
                sat: Sat::new(Sys::Glonass, 3),
                glo_channel: Some(5),
                signals: vec![sig("1C"), sig("2C"), sig("3Q")],
            }],
        };
        assert!(!msm_signal_ok(Sys::Glonass, Signal::new(3, 'Q')));
        let msgs = encode_msm7(&e, 1);
        assert_eq!(msgs.len(), 1);
        let f = gnss_codec::frame::encode_frame(&msgs[0]);
        let msg = MessageFrame::new(&f).unwrap().get_message();
        let b = msm_from_rtcm(&msg, t, &HashMap::new()).unwrap();
        assert_eq!(b.sats[0].signals.len(), 2);
    }

    #[test]
    fn epoques_msm() {
        let near = Epoch::from_utc(2026, 10, 31, 12, 0, 0.0);
        // BeiDou : ms de la semaine BDT → +14 s.
        let (w, s) = near.to_gps();
        let bds_ms = ((s - 14.0) * 1e3) as u32;
        assert!((msm_epoch(Sys::Beidou, bds_ms, None, near).diff(near)).abs() < 1e-6);
        // GLONASS : ms du jour de Moscou.
        let tod_ms = (near.to_glonass_tod() * 1e3) as u32;
        assert!((msm_epoch(Sys::Glonass, tod_ms, Some(6), near).diff(near)).abs() < 1e-6);
        assert_eq!(
            msm_epoch(Sys::Gps, (s * 1e3) as u32, None, near).to_gps().0,
            w
        );
    }

    fn decode_blocs(msgs: &[Vec<u8>], t: Epoch, chans: &HashMap<Sat, i8>) -> Vec<MsmBlock> {
        msgs.iter()
            .map(|pl| {
                let f = gnss_codec::frame::encode_frame(pl);
                let msg = MessageFrame::new(&f).unwrap().get_message();
                msm_from_rtcm(&msg, t, chans).unwrap()
            })
            .collect()
    }

    fn epoque_un_signal(
        t: Epoch,
        sat: Sat,
        chan: Option<i8>,
        sig: Signal,
        code: f64,
        phase: f64,
        lock_ms: u64,
    ) -> EpochObs {
        EpochObs {
            t,
            station_id: 4,
            sats: vec![SatObs {
                sat,
                glo_channel: chan,
                signals: vec![ObsSignal {
                    sig,
                    code: Some(code),
                    phase: Some(phase),
                    doppler: None,
                    cnr: Some(44.0),
                    lock_ms: Some(lock_ms),
                    slip: false,
                    half_cycle: false,
                }],
            }],
        }
    }

    /// Phase très éloignée du code (ambiguïté arbitraire de ≈ 23 000 km) : elle n'est plus
    /// omise. Relue par le décodeur, elle vaut la phase d'origine moins un nombre entier de
    /// cycles, le même à toutes les époques (celui que déclare l'encodeur), pendant que la
    /// distance varie de 60 km et que phase et code divergent lentement. L'indicateur de
    /// verrouillage part de zéro à l'introduction du décalage puis suit le temps écoulé.
    #[test]
    fn msm7_phase_loin_du_code_decalage_entier_constant() {
        let t0 = Epoch::from_utc(2026, 11, 5, 12, 0, 0.0);
        let cas = [
            (Sat::new(Sys::Gps, 5), None, Signal::new(1, 'C')),
            (Sat::new(Sys::Galileo, 11), None, Signal::new(5, 'Q')),
            (Sat::new(Sys::Glonass, 3), Some(-2i8), Signal::new(1, 'C')),
            (Sat::new(Sys::Beidou, 23), None, Signal::new(2, 'I')),
        ];
        for (sat, chan, sig) in cas {
            let f = frequency(sat.sys, sig.band, chan).unwrap();
            let mut chans = HashMap::new();
            if let Some(k) = chan {
                chans.insert(sat, k);
            }
            let mut enc = Msm7Encoder::new();
            let mut n0: Option<i64> = None;
            let mut prev_lock = 0;
            for k in 0..120u64 {
                let t = t0 + k as f64;
                let code = 22_000_000.0 + 500.0 * k as f64;
                // Ambiguïté arbitraire non entière, divergence code/phase de 5 cm/s.
                let phase = (code + 0.05 * k as f64) * f / C - 123_456_789.25;
                let e = epoque_un_signal(t, sat, chan, sig, code, phase, 10_000 + 1000 * k);
                // Sans décalage, la phase ne tient pas dans le champ.
                assert!((phase / f * 1e3 - code / C * 1e3).abs() > 50.0);
                let msgs = enc.encode(&e, 4);
                assert_eq!(msgs.len(), 1, "{sat:?}");
                let b = decode_blocs(&msgs, t, &chans);
                let got = b[0].sats[0].signal(sig).unwrap();
                let lu = got
                    .phase
                    .unwrap_or_else(|| panic!("{sat:?} époque {k} : phase omise"));
                let n = enc.phase_offset_cycles(sat, sig).unwrap();
                assert!(n != 0);
                assert_eq!(*n0.get_or_insert(n), n, "{sat:?} : décalage changé à {k}");
                // Résolution du champ : 2⁻³¹ ms, soit moins de 10⁻³ cycle.
                assert!(
                    (phase - lu - n as f64).abs() < 2e-3,
                    "{sat:?} époque {k} : {} cycles",
                    phase - lu - n as f64
                );
                // Le code, lui, n'est pas touché.
                assert!((got.code.unwrap() - code).abs() < 1e-3);
                let lock = got.lock_ms.unwrap();
                assert!(
                    lock <= 1000 * k,
                    "{sat:?} époque {k} : verrouillage {lock} ms"
                );
                assert!(lock >= prev_lock);
                prev_lock = lock;
            }
            assert!(
                prev_lock >= 100_000,
                "{sat:?} : verrouillage final {prev_lock} ms"
            );
        }
    }

    /// Le décalage change en cours de suivi (saut d'horloge d'une milliseconde appliqué au code
    /// seul, phase continue) : l'indicateur de verrouillage retombe à zéro à cette époque, puis
    /// reste borné par le temps écoulé depuis ; avant le saut, la phase est émise telle quelle
    /// (décalage nul, verrouillage du récepteur), comme par l'encodeur d'origine.
    #[test]
    fn msm7_changement_de_decalage_remet_le_verrouillage_a_zero() {
        let t0 = Epoch::from_utc(2026, 11, 5, 12, 0, 0.0);
        let sat = Sat::new(Sys::Gps, 9);
        let sig = Signal::new(2, 'W');
        let f = frequency(sat.sys, sig.band, None).unwrap();
        let mut enc = Msm7Encoder::new();
        let chans = HashMap::new();
        let mut apres: Option<i64> = None;
        for k in 0..40u64 {
            let t = t0 + k as f64;
            let rho = 21_500_000.0 - 300.0 * k as f64;
            let saut = if k >= 10 { C * 1e-3 } else { 0.0 };
            let phase = rho * f / C + 7.25;
            let e = epoque_un_signal(t, sat, None, sig, rho + saut, phase, 600_000 + 1000 * k);
            let b = decode_blocs(&enc.encode(&e, 4), t, &chans);
            let got = b[0].sats[0].signal(sig).unwrap();
            let n = enc.phase_offset_cycles(sat, sig).unwrap();
            assert!(
                (phase - got.phase.unwrap() - n as f64).abs() < 2e-3,
                "époque {k}"
            );
            let lock = got.lock_ms.unwrap();
            if k < 10 {
                assert_eq!(n, 0);
                assert!(lock >= 500_000, "époque {k} : {lock}");
            } else {
                assert!(n != 0);
                assert_eq!(*apres.get_or_insert(n), n, "un seul changement");
                assert!(lock <= 1000 * (k - 10), "époque {k} : {lock}");
                if k == 10 {
                    assert_eq!(lock, 0);
                }
                if k == 39 {
                    assert!(lock >= 24_000, "le verrouillage repart : {lock}");
                }
            }
        }
        // Le décalage vaut une milliseconde de cycles, au cycle près (recentrage).
        let n = apres.unwrap();
        // (la distance grossière est quantifiée à 1/1024 ms).
        assert!(
            (n as f64 + f * 1e-3).abs() < f * 1e-3 / 1024.0 + 10.0,
            "{n}"
        );
    }

    /// Encodage sans mémoire : la phase lointaine est émise, mais avec un verrouillage nul
    /// (le décalage n'est pas suivi d'une époque à l'autre) ; une phase absente ou non finie
    /// reste omise sans panique.
    #[test]
    fn msm7_sans_memoire_verrouillage_nul() {
        let t = Epoch::from_utc(2026, 11, 5, 12, 0, 0.0);
        let sat = Sat::new(Sys::Gps, 9);
        let sig = Signal::new(1, 'C');
        let f = frequency(sat.sys, 1, None).unwrap();
        let code = 21_000_000.0;
        let mut e = epoque_un_signal(t, sat, None, sig, code, code * f / C + 5.0e7, 90_000);
        let b = decode_blocs(&encode_msm7(&e, 4), t, &HashMap::new());
        let got = b[0].sats[0].signal(sig).unwrap();
        assert!(got.phase.is_some());
        assert_eq!(got.lock_ms, Some(0));
        for mauvais in [f64::NAN, f64::INFINITY, 1e300] {
            e.sats[0].signals[0].phase = Some(mauvais);
            let b = decode_blocs(&encode_msm7(&e, 4), t, &HashMap::new());
            let got = b[0].sats[0].signal(sig).unwrap();
            assert!(got.phase.is_none(), "{mauvais}");
            assert!(got.code.is_some());
        }
    }

    /// Drapeau « d'autres messages suivent » : posé sur tous les messages émis sauf le dernier,
    /// y compris quand le dernier message prévu ne peut pas être construit (ici un numéro de
    /// satellite hors du masque MSM) : le message précédent clôt alors l'époque, et l'assembleur
    /// la rend sans attendre.
    #[test]
    fn msm7_drapeau_de_suite_quand_le_dernier_message_echoue() {
        let t = Epoch::from_utc(2026, 11, 5, 12, 0, 0.0);
        let mut glo = sat_simple(Sys::Glonass, 3);
        glo.glo_channel = Some(-2);
        let mut chans = HashMap::new();
        chans.insert(glo.sat, -2);
        let cas: [(Vec<SatObs>, &[bool]); 4] = [
            // Cas nominal.
            (
                vec![sat_simple(Sys::Gps, 5), sat_simple(Sys::Galileo, 11)],
                &[true, false],
            ),
            // Le dernier message (Galileo, satellite 65) échoue : le GPS clôt l'époque.
            (
                vec![sat_simple(Sys::Gps, 5), sat_simple(Sys::Galileo, 65)],
                &[false],
            ),
            // Le dernier de trois échoue.
            (
                vec![
                    sat_simple(Sys::Gps, 5),
                    sat_simple(Sys::Galileo, 11),
                    sat_simple(Sys::Beidou, 65),
                ],
                &[true, false],
            ),
            // Celui du milieu échoue : le dernier émis clôt toujours.
            (
                vec![sat_simple(Sys::Gps, 5), sat_simple(Sys::Galileo, 65), glo],
                &[true, false],
            ),
        ];
        for (sats, attendu) in cas {
            let e = EpochObs {
                t,
                station_id: 1,
                sats,
            };
            let msgs = encode_msm7(&e, 1);
            let blocs = decode_blocs(&msgs, t, &chans);
            let suite: Vec<bool> = blocs.iter().map(|b| b.more).collect();
            assert_eq!(suite, attendu);
            // L'assembleur rend l'époque dès le dernier message, sans époque suivante.
            let mut a = EpochAssembler::new();
            let mut rendue = None;
            for b in blocs {
                rendue = a.push(b);
            }
            assert_eq!(rendue.map(|x| x.sats.len()), Some(attendu.len()));
        }
    }
}

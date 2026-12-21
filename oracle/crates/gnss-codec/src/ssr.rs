//! Corrections SSR (State Space Representation) : décodage et encodage complets des messages
//! RTCM 3 (1057–1068 GPS/GLONASS, 1240–1263 Galileo/QZSS/SBAS/BeiDou, 1264 VTEC, 1265–1270 biais
//! de phase) et du message propriétaire IGS SSR 4076 (v1.00, sous-types 21–127 et 201).
//!
//! Les champs par satellite ont la même disposition dans les deux familles ; les en-têtes et les
//! largeurs d'identifiants diffèrent. Les tables des indicateurs de signal (DF380–382, DF467–469
//! pour RTCM ; table 7 de l'IGS SSR) sont des données : une entrée inconnue est conservée brute.
//!
//! Résolutions : orbite radiale 0,1 mm, tangentielle/normale 0,4 mm, dérivées 0,001 et 0,004 mm/s ;
//! horloge C0 0,1 mm, C1 0,001 mm/s, C2 0,00002 mm/s² ; biais de code 0,01 m ; biais de phase
//! 0,0001 m ; horloge haute cadence 0,1 mm ; VTEC 0,005 TECU, qualité 0,05 TECU.

use crate::bits::{BitReader, BitWriter};
use crate::msm::Constellation;
use crate::sat::Signal;
use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SsrKind {
    Orbit,
    Clock,
    CodeBias,
    OrbitClock,
    Ura,
    HighRateClock,
    PhaseBias,
    Vtec,
}

/// Classement d'un message RTCM SSR standard (1057–1068, 1240–1263, 1264, 1265–1270).
pub fn rtcm_ssr_kind(msg_type: u16) -> Option<(Option<Constellation>, SsrKind)> {
    const KINDS: [SsrKind; 6] = [
        SsrKind::Orbit,
        SsrKind::Clock,
        SsrKind::CodeBias,
        SsrKind::OrbitClock,
        SsrKind::Ura,
        SsrKind::HighRateClock,
    ];
    let (c, base) = match msg_type {
        1057..=1062 => (Constellation::Gps, 1057),
        1063..=1068 => (Constellation::Glonass, 1063),
        1240..=1245 => (Constellation::Galileo, 1240),
        1246..=1251 => (Constellation::Qzss, 1246),
        1252..=1257 => (Constellation::Sbas, 1252),
        1258..=1263 => (Constellation::Beidou, 1258),
        1264 => return Some((None, SsrKind::Vtec)),
        // Biais de phase (messages provisoires RTCM, utilisés par BNC/CNES).
        1265 => return Some((Some(Constellation::Gps), SsrKind::PhaseBias)),
        1266 => return Some((Some(Constellation::Glonass), SsrKind::PhaseBias)),
        1267 => return Some((Some(Constellation::Galileo), SsrKind::PhaseBias)),
        1268 => return Some((Some(Constellation::Qzss), SsrKind::PhaseBias)),
        1269 => return Some((Some(Constellation::Sbas), SsrKind::PhaseBias)),
        1270 => return Some((Some(Constellation::Beidou), SsrKind::PhaseBias)),
        _ => return None,
    };
    Some((Some(c), KINDS[(msg_type - base) as usize]))
}

/// Numéro de message RTCM SSR pour une constellation et un type.
pub fn rtcm_ssr_msg(c: Option<Constellation>, kind: SsrKind) -> Option<u16> {
    let base = match (c, kind) {
        (None, SsrKind::Vtec) => return Some(1264),
        (Some(Constellation::Gps), SsrKind::PhaseBias) => return Some(1265),
        (Some(Constellation::Glonass), SsrKind::PhaseBias) => return Some(1266),
        (Some(Constellation::Galileo), SsrKind::PhaseBias) => return Some(1267),
        (Some(Constellation::Qzss), SsrKind::PhaseBias) => return Some(1268),
        (Some(Constellation::Sbas), SsrKind::PhaseBias) => return Some(1269),
        (Some(Constellation::Beidou), SsrKind::PhaseBias) => return Some(1270),
        (Some(Constellation::Gps), _) => 1057,
        (Some(Constellation::Glonass), _) => 1063,
        (Some(Constellation::Galileo), _) => 1240,
        (Some(Constellation::Qzss), _) => 1246,
        (Some(Constellation::Sbas), _) => 1252,
        (Some(Constellation::Beidou), _) => 1258,
        _ => return None,
    };
    let off = match kind {
        SsrKind::Orbit => 0,
        SsrKind::Clock => 1,
        SsrKind::CodeBias => 2,
        SsrKind::OrbitClock => 3,
        SsrKind::Ura => 4,
        SsrKind::HighRateClock => 5,
        _ => return None,
    };
    Some(base + off)
}

pub const IGS_SSR_MSG: u16 = 4076;

/// Classement d'un sous-type IGS SSR (IM021…IM127, IM201).
pub fn igs_ssr_kind(subtype: u8) -> Option<(Option<Constellation>, SsrKind)> {
    if subtype == 201 {
        return Some((None, SsrKind::Vtec));
    }
    let c = match subtype / 20 {
        1 => Constellation::Gps,
        2 => Constellation::Glonass,
        3 => Constellation::Galileo,
        4 => Constellation::Qzss,
        5 => Constellation::Beidou,
        6 => Constellation::Sbas,
        _ => return None,
    };
    let k = match subtype % 20 {
        1 => SsrKind::Orbit,
        2 => SsrKind::Clock,
        3 => SsrKind::OrbitClock,
        4 => SsrKind::HighRateClock,
        5 => SsrKind::CodeBias,
        6 => SsrKind::PhaseBias,
        7 => SsrKind::Ura,
        _ => return None,
    };
    Some((Some(c), k))
}

/// Sous-type IGS SSR pour une constellation et un type.
pub fn igs_ssr_subtype(c: Option<Constellation>, kind: SsrKind) -> Option<u8> {
    if kind == SsrKind::Vtec {
        return Some(201);
    }
    let base = match c? {
        Constellation::Gps => 20,
        Constellation::Glonass => 40,
        Constellation::Galileo => 60,
        Constellation::Qzss => 80,
        Constellation::Beidou => 100,
        Constellation::Sbas => 120,
        Constellation::Navic => return None,
    };
    let off = match kind {
        SsrKind::Orbit => 1,
        SsrKind::Clock => 2,
        SsrKind::OrbitClock => 3,
        SsrKind::HighRateClock => 4,
        SsrKind::CodeBias => 5,
        SsrKind::PhaseBias => 6,
        SsrKind::Ura => 7,
        SsrKind::Vtec => unreachable!(),
    };
    Some(base + off)
}

/// Intervalle de mise à jour (s) d'après l'indicateur DF391.
pub fn update_interval_s(index: u8) -> f64 {
    const T: [f64; 16] = [
        1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 240.0, 300.0, 600.0, 900.0, 1800.0, 3600.0,
        7200.0, 10800.0,
    ];
    T[(index & 15) as usize]
}

/// Indicateur DF391 le plus proche d'un intervalle en secondes.
pub fn update_interval_index(secs: f64) -> u8 {
    (0..16u8)
        .min_by(|a, b| {
            (update_interval_s(*a) - secs)
                .abs()
                .total_cmp(&(update_interval_s(*b) - secs).abs())
        })
        .unwrap_or(0)
}

/// URA SSR (DF389, 6 bits : classe sur 3 bits, valeur sur 3 bits) en mètres.
pub fn ssr_ura_m(raw: u8) -> f64 {
    let class = (raw >> 3) & 7;
    let value = raw & 7;
    if class == 7 && value == 7 {
        return 10.0; // > 5466,5 mm : inconnu
    }
    (3f64.powi(class as i32) * (1.0 + value as f64 / 4.0) - 1.0) * 1e-3
}

/// Indicateur URA le plus petit couvrant `ura_m`.
pub fn ssr_ura_index(ura_m: f64) -> u8 {
    for raw in 0..63u8 {
        if ssr_ura_m(raw) >= ura_m {
            return raw;
        }
    }
    63
}

/// Table des indicateurs de signal RTCM (DF380 GPS, DF381 GLONASS, DF382 Galileo, DF467 QZSS,
/// DF468 SBAS, DF469 BeiDou), d'après RTCM 10403.3 (recoupée avec RTKLIB et rtcm-rs pour GPS et
/// GLONASS).
pub fn rtcm_signal(c: Constellation, indicator: u8) -> Option<Signal> {
    const GPS: &[&str] = &[
        "1C", "1P", "1W", "1Y", "1M", "2C", "2D", "2S", "2L", "2X", "2P", "2W", "2Y", "2M", "5I",
        "5Q", "5X",
    ];
    const GLO: &[&str] = &[
        "1C", "1P", "2C", "2P", "4A", "4B", "6A", "6B", "3I", "3Q", "3X",
    ];
    const GAL: &[&str] = &[
        "1A", "1B", "1C", "1X", "1Z", "5I", "5Q", "5X", "7I", "7Q", "7X", "8I", "8Q", "8X", "6A",
        "6B", "6C", "6X", "6Z",
    ];
    const QZS: &[&str] = &[
        "1C", "1S", "1L", "2S", "2L", "2X", "5I", "5Q", "5X", "6S", "6L", "6X", "1X",
    ];
    const SBS: &[&str] = &["1C", "5I", "5Q", "5X"];
    const BDS: &[&str] = &["2I", "2Q", "2X", "6I", "6Q", "6X", "7I", "7Q", "7X"];
    let t = match c {
        Constellation::Gps => GPS,
        Constellation::Glonass => GLO,
        Constellation::Galileo => GAL,
        Constellation::Qzss => QZS,
        Constellation::Sbas => SBS,
        Constellation::Beidou => BDS,
        Constellation::Navic => return None,
    };
    t.get(indicator as usize).and_then(|s| Signal::parse(s))
}

pub fn rtcm_signal_indicator(c: Constellation, sig: Signal) -> Option<u8> {
    (0..32u8).find(|i| rtcm_signal(c, *i) == Some(sig))
}

/// Table 7 de l'IGS SSR v1.00 (identifiants de signal et de mode de poursuite).
pub fn igs_signal(c: Constellation, indicator: u8) -> Option<Signal> {
    const GPS: &[&str] = &[
        "1C", "1P", "1W", "1S", "1L", "1X", "2C", "2S", "2L", "2X", "2P", "2W", "", "", "5I", "5Q",
        "5X",
    ];
    const GLO: &[&str] = &[
        "1C", "1P", "2C", "2P", "4A", "4B", "4X", "6A", "6B", "6X", "3I", "3Q", "3X",
    ];
    const GAL: &[&str] = &[
        "1A", "1B", "1C", "1X", "1Z", "5I", "5Q", "5X", "7I", "7Q", "7X", "8I", "8Q", "8X", "6A",
        "6B", "6C", "6X", "6Z",
    ];
    const QZS: &[&str] = &[
        "1C", "1S", "1L", "2S", "2L", "2X", "5I", "5Q", "5X", "6S", "6L", "6X", "1X", "1Z", "5D",
        "5P", "5Z", "6E", "6Z",
    ];
    const SBS: &[&str] = &["1C", "5I", "5Q", "5X"];
    const BDS: &[&str] = &[
        "2I", "2Q", "2X", "6I", "6Q", "6X", "7I", "7Q", "7X", "1D", "1P", "1X", "5D", "5P", "5X",
        "1A", "6D", "6P", "6Z", "7D", "7P", "7Z", "8D", "8P", "8X",
    ];
    let t = match c {
        Constellation::Gps => GPS,
        Constellation::Glonass => GLO,
        Constellation::Galileo => GAL,
        Constellation::Qzss => QZS,
        Constellation::Sbas => SBS,
        Constellation::Beidou => BDS,
        Constellation::Navic => return None,
    };
    t.get(indicator as usize).and_then(|s| Signal::parse(s))
}

pub fn igs_signal_indicator(c: Constellation, sig: Signal) -> Option<u8> {
    (0..32u8).find(|i| igs_signal(c, *i) == Some(sig))
}

/// Format d'origine d'un message SSR.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SsrFormat {
    Rtcm,
    /// IGS SSR 4076, avec la version du format (3 bits).
    Igs {
        version: u8,
    },
}

/// En-tête commun des messages SSR (RTCM et IGS).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SsrHeader {
    pub format: SsrFormat,
    pub kind: SsrKind,
    pub constellation: Option<Constellation>,
    /// Époque SSR : secondes dans la semaine GPS, sauf RTCM GLONASS (secondes dans le jour,
    /// 17 bits) ; `epoch_is_tod` le signale. BeiDou RTCM : secondes BDT selon le standard.
    pub epoch_s: u32,
    pub epoch_is_tod: bool,
    pub update_interval: u8,
    pub multiple_message: bool,
    /// Repère (orbite et orbite+horloge seulement) : faux = global ITRF, vrai = régional.
    pub regional_crs: Option<bool>,
    pub iod_ssr: u8,
    pub provider_id: u16,
    pub solution_id: u8,
    /// Indicateurs de cohérence (biais de phase seulement).
    pub dispersive_bias_consistency: Option<bool>,
    pub mw_consistency: Option<bool>,
}

impl SsrHeader {
    pub fn update_interval_s(&self) -> f64 {
        update_interval_s(self.update_interval)
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct OrbitCorr {
    /// Numéro de satellite au sens RINEX (G 1–32, R 1–24, E 1–36, C 1–63, J 1–10, S 20–58).
    pub prn: u8,
    /// IODE/IODnav/tb tel que transmis (largeur selon le format et la constellation).
    pub iod: u32,
    /// Champ IOD supplémentaire (RTCM BeiDou et SBAS : 24 bits).
    pub iod_extra: Option<u32>,
    /// Mètres (radial, tangentiel, normal) et m/s.
    pub radial: f64,
    pub along: f64,
    pub cross: f64,
    pub dot_radial: f64,
    pub dot_along: f64,
    pub dot_cross: f64,
}

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct ClockCorr {
    pub prn: u8,
    /// Mètres, m/s, m/s².
    pub c0: f64,
    pub c1: f64,
    pub c2: f64,
}

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct CodeBias {
    pub indicator: u8,
    pub signal: Option<Signal>,
    /// Mètres, à ajouter à la pseudodistance (convention RTCM/IGS).
    pub bias: f64,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct CodeBiasEntry {
    pub prn: u8,
    pub biases: Vec<CodeBias>,
}

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct PhaseBias {
    pub indicator: u8,
    pub signal: Option<Signal>,
    pub integer_indicator: bool,
    pub wl_integer_indicator: u8,
    pub discontinuity_counter: u8,
    /// Mètres, à ajouter à la phase (convention IGS).
    pub bias: f64,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct PhaseBiasEntry {
    pub prn: u8,
    /// Degrés et degrés/s.
    pub yaw_deg: f64,
    pub yaw_rate_deg_s: f64,
    pub biases: Vec<PhaseBias>,
}

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct UraEntry {
    pub prn: u8,
    pub ura_raw: u8,
    pub ura_m: f64,
}

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct HighRateClock {
    pub prn: u8,
    /// Mètres.
    pub dclk: f64,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct VtecLayer {
    pub height_km: f64,
    pub degree: u8,
    pub order: u8,
    /// `cos[n][m]`, n = 0..=degree, m = 0..=min(n, order) (TECU).
    pub cos: Vec<Vec<f64>>,
    /// `sin[n][m]`, n = 1..=degree, m = 1..=min(n, order) ; indexé `sin[n][m]` avec des zéros
    /// pour m = 0 et n = 0 afin de garder la même forme que `cos`.
    pub sin: Vec<Vec<f64>>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Vtec {
    pub quality_tecu: f64,
    pub layers: Vec<VtecLayer>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub enum SsrBody {
    Orbit(Vec<OrbitCorr>),
    Clock(Vec<ClockCorr>),
    OrbitClock(Vec<(OrbitCorr, ClockCorr)>),
    CodeBias(Vec<CodeBiasEntry>),
    PhaseBias(Vec<PhaseBiasEntry>),
    Ura(Vec<UraEntry>),
    HighRateClock(Vec<HighRateClock>),
    Vtec(Vtec),
}

impl SsrBody {
    pub fn kind(&self) -> SsrKind {
        match self {
            SsrBody::Orbit(_) => SsrKind::Orbit,
            SsrBody::Clock(_) => SsrKind::Clock,
            SsrBody::OrbitClock(_) => SsrKind::OrbitClock,
            SsrBody::CodeBias(_) => SsrKind::CodeBias,
            SsrBody::PhaseBias(_) => SsrKind::PhaseBias,
            SsrBody::Ura(_) => SsrKind::Ura,
            SsrBody::HighRateClock(_) => SsrKind::HighRateClock,
            SsrBody::Vtec(_) => SsrKind::Vtec,
        }
    }

    pub fn n_satellites(&self) -> usize {
        match self {
            SsrBody::Orbit(v) => v.len(),
            SsrBody::Clock(v) => v.len(),
            SsrBody::OrbitClock(v) => v.len(),
            SsrBody::CodeBias(v) => v.len(),
            SsrBody::PhaseBias(v) => v.len(),
            SsrBody::Ura(v) => v.len(),
            SsrBody::HighRateClock(v) => v.len(),
            SsrBody::Vtec(_) => 0,
        }
    }

    /// Corps réduit aux satellites d'indices `idx` (dans cet ordre) ; VTEC inchangé.
    pub fn select(&self, idx: &[usize]) -> SsrBody {
        fn pick<T: Clone>(v: &[T], idx: &[usize]) -> Vec<T> {
            idx.iter().filter_map(|&i| v.get(i).cloned()).collect()
        }
        match self {
            SsrBody::Orbit(v) => SsrBody::Orbit(pick(v, idx)),
            SsrBody::Clock(v) => SsrBody::Clock(pick(v, idx)),
            SsrBody::OrbitClock(v) => SsrBody::OrbitClock(pick(v, idx)),
            SsrBody::CodeBias(v) => SsrBody::CodeBias(pick(v, idx)),
            SsrBody::PhaseBias(v) => SsrBody::PhaseBias(pick(v, idx)),
            SsrBody::Ura(v) => SsrBody::Ura(pick(v, idx)),
            SsrBody::HighRateClock(v) => SsrBody::HighRateClock(pick(v, idx)),
            SsrBody::Vtec(v) => SsrBody::Vtec(v.clone()),
        }
    }

    /// Numéro du satellite d'indice `i`.
    pub fn prn_at(&self, i: usize) -> Option<u8> {
        match self {
            SsrBody::Orbit(v) => v.get(i).map(|x| x.prn),
            SsrBody::Clock(v) => v.get(i).map(|x| x.prn),
            SsrBody::OrbitClock(v) => v.get(i).map(|x| x.0.prn),
            SsrBody::CodeBias(v) => v.get(i).map(|x| x.prn),
            SsrBody::PhaseBias(v) => v.get(i).map(|x| x.prn),
            SsrBody::Ura(v) => v.get(i).map(|x| x.prn),
            SsrBody::HighRateClock(v) => v.get(i).map(|x| x.prn),
            SsrBody::Vtec(_) => None,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct SsrMessage {
    pub header: SsrHeader,
    pub body: SsrBody,
}

// ---------------------------------------------------------------------------------------------
// Largeurs des identifiants par satellite.

/// Largeur du nombre de satellites (DF387) dans les messages RTCM : 4 bits pour QZSS
/// (RTKLIB, MRTKLIB, échantillons JAXA), 6 bits pour les autres constellations.
fn rtcm_nsat_bits(c: Constellation) -> usize {
    if c == Constellation::Qzss {
        4
    } else {
        6
    }
}

/// (bits de l'identifiant, bits de l'IOD, bits IOD supplémentaires) pour les messages RTCM.
fn rtcm_sat_widths(c: Constellation) -> (usize, usize, usize) {
    match c {
        Constellation::Gps => (6, 8, 0),
        Constellation::Glonass => (5, 8, 0),
        Constellation::Galileo => (6, 10, 0),
        Constellation::Qzss => (4, 8, 0),
        Constellation::Sbas => (6, 9, 24),
        Constellation::Beidou => (6, 10, 24),
        Constellation::Navic => (6, 8, 0),
    }
}

/// Numéro RINEX ↔ identifiant transmis (RTCM : QZSS 1–10, SBAS 0–38 = PRN − 120).
fn rtcm_prn_from_id(c: Constellation, id: u32) -> u8 {
    match c {
        Constellation::Sbas => (id + 20) as u8,
        _ => id as u8,
    }
}
fn rtcm_id_from_prn(c: Constellation, prn: u8) -> u32 {
    match c {
        Constellation::Sbas => prn.saturating_sub(20) as u32,
        _ => prn as u32,
    }
}
/// IGS SSR : identifiant sur 6 bits pour toutes les constellations, SBAS = PRN − 119 (comme MSM).
fn igs_prn_from_id(c: Constellation, id: u32) -> u8 {
    match c {
        Constellation::Sbas => (id + 19) as u8,
        _ => id as u8,
    }
}
fn igs_id_from_prn(c: Constellation, prn: u8) -> u32 {
    match c {
        Constellation::Sbas => prn.saturating_sub(19) as u32,
        _ => prn as u32,
    }
}

// ---------------------------------------------------------------------------------------------
// Décodage

fn read_orbit_fields(
    r: &mut BitReader,
    prn: u8,
    iod: u32,
    iod_extra: Option<u32>,
) -> Option<OrbitCorr> {
    Some(OrbitCorr {
        prn,
        iod,
        iod_extra,
        radial: r.i(22)? as f64 * 1e-4,
        along: r.i(20)? as f64 * 4e-4,
        cross: r.i(20)? as f64 * 4e-4,
        dot_radial: r.i(21)? as f64 * 1e-6,
        dot_along: r.i(19)? as f64 * 4e-6,
        dot_cross: r.i(19)? as f64 * 4e-6,
    })
}

fn read_clock_fields(r: &mut BitReader, prn: u8) -> Option<ClockCorr> {
    Some(ClockCorr {
        prn,
        c0: r.i(22)? as f64 * 1e-4,
        c1: r.i(21)? as f64 * 1e-6,
        c2: r.i(27)? as f64 * 2e-8,
    })
}

fn read_code_biases(
    r: &mut BitReader,
    prn: u8,
    lookup: &dyn Fn(u8) -> Option<Signal>,
) -> Option<CodeBiasEntry> {
    let n = r.u(5)? as usize;
    let mut biases = Vec::with_capacity(n);
    for _ in 0..n {
        let indicator = r.u(5)? as u8;
        let bias = r.i(14)? as f64 * 0.01;
        biases.push(CodeBias {
            indicator,
            signal: lookup(indicator),
            bias,
        });
    }
    Some(CodeBiasEntry { prn, biases })
}

fn read_phase_biases(
    r: &mut BitReader,
    prn: u8,
    lookup: &dyn Fn(u8) -> Option<Signal>,
) -> Option<PhaseBiasEntry> {
    let n = r.u(5)? as usize;
    let yaw_deg = r.u(9)? as f64 / 256.0 * 180.0;
    let yaw_rate_deg_s = r.i(8)? as f64 / 8192.0 * 180.0;
    let mut biases = Vec::with_capacity(n);
    for _ in 0..n {
        let indicator = r.u(5)? as u8;
        let integer_indicator = r.bool()?;
        let wl_integer_indicator = r.u(2)? as u8;
        let discontinuity_counter = r.u(4)? as u8;
        let bias = r.i(20)? as f64 * 1e-4;
        biases.push(PhaseBias {
            indicator,
            signal: lookup(indicator),
            integer_indicator,
            wl_integer_indicator,
            discontinuity_counter,
            bias,
        });
    }
    Some(PhaseBiasEntry {
        prn,
        yaw_deg,
        yaw_rate_deg_s,
        biases,
    })
}

fn read_vtec(r: &mut BitReader) -> Option<Vtec> {
    let quality_tecu = r.u(9)? as f64 * 0.05;
    let n_layers = r.u(2)? as usize + 1;
    let mut layers = Vec::with_capacity(n_layers);
    for _ in 0..n_layers {
        let height_km = r.u(8)? as f64 * 10.0;
        let degree = r.u(4)? as u8 + 1;
        let order = r.u(4)? as u8 + 1;
        let (n, m) = (degree as usize, order as usize);
        let mut cos = vec![vec![0.0; m + 1]; n + 1];
        let mut sin = vec![vec![0.0; m + 1]; n + 1];
        for (ni, row) in cos.iter_mut().enumerate() {
            for v in row.iter_mut().take(ni.min(m) + 1) {
                *v = r.i(16)? as f64 * 0.005;
            }
        }
        for (ni, row) in sin.iter_mut().enumerate().skip(1) {
            for v in row.iter_mut().take(ni.min(m) + 1).skip(1) {
                *v = r.i(16)? as f64 * 0.005;
            }
        }
        layers.push(VtecLayer {
            height_km,
            degree,
            order,
            cos,
            sin,
        });
    }
    Some(Vtec {
        quality_tecu,
        layers,
    })
}

/// Corps d'un message, les identifiants de satellite étant convertis par `prn_of`.
#[allow(clippy::too_many_arguments)]
fn read_body(
    r: &mut BitReader,
    kind: SsrKind,
    n_sat: usize,
    id_bits: usize,
    iod_bits: usize,
    iod_extra_bits: usize,
    prn_of: &dyn Fn(u32) -> u8,
    lookup: &dyn Fn(u8) -> Option<Signal>,
) -> Option<SsrBody> {
    Some(match kind {
        SsrKind::Vtec => SsrBody::Vtec(read_vtec(r)?),
        SsrKind::Orbit => {
            let mut v = Vec::with_capacity(n_sat);
            for _ in 0..n_sat {
                let prn = prn_of(r.u(id_bits)? as u32);
                let iod = r.u(iod_bits)? as u32;
                let extra = (iod_extra_bits > 0)
                    .then(|| r.u(iod_extra_bits))
                    .flatten()
                    .map(|x| x as u32);
                if iod_extra_bits > 0 && extra.is_none() {
                    return None;
                }
                v.push(read_orbit_fields(r, prn, iod, extra)?);
            }
            SsrBody::Orbit(v)
        }
        SsrKind::OrbitClock => {
            let mut v = Vec::with_capacity(n_sat);
            for _ in 0..n_sat {
                let prn = prn_of(r.u(id_bits)? as u32);
                let iod = r.u(iod_bits)? as u32;
                let extra = (iod_extra_bits > 0)
                    .then(|| r.u(iod_extra_bits))
                    .flatten()
                    .map(|x| x as u32);
                if iod_extra_bits > 0 && extra.is_none() {
                    return None;
                }
                let o = read_orbit_fields(r, prn, iod, extra)?;
                let c = read_clock_fields(r, prn)?;
                v.push((o, c));
            }
            SsrBody::OrbitClock(v)
        }
        SsrKind::Clock => {
            let mut v = Vec::with_capacity(n_sat);
            for _ in 0..n_sat {
                let prn = prn_of(r.u(id_bits)? as u32);
                v.push(read_clock_fields(r, prn)?);
            }
            SsrBody::Clock(v)
        }
        SsrKind::CodeBias => {
            let mut v = Vec::with_capacity(n_sat);
            for _ in 0..n_sat {
                let prn = prn_of(r.u(id_bits)? as u32);
                v.push(read_code_biases(r, prn, lookup)?);
            }
            SsrBody::CodeBias(v)
        }
        SsrKind::PhaseBias => {
            let mut v = Vec::with_capacity(n_sat);
            for _ in 0..n_sat {
                let prn = prn_of(r.u(id_bits)? as u32);
                v.push(read_phase_biases(r, prn, lookup)?);
            }
            SsrBody::PhaseBias(v)
        }
        SsrKind::Ura => {
            let mut v = Vec::with_capacity(n_sat);
            for _ in 0..n_sat {
                let prn = prn_of(r.u(id_bits)? as u32);
                let ura_raw = r.u(6)? as u8;
                v.push(UraEntry {
                    prn,
                    ura_raw,
                    ura_m: ssr_ura_m(ura_raw),
                });
            }
            SsrBody::Ura(v)
        }
        SsrKind::HighRateClock => {
            let mut v = Vec::with_capacity(n_sat);
            for _ in 0..n_sat {
                let prn = prn_of(r.u(id_bits)? as u32);
                v.push(HighRateClock {
                    prn,
                    dclk: r.i(22)? as f64 * 1e-4,
                });
            }
            SsrBody::HighRateClock(v)
        }
    })
}

/// Décode une charge utile RTCM (sans tramage) : message RTCM SSR ou IGS SSR 4076.
pub fn decode_ssr(payload: &[u8]) -> Option<SsrMessage> {
    let mut r = BitReader::new(payload);
    let msg_type = r.u(12)? as u16;
    if msg_type == IGS_SSR_MSG {
        return decode_igs(&mut r);
    }
    let (c, kind) = rtcm_ssr_kind(msg_type)?;
    let epoch_is_tod = c == Some(Constellation::Glonass);
    let epoch_s = r.u(if epoch_is_tod { 17 } else { 20 })? as u32;
    let update_interval = r.u(4)? as u8;
    let multiple_message = r.bool()?;
    let regional_crs = if matches!(kind, SsrKind::Orbit | SsrKind::OrbitClock) {
        Some(r.bool()?)
    } else {
        None
    };
    let iod_ssr = r.u(4)? as u8;
    let provider_id = r.u(16)? as u16;
    let solution_id = r.u(4)? as u8;
    let (dispersive_bias_consistency, mw_consistency) = if kind == SsrKind::PhaseBias {
        (Some(r.bool()?), Some(r.bool()?))
    } else {
        (None, None)
    };
    let header = SsrHeader {
        format: SsrFormat::Rtcm,
        kind,
        constellation: c,
        epoch_s,
        epoch_is_tod,
        update_interval,
        multiple_message,
        regional_crs,
        iod_ssr,
        provider_id,
        solution_id,
        dispersive_bias_consistency,
        mw_consistency,
    };
    let body = if kind == SsrKind::Vtec {
        SsrBody::Vtec(read_vtec(&mut r)?)
    } else {
        let c = c?;
        let n_sat = r.u(rtcm_nsat_bits(c))? as usize;
        let (id_bits, iod_bits, extra_bits) = rtcm_sat_widths(c);
        read_body(
            &mut r,
            kind,
            n_sat,
            id_bits,
            iod_bits,
            extra_bits,
            &|id| rtcm_prn_from_id(c, id),
            &|i| rtcm_signal(c, i),
        )?
    };
    Some(SsrMessage { header, body })
}

fn decode_igs(r: &mut BitReader) -> Option<SsrMessage> {
    let version = r.u(3)? as u8;
    let subtype = r.u(8)? as u8;
    let (c, kind) = igs_ssr_kind(subtype)?;
    let epoch_s = r.u(20)? as u32;
    let update_interval = r.u(4)? as u8;
    let multiple_message = r.bool()?;
    let regional_crs = if matches!(kind, SsrKind::Orbit | SsrKind::OrbitClock) {
        Some(r.bool()?)
    } else {
        None
    };
    let iod_ssr = r.u(4)? as u8;
    let provider_id = r.u(16)? as u16;
    let solution_id = r.u(4)? as u8;
    let (dispersive_bias_consistency, mw_consistency) = if kind == SsrKind::PhaseBias {
        (Some(r.bool()?), Some(r.bool()?))
    } else {
        (None, None)
    };
    let header = SsrHeader {
        format: SsrFormat::Igs { version },
        kind,
        constellation: c,
        epoch_s,
        epoch_is_tod: false,
        update_interval,
        multiple_message,
        regional_crs,
        iod_ssr,
        provider_id,
        solution_id,
        dispersive_bias_consistency,
        mw_consistency,
    };
    let body = if kind == SsrKind::Vtec {
        SsrBody::Vtec(read_vtec(r)?)
    } else {
        let c = c?;
        let n_sat = r.u(6)? as usize;
        read_body(
            r,
            kind,
            n_sat,
            6,
            8,
            0,
            &|id| igs_prn_from_id(c, id),
            &|i| igs_signal(c, i),
        )?
    };
    Some(SsrMessage { header, body })
}

// ---------------------------------------------------------------------------------------------
// Encodage
//
// Aucune valeur n'est repliée dans son champ : une valeur hors plage (correction démesurée,
// IOD trop large, trop de satellites) rend une erreur [`SsrEncodeError`] au lieu d'un message
// faux mais valide en apparence. Les encodeurs de base ([`encode_ssr_rtcm`], [`encode_ssr_igs`])
// refusent le message entier ; les variantes découpées ([`encode_ssr_rtcm_split`],
// [`encode_ssr_igs_split`]) écartent le satellite fautif (compté dans `skipped`) et découpent le
// reste en messages cohérents (compteur = satellites écrits, trame ≤ 1 023 octets, drapeau
// « d'autres messages suivent » sur tous sauf le dernier) : c'est l'interface des émetteurs.

/// Erreur d'encodage SSR.
#[derive(Debug, Clone, PartialEq, thiserror::Error)]
pub enum SsrEncodeError {
    /// Type de message inexistant pour cette constellation dans ce format.
    #[error("type SSR non encodable dans ce format")]
    Unsupported,
    /// Champ d'en-tête (ou de VTEC) hors de sa largeur.
    #[error("champ « {field} » hors plage : {value}")]
    Header { field: &'static str, value: f64 },
    /// Valeur d'un satellite hors de la plage de son champ.
    #[error("satellite {prn} : champ « {field} » hors plage : {value}")]
    OutOfRange {
        prn: u8,
        field: &'static str,
        value: f64,
    },
    /// Plus de satellites que le compteur du message n'en tient.
    #[error("{n} satellites pour un compteur de {max} au plus")]
    TooManySatellites { n: usize, max: usize },
    /// Un seul satellite dépasse déjà la trame RTCM.
    #[error("satellite {prn} : message de {len} octets, trop long pour une trame")]
    TooLong { prn: u8, len: usize },
}

impl SsrEncodeError {
    /// Satellite en cause, quand l'erreur ne concerne que lui (il peut être écarté).
    pub fn satellite(&self) -> Option<u8> {
        match self {
            SsrEncodeError::OutOfRange { prn, .. } | SsrEncodeError::TooLong { prn, .. } => {
                Some(*prn)
            }
            _ => None,
        }
    }
}

type EncResult = Result<(), SsrEncodeError>;

/// Entier non signé sur `n` bits, refusé au-delà.
fn put_u(w: &mut BitWriter, v: u64, n: usize, err: impl FnOnce() -> SsrEncodeError) -> EncResult {
    if n < 64 && v >> n != 0 {
        return Err(err());
    }
    w.u(v, n);
    Ok(())
}

/// Valeur `x` en multiples de `lsb` sur `n` bits signés, dans ±(2^(n−1) − 1) (bornes symétriques
/// des champs SSR) ; refusée au-delà ou non finie.
fn put_scaled(
    w: &mut BitWriter,
    x: f64,
    lsb: f64,
    n: usize,
    prn: u8,
    field: &'static str,
) -> EncResult {
    let q = (x / lsb).round();
    let lim = ((1i64 << (n - 1)) - 1) as f64;
    if !q.is_finite() || q.abs() > lim {
        return Err(SsrEncodeError::OutOfRange {
            prn,
            field,
            value: x,
        });
    }
    w.i(q as i64, n);
    Ok(())
}

fn write_orbit_fields(w: &mut BitWriter, o: &OrbitCorr) -> EncResult {
    put_scaled(w, o.radial, 1e-4, 22, o.prn, "radial")?;
    put_scaled(w, o.along, 4e-4, 20, o.prn, "tangentiel")?;
    put_scaled(w, o.cross, 4e-4, 20, o.prn, "normal")?;
    put_scaled(w, o.dot_radial, 1e-6, 21, o.prn, "vitesse radiale")?;
    put_scaled(w, o.dot_along, 4e-6, 19, o.prn, "vitesse tangentielle")?;
    put_scaled(w, o.dot_cross, 4e-6, 19, o.prn, "vitesse normale")
}

fn write_clock_fields(w: &mut BitWriter, c: &ClockCorr) -> EncResult {
    put_scaled(w, c.c0, 1e-4, 22, c.prn, "horloge C0")?;
    put_scaled(w, c.c1, 1e-6, 21, c.prn, "horloge C1")?;
    put_scaled(w, c.c2, 2e-8, 27, c.prn, "horloge C2")
}

fn vtec_err(field: &'static str, value: f64) -> SsrEncodeError {
    SsrEncodeError::Header { field, value }
}

fn write_vtec(w: &mut BitWriter, v: &Vtec) -> EncResult {
    // Indicateur de qualité : la valeur maximale signifie « au-delà », la saturer est juste.
    w.u((v.quality_tecu / 0.05).round().clamp(0.0, 511.0) as u64, 9);
    if !(1..=4).contains(&v.layers.len()) {
        return Err(vtec_err("couches VTEC", v.layers.len() as f64));
    }
    w.u((v.layers.len() - 1) as u64, 2);
    for l in &v.layers {
        let h = (l.height_km / 10.0).round();
        if !(0.0..=255.0).contains(&h) {
            return Err(vtec_err("hauteur VTEC", l.height_km));
        }
        w.u(h as u64, 8);
        for (field, x) in [("degré VTEC", l.degree), ("ordre VTEC", l.order)] {
            if !(1..=16).contains(&x) {
                return Err(vtec_err(field, x as f64));
            }
            w.u((x - 1) as u64, 4);
        }
        let (n, m) = (l.degree as usize, l.order as usize);
        let coef = |t: &Vec<Vec<f64>>, ni: usize, mi: usize| {
            t.get(ni).and_then(|r| r.get(mi)).copied().unwrap_or(0.0)
        };
        let put = |w: &mut BitWriter, c: f64| {
            let q = (c / 0.005).round();
            if !q.is_finite() || q.abs() > 32_767.0 {
                return Err(vtec_err("coefficient VTEC", c));
            }
            w.i(q as i64, 16);
            Ok(())
        };
        for ni in 0..=n {
            for mi in 0..=ni.min(m) {
                put(w, coef(&l.cos, ni, mi))?;
            }
        }
        for ni in 1..=n {
            for mi in 1..=ni.min(m) {
                put(w, coef(&l.sin, ni, mi))?;
            }
        }
    }
    Ok(())
}

/// Largeurs des champs propres à chaque satellite d'un format.
struct SatFields<'a> {
    id_bits: usize,
    iod_bits: usize,
    iod_extra_bits: usize,
    id_of: &'a dyn Fn(u8) -> u32,
    indicator_of: &'a dyn Fn(Signal) -> Option<u8>,
}

impl SatFields<'_> {
    fn id(&self, w: &mut BitWriter, prn: u8) -> EncResult {
        put_u(w, (self.id_of)(prn) as u64, self.id_bits, || {
            SsrEncodeError::OutOfRange {
                prn,
                field: "identifiant",
                value: prn as f64,
            }
        })
    }

    fn iod(&self, w: &mut BitWriter, o: &OrbitCorr) -> EncResult {
        let prn = o.prn;
        put_u(w, o.iod as u64, self.iod_bits, || {
            SsrEncodeError::OutOfRange {
                prn,
                field: "IOD",
                value: o.iod as f64,
            }
        })?;
        if self.iod_extra_bits > 0 {
            let x = o.iod_extra.unwrap_or(0);
            put_u(w, x as u64, self.iod_extra_bits, || {
                SsrEncodeError::OutOfRange {
                    prn,
                    field: "IOD supplémentaire",
                    value: x as f64,
                }
            })?;
        }
        Ok(())
    }

    fn signal(
        &self,
        w: &mut BitWriter,
        prn: u8,
        indicator: u8,
        signal: Option<Signal>,
    ) -> EncResult {
        let i = signal.and_then(self.indicator_of).unwrap_or(indicator);
        put_u(w, i as u64, 5, || SsrEncodeError::OutOfRange {
            prn,
            field: "signal",
            value: i as f64,
        })
    }

    fn n_biases(&self, w: &mut BitWriter, prn: u8, n: usize) -> EncResult {
        put_u(w, n as u64, 5, || SsrEncodeError::OutOfRange {
            prn,
            field: "nombre de biais",
            value: n as f64,
        })
    }
}

/// Écrit le corps (tous les satellites, ou aucun en cas d'erreur).
fn write_body(w: &mut BitWriter, body: &SsrBody, f: &SatFields) -> EncResult {
    match body {
        SsrBody::Vtec(v) => write_vtec(w, v)?,
        SsrBody::Orbit(v) => {
            for o in v {
                f.id(w, o.prn)?;
                f.iod(w, o)?;
                write_orbit_fields(w, o)?;
            }
        }
        SsrBody::OrbitClock(v) => {
            for (o, c) in v {
                f.id(w, o.prn)?;
                f.iod(w, o)?;
                write_orbit_fields(w, o)?;
                write_clock_fields(w, c)?;
            }
        }
        SsrBody::Clock(v) => {
            for c in v {
                f.id(w, c.prn)?;
                write_clock_fields(w, c)?;
            }
        }
        SsrBody::CodeBias(v) => {
            for e in v {
                f.id(w, e.prn)?;
                f.n_biases(w, e.prn, e.biases.len())?;
                for b in &e.biases {
                    f.signal(w, e.prn, b.indicator, b.signal)?;
                    put_scaled(w, b.bias, 0.01, 14, e.prn, "biais de code")?;
                }
            }
        }
        SsrBody::PhaseBias(v) => {
            for e in v {
                f.id(w, e.prn)?;
                f.n_biases(w, e.prn, e.biases.len())?;
                // Angle : le repli sur [0°, 360°) est exact (512 pas de 360/512°).
                let yaw = (e.yaw_deg / 180.0 * 256.0).round();
                if !yaw.is_finite() {
                    return Err(SsrEncodeError::OutOfRange {
                        prn: e.prn,
                        field: "lacet",
                        value: e.yaw_deg,
                    });
                }
                w.u((yaw as i64).rem_euclid(512) as u64, 9);
                put_scaled(
                    w,
                    e.yaw_rate_deg_s,
                    180.0 / 8192.0,
                    8,
                    e.prn,
                    "vitesse de lacet",
                )?;
                for b in &e.biases {
                    f.signal(w, e.prn, b.indicator, b.signal)?;
                    w.bool(b.integer_indicator);
                    let wl = b.wl_integer_indicator;
                    put_u(w, wl as u64, 2, || SsrEncodeError::OutOfRange {
                        prn: e.prn,
                        field: "indicateur entier large voie",
                        value: wl as f64,
                    })?;
                    // Compteur de discontinuité : cyclique par définition (modulo 16).
                    w.u(b.discontinuity_counter as u64 & 15, 4);
                    put_scaled(w, b.bias, 1e-4, 20, e.prn, "biais de phase")?;
                }
            }
        }
        SsrBody::Ura(v) => {
            for e in v {
                f.id(w, e.prn)?;
                put_u(w, e.ura_raw as u64, 6, || SsrEncodeError::OutOfRange {
                    prn: e.prn,
                    field: "URA",
                    value: e.ura_raw as f64,
                })?;
            }
        }
        SsrBody::HighRateClock(v) => {
            for e in v {
                f.id(w, e.prn)?;
                put_scaled(w, e.dclk, 1e-4, 22, e.prn, "horloge haute cadence")?;
            }
        }
    }
    Ok(())
}

fn header_u(w: &mut BitWriter, v: u64, n: usize, field: &'static str) -> EncResult {
    put_u(w, v, n, || SsrEncodeError::Header {
        field,
        value: v as f64,
    })
}

/// Champs d'en-tête communs après le numéro (RTCM) ou le sous-type (IGS).
fn write_header_tail(
    w: &mut BitWriter,
    h: &SsrHeader,
    kind: SsrKind,
    epoch_bits: usize,
) -> EncResult {
    header_u(w, h.epoch_s as u64, epoch_bits, "époque")?;
    header_u(w, h.update_interval as u64, 4, "intervalle de mise à jour")?;
    w.bool(h.multiple_message);
    if matches!(kind, SsrKind::Orbit | SsrKind::OrbitClock) {
        w.bool(h.regional_crs.unwrap_or(false));
    }
    header_u(w, h.iod_ssr as u64, 4, "IOD SSR")?;
    w.u(h.provider_id as u64, 16);
    header_u(w, h.solution_id as u64, 4, "identifiant de solution")?;
    if kind == SsrKind::PhaseBias {
        w.bool(h.dispersive_bias_consistency.unwrap_or(false));
        w.bool(h.mw_consistency.unwrap_or(false));
    }
    Ok(())
}

/// Nombre de satellites sur `bits` bits, puis le corps : le compteur est toujours celui des
/// satellites écrits.
fn write_counted_body(w: &mut BitWriter, body: &SsrBody, bits: usize, f: &SatFields) -> EncResult {
    let n = body.n_satellites();
    let max = (1usize << bits) - 1;
    if n > max {
        return Err(SsrEncodeError::TooManySatellites { n, max });
    }
    w.u(n as u64, bits);
    write_body(w, body, f)
}

/// Encode en message RTCM SSR (charge utile sans tramage). Erreur si le type n'existe pas en
/// RTCM pour cette constellation ou si une valeur sort de son champ (voir l'en-tête de section).
pub fn encode_ssr_rtcm(m: &SsrMessage) -> Result<Vec<u8>, SsrEncodeError> {
    let h = &m.header;
    let kind = m.body.kind();
    let msg = rtcm_ssr_msg(h.constellation, kind).ok_or(SsrEncodeError::Unsupported)?;
    let mut w = BitWriter::new();
    w.u(msg as u64, 12);
    let tod = h.constellation == Some(Constellation::Glonass);
    write_header_tail(&mut w, h, kind, if tod { 17 } else { 20 })?;
    match (&m.body, h.constellation) {
        (SsrBody::Vtec(v), _) => write_vtec(&mut w, v)?,
        (body, Some(c)) => {
            let (id_bits, iod_bits, iod_extra_bits) = rtcm_sat_widths(c);
            let f = SatFields {
                id_bits,
                iod_bits,
                iod_extra_bits,
                id_of: &|prn| rtcm_id_from_prn(c, prn),
                indicator_of: &|s| rtcm_signal_indicator(c, s),
            };
            write_counted_body(&mut w, body, rtcm_nsat_bits(c), &f)?;
        }
        (_, None) => return Err(SsrEncodeError::Unsupported),
    }
    Ok(w.into_bytes())
}

/// Encode en message IGS SSR 4076 (charge utile sans tramage). Erreur comme
/// [`encode_ssr_rtcm`].
pub fn encode_ssr_igs(m: &SsrMessage) -> Result<Vec<u8>, SsrEncodeError> {
    let h = &m.header;
    let kind = m.body.kind();
    let subtype = igs_ssr_subtype(h.constellation, kind).ok_or(SsrEncodeError::Unsupported)?;
    let version = match h.format {
        SsrFormat::Igs { version } => version,
        SsrFormat::Rtcm => 1,
    };
    let mut w = BitWriter::new();
    w.u(IGS_SSR_MSG as u64, 12);
    header_u(&mut w, version as u64, 3, "version IGS SSR")?;
    w.u(subtype as u64, 8);
    write_header_tail(&mut w, h, kind, 20)?;
    match (&m.body, h.constellation) {
        (SsrBody::Vtec(v), _) => write_vtec(&mut w, v)?,
        (body, Some(c)) => {
            let f = SatFields {
                id_bits: 6,
                iod_bits: 8,
                iod_extra_bits: 0,
                id_of: &|prn| igs_id_from_prn(c, prn),
                indicator_of: &|s| igs_signal_indicator(c, s),
            };
            write_counted_body(&mut w, body, 6, &f)?;
        }
        (_, None) => return Err(SsrEncodeError::Unsupported),
    }
    Ok(w.into_bytes())
}

/// Résultat d'un encodage découpé.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct SsrEncoded {
    /// Charges utiles, chacune ≤ 1 023 octets, dans l'ordre des satellites.
    pub payloads: Vec<Vec<u8>>,
    /// Satellites écartés (valeur hors plage), avec la raison.
    pub skipped: Vec<SsrEncodeError>,
    /// Erreur qui empêche tout le message (type inconnu, en-tête ou VTEC hors plage).
    pub error: Option<SsrEncodeError>,
}

impl SsrEncoded {
    /// Trames RTCM 3 de toutes les charges, bout à bout (chacune tient dans une trame).
    pub fn frames(&self) -> Vec<u8> {
        self.payloads
            .iter()
            .filter_map(|p| crate::frame::try_encode_frame(p).ok())
            .flatten()
            .collect()
    }

    /// Erreurs à journaliser : message entier refusé, puis satellites écartés.
    pub fn problems(&self) -> impl Iterator<Item = &SsrEncodeError> {
        self.error.iter().chain(&self.skipped)
    }
}

/// Encode en un ou plusieurs messages RTCM SSR cohérents (voir l'en-tête de section).
pub fn encode_ssr_rtcm_split(m: &SsrMessage) -> SsrEncoded {
    let max = match m.header.constellation {
        Some(c) => (1usize << rtcm_nsat_bits(c)) - 1,
        None => 63,
    };
    split_encode(m, encode_ssr_rtcm, max)
}

/// Encode en un ou plusieurs messages IGS SSR cohérents (voir l'en-tête de section).
pub fn encode_ssr_igs_split(m: &SsrMessage) -> SsrEncoded {
    split_encode(m, encode_ssr_igs, 63)
}

fn split_encode(
    m: &SsrMessage,
    enc: fn(&SsrMessage) -> Result<Vec<u8>, SsrEncodeError>,
    max_sats: usize,
) -> SsrEncoded {
    use crate::frame::MAX_PAYLOAD;
    let mut out = SsrEncoded::default();
    let part = |idx: &[usize], more: bool| SsrMessage {
        header: SsrHeader {
            multiple_message: more,
            ..m.header.clone()
        },
        body: m.body.select(idx),
    };
    let n = m.body.n_satellites();
    if n == 0 {
        // VTEC, ou corps vide : un seul message, tel quel.
        match enc(m) {
            Ok(p) if p.len() <= MAX_PAYLOAD => out.payloads.push(p),
            Ok(p) => {
                out.error = Some(SsrEncodeError::Header {
                    field: "longueur",
                    value: p.len() as f64,
                })
            }
            Err(e) => out.error = Some(e),
        }
        return out;
    }
    // En-tête seul : une erreur ici vaut pour tout le message.
    if let Err(e) = enc(&part(&[], false)) {
        out.error = Some(e);
        return out;
    }
    // Satellites encodables un à un ; les autres sont écartés et comptés.
    let mut keep = Vec::with_capacity(n);
    for i in 0..n {
        match enc(&part(&[i], false)) {
            Ok(p) if p.len() <= MAX_PAYLOAD => keep.push(i),
            Ok(p) => out.skipped.push(SsrEncodeError::TooLong {
                prn: m.body.prn_at(i).unwrap_or(0),
                len: p.len(),
            }),
            Err(e) => out.skipped.push(e),
        }
    }
    // Découpe : au plus `max_sats` satellites et 1 023 octets par message.
    let mut chunks: Vec<&[usize]> = Vec::new();
    let mut rest = &keep[..];
    while !rest.is_empty() {
        let mut k = rest.len().min(max_sats);
        while k > 1 && enc(&part(&rest[..k], true)).map_or(true, |p| p.len() > MAX_PAYLOAD) {
            k = k.div_ceil(2);
        }
        chunks.push(&rest[..k]);
        rest = &rest[k..];
    }
    let last = chunks.len().saturating_sub(1);
    for (j, idx) in chunks.iter().enumerate() {
        // « D'autres messages suivent » sur tous sauf le dernier, qui garde l'indicateur
        // d'origine (l'appelant peut encore en envoyer d'autres).
        let more = j < last || m.header.multiple_message;
        match enc(&part(idx, more)) {
            Ok(p) => out.payloads.push(p),
            Err(e) => out.skipped.push(e),
        }
    }
    out
}

/// En-tête IGS SSR seul (compatibilité : classement rapide d'un 4076).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct IgsSsrHeader {
    pub version: u8,
    pub subtype: u8,
    pub constellation: Option<Constellation>,
    pub kind: SsrKind,
    pub epoch_s: u32,
    pub update_interval: u8,
    pub multiple_message: bool,
    pub regional_crs: Option<bool>,
    pub iod_ssr: u8,
    pub provider_id: u16,
    pub solution_id: u8,
    pub dispersive_bias_consistency: Option<bool>,
    pub mw_consistency: Option<bool>,
    pub n_satellites: Option<u8>,
}

/// Décode l'en-tête d'une charge utile 4076. `None` si ce n'est pas un IGS SSR reconnu.
pub fn decode_igs_ssr_header(payload: &[u8]) -> Option<IgsSsrHeader> {
    let mut r = BitReader::new(payload);
    if r.u(12)? as u16 != IGS_SSR_MSG {
        return None;
    }
    let version = r.u(3)? as u8;
    let subtype = r.u(8)? as u8;
    let (constellation, kind) = igs_ssr_kind(subtype)?;
    let epoch_s = r.u(20)? as u32;
    let update_interval = r.u(4)? as u8;
    let multiple_message = r.bool()?;
    let regional_crs = if matches!(kind, SsrKind::Orbit | SsrKind::OrbitClock) {
        Some(r.bool()?)
    } else {
        None
    };
    let iod_ssr = r.u(4)? as u8;
    let provider_id = r.u(16)? as u16;
    let solution_id = r.u(4)? as u8;
    let (dispersive_bias_consistency, mw_consistency) = if kind == SsrKind::PhaseBias {
        (Some(r.bool()?), Some(r.bool()?))
    } else {
        (None, None)
    };
    let n_satellites = if kind == SsrKind::Vtec {
        None
    } else {
        Some(r.u(6)? as u8)
    };
    Some(IgsSsrHeader {
        version,
        subtype,
        constellation,
        kind,
        epoch_s,
        update_interval,
        multiple_message,
        regional_crs,
        iod_ssr,
        provider_id,
        solution_id,
        dispersive_bias_consistency,
        mw_consistency,
        n_satellites,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Échantillons publics QZSS (JAXA) : le nombre de satellites tient sur 4 bits.
    #[test]
    fn qzss_echantillons_publics() {
        let hexes = [
            "d3002a4de1515d03000000897401513ffe3f003d50000900010fffb26ba01086000040028280007ffff27ffe10eff35f",
            "d3001b4df1515d0600000117f4f780000000000007fdaa08000000000000720994",
            "d3000b4e21515d0600000112c69835a16d",
            "d3000f4e31515d0600000110000006000000f1a04f",
        ];
        let kinds = [
            SsrKind::Orbit,
            SsrKind::Clock,
            SsrKind::Ura,
            SsrKind::HighRateClock,
        ];
        for (h, k) in hexes.iter().zip(kinds) {
            let raw: Vec<u8> = (0..h.len())
                .step_by(2)
                .map(|i| u8::from_str_radix(&h[i..i + 2], 16).unwrap())
                .collect();
            let m = decode_ssr(&raw[3..raw.len() - 3]).expect("QZSS décodé");
            assert_eq!(m.header.constellation, Some(Constellation::Qzss));
            assert_eq!(m.header.kind, k);
            assert_eq!(m.body.n_satellites(), 2);
            assert_eq!(m.header.epoch_s, 86_365);
            // Ré-encodage identique au flux d'origine.
            assert_eq!(
                encode_ssr_rtcm(&m).ok().as_deref(),
                Some(&raw[3..raw.len() - 3])
            );
        }
    }

    fn header(format: SsrFormat, c: Option<Constellation>, kind: SsrKind) -> SsrHeader {
        SsrHeader {
            format,
            kind,
            constellation: c,
            epoch_s: if c == Some(Constellation::Glonass) && format == SsrFormat::Rtcm {
                43_200
            } else {
                345_678
            },
            epoch_is_tod: c == Some(Constellation::Glonass) && format == SsrFormat::Rtcm,
            update_interval: 2,
            multiple_message: true,
            regional_crs: matches!(kind, SsrKind::Orbit | SsrKind::OrbitClock).then_some(false),
            iod_ssr: 7,
            provider_id: 258,
            solution_id: 1,
            dispersive_bias_consistency: (kind == SsrKind::PhaseBias).then_some(true),
            mw_consistency: (kind == SsrKind::PhaseBias).then_some(false),
        }
    }

    fn orbit(prn: u8, iod: u32, extra: Option<u32>) -> OrbitCorr {
        OrbitCorr {
            prn,
            iod,
            iod_extra: extra,
            radial: 1.2345,
            along: -0.4,
            cross: 0.0012,
            dot_radial: 0.000_123,
            dot_along: -0.000_02,
            dot_cross: 0.000_004,
        }
    }
    fn clock(prn: u8) -> ClockCorr {
        ClockCorr {
            prn,
            c0: -2.3456,
            c1: 0.000_012,
            c2: -0.000_000_04,
        }
    }

    fn gps(kind: SsrKind, body: SsrBody, igs: bool) -> SsrMessage {
        let format = if igs {
            SsrFormat::Igs { version: 1 }
        } else {
            SsrFormat::Rtcm
        };
        SsrMessage {
            header: SsrHeader {
                multiple_message: false,
                ..header(format, Some(Constellation::Gps), kind)
            },
            body,
        }
    }

    /// Valeur juste dans la plage : aller-retour au bit près ; juste au-delà : erreur, jamais
    /// une valeur repliée dans le champ.
    #[test]
    fn valeurs_aux_limites_des_champs() {
        // Radial : 22 bits de 0,1 mm, ±(2^21 − 1).
        let lim = 2_097_151.0 * 1e-4;
        for igs in [false, true] {
            let enc = if igs { encode_ssr_igs } else { encode_ssr_rtcm };
            for r in [lim, -lim] {
                let mut o = orbit(5, 200, None);
                o.radial = r;
                let m = gps(SsrKind::Orbit, SsrBody::Orbit(vec![o]), igs);
                let p = enc(&m).unwrap();
                let back = decode_ssr(&p).unwrap();
                let SsrBody::Orbit(v) = &back.body else {
                    panic!("corps")
                };
                assert_eq!((v[0].radial / 1e-4).round(), (r / 1e-4).round());
                assert_eq!(enc(&back).unwrap(), p, "réencodage au bit près");
                let mut o = orbit(5, 200, None);
                o.radial = r + r.signum() * 1e-4;
                let m = gps(SsrKind::Orbit, SsrBody::Orbit(vec![o]), igs);
                assert!(matches!(
                    enc(&m),
                    Err(SsrEncodeError::OutOfRange {
                        prn: 5,
                        field: "radial",
                        ..
                    })
                ));
                let mut o = orbit(5, 200, None);
                o.radial = f64::NAN;
                assert!(enc(&gps(SsrKind::Orbit, SsrBody::Orbit(vec![o]), igs)).is_err());
            }
        }
        // IOD GPS RTCM : 8 bits.
        let m = gps(
            SsrKind::Orbit,
            SsrBody::Orbit(vec![orbit(5, 255, None)]),
            false,
        );
        assert!(encode_ssr_rtcm(&m).is_ok());
        let m = gps(
            SsrKind::Orbit,
            SsrBody::Orbit(vec![orbit(5, 256, None)]),
            false,
        );
        assert!(matches!(
            encode_ssr_rtcm(&m),
            Err(SsrEncodeError::OutOfRange { field: "IOD", .. })
        ));
        // URA : 6 bits.
        let ura = |raw| {
            gps(
                SsrKind::Ura,
                SsrBody::Ura(vec![UraEntry {
                    prn: 3,
                    ura_raw: raw,
                    ura_m: 0.0,
                }]),
                true,
            )
        };
        let p = encode_ssr_igs(&ura(63)).unwrap();
        let SsrBody::Ura(u) = decode_ssr(&p).unwrap().body else {
            panic!("corps")
        };
        assert_eq!(u[0].ura_raw, 63);
        assert!(encode_ssr_igs(&ura(64)).is_err());
        // Indicateur entier large voie : 2 bits ; nombre de biais : 31 au plus.
        let pb = |wl, n| {
            gps(
                SsrKind::PhaseBias,
                SsrBody::PhaseBias(vec![PhaseBiasEntry {
                    prn: 7,
                    yaw_deg: 0.0,
                    yaw_rate_deg_s: 0.0,
                    biases: vec![
                        PhaseBias {
                            indicator: 0,
                            signal: Signal::parse("1C"),
                            integer_indicator: true,
                            wl_integer_indicator: wl,
                            discontinuity_counter: 3,
                            bias: 52.4287,
                        };
                        n
                    ],
                }]),
                true,
            )
        };
        assert!(encode_ssr_igs(&pb(3, 31)).is_ok());
        assert!(encode_ssr_igs(&pb(4, 1)).is_err());
        assert!(encode_ssr_igs(&pb(3, 32)).is_err());
        // En-tête : époque sur 20 bits.
        let mut m = gps(
            SsrKind::Orbit,
            SsrBody::Orbit(vec![orbit(5, 1, None)]),
            false,
        );
        m.header.epoch_s = 1 << 20;
        assert!(matches!(
            encode_ssr_rtcm(&m),
            Err(SsrEncodeError::Header {
                field: "époque",
                ..
            })
        ));
        // Type inexistant.
        let mut m = gps(SsrKind::Clock, SsrBody::Clock(vec![clock(1)]), false);
        m.header.constellation = None;
        assert_eq!(encode_ssr_rtcm(&m), Err(SsrEncodeError::Unsupported));
    }

    /// 70 satellites GPS : le message unique est refusé (compteur de 6 bits) ; la version
    /// découpée rend des messages dont le compteur égale toujours les satellites écrits, sous
    /// 1 023 octets, avec « d'autres messages suivent » sur tous sauf le dernier.
    #[test]
    fn soixante_dix_satellites_gps() {
        let sats: Vec<(OrbitCorr, ClockCorr)> = (0..70u8)
            .map(|i| (orbit(i % 63 + 1, i as u32, None), clock(i % 63 + 1)))
            .collect();
        for igs in [false, true] {
            let m = gps(SsrKind::OrbitClock, SsrBody::OrbitClock(sats.clone()), igs);
            let (whole, split) = if igs {
                (encode_ssr_igs(&m), encode_ssr_igs_split(&m))
            } else {
                (encode_ssr_rtcm(&m), encode_ssr_rtcm_split(&m))
            };
            assert_eq!(
                whole,
                Err(SsrEncodeError::TooManySatellites { n: 70, max: 63 })
            );
            assert!(split.error.is_none() && split.skipped.is_empty());
            assert!(split.payloads.len() >= 2);
            let mut got = Vec::new();
            for (k, p) in split.payloads.iter().enumerate() {
                assert!(p.len() <= crate::frame::MAX_PAYLOAD);
                assert!(crate::frame::try_encode_frame(p).is_ok());
                let d = decode_ssr(p).unwrap();
                assert_eq!(d.header.multiple_message, k + 1 < split.payloads.len());
                let SsrBody::OrbitClock(v) = d.body else {
                    panic!("corps")
                };
                assert!(!v.is_empty() && v.len() <= 63);
                got.extend(v);
            }
            assert_eq!(got.len(), 70);
            for ((o, c), (go, gc)) in sats.iter().zip(&got) {
                assert_eq!((o.prn, o.iod), (go.prn, go.iod));
                assert!((o.radial - go.radial).abs() < 1e-9 && (c.c0 - gc.c0).abs() < 1e-9);
            }
        }
    }

    /// Satellite à valeur hors plage : écarté et compté par la version découpée, les autres
    /// passent intacts ; en-tête hors plage : rien n'est émis.
    #[test]
    fn satellite_hors_plage_ecarte() {
        let mut v: Vec<ClockCorr> = (1..=5).map(clock).collect();
        v[2].c0 = 500.0; // > 209,7 m
        let m = gps(SsrKind::Clock, SsrBody::Clock(v.clone()), true);
        assert!(encode_ssr_igs(&m).is_err());
        let s = encode_ssr_igs_split(&m);
        assert_eq!(s.skipped.len(), 1);
        assert_eq!(s.skipped[0].satellite(), Some(3));
        assert_eq!(s.payloads.len(), 1);
        let SsrBody::Clock(got) = decode_ssr(&s.payloads[0]).unwrap().body else {
            panic!("corps")
        };
        assert_eq!(
            got.iter().map(|c| c.prn).collect::<Vec<_>>(),
            vec![1, 2, 4, 5]
        );
        assert!(got.iter().all(|c| (c.c0 - -2.3456).abs() < 1e-9));
        let mut m = m;
        m.header.iod_ssr = 16;
        let s = encode_ssr_igs_split(&m);
        assert!(s.payloads.is_empty());
        assert!(matches!(s.error, Some(SsrEncodeError::Header { .. })));
    }

    fn bodies(c: Constellation, igs: bool) -> Vec<SsrBody> {
        let sig = |s: &str| Signal::parse(s).unwrap();
        let ind = |s: &str| {
            let sg = Signal::parse(s).unwrap();
            if igs {
                igs_signal_indicator(c, sg).unwrap()
            } else {
                rtcm_signal_indicator(c, sg).unwrap()
            }
        };
        let (iod_bits, extra) = if igs {
            (8usize, None)
        } else {
            let (_, b, e) = rtcm_sat_widths(c);
            (b, (e > 0).then_some(0xabcdef))
        };
        let iod = (1u32 << iod_bits) - 3;
        let prn = if c == Constellation::Sbas { 23 } else { 5 };
        let code_sig = match c {
            Constellation::Glonass => ("1C", "2P"),
            Constellation::Galileo => ("1C", "5Q"),
            Constellation::Beidou => ("2I", "7I"),
            Constellation::Sbas => ("1C", "5I"),
            Constellation::Qzss => ("1C", "2L"),
            _ => ("1C", "2W"),
        };
        vec![
            SsrBody::Orbit(vec![orbit(prn, iod, extra), orbit(prn + 1, 1, extra)]),
            SsrBody::Clock(vec![clock(prn)]),
            SsrBody::OrbitClock(vec![(orbit(prn, iod, extra), clock(prn))]),
            SsrBody::CodeBias(vec![CodeBiasEntry {
                prn,
                biases: vec![
                    CodeBias {
                        indicator: ind(code_sig.0),
                        signal: Some(sig(code_sig.0)),
                        bias: -1.23,
                    },
                    CodeBias {
                        indicator: ind(code_sig.1),
                        signal: Some(sig(code_sig.1)),
                        bias: 4.56,
                    },
                ],
            }]),
            SsrBody::PhaseBias(vec![PhaseBiasEntry {
                prn,
                yaw_deg: 123.75,
                // Résolution 180/8192 °/s.
                yaw_rate_deg_s: -5.0 * 180.0 / 8192.0,
                biases: vec![PhaseBias {
                    indicator: ind(code_sig.0),
                    signal: Some(sig(code_sig.0)),
                    integer_indicator: true,
                    wl_integer_indicator: 2,
                    discontinuity_counter: 5,
                    bias: 0.1234,
                }],
            }]),
            SsrBody::Ura(vec![UraEntry {
                prn,
                ura_raw: 0b010_011,
                ura_m: ssr_ura_m(0b010_011),
            }]),
            SsrBody::HighRateClock(vec![HighRateClock { prn, dclk: 0.0321 }]),
        ]
    }

    fn assert_close(a: &SsrBody, b: &SsrBody) {
        let ja = serde_json::to_value(a).unwrap();
        let jb = serde_json::to_value(b).unwrap();
        fn walk(a: &serde_json::Value, b: &serde_json::Value, path: &str) {
            match (a, b) {
                (serde_json::Value::Number(x), serde_json::Value::Number(y)) => {
                    let (x, y) = (x.as_f64().unwrap(), y.as_f64().unwrap());
                    assert!((x - y).abs() <= 1e-9 + 1e-6 * x.abs(), "{path}: {x} ≠ {y}");
                }
                (serde_json::Value::Array(x), serde_json::Value::Array(y)) => {
                    assert_eq!(x.len(), y.len(), "{path}");
                    for (i, (p, q)) in x.iter().zip(y).enumerate() {
                        walk(p, q, &format!("{path}[{i}]"));
                    }
                }
                (serde_json::Value::Object(x), serde_json::Value::Object(y)) => {
                    assert_eq!(x.len(), y.len(), "{path}");
                    for (k, p) in x {
                        walk(p, &y[k], &format!("{path}.{k}"));
                    }
                }
                _ => assert_eq!(a, b, "{path}"),
            }
        }
        walk(&ja, &jb, "");
    }

    #[test]
    fn aller_retour_rtcm_et_igs() {
        for c in [
            Constellation::Gps,
            Constellation::Glonass,
            Constellation::Galileo,
            Constellation::Qzss,
            Constellation::Sbas,
            Constellation::Beidou,
        ] {
            for body in bodies(c, false) {
                let m = SsrMessage {
                    header: header(SsrFormat::Rtcm, Some(c), body.kind()),
                    body,
                };
                let bytes = encode_ssr_rtcm(&m).unwrap();
                let d = decode_ssr(&bytes).unwrap_or_else(|| panic!("{c:?} {:?}", m.body.kind()));
                assert_eq!(d.header, m.header, "{c:?}");
                assert_close(&d.body, &m.body);
            }
            for body in bodies(c, true) {
                let m = SsrMessage {
                    header: header(SsrFormat::Igs { version: 1 }, Some(c), body.kind()),
                    body,
                };
                let bytes = encode_ssr_igs(&m).unwrap();
                let d = decode_ssr(&bytes).unwrap();
                assert_eq!(d.header, m.header, "{c:?}");
                assert_close(&d.body, &m.body);
            }
        }
    }

    #[test]
    fn aller_retour_vtec() {
        let mut cos = vec![vec![0.0; 3]; 4];
        let mut sin = vec![vec![0.0; 3]; 4];
        for (n, row) in cos.iter_mut().enumerate() {
            for (m, v) in row.iter_mut().enumerate().take(n.min(2) + 1) {
                *v = (n as f64 * 3.0 - m as f64) * 0.125;
            }
        }
        for (n, row) in sin.iter_mut().enumerate().skip(1) {
            for (m, v) in row.iter_mut().enumerate().take(n.min(2) + 1).skip(1) {
                *v = -(n as f64 + m as f64) * 0.25;
            }
        }
        let body = SsrBody::Vtec(Vtec {
            quality_tecu: 1.25,
            layers: vec![VtecLayer {
                height_km: 450.0,
                degree: 3,
                order: 2,
                cos,
                sin,
            }],
        });
        for format in [SsrFormat::Rtcm, SsrFormat::Igs { version: 1 }] {
            let m = SsrMessage {
                header: header(format, None, SsrKind::Vtec),
                body: body.clone(),
            };
            let bytes = match format {
                SsrFormat::Rtcm => encode_ssr_rtcm(&m).unwrap(),
                _ => encode_ssr_igs(&m).unwrap(),
            };
            let d = decode_ssr(&bytes).unwrap();
            assert_eq!(d.header, m.header);
            assert_close(&d.body, &m.body);
        }
    }

    #[test]
    fn tables_et_echelles() {
        assert_eq!(rtcm_signal(Constellation::Gps, 2), Signal::parse("1W"));
        assert_eq!(rtcm_signal(Constellation::Gps, 11), Signal::parse("2W"));
        assert_eq!(rtcm_signal(Constellation::Galileo, 6), Signal::parse("5Q"));
        assert_eq!(igs_signal(Constellation::Gps, 11), Signal::parse("2W"));
        assert_eq!(igs_signal(Constellation::Gps, 12), None);
        assert_eq!(
            igs_signal_indicator(Constellation::Gps, Signal::parse("5Q").unwrap()),
            Some(15)
        );
        assert_eq!(update_interval_s(5), 30.0);
        assert_eq!(update_interval_index(29.0), 5);
        // URA classe 2, valeur 3 : 9 × 1,75 − 1 = 14,75 mm.
        assert!((ssr_ura_m(0b010_011) - 0.014_75).abs() < 1e-9);
        assert_eq!(ssr_ura_index(0.014), 0b010_011);
        assert_eq!(
            rtcm_ssr_msg(Some(Constellation::Galileo), SsrKind::OrbitClock),
            Some(1243)
        );
        assert_eq!(
            igs_ssr_subtype(Some(Constellation::Beidou), SsrKind::PhaseBias),
            Some(106)
        );
    }

    /// Vérification croisée de la disposition binaire avec rtcm-rs (implémentation indépendante)
    /// pour les messages GPS et GLONASS qu'il connaît.
    #[test]
    fn croisement_rtcm_rs() {
        use rtcm_rs::{Message, MessageFrame};
        let m = SsrMessage {
            header: header(
                SsrFormat::Rtcm,
                Some(Constellation::Gps),
                SsrKind::OrbitClock,
            ),
            body: SsrBody::OrbitClock(vec![
                (orbit(5, 200, None), clock(5)),
                (orbit(17, 3, None), clock(17)),
            ]),
        };
        let frame = crate::frame::encode_frame(&encode_ssr_rtcm(&m).unwrap());
        let Message::Msg1060(d) = MessageFrame::new(&frame).unwrap().get_message() else {
            panic!("rtcm-rs ne lit pas le 1060");
        };
        assert_eq!(d.gps_epoch_time_s, 345_678);
        assert_eq!(d.ssr_update_interval_index, 2);
        assert_eq!(d.iod_ssr, 7);
        assert_eq!(d.ssr_provider_id, 258);
        let s = &d.satellites.as_slice()[1];
        assert_eq!(s.gps_satellite_id, 17);
        assert_eq!(s.iode, 3);
        assert!((s.delta_radial_m - 1.2345).abs() < 1e-9);
        assert!((s.delta_along_track_m - -0.4).abs() < 1e-9);
        assert!((s.dot_delta_cross_track_m_s - 0.000_004).abs() < 1e-12);
        assert!((s.delta_clock_c0_m - -2.3456).abs() < 1e-9);
        assert!((s.delta_clock_c2_m_s2 - -0.000_000_04).abs() < 1e-12);

        let m = SsrMessage {
            header: header(
                SsrFormat::Rtcm,
                Some(Constellation::Glonass),
                SsrKind::Orbit,
            ),
            body: SsrBody::Orbit(vec![orbit(9, 77, None)]),
        };
        let frame = crate::frame::encode_frame(&encode_ssr_rtcm(&m).unwrap());
        let Message::Msg1063(d) = MessageFrame::new(&frame).unwrap().get_message() else {
            panic!("rtcm-rs ne lit pas le 1063");
        };
        assert_eq!(d.glo_epoch_time_s, 43_200);
        let s = &d.satellites.as_slice()[0];
        assert_eq!((s.glo_satellite_id, s.iod), (9, 77));
        assert!((s.delta_radial_m - 1.2345).abs() < 1e-9);

        // Biais de code GPS : table DF380 commune.
        let m = SsrMessage {
            header: header(SsrFormat::Rtcm, Some(Constellation::Gps), SsrKind::CodeBias),
            body: SsrBody::CodeBias(vec![CodeBiasEntry {
                prn: 12,
                biases: vec![
                    CodeBias {
                        indicator: 0,
                        signal: Signal::parse("1W"),
                        bias: -1.23,
                    },
                    CodeBias {
                        indicator: 0,
                        signal: Signal::parse("2W"),
                        bias: 4.56,
                    },
                    CodeBias {
                        indicator: 0,
                        signal: Signal::parse("5Q"),
                        bias: 0.07,
                    },
                ],
            }]),
        };
        let frame = crate::frame::encode_frame(&encode_ssr_rtcm(&m).unwrap());
        let Message::Msg1059(d) = MessageFrame::new(&frame).unwrap().get_message() else {
            panic!("rtcm-rs ne lit pas le 1059");
        };
        let b = d.biases.as_slice();
        assert_eq!(b.len(), 3);
        assert_eq!(
            (b[0].signal_id.band(), b[0].signal_id.attribute()),
            (1, 'W')
        );
        assert_eq!(
            (b[1].signal_id.band(), b[1].signal_id.attribute()),
            (2, 'W')
        );
        assert_eq!(
            (b[2].signal_id.band(), b[2].signal_id.attribute()),
            (5, 'Q')
        );
        assert!((b[1].bias_m - 4.56).abs() < 1e-5);
    }
}

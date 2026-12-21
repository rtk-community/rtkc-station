//! Fichiers de post-traitement : RINEX 3 observations et navigation, SP3-c/d, horloges RINEX
//! (CLK), biais SINEX (BIA, OSB/DSB), ANTEX ; fournisseur d'états satellites précis
//! (interpolation de Lagrange des SP3, horloges CLK, centre de masse → centre de phase par l'ANTEX,
//! biais OSB).
//!
//! Conventions : SP3 au centre de masse (km, µs) ; CLK en secondes ; OSB en ns **à soustraire**
//! de l'observation (SINEX BIAS) → biais « à ajouter » = −OSB ; ANTEX en mm, PCO satellite
//! (X, Y, Z) dans le repère du corps avec Z vers la Terre, PCO récepteur (Nord, Est, Haut).

use crate::eph::{EphSource, Ephemeris, GloEph, KeplerEph, NavStore, SatState};
use crate::models::{self, satellite_axes, sun_moon_ecef, AntennaModel, AntennaPcv, V3};
use crate::obs::{EpochObs, ObsSignal, SatObs};
use crate::provider::SatProvider;
use crate::sat::{sys_from_letter, sys_letter, Sat, Signal, Sys, C};
use crate::time::Epoch;
use std::collections::{BTreeMap, HashMap};

#[derive(Debug, thiserror::Error)]
pub enum ProductError {
    #[error("format non reconnu : {0}")]
    Format(String),
    #[error("lecture : {0}")]
    Io(#[from] std::io::Error),
}

fn parse_f(s: &str) -> Option<f64> {
    let t = s.trim().replace(['D', 'd'], "E");
    if t.is_empty() {
        return None;
    }
    t.parse().ok()
}

fn field(line: &str, start: usize, len: usize) -> &str {
    let b = line.as_bytes();
    if start >= b.len() {
        return "";
    }
    let end = (start + len).min(b.len());
    std::str::from_utf8(&b[start..end]).unwrap_or("")
}

fn epoch_from_fields(y: i64, m: u32, d: u32, h: u32, mi: u32, s: f64, sys: TimeSys) -> Epoch {
    match sys {
        TimeSys::Gps => Epoch::from_gps_civil(y, m, d, h, mi, s),
        TimeSys::Utc => Epoch::from_utc(y, m, d, h, mi, s),
        TimeSys::Bdt => {
            let days = crate::time::days_from_civil(y, m, d);
            let sec = (days * 86_400 + h as i64 * 3600 + mi as i64 * 60)
                - crate::time::GPS_EPOCH_UNIX
                + crate::time::BDT_GPS_OFFSET_S;
            Epoch::new(sec, 0.0) + s
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TimeSys {
    Gps,
    Utc,
    Bdt,
}

// ---------------------------------------------------------------------------------------------
// RINEX observations

#[derive(Debug, Clone, Default)]
pub struct RinexObsHeader {
    pub version: f64,
    pub marker: String,
    pub receiver_type: String,
    pub antenna_type: String,
    pub antenna_serial: String,
    pub approx_xyz: Option<V3>,
    /// Décalage de l'antenne (H, E, N) en m.
    pub antenna_delta_hen: V3,
    pub interval: Option<f64>,
    /// Types d'observation par système (codes à 3 caractères, p. ex. « C1C »).
    pub obs_types: HashMap<Sys, Vec<String>>,
    pub glo_channels: HashMap<Sat, i8>,
    /// Programme et agence écrits en tête (`PGM / RUN BY / DATE`, `OBSERVER / AGENCY`) ;
    /// vides : « rtkc-hub <version> » et « Hub de RTK Community ».
    pub program: String,
    pub agency: String,
}

#[derive(Debug, Clone)]
pub struct RinexObs {
    pub header: RinexObsHeader,
    pub epochs: Vec<EpochObs>,
}

/// Lit un fichier RINEX 3.0x d'observations (texte complet).
pub fn parse_rinex_obs(text: &str) -> Result<RinexObs, ProductError> {
    let mut header = RinexObsHeader::default();
    let mut lines = text.lines();
    let mut cur_sys: Option<Sys> = None;
    for line in lines.by_ref() {
        let label = field(line, 60, 20).trim();
        match label {
            "RINEX VERSION / TYPE" => {
                header.version = parse_f(field(line, 0, 9)).unwrap_or(0.0);
                if field(line, 20, 1) != "O" {
                    return Err(ProductError::Format("pas un RINEX d'observations".into()));
                }
                if header.version < 3.0 {
                    return Err(ProductError::Format(format!(
                        "RINEX {} : seule la version 3 est lue",
                        header.version
                    )));
                }
            }
            "MARKER NAME" => header.marker = field(line, 0, 60).trim().to_string(),
            "REC # / TYPE / VERS" => header.receiver_type = field(line, 20, 20).trim().to_string(),
            "ANT # / TYPE" => {
                header.antenna_serial = field(line, 0, 20).trim().to_string();
                header.antenna_type = field(line, 20, 20).trim().to_string();
            }
            "APPROX POSITION XYZ" => {
                let v: Vec<f64> = (0..3)
                    .filter_map(|i| parse_f(field(line, i * 14, 14)))
                    .collect();
                if v.len() == 3 {
                    header.approx_xyz = Some([v[0], v[1], v[2]]);
                }
            }
            "ANTENNA: DELTA H/E/N" => {
                let v: Vec<f64> = (0..3)
                    .filter_map(|i| parse_f(field(line, i * 14, 14)))
                    .collect();
                if v.len() == 3 {
                    header.antenna_delta_hen = [v[0], v[1], v[2]];
                }
            }
            "INTERVAL" => header.interval = parse_f(field(line, 0, 10)),
            "SYS / # / OBS TYPES" => {
                let sc = field(line, 0, 1);
                if sc != " " {
                    cur_sys = sc.chars().next().and_then(sys_from_letter);
                    if let Some(s) = cur_sys {
                        header.obs_types.entry(s).or_default();
                    }
                }
                if let Some(s) = cur_sys {
                    let list = header.obs_types.entry(s).or_default();
                    for i in 0..13 {
                        let t = field(line, 7 + i * 4, 3).trim();
                        if !t.is_empty() {
                            list.push(t.to_string());
                        }
                    }
                }
            }
            "GLONASS SLOT / FRQ #" => {
                let mut i = 4;
                while i + 6 <= 60 {
                    let s = field(line, i, 3).trim();
                    let k = field(line, i + 4, 2).trim();
                    if let (Some(sat), Ok(k)) = (Sat::parse(s), k.parse::<i8>()) {
                        header.glo_channels.insert(sat, k);
                    }
                    i += 7;
                }
            }
            "END OF HEADER" => break,
            _ => {}
        }
    }
    let mut epochs = Vec::new();
    let mut lines = lines.peekable();
    while let Some(line) = lines.next() {
        if !line.starts_with('>') {
            continue;
        }
        let y: i64 = field(line, 2, 4).trim().parse().unwrap_or(0);
        let mo: u32 = field(line, 7, 2).trim().parse().unwrap_or(0);
        let d: u32 = field(line, 10, 2).trim().parse().unwrap_or(0);
        let h: u32 = field(line, 13, 2).trim().parse().unwrap_or(0);
        let mi: u32 = field(line, 16, 2).trim().parse().unwrap_or(0);
        let s: f64 = parse_f(field(line, 18, 11)).unwrap_or(0.0);
        let flag: u32 = field(line, 31, 1).trim().parse().unwrap_or(0);
        let n: usize = field(line, 32, 3).trim().parse().unwrap_or(0);
        let t = epoch_from_fields(y, mo, d, h, mi, s, TimeSys::Gps);
        if flag > 1 {
            // Événement : on saute ses lignes.
            for _ in 0..n {
                lines.next();
            }
            continue;
        }
        let mut sats = Vec::with_capacity(n);
        for _ in 0..n {
            let Some(l) = lines.next() else { break };
            let Some(sat) = Sat::parse(field(l, 0, 3)) else {
                continue;
            };
            let Some(types) = header.obs_types.get(&sat.sys) else {
                continue;
            };
            let mut by_sig: BTreeMap<Signal, ObsSignal> = BTreeMap::new();
            for (i, ty) in types.iter().enumerate() {
                let raw = field(l, 3 + i * 16, 14);
                let Some(v) = parse_f(raw) else { continue };
                let lli = field(l, 3 + i * 16 + 14, 1).trim();
                let Some(sig) = ty.get(1..).and_then(Signal::parse) else {
                    continue;
                };
                let e = by_sig.entry(sig).or_insert(ObsSignal {
                    sig,
                    code: None,
                    phase: None,
                    doppler: None,
                    cnr: None,
                    lock_ms: None,
                    slip: false,
                    half_cycle: false,
                });
                match ty.as_bytes()[0] {
                    b'C' => e.code = Some(v),
                    b'L' => {
                        e.phase = Some(v);
                        if let Ok(f) = lli.parse::<u8>() {
                            e.slip |= f & 1 != 0;
                            e.half_cycle |= f & 2 != 0;
                        }
                    }
                    b'D' => e.doppler = Some(v),
                    b'S' => e.cnr = Some(v),
                    _ => {}
                }
            }
            sats.push(SatObs {
                sat,
                glo_channel: header.glo_channels.get(&sat).copied(),
                signals: by_sig.into_values().collect(),
            });
        }
        epochs.push(EpochObs {
            t,
            station_id: 0,
            sats,
        });
    }
    Ok(RinexObs { header, epochs })
}

// ---------------------------------------------------------------------------------------------
// RINEX navigation

/// Lit un fichier RINEX 3 de navigation (GPS, Galileo, BeiDou, QZSS, GLONASS) dans un magasin.
pub fn parse_rinex_nav(text: &str, nav: &mut NavStore) -> Result<usize, ProductError> {
    let mut lines = text.lines();
    for line in lines.by_ref() {
        let label = field(line, 60, 20).trim();
        if label == "RINEX VERSION / TYPE" {
            let version = parse_f(field(line, 0, 9)).unwrap_or(0.0);
            if field(line, 20, 1) != "N" {
                return Err(ProductError::Format("pas un RINEX de navigation".into()));
            }
            if version < 3.0 {
                return Err(ProductError::Format(
                    "RINEX nav : seule la version 3 est lue".into(),
                ));
            }
        }
        if label == "END OF HEADER" {
            break;
        }
    }
    // Un fichier se lit en entier, quelle que soit sa durée : pas de purge par ancienneté.
    nav.retention_s = f64::INFINITY;
    let lines: Vec<&str> = lines.collect();
    let mut i = 0;
    let mut n = 0;
    // RINEX 4 : type de message annoncé par l'enregistrement `> EPH <sat> <type>` ; les
    // autres enregistrements (`> STO`, `> EOP`, `> ION`) sont sautés jusqu'au suivant.
    let mut record_type: Option<&str> = None;
    while i < lines.len() {
        let l = lines[i];
        if let Some(rest) = l.strip_prefix('>') {
            let mut f = rest.split_whitespace();
            let kind = f.next().unwrap_or("");
            let _sat = f.next();
            record_type = f.next();
            i += 1;
            if kind != "EPH" {
                while i < lines.len() && !lines[i].starts_with('>') {
                    i += 1;
                }
                record_type = None;
            }
            continue;
        }
        let Some(sat) = Sat::parse(field(l, 0, 3)) else {
            i += 1;
            continue;
        };
        let y: i64 = field(l, 4, 4).trim().parse().unwrap_or(0);
        let mo: u32 = field(l, 9, 2).trim().parse().unwrap_or(0);
        let d: u32 = field(l, 12, 2).trim().parse().unwrap_or(0);
        let h: u32 = field(l, 15, 2).trim().parse().unwrap_or(0);
        let mi: u32 = field(l, 18, 2).trim().parse().unwrap_or(0);
        let s: f64 = parse_f(field(l, 21, 2)).unwrap_or(0.0);
        let c: Vec<f64> = (0..3)
            .map(|k| parse_f(field(l, 23 + k * 19, 19)).unwrap_or(0.0))
            .collect();
        // GLONASS et SBAS : trois lignes de suite (une quatrième en RINEX 4 pour GLONASS, sautée
        // plus bas comme toute ligne qui n'ouvre pas d'enregistrement) ; les autres, sept.
        let n_lines = if matches!(sat.sys, Sys::Glonass | Sys::Sbas) {
            3
        } else {
            7
        };
        let mut v: Vec<f64> = Vec::with_capacity(n_lines * 4);
        for k in 1..=n_lines {
            let Some(ll) = lines.get(i + k) else { break };
            for f in 0..4 {
                v.push(parse_f(field(ll, 4 + f * 19, 19)).unwrap_or(0.0));
            }
        }
        i += n_lines + 1;
        // SBAS : pas d'éphéméride képlérienne (rien ne s'en sert) ; l'enregistrement est sauté.
        if v.len() < n_lines * 4 || sat.sys == Sys::Sbas {
            continue;
        }
        let eph = match sat.sys {
            Sys::Glonass => {
                let toc = epoch_from_fields(y, mo, d, h, mi, s, TimeSys::Utc);
                let tb_min = (toc.to_glonass_tod() / 60.0).round() as u32;
                Ephemeris::Glonass(GloEph {
                    sat,
                    channel: v[7] as i8,
                    iode: (tb_min / 15) & 0x7f,
                    toe: toc,
                    pos: [v[0] * 1e3, v[4] * 1e3, v[8] * 1e3],
                    vel: [v[1] * 1e3, v[5] * 1e3, v[9] * 1e3],
                    acc: [v[2] * 1e3, v[6] * 1e3, v[10] * 1e3],
                    taun: -c[0],
                    gamn: c[1],
                    dtaun: 0.0,
                    age_days: v[11] as u32,
                    healthy: v[3] == 0.0,
                })
            }
            _ => {
                let (toe, toc, source) = match sat.sys {
                    Sys::Beidou => {
                        let toc = epoch_from_fields(y, mo, d, h, mi, s, TimeSys::Bdt);
                        (Epoch::from_bdt(v[18] as i64, v[8]), toc, EphSource::BdsD1D2)
                    }
                    Sys::Galileo => {
                        let toc = epoch_from_fields(y, mo, d, h, mi, s, TimeSys::Gps);
                        // La semaine Galileo du RINEX est exprimée en numérotation GPS.
                        (Epoch::from_gps(v[18] as i64, v[8]), toc, EphSource::GalInav)
                    }
                    Sys::Qzss => {
                        let toc = epoch_from_fields(y, mo, d, h, mi, s, TimeSys::Gps);
                        (
                            Epoch::from_gps(v[18] as i64, v[8]),
                            toc,
                            EphSource::QzssLnav,
                        )
                    }
                    _ => {
                        let toc = epoch_from_fields(y, mo, d, h, mi, s, TimeSys::Gps);
                        (Epoch::from_gps(v[18] as i64, v[8]), toc, EphSource::GpsLnav)
                    }
                };
                let (ura_index, tgd, health) = match sat.sys {
                    Sys::Galileo => {
                        // SISA en mètres → indice ; sources de données : I/NAV si bit 9 (E5b) ou 0.
                        let sisa_m = v[20];
                        let idx = if sisa_m < 0.0 {
                            255
                        } else if sisa_m < 0.5 {
                            (sisa_m / 0.01).round() as u8
                        } else if sisa_m < 1.0 {
                            50 + ((sisa_m - 0.5) / 0.02).round() as u8
                        } else if sisa_m < 2.0 {
                            75 + ((sisa_m - 1.0) / 0.04).round() as u8
                        } else {
                            100 + (((sisa_m - 2.0) / 0.16).round() as u8).min(25)
                        };
                        (idx, [v[22], v[23]], v[21] as u32)
                    }
                    Sys::Beidou => (ura_index_from_m(v[20]), [v[22], v[23]], v[21] as u32),
                    _ => (ura_index_from_m(v[20]), [v[22], 0.0], v[21] as u32),
                };
                let source = if sat.sys == Sys::Galileo {
                    let ds = v[17] as u32;
                    if record_type == Some("FNAV") || (ds & (1 << 8) != 0 && ds & (1 << 9) == 0) {
                        EphSource::GalFnav
                    } else {
                        source
                    }
                } else {
                    source
                };
                record_type = None;
                Ephemeris::Kepler(KeplerEph {
                    sat,
                    source,
                    iode: v[0] as u32,
                    iodc: if sat.sys == Sys::Gps || sat.sys == Sys::Qzss {
                        v[23] as u32
                    } else if sat.sys == Sys::Beidou {
                        v[25] as u32
                    } else {
                        v[0] as u32
                    },
                    toe,
                    toc,
                    sqrt_a: v[7],
                    e: v[5],
                    i0: v[12],
                    omega0: v[10],
                    omega: v[14],
                    m0: v[3],
                    delta_n: v[2],
                    omega_dot: v[15],
                    idot: v[16],
                    cuc: v[4],
                    cus: v[6],
                    crc: v[13],
                    crs: v[1],
                    cic: v[9],
                    cis: v[11],
                    af0: c[0],
                    af1: c[1],
                    af2: c[2],
                    tgd,
                    ura_index,
                    health,
                    healthy: health == 0,
                })
            }
        };
        if nav.insert(eph) {
            n += 1;
        }
    }
    Ok(n)
}

fn ura_index_from_m(m: f64) -> u8 {
    const URA: [f64; 15] = [
        2.4, 3.4, 4.85, 6.85, 9.65, 13.65, 24.0, 48.0, 96.0, 192.0, 384.0, 768.0, 1536.0, 3072.0,
        6144.0,
    ];
    URA.iter().position(|u| m <= *u + 1e-9).unwrap_or(15) as u8
}

// ---------------------------------------------------------------------------------------------
// SP3

#[derive(Debug, Clone, Default)]
pub struct Sp3 {
    pub agency: String,
    pub coord_sys: String,
    pub time_sys: String,
    pub interval: f64,
    /// Par satellite : époques croissantes et positions ECEF (m) ; horloge (s) si présente.
    pub positions: HashMap<Sat, Vec<(Epoch, V3, Option<f64>)>>,
}

/// Lit un fichier SP3-c/d (positions et horloges).
pub fn parse_sp3(text: &str) -> Result<Sp3, ProductError> {
    let mut sp3 = Sp3::default();
    let mut time_sys = TimeSys::Gps;
    let mut cur: Option<Epoch> = None;
    for (i, line) in text.lines().enumerate() {
        if i == 0 {
            if !line.starts_with('#') {
                return Err(ProductError::Format("pas un SP3".into()));
            }
            sp3.coord_sys = field(line, 46, 5).trim().to_string();
            sp3.agency = field(line, 56, 4).trim().to_string();
            continue;
        }
        if line.starts_with("##") {
            sp3.interval = parse_f(field(line, 24, 14)).unwrap_or(900.0);
            continue;
        }
        if line.starts_with("%c") && sp3.time_sys.is_empty() {
            sp3.time_sys = field(line, 9, 3).trim().to_string();
            if sp3.time_sys == "UTC" {
                time_sys = TimeSys::Utc;
            }
            continue;
        }
        if line.starts_with('*') {
            let y: i64 = field(line, 3, 4).trim().parse().unwrap_or(0);
            let mo: u32 = field(line, 8, 2).trim().parse().unwrap_or(0);
            let d: u32 = field(line, 11, 2).trim().parse().unwrap_or(0);
            let h: u32 = field(line, 14, 2).trim().parse().unwrap_or(0);
            let mi: u32 = field(line, 17, 2).trim().parse().unwrap_or(0);
            let s: f64 = parse_f(field(line, 20, 11)).unwrap_or(0.0);
            cur = Some(epoch_from_fields(y, mo, d, h, mi, s, time_sys));
            continue;
        }
        if line.starts_with('P') {
            let Some(t) = cur else { continue };
            let Some(sat) = Sat::parse(field(line, 1, 3)) else {
                continue;
            };
            let v: Vec<Option<f64>> = (0..4)
                .map(|k| parse_f(field(line, 4 + k * 14, 14)))
                .collect();
            let (Some(x), Some(y), Some(z)) = (v[0], v[1], v[2]) else {
                continue;
            };
            if x == 0.0 && y == 0.0 && z == 0.0 {
                continue;
            }
            let clk = v[3].filter(|c| *c < 999_999.0).map(|c| c * 1e-6);
            sp3.positions
                .entry(sat)
                .or_default()
                .push((t, [x * 1e3, y * 1e3, z * 1e3], clk));
        }
    }
    Ok(sp3)
}

// ---------------------------------------------------------------------------------------------
// Horloges RINEX

#[derive(Debug, Clone, Default)]
pub struct ClockFile {
    /// Par satellite : (époque, biais s) croissants.
    pub sats: HashMap<Sat, Vec<(Epoch, f64)>>,
}

/// Lit un fichier d'horloges RINEX (enregistrements AS).
pub fn parse_clk(text: &str) -> Result<ClockFile, ProductError> {
    let mut f = ClockFile::default();
    let mut in_header = true;
    for line in text.lines() {
        if in_header {
            if field(line, 60, 20).trim() == "END OF HEADER" {
                in_header = false;
            }
            continue;
        }
        if !line.starts_with("AS") {
            continue;
        }
        let tok: Vec<&str> = line.split_whitespace().collect();
        if tok.len() < 10 {
            continue;
        }
        let Some(sat) = Sat::parse(tok[1]) else {
            continue;
        };
        let (Ok(y), Ok(mo), Ok(d), Ok(h), Ok(mi), Some(s)) = (
            tok[2].parse::<i64>(),
            tok[3].parse::<u32>(),
            tok[4].parse::<u32>(),
            tok[5].parse::<u32>(),
            tok[6].parse::<u32>(),
            parse_f(tok[7]),
        ) else {
            continue;
        };
        let Some(bias) = parse_f(tok[9]) else {
            continue;
        };
        let t = epoch_from_fields(y, mo, d, h, mi, s, TimeSys::Gps);
        f.sats.entry(sat).or_default().push((t, bias));
    }
    for v in f.sats.values_mut() {
        // Une seconde « nan » dans le fichier ne doit pas faire paniquer le tri.
        v.sort_by(|a, b| a.0.partial_cmp(&b.0).unwrap_or(std::cmp::Ordering::Equal));
    }
    Ok(f)
}

// ---------------------------------------------------------------------------------------------
// SINEX BIAS

/// (début, fin, valeur en ns).
pub type BiasInterval = (Epoch, Epoch, f64);

/// Une époque SP3 : positions ECEF (m) et horloges (s) des satellites.
pub type Sp3Epoch = (Epoch, Vec<(Sat, V3, Option<f64>)>);
/// Une époque d'horloges : (satellite, biais s).
pub type ClkEpoch = (Epoch, Vec<(Sat, f64)>);

#[derive(Debug, Clone, Default)]
pub struct BiasFile {
    /// OSB par (satellite, signal, phase ?) : liste de (début, fin, valeur en ns). Le code
    /// d'observation du fichier (« C1C » ou « L1C ») dit si le biais porte sur le code ou la phase.
    pub osb: HashMap<(Sat, Signal, bool), Vec<BiasInterval>>,
}

fn sinex_epoch(s: &str) -> Option<Epoch> {
    let p: Vec<&str> = s.trim().split(':').collect();
    if p.len() != 3 {
        return None;
    }
    let y: i64 = p[0].parse().ok()?;
    let doy: i64 = p[1].parse().ok()?;
    let sod: f64 = p[2].parse().ok()?;
    if y == 0 && doy == 0 {
        return Some(Epoch::new(i64::MAX / 4, 0.0));
    }
    let days = crate::time::days_from_civil(y, 1, 1) + doy - 1;
    Some(Epoch::new(days * 86_400 - crate::time::GPS_EPOCH_UNIX, 0.0) + sod)
}

/// Lit un fichier SINEX BIAS v1.00 (biais OSB satellites).
pub fn parse_bia(text: &str) -> Result<BiasFile, ProductError> {
    let mut f = BiasFile::default();
    let mut in_block = false;
    for line in text.lines() {
        if line.starts_with("+BIAS/SOLUTION") {
            in_block = true;
            continue;
        }
        if line.starts_with("-BIAS/SOLUTION") {
            in_block = false;
            continue;
        }
        if !in_block || line.starts_with('*') || !line.starts_with(' ') {
            continue;
        }
        let kind = field(line, 1, 4).trim();
        if kind != "OSB" {
            continue;
        }
        let prn = field(line, 11, 3).trim();
        let station = field(line, 15, 9).trim();
        if !station.is_empty() {
            continue; // biais récepteur
        }
        let Some(sat) = Sat::parse(prn) else { continue };
        let obs1 = field(line, 25, 4).trim();
        let is_phase = obs1.starts_with('L');
        if !(obs1.starts_with('C') || is_phase) {
            continue;
        }
        let Some(sig) = Signal::parse(obs1) else {
            continue;
        };
        let (Some(start), Some(end)) = (
            sinex_epoch(field(line, 35, 14)),
            sinex_epoch(field(line, 50, 14)),
        ) else {
            continue;
        };
        let unit = field(line, 65, 4).trim();
        let Some(mut value) = parse_f(field(line, 70, 21)) else {
            continue;
        };
        if unit == "cyc" || unit == "cycle" {
            continue; // non géré : on attend des ns
        }
        if unit != "ns" {
            if let Some(v) = parse_f(field(line, 70, 21)) {
                value = v;
            }
        }
        f.osb
            .entry((sat, sig, is_phase))
            .or_default()
            .push((start, end, value));
    }
    Ok(f)
}

impl BiasFile {
    /// Biais OSB de code (ns) valable à `t`.
    pub fn osb_ns(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<f64> {
        self.osb_ns_kind(sat, sig, false, t)
    }

    /// Biais OSB de phase (ns) valable à `t`.
    pub fn phase_osb_ns(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<f64> {
        self.osb_ns_kind(sat, sig, true, t)
    }

    fn osb_ns_kind(&self, sat: Sat, sig: Signal, phase: bool, t: Epoch) -> Option<f64> {
        self.osb
            .get(&(sat, sig, phase))?
            .iter()
            .find(|(a, b, _)| t.diff(*a) >= 0.0 && t.diff(*b) < 0.0)
            .map(|x| x.2)
    }
}

// ---------------------------------------------------------------------------------------------
// ANTEX

/// Comment la calibration d'une antenne récepteur a été trouvée dans un ANTEX
/// (`Antex::receiver_or_no_radome`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, serde::Serialize, serde::Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AntennaMatch {
    /// Le type et le radôme demandés.
    Exact,
    /// Le radôme demandé n'est pas calibré : calibration du même type **sans radôme**
    /// (« NONE »). Le radôme déplace le centre de phase de quelques millimètres, parfois plus
    /// d'un centimètre en hauteur : à signaler avec la solution.
    NoRadome,
}

impl AntennaMatch {
    /// Mot du compte rendu : « exacte » ou « sans radôme ».
    pub fn label(self) -> &'static str {
        match self {
            AntennaMatch::Exact => "exacte",
            AntennaMatch::NoRadome => "sans radôme",
        }
    }
}

#[derive(Debug, Clone, Default)]
pub struct Antex {
    /// Antennes récepteur par (type, numéro de série ; « » = générique).
    pub receivers: HashMap<(String, String), AntennaModel>,
    /// Antennes satellites par PRN avec validité (début, fin).
    pub satellites: HashMap<Sat, Vec<(Epoch, Epoch, AntennaModel)>>,
}

fn antex_epoch(line: &str) -> Option<Epoch> {
    let tok: Vec<&str> = field(line, 0, 60).split_whitespace().collect();
    if tok.len() < 6 {
        return None;
    }
    let y: i64 = tok[0].parse().ok()?;
    let mo: u32 = tok[1].parse().ok()?;
    let d: u32 = tok[2].parse().ok()?;
    let h: u32 = tok[3].parse().ok()?;
    let mi: u32 = tok[4].parse().ok()?;
    let s: f64 = parse_f(tok[5])?;
    Some(epoch_from_fields(y, mo, d, h, mi, s, TimeSys::Gps))
}

/// Lit un fichier ANTEX 1.4.
pub fn parse_antex(text: &str) -> Result<Antex, ProductError> {
    let mut atx = Antex::default();
    let mut cur: Option<AntennaModel> = None;
    let mut serial = String::new();
    let mut prn: Option<Sat> = None;
    let mut valid_from: Option<Epoch> = None;
    let mut valid_until: Option<Epoch> = None;
    let mut freq: Option<(char, u8)> = None;
    let mut in_header = true;
    for line in text.lines() {
        let label = field(line, 60, 20).trim();
        if in_header {
            if label == "END OF HEADER" {
                in_header = false;
            }
            continue;
        }
        match label {
            "START OF ANTENNA" => {
                cur = Some(AntennaModel::default());
                serial.clear();
                prn = None;
                valid_from = None;
                valid_until = None;
            }
            "TYPE / SERIAL NO" => {
                if let Some(a) = cur.as_mut() {
                    a.name = field(line, 0, 20).trim().to_string();
                    serial = field(line, 20, 20).trim().to_string();
                    prn = Sat::parse(&serial);
                }
            }
            "DAZI" => {
                if let Some(a) = cur.as_mut() {
                    a.dazi = parse_f(field(line, 2, 6)).unwrap_or(0.0);
                }
            }
            "ZEN1 / ZEN2 / DZEN" => {
                if let Some(a) = cur.as_mut() {
                    let z: Vec<f64> = (0..3)
                        .filter_map(|i| parse_f(field(line, 2 + i * 6, 6)))
                        .collect();
                    if z.len() == 3 {
                        a.zen = (z[0], z[1], z[2]);
                    }
                }
            }
            "VALID FROM" => valid_from = antex_epoch(line),
            "VALID UNTIL" => valid_until = antex_epoch(line),
            "START OF FREQUENCY" => {
                let code = field(line, 3, 3).trim();
                let mut ch = code.chars();
                let s = ch.next().unwrap_or('G');
                let b: u8 = ch.as_str().trim().parse().unwrap_or(0);
                freq = Some((s, b));
            }
            "NORTH / EAST / UP" => {
                if let (Some(a), Some(f)) = (cur.as_mut(), freq) {
                    let v: Vec<f64> = (0..3)
                        .filter_map(|i| parse_f(field(line, i * 10, 10)))
                        .collect();
                    if v.len() == 3 {
                        a.pco.insert(f, [v[0] * 1e-3, v[1] * 1e-3, v[2] * 1e-3]);
                    }
                }
            }
            "END OF FREQUENCY" => freq = None,
            "END OF ANTENNA" => {
                if let Some(a) = cur.take() {
                    match prn {
                        Some(s) => atx.satellites.entry(s).or_default().push((
                            valid_from.unwrap_or(Epoch::new(0, 0.0)),
                            valid_until.unwrap_or(Epoch::new(i64::MAX / 4, 0.0)),
                            a,
                        )),
                        None => {
                            atx.receivers.insert((a.name.clone(), serial.clone()), a);
                        }
                    }
                }
            }
            _ => {
                if let (Some(a), Some(f)) = (cur.as_mut(), freq) {
                    let head = field(line, 0, 8).trim();
                    if head == "NOAZI" {
                        let vals: Vec<f64> = line
                            .get(8..)
                            .unwrap_or("")
                            .split_whitespace()
                            .filter_map(parse_f)
                            .map(|v| v * 1e-3)
                            .collect();
                        a.pcv.entry(f).or_default().noazi = vals;
                    } else if let Some(az) = parse_f(head) {
                        let _ = az;
                        let vals: Vec<f64> = line
                            .get(8..)
                            .unwrap_or("")
                            .split_whitespace()
                            .filter_map(parse_f)
                            .map(|v| v * 1e-3)
                            .collect();
                        let p = a.pcv.entry(f).or_insert_with(AntennaPcv::default);
                        p.azi.push(vals);
                    }
                }
            }
        }
    }
    Ok(atx)
}

impl Antex {
    /// Antenne récepteur : numéro de série exact, sinon générique (« NONE » ou vide). Le nom est
    /// comparé sans tenir compte des espaces ni de la casse, et un type sans radôme vaut « NONE ».
    pub fn receiver(&self, antenna_type: &str, serial: &str) -> Option<&AntennaModel> {
        let t = antenna_type.trim();
        self.receivers
            .get(&(t.to_string(), serial.trim().to_string()))
            .or_else(|| self.receivers.get(&(t.to_string(), String::new())))
            .or_else(|| {
                self.receivers
                    .iter()
                    .find(|((name, _), _)| name == t)
                    .map(|(_, a)| a)
            })
            .or_else(|| {
                let want = antenna_key(t);
                let mut hits: Vec<_> = self
                    .receivers
                    .iter()
                    .filter(|((name, _), _)| antenna_key(name) == want)
                    .collect();
                // Générique avant les numéros de série, pour un choix stable.
                hits.sort_by(|a, b| a.0 .1.len().cmp(&b.0 .1.len()).then(a.0 .1.cmp(&b.0 .1)));
                hits.first().map(|(_, a)| *a)
            })
    }

    /// Antenne récepteur, avec repli sur la calibration sans radôme : d'abord la recherche de
    /// [`Antex::receiver`] (type et radôme demandés) ; à défaut, la calibration **générique** (sans
    /// numéro de série : celle d'un autre exemplaire ne vaut pas pour celui-ci) du même type avec
    /// le radôme « NONE ». C'est la règle des centres d'analyse de l'IGS et celle de RTKLIB et
    /// MRTKLIB (`searchpcv`) : sans elle, une station dont le radôme n'est pas calibré n'avait
    /// aucune correction, soit le décalage du centre de phase entier (5 à 15 cm en hauteur) au
    /// lieu de l'effet du seul radôme. Rend le modèle (son nom est celui de la calibration
    /// utilisée, donc « … NONE ») et la façon dont il a été trouvé, à signaler si c'est un repli.
    pub fn receiver_or_no_radome(
        &self,
        antenna_type: &str,
        serial: &str,
    ) -> Option<(&AntennaModel, AntennaMatch)> {
        if let Some(m) = self.receiver(antenna_type, serial) {
            return Some((m, AntennaMatch::Exact));
        }
        let (model, radome) = antenna_key(antenna_type);
        if model.is_empty() || radome == "NONE" {
            return None;
        }
        let want = (model, "NONE".to_string());
        self.receivers
            .iter()
            .filter(|((name, serial), _)| serial.is_empty() && antenna_key(name) == want)
            // Plusieurs écritures du même nom (casse, espaces) : choix stable.
            .min_by(|a, b| a.0 .0.cmp(&b.0 .0))
            .map(|(_, m)| (m, AntennaMatch::NoRadome))
    }

    /// Ajoute les antennes récepteur d'un autre fichier (calibrations individuelles NGS, etc.) ;
    /// celles déjà connues sont gardées.
    pub fn merge_receivers(&mut self, other: Antex) {
        for (k, v) in other.receivers {
            self.receivers.entry(k).or_insert(v);
        }
    }

    /// Noms des antennes récepteur connues (type et radôme), triés, sans doublon.
    pub fn receiver_names(&self) -> Vec<String> {
        let mut v: Vec<String> = self
            .receivers
            .keys()
            .map(|(n, _)| n.split_whitespace().collect::<Vec<_>>().join(" "))
            .collect();
        v.sort();
        v.dedup();
        v
    }

    pub fn satellite(&self, sat: Sat, t: Epoch) -> Option<&AntennaModel> {
        self.satellites
            .get(&sat)?
            .iter()
            .find(|(a, b, _)| t.diff(*a) >= 0.0 && t.diff(*b) <= 0.0)
            .map(|x| &x.2)
    }
}

/// Clé de comparaison d'un nom d'antenne : type et radôme (« NONE » par défaut), en majuscules.
pub fn antenna_key(name: &str) -> (String, String) {
    let mut it = name.split_whitespace();
    let t = it.next().unwrap_or("").to_ascii_uppercase();
    let r = it.next().unwrap_or("NONE").to_ascii_uppercase();
    (t, r)
}

// ---------------------------------------------------------------------------------------------
// Fournisseur précis

/// Dépassement admis (s) avant le premier et après le dernier point d'un SP3 : le temps de trajet
/// du signal (au plus 0,15 s) plus la demi-base de la vitesse par différences (0,5 s) de
/// `sat_state`, arrondis à 1 s. Erreur de position mesurée à 1 s du bord : au plus 0,6 mm.
const SP3_MARGE_S: f64 = 1.0;

/// Interpolation de Lagrange d'ordre `n − 1` sur `n` points (positions SP3).
fn lagrange(points: &[(f64, V3)], t: f64) -> V3 {
    let mut out = [0.0; 3];
    for (i, (ti, pi)) in points.iter().enumerate() {
        let mut l = 1.0;
        for (j, (tj, _)) in points.iter().enumerate() {
            if i != j {
                l *= (t - tj) / (ti - tj);
            }
        }
        for k in 0..3 {
            out[k] += l * pi[k];
        }
    }
    out
}

pub struct PreciseProvider<'a> {
    pub sp3: &'a Sp3,
    pub clk: Option<&'a ClockFile>,
    pub bia: Option<&'a BiasFile>,
    pub antex: Option<&'a Antex>,
    pub nav: Option<&'a NavStore>,
    /// Points d'interpolation (10 par défaut).
    pub n_points: usize,
}

impl PreciseProvider<'_> {
    fn position(&self, sat: Sat, t: Epoch) -> Option<(V3, Option<f64>)> {
        let series = self.sp3.positions.get(&sat)?;
        if series.len() < 2 {
            return None;
        }
        let t0 = series[0].0;
        let x = t.diff(t0);
        // Indice du premier point ≥ t.
        let idx = series.partition_point(|p| p.0.diff(t0) < x);
        let n = self.n_points.max(2).min(series.len());
        let start = idx.saturating_sub(n / 2).min(series.len() - n);
        let window = &series[start..start + n];
        // Pas d'extrapolation : hors des points du fichier, le polynôme s'écarte vite de l'orbite
        // (mesuré sur les SP3 IGS repro3 à 5 min, 10 points : médiane 1 cm à 60 s du dernier
        // point, 26 cm à 300 s, jusqu'à 1,4 m ; issue #177). Seule marge : `SP3_MARGE_S`.
        let span = (window[0].0.diff(t0), window[n - 1].0.diff(t0));
        if x < span.0 - SP3_MARGE_S || x > span.1 + SP3_MARGE_S {
            return None;
        }
        let pts: Vec<(f64, V3)> = window.iter().map(|p| (p.0.diff(t0), p.1)).collect();
        let pos = lagrange(&pts, x);
        // Horloge SP3 (linéaire) si pas de CLK.
        let clk = {
            let i1 = idx.clamp(1, series.len() - 1);
            let (ta, ca) = (series[i1 - 1].0, series[i1 - 1].2);
            let (tb, cb) = (series[i1].0, series[i1].2);
            match (ca, cb) {
                (Some(a), Some(b)) => {
                    let f = (t.diff(ta)) / tb.diff(ta).max(1e-9);
                    Some(a + (b - a) * f)
                }
                _ => None,
            }
        };
        Some((pos, clk))
    }

    fn clock(&self, sat: Sat, t: Epoch) -> Option<f64> {
        let clk = self.clk?;
        let s = clk.sats.get(&sat)?;
        let t0 = s[0].0;
        let x = t.diff(t0);
        let idx = s
            .partition_point(|p| p.0.diff(t0) < x)
            .clamp(1, s.len() - 1);
        let (ta, a) = s[idx - 1];
        let (tb, b) = s[idx];
        let dt = tb.diff(ta);
        if dt <= 0.0 || t.diff(ta) < -dt || tb.diff(t) < -dt {
            return None;
        }
        // Trou dans la série (enregistrements absents : le centre d'analyse a écarté le
        // satellite) : un intervalle d'au moins une fois et demie celui de ses voisins n'est pas
        // interpolé (#177 : G18, 18/07/2019, 12:42 à 12:49:30, saut de 6 m à MADR). Hypothèse :
        // une cadence régulière autour du trou (le fichier CLK n'en donne pas de nominale ici).
        // Une cadence qui change (30 s puis 60 s) fait refuser le premier pas de 60 s ; une série
        // de deux points n'a aucun voisin, et son unique intervalle n'est jamais un trou.
        let voisin = [
            idx.checked_sub(2).map(|i| ta.diff(s[i].0)),
            s.get(idx + 1).map(|p| p.0.diff(tb)),
        ]
        .into_iter()
        .flatten()
        .filter(|d| *d > 0.0)
        .fold(f64::INFINITY, f64::min);
        if dt >= 1.5 * voisin {
            // Un instant qui tombe exactement sur un bord du trou a sa mesure : elle est rendue
            // telle quelle ; seule l'interpolation par-dessus le trou est refusée.
            return if tb.diff(t) == 0.0 {
                Some(b)
            } else if t.diff(ta) == 0.0 {
                Some(a)
            } else {
                None
            };
        }
        Some(a + (b - a) * t.diff(ta) / dt)
    }
}

impl PreciseProvider<'_> {
    /// PCO satellite (m, repère du corps) de la bande `band` et axes du corps à `t_tx` ; à défaut
    /// de la bande, la première fréquence de l'ANTEX.
    fn sat_pco(&self, sat: Sat, band: u8, com: &V3, t_tx: Epoch) -> Option<(V3, (V3, V3, V3))> {
        let a = self.antex?.satellite(sat, t_tx)?;
        let pco = a
            .pco
            .get(&(sys_letter(sat.sys), band))
            .or_else(|| a.pco.get(&(sys_letter(sat.sys), 1)))
            .or_else(|| a.pco.values().next())
            .copied()?;
        let (sun, _) = sun_moon_ecef(t_tx);
        Some((pco, satellite_axes(com, &sun)))
    }
}

impl SatProvider for PreciseProvider<'_> {
    fn sat_pco_delta(&self, sat: Sat, band: u8, t_tx: Epoch) -> Option<[f64; 3]> {
        let a = self.antex?.satellite(sat, t_tx)?;
        let letter = sys_letter(sat.sys);
        // Pas de PCO propre à la bande ou à la bande 1 : rien de mieux que `sat_state`.
        let own = *a.pco.get(&(letter, band))?;
        let refp = *a.pco.get(&(letter, 1))?;
        let d = [own[0] - refp[0], own[1] - refp[1], own[2] - refp[2]];
        if d == [0.0; 3] {
            return None;
        }
        let (com, _) = self.position(sat, t_tx)?;
        let (sun, _) = sun_moon_ecef(t_tx);
        let (ex, ey, ez) = satellite_axes(&com, &sun);
        Some(std::array::from_fn(|k| {
            d[0] * ex[k] + d[1] * ey[k] + d[2] * ez[k]
        }))
    }

    fn sat_state(&self, sat: Sat, t_tx: Epoch) -> Option<SatState> {
        let (com, sp3_clk) = self.position(sat, t_tx)?;
        const H: f64 = 0.5;
        let (p1, _) = self.position(sat, t_tx - H)?;
        let (p2, _) = self.position(sat, t_tx + H)?;
        let vel = [
            (p2[0] - p1[0]) / (2.0 * H),
            (p2[1] - p1[1]) / (2.0 * H),
            (p2[2] - p1[2]) / (2.0 * H),
        ];
        // Centre de masse → centre de phase de la bande 1 (PCO satellite dans le repère du
        // corps). Les autres bandes reçoivent leur écart par `sat_pco_delta`.
        let mut pos = com;
        if let Some((pco, (ex, ey, ez))) = self.sat_pco(sat, 1, &com, t_tx) {
            for k in 0..3 {
                pos[k] += pco[0] * ex[k] + pco[1] * ey[k] + pco[2] * ez[k];
            }
        }
        let clk0 = self.clock(sat, t_tx).or(sp3_clk)?;
        // Les horloges IGS n'incluent pas la relativité périodique.
        let rel = -2.0 * models::dot(&pos, &vel) / (C * C);
        Some(SatState {
            pos,
            vel,
            clk: clk0 + rel,
            clk_drift: 0.0,
            var: 0.03 * 0.03,
            iode: 0,
        })
    }

    fn code_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<f64> {
        // OSB « à soustraire » (ns) → « à ajouter » (m).
        let ns = self.bia?.osb_ns(sat, sig, t)?;
        Some(-ns * 1e-9 * C)
    }

    fn phase_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<(f64, bool)> {
        // OSB de phase (« L1C »…) : « à soustraire » (ns) → « à ajouter » (m) ; les OSB de phase
        // des centres d'analyse (CODE, CNES, WHU) conservent la nature entière des ambiguïtés.
        let ns = self.bia?.phase_osb_ns(sat, sig, t)?;
        Some((-ns * 1e-9 * C, true))
    }

    fn glo_channel(&self, sat: Sat) -> Option<i8> {
        self.nav.and_then(|n| n.glo_channel(sat))
    }

    fn name(&self) -> &'static str {
        "précis (SP3/CLK)"
    }
}

/// Modèle d'antenne récepteur à partir d'un en-tête RINEX et d'un ANTEX (type et radôme de
/// l'en-tête ; pour le repli sur la calibration sans radôme : `Antex::receiver_or_no_radome`).
pub fn receiver_antenna(atx: &Antex, header: &RinexObsHeader) -> Option<AntennaModel> {
    atx.receiver(&header.antenna_type, &header.antenna_serial)
        .cloned()
}

// ---------------------------------------------------------------------------------------------
// Écriture : RINEX 3.04 (observations, navigation), SP3-d, horloges RINEX, SINEX BIAS

fn fortran_d(v: f64) -> String {
    // 19 caractères, mantisse à 12 décimales, exposant « D » : le format des RINEX de navigation.
    let s = format!("{:.12E}", v);
    let (m, e) = s.split_once('E').unwrap_or((&s, "0"));
    let e: i32 = e.parse().unwrap_or(0);
    format!("{m:>15}D{e:+03}")
}

fn rinex_header_line(content: &str, label: &str) -> String {
    format!("{content:<60}{label}\n")
}

/// Version RINEX écrite : 3.04 (ce que l'IGS exige au minimum), 3.05 (dernière 3.x, décembre
/// 2020 : même structure que 3.04, codes de signaux BeiDou-3, QZSS et NavIC complétés) ou 4.02
/// (archives IGS depuis juillet 2023 : navigation par enregistrements `> EPH`, `> ION`…).
#[derive(Debug, Clone, Copy, PartialEq)]
pub enum RinexVersion {
    V304,
    V305,
    V402,
}

impl RinexVersion {
    pub fn from_f64(v: f64) -> Self {
        if v >= 4.0 {
            RinexVersion::V402
        } else if v >= 3.045 {
            RinexVersion::V305
        } else {
            RinexVersion::V304
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            RinexVersion::V304 => "3.04",
            RinexVersion::V305 => "3.05",
            RinexVersion::V402 => "4.02",
        }
    }
}

/// Ligne `PGM / RUN BY / DATE` : programme, agence, date de création (UTC).
fn rinex_pgm_line(now_unix_s: f64) -> String {
    rinex_pgm_line_by(now_unix_s, "", "")
}

fn rinex_pgm_line_by(now_unix_s: f64, program: &str, agency: &str) -> String {
    let t = Epoch::from_unix_utc(now_unix_s);
    let (y, m, d, h, mi, s) = t.to_utc();
    let program = if program.is_empty() {
        concat!("rtkc-hub ", env!("CARGO_PKG_VERSION"))
    } else {
        program
    };
    let agency = if agency.is_empty() {
        "Hub de RTK Community"
    } else {
        agency
    };
    rinex_header_line(
        &format!(
            "{:<20.20}{:<20.20}{:<20}",
            program,
            agency,
            format!("{y:04}{m:02}{d:02} {h:02}{mi:02}{:02} UTC", s as u32)
        ),
        "PGM / RUN BY / DATE",
    )
}

/// Instant de création des fichiers : l'horloge du système (0 dans les essais, pour des
/// sorties reproductibles).
fn creation_time() -> f64 {
    if cfg!(test) {
        0.0
    } else {
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map(|d| d.as_secs_f64())
            .unwrap_or(0.0)
    }
}

/// Écrit un RINEX d'observations complet (3.04, 3.05 ou 4.02 selon `header.version`). Les types
/// d'observation sont ceux de l'en-tête ; une observation absente laisse son champ vide. Les
/// époques sont en temps GPS. Les canaux GLONASS de l'en-tête sont complétés par ceux des
/// observations (MSM). Pour un fichier long écrit au fil de l'eau : `rinex_obs_header` puis
/// `rinex_obs_epoch` époque par époque.
pub fn write_rinex_obs(header: &RinexObsHeader, epochs: &[EpochObs]) -> String {
    write_rinex_obs_dated(header, epochs, creation_time())
}

/// Comme [`write_rinex_obs`], avec la date de création donnée (secondes Unix, UTC) au lieu de
/// l'horloge du système : un fichier qui ne dépend que de ses entrées (simulateur, essais).
pub fn write_rinex_obs_dated(
    header: &RinexObsHeader,
    epochs: &[EpochObs],
    created_unix_s: f64,
) -> String {
    let mut h = header.clone();
    add_glo_channels(&mut h, epochs);
    let mut out = rinex_obs_header_dated(&h, epochs.first().map(|e| e.t), created_unix_s);
    for e in epochs {
        rinex_obs_epoch(&h, e, &mut out);
    }
    out
}

/// Ajoute à l'en-tête les canaux GLONASS portés par les observations.
pub fn add_glo_channels(header: &mut RinexObsHeader, epochs: &[EpochObs]) {
    for e in epochs {
        for so in &e.sats {
            if let (Sys::Glonass, Some(k)) = (so.sat.sys, so.glo_channel) {
                header.glo_channels.entry(so.sat).or_insert(k);
            }
        }
    }
}

/// En-tête RINEX d'observations ; `first` : première époque du fichier (TIME OF FIRST OBS, LEAP
/// SECONDS). Les canaux GLONASS sont ceux de `header.glo_channels`.
pub fn rinex_obs_header(header: &RinexObsHeader, first: Option<Epoch>) -> String {
    rinex_obs_header_dated(header, first, creation_time())
}

fn rinex_obs_header_dated(
    header: &RinexObsHeader,
    first: Option<Epoch>,
    created_unix_s: f64,
) -> String {
    let version = RinexVersion::from_f64(header.version);
    let mut out = String::new();
    out.push_str(&rinex_header_line(
        &format!(
            "{:>9}{:11}{:<20}{:<20}",
            version.label(),
            "",
            "OBSERVATION DATA",
            "M: Mixed"
        ),
        "RINEX VERSION / TYPE",
    ));
    out.push_str(&rinex_pgm_line_by(
        created_unix_s,
        &header.program,
        &header.agency,
    ));
    out.push_str(&rinex_header_line(&header.marker, "MARKER NAME"));
    out.push_str(&rinex_header_line("GEODETIC", "MARKER TYPE"));
    out.push_str(&rinex_header_line(
        &format!(
            "{:<20}{:<40.40}",
            "",
            if header.agency.is_empty() {
                "Hub de RTK Community"
            } else {
                header.agency.as_str()
            }
        ),
        "OBSERVER / AGENCY",
    ));
    out.push_str(&rinex_header_line(
        &format!("{:<20}{:<20}{:<20}", "", header.receiver_type, ""),
        "REC # / TYPE / VERS",
    ));
    out.push_str(&rinex_header_line(
        &format!("{:<20}{:<20}", header.antenna_serial, header.antenna_type),
        "ANT # / TYPE",
    ));
    let p = header.approx_xyz.unwrap_or([0.0; 3]);
    out.push_str(&rinex_header_line(
        &format!("{:14.4}{:14.4}{:14.4}", p[0], p[1], p[2]),
        "APPROX POSITION XYZ",
    ));
    let d = header.antenna_delta_hen;
    out.push_str(&rinex_header_line(
        &format!("{:14.4}{:14.4}{:14.4}", d[0], d[1], d[2]),
        "ANTENNA: DELTA H/E/N",
    ));
    let mut systems: Vec<(&Sys, &Vec<String>)> = header.obs_types.iter().collect();
    systems.sort_by_key(|(s, _)| **s as u8);
    for (sys, types) in &systems {
        let mut i = 0;
        let mut first = true;
        while i < types.len() || first {
            let chunk: Vec<String> = types
                .iter()
                .skip(i)
                .take(13)
                .map(|t| format!(" {t:<3}"))
                .collect();
            let head = if first {
                format!("{}  {:>3}", sys_letter(**sys), types.len())
            } else {
                "      ".to_string()
            };
            out.push_str(&rinex_header_line(
                &format!("{head}{}", chunk.join("")),
                "SYS / # / OBS TYPES",
            ));
            first = false;
            i += 13;
        }
    }
    // C/N0 en dB-Hz pour les observations S.
    if header
        .obs_types
        .values()
        .flatten()
        .any(|t| t.starts_with('S'))
    {
        out.push_str(&rinex_header_line("DBHZ", "SIGNAL STRENGTH UNIT"));
    }
    if let Some(iv) = header.interval {
        out.push_str(&rinex_header_line(&format!("{iv:10.3}"), "INTERVAL"));
    }
    if let Some(t0) = first {
        let (y, m, d, h, mi, s) = t0.to_gps_civil();
        out.push_str(&rinex_header_line(
            &format!("{y:6}{m:6}{d:6}{h:6}{mi:6}{s:13.7}     GPS"),
            "TIME OF FIRST OBS",
        ));
    }
    if !header.glo_channels.is_empty() {
        let mut ch: Vec<(&Sat, &i8)> = header.glo_channels.iter().collect();
        ch.sort_by_key(|(s, _)| s.prn);
        let mut line = format!("{:3}", ch.len());
        for (k, (sat, c)) in ch.iter().enumerate() {
            if k > 0 && k % 8 == 0 {
                out.push_str(&rinex_header_line(&line, "GLONASS SLOT / FRQ #"));
                line = "   ".to_string();
            }
            line.push_str(&format!(" R{:02} {:2}", sat.prn, c));
        }
        out.push_str(&rinex_header_line(&line, "GLONASS SLOT / FRQ #"));
    } else if header.obs_types.contains_key(&Sys::Glonass) {
        // Obligatoire avec GLONASS : aucun canal connu (ni éphéméride ni MSM étendu).
        out.push_str(&rinex_header_line("  0", "GLONASS SLOT / FRQ #"));
    }
    if version != RinexVersion::V402 {
        // RINEX 3.0x : enregistrements obligatoires (dépréciés en 4.0x). Alignement des phases et
        // biais code-phase GLONASS inconnus : champs laissés vides, comme le prévoit le format.
        for (sys, types) in &systems {
            if types.iter().any(|t| t.starts_with('L')) {
                out.push_str(&rinex_header_line(
                    sys_letter(**sys).to_string().as_str(),
                    "SYS / PHASE SHIFT",
                ));
            }
        }
        if header.obs_types.contains_key(&Sys::Glonass) {
            out.push_str(&rinex_header_line("", "GLONASS COD/PHS/BIS"));
        }
    }
    if let Some(t0) = first {
        let leap = crate::time::leap_seconds(t0.sec);
        out.push_str(&rinex_header_line(&format!("{leap:6}"), "LEAP SECONDS"));
    }
    out.push_str(&rinex_header_line("", "END OF HEADER"));
    out
}

/// Enregistrement RINEX d'une époque (ligne `>` puis une ligne par satellite d'un système
/// déclaré), ajouté à `out`.
pub fn rinex_obs_epoch(header: &RinexObsHeader, e: &EpochObs, out: &mut String) {
    let (y, m, d, h, mi, s) = e.t.to_gps_civil();
    let sats: Vec<&SatObs> = e
        .sats
        .iter()
        .filter(|so| header.obs_types.contains_key(&so.sat.sys))
        .collect();
    out.push_str(&format!(
        "> {y:4} {m:02} {d:02} {h:02} {mi:02}{s:11.7}  0{:3}\n",
        sats.len()
    ));
    for so in sats {
        let types = &header.obs_types[&so.sat.sys];
        let mut line = format!("{}{:02}", sys_letter(so.sat.sys), so.sat.prn);
        for ty in types {
            let Some(sig) = ty.get(1..).and_then(Signal::parse) else {
                line.push_str(&" ".repeat(16));
                continue;
            };
            let sg = so.signals.iter().find(|x| x.sig == sig);
            let (v, lli) = match (ty.as_bytes()[0], sg) {
                (b'C', Some(x)) => (x.code, ' '),
                (b'L', Some(x)) => (
                    x.phase,
                    match (x.slip, x.half_cycle) {
                        (true, true) => '3',
                        (true, false) => '1',
                        (false, true) => '2',
                        _ => ' ',
                    },
                ),
                (b'D', Some(x)) => (x.doppler, ' '),
                (b'S', Some(x)) => (x.cnr, ' '),
                _ => (None, ' '),
            };
            match v {
                Some(v) => line.push_str(&format!("{v:14.3}{lli} ")),
                None => line.push_str(&" ".repeat(16)),
            }
        }
        out.push_str(line.trim_end());
        out.push('\n');
    }
}

/// Écrit un RINEX 3.04 de navigation à partir d'un magasin (éphémérides de Kepler et GLONASS).
pub fn write_rinex_nav(nav: &NavStore) -> String {
    write_rinex_nav_version(nav, RinexVersion::V304)
}

/// Type de message de navigation d'une éphéméride, au sens des enregistrements `> EPH` du
/// RINEX 4 (LNAV, INAV, FNAV, D1, D2, FDMA).
fn nav_record_type(e: &Ephemeris) -> &'static str {
    match e {
        Ephemeris::Kepler(k) => match (k.sat.sys, k.source) {
            (Sys::Galileo, EphSource::GalFnav) => "FNAV",
            (Sys::Galileo, _) => "INAV",
            // BeiDou : GEO (PRN 1–5 et 59–63) en D2, MEO et IGSO en D1.
            (Sys::Beidou, _) if k.sat.prn <= 5 || k.sat.prn >= 59 => "D2",
            (Sys::Beidou, _) => "D1",
            _ => "LNAV",
        },
        Ephemeris::Glonass(_) => "FDMA",
    }
}

/// Écrit un RINEX de navigation, en 3.04 ou en 4.02 (chaque éphéméride précédée de son
/// enregistrement `> EPH <satellite> <type>` ; GLONASS FDMA avec sa quatrième ligne de
/// drapeaux d'état, à zéro faute d'information dans le message 1020).
pub fn write_rinex_nav_version(nav: &NavStore, version: RinexVersion) -> String {
    write_rinex_nav_dated(nav, version, creation_time())
}

/// Comme [`write_rinex_nav_version`], avec la date de création donnée (secondes Unix, UTC) au
/// lieu de l'horloge du système.
pub fn write_rinex_nav_dated(nav: &NavStore, version: RinexVersion, created_unix_s: f64) -> String {
    let mut out = String::new();
    out.push_str(&rinex_header_line(
        &format!(
            "{:>9}{:11}{:<20}{:<20}",
            version.label(),
            "",
            match version {
                RinexVersion::V304 | RinexVersion::V305 | RinexVersion::V402 => "N: GNSS NAV DATA",
            },
            "M: Mixed"
        ),
        "RINEX VERSION / TYPE",
    ));
    out.push_str(&rinex_pgm_line(created_unix_s));
    out.push_str(&rinex_header_line("", "END OF HEADER"));
    let mut sats = nav.sats();
    sats.sort();
    for sat in sats {
        let mut ephs: Vec<&Ephemeris> = nav.all(sat).collect();
        ephs.sort_by(|a, b| a.toe().diff(b.toe()).total_cmp(&0.0));
        for e in ephs {
            if version == RinexVersion::V402 {
                out.push_str(&format!(
                    "> EPH {}{:02} {}\n",
                    sys_letter(sat.sys),
                    sat.prn,
                    nav_record_type(e)
                ));
            }
            match e {
                Ephemeris::Kepler(k) => {
                    let (y, m, d, h, mi, s) = match sat.sys {
                        Sys::Beidou => {
                            Epoch::new(k.toc.sec - crate::time::BDT_GPS_OFFSET_S, k.toc.frac)
                                .to_gps_civil()
                        }
                        _ => k.toc.to_gps_civil(),
                    };
                    out.push_str(&format!(
                        "{}{:02} {y:4} {m:02} {d:02} {h:02} {mi:02} {:02}{}{}{}\n",
                        sys_letter(sat.sys),
                        sat.prn,
                        s.round() as u32,
                        fortran_d(k.af0),
                        fortran_d(k.af1),
                        fortran_d(k.af2)
                    ));
                    let (week, toe_s) = match sat.sys {
                        Sys::Beidou => k.toe.to_bdt(),
                        _ => k.toe.to_gps(),
                    };
                    let (week, toe_s) = (week as f64, toe_s);
                    let toc_tow = match sat.sys {
                        Sys::Beidou => k.toc.to_bdt().1,
                        _ => k.toc.to_gps().1,
                    };
                    let iode = k.iode as f64;
                    // Ligne 6 : IDOT, codes L2 (GPS) ou sources de données (Galileo), semaine, drapeau.
                    let (l6b, l6d) = match sat.sys {
                        Sys::Galileo => (
                            if k.source == EphSource::GalFnav {
                                258.0
                            } else {
                                516.0
                            },
                            0.0,
                        ),
                        Sys::Beidou => (0.0, 0.0),
                        _ => (1.0, 0.0),
                    };
                    // Ligne 7 : précision (m), santé, TGD / BGD ; ligne 8 : temps de transmission, IODC / AODC.
                    let (l7a, l7c, l7d) = match sat.sys {
                        Sys::Galileo => (sisa_m_from_index(k.ura_index), k.tgd[0], k.tgd[1]),
                        Sys::Beidou => (ura_m_from_index(k.ura_index), k.tgd[0], k.tgd[1]),
                        _ => (ura_m_from_index(k.ura_index), k.tgd[0], k.iodc as f64),
                    };
                    let l8b = if sat.sys == Sys::Beidou {
                        k.iodc as f64
                    } else {
                        4.0
                    };
                    let rows: [[f64; 4]; 7] = [
                        [iode, k.crs, k.delta_n, k.m0],
                        [k.cuc, k.e, k.cus, k.sqrt_a],
                        [toe_s, k.cic, k.omega0, k.cis],
                        [k.i0, k.crc, k.omega, k.omega_dot],
                        [k.idot, l6b, week, l6d],
                        [l7a, k.health as f64, l7c, l7d],
                        [toc_tow, l8b, 0.0, 0.0],
                    ];
                    for r in rows.iter() {
                        out.push_str(&format!(
                            "    {}{}{}{}\n",
                            fortran_d(r[0]),
                            fortran_d(r[1]),
                            fortran_d(r[2]),
                            fortran_d(r[3])
                        ));
                    }
                }
                Ephemeris::Glonass(g) => {
                    let (y, m, d, h, mi, s) = g.toe.to_utc();
                    out.push_str(&format!(
                        "R{:02} {y:4} {m:02} {d:02} {h:02} {mi:02} {:02}{}{}{}\n",
                        sat.prn,
                        s.round() as u32,
                        fortran_d(-g.taun),
                        fortran_d(g.gamn),
                        fortran_d(g.toe.to_glonass_tod())
                    ));
                    let health = if g.healthy { 0.0 } else { 1.0 };
                    let rows = [
                        [g.pos[0] / 1e3, g.vel[0] / 1e3, g.acc[0] / 1e3, health],
                        [
                            g.pos[1] / 1e3,
                            g.vel[1] / 1e3,
                            g.acc[1] / 1e3,
                            g.channel as f64,
                        ],
                        [
                            g.pos[2] / 1e3,
                            g.vel[2] / 1e3,
                            g.acc[2] / 1e3,
                            g.age_days as f64,
                        ],
                    ];
                    for r in rows {
                        out.push_str(&format!(
                            "    {}{}{}{}\n",
                            fortran_d(r[0]),
                            fortran_d(r[1]),
                            fortran_d(r[2]),
                            fortran_d(r[3])
                        ));
                    }
                    if version == RinexVersion::V402 {
                        // Drapeaux d'état, Δτ L1/L2, URAI, drapeaux de santé : absents du 1020.
                        out.push_str(&format!(
                            "    {}{}{}{}\n",
                            fortran_d(0.0),
                            fortran_d(0.0),
                            fortran_d(0.0),
                            fortran_d(0.0)
                        ));
                    }
                }
            }
        }
    }
    out
}

fn ura_m_from_index(i: u8) -> f64 {
    const URA: [f64; 16] = [
        2.4, 3.4, 4.85, 6.85, 9.65, 13.65, 24.0, 48.0, 96.0, 192.0, 384.0, 768.0, 1536.0, 3072.0,
        6144.0, 6144.0,
    ];
    URA[(i as usize).min(15)]
}

fn sisa_m_from_index(i: u8) -> f64 {
    let i = i as f64;
    if i <= 49.0 {
        i * 0.01
    } else if i <= 74.0 {
        0.5 + (i - 50.0) * 0.02
    } else if i <= 99.0 {
        1.0 + (i - 75.0) * 0.04
    } else if i <= 125.0 {
        2.0 + (i - 100.0) * 0.16
    } else {
        -1.0
    }
}

/// Écrit un SP3-d : par époque (temps GPS), positions ECEF (m) et horloges (s) des satellites.
pub fn write_sp3(epochs: &[Sp3Epoch], interval_s: f64) -> String {
    let mut out = String::new();
    let Some(first) = epochs.first() else {
        return out;
    };
    let (y, m, d, h, mi, s) = first.0.to_gps_civil();
    let (week, tow) = first.0.to_gps();
    let mjd = (first.0.sec + crate::time::GPS_EPOCH_UNIX) as f64 / 86_400.0 + 40_587.0;
    let mut sats: Vec<Sat> = epochs
        .iter()
        .flat_map(|(_, v)| v.iter().map(|x| x.0))
        .collect();
    sats.sort();
    sats.dedup();
    out.push_str(&format!(
        "#dP{y:4} {m:2} {d:2} {h:2} {mi:2} {s:11.8} {:7} ORBIT IGS20 FIT  HUB\n",
        epochs.len()
    ));
    out.push_str(&format!(
        "## {week:4} {tow:15.8} {interval_s:14.8} {:5} {:15.13}\n",
        mjd.floor() as i64,
        mjd.fract()
    ));
    for (i, chunk) in sats.chunks(17).enumerate() {
        let head = if i == 0 {
            format!("+  {:3}   ", sats.len())
        } else {
            "+        ".to_string()
        };
        let mut line = head;
        for k in 0..17 {
            match chunk.get(k) {
                Some(s) => line.push_str(&format!("{}{:02}", sys_letter(s.sys), s.prn)),
                None => line.push_str("  0"),
            }
        }
        out.push_str(&line);
        out.push('\n');
    }
    for _ in 0..sats.len().div_ceil(17).max(1) {
        out.push_str("++         0  0  0  0  0  0  0  0  0  0  0  0  0  0  0  0  0\n");
    }
    out.push_str("%c M  cc GPS ccc cccc cccc cccc cccc ccccc ccccc ccccc ccccc\n");
    out.push_str("%c cc cc ccc ccc cccc cccc cccc cccc ccccc ccccc ccccc ccccc\n");
    out.push_str("%f  1.2500000  1.025000000  0.00000000000  0.000000000000000\n");
    out.push_str("%f  0.0000000  0.000000000  0.00000000000  0.000000000000000\n");
    out.push_str("%i    0    0    0    0      0      0      0      0         0\n");
    out.push_str("%i    0    0    0    0      0      0      0      0         0\n");
    out.push_str("/* Hub de RTK Community                                              \n");
    for (t, v) in epochs {
        let (y, m, d, h, mi, s) = t.to_gps_civil();
        out.push_str(&format!("*  {y:4} {m:2} {d:2} {h:2} {mi:2} {s:11.8}\n"));
        let mut v: Vec<&(Sat, V3, Option<f64>)> = v.iter().collect();
        v.sort_by_key(|x| x.0);
        for (sat, p, clk) in v {
            out.push_str(&format!(
                "P{}{:02}{:14.6}{:14.6}{:14.6}{:14.6}\n",
                sys_letter(sat.sys),
                sat.prn,
                p[0] / 1e3,
                p[1] / 1e3,
                p[2] / 1e3,
                clk.map(|c| c * 1e6).unwrap_or(999_999.999_999)
            ));
        }
    }
    out.push_str("EOF\n");
    out
}

/// Écrit un fichier d'horloges RINEX 3.04 (enregistrements AS, secondes, temps GPS).
pub fn write_clk(epochs: &[ClkEpoch]) -> String {
    let mut out = String::new();
    out.push_str(&rinex_header_line(
        &format!("{:>9}{:11}{:<20}", "3.04", "", "C"),
        "RINEX VERSION / TYPE",
    ));
    out.push_str(&rinex_header_line(
        &format!("{:<20}{:<20}{:<20}", "rtkc-hub", "", "20261031 000000 GPS"),
        "PGM / RUN BY / DATE",
    ));
    out.push_str(&rinex_header_line("GPS", "TIME SYSTEM ID"));
    out.push_str(&rinex_header_line(
        &format!("{:6}    AS", 1),
        "# / TYPES OF DATA",
    ));
    out.push_str(&rinex_header_line("", "END OF HEADER"));
    for (t, v) in epochs {
        let (y, m, d, h, mi, s) = t.to_gps_civil();
        let mut v: Vec<&(Sat, f64)> = v.iter().collect();
        v.sort_by_key(|x| x.0);
        for (sat, c) in v {
            out.push_str(&format!(
                "AS {}{:02}  {y:4} {m:02} {d:02} {h:02} {mi:02} {s:9.6}  1   {:19.12E}\n",
                sys_letter(sat.sys),
                sat.prn,
                c
            ));
        }
    }
    out
}

/// Écrit un SINEX BIAS v1.00 d'OSB satellites : (satellite, signal, phase ?, valeur ns), valable
/// de `start` à `end`.
pub fn write_bia(osb: &[(Sat, Signal, bool, f64)], start: Epoch, end: Epoch) -> String {
    let sinex = |t: Epoch| {
        let (y, m, d, h, mi, s) = t.to_gps_civil();
        let doy = crate::time::days_from_civil(y, m, d) - crate::time::days_from_civil(y, 1, 1) + 1;
        format!(
            "{y:04}:{doy:03}:{:05}",
            h as i64 * 3600 + mi as i64 * 60 + s as i64
        )
    };
    let mut out = String::new();
    out.push_str(&format!(
        "%=BIA 1.00 HUB {} HUB {} {} A {:08}\n",
        sinex(start),
        sinex(start),
        sinex(end),
        osb.len()
    ));
    out.push_str("+BIAS/SOLUTION\n");
    out.push_str("*BIAS SVN_ PRN STATION__ OBS1 OBS2 BIAS_START____ BIAS_END______ UNIT __ESTIMATED_VALUE____ _STD_DEV___\n");
    for (sat, sig, phase, ns) in osb {
        out.push_str(&format!(
            " OSB  {}000 {}{:02}           {}{}{}       {} {} ns   {:21.4} {:11.4}\n",
            sys_letter(sat.sys),
            sys_letter(sat.sys),
            sat.prn,
            if *phase { 'L' } else { 'C' },
            sig.band,
            sig.attr,
            sinex(start),
            sinex(end),
            ns,
            0.01
        ));
    }
    out.push_str("-BIAS/SOLUTION\n");
    out.push_str("%=ENDBIA\n");
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Fichiers altérés (audit du 10/11) : une seconde « nan » dans un CLK, une ligne ANTEX de
    /// moins de 8 octets dans un bloc de fréquence. Aucune panique : la ligne est ignorée.
    #[test]
    fn fichiers_alteres_sans_panique() {
        let clk = "     3.00           C                                       RINEX VERSION / TYPE\n                                                            END OF HEADER\nAS G05  2026 10 31 01 00  0.000000  2    1.000000000000E-04  1.0E-11\nAS G05  2026 10 31 01 05  nan       2    1.300000000000E-04  1.0E-11\nAS G05  2026 10 31 01 10  inf       2    1.300000000000E-04  1.0E-11\n";
        let _ = parse_clk(clk);
        let atx = "     1.4            M                                       ANTEX VERSION / SYST\n                                                            END OF HEADER\n                                                            START OF ANTENNA\nTRM59800.00     NONE                                        TYPE / SERIAL NO\n     5.0                                                    DAZI\n   0.0  90.0   5.0                                          ZEN1 / ZEN2 / DZEN\n     1                                                      # OF FREQUENCIES\n   G01                                                      START OF FREQUENCY\n      1.00      2.00    100.00                              NORTH / EAST / UP\n NOAZI\n 0.0\né\n                                                            END OF FREQUENCY\n                                                            END OF ANTENNA\n";
        let _ = parse_antex(atx);
    }

    #[test]
    fn rinex_obs() {
        let text = "\
     3.04           OBSERVATION DATA    M: Mixed            RINEX VERSION / TYPE
CT01                                                        MARKER NAME
12345               TRM59800.00     NONE                    ANT # / TYPE
  4627851.7652   119640.0711  4372993.5263                  APPROX POSITION XYZ
        1.5000        0.0000        0.0000                  ANTENNA: DELTA H/E/N
G    6 C1C L1C S1C C2W L2W S2W                              SYS / # / OBS TYPES
E    4 C1C L1C C5Q L5Q                                      SYS / # / OBS TYPES
    30.000                                                  INTERVAL
                                                            END OF HEADER
> 2026 10 31 12 00  0.0000000  0  3
G05  21234567.891   111594827.237          45.000    21234570.123    86961234.5677         40.000
E11  23456789.012   123262600.3452   22345678.900
G07  20123456.789   105756000.123
> 2026 10 31 12 00 30.0000000  4  1
COMMENT LINE
> 2026 10 31 12 00 30.0000000  0  1
G05  21234000.000   111591000.000          45.000    21234003.000    86958000.000          40.000
";
        let r = parse_rinex_obs(text).unwrap();
        assert_eq!(r.header.marker, "CT01");
        assert_eq!(r.header.antenna_type, "TRM59800.00     NONE");
        assert_eq!(r.header.antenna_delta_hen[0], 1.5);
        assert_eq!(r.header.obs_types[&Sys::Gps].len(), 6);
        assert_eq!(r.epochs.len(), 2);
        let e = &r.epochs[0];
        // Époques RINEX en temps GPS : samedi 31/10/2026 12:00 → semaine 2442, 6 × 86 400 + 43 200.
        assert_eq!(e.t.to_gps(), (2442, 561_600.0));
        assert_eq!(
            e.t.to_utc().3,
            11,
            "11:59:42 UTC (18 s de secondes intercalaires)"
        );
        assert_eq!(e.sats.len(), 3);
        let g05 = e.sat(Sat::new(Sys::Gps, 5)).unwrap();
        let s1 = g05.signal(Signal::new(1, 'C')).unwrap();
        assert!((s1.code.unwrap() - 21_234_567.891).abs() < 1e-6);
        assert!((s1.phase.unwrap() - 111_594_827.237).abs() < 1e-6);
        assert_eq!(s1.cnr, Some(45.0));
        let s2 = g05.signal(Signal::new(2, 'W')).unwrap();
        assert!(s2.slip, "LLI 7 → saut");
        let e11 = e.sat(Sat::new(Sys::Galileo, 11)).unwrap();
        assert!(e11.signal(Signal::new(1, 'C')).unwrap().half_cycle);
        assert!(e11.signal(Signal::new(5, 'Q')).unwrap().phase.is_none());
        assert!(e
            .sat(Sat::new(Sys::Gps, 7))
            .unwrap()
            .signal(Signal::new(1, 'C'))
            .unwrap()
            .phase
            .is_some());
    }

    /// Un enregistrement SBAS n'a que trois lignes de suite (RINEX 3 et 4) : lu comme un GPS
    /// (sept lignes), il avalait le début de l'enregistrement suivant, perdu en silence.
    #[test]
    fn rinex_nav_sbas_n_avale_pas_le_suivant() {
        let text = "\
     3.04           N: GNSS NAV DATA    M: Mixed            RINEX VERSION / TYPE
                                                            END OF HEADER
S20 2026 10 31 11 59 44 1.000000000000D-08 0.000000000000D+00 5.592000000000D+05
     4.069000000000D+04 0.000000000000D+00 0.000000000000D+00 0.000000000000D+00
     1.000000000000D+03 0.000000000000D+00 0.000000000000D+00 3.276700000000D+04
     0.000000000000D+00 0.000000000000D+00 0.000000000000D+00 1.500000000000D+01
G05 2026 10 31 12 00 00 1.500000000000D-04-2.000000000000D-12 0.000000000000D+00
     3.300000000000D+01 1.250000000000D+01 4.712388980385D-09 9.424777960769D-01
     6.000000000000D-07 1.230000000000D-02 7.000000000000D-06 5.153700000000D+03
     5.616000000000D+05 1.000000000000D-07-1.884955592154D+00 2.000000000000D-07
     9.738937226161D-01 2.000000000000D+02 2.827433388231D+00-7.853981633974D-09
     1.000000000000D-10 1.000000000000D+00 2.442000000000D+03 0.000000000000D+00
     2.400000000000D+00 0.000000000000D+00 1.000000000000D-08 3.300000000000D+01
     5.544000000000D+05 4.000000000000D+00
";
        let mut nav = NavStore::new();
        parse_rinex_nav(text, &mut nav).unwrap();
        let t = Epoch::from_gps(2442, 561_600.0 + 10.0);
        assert!(
            nav.select(Sat::new(Sys::Gps, 5), t).is_some(),
            "G05, après un enregistrement SBAS, perdu"
        );
    }

    #[test]
    fn rinex_nav() {
        let text = "\
     3.04           N: GNSS NAV DATA    M: Mixed            RINEX VERSION / TYPE
                                                            END OF HEADER
G05 2026 10 31 12 00 00 1.500000000000D-04-2.000000000000D-12 0.000000000000D+00
     3.300000000000D+01 1.250000000000D+01 4.712388980385D-09 9.424777960769D-01
     6.000000000000D-07 1.230000000000D-02 7.000000000000D-06 5.153700000000D+03
     5.616000000000D+05 1.000000000000D-07-1.884955592154D+00 2.000000000000D-07
     9.738937226161D-01 2.000000000000D+02 2.827433388231D+00-7.853981633974D-09
     1.000000000000D-10 1.000000000000D+00 2.442000000000D+03 0.000000000000D+00
     2.400000000000D+00 0.000000000000D+00 1.000000000000D-08 3.300000000000D+01
     5.544000000000D+05 4.000000000000D+00
E11 2026 10 31 12 00 00 1.000000000000D-05 1.000000000000D-12 0.000000000000D+00
     1.200000000000D+02 1.250000000000D+01 4.712388980385D-09 9.424777960769D-01
     6.000000000000D-07 1.230000000000D-02 7.000000000000D-06 5.440600000000D+03
     5.616000000000D+05 1.000000000000D-07-1.884955592154D+00 2.000000000000D-07
     9.738937226161D-01 2.000000000000D+02 2.827433388231D+00-7.853981633974D-09
     1.000000000000D-10 5.160000000000D+02 2.442000000000D+03 0.000000000000D+00
     3.120000000000D+00 0.000000000000D+00 2.000000000000D-09 3.000000000000D-09
     5.544000000000D+05
R05 2026 10 31 11 45 00-2.000000000000D-05 1.000000000000D-12 2.952000000000D+05
     1.234567800000D+04-1.234567000000D+00 1.000000000000D-09 0.000000000000D+00
    -2.000050000000D+04 2.500000000000D+00-1.000000000000D-09-3.000000000000D+00
     8.000250000000D+03 5.000000000000D-01 0.000000000000D+00 1.000000000000D+00
";
        let mut nav = NavStore::new();
        assert_eq!(parse_rinex_nav(text, &mut nav).unwrap(), 3);
        let t = Epoch::from_gps(2442, 561_600.0 + 10.0);
        let g = nav.select(Sat::new(Sys::Gps, 5), t).unwrap();
        let Ephemeris::Kepler(k) = g else { panic!() };
        assert_eq!(k.iode, 33);
        assert!((k.m0 - 0.942_477_796_076_9).abs() < 1e-12);
        assert!((k.crc - 200.0).abs() < 1e-9 && (k.tgd[0] - 1e-8).abs() < 1e-15);
        assert_eq!(k.toe.to_gps(), (2442, 561_600.0));
        // toc = 2026-10-31 12:00:00 GPS (samedi : jour 6 de la semaine 2442).
        assert_eq!(k.toc.to_gps(), (2442, 561_600.0));
        let e = nav.select(Sat::new(Sys::Galileo, 11), t).unwrap();
        let Ephemeris::Kepler(k) = e else { panic!() };
        assert_eq!((k.iode, k.source), (120, EphSource::GalInav));
        assert!((k.tgd[1] - 3e-9).abs() < 1e-15);
        assert_eq!(k.ura_index, 100 + 7); // 3,12 m → 100 + (1,12/0,16 = 7)
        let r = nav.select(Sat::new(Sys::Glonass, 5), t).unwrap();
        let Ephemeris::Glonass(g) = r else { panic!() };
        assert_eq!(g.channel, -3);
        assert!((g.pos[0] - 12_345_678.0).abs() < 1e-3);
        assert!((g.taun - 2e-5).abs() < 1e-12);
        // 11:45 UTC = 14:45 MSK → tb = 885 min.
        assert_eq!(g.iode, (885 / 15) & 0x7f);
    }

    #[test]
    fn sp3_et_clk_et_interpolation() {
        // Orbite circulaire synthétique échantillonnée toutes les 15 min : l'interpolation de
        // Lagrange à 10 points doit rendre la position au millimètre et la vitesse au mm/s.
        let mut text = String::from("#dP2026 10 31 00 00 00.00000000      96 ORBIT IGS20 FIT  IGS\n## 2442 259200.00000000   900.00000000 61344 0.0000000000000\n%c G  cc GPS ccc cccc cccc cccc cccc ccccc ccccc ccccc ccccc\n");
        let a = 26_559_700.0f64;
        let n = (crate::eph::MU_GPS / (a * a * a)).sqrt();
        let t0 = Epoch::from_gps_civil(2026, 10, 31, 0, 0, 0.0);
        for k in 0..20 {
            let (y, mo, d, h, mi, s) = (t0 + k as f64 * 900.0).to_gps_civil();
            text.push_str(&format!("*  {y} {mo:02} {d:02} {h:02} {mi:02} {s:11.8}\n"));
            let th = n * k as f64 * 900.0;
            let (x, yy) = (a * th.cos() / 1e3, a * th.sin() / 1e3);
            text.push_str(&format!(
                "PG05{x:14.6}{yy:14.6}{:14.6}{:14.6}\n",
                0.0, 123.456789
            ));
        }
        let sp3 = parse_sp3(&text).unwrap();
        assert_eq!(sp3.positions[&Sat::new(Sys::Gps, 5)].len(), 20);
        let clk_text = "     3.00           C                                       RINEX VERSION / TYPE\n                                                            END OF HEADER\nAS G05  2026 10 31 01 00  0.000000  2    1.000000000000E-04  1.0E-11\nAS G05  2026 10 31 01 05  0.000000  2    1.300000000000E-04  1.0E-11\n";
        let clk = parse_clk(clk_text).unwrap();
        let prov = PreciseProvider {
            sp3: &sp3,
            clk: Some(&clk),
            bia: None,
            antex: None,
            nav: None,
            n_points: 10,
        };
        let t = t0 + 3600.0 + 100.0;
        let st = prov.sat_state(Sat::new(Sys::Gps, 5), t).unwrap();
        let th = n * 3700.0;
        let truth = [a * th.cos(), a * th.sin(), 0.0];
        let vtruth = [-a * n * th.sin(), a * n * th.cos(), 0.0];
        assert!(
            models::norm(&models::sub(&st.pos, &truth)) < 2e-3,
            "{:?}",
            models::sub(&st.pos, &truth)
        );
        assert!(models::norm(&models::sub(&st.vel, &vtruth)) < 2e-3);
        // Horloge interpolée : 1e-4 + (1,3e-4 − 1e-4) × 100/300 = 1,1e-4, plus relativité (nulle sur orbite circulaire).
        assert!((st.clk - 1.1e-4).abs() < 1e-12, "{}", st.clk);

        // Trou de 25 min dans le CLK (01:05 → 01:30, cadence de 5 min autour) : pas
        // d'interpolation par-dessus, mais les deux bords exacts rendent leur mesure (#185).
        let clk_trou = parse_clk(&format!(
            "{}AS G05  2026 10 31 01 30  0.000000  2    2.000000000000E-04  1.0E-11\nAS G05  2026 10 31 01 35  0.000000  2    2.300000000000E-04  1.0E-11\n",
            clk_text
        ))
        .unwrap();
        let prov = PreciseProvider {
            clk: Some(&clk_trou),
            ..prov
        };
        let g05 = Sat::new(Sys::Gps, 5);
        let st = prov.sat_state(g05, t0 + 3900.0).unwrap();
        assert!(
            (st.clk - 1.3e-4).abs() < 1e-12,
            "bord avant le trou : {}",
            st.clk
        );
        let st = prov.sat_state(g05, t0 + 5400.0).unwrap();
        assert!(
            (st.clk - 2.0e-4).abs() < 1e-12,
            "bord après le trou : {}",
            st.clk
        );
        let milieu = prov.sat_state(g05, t0 + 4650.0).map(|s| s.clk);
        assert!(
            milieu.is_none_or(|c| (c - 1.65e-4).abs() > 1e-6),
            "milieu du trou interpolé : {milieu:?}"
        );
    }

    /// Calibration d'antenne récepteur avec repli sur le même type sans radôme (règle de l'IGS,
    /// de RTKLIB et de MRTKLIB). Le repli est signalé (`AntennaMatch::NoRadome`), ne prend jamais
    /// la calibration individuelle d'un autre exemplaire, et ne remplace pas une calibration
    /// exacte.
    #[test]
    fn antenne_sans_radome_en_repli() {
        // Antenne d'un seul bloc de fréquence G01, PCO Haut `up` mm.
        let antenne = |nom: &str, serie: &str, up: f64| {
            format!(
                "{:60}START OF ANTENNA\n{:<20}{:<40}TYPE / SERIAL NO\n{:<60}DAZI\n{:<60}ZEN1 / ZEN2 / DZEN\n{:<60}# OF FREQUENCIES\n{:<60}START OF FREQUENCY\n{:<60}NORTH / EAST / UP\n   NOAZI    0.00    0.00\n{:<60}END OF FREQUENCY\n{:60}END OF ANTENNA\n",
                "",
                nom,
                serie,
                "     0.0",
                "   0.0  90.0  90.0",
                "     1",
                "   G01",
                format!("{:>10.2}{:>10.2}{:>10.2}", 0.0, 0.0, up),
                "   G01",
                ""
            )
        };
        let texte = format!(
            "{:60}ANTEX VERSION / SYST\n{:60}END OF HEADER\n{}{}{}{}",
            "     1.4            M",
            "",
            antenne("LEIAR25.R4      NONE", "", 150.0),
            antenne("LEIAR25.R4      LEIT", "", 160.0),
            antenne("TRM57971.00     NONE", "5000112724", 70.0),
            antenne("JAVRINGANT_DM   SCIS", "", 90.0),
        );
        let a = parse_antex(&texte).unwrap();
        assert_eq!(a.receivers.len(), 4);
        let up = |m: &AntennaModel| (m.pco[&('G', 1)][2] * 1e3).round() as i64;
        // Radôme calibré : sa calibration, pas celle sans radôme.
        let (m, how) = a.receiver_or_no_radome("LEIAR25.R4      LEIT", "").unwrap();
        assert_eq!((up(m), how), (160, AntennaMatch::Exact));
        // Radôme non calibré : la calibration sans radôme, signalée ; le nom rendu est le sien.
        let (m, how) = a.receiver_or_no_radome("LEIAR25.R4      SCIT", "").unwrap();
        assert_eq!((up(m), how), (150, AntennaMatch::NoRadome));
        assert_eq!(m.name, "LEIAR25.R4      NONE");
        assert_eq!(how.label(), "sans radôme");
        // Saisie libre (casse, espaces, numéro de série inconnu) : même repli.
        let (m, how) = a.receiver_or_no_radome(" leiar25.r4 scit ", "777").unwrap();
        assert_eq!((up(m), how), (150, AntennaMatch::NoRadome));
        // La recherche stricte, elle, ne se rabat pas.
        assert!(a.receiver("LEIAR25.R4      SCIT", "").is_none());
        // Sans radôme, seule une calibration individuelle existe (un autre exemplaire) : pas de
        // repli dessus.
        assert!(a
            .receiver_or_no_radome("TRM57971.00     TZGD", "")
            .is_none());
        // Type calibré seulement avec un radôme : demander un autre radôme ne donne rien.
        assert!(a
            .receiver_or_no_radome("JAVRINGANT_DM   NONE", "")
            .is_none());
        assert!(a
            .receiver_or_no_radome("JAVRINGANT_DM   JVDM", "")
            .is_none());
        // Antenne inconnue, nom vide.
        assert!(a
            .receiver_or_no_radome("ASH701945E_M    SNOW", "")
            .is_none());
        assert!(a.receiver_or_no_radome("", "").is_none());
        assert_eq!(
            serde_json::to_string(&AntennaMatch::NoRadome).unwrap(),
            "\"no_radome\""
        );
    }

    #[test]
    fn bia_et_antex() {
        let bia = "%=BIA 1.00 CAS 2026:304:00000 CAS 2026:304:00000 2026:305:00000 A 00000000\n+BIAS/SOLUTION\n*BIAS SVN_ PRN STATION__ OBS1 OBS2 BIAS_START____ BIAS_END______ UNIT __ESTIMATED_VALUE____ _STD_DEV___\n OSB  G063 G05           C1C       2026:304:00000 2026:305:00000 ns                 -1.2345     0.0120\n OSB  G063 G05           C2W       2026:304:00000 2026:305:00000 ns                  2.5000     0.0120\n OSB  G063 G05 ALGO      C1C       2026:304:00000 2026:305:00000 ns                 10.0000     0.0120\n-BIAS/SOLUTION\n";
        let b = parse_bia(bia).unwrap();
        let t = Epoch::from_utc(2026, 10, 31, 12, 0, 0.0);
        assert!(
            (b.osb_ns(Sat::new(Sys::Gps, 5), Signal::new(1, 'C'), t)
                .unwrap()
                - -1.2345)
                .abs()
                < 1e-9
        );
        assert!(b
            .osb_ns(
                Sat::new(Sys::Gps, 5),
                Signal::new(1, 'C'),
                t + 86_400.0 * 2.0
            )
            .is_none());
        let atx = "     1.4            M                                       ANTEX VERSION / SYST\nA                                                           PCV TYPE / REFANT\n                                                            END OF HEADER\n                                                            START OF ANTENNA\nBLOCK IIIA          G05                 G079      2019-022A TYPE / SERIAL NO\n     0.0                                                    DAZI\n   0.0  14.0   1.0                                          ZEN1 / ZEN2 / DZEN\n     2                                                      # OF FREQUENCIES\n  2019    01    01    00    00    0.0000000                 VALID FROM\n   G01                                                      START OF FREQUENCY\n    394.00   -20.00  1600.00                                NORTH / EAST / UP\n   NOAZI    0.00    1.00    2.00    3.00    4.00    5.00    6.00    7.00    8.00    9.00   10.00   11.00   12.00   13.00   14.00\n                                                            END OF FREQUENCY\n   G02                                                      START OF FREQUENCY\n    394.00   -20.00  1600.00                                NORTH / EAST / UP\n   NOAZI    0.00    0.00    0.00    0.00    0.00    0.00    0.00    0.00    0.00    0.00    0.00    0.00    0.00    0.00    0.00\n                                                            END OF FREQUENCY\n                                                            END OF ANTENNA\n                                                            START OF ANTENNA\nTRM59800.00     NONE                                        TYPE / SERIAL NO\n     5.0                                                    DAZI\n   0.0  90.0   5.0                                          ZEN1 / ZEN2 / DZEN\n     1                                                      # OF FREQUENCIES\n   G01                                                      START OF FREQUENCY\n      1.00      2.00    100.00                              NORTH / EAST / UP\n   NOAZI    0.00    1.00    2.00    3.00    4.00    5.00    6.00    7.00    8.00    9.00   10.00   11.00   12.00   13.00   14.00   15.00   16.00   17.00   18.00\n                                                            END OF FREQUENCY\n                                                            END OF ANTENNA\n";
        let a = parse_antex(atx).unwrap();
        let sat = a.satellite(Sat::new(Sys::Gps, 5), t).unwrap();
        assert_eq!(sat.pco[&('G', 1)], [0.394, -0.02, 1.6]);
        assert_eq!(sat.pcv[&('G', 1)].noazi.len(), 15);
        assert!((sat.pcv[&('G', 1)].noazi[3] - 0.003).abs() < 1e-12);
        let rcv = a.receiver("TRM59800.00     NONE", "").unwrap();
        assert_eq!(rcv.pco[&('G', 1)], [0.001, 0.002, 0.1]);
        // Nom saisi à la main : casse, espaces et radôme omis.
        assert!(a.receiver("trm59800.00", "").is_some());
        assert!(a.receiver(" TRM59800.00 none ", "1234").is_some());
        assert!(a.receiver("TRM59800.00 SCIS", "").is_none());
        assert_eq!(a.receiver_names(), vec!["TRM59800.00 NONE".to_string()]);
        // Avec repli : le radôme SCIS n'est pas calibré, la calibration sans radôme sert, et
        // c'est dit ; une antenne présente telle quelle reste « exacte ».
        let (m, how) = a.receiver_or_no_radome("TRM59800.00 SCIS", "").unwrap();
        assert_eq!(
            (m.name.as_str(), how),
            ("TRM59800.00     NONE", AntennaMatch::NoRadome)
        );
        assert_eq!(m.pco[&('G', 1)], [0.001, 0.002, 0.1]);
        let (_, how) = a.receiver_or_no_radome("trm59800.00", "").unwrap();
        assert_eq!(how, AntennaMatch::Exact);
        assert!(a.receiver_or_no_radome("TRM57971.00 SCIS", "").is_none());
        assert_eq!(rcv.zen, (0.0, 90.0, 5.0));
        // Correction au zénith : −0,100 m (PCO Haut) + PCV(0) = −0,1.
        assert!(
            (rcv.receiver_correction(Sys::Gps, 1, 0.0, std::f64::consts::FRAC_PI_2) - -0.1).abs()
                < 1e-9
        );
        // Fournisseur précis : le PCO satellite (1,6 m vers la Terre) rapproche le centre de phase.
        let mut sp3 = Sp3 {
            interval: 900.0,
            ..Default::default()
        };
        let t0 = Epoch::from_utc(2026, 10, 31, 11, 0, 0.0);
        let a_orb = 26_559_700.0f64;
        let n = (crate::eph::MU_GPS / (a_orb * a_orb * a_orb)).sqrt();
        let series: Vec<(Epoch, V3, Option<f64>)> = (0..12)
            .map(|k| {
                let th = n * k as f64 * 900.0;
                (
                    t0 + k as f64 * 900.0,
                    [a_orb * th.cos(), a_orb * th.sin(), 0.0],
                    Some(1e-4),
                )
            })
            .collect();
        sp3.positions.insert(Sat::new(Sys::Gps, 5), series);
        let prov = PreciseProvider {
            sp3: &sp3,
            clk: None,
            bia: Some(&b),
            antex: Some(&a),
            nav: None,
            n_points: 10,
        };
        let tt = t0 + 3600.0;
        let st = prov.sat_state(Sat::new(Sys::Gps, 5), tt).unwrap();
        let th = n * 3600.0;
        let com = [a_orb * th.cos(), a_orb * th.sin(), 0.0];
        let d = models::norm(&models::sub(&st.pos, &com));
        assert!(
            (d - (0.394f64.powi(2) + 0.02f64.powi(2) + 1.6f64.powi(2)).sqrt()).abs() < 1e-3,
            "{d}"
        );
        assert!(
            models::norm(&st.pos) < models::norm(&com),
            "le centre de phase est côté Terre"
        );
        // Biais : −OSB (ns → m).
        let cb = prov
            .code_bias(Sat::new(Sys::Gps, 5), Signal::new(1, 'C'), tt)
            .unwrap();
        assert!((cb - 1.2345e-9 * C).abs() < 1e-9);
        // PCO par bande : G01 et G02 identiques ici, rien à corriger ; bande sans PCO, rien non plus.
        let g05 = Sat::new(Sys::Gps, 5);
        assert!(prov.sat_pco_delta(g05, 1, tt).is_none());
        assert!(prov.sat_pco_delta(g05, 2, tt).is_none());
        assert!(prov.sat_pco_delta(g05, 5, tt).is_none());
        // G02 à 1,4 m au lieu de 1,6 m : le centre de phase de la bande 2 est 0,2 m plus loin de
        // la Terre que celui de la bande 1 retenu par `sat_state`.
        let mut a2 = a.clone();
        a2.satellites.get_mut(&g05).unwrap()[0]
            .2
            .pco
            .insert(('G', 2), [0.394, -0.02, 1.4]);
        let prov2 = PreciseProvider {
            antex: Some(&a2),
            ..prov
        };
        let d2 = prov2.sat_pco_delta(g05, 2, tt).unwrap();
        assert!((models::norm(&d2) - 0.2).abs() < 1e-9, "{d2:?}");
        let pc2 = models::add(&st.pos, &d2);
        assert!(
            models::norm(&pc2) > models::norm(&st.pos),
            "bande 2 plus loin de la Terre"
        );
    }

    #[test]
    fn ecriture_et_relecture() {
        // Navigation : un magasin écrit puis relu rend les mêmes éléments.
        let mut nav = NavStore::new();
        let toe = Epoch::from_gps(2442, 561_600.0);
        nav.insert(Ephemeris::Kepler(KeplerEph {
            sat: Sat::new(Sys::Gps, 7),
            source: EphSource::GpsLnav,
            iode: 45,
            iodc: 301,
            toe,
            toc: toe,
            sqrt_a: 5153.7,
            e: 0.0123,
            i0: 0.9738937226161,
            omega0: -1.884955592154,
            omega: 2.827433388231,
            m0: 0.9424777960769,
            delta_n: 4.712388980385e-9,
            omega_dot: -7.853981633974e-9,
            idot: 1e-10,
            cuc: 6e-7,
            cus: 7e-6,
            crc: 200.0,
            crs: 33.0,
            cic: 1e-7,
            cis: 2e-7,
            af0: 1.5e-4,
            af1: -2e-12,
            af2: 0.0,
            tgd: [1e-8, 0.0],
            ura_index: 0,
            health: 0,
            healthy: true,
        }));
        nav.insert(Ephemeris::Kepler(KeplerEph {
            sat: Sat::new(Sys::Galileo, 3),
            source: EphSource::GalInav,
            iode: 120,
            iodc: 120,
            toe,
            toc: toe,
            sqrt_a: 5440.6,
            e: 0.0003,
            i0: 0.97,
            omega0: 1.0,
            omega: 2.0,
            m0: 0.5,
            delta_n: 3e-9,
            omega_dot: -5e-9,
            idot: 2e-10,
            cuc: 1e-6,
            cus: 8e-6,
            crc: 150.0,
            crs: -20.0,
            cic: 3e-8,
            cis: -4e-8,
            af0: -3e-4,
            af1: 1e-12,
            af2: 0.0,
            tgd: [2e-9, 3e-9],
            ura_index: 107,
            health: 0,
            healthy: true,
        }));
        let glo_toe = Epoch::from_utc(2026, 10, 31, 11, 45, 0.0);
        nav.insert(Ephemeris::Glonass(GloEph {
            sat: Sat::new(Sys::Glonass, 5),
            channel: -3,
            iode: (885 / 15) & 0x7f,
            toe: glo_toe,
            pos: [12_345_678.0, -20_000_500.0, 8_000_250.0],
            vel: [-1234.567, 2500.0, 500.0],
            acc: [1e-6, -1e-6, 0.0],
            taun: 2e-5,
            gamn: 1e-12,
            dtaun: 0.0,
            age_days: 1,
            healthy: true,
        }));
        let text = write_rinex_nav(&nav);
        let mut back = NavStore::new();
        assert_eq!(parse_rinex_nav(&text, &mut back).unwrap(), 3, "{text}");
        // RINEX 4.02 : enregistrements « > EPH », GLONASS sur quatre lignes, relu à l'identique.
        let text4 = write_rinex_nav_version(&nav, RinexVersion::V402);
        assert!(
            text4.starts_with("     4.02           N: GNSS NAV DATA    M: Mixed"),
            "{text4}"
        );
        assert!(text4.contains("> EPH G07 LNAV\n"), "{text4}");
        assert!(text4.contains("> EPH R05 FDMA\n"), "{text4}");
        assert!(text4.contains("PGM / RUN BY / DATE"));
        let mut back4 = NavStore::new();
        assert_eq!(parse_rinex_nav(&text4, &mut back4).unwrap(), 3, "{text4}");
        assert_eq!(
            back4
                .select(Sat::new(Sys::Glonass, 5), glo_toe + 10.0)
                .map(|e| e.toe()),
            back.select(Sat::new(Sys::Glonass, 5), glo_toe + 10.0)
                .map(|e| e.toe())
        );
        // Un enregistrement qui n'est pas une éphéméride est sauté.
        let with_ion = text4.replace("> EPH G07 LNAV\n", "> ION G07 LNAV\n    G07 2026 10 31 12 00 00 1.0D+00 2.0D+00 3.0D+00\n    4.0D+00 5.0D+00 6.0D+00 7.0D+00\n> EPH G07 LNAV\n");
        let mut back_ion = NavStore::new();
        assert_eq!(parse_rinex_nav(&with_ion, &mut back_ion).unwrap(), 3);
        let t = toe + 10.0;
        let (Ephemeris::Kepler(a), Ephemeris::Kepler(b)) = (
            nav.select(Sat::new(Sys::Gps, 7), t).unwrap(),
            back.select(Sat::new(Sys::Gps, 7), t).unwrap(),
        ) else {
            panic!()
        };
        assert_eq!(
            (a.iode, a.iodc, a.toe, a.toc),
            (b.iode, b.iodc, b.toe, b.toc)
        );
        for (x, y) in [
            (a.sqrt_a, b.sqrt_a),
            (a.m0, b.m0),
            (a.omega_dot, b.omega_dot),
            (a.af0, b.af0),
            (a.tgd[0], b.tgd[0]),
        ] {
            assert!((x - y).abs() <= 1e-12 * x.abs().max(1.0), "{x} {y}");
        }
        let (sa, sb) = (a.state(t), b.state(t));
        assert!(models::norm(&models::sub(&sa.pos, &sb.pos)) < 1e-3);
        let (Ephemeris::Kepler(g1), Ephemeris::Kepler(g2)) = (
            nav.select(Sat::new(Sys::Galileo, 3), t).unwrap(),
            back.select(Sat::new(Sys::Galileo, 3), t).unwrap(),
        ) else {
            panic!()
        };
        assert_eq!(
            (g1.source, g1.ura_index, g1.tgd),
            (g2.source, g2.ura_index, g2.tgd)
        );
        let (Ephemeris::Glonass(r1), Ephemeris::Glonass(r2)) = (
            nav.select(Sat::new(Sys::Glonass, 5), t).unwrap(),
            back.select(Sat::new(Sys::Glonass, 5), t).unwrap(),
        ) else {
            panic!()
        };
        assert_eq!((r1.channel, r1.iode, r1.toe), (r2.channel, r2.iode, r2.toe));
        assert!((r1.pos[1] - r2.pos[1]).abs() < 1e-3 && (r1.vel[0] - r2.vel[0]).abs() < 1e-6);
        assert!((r1.taun - r2.taun).abs() < 1e-15);

        // Observations.
        let mut header = RinexObsHeader {
            marker: "CT01".into(),
            receiver_type: "SEPT MOSAIC-X5".into(),
            antenna_type: "TRM59800.00     NONE".into(),
            approx_xyz: Some([4_583_281.297, 385_314.209, 4_404_099.526]),
            interval: Some(30.0),
            ..Default::default()
        };
        header.obs_types.insert(
            Sys::Gps,
            vec![
                "C1C".into(),
                "L1C".into(),
                "S1C".into(),
                "C2W".into(),
                "L2W".into(),
            ],
        );
        header.obs_types.insert(
            Sys::Galileo,
            vec!["C1C".into(), "L1C".into(), "C5Q".into(), "L5Q".into()],
        );
        header.glo_channels.insert(Sat::new(Sys::Glonass, 5), -3);
        let mk = |sig: Signal, code: f64, phase: Option<f64>, slip: bool| ObsSignal {
            sig,
            code: Some(code),
            phase,
            doppler: None,
            cnr: Some(44.0),
            lock_ms: None,
            slip,
            half_cycle: false,
        };
        let epochs = vec![EpochObs {
            t,
            station_id: 0,
            sats: vec![
                SatObs {
                    sat: Sat::new(Sys::Gps, 7),
                    glo_channel: None,
                    signals: vec![
                        mk(
                            Signal::new(1, 'C'),
                            21_234_567.891,
                            Some(111_594_827.237),
                            false,
                        ),
                        mk(
                            Signal::new(2, 'W'),
                            21_234_570.123,
                            Some(86_961_234.567),
                            true,
                        ),
                    ],
                },
                SatObs {
                    sat: Sat::new(Sys::Galileo, 3),
                    glo_channel: None,
                    signals: vec![mk(Signal::new(1, 'C'), 23_456_789.012, None, false)],
                },
            ],
        }];
        let text = write_rinex_obs(&header, &epochs);
        let back = parse_rinex_obs(&text).unwrap();
        assert_eq!(back.header.marker, "CT01");
        assert_eq!(back.header.glo_channels[&Sat::new(Sys::Glonass, 5)], -3);
        assert_eq!(back.epochs.len(), 1);
        assert_eq!(back.epochs[0].t, t);
        let g7 = back.epochs[0].sat(Sat::new(Sys::Gps, 7)).unwrap();
        let l2 = g7.signal(Signal::new(2, 'W')).unwrap();
        assert!(l2.slip && (l2.phase.unwrap() - 86_961_234.567).abs() < 1e-6);
        assert_eq!(g7.signal(Signal::new(1, 'C')).unwrap().cnr, Some(44.0));
        assert!(back.epochs[0]
            .sat(Sat::new(Sys::Galileo, 3))
            .unwrap()
            .signal(Signal::new(1, 'C'))
            .unwrap()
            .phase
            .is_none());

        // SP3 et CLK.
        let sat = Sat::new(Sys::Gps, 7);
        let eps: Vec<Sp3Epoch> = (0..4)
            .map(|k| {
                (
                    toe + k as f64 * 300.0,
                    vec![(
                        sat,
                        [1.0e7 + k as f64, 2.0e7, 1.5e7],
                        Some(1e-4 + k as f64 * 1e-9),
                    )],
                )
            })
            .collect();
        let sp3 = parse_sp3(&write_sp3(&eps, 300.0)).unwrap();
        assert_eq!(sp3.interval, 300.0);
        let series = &sp3.positions[&sat];
        assert_eq!(series.len(), 4);
        assert_eq!(series[1].0, toe + 300.0);
        assert!((series[1].1[0] - (1.0e7 + 1.0)).abs() < 1e-3);
        assert!((series[3].2.unwrap() - (1e-4 + 3e-9)).abs() < 1e-12);
        let clks: Vec<(Epoch, Vec<(Sat, f64)>)> = (0..3)
            .map(|k| (toe + k as f64 * 30.0, vec![(sat, 2e-4 + k as f64 * 1e-9)]))
            .collect();
        let clk = parse_clk(&write_clk(&clks)).unwrap();
        assert_eq!(clk.sats[&sat].len(), 3);
        assert!((clk.sats[&sat][2].1 - (2e-4 + 2e-9)).abs() < 1e-15);

        // BIA : code et phase distingués.
        let bia = write_bia(
            &[
                (sat, Signal::new(1, 'C'), false, -1.2345),
                (sat, Signal::new(1, 'C'), true, 0.5),
            ],
            toe - 3600.0,
            toe + 86_400.0,
        );
        let b = parse_bia(&bia).unwrap();
        assert!(
            (b.osb_ns(sat, Signal::new(1, 'C'), t).unwrap() - -1.2345).abs() < 1e-9,
            "{bia}"
        );
        assert!((b.phase_osb_ns(sat, Signal::new(1, 'C'), t).unwrap() - 0.5).abs() < 1e-9);
    }

    /// Boucle fermée par fichiers : la simulation écrit RINEX (obs, nav), SP3 et CLK (orbites et
    /// horloges vraies) et un BIA (biais vrais) ; relus, ils alimentent un PPP-AR statique qui doit
    /// retrouver la position vraie.
    #[test]
    fn post_traitement_boucle_fermee() {
        use crate::ppp::{PosMode, Ppp, PppConfig};
        use crate::sim::{SimConfig, SimWorld};
        let cfg = SimConfig {
            duration_s: 3600.0,
            interval_s: 30.0,
            seed: 21,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let truth = w.truth_position(w.cfg.start);

        // Fichiers.
        let mut header = RinexObsHeader {
            marker: "SIM0".into(),
            interval: Some(30.0),
            approx_xyz: Some(truth),
            ..Default::default()
        };
        for (sys, sigs) in &w.cfg.signals {
            let mut types = Vec::new();
            for sg in sigs {
                types.push(format!("C{}{}", sg.band, sg.attr));
                types.push(format!("L{}{}", sg.band, sg.attr));
            }
            header.obs_types.insert(*sys, types);
        }
        let rnx = write_rinex_obs(&header, &obs);
        let nav_text = write_rinex_nav(&w.nav);
        let t_end = w.cfg.start + w.cfg.duration_s;
        let mut sp3_epochs: Vec<Sp3Epoch> = Vec::new();
        let mut clk_epochs: Vec<ClkEpoch> = Vec::new();
        let mut t = w.cfg.start - 3600.0;
        while t.diff(t_end) <= 3600.0 {
            let mut p = Vec::new();
            let mut c = Vec::new();
            for sat in w.sats() {
                if let Some(st) = w.truth_state(sat, t) {
                    // Les horloges précises ne contiennent pas la relativité périodique.
                    let rel = -2.0 * models::dot(&st.pos, &st.vel) / (C * C);
                    p.push((sat, st.pos, None));
                    c.push((sat, st.clk - rel));
                }
            }
            sp3_epochs.push((t, p));
            clk_epochs.push((t, c));
            t = t + 300.0;
        }
        let sp3_text = write_sp3(&sp3_epochs, 300.0);
        let clk_text = write_clk(&clk_epochs);
        let mut osb = Vec::new();
        for sat in w.sats() {
            for (sys, sigs) in &w.cfg.signals {
                if *sys != sat.sys {
                    continue;
                }
                for sg in sigs {
                    let (bc, bp) = w.truth_sat_bias(sat, *sg);
                    // Biais « ajouté à la mesure » (m) → OSB « à soustraire » (ns).
                    osb.push((sat, *sg, false, bc / C * 1e9));
                    osb.push((sat, *sg, true, bp / C * 1e9));
                }
            }
        }
        let bia_text = write_bia(&osb, w.cfg.start - 86_400.0, t_end + 86_400.0);

        // Relecture et PPP.
        let rinex = parse_rinex_obs(&rnx).unwrap();
        assert_eq!(rinex.epochs.len(), obs.len());
        let mut nav = NavStore::new();
        assert!(parse_rinex_nav(&nav_text, &mut nav).unwrap() > 0);
        let sp3 = parse_sp3(&sp3_text).unwrap();
        let clk = parse_clk(&clk_text).unwrap();
        let bia = parse_bia(&bia_text).unwrap();
        let prov = PreciseProvider {
            sp3: &sp3,
            clk: Some(&clk),
            bia: Some(&bia),
            antex: None,
            nav: Some(&nav),
            n_points: 10,
        };
        let mut ppp = Ppp::new(PppConfig {
            mode: PosMode::Static,
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            use_phase_bias: true,
            ar: Some(crate::ar::ArConfig::default()),
            ..Default::default()
        });
        let mut last = None;
        let mut n_fixed = 0;
        for e in &rinex.epochs {
            let s = ppp
                .process(e, &prov)
                .unwrap_or_else(|err| panic!("{} : {err}", e.t));
            if s.fixed {
                n_fixed += 1;
            }
            last = Some(s);
        }
        let s = last.unwrap();
        let err = models::Geodetic::from_ecef(&truth).to_enu(&models::sub(&s.pos, &truth));
        eprintln!(
            "post-traitement : erreur ENU {err:?}, {n_fixed}/{} fixées, σ {:?}",
            rinex.epochs.len(),
            s.sigma_enu
        );
        assert!(n_fixed > rinex.epochs.len() / 2, "{n_fixed}");
        assert!(models::norm(&err) < 0.02, "{err:?}");
    }
}

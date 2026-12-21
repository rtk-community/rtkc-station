//! Données brutes Septentrio (SBF) → observations et éphémérides, pour produire du RTCM 3 comme le
//! faisait RTKBase (str2str) avec un mosaic en sortie SBF.
//!
//! - `MeasEpoch` (4027) : pseudodistance, phase, Doppler, C/N0, temps de verrouillage par signal
//!   (sous-blocs de type 1 pour le premier signal d'un satellite, de type 2 pour les suivants,
//!   en écarts au premier) → [`EpochObs`] (puis MSM7).
//! - Trames de navigation brutes, telles que RTKBase les demande au mosaic : `GPSRawCA` (4017),
//!   `QZSRawL1CA` (4066), `GALRawINAV` (4023), `GLORawCA` (4026), `BDSRaw` (4047) → éphémérides
//!   par le décodeur commun [`NavDecoder`] (GPS LNAV, Galileo I/NAV, GLONASS, BeiDou D1). Le
//!   récepteur signale lui-même les trames dont la parité ou le CRC est faux : elles sont écartées.
//!
//! Disposition des blocs : SBF Reference Guide de Septentrio, telle que RTKLIB la lit
//! (`septentrio.c`, licence BSD-2).

use crate::eph::Ephemeris;
use crate::obs::{EpochObs, ObsSignal, SatObs};
use crate::sat::{frequency, Sat, Signal, Sys, C};
use crate::time::Epoch;
use crate::ubx::{getbitu, setbitu, NavDecoder, Output};
use std::collections::HashMap;

const SYNC: [u8; 2] = *b"$@";
const MAX_BLOCK: usize = 65_532;
pub const MEAS_EPOCH: u16 = 4027;
pub const GPS_RAW_CA: u16 = 4017;
pub const GAL_RAW_INAV: u16 = 4023;
pub const GLO_RAW_CA: u16 = 4026;
pub const BDS_RAW: u16 = 4047;
pub const QZS_RAW_L1CA: u16 = 4066;
pub const PVT_GEODETIC: u16 = 4007;

/// CRC-16 CCITT (polynôme 0x1021, valeur initiale 0) des blocs SBF.
pub fn crc16(data: &[u8]) -> u16 {
    let mut crc: u16 = 0;
    for &b in data {
        crc ^= (b as u16) << 8;
        for _ in 0..8 {
            crc = if crc & 0x8000 != 0 {
                (crc << 1) ^ 0x1021
            } else {
                crc << 1
            };
        }
    }
    crc
}

/// Bloc SBF complet (en-tête compris) : numéro du bloc, révision, octets.
pub fn block(id: u16, rev: u8, body: &[u8]) -> Vec<u8> {
    let len = (8 + body.len()).div_ceil(4) * 4;
    let mut b = vec![0u8; len];
    b[0..2].copy_from_slice(&SYNC);
    b[4..6].copy_from_slice(&((id & 0x1FFF) | (rev as u16) << 13).to_le_bytes());
    b[6..8].copy_from_slice(&(len as u16).to_le_bytes());
    b[8..8 + body.len()].copy_from_slice(body);
    let crc = crc16(&b[4..]);
    b[2..4].copy_from_slice(&crc.to_le_bytes());
    b
}

/// Extraction des blocs SBF d'un flux.
#[derive(Default)]
pub struct Deframer {
    buf: Vec<u8>,
    pub blocks: u64,
    pub crc_errors: u64,
}

impl Deframer {
    pub fn push(&mut self, data: &[u8]) {
        self.buf.extend_from_slice(data);
        if self.buf.len() > 4 * MAX_BLOCK {
            let cut = self.buf.len() - 2 * MAX_BLOCK;
            self.buf.drain(..cut);
        }
    }

    /// Prochain bloc valide (en-tête compris).
    pub fn next_block(&mut self) -> Option<Vec<u8>> {
        loop {
            let Some(start) = self.buf.windows(2).position(|w| w == SYNC) else {
                // Rien à garder sauf un « $ » final, début possible d'un bloc.
                let keep = self.buf.last() == Some(&SYNC[0]);
                self.buf.clear();
                if keep {
                    self.buf.push(SYNC[0]);
                }
                return None;
            };
            if start > 0 {
                self.buf.drain(..start);
            }
            if self.buf.len() < 8 {
                return None;
            }
            let len = u16::from_le_bytes([self.buf[6], self.buf[7]]) as usize;
            if len < 8 || !len.is_multiple_of(4) {
                self.buf.drain(..2);
                continue;
            }
            if self.buf.len() < len {
                return None;
            }
            let crc = u16::from_le_bytes([self.buf[2], self.buf[3]]);
            if crc16(&self.buf[4..len]) != crc {
                self.crc_errors += 1;
                self.buf.drain(..2);
                continue;
            }
            let b: Vec<u8> = self.buf.drain(..len).collect();
            self.blocks += 1;
            return Some(b);
        }
    }
}

/// Numéro du bloc (sans la révision).
pub fn block_id(b: &[u8]) -> u16 {
    match b.get(4..6) {
        Some(&[lo, hi]) => u16::from_le_bytes([lo, hi]) & 0x1FFF,
        _ => 0,
    }
}

/// Temps du bloc (TOW en ms, semaine), s'il est connu.
pub fn block_time(b: &[u8]) -> Option<Epoch> {
    if b.len() < 14 {
        return None;
    }
    let tow = u32::from_le_bytes(b[8..12].try_into().ok()?);
    let wn = u16::from_le_bytes([b[12], b[13]]);
    if tow == u32::MAX || wn == u16::MAX {
        return None;
    }
    Some(Epoch::from_gps(wn as i64, tow as f64 / 1000.0))
}

/// Position calculée par le récepteur (`PVTGeodetic`) : latitude et longitude (degrés), hauteur
/// ellipsoïdale (m). `None` sans solution.
pub fn parse_pvt_geodetic(b: &[u8]) -> Option<(f64, f64, f64)> {
    if block_id(b) != PVT_GEODETIC || b.len() < 40 {
        return None;
    }
    if b[14] & 0x0F == 0 {
        return None;
    }
    let f = |o: usize| f64::from_le_bytes(b[o..o + 8].try_into().unwrap());
    let (lat, lon, h) = (f(16), f(24), f(32));
    let ok = |v: f64| v.is_finite() && v > -1e10;
    (ok(lat) && ok(lon) && ok(h) && h.abs() < 1e5).then(|| (lat.to_degrees(), lon.to_degrees(), h))
}

/// Satellite d'un SVID SBF.
pub fn sat_of(svid: u8) -> Option<Sat> {
    let s = |sys, prn: u8| Some(Sat::new(sys, prn));
    match svid {
        1..=37 => s(Sys::Gps, svid),
        38..=61 => s(Sys::Glonass, svid - 37),
        63..=68 => s(Sys::Glonass, svid - 38),
        71..=106 => s(Sys::Galileo, svid - 70),
        120..=140 => s(Sys::Sbas, svid - 100),
        141..=180 => s(Sys::Beidou, svid - 140),
        181..=190 => s(Sys::Qzss, svid - 180),
        191..=197 => s(Sys::Navic, svid - 190),
        198..=215 => s(Sys::Sbas, svid - 157),
        216..=222 => s(Sys::Navic, svid - 208),
        223..=245 => s(Sys::Beidou, svid - 182),
        _ => None,
    }
}

fn svid_of(sat: Sat) -> u8 {
    // Additions saturées : un numéro hors plage (observation venue d'un autre décodeur) ne
    // fait pas déborder l'octet ; `sat_of` ne reconnaîtra simplement pas l'identifiant.
    match sat.sys {
        Sys::Gps => sat.prn,
        Sys::Glonass => sat.prn.saturating_add(37),
        Sys::Galileo => sat.prn.saturating_add(70),
        Sys::Sbas => sat.prn.saturating_add(100),
        Sys::Beidou if sat.prn <= 40 => sat.prn.saturating_add(140),
        Sys::Beidou => sat.prn.saturating_add(182),
        Sys::Qzss => sat.prn.saturating_add(180),
        Sys::Navic => sat.prn.saturating_add(190),
    }
}

/// Système et signal RINEX 3 d'un numéro de signal SBF.
pub fn signal_of(sig: u8) -> Option<(Sys, Signal)> {
    let s = |sys, b, a| Some((sys, Signal::new(b, a)));
    match sig {
        0 => s(Sys::Gps, 1, 'C'),
        1 => s(Sys::Gps, 1, 'W'),
        2 => s(Sys::Gps, 2, 'W'),
        3 => s(Sys::Gps, 2, 'L'),
        4 => s(Sys::Gps, 5, 'Q'),
        5 => s(Sys::Gps, 1, 'L'),
        6 => s(Sys::Qzss, 1, 'C'),
        7 => s(Sys::Qzss, 2, 'L'),
        8 => s(Sys::Glonass, 1, 'C'),
        9 => s(Sys::Glonass, 1, 'P'),
        10 => s(Sys::Glonass, 2, 'P'),
        11 => s(Sys::Glonass, 2, 'C'),
        12 => s(Sys::Glonass, 3, 'Q'),
        13 => s(Sys::Beidou, 1, 'P'),
        14 => s(Sys::Beidou, 5, 'P'),
        15 => s(Sys::Navic, 5, 'A'),
        17 => s(Sys::Galileo, 1, 'C'),
        19 => s(Sys::Galileo, 6, 'C'),
        20 => s(Sys::Galileo, 5, 'Q'),
        21 => s(Sys::Galileo, 7, 'Q'),
        22 => s(Sys::Galileo, 8, 'Q'),
        24 => s(Sys::Sbas, 1, 'C'),
        25 => s(Sys::Sbas, 5, 'I'),
        26 => s(Sys::Qzss, 5, 'Q'),
        27 => s(Sys::Qzss, 6, 'L'),
        28 => s(Sys::Beidou, 2, 'I'),
        29 => s(Sys::Beidou, 7, 'I'),
        30 => s(Sys::Beidou, 6, 'I'),
        32 => s(Sys::Qzss, 1, 'L'),
        33 => s(Sys::Qzss, 1, 'Z'),
        34 => s(Sys::Beidou, 7, 'D'),
        _ => None,
    }
}

fn sig_of(sys: Sys, sig: Signal) -> Option<u8> {
    (0u8..40).find(|&i| signal_of(i) == Some((sys, sig)))
}

/// Signe sur `n` bits.
fn sext(v: u8, n: u32) -> i64 {
    let v = v as i64 & ((1 << n) - 1);
    if v >> (n - 1) == 1 {
        v - (1 << n)
    } else {
        v
    }
}

/// C/N0 (dB-Hz) : GPS L1P et L2P sans décalage, les autres signaux +10 dB.
fn cn0(raw: u8, sig: u8) -> Option<f64> {
    (raw != 255).then_some(raw as f64 * 0.25 + if sig == 1 || sig == 2 { 0.0 } else { 10.0 })
}

/// Mesures d'un bloc MeasEpoch (antenne principale). `lock` garde le dernier temps de
/// verrouillage par signal pour poser l'indicateur de saut.
pub fn parse_meas_epoch(
    b: &[u8],
    station_id: u16,
    lock: &mut HashMap<(Sat, Signal), u32>,
) -> Option<EpochObs> {
    let t = block_time(b)?;
    if b.len() < 20 {
        return None;
    }
    let (n1, len1, len2, flags) = (b[14] as usize, b[15] as usize, b[16] as usize, b[17]);
    if flags & 0x80 != 0 || len1 < 20 || (len2 > 0 && len2 < 12) {
        return None; // mesures brouillées, ou disposition inconnue
    }
    let mut sats: Vec<SatObs> = Vec::new();
    let mut p = 20;
    for _ in 0..n1 {
        if p + len1 > b.len() {
            break;
        }
        let t1 = &b[p..p + len1];
        let n2 = t1[19] as usize;
        let next = p + len1 + len2 * n2;
        sat_block(
            t1,
            &b[(p + len1).min(b.len())..next.min(b.len())],
            len2,
            n2,
            lock,
            &mut sats,
        );
        p = next;
    }
    sats.sort_by_key(|s| s.sat);
    for s in &mut sats {
        s.signals.sort_by_key(|x| (x.sig.band, x.sig.attr));
        s.signals.dedup_by_key(|x| x.sig);
    }
    Some(EpochObs {
        t,
        station_id,
        sats,
    })
}

fn sat_block(
    t1: &[u8],
    t2s: &[u8],
    len2: usize,
    n2: usize,
    lock: &mut HashMap<(Sat, Signal), u32>,
    sats: &mut Vec<SatObs>,
) {
    let typ = t1[1];
    let (ant, mut sig) = (typ >> 5, typ & 0x1F);
    let info = t1[18];
    if sig == 31 {
        sig = (info >> 3) + 32;
    }
    if ant != 0 {
        return;
    }
    let Some(sat) = sat_of(t1[2]) else { return };
    let Some((sys, s1)) = signal_of(sig) else {
        return;
    };
    if sys != sat.sys {
        return;
    }
    let fcn = matches!(sig, 8..=11).then(|| (info >> 3) as i8 - 8);
    let f1 = frequency(sys, s1.band, fcn);
    let code_msb = (t1[3] & 0x0F) as u64;
    let code_lsb = u32::from_le_bytes(t1[4..8].try_into().unwrap()) as u64;
    let dop = i32::from_le_bytes(t1[8..12].try_into().unwrap());
    let car_lsb = u16::from_le_bytes([t1[12], t1[13]]);
    let car_msb = t1[14] as i8;
    let lk = u16::from_le_bytes([t1[16], t1[17]]);
    let p1 = (code_msb != 0 || code_lsb != 0)
        .then_some(code_msb as f64 * 4_294_967.296 + code_lsb as f64 * 0.001);
    let d1 = (dop != i32::MIN).then_some(dop as f64 * 1e-4);
    let l1 = match (p1, f1) {
        (Some(p), Some(f)) if car_msb != -128 || car_lsb != 0 => {
            Some(p * f / C + car_msb as f64 * 65.536 + car_lsb as f64 * 0.001)
        }
        _ => None,
    };
    let mut signals = Vec::new();
    let mut push = |sig: Signal,
                    code: Option<f64>,
                    phase: Option<f64>,
                    doppler: Option<f64>,
                    cnr: Option<f64>,
                    lock_s: Option<u32>,
                    half: bool| {
        let slip = match (phase, lock_s) {
            (Some(_), Some(l)) => lock.insert((sat, sig), l).is_some_and(|prev| l < prev),
            _ => false,
        };
        if code.is_none() && phase.is_none() {
            return;
        }
        signals.push(ObsSignal {
            sig,
            code,
            phase,
            doppler,
            cnr,
            lock_ms: phase.and(lock_s).map(|l| l as u64 * 1000),
            slip,
            half_cycle: phase.is_some() && half,
        });
    };
    push(
        s1,
        p1,
        l1,
        d1,
        cn0(t1[15], sig),
        (lk != 65_535).then_some(lk as u32),
        info & 4 != 0,
    );
    for j in 0..n2 {
        // Sous-bloc de type 2 de moins de 12 octets (len2 = 0 compris) : disposition inconnue.
        let Some(t2) = t2s.get(j * len2..j * len2 + len2).filter(|t| t.len() >= 12) else {
            break;
        };
        let typ2 = t2[0];
        let (ant2, mut sig2) = (typ2 >> 5, typ2 & 0x1F);
        let info2 = t2[5];
        if sig2 == 31 {
            sig2 = (info2 >> 3) + 32;
        }
        if ant2 != 0 {
            continue;
        }
        let Some((sys2, s2)) = signal_of(sig2) else {
            continue;
        };
        if sys2 != sys {
            continue;
        }
        let f2 = frequency(sys, s2.band, fcn);
        let offs = t2[3];
        let code_off_msb = sext(offs, 3);
        let dop_off_msb = sext(offs >> 3, 5);
        let car_msb2 = t2[4] as i8;
        let code_off_lsb = u16::from_le_bytes([t2[6], t2[7]]) as f64;
        let car_lsb2 = u16::from_le_bytes([t2[8], t2[9]]);
        let dop_off_lsb = u16::from_le_bytes([t2[10], t2[11]]) as f64;
        let p2 = p1
            .filter(|_| code_off_msb != -4 || code_off_lsb != 0.0)
            .map(|p| p + code_off_msb as f64 * 65.536 + code_off_lsb * 0.001);
        let l2 = match (p2, f2) {
            (Some(p), Some(f)) if car_msb2 != -128 || car_lsb2 != 0 => {
                Some(p * f / C + car_msb2 as f64 * 65.536 + car_lsb2 as f64 * 0.001)
            }
            _ => None,
        };
        let d2 = match (d1, f1, f2) {
            (Some(d), Some(fa), Some(fb)) if dop_off_msb != -16 || dop_off_lsb != 0.0 => {
                Some(d * fb / fa + dop_off_msb as f64 * 6.5536 + dop_off_lsb * 1e-4)
            }
            _ => None,
        };
        push(
            s2,
            p2,
            l2,
            d2,
            cn0(t2[2], sig2),
            (t2[1] != 255).then_some(t2[1] as u32),
            info2 & 4 != 0,
        );
    }
    if signals.is_empty() {
        return;
    }
    match sats.iter_mut().find(|s| s.sat == sat) {
        Some(s) => s.signals.extend(signals),
        None => sats.push(SatObs {
            sat,
            glo_channel: fcn,
            signals,
        }),
    }
}

/// Bloc MeasEpoch d'une époque (doublure, essais) : premier signal de chaque satellite en type 1,
/// les suivants en type 2.
pub fn encode_meas_epoch(e: &EpochObs) -> Vec<u8> {
    let (wn, tow) = e.t.to_gps();
    let mut body = Vec::new();
    body.extend_from_slice(&((tow * 1000.0).round() as u32).to_le_bytes());
    body.extend_from_slice(&(wn as u16).to_le_bytes());
    let mut subs = Vec::new();
    let mut n1 = 0u8;
    for (ch, s) in e.sats.iter().enumerate() {
        let sigs: Vec<(&ObsSignal, u8)> = s
            .signals
            .iter()
            .filter_map(|o| Some((o, sig_of(s.sat.sys, o.sig)?)))
            .filter(|(o, _)| o.code.is_some())
            .collect();
        let Some(&(o1, sig1)) = sigs.first() else {
            continue;
        };
        let f = |o: &ObsSignal| frequency(s.sat.sys, o.sig.band, s.glo_channel).unwrap_or(1.0);
        let p1 = o1.code.unwrap();
        let mut t1 = [0u8; 20];
        t1[0] = ch as u8;
        t1[1] = sig1.min(31);
        t1[2] = svid_of(s.sat);
        let mm = (p1 / 0.001).round() as u64;
        // Phase rapportée au code tel qu'il sera relu (au millimètre).
        let p1q = mm as f64 * 0.001;
        t1[3] = ((mm >> 32) & 0x0F) as u8;
        t1[4..8].copy_from_slice(&((mm & 0xFFFF_FFFF) as u32).to_le_bytes());
        let dop = o1
            .doppler
            .map(|d| (d / 1e-4).round() as i32)
            .unwrap_or(i32::MIN);
        t1[8..12].copy_from_slice(&dop.to_le_bytes());
        let (cm, cl) = match o1.phase {
            Some(l) => {
                let off = ((l - p1q * f(o1) / C) / 0.001).round() as i64;
                ((off >> 16) as i8, (off & 0xFFFF) as u16)
            }
            None => (-128, 0),
        };
        t1[12..14].copy_from_slice(&cl.to_le_bytes());
        t1[14] = cm as u8;
        let cnr_off = |sig: u8| if sig == 1 || sig == 2 { 0.0 } else { 10.0 };
        t1[15] = o1
            .cnr
            .map(|c| ((c - cnr_off(sig1)) / 0.25).round().clamp(0.0, 254.0) as u8)
            .unwrap_or(255);
        let lock_s = o1
            .lock_ms
            .map(|l| (l / 1000).min(65_534) as u16)
            .unwrap_or(65_535);
        t1[16..18].copy_from_slice(&lock_s.to_le_bytes());
        let mut info = (o1.half_cycle as u8) << 2;
        if s.sat.sys == Sys::Glonass {
            info |= ((s.glo_channel.unwrap_or(0) + 8) as u8) << 3;
        } else if sig1 >= 32 {
            t1[1] = 31;
            info |= (sig1 - 32) << 3;
        }
        t1[18] = info;
        t1[19] = (sigs.len() - 1) as u8;
        subs.extend_from_slice(&t1);
        for &(o, sig) in &sigs[1..] {
            let mut t2 = [0u8; 12];
            t2[0] = sig.min(31);
            t2[1] = o.lock_ms.map(|l| (l / 1000).min(254) as u8).unwrap_or(255);
            t2[2] = o
                .cnr
                .map(|c| ((c - cnr_off(sig)) / 0.25).round().clamp(0.0, 254.0) as u8)
                .unwrap_or(255);
            let p2 = o.code.unwrap();
            let co = ((p2 - p1) / 0.001).round() as i64;
            let d1 = o1.doppler.unwrap_or(0.0);
            let dof = o
                .doppler
                .map(|d| ((d - d1 * f(o) / f(o1)) / 1e-4).round() as i64)
                .unwrap_or(-16 << 16);
            t2[3] = ((co >> 16) as u8 & 0x07) | (((dof >> 16) as u8 & 0x1F) << 3);
            let (cm, cl) = match o.phase {
                Some(l) => {
                    let p2q = p1q + co as f64 * 0.001;
                    let off = ((l - p2q * f(o) / C) / 0.001).round() as i64;
                    ((off >> 16) as i8, (off & 0xFFFF) as u16)
                }
                None => (-128, 0),
            };
            t2[4] = cm as u8;
            let mut info2 = (o.half_cycle as u8) << 2;
            if sig >= 32 {
                t2[0] = 31;
                info2 |= (sig - 32) << 3;
            }
            t2[5] = info2;
            t2[6..8].copy_from_slice(&((co & 0xFFFF) as u16).to_le_bytes());
            t2[8..10].copy_from_slice(&cl.to_le_bytes());
            t2[10..12].copy_from_slice(&((dof & 0xFFFF) as u16).to_le_bytes());
            subs.extend_from_slice(&t2);
        }
        n1 += 1;
    }
    body.extend_from_slice(&[n1, 20, 12, 0, 0, 0]);
    body.extend_from_slice(&subs);
    block(MEAS_EPOCH, 1, &body)
}

// --- Trames de navigation brutes --------------------------------------------------------------------

fn words(b: &[u8], n: usize) -> Option<Vec<u32>> {
    (0..n)
        .map(|i| {
            b.get(20 + 4 * i..24 + 4 * i)
                .map(|x| u32::from_le_bytes(x.try_into().unwrap()))
        })
        .collect()
}

/// Bits contigus (MSB d'abord) de `n` mots de 32 bits.
fn packed(w: &[u32], bytes: usize) -> Vec<u8> {
    let mut b = vec![0u8; bytes.max(4 * w.len())];
    for (i, x) in w.iter().enumerate() {
        setbitu(&mut b, 32 * i, 32, *x as u64);
    }
    b.truncate(bytes);
    b
}

/// Décode une trame de navigation brute ; rend l'éphéméride complète le cas échéant.
fn navigation(nav: &mut NavDecoder, b: &[u8]) -> Option<Ephemeris> {
    let near = block_time(b)?;
    let sat = sat_of(*b.get(14)?)?;
    if *b.get(15)? == 0 {
        return None; // parité ou CRC faux selon le récepteur
    }
    match block_id(b) {
        GPS_RAW_CA | QZS_RAW_L1CA => {
            let w = words(b, 10)?;
            let mut bits = [0u8; 30];
            for (i, x) in w.iter().enumerate() {
                setbitu(&mut bits, 24 * i, 24, ((x >> 6) & 0xFF_FFFF) as u64);
            }
            nav.lnav(sat, bits, near)
        }
        GAL_RAW_INAV => {
            if !matches!(*b.get(17)? & 0x1F, 17 | 21 | 22) {
                return None;
            }
            let buf = packed(&words(b, 8)?, 32);
            if getbitu(&buf, 0, 1) != 0 || getbitu(&buf, 114, 1) != 1 {
                return None;
            }
            if getbitu(&buf, 1, 1) == 1 || getbitu(&buf, 115, 1) == 1 {
                return None; // page d'alerte
            }
            // CRC 24 bits de la page (paire sans sa queue, puis impaire jusqu'au CRC), en plus de
            // l'indicateur du récepteur.
            let mut crc_buf = [0u8; 25];
            for i in 0..196 {
                setbitu(&mut crc_buf, 4 + i, 1, getbitu(&buf, i, 1));
            }
            if gnss_codec::frame::crc24q(&crc_buf) != getbitu(&buf, 196, 24) as u32 {
                return None;
            }
            let mut w = [0u8; 16];
            for (i, x) in w.iter_mut().take(14).enumerate() {
                *x = getbitu(&buf, 2 + 8 * i, 8) as u8;
            }
            for i in 0..2 {
                w[14 + i] = getbitu(&buf, 116 + 8 * i, 8) as u8;
            }
            nav.inav(sat, getbitu(&w, 0, 6) as u8, w, near)
        }
        GLO_RAW_CA => {
            if sat.sys != Sys::Glonass {
                return None;
            }
            if let Some(&f) = b.get(18) {
                if (1..=14).contains(&f) {
                    nav.glo_channels.insert(sat.prn, f as i8 - 8);
                }
            }
            let buf = packed(&words(b, 3)?, 12);
            let mut s = [0u8; 10];
            s.copy_from_slice(&buf[..10]);
            // Trame de 30 s calée sur l'UTC (≈ temps GPS − 18 s) : chaînes 1 à 4 dans ses 8
            // premières secondes.
            let frame = ((near.sec - 18) as f64 / 30.0).floor() as u64;
            nav.glo(sat, s, frame, near)
        }
        BDS_RAW => {
            if sat.sys != Sys::Beidou {
                return None;
            }
            let buf = packed(&words(b, 10)?, 40);
            let mut s = [0u8; 38];
            s.copy_from_slice(&buf[..38]);
            nav.bds_d1(sat, s, near)
        }
        _ => None,
    }
}

/// Trames de navigation brutes SBF d'une éphéméride (doublure, essais) ; `t` : temps d'émission.
pub fn encode_raw_nav(e: &Ephemeris, t: Epoch) -> Vec<Vec<u8>> {
    let (wn, tow) = t.to_gps();
    let head = |svid: u8, src: u8, freq: u8| {
        let mut h = Vec::new();
        h.extend_from_slice(&((tow * 1000.0).round() as u32).to_le_bytes());
        h.extend_from_slice(&(wn as u16).to_le_bytes());
        h.extend_from_slice(&[svid, 1, 0, src, freq, 0]);
        h
    };
    let with = |mut h: Vec<u8>, w: &[u32]| {
        for x in w {
            h.extend_from_slice(&x.to_le_bytes());
        }
        h
    };
    let from_bits = |bits: &[u8], n: usize| -> Vec<u32> {
        (0..n).map(|i| getbitu(bits, 32 * i, 32) as u32).collect()
    };
    match e {
        Ephemeris::Kepler(k) => match k.sat.sys {
            Sys::Gps | Sys::Qzss => {
                let id = if k.sat.sys == Sys::Gps {
                    GPS_RAW_CA
                } else {
                    QZS_RAW_L1CA
                };
                crate::ubx::encode_lnav(k, t)
                    .iter()
                    .map(|w| block(id, 0, &with(head(svid_of(k.sat), 0, 0), &w[..])))
                    .collect()
            }
            Sys::Galileo => crate::ubx::encode_inav(k, t)
                .iter()
                .map(|w| {
                    // Page u-blox (paire 128 bits + impaire 128 bits) → disposition SBF (paire
                    // 114 bits puis impaire).
                    let mut ub = [0u8; 32];
                    for (i, x) in w.iter().enumerate() {
                        setbitu(&mut ub, 32 * i, 32, *x as u64);
                    }
                    let mut sb = [0u8; 32];
                    for i in 0..114 {
                        setbitu(&mut sb, i, 1, getbitu(&ub, i, 1));
                    }
                    for i in 0..120 {
                        setbitu(&mut sb, 114 + i, 1, getbitu(&ub, 128 + i, 1));
                    }
                    block(
                        GAL_RAW_INAV,
                        0,
                        &with(head(svid_of(k.sat), 17, 0), &from_bits(&sb, 8)),
                    )
                })
                .collect(),
            Sys::Beidou => crate::ubx::encode_bds_d1(k, t)
                .iter()
                .map(|w| {
                    let mut bits = [0u8; 40];
                    for (i, x) in w.iter().enumerate() {
                        setbitu(&mut bits, 30 * i, 30, *x as u64);
                    }
                    block(
                        BDS_RAW,
                        0,
                        &with(head(svid_of(k.sat), 28, 0), &from_bits(&bits, 10)),
                    )
                })
                .collect(),
            _ => Vec::new(),
        },
        Ephemeris::Glonass(g) => crate::ubx::encode_glo(g, 0)
            .iter()
            .map(|w| {
                // Chaîne u-blox (octets inversés par mot) → bits contigus.
                let mut bits = [0u8; 16];
                for (i, x) in w.iter().enumerate() {
                    bits[4 * i..4 * i + 4].copy_from_slice(&x.to_be_bytes());
                }
                block(
                    GLO_RAW_CA,
                    0,
                    &with(
                        head(svid_of(g.sat), 8, (g.channel + 8) as u8),
                        &from_bits(&bits, 3),
                    ),
                )
            })
            .collect(),
    }
}

// --- Conversion d'un flux -----------------------------------------------------------------------

/// Convertisseur SBF → observations et éphémérides.
#[derive(Default)]
pub struct Converter {
    pub deframer: Deframer,
    station_id: u16,
    lock: HashMap<(Sat, Signal), u32>,
    pub nav: NavDecoder,
    pub last_epoch: Option<Epoch>,
    pub meas: u64,
    pub raw_nav: u64,
    /// Dernier état matériel publié (`ReceiverStatus`), à prendre par l'appelant.
    pub health: Option<crate::rxhealth::RxHealth>,
}

impl Converter {
    pub fn new(station_id: u16) -> Self {
        Self {
            station_id,
            ..Default::default()
        }
    }

    pub fn push(&mut self, data: &[u8]) -> Output {
        self.deframer.push(data);
        let mut out = Output::default();
        while let Some(b) = self.deframer.next_block() {
            match block_id(&b) {
                MEAS_EPOCH => {
                    if let Some(e) = parse_meas_epoch(&b, self.station_id, &mut self.lock) {
                        self.meas += 1;
                        for s in &e.sats {
                            if let (Sys::Glonass, Some(k)) = (s.sat.sys, s.glo_channel) {
                                self.nav.glo_channels.insert(s.sat.prn, k);
                            }
                        }
                        self.last_epoch = Some(e.t);
                        out.epochs.push(e);
                    }
                }
                GPS_RAW_CA | QZS_RAW_L1CA | GAL_RAW_INAV | GLO_RAW_CA | BDS_RAW => {
                    self.raw_nav += 1;
                    if let Some(e) = navigation(&mut self.nav, &b) {
                        out.ephemerides.push(e);
                    }
                }
                crate::rxhealth::SBF_RECEIVER_STATUS => {
                    if let Some(h) = crate::rxhealth::from_sbf_receiver_status(&b) {
                        self.health = Some(h);
                    }
                }
                _ => {}
            }
        }
        out
    }

    pub fn ephemerides(&self) -> impl Iterator<Item = &Ephemeris> {
        self.nav.ephemerides()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Entrée trouvée par le fuzzing (`fuzz/regressions/sbf_converter/`) : bloc de navigation
    /// brute Galileo de 16 octets ; `b[17]` était lu sans vérifier la longueur (panique).
    #[test]
    fn fuzz_bloc_de_navigation_tronque() {
        let data = [
            0xb7, 0xcf, 0xff, 0x66, 0xe0, 0xe1, 0xce, 0x31, 0x30, 0x30, 0xfe,
        ];
        let _ = Converter::new(1).push(&data);
        let id = u16::from_le_bytes([data[0], data[1]]) & 0x1fff;
        let _ = Converter::new(1).push(&block(id, data[2] & 7, &data[3..]));
        // Blocs courts de chaque type de navigation brute, de 8 à 24 octets.
        for id in [GPS_RAW_CA, QZS_RAW_L1CA, GAL_RAW_INAV, GLO_RAW_CA, BDS_RAW] {
            for n in 0..=16 {
                let _ = Converter::new(1).push(&block(id, 0, &vec![0x31; n]));
            }
        }
        assert_eq!(block_id(&[0u8; 3]), 0);
    }

    /// Numéro de satellite hors plage (observation venue d'un autre décodeur) : l'encodeur ne
    /// déborde pas l'octet d'identifiant (panique en mise au point, trouvée par mutation).
    #[test]
    fn identifiant_hors_plage_sans_debordement() {
        for sys in [
            Sys::Gps,
            Sys::Glonass,
            Sys::Galileo,
            Sys::Sbas,
            Sys::Beidou,
            Sys::Qzss,
            Sys::Navic,
        ] {
            let e = EpochObs {
                t: Epoch::from_gps(2442, 1.0),
                station_id: 0,
                sats: vec![SatObs {
                    sat: Sat::new(sys, 255),
                    glo_channel: None,
                    signals: vec![ObsSignal {
                        sig: Signal::new(1, 'C'),
                        code: Some(2.2e7),
                        phase: None,
                        doppler: None,
                        cnr: None,
                        lock_ms: None,
                        slip: false,
                        half_cycle: false,
                    }],
                }],
            };
            let _ = encode_meas_epoch(&e);
        }
    }

    /// Seconde entrée du fuzzing : MeasEpoch annonçant `len2 = 0` avec des sous-blocs de type 2 ;
    /// le sous-bloc vide était indexé (`t2[0]`, panique).
    #[test]
    fn fuzz_meas_epoch_len2_nul() {
        // fuzz/regressions/sbf_converter/crash-0ed9510a…
        let data: &[u8] = &[
            0xbb, 0xcf, 0xdf, 0x00, 0x00, 0x00, 0xcf, 0x00, 0xdf, 0xcf, 0x20, 0x00, 0x1e, 0x1e,
            0x1e, 0x1e, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x75, 0xcf,
            0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e,
            0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e,
            0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e,
            0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e,
            0xe1, 0xe1, 0xe1, 0x1e, 0x1e, 0x1e, 0x1e, 0x1e, 0x31, 0x1e, 0x1e, 0x00, 0x00, 0xbb,
            0xcf, 0x25,
        ];
        let _ = Converter::new(1).push(data);
        let id = u16::from_le_bytes([data[0], data[1]]) & 0x1fff;
        let _ = Converter::new(1).push(&block(id, data[2] & 7, &data[3..]));
    }

    #[test]
    fn crc_et_tramage() {
        // Valeur de référence du CRC-16 CCITT (XModem) sur « 123456789 ».
        assert_eq!(crc16(b"123456789"), 0x31C3);
        let b = block(MEAS_EPOCH, 1, &[1, 2, 3, 4, 5, 6]);
        assert_eq!(b.len() % 4, 0);
        let mut d = Deframer::default();
        let mut flux = vec![b'$', b'x', 0xD3];
        flux.extend(&b);
        let mut faux = b.clone();
        faux[9] ^= 1;
        flux.extend(&faux);
        d.push(&flux);
        assert_eq!(d.next_block(), Some(b));
        assert_eq!(d.next_block(), None);
        assert_eq!(d.crc_errors, 1);
    }

    #[test]
    fn position_du_recepteur() {
        let mut body = vec![0u8; 88];
        body[0..4].copy_from_slice(&1000u32.to_le_bytes());
        body[4..6].copy_from_slice(&2443u16.to_le_bytes());
        body[6] = 1;
        body[8..16].copy_from_slice(&45.5f64.to_radians().to_le_bytes());
        body[16..24].copy_from_slice(&3.25f64.to_radians().to_le_bytes());
        body[24..32].copy_from_slice(&412.5f64.to_le_bytes());
        let b = block(PVT_GEODETIC, 2, &body);
        let (lat, lon, h) = parse_pvt_geodetic(&b).unwrap();
        assert!((lat - 45.5).abs() < 1e-9 && (lon - 3.25).abs() < 1e-9 && h == 412.5);
        let mut sans = body.clone();
        sans[6] = 0;
        assert!(parse_pvt_geodetic(&block(PVT_GEODETIC, 2, &sans)).is_none());
    }

    #[test]
    fn svid_et_signaux() {
        for sat in [
            Sat::new(Sys::Gps, 5),
            Sat::new(Sys::Glonass, 7),
            Sat::new(Sys::Galileo, 36),
            Sat::new(Sys::Beidou, 23),
            Sat::new(Sys::Beidou, 60),
            Sat::new(Sys::Qzss, 2),
        ] {
            assert_eq!(sat_of(svid_of(sat)), Some(sat));
        }
        assert_eq!(signal_of(21), Some((Sys::Galileo, Signal::new(7, 'Q'))));
        assert_eq!(signal_of(28), Some((Sys::Beidou, Signal::new(2, 'I'))));
        assert_eq!(sig_of(Sys::Glonass, Signal::new(2, 'C')), Some(11));
    }

    /// Monde simulé comme un mosaic en sortie SBF (réglage RTKBase) : mesures (types 1 et 2)
    /// relues au millimètre, éphémérides des quatre constellations décodées et justes.
    #[test]
    fn monde_simule_comme_un_mosaic() {
        use crate::sim::{SimConfig, SimWorld};
        let start = Epoch::from_gps(2390, 345_600.0);
        let mut w = SimWorld::new(SimConfig {
            start,
            duration_s: 60.0,
            interval_s: 1.0,
            systems: vec![Sys::Gps, Sys::Galileo, Sys::Glonass, Sys::Beidou],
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
                (Sys::Glonass, vec![Signal::new(1, 'C'), Signal::new(2, 'C')]),
                (Sys::Beidou, vec![Signal::new(2, 'I'), Signal::new(7, 'I')]),
            ],
            seed: 4,
            ..Default::default()
        });
        let mut c = Converter::new(0);
        let mut n = 0;
        for k in 0..3 {
            let e = w.next_epoch(start.add_secs(k as f64));
            let out = c.push(&encode_meas_epoch(&e));
            assert_eq!(out.epochs.len(), 1);
            let got = &out.epochs[0];
            for s in &e.sats {
                let g = got.sat(s.sat).unwrap_or_else(|| panic!("{:?}", s.sat));
                assert_eq!(g.glo_channel, s.glo_channel);
                for o in &s.signals {
                    let x = g
                        .signal(o.sig)
                        .unwrap_or_else(|| panic!("{:?} {}", s.sat, o.sig));
                    assert!(
                        (x.code.unwrap() - o.code.unwrap()).abs() < 0.0011,
                        "{:?} {}",
                        s.sat,
                        o.sig
                    );
                    if let (Some(a), Some(b)) = (x.phase, o.phase) {
                        assert!((a - b).abs() < 0.0011, "{:?} {} {a} {b}", s.sat, o.sig);
                    }
                    if let (Some(a), Some(b)) = (x.doppler, o.doppler) {
                        assert!((a - b).abs() < 2e-3, "{:?} {} {a} {b}", s.sat, o.sig);
                    }
                    n += 1;
                }
            }
        }
        assert!(n > 60, "{n}");
        let t = start.add_secs(3.0);
        let toe = |e: &Ephemeris| match e {
            Ephemeris::Kepler(k) => k.toe,
            Ephemeris::Glonass(g) => g.toe,
        };
        let current: Vec<Ephemeris> = w
            .nav
            .sats()
            .into_iter()
            .filter_map(|sat| {
                w.nav
                    .all(sat)
                    .min_by(|a, b| toe(a).diff(t).abs().total_cmp(&toe(b).diff(t).abs()))
                    .cloned()
            })
            .collect();
        let mut got = Vec::new();
        for _ in 0..2 {
            for e in &current {
                for b in encode_raw_nav(e, t) {
                    got.extend(c.push(&b).ephemerides);
                }
            }
        }
        let systems: std::collections::BTreeSet<_> = got.iter().map(|e| e.sat().sys).collect();
        assert_eq!(systems.len(), 4, "{systems:?}");
        for e in &got {
            let orig = current.iter().find(|o| o.sat() == e.sat()).unwrap();
            let (a, b) = (orig.state(t).pos, e.state(t).pos);
            let d = ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)).sqrt();
            assert!(d < 1.0, "{:?} : {d} m", e.sat());
        }
    }

    /// Dernière heure de la semaine GPS en SBF (doublure mosaic) : voir
    /// `ubx::tests::sfrbx_derniere_heure_de_la_semaine` ; témoin à 22:00 UTC.
    #[test]
    fn navigation_brute_derniere_heure_de_la_semaine() {
        for (t0, toe) in [
            (1_795_906_800.0, (2447, 0.0)),
            (1_795_903_200.0, (2446, 601_200.0)),
        ] {
            let mut c = Converter::new(0);
            let r = crate::ubx::tests::semaine_emise_et_decodee(t0, encode_raw_nav, &mut |b| {
                c.push(b).ephemerides
            });
            crate::ubx::tests::toutes_decodees(&r, toe);
        }
    }

    /// Dernière heure de la semaine BDT en SBF (doublure mosaic) : voir
    /// `ubx::tests::d1_derniere_heure_de_la_semaine_bdt` ; témoin à 22:00 UTC.
    #[test]
    fn d1_brute_derniere_heure_de_la_semaine_bdt() {
        for (t0, suivante) in [(1_795_906_800.0, true), (1_795_903_200.0, false)] {
            let mut c = Converter::new(0);
            let (t, r) = crate::ubx::tests::bds_emises_et_relues(t0, encode_raw_nav, &mut |b| {
                c.push(b).ephemerides
            });
            crate::ubx::tests::bds_toutes_relues(t, &r, suivante);
        }
    }
}

#[cfg(test)]
mod capture {
    /// Diagnostic d'un enregistrement SBF réel : `SBF_FILE=… cargo test -p gnss-engine --lib
    /// sbf::capture -- --ignored --nocapture`.
    #[test]
    #[ignore]
    fn fichier_sbf() {
        let Ok(p) = std::env::var("SBF_FILE") else {
            return;
        };
        let data = std::fs::read(p).unwrap();
        let mut c = super::Converter::new(0);
        let mut n = std::collections::BTreeMap::new();
        let mut ephs = std::collections::HashMap::new();
        let mut last = None;
        let mut first = None;
        for chunk in data.chunks(65_536) {
            let out = c.push(chunk);
            for e in out.ephemerides {
                *n.entry(format!("{:?}", e.sat().sys)).or_insert(0) += 1;
                ephs.insert(e.sat(), e);
            }
            if first.is_none() {
                first = out.epochs.first().cloned();
            }
            if let Some(e) = out.epochs.into_iter().last() {
                last = Some(e);
            }
        }
        eprintln!(
            "blocs {} (CRC faux {}), MeasEpoch {}, navigation brute {}, éphémérides {n:?}",
            c.deframer.blocks, c.deframer.crc_errors, c.meas, c.raw_nav
        );
        if let Some(e) = &first {
            let sigs: std::collections::BTreeSet<String> = e
                .sats
                .iter()
                .flat_map(|s| {
                    s.signals
                        .iter()
                        .map(move |o| format!("{}{}", s.sat.letter(), o.sig))
                })
                .collect();
            eprintln!(
                "première époque {:?} : {} satellites, signaux {sigs:?}",
                e.t.to_gps(),
                e.sats.len()
            );
            // MSM7 relu : tous les signaux, au millimètre.
            let mut asm = crate::obs::EpochAssembler::new();
            let mut back = None;
            for pl in crate::obs::encode_msm7(e, 0) {
                let f = gnss_codec::frame::encode_frame(&pl);
                let msg = rtcm_rs::MessageFrame::new(&f).unwrap().get_message();
                let b = crate::obs::msm_from_rtcm(&msg, e.t, &Default::default()).unwrap();
                if let Some(x) = asm.push(b) {
                    back = Some(x);
                }
            }
            let back = back.or_else(|| asm.flush()).unwrap();
            let (mut n, mut lost, mut worst) = (0, 0, 0.0f64);
            let mut lost_sigs = std::collections::BTreeSet::new();
            for s in &e.sats {
                for o in &s.signals {
                    n += 1;
                    let b = back.sat(s.sat).and_then(|x| x.signal(o.sig));
                    match (o.code, b.and_then(|x| x.code)) {
                        (Some(a), Some(b)) => worst = worst.max((a - b).abs()),
                        _ => {
                            lost += 1;
                            lost_sigs.insert(format!("{}{}", s.sat.letter(), o.sig));
                        }
                    }
                }
            }
            eprintln!(
                "MSM7 relu : {n} signaux, {lost} sans équivalent MSM {lost_sigs:?}, écart de code max {worst:.4} m"
            );
        }
        if let Some(e) = last {
            crate::ubx::spp_report(&e, &ephs);
        }
    }
}

//! Données brutes u-blox (UBX) → observations et éphémérides, pour produire du RTCM 3 comme le
//! faisait RTKBase (str2str) avec un ZED-F9P en sortie brute.
//!
//! - `UBX-RXM-RAWX` (0x02 0x15) : pseudodistance, phase, Doppler, C/N0, temps de verrouillage par
//!   signal → [`EpochObs`] (puis MSM7 par [`crate::obs::encode_msm7`]).
//! - `UBX-RXM-SFRBX` (0x02 0x13) : mots des messages de navigation → éphémérides GPS LNAV,
//!   Galileo I/NAV (CRC vérifié), BeiDou D1 (satellites MEO/IGSO) et GLONASS (chaînes 1 à 4) →
//!   [`Ephemeris`] (puis 1019, 1046, 1042, 1020). Positions des champs : documents d'interface
//!   (IS-GPS-200, Galileo OS SIS ICD, BDS-SIS-ICD, GLONASS ICD), disposition des mots u-blox telle
//!   que RTKLIB la lit (`ublox.c`, `rcvraw.c`, licence BSD-2).
//!
//! Sans contrôle de parité (GPS, BeiDou) ni de Hamming (GLONASS) : une éphéméride n'est rendue
//! qu'après **deux décodages identiques** consécutifs et des contrôles de vraisemblance (orbite,
//! excentricité, semaine) ; Galileo, dont les pages portent un CRC 24 bits, est rendu au premier.
//!
//! Les encodeurs inverses (`encode_*`) servent aux essais et à la doublure de récepteur.

use crate::eph::{EphSource, Ephemeris, GloEph, KeplerEph};
use crate::obs::{EpochObs, ObsSignal, SatObs};
use crate::sat::{Sat, Signal, Sys};
use crate::time::{Epoch, LeapAnnouncement, LeapObservation, LeapOrigin, LeapSource};
use std::collections::HashMap;
use std::sync::Arc;

const SC: f64 = std::f64::consts::PI;
const SYNC: [u8; 2] = [0xB5, 0x62];
const MAX_PAYLOAD: usize = 8192;
pub const RXM: u8 = 0x02;
pub const RAWX: u8 = 0x15;
pub const SFRBX: u8 = 0x13;
pub const NAV: u8 = 0x01;
pub const PVT: u8 = 0x07;

/// Position d'une charge UBX-NAV-PVT (92 octets) : latitude et longitude (°), hauteur
/// ellipsoïdale (m). Seulement avec `gnssFixOK` et un point 3D (3), 3D + estime (4) ou en mode
/// temps (5 : base en position fixe, qui annonce sa position déclarée).
pub fn parse_nav_pvt(p: &[u8]) -> Option<(f64, f64, f64)> {
    if p.len() < 92 || p[21] & 0x01 == 0 || !matches!(p[20], 3..=5) {
        return None;
    }
    let i4 = |o: usize| i32::from_le_bytes(p[o..o + 4].try_into().unwrap());
    let (lon, lat, h) = (
        i4(24) as f64 * 1e-7,
        i4(28) as f64 * 1e-7,
        i4(32) as f64 / 1000.0,
    );
    (lat.abs() <= 90.0 && lon.abs() <= 180.0).then_some((lat, lon, h))
}

fn p2(n: i32) -> f64 {
    2f64.powi(n)
}

// --- Bits (ordre MSB d'abord, comme les documents d'interface) ------------------------------------

pub fn getbitu(b: &[u8], pos: usize, len: usize) -> u64 {
    let mut v = 0u64;
    for i in pos..pos + len {
        let bit = b.get(i / 8).map(|x| (x >> (7 - i % 8)) & 1).unwrap_or(0);
        v = (v << 1) | bit as u64;
    }
    v
}

pub fn getbits(b: &[u8], pos: usize, len: usize) -> i64 {
    let u = getbitu(b, pos, len);
    if len > 0 && (u >> (len - 1)) & 1 == 1 {
        (u as i64) - (1i64 << len)
    } else {
        u as i64
    }
}

/// Signe et module (GLONASS).
fn getbitg(b: &[u8], pos: usize, len: usize) -> i64 {
    let s = getbitu(b, pos, 1);
    let m = getbitu(b, pos + 1, len - 1) as i64;
    if s == 1 {
        -m
    } else {
        m
    }
}

fn getbitu2(b: &[u8], p1: usize, l1: usize, p2_: usize, l2: usize) -> u64 {
    (getbitu(b, p1, l1) << l2) | getbitu(b, p2_, l2)
}

fn getbits2(b: &[u8], p1: usize, l1: usize, p2_: usize, l2: usize) -> i64 {
    let u = getbitu2(b, p1, l1, p2_, l2);
    let len = l1 + l2;
    if (u >> (len - 1)) & 1 == 1 {
        (u as i64) - (1i64 << len)
    } else {
        u as i64
    }
}

pub fn setbitu(b: &mut [u8], pos: usize, len: usize, v: u64) {
    for i in 0..len {
        let bit = (v >> (len - 1 - i)) & 1;
        let k = pos + i;
        if let Some(x) = b.get_mut(k / 8) {
            if bit == 1 {
                *x |= 1 << (7 - k % 8);
            } else {
                *x &= !(1 << (7 - k % 8));
            }
        }
    }
}

fn setbits(b: &mut [u8], pos: usize, len: usize, v: i64) {
    let m = if len >= 64 {
        u64::MAX
    } else {
        (1u64 << len) - 1
    };
    setbitu(b, pos, len, (v as u64) & m);
}

fn setbitg(b: &mut [u8], pos: usize, len: usize, v: i64) {
    setbitu(b, pos, 1, (v < 0) as u64);
    setbitu(b, pos + 1, len - 1, v.unsigned_abs());
}

fn setbitu2(b: &mut [u8], p1: usize, l1: usize, p2_: usize, l2: usize, v: u64) {
    setbitu(b, p1, l1, v >> l2);
    setbitu(b, p2_, l2, v & ((1u64 << l2) - 1));
}

fn setbits2(b: &mut [u8], p1: usize, l1: usize, p2_: usize, l2: usize, v: i64) {
    let len = l1 + l2;
    setbitu2(b, p1, l1, p2_, l2, (v as u64) & ((1u64 << len) - 1));
}

// --- Tramage UBX ------------------------------------------------------------------------------------

fn fletcher(data: &[u8]) -> (u8, u8) {
    let (mut a, mut b) = (0u8, 0u8);
    for &x in data {
        a = a.wrapping_add(x);
        b = b.wrapping_add(a);
    }
    (a, b)
}

/// Trame UBX complète.
pub fn frame(class: u8, id: u8, payload: &[u8]) -> Vec<u8> {
    let mut f = Vec::with_capacity(payload.len() + 8);
    f.extend_from_slice(&SYNC);
    f.push(class);
    f.push(id);
    f.extend_from_slice(&(payload.len() as u16).to_le_bytes());
    f.extend_from_slice(payload);
    let (a, b) = fletcher(&f[2..]);
    f.push(a);
    f.push(b);
    f
}

/// Extraction des trames UBX d'un flux (mêlé ou non de RTCM ou de NMEA).
#[derive(Default)]
pub struct Deframer {
    buf: Vec<u8>,
    pub frames: u64,
    pub checksum_errors: u64,
}

impl Deframer {
    pub fn push(&mut self, data: &[u8]) {
        self.buf.extend_from_slice(data);
        if self.buf.len() > 4 * MAX_PAYLOAD {
            let cut = self.buf.len() - 2 * MAX_PAYLOAD;
            self.buf.drain(..cut);
        }
    }

    /// Prochaine trame valide : (classe, identifiant, charge utile).
    pub fn next_frame(&mut self) -> Option<(u8, u8, Vec<u8>)> {
        loop {
            let start = self.buf.windows(2).position(|w| w == SYNC)?;
            if start > 0 {
                self.buf.drain(..start);
            }
            if self.buf.len() < 6 {
                return None;
            }
            let len = u16::from_le_bytes([self.buf[4], self.buf[5]]) as usize;
            if len > MAX_PAYLOAD {
                self.buf.drain(..2);
                continue;
            }
            if self.buf.len() < len + 8 {
                return None;
            }
            let (a, b) = fletcher(&self.buf[2..6 + len]);
            if a != self.buf[6 + len] || b != self.buf[7 + len] {
                self.checksum_errors += 1;
                self.buf.drain(..2);
                continue;
            }
            let out = (self.buf[2], self.buf[3], self.buf[6..6 + len].to_vec());
            self.buf.drain(..len + 8);
            self.frames += 1;
            return Some(out);
        }
    }
}

// --- Correspondance des systèmes et des signaux ---------------------------------------------------

fn sys_of(gnss_id: u8) -> Option<Sys> {
    Some(match gnss_id {
        0 => Sys::Gps,
        1 => Sys::Sbas,
        2 => Sys::Galileo,
        3 => Sys::Beidou,
        5 => Sys::Qzss,
        6 => Sys::Glonass,
        7 => Sys::Navic,
        _ => return None,
    })
}

fn gnss_id_of(sys: Sys) -> u8 {
    match sys {
        Sys::Gps => 0,
        Sys::Sbas => 1,
        Sys::Galileo => 2,
        Sys::Beidou => 3,
        Sys::Qzss => 5,
        Sys::Glonass => 6,
        Sys::Navic => 7,
    }
}

/// Signal RINEX 3 d'un `sigId` u-blox (description des signaux de la série F9 et X20).
pub fn signal_of(sys: Sys, sig_id: u8) -> Option<Signal> {
    let s = |b, a| Some(Signal::new(b, a));
    match (sys, sig_id) {
        (Sys::Gps, 0) => s(1, 'C'),
        (Sys::Gps, 3) => s(2, 'L'),
        (Sys::Gps, 4) => s(2, 'S'),
        (Sys::Gps, 6) => s(5, 'I'),
        (Sys::Gps, 7) => s(5, 'Q'),
        (Sys::Sbas, 0) => s(1, 'C'),
        (Sys::Galileo, 0) => s(1, 'C'),
        (Sys::Galileo, 1) => s(1, 'B'),
        (Sys::Galileo, 3) => s(5, 'I'),
        (Sys::Galileo, 4) => s(5, 'Q'),
        (Sys::Galileo, 5) => s(7, 'I'),
        (Sys::Galileo, 6) => s(7, 'Q'),
        (Sys::Galileo, 8) => s(6, 'B'),
        (Sys::Galileo, 9) => s(6, 'C'),
        (Sys::Beidou, 0 | 1) => s(2, 'I'),
        (Sys::Beidou, 2 | 3) => s(7, 'I'),
        (Sys::Beidou, 5) => s(1, 'P'),
        (Sys::Beidou, 6) => s(1, 'D'),
        (Sys::Beidou, 7) => s(5, 'P'),
        (Sys::Beidou, 8) => s(5, 'D'),
        (Sys::Qzss, 0) => s(1, 'C'),
        (Sys::Qzss, 4) => s(2, 'S'),
        (Sys::Qzss, 5) => s(2, 'L'),
        (Sys::Qzss, 8) => s(5, 'I'),
        (Sys::Qzss, 9) => s(5, 'Q'),
        (Sys::Glonass, 0) => s(1, 'C'),
        (Sys::Glonass, 2) => s(2, 'C'),
        (Sys::Navic, 0) => s(5, 'A'),
        _ => None,
    }
}

fn sig_id_of(sys: Sys, sig: Signal, prn: u8) -> Option<u8> {
    (0u8..12)
        .filter(|&i| signal_of(sys, i) == Some(sig))
        // BeiDou : D1 (MEO, IGSO) ou D2 (GEO) selon le satellite.
        .find(|&i| sys != Sys::Beidou || i > 3 || (i % 2 == 1) == is_bds_geo(prn))
}

fn is_bds_geo(prn: u8) -> bool {
    prn <= 5 || prn >= 59
}

/// Numéro de satellite RINEX d'un `svId` u-blox.
fn prn_of(sys: Sys, sv_id: u8) -> Option<u8> {
    match sys {
        Sys::Sbas if (120..=158).contains(&sv_id) => Some(sv_id - 100),
        Sys::Sbas => None,
        Sys::Glonass if sv_id == 255 || sv_id == 0 || sv_id > 32 => None,
        _ if sv_id == 0 => None,
        _ => Some(sv_id),
    }
}

fn sv_id_of(sat: Sat) -> u8 {
    match sat.sys {
        Sys::Sbas => sat.prn + 100,
        _ => sat.prn,
    }
}

// --- RXM-RAWX -------------------------------------------------------------------------------------

/// Mesures d'une époque. `lock` garde le dernier temps de verrouillage par signal pour poser
/// l'indicateur de saut quand il recule.
pub fn parse_rawx(
    p: &[u8],
    station_id: u16,
    lock: &mut HashMap<(Sat, Signal), u16>,
) -> Option<EpochObs> {
    if p.len() < 16 {
        return None;
    }
    let tow = f64::from_le_bytes(p[0..8].try_into().ok()?);
    let week = u16::from_le_bytes([p[8], p[9]]) as i64;
    let n = p[11] as usize;
    if p.len() < 16 + 32 * n || !(0.0..604_800.5).contains(&tow) {
        return None;
    }
    let mut sats: Vec<SatObs> = Vec::new();
    for k in 0..n {
        let m = &p[16 + 32 * k..16 + 32 * (k + 1)];
        let pr = f64::from_le_bytes(m[0..8].try_into().ok()?);
        let cp = f64::from_le_bytes(m[8..16].try_into().ok()?);
        let dop = f32::from_le_bytes(m[16..20].try_into().ok()?) as f64;
        let (gnss, sv, sig_id, freq_id) = (m[20], m[21], m[22], m[23]);
        let locktime = u16::from_le_bytes([m[24], m[25]]);
        let cno = m[26];
        let trk = m[30];
        let Some(sys) = sys_of(gnss) else { continue };
        let Some(prn) = prn_of(sys, sv) else { continue };
        let Some(sig) = signal_of(sys, sig_id) else {
            continue;
        };
        let sat = Sat::new(sys, prn);
        let pr_valid = trk & 1 == 1;
        let cp_valid = trk & 2 == 2;
        let half_ok = trk & 4 == 4;
        let prev = lock.insert((sat, sig), locktime);
        let slip = cp_valid && prev.is_some_and(|x| locktime < x);
        let obs = ObsSignal {
            sig,
            code: (pr_valid && pr.is_finite() && pr > 1.0e6).then_some(pr),
            phase: (cp_valid && cp.is_finite() && cp != 0.0).then_some(cp),
            doppler: dop.is_finite().then_some(dop),
            cnr: (cno > 0).then_some(cno as f64),
            lock_ms: cp_valid.then_some(locktime as u64),
            slip,
            half_cycle: cp_valid && !half_ok,
        };
        if obs.code.is_none() && obs.phase.is_none() {
            continue;
        }
        let glo_channel = (sys == Sys::Glonass && freq_id <= 13).then(|| freq_id as i8 - 7);
        match sats.iter_mut().find(|s| s.sat == sat) {
            Some(s) => {
                if !s.signals.iter().any(|x| x.sig == sig) {
                    s.signals.push(obs);
                }
                if s.glo_channel.is_none() {
                    s.glo_channel = glo_channel;
                }
            }
            None => sats.push(SatObs {
                sat,
                glo_channel,
                signals: vec![obs],
            }),
        }
    }
    sats.sort_by_key(|s| s.sat);
    for s in &mut sats {
        s.signals.sort_by_key(|x| (x.sig.band, x.sig.attr));
    }
    Some(EpochObs {
        t: Epoch::from_gps(week, tow),
        station_id,
        sats,
    })
}

/// GPS − UTC d'une charge RXM-RAWX : (`leapS`, validité `recStat.leapSec`).
pub fn rawx_leap(p: &[u8]) -> Option<(i64, bool)> {
    if p.len() < 16 {
        return None;
    }
    Some((p[10] as i8 as i64, p[12] & 0x01 == 0x01))
}

/// Trame RXM-RAWX d'une époque (doublure, essais). `trk` : prValid, cpValid, demi-cycle résolu.
pub fn encode_rawx(e: &EpochObs) -> Vec<u8> {
    let (week, tow) = e.t.to_gps();
    let mut cells: Vec<[u8; 32]> = Vec::new();
    for s in &e.sats {
        for o in &s.signals {
            let Some(sig_id) = sig_id_of(s.sat.sys, o.sig, s.sat.prn) else {
                continue;
            };
            let mut m = [0u8; 32];
            m[0..8].copy_from_slice(&o.code.unwrap_or(0.0).to_le_bytes());
            m[8..16].copy_from_slice(&o.phase.unwrap_or(0.0).to_le_bytes());
            m[16..20].copy_from_slice(&(o.doppler.unwrap_or(0.0) as f32).to_le_bytes());
            m[20] = gnss_id_of(s.sat.sys);
            m[21] = sv_id_of(s.sat);
            m[22] = sig_id;
            m[23] = s.glo_channel.map(|k| (k + 7) as u8).unwrap_or(0);
            let lock = o.lock_ms.unwrap_or(0).min(64_500) as u16;
            m[24..26].copy_from_slice(&lock.to_le_bytes());
            m[26] = o.cnr.unwrap_or(0.0).round().clamp(0.0, 255.0) as u8;
            m[27] = 5;
            m[28] = 2;
            m[29] = 5;
            m[30] = (o.code.is_some() as u8)
                | (o.phase.is_some() as u8) << 1
                | ((o.phase.is_some() && !o.half_cycle) as u8) << 2;
            cells.push(m);
        }
    }
    let mut p = Vec::with_capacity(16 + 32 * cells.len());
    p.extend_from_slice(&tow.to_le_bytes());
    p.extend_from_slice(&(week as u16).to_le_bytes());
    // Secondes intercalaires en vigueur (table, ou signaux validés).
    p.push(crate::time::leap_seconds(e.t.sec).clamp(-128, 127) as i8 as u8);
    p.push(cells.len() as u8);
    p.push(0x01); // leapSec connu
    p.push(1); // version
    p.extend_from_slice(&[0, 0]);
    for c in &cells {
        p.extend_from_slice(c);
    }
    frame(RXM, RAWX, &p)
}

// --- RXM-SFRBX : messages de navigation -------------------------------------------------------------

/// Mots d'une trame SFRBX : (système, numéro, canal GLONASS, mots).
pub fn parse_sfrbx(p: &[u8]) -> Option<(Sys, u8, Option<i8>, Vec<u32>)> {
    if p.len() < 8 {
        return None;
    }
    let sys = sys_of(p[0])?;
    let prn = prn_of(sys, p[1])?;
    let n = p[4] as usize;
    if p.len() < 8 + 4 * n {
        return None;
    }
    let words = (0..n)
        .map(|k| u32::from_le_bytes(p[8 + 4 * k..12 + 4 * k].try_into().unwrap()))
        .collect();
    let chan = (sys == Sys::Glonass && p[3] <= 13).then(|| p[3] as i8 - 7);
    Some((sys, prn, chan, words))
}

fn sfrbx(sat: Sat, sig_id: u8, freq_id: u8, words: &[u32]) -> Vec<u8> {
    let mut p = vec![
        gnss_id_of(sat.sys),
        sv_id_of(sat),
        sig_id,
        freq_id,
        words.len() as u8,
        0,
        2,
        0,
    ];
    for w in words {
        p.extend_from_slice(&w.to_le_bytes());
    }
    frame(RXM, SFRBX, &p)
}

/// Contrôles de vraisemblance d'une éphéméride képlérienne.
fn plausible(e: &KeplerEph, near: Epoch) -> bool {
    let a = e.sqrt_a * e.sqrt_a;
    let range = match e.sat.sys {
        Sys::Gps | Sys::Qzss => (2.5e7, 4.4e7),
        Sys::Galileo => (2.8e7, 3.1e7),
        Sys::Beidou => (2.6e7, 4.3e7),
        _ => return false,
    };
    a > range.0
        && a < range.1
        && (0.0..0.1).contains(&e.e)
        && e.toe.diff(near).abs() < 4.0 * 86_400.0
        && e.toc.diff(near).abs() < 4.0 * 86_400.0
}

fn plausible_glo(g: &GloEph) -> bool {
    let r = (g.pos[0].powi(2) + g.pos[1].powi(2) + g.pos[2].powi(2)).sqrt();
    let v = (g.vel[0].powi(2) + g.vel[1].powi(2) + g.vel[2].powi(2)).sqrt();
    (2.4e7..2.65e7).contains(&r) && (3000.0..4500.0).contains(&v) && g.taun.abs() < 1e-2
}

// GPS / QZSS LNAV : 10 mots de 30 bits, 24 bits utiles en tête (bits 29..6 du mot u-blox).

fn lnav_bits(words: &[u32]) -> Option<[u8; 30]> {
    if words.len() < 10 {
        return None;
    }
    let mut b = [0u8; 30];
    for (i, w) in words.iter().take(10).enumerate() {
        setbitu(&mut b, 24 * i, 24, ((w >> 6) & 0xFF_FFFF) as u64);
    }
    (getbitu(&b, 0, 8) == 0x8B).then_some(b)
}

fn decode_lnav(sat: Sat, sub: &[[u8; 30]; 3], near: Epoch) -> Option<KeplerEph> {
    let (s1, s2, s3) = (&sub[0], &sub[1], &sub[2]);
    let tow = getbitu(s1, 24, 17) as f64 * 6.0;
    let week10 = getbitu(s1, 48, 10) as i64;
    let ura = getbitu(s1, 60, 4) as u8;
    let svh = getbitu(s1, 64, 6) as u32;
    let iodc = (getbitu(s1, 70, 2) << 8 | getbitu(s1, 168, 8)) as u32;
    let tgd = getbits(s1, 160, 8) as f64 * p2(-31);
    let toc = getbitu(s1, 176, 16) as f64 * 16.0;
    let af2 = getbits(s1, 192, 8) as f64 * p2(-55);
    let af1 = getbits(s1, 200, 16) as f64 * p2(-43);
    let af0 = getbits(s1, 216, 22) as f64 * p2(-31);
    let iode2 = getbitu(s2, 48, 8) as u32;
    let crs = getbits(s2, 56, 16) as f64 * p2(-5);
    let deln = getbits(s2, 72, 16) as f64 * p2(-43) * SC;
    let m0 = getbits(s2, 88, 32) as f64 * p2(-31) * SC;
    let cuc = getbits(s2, 120, 16) as f64 * p2(-29);
    let e = getbitu(s2, 136, 32) as f64 * p2(-33);
    let cus = getbits(s2, 168, 16) as f64 * p2(-29);
    let sqrt_a = getbitu(s2, 184, 32) as f64 * p2(-19);
    let toe = getbitu(s2, 216, 16) as f64 * 16.0;
    let cic = getbits(s3, 48, 16) as f64 * p2(-29);
    let omega0 = getbits(s3, 64, 32) as f64 * p2(-31) * SC;
    let cis = getbits(s3, 96, 16) as f64 * p2(-29);
    let i0 = getbits(s3, 112, 32) as f64 * p2(-31) * SC;
    let crc = getbits(s3, 144, 16) as f64 * p2(-5);
    let omega = getbits(s3, 160, 32) as f64 * p2(-31) * SC;
    let omega_dot = getbits(s3, 192, 24) as f64 * p2(-43) * SC;
    let iode3 = getbitu(s3, 216, 8) as u32;
    let idot = getbits(s3, 224, 14) as f64 * p2(-43) * SC;
    if iode2 != iode3 || iode2 != iodc & 0xFF {
        return None;
    }
    let week = crate::eph::resolve_week(week10, 10, near);
    let tof = Epoch::from_gps(week, tow);
    let eph = KeplerEph {
        sat,
        source: if sat.sys == Sys::Qzss {
            EphSource::QzssLnav
        } else {
            EphSource::GpsLnav
        },
        iode: iode2,
        iodc,
        toe: crate::eph::near_week(week, toe, tof),
        toc: crate::eph::near_week(week, toc, tof),
        sqrt_a,
        e,
        i0,
        omega0,
        omega,
        m0,
        delta_n: deln,
        omega_dot,
        idot,
        cuc,
        cus,
        crc,
        crs,
        cic,
        cis,
        af0,
        af1,
        af2,
        tgd: [tgd, 0.0],
        ura_index: ura,
        health: svh,
        healthy: svh == 0,
    };
    plausible(&eph, near).then_some(eph)
}

fn rnd(x: f64, scale: f64) -> i64 {
    (x / scale).round() as i64
}

/// Les trois sous-trames LNAV d'une éphéméride, en mots u-blox (24 bits utiles en tête, parité
/// nulle) ; `t` : temps GPS d'émission de la première sous-trame. La semaine de la sous-trame 1
/// est celle de l'émission, pas celle de toe : dans la dernière heure de la semaine, une
/// éphéméride de toe 0 de la semaine suivante est émise avec la semaine en cours (comme les vrais
/// satellites, et comme le lit `decode_lnav`).
pub fn encode_lnav(e: &KeplerEph, t: Epoch) -> [[u32; 10]; 3] {
    let (week, tow) = t.to_gps();
    let (_, toe) = e.toe.to_gps();
    let (_, toc) = e.toc.to_gps();
    let mut subs = [[0u8; 30]; 3];
    for (k, s) in subs.iter_mut().enumerate() {
        setbitu(s, 0, 8, 0x8B);
        let how = ((tow / 6.0).floor() as u64 + k as u64 + 1) % 100_800;
        setbitu(s, 24, 17, how);
        setbitu(s, 43, 3, k as u64 + 1);
    }
    let s1 = &mut subs[0];
    setbitu(s1, 48, 10, (week % 1024) as u64);
    setbitu(s1, 60, 4, e.ura_index as u64);
    setbitu(s1, 64, 6, e.health as u64);
    setbitu(s1, 70, 2, (e.iodc >> 8) as u64);
    setbits(s1, 160, 8, rnd(e.tgd[0], p2(-31)));
    setbitu(s1, 168, 8, (e.iodc & 0xFF) as u64);
    setbitu(s1, 176, 16, (toc / 16.0).round() as u64);
    setbits(s1, 192, 8, rnd(e.af2, p2(-55)));
    setbits(s1, 200, 16, rnd(e.af1, p2(-43)));
    setbits(s1, 216, 22, rnd(e.af0, p2(-31)));
    let s2 = &mut subs[1];
    setbitu(s2, 48, 8, e.iode as u64);
    setbits(s2, 56, 16, rnd(e.crs, p2(-5)));
    setbits(s2, 72, 16, rnd(e.delta_n / SC, p2(-43)));
    setbits(s2, 88, 32, rnd(e.m0 / SC, p2(-31)));
    setbits(s2, 120, 16, rnd(e.cuc, p2(-29)));
    setbitu(s2, 136, 32, rnd(e.e, p2(-33)) as u64);
    setbits(s2, 168, 16, rnd(e.cus, p2(-29)));
    setbitu(s2, 184, 32, rnd(e.sqrt_a, p2(-19)) as u64);
    setbitu(s2, 216, 16, (toe / 16.0).round() as u64);
    let s3 = &mut subs[2];
    setbits(s3, 48, 16, rnd(e.cic, p2(-29)));
    setbits(s3, 64, 32, rnd(e.omega0 / SC, p2(-31)));
    setbits(s3, 96, 16, rnd(e.cis, p2(-29)));
    setbits(s3, 112, 32, rnd(e.i0 / SC, p2(-31)));
    setbits(s3, 144, 16, rnd(e.crc, p2(-5)));
    setbits(s3, 160, 32, rnd(e.omega / SC, p2(-31)));
    setbits(s3, 192, 24, rnd(e.omega_dot / SC, p2(-43)));
    setbitu(s3, 216, 8, e.iode as u64);
    setbits(s3, 224, 14, rnd(e.idot / SC, p2(-43)));
    let mut out = [[0u32; 10]; 3];
    for (k, s) in subs.iter().enumerate() {
        for i in 0..10 {
            out[k][i] = (getbitu(s, 24 * i, 24) as u32) << 6;
        }
    }
    out
}

// Galileo I/NAV : 8 mots u-blox = page paire (128 bits) puis page impaire (128 bits).

fn inav_word(words: &[u32]) -> Option<(u8, [u8; 16])> {
    if words.len() < 8 {
        return None;
    }
    let mut b = [0u8; 32];
    for (i, w) in words.iter().take(8).enumerate() {
        setbitu(&mut b, 32 * i, 32, *w as u64);
    }
    let (even, odd) = (&b[..16], &b[16..]);
    if getbitu(even, 0, 1) != 0 || getbitu(odd, 0, 1) != 1 {
        return None;
    }
    if getbitu(even, 1, 1) == 1 || getbitu(odd, 1, 1) == 1 {
        return None; // page d'alerte
    }
    let mut crc_buf = [0u8; 26];
    for i in 0..15 {
        setbitu(&mut crc_buf, 4 + 8 * i, 8, getbitu(even, 8 * i, 8));
    }
    for i in 0..11 {
        setbitu(&mut crc_buf, 118 + 8 * i, 8, getbitu(odd, 8 * i, 8));
    }
    if gnss_codec::frame::crc24q(&crc_buf[..25]) != getbitu(odd, 82, 24) as u32 {
        return None;
    }
    let mut w = [0u8; 16];
    for i in 0..14 {
        w[i] = getbitu(even, 2 + 8 * i, 8) as u8;
    }
    for i in 0..2 {
        w[14 + i] = getbitu(odd, 2 + 8 * i, 8) as u8;
    }
    Some((getbitu(&w, 0, 6) as u8, w))
}

fn decode_inav(sat: Sat, w: &[[u8; 16]; 5], near: Epoch) -> Option<KeplerEph> {
    let (w1, w2, w3, w4, w5) = (&w[0], &w[1], &w[2], &w[3], &w[4]);
    let types = [w1, w2, w3, w4, w5].map(|x| getbitu(x, 0, 6));
    if types != [1, 2, 3, 4, 5] {
        return None;
    }
    let iod = [w1, w2, w3, w4].map(|x| getbitu(x, 6, 10));
    if iod.iter().any(|&x| x != iod[0]) {
        return None;
    }
    let toe = getbitu(w1, 16, 14) as f64 * 60.0;
    let m0 = getbits(w1, 30, 32) as f64 * p2(-31) * SC;
    let e = getbitu(w1, 62, 32) as f64 * p2(-33);
    let sqrt_a = getbitu(w1, 94, 32) as f64 * p2(-19);
    let omega0 = getbits(w2, 16, 32) as f64 * p2(-31) * SC;
    let i0 = getbits(w2, 48, 32) as f64 * p2(-31) * SC;
    let omega = getbits(w2, 80, 32) as f64 * p2(-31) * SC;
    let idot = getbits(w2, 112, 14) as f64 * p2(-43) * SC;
    let omega_dot = getbits(w3, 16, 24) as f64 * p2(-43) * SC;
    let deln = getbits(w3, 40, 16) as f64 * p2(-43) * SC;
    let cuc = getbits(w3, 56, 16) as f64 * p2(-29);
    let cus = getbits(w3, 72, 16) as f64 * p2(-29);
    let crc = getbits(w3, 88, 16) as f64 * p2(-5);
    let crs = getbits(w3, 104, 16) as f64 * p2(-5);
    let sisa = getbitu(w3, 120, 8) as u8;
    let svid = getbitu(w4, 16, 6) as u8;
    let cic = getbits(w4, 22, 16) as f64 * p2(-29);
    let cis = getbits(w4, 38, 16) as f64 * p2(-29);
    let toc = getbitu(w4, 54, 14) as f64 * 60.0;
    let af0 = getbits(w4, 68, 31) as f64 * p2(-34);
    let af1 = getbits(w4, 99, 21) as f64 * p2(-46);
    let af2 = getbits(w4, 120, 6) as f64 * p2(-59);
    let mut i = 6 + 11 + 11 + 14 + 5;
    let bgd_a = getbits(w5, i, 10) as f64 * p2(-32);
    i += 10;
    let bgd_b = getbits(w5, i, 10) as f64 * p2(-32);
    i += 10;
    let e5b_hs = getbitu(w5, i, 2) as u32;
    let e1b_hs = getbitu(w5, i + 2, 2) as u32;
    let e5b_dvs = getbitu(w5, i + 4, 1) as u32;
    let e1b_dvs = getbitu(w5, i + 5, 1) as u32;
    let wn = getbitu(w5, i + 6, 12) as i64;
    let tow = getbitu(w5, i + 18, 20) as f64;
    if svid != sat.prn {
        return None;
    }
    let week = wn + crate::time::GST_WEEK0_GPS;
    let tof = Epoch::from_gps(week, tow);
    let health = e5b_hs << 4 | e5b_dvs << 3 | e1b_hs << 1 | e1b_dvs;
    let eph = KeplerEph {
        sat,
        source: EphSource::GalInav,
        iode: iod[0] as u32,
        iodc: iod[0] as u32,
        toe: crate::eph::near_week(week, toe, tof),
        toc: crate::eph::near_week(week, toc, tof),
        sqrt_a,
        e,
        i0,
        omega0,
        omega,
        m0,
        delta_n: deln,
        omega_dot,
        idot,
        cuc,
        cus,
        crc,
        crs,
        cic,
        cis,
        af0,
        af1,
        af2,
        tgd: [bgd_a, bgd_b],
        ura_index: sisa,
        health,
        healthy: health == 0,
    };
    plausible(&eph, near).then_some(eph)
}

/// Les cinq mots I/NAV d'une éphéméride, chacun en page paire et impaire u-blox (8 mots, CRC
/// calculé) ; `t` : temps d'émission, dont la semaine et le temps dans la semaine (GST) sont
/// transmis dans le mot 5 (semaine d'émission, pas celle de toe, comme pour `encode_lnav`).
pub fn encode_inav(e: &KeplerEph, t: Epoch) -> Vec<[u32; 8]> {
    let (week, tow) = t.to_gps();
    let (_, toe) = e.toe.to_gps();
    let (_, toc) = e.toc.to_gps();
    let mut words = [[0u8; 16]; 5];
    for (k, w) in words.iter_mut().enumerate() {
        setbitu(w, 0, 6, k as u64 + 1);
        if k < 4 {
            setbitu(w, 6, 10, e.iode as u64);
        }
    }
    let w1 = &mut words[0];
    setbitu(w1, 16, 14, (toe / 60.0).round() as u64);
    setbits(w1, 30, 32, rnd(e.m0 / SC, p2(-31)));
    setbitu(w1, 62, 32, rnd(e.e, p2(-33)) as u64);
    setbitu(w1, 94, 32, rnd(e.sqrt_a, p2(-19)) as u64);
    let w2 = &mut words[1];
    setbits(w2, 16, 32, rnd(e.omega0 / SC, p2(-31)));
    setbits(w2, 48, 32, rnd(e.i0 / SC, p2(-31)));
    setbits(w2, 80, 32, rnd(e.omega / SC, p2(-31)));
    setbits(w2, 112, 14, rnd(e.idot / SC, p2(-43)));
    let w3 = &mut words[2];
    setbits(w3, 16, 24, rnd(e.omega_dot / SC, p2(-43)));
    setbits(w3, 40, 16, rnd(e.delta_n / SC, p2(-43)));
    setbits(w3, 56, 16, rnd(e.cuc, p2(-29)));
    setbits(w3, 72, 16, rnd(e.cus, p2(-29)));
    setbits(w3, 88, 16, rnd(e.crc, p2(-5)));
    setbits(w3, 104, 16, rnd(e.crs, p2(-5)));
    setbitu(w3, 120, 8, e.ura_index as u64);
    let w4 = &mut words[3];
    setbitu(w4, 16, 6, e.sat.prn as u64);
    setbits(w4, 22, 16, rnd(e.cic, p2(-29)));
    setbits(w4, 38, 16, rnd(e.cis, p2(-29)));
    setbitu(w4, 54, 14, (toc / 60.0).round() as u64);
    setbits(w4, 68, 31, rnd(e.af0, p2(-34)));
    setbits(w4, 99, 21, rnd(e.af1, p2(-46)));
    setbits(w4, 120, 6, rnd(e.af2, p2(-59)));
    let w5 = &mut words[4];
    let mut i = 6 + 11 + 11 + 14 + 5;
    setbits(w5, i, 10, rnd(e.tgd[0], p2(-32)));
    i += 10;
    setbits(w5, i, 10, rnd(e.tgd[1], p2(-32)));
    i += 10;
    setbitu(w5, i, 2, ((e.health >> 4) & 3) as u64);
    setbitu(w5, i + 2, 2, ((e.health >> 1) & 3) as u64);
    setbitu(w5, i + 4, 1, ((e.health >> 3) & 1) as u64);
    setbitu(w5, i + 5, 1, (e.health & 1) as u64);
    setbitu(w5, i + 6, 12, (week - crate::time::GST_WEEK0_GPS) as u64);
    setbitu(w5, i + 18, 20, tow.floor() as u64 % 604_800);
    words.iter().map(inav_pages).collect()
}

/// Page paire et impaire u-blox (8 mots, CRC calculé) d'un mot I/NAV de 128 bits.
fn inav_pages(w: &[u8; 16]) -> [u32; 8] {
    let mut b = [0u8; 32];
    let (even, odd) = b.split_at_mut(16);
    setbitu(even, 0, 1, 0);
    setbitu(odd, 0, 1, 1);
    for i in 0..14 {
        setbitu(even, 2 + 8 * i, 8, w[i] as u64);
    }
    for i in 0..2 {
        setbitu(odd, 2 + 8 * i, 8, w[14 + i] as u64);
    }
    let mut crc_buf = [0u8; 26];
    for i in 0..15 {
        setbitu(&mut crc_buf, 4 + 8 * i, 8, getbitu(even, 8 * i, 8));
    }
    for i in 0..11 {
        setbitu(&mut crc_buf, 118 + 8 * i, 8, getbitu(odd, 8 * i, 8));
    }
    let crc = gnss_codec::frame::crc24q(&crc_buf[..25]);
    setbitu(odd, 82, 24, crc as u64);
    let mut out = [0u32; 8];
    for (k, o) in out.iter_mut().enumerate() {
        *o = getbitu(&b, 32 * k, 32) as u32;
    }
    out
}

// BeiDou D1 : 10 mots de 30 bits (bits d'information désentrelacés en tête, parité en queue).

fn bds_bits(words: &[u32]) -> Option<(u8, [u8; 38])> {
    if words.len() < 10 {
        return None;
    }
    let mut b = [0u8; 38];
    for (i, w) in words.iter().take(10).enumerate() {
        setbitu(&mut b, 30 * i, 30, (w & 0x3FFF_FFFF) as u64);
    }
    if getbitu(&b, 0, 11) != 0x712 {
        return None;
    }
    Some((getbitu(&b, 15, 3) as u8, b))
}

fn decode_bds_d1(sat: Sat, sub: &[[u8; 38]; 3], near: Epoch) -> Option<KeplerEph> {
    let (s1, s2, s3) = (&sub[0], &sub[1], &sub[2]);
    if getbitu(s1, 15, 3) != 1 || getbitu(s2, 15, 3) != 2 || getbitu(s3, 15, 3) != 3 {
        return None;
    }
    let sat_h1 = getbitu(s1, 42, 1) as u32;
    let aodc = getbitu(s1, 43, 5) as u32;
    let urai = getbitu(s1, 48, 4) as u8;
    let week = getbitu(s1, 60, 13) as i64;
    let toc = getbitu2(s1, 73, 9, 90, 8) as f64 * 8.0;
    let tgd1 = getbits(s1, 98, 10) as f64 * 0.1e-9;
    let tgd2 = getbits2(s1, 108, 4, 120, 6) as f64 * 0.1e-9;
    let af2 = getbits(s1, 214, 11) as f64 * p2(-66);
    let af0 = getbits2(s1, 225, 7, 240, 17) as f64 * p2(-33);
    let af1 = getbits2(s1, 257, 5, 270, 17) as f64 * p2(-50);
    let aode = getbitu(s1, 287, 5) as u32;
    let deln = getbits2(s2, 42, 10, 60, 6) as f64 * p2(-43) * SC;
    let cuc = getbits2(s2, 66, 16, 90, 2) as f64 * p2(-31);
    let m0 = getbits2(s2, 92, 20, 120, 12) as f64 * p2(-31) * SC;
    let e = getbitu2(s2, 132, 10, 150, 22) as f64 * p2(-33);
    let cus = getbits(s2, 180, 18) as f64 * p2(-31);
    let crc = getbits2(s2, 198, 4, 210, 14) as f64 * p2(-6);
    let crs = getbits2(s2, 224, 8, 240, 10) as f64 * p2(-6);
    let sqrt_a = getbitu2(s2, 250, 12, 270, 20) as f64 * p2(-19);
    let toe1 = getbitu(s2, 290, 2);
    let toe2 = getbitu2(s3, 42, 10, 60, 5);
    let i0 = getbits2(s3, 65, 17, 90, 15) as f64 * p2(-31) * SC;
    let cic = getbits2(s3, 105, 7, 120, 11) as f64 * p2(-31);
    let omega_dot = getbits2(s3, 131, 11, 150, 13) as f64 * p2(-43) * SC;
    let cis = getbits2(s3, 163, 9, 180, 9) as f64 * p2(-31);
    let idot = getbits2(s3, 189, 13, 210, 1) as f64 * p2(-43) * SC;
    let omega0 = getbits2(s3, 211, 21, 240, 11) as f64 * p2(-31) * SC;
    let omega = getbits2(s3, 251, 11, 270, 21) as f64 * p2(-31) * SC;
    let toe = ((toe1 << 15) | toe2) as f64 * 8.0;
    let eph = KeplerEph {
        sat,
        source: EphSource::BdsD1D2,
        iode: aode,
        iodc: aodc,
        // Semaine de la sous-trame 1 = semaine d'émission : toe et toc ramenées près de la
        // réception (toe de la semaine suivante en fin de semaine BDT).
        toe: crate::eph::near_week_bdt(week, toe, near),
        toc: crate::eph::near_week_bdt(week, toc, near),
        sqrt_a,
        e,
        i0,
        omega0,
        omega,
        m0,
        delta_n: deln,
        omega_dot,
        idot,
        cuc,
        cus,
        crc,
        crs,
        cic,
        cis,
        af0,
        af1,
        af2,
        tgd: [tgd1, tgd2],
        ura_index: urai,
        health: sat_h1,
        healthy: sat_h1 == 0,
    };
    plausible(&eph, near).then_some(eph)
}

/// Les trois sous-trames D1 d'une éphéméride BeiDou, en mots u-blox de 30 bits (parité nulle) ;
/// `t` : instant d'émission de la première sous-trame. Semaine et SOW de la sous-trame 1 sont
/// ceux de l'émission (BDT), comme chez les vrais satellites : une toe de la semaine suivante,
/// émise en fin de semaine BDT, part avec la semaine en cours.
pub fn encode_bds_d1(e: &KeplerEph, t: Epoch) -> [[u32; 10]; 3] {
    let (week, sow) = t.to_bdt();
    let (_, toe) = e.toe.to_bdt();
    let (_, toc) = e.toc.to_bdt();
    let mut subs = [[0u8; 38]; 3];
    for (k, s) in subs.iter_mut().enumerate() {
        setbitu(s, 0, 11, 0x712);
        setbitu(s, 15, 3, k as u64 + 1);
        setbitu2(s, 18, 8, 30, 12, (sow as u64 + 6 * k as u64) % 604_800);
    }
    let s1 = &mut subs[0];
    setbitu(s1, 42, 1, e.health as u64 & 1);
    setbitu(s1, 43, 5, e.iodc as u64);
    setbitu(s1, 48, 4, e.ura_index as u64);
    setbitu(s1, 60, 13, week as u64);
    setbitu2(s1, 73, 9, 90, 8, (toc / 8.0).round() as u64);
    setbits(s1, 98, 10, rnd(e.tgd[0], 0.1e-9));
    setbits2(s1, 108, 4, 120, 6, rnd(e.tgd[1], 0.1e-9));
    setbits(s1, 214, 11, rnd(e.af2, p2(-66)));
    setbits2(s1, 225, 7, 240, 17, rnd(e.af0, p2(-33)));
    setbits2(s1, 257, 5, 270, 17, rnd(e.af1, p2(-50)));
    setbitu(s1, 287, 5, e.iode as u64);
    let s2 = &mut subs[1];
    setbits2(s2, 42, 10, 60, 6, rnd(e.delta_n / SC, p2(-43)));
    setbits2(s2, 66, 16, 90, 2, rnd(e.cuc, p2(-31)));
    setbits2(s2, 92, 20, 120, 12, rnd(e.m0 / SC, p2(-31)));
    setbitu2(s2, 132, 10, 150, 22, rnd(e.e, p2(-33)) as u64);
    setbits(s2, 180, 18, rnd(e.cus, p2(-31)));
    setbits2(s2, 198, 4, 210, 14, rnd(e.crc, p2(-6)));
    setbits2(s2, 224, 8, 240, 10, rnd(e.crs, p2(-6)));
    setbitu2(s2, 250, 12, 270, 20, rnd(e.sqrt_a, p2(-19)) as u64);
    let toe8 = (toe / 8.0).round() as u64;
    setbitu(s2, 290, 2, toe8 >> 15);
    let s3 = &mut subs[2];
    setbitu2(s3, 42, 10, 60, 5, toe8 & 0x7FFF);
    setbits2(s3, 65, 17, 90, 15, rnd(e.i0 / SC, p2(-31)));
    setbits2(s3, 105, 7, 120, 11, rnd(e.cic, p2(-31)));
    setbits2(s3, 131, 11, 150, 13, rnd(e.omega_dot / SC, p2(-43)));
    setbits2(s3, 163, 9, 180, 9, rnd(e.cis, p2(-31)));
    setbits2(s3, 189, 13, 210, 1, rnd(e.idot / SC, p2(-43)));
    setbits2(s3, 211, 21, 240, 11, rnd(e.omega0 / SC, p2(-31)));
    setbits2(s3, 251, 11, 270, 21, rnd(e.omega / SC, p2(-31)));
    let mut out = [[0u32; 10]; 3];
    for (k, s) in subs.iter().enumerate() {
        for i in 0..10 {
            out[k][i] = getbitu(s, 30 * i, 30) as u32;
        }
    }
    out
}

// GLONASS : chaînes de 85 bits, 4 mots u-blox (octets de chaque mot inversés), numéro de trame
// u-blox dans les octets 12 et 13.

fn glo_string(words: &[u32]) -> Option<(u8, [u8; 10], [u8; 2])> {
    if words.len() < 4 {
        return None;
    }
    let mut b = [0u8; 16];
    for (i, w) in words.iter().take(4).enumerate() {
        b[4 * i..4 * i + 4].copy_from_slice(&w.to_be_bytes());
    }
    let m = getbitu(&b, 1, 4) as u8;
    if !(1..=15).contains(&m) {
        return None;
    }
    let mut s = [0u8; 10];
    s.copy_from_slice(&b[..10]);
    Some((m, s, [b[12], b[13]]))
}

fn decode_glo(strings: &[[u8; 10]; 4], channel: i8, near: Epoch) -> Option<GloEph> {
    let mut b = [0u8; 40];
    for (k, s) in strings.iter().enumerate() {
        b[10 * k..10 * k + 10].copy_from_slice(s);
    }
    let mut i = 1;
    let mut take = |n: usize| {
        let p = i;
        i += n;
        p
    };
    let frn1 = getbitu(&b, take(4), 4);
    take(2);
    let _p1 = getbitu(&b, take(2), 2);
    let tk_h = getbitu(&b, take(5), 5);
    let tk_m = getbitu(&b, take(6), 6);
    let tk_s = getbitu(&b, take(1), 1) as f64 * 30.0;
    let vx = getbitg(&b, take(24), 24) as f64 * p2(-20) * 1e3;
    let ax = getbitg(&b, take(5), 5) as f64 * p2(-30) * 1e3;
    let x = getbitg(&b, take(27), 27) as f64 * p2(-11) * 1e3;
    take(4);
    let frn2 = getbitu(&b, take(4), 4);
    let bn = getbitu(&b, take(3), 3);
    take(1);
    let tb = getbitu(&b, take(7), 7);
    take(5);
    let vy = getbitg(&b, take(24), 24) as f64 * p2(-20) * 1e3;
    let ay = getbitg(&b, take(5), 5) as f64 * p2(-30) * 1e3;
    let y = getbitg(&b, take(27), 27) as f64 * p2(-11) * 1e3;
    take(4);
    let frn3 = getbitu(&b, take(4), 4);
    take(1);
    let gamn = getbitg(&b, take(11), 11) as f64 * p2(-40);
    take(1);
    take(2);
    take(1);
    let vz = getbitg(&b, take(24), 24) as f64 * p2(-20) * 1e3;
    let az = getbitg(&b, take(5), 5) as f64 * p2(-30) * 1e3;
    let z = getbitg(&b, take(27), 27) as f64 * p2(-11) * 1e3;
    take(4);
    let frn4 = getbitu(&b, take(4), 4);
    let taun = getbitg(&b, take(22), 22) as f64 * p2(-30);
    let dtaun = getbitg(&b, take(5), 5) as f64 * p2(-30);
    let en = getbitu(&b, take(5), 5);
    take(14);
    take(1);
    take(4);
    take(3);
    take(11);
    let slot = getbitu(&b, take(5), 5) as u8;
    if (frn1, frn2, frn3, frn4) != (1, 2, 3, 4) || slot == 0 {
        return None;
    }
    let _ = (tk_h, tk_m, tk_s);
    let toe = Epoch::from_glonass_tod(tb as f64 * 900.0, near);
    let g = GloEph {
        sat: Sat::new(Sys::Glonass, slot),
        channel,
        iode: (tb & 0x7F) as u32,
        toe,
        pos: [x, y, z],
        vel: [vx, vy, vz],
        acc: [ax, ay, az],
        taun,
        gamn,
        dtaun,
        age_days: en as u32,
        healthy: bn & 4 == 0,
    };
    plausible_glo(&g).then_some(g)
}

/// Les quatre chaînes GLONASS d'une éphéméride, en mots u-blox (Hamming nul) ; `frame_id` :
/// numéro de trame u-blox (identique pour les quatre chaînes d'une trame).
pub fn encode_glo(g: &GloEph, frame_id: u16) -> [[u32; 4]; 4] {
    let mut b = [0u8; 40];
    let mut i = 1;
    let mut put = |b: &mut [u8], n: usize, f: &dyn Fn(&mut [u8], usize)| {
        f(b, i);
        i += n;
    };
    let tod = g.toe.to_glonass_tod();
    let tb = ((tod / 900.0).round() as u64) & 0x7F;
    let tk = tod - 30.0;
    put(&mut b, 4, &|b, p| setbitu(b, p, 4, 1));
    put(&mut b, 2, &|_, _| ());
    put(&mut b, 2, &|_, _| ());
    put(&mut b, 5, &|b, p| {
        setbitu(b, p, 5, (tk / 3600.0).floor() as u64 % 24)
    });
    put(&mut b, 6, &|b, p| {
        setbitu(b, p, 6, ((tk % 3600.0) / 60.0).floor() as u64)
    });
    put(&mut b, 1, &|b, p| {
        setbitu(b, p, 1, ((tk % 60.0) >= 30.0) as u64)
    });
    let (vel, acc, pos) = (g.vel, g.acc, g.pos);
    put(&mut b, 24, &|b, p| {
        setbitg(b, p, 24, rnd(vel[0] / 1e3, p2(-20)))
    });
    put(&mut b, 5, &|b, p| {
        setbitg(b, p, 5, rnd(acc[0] / 1e3, p2(-30)))
    });
    put(&mut b, 27, &|b, p| {
        setbitg(b, p, 27, rnd(pos[0] / 1e3, p2(-11)))
    });
    put(&mut b, 4, &|_, _| ());
    put(&mut b, 4, &|b, p| setbitu(b, p, 4, 2));
    let bn = if g.healthy { 0 } else { 4 };
    put(&mut b, 3, &|b, p| setbitu(b, p, 3, bn));
    put(&mut b, 1, &|_, _| ());
    put(&mut b, 7, &|b, p| setbitu(b, p, 7, tb));
    put(&mut b, 5, &|_, _| ());
    put(&mut b, 24, &|b, p| {
        setbitg(b, p, 24, rnd(vel[1] / 1e3, p2(-20)))
    });
    put(&mut b, 5, &|b, p| {
        setbitg(b, p, 5, rnd(acc[1] / 1e3, p2(-30)))
    });
    put(&mut b, 27, &|b, p| {
        setbitg(b, p, 27, rnd(pos[1] / 1e3, p2(-11)))
    });
    put(&mut b, 4, &|_, _| ());
    put(&mut b, 4, &|b, p| setbitu(b, p, 4, 3));
    put(&mut b, 1, &|_, _| ());
    let gamn = g.gamn;
    put(&mut b, 11, &|b, p| setbitg(b, p, 11, rnd(gamn, p2(-40))));
    put(&mut b, 1, &|_, _| ());
    put(&mut b, 2, &|_, _| ());
    put(&mut b, 1, &|_, _| ());
    put(&mut b, 24, &|b, p| {
        setbitg(b, p, 24, rnd(vel[2] / 1e3, p2(-20)))
    });
    put(&mut b, 5, &|b, p| {
        setbitg(b, p, 5, rnd(acc[2] / 1e3, p2(-30)))
    });
    put(&mut b, 27, &|b, p| {
        setbitg(b, p, 27, rnd(pos[2] / 1e3, p2(-11)))
    });
    put(&mut b, 4, &|_, _| ());
    put(&mut b, 4, &|b, p| setbitu(b, p, 4, 4));
    let (taun, dtaun, en, slot) = (g.taun, g.dtaun, g.age_days, g.sat.prn);
    put(&mut b, 22, &|b, p| setbitg(b, p, 22, rnd(taun, p2(-30))));
    put(&mut b, 5, &|b, p| setbitg(b, p, 5, rnd(dtaun, p2(-30))));
    put(&mut b, 5, &|b, p| setbitu(b, p, 5, en as u64));
    put(&mut b, 14, &|_, _| ());
    put(&mut b, 1, &|_, _| ());
    put(&mut b, 4, &|_, _| ());
    put(&mut b, 3, &|_, _| ());
    put(&mut b, 11, &|_, _| ());
    put(&mut b, 5, &|b, p| setbitu(b, p, 5, slot as u64));
    let mut out = [[0u32; 4]; 4];
    for k in 0..4 {
        let mut s = [0u8; 16];
        s[..10].copy_from_slice(&b[10 * k..10 * k + 10]);
        s[12..14].copy_from_slice(&frame_id.to_be_bytes());
        for w in 0..4 {
            out[k][w] = u32::from_be_bytes(s[4 * w..4 * w + 4].try_into().unwrap());
        }
    }
    out
}

/// Trames SFRBX d'une éphéméride (doublure de récepteur, essais) ; `t` : temps d'émission.
pub fn encode_sfrbx(e: &Ephemeris, t: Epoch) -> Vec<Vec<u8>> {
    match e {
        Ephemeris::Kepler(k) => match k.sat.sys {
            Sys::Gps | Sys::Qzss => encode_lnav(k, t)
                .iter()
                .map(|w| sfrbx(k.sat, 0, 0, w))
                .collect(),
            Sys::Galileo => encode_inav(k, t)
                .iter()
                .map(|w| sfrbx(k.sat, 1, 0, w))
                .collect(),
            Sys::Beidou if !is_bds_geo(k.sat.prn) => encode_bds_d1(k, t)
                .iter()
                .map(|w| sfrbx(k.sat, 0, 0, w))
                .collect(),
            _ => Vec::new(),
        },
        Ephemeris::Glonass(g) => {
            let fid = (t.to_glonass_tod() / 30.0).floor() as u16;
            encode_glo(g, fid)
                .iter()
                .map(|w| sfrbx(g.sat, 0, (g.channel + 7) as u8, w))
                .collect()
        }
    }
}

// --- Décodage des messages de navigation (commun à UBX et SBF) ----------------------------------

#[derive(Default)]
struct SatNav {
    lnav: [Option<[u8; 30]>; 3],
    inav: [Option<[u8; 16]>; 5],
    d1: [Option<[u8; 38]>; 3],
    glo: [Option<[u8; 10]>; 4],
    glo_frame: u64,
    /// Dernier décodage en attente de confirmation (deux décodages identiques).
    pending: Option<Ephemeris>,
    /// Dernière éphéméride rendue.
    last: Option<Ephemeris>,
}

/// Assemble les pages de navigation de chaque satellite et rend les éphémérides complètes,
/// quel que soit le format du récepteur (UBX RXM-SFRBX, SBF *Raw*).
#[derive(Default)]
pub struct NavDecoder {
    nav: HashMap<Sat, SatNav>,
    /// Canal de fréquence GLONASS par numéro de satellite (mesures ou trames de navigation).
    pub glo_channels: HashMap<u8, i8>,
    /// Source GPS − UTC nourrie par les paramètres UTC décodés ; `None` : source globale
    /// ([`LeapSource::global`]).
    pub leap: Option<Arc<LeapSource>>,
    /// Dernier décodage de la page UTC GPS (ΔtLS, WNLSF, DN, ΔtLSF), en attente d'un second
    /// identique (LNAV sans contrôle de parité).
    lnav_utc_pending: Option<[i64; 4]>,
}

/// Paramètres de saut (ΔtLS, WNLSF tronqué, DN, ΔtLSF) d'une sous-trame 4 page 18 GPS LNAV
/// (SV ID 56), positions RTKLIB (`decode_subfrm4`) / IS-GPS-200 tableau 20-IV.
fn lnav_utc(b: &[u8; 30]) -> Option<[i64; 4]> {
    if getbitu(b, 43, 3) != 4 || getbitu(b, 50, 6) != 56 {
        return None;
    }
    Some([
        getbits(b, 192, 8),
        getbitu(b, 200, 8) as i64,
        getbitu(b, 208, 8) as i64,
        getbits(b, 216, 8),
    ])
}

/// Paramètres de saut (ΔtLS, WNLSF tronqué, DN, ΔtLSF) d'un mot I/NAV de type 6 (Galileo OS
/// SIS ICD, tableau 44).
fn inav_utc(w: &[u8; 16]) -> Option<[i64; 4]> {
    if getbitu(w, 0, 6) != 6 {
        return None;
    }
    Some([
        getbits(w, 62, 8),
        getbitu(w, 86, 8) as i64,
        getbitu(w, 94, 3) as i64,
        getbits(w, 97, 8),
    ])
}

/// Lecture GPS − UTC tirée de paramètres de saut ; `gps_week_offset` : 0 pour GPS, 1024 pour les
/// semaines GST de Galileo.
fn utc_observation(
    origin: LeapOrigin,
    [dt_ls, wn_lsf, dn, dt_lsf]: [i64; 4],
    near: Epoch,
    gps_week_offset: i64,
    validated: bool,
) -> Option<LeapObservation> {
    if !(1..=7).contains(&dn) {
        return None;
    }
    let near_week = near.to_gps().0 - gps_week_offset;
    let week = crate::time::resolve_week(wn_lsf, 8, near_week) + gps_week_offset;
    Some(LeapObservation {
        origin,
        validated,
        at: near,
        current_s: dt_ls,
        // ΔtLSF = ΔtLS : aucun saut en attente (WNLSF/DN désignent alors le dernier).
        next: (dt_lsf != dt_ls).then(|| LeapAnnouncement::from_week_day(week, dn, dt_lsf)),
    })
}

impl NavDecoder {
    /// Source GPS − UTC que ce décodeur nourrit.
    pub fn leap_source(&self) -> &LeapSource {
        self.leap.as_deref().unwrap_or(LeapSource::global())
    }

    /// Sous-trame GPS/QZSS LNAV (240 bits utiles, 24 par mot).
    pub fn lnav(&mut self, sat: Sat, b: [u8; 30], near: Epoch) -> Option<Ephemeris> {
        if getbitu(&b, 0, 8) != 0x8B {
            return None;
        }
        let id = getbitu(&b, 43, 3) as usize;
        if let Some(u) = lnav_utc(&b) {
            // Sans parité : la page ne compte qu'après deux décodages identiques.
            if self.lnav_utc_pending == Some(u) {
                if let Some(o) = utc_observation(LeapOrigin::GpsLnav, u, near, 0, true) {
                    self.leap_source().observe(&o);
                }
            }
            self.lnav_utc_pending = Some(u);
            return None;
        }
        if !(1..=3).contains(&id) {
            return None;
        }
        let st = self.nav.entry(sat).or_default();
        st.lnav[id - 1] = Some(b);
        if id != 3 {
            return None;
        }
        let [Some(a), Some(b2), Some(c)] = st.lnav else {
            return None;
        };
        let e = decode_lnav(sat, &[a, b2, c], near).map(Ephemeris::Kepler)?;
        self.emit(sat, e, false)
    }

    /// Mot I/NAV Galileo (128 bits) dont l'intégrité est déjà vérifiée (CRC).
    pub fn inav(&mut self, sat: Sat, t: u8, w: [u8; 16], near: Epoch) -> Option<Ephemeris> {
        if let Some(u) = inav_utc(&w) {
            // Mot protégé par CRC : lecture validée d'emblée.
            let o = utc_observation(
                LeapOrigin::GalileoInav,
                u,
                near,
                crate::time::GST_WEEK0_GPS,
                true,
            );
            if let Some(o) = o {
                self.leap_source().observe(&o);
            }
            return None;
        }
        if !(1..=5).contains(&t) {
            return None;
        }
        let st = self.nav.entry(sat).or_default();
        st.inav[t as usize - 1] = Some(w);
        if t != 5 {
            return None;
        }
        let [Some(a), Some(b), Some(c), Some(d), Some(e)] = st.inav else {
            return None;
        };
        let e = decode_inav(sat, &[a, b, c, d, e], near).map(Ephemeris::Kepler)?;
        self.emit(sat, e, true)
    }

    /// Sous-trame BeiDou D1 (300 bits, satellites MEO et IGSO).
    pub fn bds_d1(&mut self, sat: Sat, b: [u8; 38], near: Epoch) -> Option<Ephemeris> {
        if is_bds_geo(sat.prn) || getbitu(&b, 0, 11) != 0x712 {
            return None;
        }
        let id = getbitu(&b, 15, 3) as usize;
        if !(1..=5).contains(&id) {
            return None;
        }
        let st = self.nav.entry(sat).or_default();
        if id <= 3 {
            st.d1[id - 1] = Some(b);
        }
        if id != 3 {
            return None;
        }
        let [Some(a), Some(b2), Some(c)] = st.d1 else {
            return None;
        };
        let e = decode_bds_d1(sat, &[a, b2, c], near).map(Ephemeris::Kepler)?;
        self.emit(sat, e, false)
    }

    /// Chaîne GLONASS (bits 1 à 84 ; bit 0 inutilisé) ; `frame` : identifiant de la trame de
    /// 30 s qui la porte (les chaînes 1 à 4 d'une même trame forment l'éphéméride).
    pub fn glo(&mut self, sat: Sat, s: [u8; 10], frame: u64, near: Epoch) -> Option<Ephemeris> {
        let m = getbitu(&s, 1, 4) as usize;
        if !(1..=15).contains(&m) {
            return None;
        }
        let chan = self.glo_channels.get(&sat.prn).copied();
        let st = self.nav.entry(sat).or_default();
        if frame != st.glo_frame {
            st.glo = Default::default();
            st.glo_frame = frame;
        }
        if m <= 4 {
            st.glo[m - 1] = Some(s);
        }
        if m != 4 {
            return None;
        }
        let [Some(a), Some(b), Some(c), Some(d)] = st.glo else {
            return None;
        };
        let g = decode_glo(&[a, b, c, d], chan?, near)?;
        if g.sat != sat {
            return None;
        }
        self.emit(sat, Ephemeris::Glonass(g), false)
    }

    /// Rend une éphéméride nouvelle ; sans contrôle d'intégrité, seulement après deux décodages
    /// identiques.
    fn emit(&mut self, sat: Sat, e: Ephemeris, checked: bool) -> Option<Ephemeris> {
        let st = self.nav.get_mut(&sat)?;
        if !checked && st.pending.as_ref() != Some(&e) {
            st.pending = Some(e);
            return None;
        }
        st.pending = None;
        if st.last.as_ref() == Some(&e) {
            return None;
        }
        st.last = Some(e.clone());
        Some(e)
    }

    /// Dernières éphémérides connues (une par satellite), pour les rediffuser.
    pub fn ephemerides(&self) -> impl Iterator<Item = &Ephemeris> {
        self.nav.values().filter_map(|s| s.last.as_ref())
    }
}

// --- Conversion d'un flux UBX ---------------------------------------------------------------------

/// Ce qu'un flux de récepteur a produit.
#[derive(Debug, Default)]
pub struct Output {
    pub epochs: Vec<EpochObs>,
    pub ephemerides: Vec<Ephemeris>,
}

/// Convertisseur UBX → observations et éphémérides, avec son état (verrouillages, pages).
#[derive(Default)]
pub struct Converter {
    pub deframer: Deframer,
    station_id: u16,
    lock: HashMap<(Sat, Signal), u16>,
    pub nav: NavDecoder,
    /// Dernière époque des mesures (sert à dater les messages de navigation).
    pub last_epoch: Option<Epoch>,
    /// Heure approchée (horloge du système) pour dater les messages de navigation d'un flux sans
    /// RXM-RAWX (récepteur qui sort ses observations en RTCM et ses éphémérides en SFRBX) ; seule
    /// la semaine en dépend.
    pub time_hint: Option<Epoch>,
    pub rawx: u64,
    pub sfrbx: u64,
    /// Dernier état matériel publié (`UBX-MON-RF`), à prendre par l'appelant.
    pub health: Option<crate::rxhealth::RxHealth>,
}

impl Converter {
    pub fn new(station_id: u16) -> Self {
        Self {
            station_id,
            ..Default::default()
        }
    }

    /// Pousse des octets du récepteur ; rend les époques et éphémérides complètes.
    pub fn push(&mut self, data: &[u8]) -> Output {
        self.deframer.push(data);
        let mut out = Output::default();
        while let Some((class, id, p)) = self.deframer.next_frame() {
            match (class, id) {
                (RXM, RAWX) => {
                    if let Some(e) = parse_rawx(&p, self.station_id, &mut self.lock) {
                        self.rawx += 1;
                        if let Some((leap_s, valid)) = rawx_leap(&p) {
                            self.nav.leap_source().observe(&LeapObservation {
                                origin: LeapOrigin::UbxRawx,
                                validated: valid,
                                at: e.t,
                                current_s: leap_s,
                                next: None,
                            });
                        }
                        for s in &e.sats {
                            if let (Sys::Glonass, Some(k)) = (s.sat.sys, s.glo_channel) {
                                self.nav.glo_channels.insert(s.sat.prn, k);
                            }
                        }
                        self.last_epoch = Some(e.t);
                        out.epochs.push(e);
                    }
                }
                (RXM, SFRBX) => {
                    self.sfrbx += 1;
                    if let Some(e) = self.navigation(&p) {
                        out.ephemerides.push(e);
                    }
                }
                (crate::rxhealth::UBX_MON, crate::rxhealth::UBX_MON_RF) => {
                    if let Some(h) = crate::rxhealth::from_ubx_mon_rf(&p) {
                        self.health = Some(h);
                    }
                }
                _ => {}
            }
        }
        out
    }

    fn navigation(&mut self, p: &[u8]) -> Option<Ephemeris> {
        let near = self.last_epoch.or(self.time_hint)?;
        let (sys, prn, chan, words) = parse_sfrbx(p)?;
        let sat = Sat::new(sys, prn);
        if let (Sys::Glonass, Some(k)) = (sys, chan) {
            self.nav.glo_channels.insert(prn, k);
        }
        match sys {
            Sys::Gps | Sys::Qzss => self.nav.lnav(sat, lnav_bits(&words)?, near),
            Sys::Galileo => {
                let (t, w) = inav_word(&words)?;
                self.nav.inav(sat, t, w, near)
            }
            Sys::Beidou => {
                let (_, b) = bds_bits(&words)?;
                self.nav.bds_d1(sat, b, near)
            }
            Sys::Glonass => {
                let (_, s, fid) = glo_string(&words)?;
                self.nav.glo(sat, s, u16::from_be_bytes(fid) as u64, near)
            }
            _ => None,
        }
    }

    /// Dernières éphémérides connues (une par satellite), pour les rediffuser.
    pub fn ephemerides(&self) -> impl Iterator<Item = &Ephemeris> {
        self.nav.ephemerides()
    }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    #[test]
    fn position_nav_pvt() {
        let mut p = vec![0u8; 92];
        p[20] = 3;
        p[21] = 0x01;
        p[24..28].copy_from_slice(&(39_876_543i32).to_le_bytes());
        p[28..32].copy_from_slice(&(451_234_567i32).to_le_bytes());
        p[32..36].copy_from_slice(&(412_345i32).to_le_bytes());
        let (lat, lon, h) = parse_nav_pvt(&p).unwrap();
        assert!((lat - 45.1234567).abs() < 1e-9 && (lon - 3.9876543).abs() < 1e-9);
        assert!((h - 412.345).abs() < 1e-9);
        // Sans point valide, ou charge trop courte : rien.
        p[21] = 0;
        assert!(parse_nav_pvt(&p).is_none());
        p[21] = 1;
        p[20] = 2;
        assert!(parse_nav_pvt(&p).is_none());
        assert!(parse_nav_pvt(&p[..80]).is_none());
    }

    fn kepler(sys: Sys, prn: u8, toe: Epoch) -> KeplerEph {
        let (sqrt_a, source, i0) = match sys {
            Sys::Galileo => (5440.6, EphSource::GalInav, 0.97),
            Sys::Beidou => (5282.6, EphSource::BdsD1D2, 0.96),
            _ => (5153.7, EphSource::GpsLnav, 0.95),
        };
        KeplerEph {
            sat: Sat::new(sys, prn),
            source,
            iode: if sys == Sys::Beidou { 21 } else { 37 },
            iodc: match sys {
                Sys::Gps => 37 + 256,
                Sys::Beidou => 21,
                _ => 37,
            },
            toe,
            toc: toe,
            sqrt_a,
            e: 0.0123,
            i0,
            omega0: -1.234,
            omega: 0.567,
            m0: 2.345,
            delta_n: 4.5e-9,
            omega_dot: -8.1e-9,
            idot: 3.2e-10,
            cuc: 1.2e-6,
            cus: -2.3e-6,
            crc: 210.5,
            crs: -35.25,
            cic: 5.6e-8,
            cis: -7.4e-8,
            af0: 1.25e-4,
            af1: -3.4e-12,
            af2: 0.0,
            tgd: [-5.1e-9, if sys == Sys::Gps { 0.0 } else { -4.7e-9 }],
            ura_index: 3,
            health: 0,
            healthy: true,
        }
    }

    fn close(a: f64, b: f64, tol: f64) -> bool {
        (a - b).abs() <= tol
    }

    fn same(a: &KeplerEph, b: &KeplerEph) {
        assert_eq!(a.sat, b.sat);
        assert_eq!(a.iode, b.iode);
        assert!(
            close(a.toe.diff(b.toe), 0.0, 1e-6),
            "toe {:?} {:?}",
            a.toe,
            b.toe
        );
        assert!(close(a.toc.diff(b.toc), 0.0, 1e-6));
        assert!(close(a.sqrt_a, b.sqrt_a, 1e-5));
        assert!(close(a.e, b.e, 1e-9));
        for (x, y) in [
            (a.i0, b.i0),
            (a.omega0, b.omega0),
            (a.omega, b.omega),
            (a.m0, b.m0),
        ] {
            assert!(close(x, y, 1e-8), "{x} {y}");
        }
        for (x, y) in [
            (a.delta_n, b.delta_n),
            (a.omega_dot, b.omega_dot),
            (a.idot, b.idot),
        ] {
            assert!(close(x, y, 1e-12), "{x} {y}");
        }
        for (x, y) in [
            (a.cuc, b.cuc),
            (a.cus, b.cus),
            (a.cic, b.cic),
            (a.cis, b.cis),
        ] {
            assert!(close(x, y, 1e-8), "{x} {y}");
        }
        assert!(close(a.crc, b.crc, 0.07) && close(a.crs, b.crs, 0.07));
        assert!(close(a.af0, b.af0, 1e-9) && close(a.af1, b.af1, 1e-13));
        assert!(close(a.tgd[0], b.tgd[0], 0.3e-9) && close(a.tgd[1], b.tgd[1], 0.3e-9));
        assert_eq!(a.ura_index, b.ura_index);
    }

    fn feed(c: &mut Converter, frames: &[Vec<u8>]) -> Vec<Ephemeris> {
        let mut out = Vec::new();
        for f in frames {
            out.extend(c.push(f).ephemerides);
        }
        out
    }

    fn epoch_now() -> Epoch {
        Epoch::from_gps(2390, 345_600.0)
    }

    fn primed(t: Epoch) -> Converter {
        let mut c = Converter::new(42);
        let e = EpochObs {
            t,
            station_id: 42,
            sats: vec![],
        };
        c.push(&encode_rawx(&e));
        c
    }

    #[test]
    fn tramage_ubx() {
        let f = frame(RXM, RAWX, &[1, 2, 3]);
        let mut d = Deframer::default();
        let mut bruit = vec![0xD3, 0x00, 0xB5, 0x13];
        bruit.extend(&f);
        let mut faux = f.clone();
        *faux.last_mut().unwrap() ^= 1;
        bruit.extend(&faux);
        bruit.extend(&f[..5]);
        d.push(&bruit);
        assert_eq!(d.next_frame(), Some((RXM, RAWX, vec![1, 2, 3])));
        assert_eq!(d.next_frame(), None);
        d.push(&f[5..]);
        assert_eq!(d.next_frame(), Some((RXM, RAWX, vec![1, 2, 3])));
        assert_eq!(d.checksum_errors, 1);
    }

    #[test]
    fn rawx_aller_retour() {
        let t = Epoch::from_gps(2390, 345_600.0 + 0.5);
        let sig = |b, a, code: f64, phase: f64| ObsSignal {
            sig: Signal::new(b, a),
            code: Some(code),
            phase: Some(phase),
            doppler: Some(-1234.5),
            cnr: Some(44.0),
            lock_ms: Some(12_000),
            slip: false,
            half_cycle: false,
        };
        let e = EpochObs {
            t,
            station_id: 42,
            sats: vec![
                SatObs {
                    sat: Sat::new(Sys::Gps, 5),
                    glo_channel: None,
                    signals: vec![
                        sig(1, 'C', 21_234_567.123, 111_589_000.25),
                        sig(2, 'L', 21_234_569.5, 86_952_000.5),
                    ],
                },
                SatObs {
                    sat: Sat::new(Sys::Glonass, 7),
                    glo_channel: Some(-3),
                    signals: vec![sig(1, 'C', 20_100_000.0, 107_000_000.0)],
                },
                SatObs {
                    sat: Sat::new(Sys::Beidou, 23),
                    glo_channel: None,
                    signals: vec![sig(2, 'I', 22_000_000.0, 114_000_000.0)],
                },
            ],
        };
        let mut c = Converter::new(42);
        let out = c.push(&encode_rawx(&e));
        assert_eq!(out.epochs.len(), 1);
        let got = &out.epochs[0];
        assert!(got.t.diff(t).abs() < 1e-9);
        assert_eq!(got.sats.len(), 3);
        let g = got.sat(Sat::new(Sys::Glonass, 7)).unwrap();
        assert_eq!(g.glo_channel, Some(-3));
        let s = got.sat(Sat::new(Sys::Gps, 5)).unwrap();
        assert_eq!(s.signals.len(), 2);
        let l1 = s.signal(Signal::new(1, 'C')).unwrap();
        assert_eq!(l1.code, Some(21_234_567.123));
        assert_eq!(l1.phase, Some(111_589_000.25));
        assert!(!l1.slip && !l1.half_cycle);
        assert_eq!(
            got.sat(Sat::new(Sys::Beidou, 23)).unwrap().signals[0].sig,
            Signal::new(2, 'I')
        );
        // Verrouillage qui recule : saut signalé ; demi-cycle non résolu.
        let mut e2 = e.clone();
        e2.t = t.add_secs(1.0);
        e2.sats[0].signals[0].lock_ms = Some(100);
        e2.sats[0].signals[1].half_cycle = true;
        let got = c.push(&encode_rawx(&e2)).epochs.remove(0);
        let s = got.sat(Sat::new(Sys::Gps, 5)).unwrap();
        assert!(s.signals[0].slip);
        assert!(s.signals[1].half_cycle);
        // MSM7 produit.
        assert!(!crate::obs::encode_msm7(&got, 42).is_empty());
    }

    #[test]
    fn gps_lnav_deux_decodages() {
        let t = epoch_now();
        let k = kepler(Sys::Gps, 12, t.add_secs(3600.0));
        let mut c = primed(t);
        let e = Ephemeris::Kepler(k.clone());
        let frames = encode_sfrbx(&e, t);
        assert_eq!(frames.len(), 3);
        assert!(feed(&mut c, &frames).is_empty(), "un seul décodage : rien");
        let out = feed(&mut c, &frames);
        assert_eq!(out.len(), 1);
        let Ephemeris::Kepler(got) = &out[0] else {
            panic!()
        };
        same(got, &k);
        assert_eq!(got.iodc, k.iodc);
        assert!(
            feed(&mut c, &frames).is_empty() && feed(&mut c, &frames).is_empty(),
            "déjà rendue"
        );
        assert!(crate::eph::to_rtcm(got).is_some());
    }

    /// Convertisseur amorcé sur sa propre source GPS − UTC (la source globale reste intacte).
    fn primed_leap(t: Epoch) -> (Converter, Arc<LeapSource>) {
        let leap = Arc::new(LeapSource::new());
        let mut c = Converter::new(42);
        c.nav.leap = Some(leap.clone());
        c.push(&encode_rawx(&EpochObs {
            t,
            station_id: 42,
            sats: vec![],
        }));
        (c, leap)
    }

    /// RXM-RAWX : `leapS` pris seulement avec le bit de validité ; sinon l'écart est compté.
    #[test]
    fn rawx_secondes_intercalaires() {
        let t = Epoch::from_gps(2600, 1000.0);
        let raw = encode_rawx(&EpochObs {
            t,
            station_id: 42,
            sats: vec![],
        });
        let mut p = raw[6..raw.len() - 2].to_vec();
        assert_eq!(rawx_leap(&p), Some((18, true)));
        p[10] = 19;
        p[12] = 0;
        let (mut c, leap) = primed_leap(t.add_secs(-1.0));
        c.push(&frame(RXM, RAWX, &p));
        assert_eq!(leap.at_gps(t.sec + 10), 18);
        assert_eq!(leap.status().disagreements, 1);
        p[12] = 1;
        c.push(&frame(RXM, RAWX, &p));
        assert_eq!(leap.at_gps(t.sec - 1), 18);
        assert_eq!(leap.at_gps(t.sec), 19);
        assert_eq!(
            leap.status().last.map(|o| o.origin),
            Some(LeapOrigin::UbxRawx)
        );
    }

    /// GPS LNAV sous-trame 4 page 18 : saut annoncé pris après deux décodages identiques.
    #[test]
    fn gps_lnav_page_utc() {
        let t = Epoch::from_gps(2600, 1000.0);
        let mut s = [0u8; 30];
        setbitu(&mut s, 0, 8, 0x8B);
        setbitu(&mut s, 43, 3, 4);
        setbitu(&mut s, 48, 2, 1);
        setbitu(&mut s, 50, 6, 56);
        setbits(&mut s, 192, 8, 18);
        setbitu(&mut s, 200, 8, 2601 % 256);
        setbitu(&mut s, 208, 8, 7);
        setbits(&mut s, 216, 8, 19);
        let words: Vec<u32> = (0..10)
            .map(|i| (getbitu(&s, 24 * i, 24) as u32) << 6)
            .collect();
        let f = sfrbx(Sat::new(Sys::Gps, 3), 0, 0, &words);
        let (mut c, leap) = primed_leap(t);
        assert!(c.push(&f).ephemerides.is_empty());
        assert!(
            leap.status().signal_leaps.is_empty(),
            "un seul décodage : rien"
        );
        c.push(&f);
        assert_eq!(leap.status().signal_leaps, vec![(2602 * 604_800, 19)]);
        assert_eq!(leap.at_gps(2602 * 604_800 + 18), 18);
        assert_eq!(leap.at_gps(2602 * 604_800 + 19), 19);
    }

    /// Galileo I/NAV mot 6 (CRC) : pris au premier décodage, semaines GST ; CRC faux : ignoré.
    #[test]
    fn galileo_inav_mot_utc() {
        let t = Epoch::from_gps(2600, 1000.0);
        let mut w = [0u8; 16];
        setbitu(&mut w, 0, 6, 6);
        setbits(&mut w, 62, 8, 18);
        setbitu(&mut w, 86, 8, ((2601 - 1024) % 256) as u64);
        setbitu(&mut w, 94, 3, 7);
        setbits(&mut w, 97, 8, 19);
        let pages = inav_pages(&w);
        let mut bad = pages;
        bad[1] ^= 1 << 20;
        let (mut c, leap) = primed_leap(t);
        c.push(&sfrbx(Sat::new(Sys::Galileo, 11), 1, 0, &bad));
        assert!(leap.status().signal_leaps.is_empty());
        c.push(&sfrbx(Sat::new(Sys::Galileo, 11), 1, 0, &pages));
        assert_eq!(leap.status().signal_leaps, vec![(2602 * 604_800, 19)]);
        assert_eq!(
            leap.status().last.map(|o| o.origin),
            Some(LeapOrigin::GalileoInav)
        );
    }

    #[test]
    fn galileo_inav_crc() {
        let t = epoch_now();
        let k = kepler(Sys::Galileo, 9, t.add_secs(600.0));
        let mut c = primed(t);
        let frames = encode_sfrbx(&Ephemeris::Kepler(k.clone()), t);
        assert_eq!(frames.len(), 5);
        // Une page corrompue (CRC faux) : rien.
        let mut bad = frames.clone();
        let n = bad[2].len();
        bad[2][n - 12] ^= 0x10;
        let fixed = frame(RXM, SFRBX, &bad[2][6..n - 2]);
        bad[2] = fixed;
        assert!(feed(&mut c, &bad).is_empty());
        let out = feed(&mut c, &frames);
        assert_eq!(out.len(), 1, "CRC juste : rendue au premier décodage");
        let Ephemeris::Kepler(got) = &out[0] else {
            panic!()
        };
        same(got, &k);
        assert!(crate::eph::to_rtcm(got).is_some());
    }

    #[test]
    fn beidou_d1() {
        let t = epoch_now();
        // toe BDT multiple de 8 s, comme le transmet le satellite.
        let (bw, bsow) = t.to_bdt();
        let k = kepler(
            Sys::Beidou,
            23,
            Epoch::from_bdt(bw, ((bsow / 8.0).floor() + 225.0) * 8.0),
        );
        let mut c = primed(t);
        let frames = encode_sfrbx(&Ephemeris::Kepler(k.clone()), t);
        assert_eq!(frames.len(), 3);
        feed(&mut c, &frames);
        let out = feed(&mut c, &frames);
        assert_eq!(out.len(), 1);
        let Ephemeris::Kepler(got) = &out[0] else {
            panic!()
        };
        same(got, &k);
        assert!(crate::eph::to_rtcm(got).is_some());
        // GEO (D2) : non décodé.
        let geo = kepler(Sys::Beidou, 3, t);
        assert!(encode_sfrbx(&Ephemeris::Kepler(geo), t).is_empty());
    }

    #[test]
    fn glonass_chaines() {
        let t = epoch_now();
        let tod = t.to_glonass_tod();
        let tb = ((tod / 900.0).floor() + 1.0) * 900.0;
        let g = GloEph {
            sat: Sat::new(Sys::Glonass, 7),
            channel: -3,
            iode: 0,
            toe: Epoch::from_glonass_tod(tb, t),
            pos: [12_345_678.5, -9_876_543.0, 18_765_432.0],
            vel: [1234.5, 2345.25, -2234.0],
            acc: [1.9e-6, -9.3e-7, 0.0],
            taun: -2.1e-5,
            gamn: 1.8e-12,
            dtaun: 0.0,
            age_days: 1,
            healthy: true,
        };
        let mut c = primed(t);
        // Canal connu par les mesures (RAWX) ou par la trame SFRBX elle-même.
        let frames = encode_sfrbx(&Ephemeris::Glonass(g.clone()), t);
        assert_eq!(frames.len(), 4);
        feed(&mut c, &frames);
        let out = feed(&mut c, &frames);
        assert_eq!(out.len(), 1);
        let Ephemeris::Glonass(got) = &out[0] else {
            panic!()
        };
        assert_eq!(got.sat, g.sat);
        assert_eq!(got.channel, -3);
        assert!(
            got.toe.diff(g.toe).abs() < 1e-6,
            "{:?} {:?}",
            got.toe,
            g.toe
        );
        for k in 0..3 {
            assert!(close(got.pos[k], g.pos[k], 0.5) && close(got.vel[k], g.vel[k], 1e-3));
        }
        assert!(close(got.taun, g.taun, 1e-9) && close(got.gamn, g.gamn, 1e-12));
        assert!(crate::eph::to_rtcm_glonass(got).is_some());
        // Chaîne d'une autre trame au milieu : on repart de zéro.
        let mut c = primed(t);
        let mut mixed = frames.clone();
        let other = encode_sfrbx(&Ephemeris::Glonass(g.clone()), t.add_secs(30.0));
        mixed[1] = other[1].clone();
        assert!(feed(&mut c, &mixed).is_empty() && feed(&mut c, &mixed).is_empty());
    }

    /// Monde simulé (orbites et éphémérides cohérentes) comme un F9P en sortie brute : mesures et
    /// éphémérides converties identiques aux originales, MSM7 et 1019/1020/1042/1046 produits.
    #[test]
    fn sfrbx_sans_rawx_date_par_l_horloge() {
        use crate::sim::{SimConfig, SimWorld};
        let start = Epoch::from_gps(2390, 345_600.0);
        let w = SimWorld::new(SimConfig {
            start,
            duration_s: 60.0,
            interval_s: 1.0,
            systems: vec![Sys::Gps, Sys::Galileo],
            seed: 5,
            ..Default::default()
        });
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
        let frames: Vec<Vec<u8>> = current.iter().flat_map(|e| encode_sfrbx(e, t)).collect();
        // Sans RXM-RAWX ni heure : rien n'est daté, rien n'est rendu.
        let mut c = Converter::new(0);
        let none: usize = frames.iter().map(|f| c.push(f).ephemerides.len()).sum();
        assert_eq!(none, 0);
        // Avec l'horloge du système : GPS (deux passages) et Galileo.
        let mut c = Converter::new(0);
        c.time_hint = Some(t.add_secs(120.0));
        let mut got = Vec::new();
        for _ in 0..2 {
            for f in &frames {
                got.extend(c.push(f).ephemerides);
            }
        }
        let systems: std::collections::BTreeSet<_> = got.iter().map(|e| e.sat().sys).collect();
        assert_eq!(systems.len(), 2, "{systems:?}");
    }

    #[test]
    fn monde_simule_comme_un_f9p() {
        use crate::sim::{SimConfig, SimWorld};
        let start = Epoch::from_gps(2390, 345_600.0);
        let cfg = SimConfig {
            start,
            duration_s: 60.0,
            interval_s: 1.0,
            systems: vec![Sys::Gps, Sys::Galileo, Sys::Glonass, Sys::Beidou],
            signals: vec![
                (Sys::Gps, vec![Signal::new(1, 'C'), Signal::new(2, 'L')]),
                (Sys::Galileo, vec![Signal::new(1, 'C'), Signal::new(7, 'Q')]),
                (Sys::Glonass, vec![Signal::new(1, 'C'), Signal::new(2, 'C')]),
                (Sys::Beidou, vec![Signal::new(2, 'I'), Signal::new(7, 'I')]),
            ],
            seed: 3,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let mut c = Converter::new(0);
        let mut n_obs = 0;
        for k in 0..3 {
            let t = start.add_secs(k as f64);
            let e = w.next_epoch(t);
            let out = c.push(&encode_rawx(&e));
            assert_eq!(out.epochs.len(), 1);
            let got = &out.epochs[0];
            assert!(got.t.diff(e.t).abs() < 1e-6);
            for s in &e.sats {
                let g = got
                    .sat(s.sat)
                    .unwrap_or_else(|| panic!("{:?} absent", s.sat));
                assert_eq!(g.glo_channel, s.glo_channel, "{:?}", s.sat);
                for o in &s.signals {
                    let x = g
                        .signal(o.sig)
                        .unwrap_or_else(|| panic!("{:?} {}", s.sat, o.sig));
                    assert_eq!(x.code, o.code);
                    assert_eq!(x.phase, o.phase);
                    if let (Some(a), Some(b)) = (x.doppler, o.doppler) {
                        assert!((a - b).abs() < 1e-3 * b.abs().max(1.0));
                    }
                    n_obs += 1;
                }
            }
            assert!(!crate::obs::encode_msm7(got, 0).is_empty());
        }
        assert!(n_obs > 50, "{n_obs}");
        // Éphémérides : deux passages (confirmation), puis conversion RTCM.
        let t = start.add_secs(3.0);
        let mut want = 0;
        let mut got = Vec::new();
        // Comme un satellite : seule l'éphéméride en cours est diffusée.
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
        for _ in 0..2 {
            for e in &current {
                for f in encode_sfrbx(e, t) {
                    got.extend(c.push(&f).ephemerides);
                }
            }
        }
        for e in &current {
            let sat = e.sat();
            if !(sat.sys == Sys::Beidou && is_bds_geo(sat.prn)) {
                want += 1;
            }
        }
        let systems: std::collections::BTreeSet<_> = got.iter().map(|e| e.sat().sys).collect();
        assert_eq!(systems.len(), 4, "{systems:?}");
        assert!(got.len() >= want, "{} éphémérides sur {want}", got.len());
        for e in &got {
            let p = match e {
                Ephemeris::Kepler(k) => crate::eph::to_rtcm(k),
                Ephemeris::Glonass(g) => crate::eph::to_rtcm_glonass(g),
            };
            assert!(p.is_some(), "{:?}", e.sat());
            // L'éphéméride décodée de la 10xx produite est celle du monde.
            let msg = gnss_codec_frame_message(&p.unwrap());
            let back = crate::eph::from_rtcm(&msg, t).unwrap();
            let orig = w.nav.all(e.sat()).find(|o| match (o, &back) {
                (Ephemeris::Kepler(a), Ephemeris::Kepler(b)) => a.iode == b.iode,
                (Ephemeris::Glonass(a), Ephemeris::Glonass(b)) => a.toe.diff(b.toe).abs() < 1.0,
                _ => false,
            });
            assert!(orig.is_some(), "{:?} : 10xx sans original", e.sat());
            let (a, b) = (orig.unwrap().state(t).pos, back.state(t).pos);
            let d = ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)).sqrt();
            assert!(d < 1.0, "{:?} : {d} m", e.sat());
        }
    }

    fn gnss_codec_frame_message(payload: &[u8]) -> rtcm_rs::Message {
        let f = gnss_codec::frame::encode_frame(payload);
        rtcm_rs::MessageFrame::new(&f).unwrap().get_message()
    }

    #[test]
    fn invraisemblable_ecartee() {
        let t = epoch_now();
        let mut k = kepler(Sys::Gps, 12, t);
        k.sqrt_a = 3000.0; // orbite basse : impossible pour un GPS
        let mut c = primed(t);
        let frames = encode_sfrbx(&Ephemeris::Kepler(k), t);
        feed(&mut c, &frames);
        assert!(feed(&mut c, &frames).is_empty());
    }

    /// Par satellite : toe émise, toe relue (aucune si l'éphéméride a été refusée).
    pub(crate) type ToeRelues = Vec<(Sat, Epoch, Option<Epoch>)>;

    /// Monde simulé des systèmes `systems`, lancé à `t0` (s Unix UTC, comme `gnss-sim … t0=`) ;
    /// éphémérides émises 10 min plus tard, deux passages (GPS : deux décodages identiques avant
    /// de rendre une éphéméride ; BeiDou GEO, en D2, laissés de côté). Rend l'instant d'émission
    /// et, par satellite, les toe émises et relues.
    pub(crate) fn emises_et_relues(
        t0: f64,
        systems: Vec<Sys>,
        encode: fn(&Ephemeris, Epoch) -> Vec<Vec<u8>>,
        decode: &mut dyn FnMut(&[u8]) -> Vec<Ephemeris>,
    ) -> (Epoch, ToeRelues) {
        use crate::sim::{SimConfig, SimWorld};
        let start = Epoch::new(Epoch::from_unix_utc(t0).sec, 0.0);
        let w = SimWorld::new(SimConfig {
            start,
            duration_s: 86_400.0,
            interval_s: 1.0,
            systems,
            seed: 1,
            ..Default::default()
        });
        let t = start.add_secs(600.0);
        let sent: Vec<Ephemeris> = w
            .nav
            .sats()
            .into_iter()
            .filter(|s| !(s.sys == Sys::Beidou && is_bds_geo(s.prn)))
            .filter_map(|sat| w.nav.select(sat, t).cloned())
            .collect();
        let mut got: Vec<Ephemeris> = Vec::new();
        for _ in 0..2 {
            for e in &sent {
                for f in encode(e, t) {
                    got.extend(decode(&f));
                }
            }
        }
        let r = sent
            .iter()
            .map(|e| {
                let back = got.iter().find(|g| g.sat() == e.sat()).map(|g| g.toe());
                (e.sat(), e.toe(), back)
            })
            .collect();
        (t, r)
    }

    /// GPS et Galileo : toe émises et décodées par satellite (voir `emises_et_relues`).
    pub(crate) fn semaine_emise_et_decodee(
        t0: f64,
        encode: fn(&Ephemeris, Epoch) -> Vec<Vec<u8>>,
        decode: &mut dyn FnMut(&[u8]) -> Vec<Ephemeris>,
    ) -> ToeRelues {
        emises_et_relues(t0, vec![Sys::Gps, Sys::Galileo], encode, decode).1
    }

    /// BeiDou (D1) : instant d'émission et toe par satellite (voir `emises_et_relues`).
    pub(crate) fn bds_emises_et_relues(
        t0: f64,
        encode: fn(&Ephemeris, Epoch) -> Vec<Vec<u8>>,
        decode: &mut dyn FnMut(&[u8]) -> Vec<Ephemeris>,
    ) -> (Epoch, ToeRelues) {
        emises_et_relues(t0, vec![Sys::Beidou], encode, decode)
    }

    /// Vérifie que chaque satellite GPS et Galileo est décodé avec la toe émise, égale à `toe`.
    pub(crate) fn toutes_decodees(r: &[(Sat, Epoch, Option<Epoch>)], toe: (i64, f64)) {
        for sys in [Sys::Gps, Sys::Galileo] {
            assert!(
                r.iter().filter(|x| x.0.sys == sys).count() >= 4,
                "{sys:?} : {r:?}"
            );
        }
        for (sat, sent, back) in r {
            assert_eq!(sent.to_gps(), toe, "{sat:?} : toe émise");
            assert_eq!(back.map(|b| b.to_gps()), Some(toe), "{sat:?} : toe décodée");
        }
    }

    /// Dernière heure de la semaine GPS (samedi 2026-11-28, 23:00 UTC = semaine 2446,
    /// 601 218 s) : la toe des éphémérides est 0 de la semaine 2447, émise pendant la semaine
    /// 2446. La sous-trame 1 (LNAV) et le mot 5 (I/NAV) portent la semaine d'émission ; écrire
    /// celle de toe faisait lire au décodeur une toe 0 de la semaine 2448, refusée (plus de 4 j) :
    /// plus aucune éphéméride GPS ni Galileo pendant cette heure. Témoin : 22:00 UTC.
    #[test]
    fn sfrbx_derniere_heure_de_la_semaine() {
        for (t0, toe) in [
            (1_795_906_800.0, (2447, 0.0)),
            (1_795_903_200.0, (2446, 601_200.0)),
        ] {
            let mut c = primed(Epoch::new(Epoch::from_unix_utc(t0).sec, 0.0).add_secs(600.0));
            let r = semaine_emise_et_decodee(t0, encode_sfrbx, &mut |f| c.push(f).ephemerides);
            toutes_decodees(&r, toe);
        }
    }

    /// Chaque satellite BeiDou est relu avec sa toe ; `semaine_suivante` : la toe est dans la
    /// semaine BDT qui suit celle de l'émission `t`.
    pub(crate) fn bds_toutes_relues(
        t: Epoch,
        r: &[(Sat, Epoch, Option<Epoch>)],
        semaine_suivante: bool,
    ) {
        assert!(r.len() >= 4, "{r:?}");
        for (sat, sent, back) in r {
            let (w_tx, _) = t.to_bdt();
            let (w_toe, _) = sent.to_bdt();
            assert_eq!(
                w_toe == w_tx + 1,
                semaine_suivante,
                "{sat:?} : toe {sent:?}, émission {t:?}"
            );
            assert_eq!(*back, Some(*sent), "{sat:?} : toe relue");
        }
    }

    /// Dernière heure de la semaine BDT (samedi 2026-11-28, 23:00 UTC ; la semaine BDT finit
    /// 14 s après la semaine GPS) : toe de la semaine BDT suivante, émise avec la semaine en
    /// cours dans la sous-trame 1 D1, comme les vrais satellites. Le décodeur prenait la semaine
    /// telle quelle pour toe et toc (une semaine trop tôt, refusée). Témoin : 22:00 UTC.
    #[test]
    fn d1_derniere_heure_de_la_semaine_bdt() {
        for (t0, suivante) in [(1_795_906_800.0, true), (1_795_903_200.0, false)] {
            let mut c = primed(Epoch::new(Epoch::from_unix_utc(t0).sec, 0.0).add_secs(600.0));
            let (t, r) = bds_emises_et_relues(t0, encode_sfrbx, &mut |f| c.push(f).ephemerides);
            bds_toutes_relues(t, &r, suivante);
        }
    }

    /// GPS LNAV, dernière trame de la semaine, à son vrai instant : la sous-trame 1 commence à
    /// 604 770 s (les trames de 30 s sont calées sur le début de la semaine), son HOW vaut
    /// 604 776 s et la semaine est la semaine d'émission ; toe 0 de la semaine suivante. Le HOW de
    /// la sous-trame 1 ne repasse jamais à 0 : la toe est relue telle quelle.
    #[test]
    fn lnav_derniere_trame_de_la_semaine() {
        use crate::sim::{SimConfig, SimWorld};
        let week = 2446;
        let t = Epoch::from_gps(week, 604_770.0);
        let w = SimWorld::new(SimConfig {
            start: t.add_secs(-600.0),
            duration_s: 86_400.0,
            interval_s: 1.0,
            systems: vec![Sys::Gps],
            seed: 1,
            ..Default::default()
        });
        let mut c = primed(t);
        let mut n = 0;
        for sat in w.nav.sats() {
            let Some(Ephemeris::Kepler(k)) = w.nav.select(sat, t).cloned() else {
                continue;
            };
            let mut k = k;
            k.toe = Epoch::from_gps(week + 1, 0.0);
            k.toc = k.toe;
            let e = Ephemeris::Kepler(k.clone());
            let mut got = None;
            for _ in 0..2 {
                for f in encode_sfrbx(&e, t) {
                    // Semaine d'émission dans la sous-trame 1 (mot 3, 10 bits de tête), quelle
                    // que soit celle qu'écrit l'encodeur. Charge : 8 octets d'en-tête, puis les
                    // mots (24 bits utiles au-dessus de 6 bits de parité).
                    let mut p = f[6..f.len() - 2].to_vec();
                    let mot = |p: &[u8], i: usize| {
                        u32::from_le_bytes([
                            p[8 + 4 * i],
                            p[9 + 4 * i],
                            p[10 + 4 * i],
                            p[11 + 4 * i],
                        ])
                    };
                    if (mot(&p, 1) >> 8) & 0b111 == 1 {
                        let w2 = (mot(&p, 2) & !(0x3FF << 20)) | ((week as u32 % 1024) << 20);
                        p[16..20].copy_from_slice(&w2.to_le_bytes());
                    }
                    got = c.push(&frame(RXM, SFRBX, &p)).ephemerides.pop().or(got);
                }
            }
            let got = got.unwrap_or_else(|| panic!("{sat:?} : non relue"));
            assert_eq!(got.toe(), k.toe, "{sat:?}");
            n += 1;
        }
        assert!(n >= 4, "{n}");
    }
}

#[cfg(test)]
mod capture {
    #[test]
    #[ignore]
    fn fichier_ubx() {
        let Ok(p) = std::env::var("UBX_FILE") else {
            return;
        };
        let data = std::fs::read(p).unwrap();
        let mut c = super::Converter::new(0);
        let mut n = std::collections::BTreeMap::new();
        let mut gal = 0;
        for chunk in data.chunks(4096) {
            let out = c.push(chunk);
            for e in out.ephemerides {
                *n.entry(format!("{:?}", e.sat().sys)).or_insert(0) += 1;
            }
        }
        let mut d = super::Deframer::default();
        d.push(&data);
        while let Some((cl, id, p)) = d.next_frame() {
            if (cl, id) == (super::RXM, super::SFRBX) && p[0] == 2 {
                let (_, _, _, w) = super::parse_sfrbx(&p).unwrap();
                if super::inav_word(&w).is_some() {
                    gal += 1;
                }
            }
        }
        eprintln!(
            "éphémérides {n:?} ; pages Galileo valides {gal} ; rawx {} sfrbx {}",
            c.rawx, c.sfrbx
        );
        // Mesures : signaux bruts u-blox (gnssId, sigId) reconnus ou non, valeurs extrêmes, MSM7
        // relu.
        let mut d = super::Deframer::default();
        d.push(&data);
        let mut raw = std::collections::BTreeMap::new();
        let mut lock = std::collections::HashMap::new();
        let mut first = true;
        while let Some((cl, id, p)) = d.next_frame() {
            if (cl, id) != (super::RXM, super::RAWX) {
                continue;
            }
            for k in 0..p[11] as usize {
                let m = &p[16 + 32 * k..48 + 32 * k];
                let known = super::sys_of(m[20])
                    .and_then(|s| super::signal_of(s, m[22]))
                    .map(|x| x.to_string())
                    .unwrap_or_else(|| "?".into());
                *raw.entry((m[20], m[22], known)).or_insert(0) += 1;
            }
            let e = super::parse_rawx(&p, 0, &mut lock).unwrap();
            if !first {
                continue;
            }
            first = false;
            let (w, tow) = e.t.to_gps();
            let codes: Vec<f64> = e
                .sats
                .iter()
                .flat_map(|s| s.signals.iter().filter_map(|o| o.code))
                .collect();
            let cnr: Vec<f64> = e
                .sats
                .iter()
                .flat_map(|s| s.signals.iter().filter_map(|o| o.cnr))
                .collect();
            let mn = |v: &[f64]| v.iter().cloned().fold(f64::MAX, f64::min);
            let mx = |v: &[f64]| v.iter().cloned().fold(f64::MIN, f64::max);
            eprintln!(
                "première époque : semaine {w} tow {tow:.3}, {} satellites, {} signaux, code {:.0}…{:.0} m, C/N0 {:.0}…{:.0}",
                e.sats.len(),
                codes.len(),
                mn(&codes),
                mx(&codes),
                mn(&cnr),
                mx(&cnr)
            );
            let msm = crate::obs::encode_msm7(&e, 0);
            let mut asm = crate::obs::EpochAssembler::new();
            let mut back = None;
            for pl in &msm {
                let f = gnss_codec::frame::encode_frame(pl);
                let msg = rtcm_rs::MessageFrame::new(&f).unwrap().get_message();
                let b = crate::obs::msm_from_rtcm(&msg, e.t, &Default::default()).unwrap();
                if let Some(x) = asm.push(b) {
                    back = Some(x);
                }
            }
            let back = back.or_else(|| asm.flush()).unwrap();
            let mut worst = 0.0f64;
            for s in &e.sats {
                for o in &s.signals {
                    let b = back
                        .sat(s.sat)
                        .and_then(|x| x.signal(o.sig))
                        .and_then(|x| x.code);
                    if let (Some(a), Some(b)) = (o.code, b) {
                        worst = worst.max((a - b).abs());
                    }
                }
            }
            eprintln!(
                "MSM7 : {} messages, relus : {} satellites, écart de code max {worst:.4} m",
                msm.len(),
                back.sats.len()
            );
        }
        eprintln!("signaux bruts (gnssId, sigId, RINEX) : {raw:?}");
        spp_check(&data);
    }

    /// Position autonome (code L1/B1, une horloge par constellation, sans atmosphère) avec les
    /// éphémérides décodées : résidus de quelques mètres si elles sont justes.
    fn spp_check(data: &[u8]) {
        use crate::eph::Ephemeris;
        let mut c = super::Converter::new(0);
        let mut ephs: std::collections::HashMap<crate::sat::Sat, Ephemeris> = Default::default();
        let mut last = None;
        for chunk in data.chunks(4096) {
            let out = c.push(chunk);
            for e in out.ephemerides {
                ephs.insert(e.sat(), e);
            }
            if let Some(e) = out.epochs.into_iter().last() {
                last = Some(e);
            }
        }
        let Some(e) = last else { return };
        super::spp_report(&e, &ephs);
    }
}

/// Position autonome (code L1/B1, une horloge par constellation, sans atmosphère) avec des
/// éphémérides décodées : résidus de quelques mètres si elles sont justes. Diagnostic d'essai ;
/// la position n'est affichée qu'au degré près.
#[cfg(test)]
pub(crate) fn spp_report(e: &EpochObs, ephs: &HashMap<Sat, Ephemeris>) {
    use crate::sat::C;
    let systems = [Sys::Gps, Sys::Galileo, Sys::Glonass, Sys::Beidou];
    let primary = |sys| match sys {
        Sys::Beidou => Signal::new(2, 'I'),
        _ => Signal::new(1, 'C'),
    };
    let obs: Vec<_> = e
        .sats
        .iter()
        .filter(|s| systems.contains(&s.sat.sys))
        .filter_map(|s| {
            let p = s.signal(primary(s.sat.sys))?.code?;
            Some((s.sat, p, ephs.get(&s.sat)?))
        })
        .collect();
    let n = 3 + systems.len();
    let mut x = vec![0.0f64; n];
    let mut res: Vec<(Sys, f64)> = Vec::new();
    for _ in 0..12 {
        let mut ata = vec![vec![0.0f64; n]; n];
        let mut atb = vec![0.0f64; n];
        res.clear();
        for (sat, p, eph) in &obs {
            let k = systems.iter().position(|s| *s == sat.sys).unwrap();
            let tau = p / C;
            let st = eph.state(e.t.add_secs(-tau));
            let w = crate::eph::OMEGA_E_GPS * tau;
            let xs = [
                st.pos[0] * w.cos() + st.pos[1] * w.sin(),
                -st.pos[0] * w.sin() + st.pos[1] * w.cos(),
                st.pos[2],
            ];
            let d = [xs[0] - x[0], xs[1] - x[1], xs[2] - x[2]];
            let rho = (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt();
            let pred = rho + x[3 + k] - C * st.clk;
            let r = p - pred;
            res.push((sat.sys, r));
            let mut h = vec![0.0f64; n];
            for i in 0..3 {
                h[i] = -d[i] / rho;
            }
            h[3 + k] = 1.0;
            for i in 0..n {
                atb[i] += h[i] * r;
                for j in 0..n {
                    ata[i][j] += h[i] * h[j];
                }
            }
        }
        // Constellation absente : horloge figée.
        for (i, row) in ata.iter_mut().enumerate() {
            if row[i] == 0.0 {
                row[i] = 1.0;
            }
        }
        // Élimination de Gauss.
        let mut a = ata;
        let mut b = atb;
        for col in 0..n {
            let piv = (col..n)
                .max_by(|&i, &j| a[i][col].abs().total_cmp(&a[j][col].abs()))
                .unwrap();
            a.swap(col, piv);
            b.swap(col, piv);
            for row in col + 1..n {
                let f = a[row][col] / a[col][col];
                for k in col..n {
                    a[row][k] -= f * a[col][k];
                }
                b[row] -= f * b[col];
            }
        }
        let mut dx = vec![0.0f64; n];
        for row in (0..n).rev() {
            let mut v = b[row];
            for k in row + 1..n {
                v -= a[row][k] * dx[k];
            }
            dx[row] = v / a[row][row];
        }
        for i in 0..n {
            x[i] += dx[i];
        }
    }
    let r = (x[0] * x[0] + x[1] * x[1] + x[2] * x[2]).sqrt();
    let lat = x[2].atan2((x[0] * x[0] + x[1] * x[1]).sqrt()).to_degrees();
    let lon = x[1].atan2(x[0]).to_degrees();
    for sys in systems {
        let v: Vec<f64> = res
            .iter()
            .filter(|(s, _)| *s == sys)
            .map(|(_, r)| *r)
            .collect();
        if v.is_empty() {
            continue;
        }
        let rms = (v.iter().map(|r| r * r).sum::<f64>() / v.len() as f64).sqrt();
        let max = v.iter().fold(0.0f64, |m, r| m.max(r.abs()));
        eprintln!(
            "position autonome : {sys:?} {} satellites, résidus RMS {rms:.1} m, max {max:.1} m",
            v.len()
        );
    }
    eprintln!(
        "position autonome : {} satellites, rayon {:.0} km, latitude {:.0}°, longitude {:.0}°",
        obs.len(),
        r / 1e3,
        lat,
        lon
    );
}

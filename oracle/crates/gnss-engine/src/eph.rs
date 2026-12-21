//! Éphémérides radiodiffusées : décodage depuis les messages RTCM (1019 GPS, 1020 GLONASS,
//! 1042 BeiDou, 1044 QZSS, 1045/1046 Galileo F/NAV–I/NAV, lus par rtcm-rs), position, vitesse
//! et horloge satellite.
//!
//! Orbites képlériennes : algorithme de l'IS-GPS-200 (tableau 20-IV), repris tel quel par les ICD
//! Galileo, BeiDou et QZSS avec leurs constantes propres ; BeiDou GEO : rotation de −5° autour de X
//! puis de ωe·tk autour de Z (BDS-SIS-ICD). GLONASS : intégration numérique (Runge-Kutta 4, pas
//! de 60 s) des équations du mouvement en repère tournant PZ-90 avec J2 et les accélérations
//! luni-solaires radiodiffusées (ICD GLONASS, annexe). La vitesse des orbites képlériennes est
//! obtenue par différence centrée (±1 ms), précise à ~1e-6 m/s.
//!
//! Signes et conventions vérifiés par les tests : invariants d'orbite (vis-viva, moment cinétique,
//! inclinaison, nœud), comparaison à un intégrateur à deux corps indépendant en repère inertiel,
//! dérive nodale séculaire due à J2 pour GLONASS.

use crate::sat::{Sat, Sys, C};
use crate::time::{fold_week, Epoch, WEEK_S};
use serde::{Deserialize, Serialize};
use std::collections::HashMap;

/// Vitesse angulaire de rotation terrestre (rad/s) : WGS84 / GTRF (GPS, Galileo, QZSS).
pub const OMEGA_E_GPS: f64 = 7.292_115_146_7e-5;
/// BeiDou (CGCS2000) et GLONASS (PZ-90.11).
pub const OMEGA_E_BDS: f64 = 7.292_115e-5;
pub const MU_GPS: f64 = 3.986_005e14;
pub const MU_GAL: f64 = 3.986_004_418e14;
pub const MU_BDS: f64 = 3.986_004_418e14;
pub const MU_GLO: f64 = 398_600.441_8e9;
pub const RE_GLO: f64 = 6_378_136.0;
pub const J2_GLO: f64 = 1.082_625_7e-3;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum EphSource {
    GpsLnav,
    GalInav,
    GalFnav,
    BdsD1D2,
    QzssLnav,
    Glonass,
}

/// Éphéméride képlérienne (GPS, Galileo, BeiDou, QZSS).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct KeplerEph {
    pub sat: Sat,
    pub source: EphSource,
    /// IODE GPS/QZSS (8 bits), IODnav Galileo (10 bits), AODE BeiDou (5 bits).
    pub iode: u32,
    pub iodc: u32,
    /// Temps de référence de l'éphéméride et de l'horloge, en temps GPS.
    pub toe: Epoch,
    pub toc: Epoch,
    pub sqrt_a: f64,
    pub e: f64,
    /// Radians.
    pub i0: f64,
    pub omega0: f64,
    pub omega: f64,
    pub m0: f64,
    /// Radians/s.
    pub delta_n: f64,
    pub omega_dot: f64,
    pub idot: f64,
    pub cuc: f64,
    pub cus: f64,
    pub crc: f64,
    pub crs: f64,
    pub cic: f64,
    pub cis: f64,
    pub af0: f64,
    pub af1: f64,
    pub af2: f64,
    /// GPS/QZSS : [TGD, 0] ; Galileo : [BGD E1/E5a, BGD E1/E5b] ; BeiDou : [TGD1, TGD2] (s).
    pub tgd: [f64; 2],
    /// Indice URA (GPS/BDS/QZSS) ou SISA (Galileo).
    pub ura_index: u8,
    pub health: u32,
    pub healthy: bool,
}

/// Éphéméride GLONASS (vecteur d'état à tb, repère PZ-90).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct GloEph {
    pub sat: Sat,
    /// Numéro de canal de fréquence k (−7…+6).
    pub channel: i8,
    /// Identifiant d'éphéméride utilisé par les SSR : tb en unités de 15 min, sur 7 bits.
    pub iode: u32,
    /// tb en temps GPS.
    pub toe: Epoch,
    /// Position (m), vitesse (m/s), accélération luni-solaire (m/s²) à tb.
    pub pos: [f64; 3],
    pub vel: [f64; 3],
    pub acc: [f64; 3],
    /// −τn : biais d'horloge (s) ; γn : dérive relative ; Δτn : décalage L2−L1 (s).
    pub taun: f64,
    pub gamn: f64,
    pub dtaun: f64,
    pub age_days: u32,
    pub healthy: bool,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub enum Ephemeris {
    Kepler(KeplerEph),
    Glonass(GloEph),
}

/// Position, vitesse et horloge d'un satellite à un instant d'émission.
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct SatState {
    /// ECEF (m) et (m/s), au temps d'émission, dans le repère de l'époque d'émission.
    pub pos: [f64; 3],
    pub vel: [f64; 3],
    /// Biais d'horloge (s), relativité périodique comprise, et dérive (s/s).
    pub clk: f64,
    pub clk_drift: f64,
    /// Variance de la position (m²) d'après l'URA/SISA.
    pub var: f64,
    pub iode: u32,
}

impl Ephemeris {
    pub fn sat(&self) -> Sat {
        match self {
            Ephemeris::Kepler(e) => e.sat,
            Ephemeris::Glonass(e) => e.sat,
        }
    }
    pub fn toe(&self) -> Epoch {
        match self {
            Ephemeris::Kepler(e) => e.toe,
            Ephemeris::Glonass(e) => e.toe,
        }
    }
    pub fn iode(&self) -> u32 {
        match self {
            Ephemeris::Kepler(e) => e.iode,
            Ephemeris::Glonass(e) => e.iode,
        }
    }
    pub fn healthy(&self) -> bool {
        match self {
            Ephemeris::Kepler(e) => e.healthy,
            Ephemeris::Glonass(e) => e.healthy,
        }
    }
    pub fn source(&self) -> EphSource {
        match self {
            Ephemeris::Kepler(e) => e.source,
            Ephemeris::Glonass(_) => EphSource::Glonass,
        }
    }

    /// Validité nominale (s) autour de toe.
    pub fn max_age(&self) -> f64 {
        match self {
            Ephemeris::Kepler(e) => match e.sat.sys {
                Sys::Beidou => 21_600.0,
                _ => 7_200.0,
            },
            Ephemeris::Glonass(_) => 1_800.0,
        }
    }

    /// État du satellite à l'instant d'émission `t` (temps GPS).
    pub fn state(&self, t: Epoch) -> SatState {
        match self {
            Ephemeris::Kepler(e) => e.state(t),
            Ephemeris::Glonass(e) => e.state(t),
        }
    }

    /// Biais d'horloge (s) sans relativité, par le polynôme radiodiffusé.
    pub fn clock(&self, t: Epoch) -> f64 {
        match self {
            Ephemeris::Kepler(e) => e.clock(t),
            Ephemeris::Glonass(e) => e.clock(t),
        }
    }
}

/// Variance (m²) d'après l'indice URA GPS/BDS/QZSS (IS-GPS-200, 20.3.3.3.1.3).
pub fn ura_variance(index: u8) -> f64 {
    const URA: [f64; 15] = [
        2.4, 3.4, 4.85, 6.85, 9.65, 13.65, 24.0, 48.0, 96.0, 192.0, 384.0, 768.0, 1536.0, 3072.0,
        6144.0,
    ];
    let u = URA.get(index as usize).copied().unwrap_or(8192.0);
    u * u
}

/// Variance (m²) d'après l'indice SISA Galileo (OS-SIS-ICD, 5.1.12).
pub fn sisa_variance(index: u8) -> f64 {
    let i = index as f64;
    let s = match index {
        0..=49 => i * 0.01,
        50..=74 => 0.5 + (i - 50.0) * 0.02,
        75..=99 => 1.0 + (i - 75.0) * 0.04,
        100..=125 => 2.0 + (i - 100.0) * 0.16,
        _ => 100.0, // pas de prévision d'exactitude
    };
    s * s
}

fn mu_omega(sys: Sys) -> (f64, f64) {
    match sys {
        Sys::Galileo => (MU_GAL, OMEGA_E_GPS),
        Sys::Beidou => (MU_BDS, OMEGA_E_BDS),
        _ => (MU_GPS, OMEGA_E_GPS),
    }
}

/// Résout l'équation de Kepler M = E − e sin E (Newton).
pub fn kepler_e(m: f64, e: f64) -> f64 {
    let mut ek = if e < 0.8 { m } else { std::f64::consts::PI };
    for _ in 0..30 {
        let f = ek - e * ek.sin() - m;
        let d = f / (1.0 - e * ek.cos());
        ek -= d;
        if d.abs() < 1e-14 {
            break;
        }
    }
    ek
}

impl KeplerEph {
    fn is_bds_geo(&self) -> bool {
        self.sat.sys == Sys::Beidou && (self.sat.prn <= 5 || (59..=63).contains(&self.sat.prn))
    }

    /// Position ECEF (m) à l'instant `t` et anomalie excentrique.
    pub fn position(&self, t: Epoch) -> ([f64; 3], f64) {
        let (mu, omega_e) = mu_omega(self.sat.sys);
        let a = self.sqrt_a * self.sqrt_a;
        let tk = fold_week(t.diff(self.toe));
        let n = (mu / (a * a * a)).sqrt() + self.delta_n;
        let mk = self.m0 + n * tk;
        let ek = kepler_e(mk, self.e);
        let (sin_e, cos_e) = ek.sin_cos();
        let nu = ((1.0 - self.e * self.e).sqrt() * sin_e).atan2(cos_e - self.e);
        let phi = nu + self.omega;
        let (sin_2p, cos_2p) = (2.0 * phi).sin_cos();
        let du = self.cus * sin_2p + self.cuc * cos_2p;
        let dr = self.crs * sin_2p + self.crc * cos_2p;
        let di = self.cis * sin_2p + self.cic * cos_2p;
        let u = phi + du;
        let r = a * (1.0 - self.e * cos_e) + dr;
        let i = self.i0 + di + self.idot * tk;
        let (sin_u, cos_u) = u.sin_cos();
        let (xp, yp) = (r * cos_u, r * sin_u);
        let (sin_i, cos_i) = i.sin_cos();
        let (toe_week, toe_s) = self.toe.to_gps();
        let _ = toe_week;
        if self.is_bds_geo() {
            // ICD BeiDou : nœud sans le terme −ωe·tk, puis rotation du repère GEO.
            let omega_k = self.omega0 + self.omega_dot * tk - omega_e * self.toe_sow();
            let (sin_o, cos_o) = omega_k.sin_cos();
            let xg = xp * cos_o - yp * cos_i * sin_o;
            let yg = xp * sin_o + yp * cos_i * cos_o;
            let zg = yp * sin_i;
            let (sin_w, cos_w) = (omega_e * tk).sin_cos();
            let (sin5, cos5) = (-5.0f64).to_radians().sin_cos();
            let x = xg * cos_w + yg * sin_w * cos5 + zg * sin_w * sin5;
            let y = -xg * sin_w + yg * cos_w * cos5 + zg * cos_w * sin5;
            let z = -yg * sin5 + zg * cos5;
            ([x, y, z], ek)
        } else {
            let _ = toe_s;
            let omega_k = self.omega0 + (self.omega_dot - omega_e) * tk - omega_e * self.toe_sow();
            let (sin_o, cos_o) = omega_k.sin_cos();
            let x = xp * cos_o - yp * cos_i * sin_o;
            let y = xp * sin_o + yp * cos_i * cos_o;
            let z = yp * sin_i;
            ([x, y, z], ek)
        }
    }

    /// toe en secondes dans la semaine du système (BDT pour BeiDou), tel qu'attendu par la
    /// formule du nœud (Ωk utilise −ωe·toe dans l'échelle de temps du système).
    fn toe_sow(&self) -> f64 {
        match self.sat.sys {
            Sys::Beidou => self.toe.to_bdt().1,
            Sys::Galileo => {
                let (w, s) = self.toe.to_gps();
                let _ = w;
                s
            }
            _ => self.toe.to_gps().1,
        }
    }

    /// Biais d'horloge polynomial (s), sans relativité.
    pub fn clock(&self, t: Epoch) -> f64 {
        let dt = fold_week(t.diff(self.toc));
        self.af0 + self.af1 * dt + self.af2 * dt * dt
    }

    pub fn state(&self, t: Epoch) -> SatState {
        // Dérivée à cinq points, pas de 50 ms : troncature négligeable, arrondi ≈ 2e-7 m/s.
        const H: f64 = 0.05;
        let (pos, _) = self.position(t);
        let (m2, _) = self.position(t.add_secs(-2.0 * H));
        let (m1, _) = self.position(t.add_secs(-H));
        let (p1, _) = self.position(t.add_secs(H));
        let (p2, _) = self.position(t.add_secs(2.0 * H));
        let mut vel = [0.0; 3];
        for k in 0..3 {
            vel[k] = (m2[k] - 8.0 * m1[k] + 8.0 * p1[k] - p2[k]) / (12.0 * H);
        }
        let rel = -2.0 * (pos[0] * vel[0] + pos[1] * vel[1] + pos[2] * vel[2]) / (C * C);
        let dt = fold_week(t.diff(self.toc));
        let var = match self.sat.sys {
            Sys::Galileo => sisa_variance(self.ura_index),
            _ => ura_variance(self.ura_index),
        };
        SatState {
            pos,
            vel,
            clk: self.clock(t) + rel,
            clk_drift: self.af1 + 2.0 * self.af2 * dt,
            var,
            iode: self.iode,
        }
    }
}

/// Second membre des équations du mouvement GLONASS en repère tournant (ICD GLONASS, A.3.1.2).
fn glo_deriv(x: &[f64; 6], acc: &[f64; 3]) -> [f64; 6] {
    let r2 = x[0] * x[0] + x[1] * x[1] + x[2] * x[2];
    let r = r2.sqrt();
    let r3 = r2 * r;
    // 3/2 · J2 · μ · ae² / r⁵
    let a = 1.5 * J2_GLO * MU_GLO * RE_GLO * RE_GLO / (r2 * r3);
    let b = 5.0 * x[2] * x[2] / r2;
    let c = -MU_GLO / r3 - a * (1.0 - b);
    let w = OMEGA_E_BDS;
    [
        x[3],
        x[4],
        x[5],
        (c + w * w) * x[0] + 2.0 * w * x[4] + acc[0],
        (c + w * w) * x[1] - 2.0 * w * x[3] + acc[1],
        (c - 2.0 * a) * x[2] + acc[2],
    ]
}

fn rk4(x: &mut [f64; 6], acc: &[f64; 3], h: f64) {
    let k1 = glo_deriv(x, acc);
    let mut x2 = *x;
    for i in 0..6 {
        x2[i] = x[i] + k1[i] * h / 2.0;
    }
    let k2 = glo_deriv(&x2, acc);
    for i in 0..6 {
        x2[i] = x[i] + k2[i] * h / 2.0;
    }
    let k3 = glo_deriv(&x2, acc);
    for i in 0..6 {
        x2[i] = x[i] + k3[i] * h;
    }
    let k4 = glo_deriv(&x2, acc);
    for i in 0..6 {
        x[i] += (k1[i] + 2.0 * k2[i] + 2.0 * k3[i] + k4[i]) * h / 6.0;
    }
}

impl GloEph {
    /// Pas d'intégration (s).
    pub const STEP: f64 = 60.0;

    /// Intègre le vecteur d'état de tb à t.
    pub fn integrate(&self, t: Epoch) -> [f64; 6] {
        let mut x = [
            self.pos[0],
            self.pos[1],
            self.pos[2],
            self.vel[0],
            self.vel[1],
            self.vel[2],
        ];
        let mut dt = t.diff(self.toe);
        let step = Self::STEP.copysign(dt);
        while dt.abs() > 1e-9 {
            let h = if dt.abs() > Self::STEP { step } else { dt };
            rk4(&mut x, &self.acc, h);
            dt -= h;
        }
        x
    }

    /// Biais d'horloge (s) : −τn + γn (t − tb).
    pub fn clock(&self, t: Epoch) -> f64 {
        let dt = t.diff(self.toe);
        -self.taun + self.gamn * dt
    }

    pub fn state(&self, t: Epoch) -> SatState {
        let x = self.integrate(t);
        SatState {
            pos: [x[0], x[1], x[2]],
            vel: [x[3], x[4], x[5]],
            clk: self.clock(t),
            clk_drift: self.gamn,
            var: 5.0 * 5.0,
            iode: self.iode,
        }
    }
}

/// Semaine GPS complète à partir d'une semaine tronquée (modulo 2^bits), la plus proche de `near`.
pub fn resolve_week(raw: i64, bits: u32, near: Epoch) -> i64 {
    let m = 1i64 << bits;
    let near_week = near.to_gps().0;
    let mut w = near_week - (near_week - raw).rem_euclid(m);
    if near_week - w > m / 2 {
        w += m;
    }
    w
}

/// Époque (semaine, secondes) ramenée à moins d'une demi-semaine de `near`.
pub(crate) fn near_week(week: i64, sow: f64, near: Epoch) -> Epoch {
    let e = Epoch::from_gps(week, sow);
    let d = e.diff(near);
    if d > WEEK_S as f64 / 2.0 {
        Epoch::from_gps(week - 1, sow)
    } else if d < -(WEEK_S as f64) / 2.0 {
        Epoch::from_gps(week + 1, sow)
    } else {
        e
    }
}

/// [`near_week`] en temps BeiDou : époque (semaine BDT, secondes) ramenée à moins d'une
/// demi-semaine de `near`. La semaine d'un message D1 ou 1042 peut être celle de l'émission alors
/// que toe ou toc tombe dans la semaine suivante (ou l'inverse).
pub(crate) fn near_week_bdt(week: i64, sow: f64, near: Epoch) -> Epoch {
    let e = Epoch::from_bdt(week, sow);
    let d = e.diff(near);
    if d > WEEK_S as f64 / 2.0 {
        Epoch::from_bdt(week - 1, sow)
    } else if d < -(WEEK_S as f64) / 2.0 {
        Epoch::from_bdt(week + 1, sow)
    } else {
        e
    }
}

const SC: f64 = std::f64::consts::PI; // semi-cercle → radian

/// Décode une éphéméride depuis un message rtcm-rs. `now` sert à lever les ambiguïtés de semaine
/// et de jour (GLONASS) : l'instant de réception convient.
pub fn from_rtcm(msg: &rtcm_rs::Message, now: Epoch) -> Option<Ephemeris> {
    use rtcm_rs::Message as M;
    Some(match msg {
        M::Msg1019(m) => {
            let week = resolve_week(m.gps_week_number as i64, 10, now);
            let sat = Sat::new(Sys::Gps, m.gps_satellite_id);
            Ephemeris::Kepler(KeplerEph {
                sat,
                source: EphSource::GpsLnav,
                iode: m.iode as u32,
                iodc: m.iodc as u32,
                toe: near_week(week, m.toe_s as f64, now),
                toc: near_week(week, m.toc_s as f64, now),
                sqrt_a: m.sqrt_a_sqrt_m,
                e: m.eccentricity,
                i0: m.i0_sc * SC,
                omega0: m.omega0_sc * SC,
                omega: m.omega_sc * SC,
                m0: m.m0_sc * SC,
                delta_n: m.delta_n_sc_s as f64 * SC,
                omega_dot: m.omegadot_sc_s * SC,
                idot: m.idot_sc_s * SC,
                cuc: m.cuc_rad as f64,
                cus: m.cus_rad as f64,
                crc: m.crc_m as f64,
                crs: m.crs_m as f64,
                cic: m.cic_rad as f64,
                cis: m.cis_rad as f64,
                af0: m.af0_s,
                af1: m.af1_s_s as f64,
                af2: m.af2_s_s2 as f64,
                tgd: [m.tgd_s as f64, 0.0],
                ura_index: m.ura_index,
                health: m.sv_health_ind as u32,
                healthy: m.sv_health_ind == 0,
            })
        }
        M::Msg1044(m) => {
            let week = resolve_week(m.qzss_week_number as i64, 10, now);
            let sat = Sat::new(Sys::Qzss, m.qzss_satellite_id);
            Ephemeris::Kepler(KeplerEph {
                sat,
                source: EphSource::QzssLnav,
                iode: m.iode as u32,
                iodc: m.iodc as u32,
                toe: near_week(week, m.toe_s as f64, now),
                toc: near_week(week, m.toc_s as f64, now),
                sqrt_a: m.sqrt_a_sqrt_m,
                e: m.eccentricity,
                i0: m.i0_sc * SC,
                omega0: m.omega0_sc * SC,
                omega: m.omega_sc * SC,
                m0: m.m0_sc * SC,
                delta_n: m.delta_n_sc_s as f64 * SC,
                omega_dot: m.omegadot_sc_s * SC,
                idot: m.idot_sc_s * SC,
                cuc: m.cuc_rad as f64,
                cus: m.cus_rad as f64,
                crc: m.crc_m as f64,
                crs: m.crs_m as f64,
                cic: m.cic_rad as f64,
                cis: m.cis_rad as f64,
                af0: m.af0_s,
                af1: m.af1_s_s as f64,
                af2: m.af2_s_s2 as f64,
                tgd: [m.tgd_s as f64, 0.0],
                ura_index: m.ura_index,
                health: m.sv_health_ind as u32,
                healthy: m.sv_health_ind == 0,
            })
        }
        M::Msg1046(m) => {
            let week = m.gal_week_number as i64 + crate::time::GST_WEEK0_GPS;
            let sat = Sat::new(Sys::Galileo, m.gal_satellite_id);
            // E5b HS (2 bits) · E5b DVS · E1-B HS (2 bits) · E1-B DVS, sans chevauchement.
            let health = (m.e5b_sig_health_ind as u32) << 4
                | (m.e5b_data_validity_flag as u32) << 3
                | (m.e1_b_sig_health_ind as u32) << 1
                | m.e1_b_data_validity_flag as u32;
            Ephemeris::Kepler(KeplerEph {
                sat,
                source: EphSource::GalInav,
                iode: m.iodnav as u32,
                iodc: m.iodnav as u32,
                toe: near_week(week, m.toe_s as f64, now),
                toc: near_week(week, m.toc_s as f64, now),
                sqrt_a: m.sqrt_a_sqrt_m,
                e: m.eccentricity,
                i0: m.i0_sc * SC,
                omega0: m.omega0_sc * SC,
                omega: m.omega_sc * SC,
                m0: m.m0_sc * SC,
                delta_n: m.delta_n_sc_s as f64 * SC,
                omega_dot: m.omegadot_sc_s * SC,
                idot: m.idot_sc_s as f64 * SC,
                cuc: m.cuc_rad as f64,
                cus: m.cus_rad as f64,
                crc: m.crc_m as f64,
                crs: m.crs_m as f64,
                cic: m.cic_rad as f64,
                cis: m.cis_rad as f64,
                af0: m.af0_s,
                af1: m.af1_s_s,
                af2: m.af2_s_s2 as f64,
                tgd: [m.bgd_e1_e5a_s as f64, m.bgd_e1_e5b_s as f64],
                ura_index: m.sisa_e1_e5b_index,
                health,
                healthy: health == 0,
            })
        }
        M::Msg1045(m) => {
            let week = m.gal_week_number as i64 + crate::time::GST_WEEK0_GPS;
            let sat = Sat::new(Sys::Galileo, m.gal_satellite_id);
            let health = (m.e5a_sig_health_ind as u32) << 1 | m.e5a_data_validity_flag as u32;
            Ephemeris::Kepler(KeplerEph {
                sat,
                source: EphSource::GalFnav,
                iode: m.iodnav as u32,
                iodc: m.iodnav as u32,
                toe: near_week(week, m.toe_s as f64, now),
                toc: near_week(week, m.toc_s as f64, now),
                sqrt_a: m.sqrt_a_sqrt_m,
                e: m.eccentricity,
                i0: m.i0_sc * SC,
                omega0: m.omega0_sc * SC,
                omega: m.omega_sc * SC,
                m0: m.m0_sc * SC,
                delta_n: m.delta_n_sc_s as f64 * SC,
                omega_dot: m.omegadot_sc_s * SC,
                idot: m.idot_sc_s as f64 * SC,
                cuc: m.cuc_rad as f64,
                cus: m.cus_rad as f64,
                crc: m.crc_m as f64,
                crs: m.crs_m as f64,
                cic: m.cic_rad as f64,
                cis: m.cis_rad as f64,
                af0: m.af0_s,
                af1: m.af1_s_s,
                af2: m.af2_s_s2 as f64,
                tgd: [m.bgd_e1_e5a_s as f64, 0.0],
                ura_index: m.sisa_e1_e5a_index,
                health,
                healthy: health == 0,
            })
        }
        M::Msg1042(m) => {
            let sat = Sat::new(Sys::Beidou, m.bds_satellite_id);
            // Semaine BDT sur 13 bits (pas de rebouclage avant 2163) ; toe/toc en BDT, ramenées
            // près de `now` (semaine d'émission ou de toe selon l'émetteur).
            let toe = near_week_bdt(m.bds_week_number as i64, m.toe_s as f64, now);
            let toc = near_week_bdt(m.bds_week_number as i64, m.toc_s as f64, now);
            Ephemeris::Kepler(KeplerEph {
                sat,
                source: EphSource::BdsD1D2,
                iode: m.aode as u32,
                iodc: m.aodc as u32,
                toe,
                toc,
                sqrt_a: m.sqrt_a_sqrt_m,
                e: m.eccentricity,
                i0: m.i0_sc * SC,
                omega0: m.omega0_sc * SC,
                omega: m.omega_sc * SC,
                m0: m.m0_sc * SC,
                delta_n: m.delta_n_sc_s as f64 * SC,
                omega_dot: m.omegadot_sc_s * SC,
                idot: m.idot_sc_s * SC,
                cuc: m.cuc_rad as f64,
                cus: m.cus_rad as f64,
                crc: m.crc_m as f64,
                crs: m.crs_m as f64,
                cic: m.cic_rad as f64,
                cis: m.cis_rad as f64,
                af0: m.a0_s,
                af1: m.a1_s_s,
                af2: m.a2_s_s2 as f64,
                tgd: [m.tgd1_s as f64, m.tgd2_s as f64],
                ura_index: m.ura_index,
                health: m.sv_health_flag as u32,
                healthy: m.sv_health_flag == 0,
            })
        }
        M::Msg1020(m) => {
            let sat = Sat::new(Sys::Glonass, m.glo_satellite_id);
            let tb_s = m.tb_min as f64 * 60.0;
            let toe = Epoch::from_glonass_tod(tb_s, now);
            Ephemeris::Glonass(GloEph {
                sat,
                channel: m.glo_satellite_freq_chan_number,
                iode: ((m.tb_min / 15) & 0x7f) as u32,
                toe,
                pos: [m.xn_km * 1e3, m.yn_km * 1e3, m.zn_km * 1e3],
                vel: [
                    m.xn_first_deriv_km_s * 1e3,
                    m.yn_first_deriv_km_s * 1e3,
                    m.zn_first_deriv_km_s * 1e3,
                ],
                acc: [
                    m.xn_second_deriv_km_s2 as f64 * 1e3,
                    m.yn_second_deriv_km_s2 as f64 * 1e3,
                    m.zn_second_deriv_km_s2 as f64 * 1e3,
                ],
                taun: m.tau_n_s,
                gamn: m.gamma_n as f64,
                dtaun: m.glo_m_delta_tau_n_s as f64,
                age_days: m.en_d as u32,
                healthy: m.glo_eph_health_flag == 0,
            })
        }
        _ => return None,
    })
}

/// Encode une éphéméride képlérienne GPS (1019) ou Galileo I/NAV (1046) en charge utile RTCM
/// (sans tramage), via rtcm-rs. `None` pour les autres systèmes.
pub fn to_rtcm(e: &KeplerEph) -> Option<Vec<u8>> {
    use rtcm_rs::msg::{Msg1019T, Msg1046T};
    use rtcm_rs::{Message, MessageBuilder};
    let (toe_w, toe_s) = e.toe.to_gps();
    let (_, toc_s) = e.toc.to_gps();
    // Angles en demi-cercles dans [−1, 1).
    let wrap = |a: f64| (a / SC + 1.0).rem_euclid(2.0) - 1.0;
    let msg = match e.sat.sys {
        Sys::Gps => Message::Msg1019(Msg1019T {
            gps_satellite_id: e.sat.prn,
            gps_week_number: (toe_w % 1024) as u16,
            ura_index: e.ura_index,
            code_on_l2_ind: 1,
            idot_sc_s: e.idot / SC,
            iode: e.iode as u8,
            toc_s: toc_s as f32,
            af2_s_s2: e.af2 as f32,
            af1_s_s: e.af1 as f32,
            af0_s: e.af0,
            iodc: e.iodc as u16,
            crs_m: e.crs as f32,
            delta_n_sc_s: (e.delta_n / SC) as f32,
            m0_sc: wrap(e.m0),
            cuc_rad: e.cuc as f32,
            eccentricity: e.e,
            cus_rad: e.cus as f32,
            sqrt_a_sqrt_m: e.sqrt_a,
            toe_s: toe_s as f32,
            cic_rad: e.cic as f32,
            omega0_sc: wrap(e.omega0),
            cis_rad: e.cis as f32,
            i0_sc: wrap(e.i0),
            crc_m: e.crc as f32,
            omega_sc: wrap(e.omega),
            omegadot_sc_s: e.omega_dot / SC,
            tgd_s: e.tgd[0] as f32,
            sv_health_ind: e.health as u8,
            l2_p_data_flag: 0,
            fit_interval_ind: 0,
        }),
        Sys::Galileo => Message::Msg1046(Msg1046T {
            gal_satellite_id: e.sat.prn,
            gal_week_number: (toe_w - crate::time::GST_WEEK0_GPS) as u16,
            iodnav: e.iode as u16,
            sisa_e1_e5b_index: e.ura_index,
            idot_sc_s: (e.idot / SC) as f32,
            toc_s: toc_s as f32,
            af2_s_s2: e.af2 as f32,
            af1_s_s: e.af1,
            af0_s: e.af0,
            crs_m: e.crs as f32,
            delta_n_sc_s: (e.delta_n / SC) as f32,
            m0_sc: wrap(e.m0),
            cuc_rad: e.cuc as f32,
            eccentricity: e.e,
            cus_rad: e.cus as f32,
            sqrt_a_sqrt_m: e.sqrt_a,
            toe_s: toe_s as f32,
            cic_rad: e.cic as f32,
            omega0_sc: wrap(e.omega0),
            cis_rad: e.cis as f32,
            i0_sc: wrap(e.i0),
            crc_m: e.crc as f32,
            omega_sc: wrap(e.omega),
            omegadot_sc_s: e.omega_dot / SC,
            bgd_e1_e5a_s: e.tgd[0] as f32,
            bgd_e1_e5b_s: e.tgd[1] as f32,
            e5b_sig_health_ind: ((e.health >> 4) & 3) as u8,
            e5b_data_validity_flag: ((e.health >> 3) & 1) as u8,
            e1_b_sig_health_ind: ((e.health >> 1) & 3) as u8,
            e1_b_data_validity_flag: (e.health & 1) as u8,
            reserved_502_2: 0,
        }),
        Sys::Beidou => {
            use rtcm_rs::msg::Msg1042T;
            let (bw, btoe) = e.toe.to_bdt();
            let (_, btoc) = e.toc.to_bdt();
            Message::Msg1042(Msg1042T {
                bds_satellite_id: e.sat.prn,
                bds_week_number: bw as u16,
                ura_index: e.ura_index,
                idot_sc_s: e.idot / SC,
                aode: e.iode as u8,
                toc_s: btoc as f32,
                a2_s_s2: e.af2 as f32,
                a1_s_s: e.af1,
                a0_s: e.af0,
                aodc: e.iodc as u8,
                crs_m: e.crs as f32,
                delta_n_sc_s: (e.delta_n / SC) as f32,
                m0_sc: wrap(e.m0),
                cuc_rad: e.cuc as f32,
                eccentricity: e.e,
                cus_rad: e.cus as f32,
                sqrt_a_sqrt_m: e.sqrt_a,
                toe_s: btoe as f32,
                cic_rad: e.cic as f32,
                omega0_sc: wrap(e.omega0),
                cis_rad: e.cis as f32,
                i0_sc: wrap(e.i0),
                crc_m: e.crc as f32,
                omega_sc: wrap(e.omega),
                omegadot_sc_s: e.omega_dot / SC,
                tgd1_s: e.tgd[0] as f32,
                tgd2_s: e.tgd[1] as f32,
                sv_health_flag: e.health as u8,
            })
        }
        _ => return None,
    };
    let mut b = MessageBuilder::new();
    let bytes = b.build_message(&msg).ok()?;
    (bytes.len() > 6).then(|| bytes[3..bytes.len() - 3].to_vec())
}

/// Encode une éphéméride GLONASS en charge utile 1020 (sans tramage). tb et tk en heure de
/// Moscou (UTC+3) ; les champs sans équivalent (almanach, GLONASS-M) sont mis à zéro.
pub fn to_rtcm_glonass(g: &GloEph) -> Option<Vec<u8>> {
    use rtcm_rs::msg::Msg1020T;
    use rtcm_rs::{Message, MessageBuilder};
    let tod = g.toe.to_glonass_tod();
    let tb_min = (tod / 60.0).round() as u16;
    let msg = Message::Msg1020(Msg1020T {
        glo_satellite_id: g.sat.prn,
        glo_satellite_freq_chan_number: g.channel,
        tk_h: (tod / 3600.0).floor() as u8,
        tk_min: ((tod % 3600.0) / 60.0).floor() as u8,
        tk_s: (((tod % 60.0) / 30.0).floor() * 30.0) as u8,
        glo_eph_health_flag: (!g.healthy) as u8,
        tb_min,
        xn_first_deriv_km_s: g.vel[0] * 1e-3,
        xn_km: g.pos[0] * 1e-3,
        xn_second_deriv_km_s2: (g.acc[0] * 1e-3) as f32,
        yn_first_deriv_km_s: g.vel[1] * 1e-3,
        yn_km: g.pos[1] * 1e-3,
        yn_second_deriv_km_s2: (g.acc[1] * 1e-3) as f32,
        zn_first_deriv_km_s: g.vel[2] * 1e-3,
        zn_km: g.pos[2] * 1e-3,
        zn_second_deriv_km_s2: (g.acc[2] * 1e-3) as f32,
        gamma_n: g.gamn as f32,
        tau_n_s: g.taun,
        glo_m_delta_tau_n_s: g.dtaun as f32,
        en_d: g.age_days as u8,
        // N4 (DF134) : biais 1992, pas de 4 ans ; l'année du jour courant, à défaut de mieux.
        glo_m_n4_year: {
            let (y, ..) = g.toe.to_utc();
            (((y - 1992) / 4) * 4 + 1992) as u16
        },
        ..Default::default()
    });
    let mut b = MessageBuilder::new();
    let bytes = match b.build_message(&msg) {
        Ok(b) => b,
        Err(e) => {
            tracing_debug(&format!("1020 : {e:?}"));
            return None;
        }
    };
    (bytes.len() > 6).then(|| bytes[3..bytes.len() - 3].to_vec())
}

fn tracing_debug(m: &str) {
    if std::env::var("GNSS_ENGINE_DEBUG").is_ok() {
        eprintln!("{m}");
    }
}

/// Magasin d'éphémérides : les dernières par satellite et par source, avec sélection par IODE ou
/// par proximité de toe.
#[derive(Debug, Clone)]
pub struct NavStore {
    ephs: HashMap<(Sat, EphSource), Vec<Ephemeris>>,
    /// Source Galileo préférée (les SSR IGS se réfèrent à l'I/NAV).
    pub gal_prefer_inav: bool,
    /// Durée d'historique gardée (s), comptée depuis la plus récente éphéméride de chaque
    /// satellite et de chaque source : [`RETENTION_FLUX_S`] pour un flux temps réel
    /// ([`NavStore::new`]), infinie pour un fichier ou un rejeu ([`NavStore::unbounded`]).
    pub retention_s: f64,
}

/// Historique gardé par un magasin de flux temps réel. Seul endroit où cette durée est fixée.
///
/// Le temps réel n'a besoin que des éphémérides récentes : quatre heures couvrent la validité
/// de toutes les constellations képlériennes autour de l'instant présent et bornent la mémoire
/// d'un hub qui suit plus d'un millier de flux (25 jeux par satellite et par message en Galileo,
/// au lieu de 145 par jour). Fichiers et rejeux gardent tout : voir [`NavStore::unbounded`],
/// `Feeder::replay` et `parse_rinex_nav`.
pub const RETENTION_FLUX_S: f64 = 4.0 * 3600.0;
/// Nombre d'éphémérides par satellite et par source en dessous duquel rien n'est purgé, quelle
/// que soit leur date : le plafond d'avant la purge par ancienneté (un jour en GPS, une
/// demi-journée en BeiDou), et une date de référence aberrante ne vide pas le magasin.
const PLANCHER_PURGE: usize = 12;

impl Default for NavStore {
    /// Comme avant l'ajout de `retention_s` : sans préférence I/NAV (voir [`NavStore::new`]).
    fn default() -> Self {
        NavStore {
            ephs: HashMap::new(),
            gal_prefer_inav: false,
            retention_s: RETENTION_FLUX_S,
        }
    }
}

impl NavStore {
    /// Magasin d'un flux temps réel : historique borné à [`RETENTION_FLUX_S`].
    pub fn new() -> Self {
        NavStore {
            ephs: HashMap::new(),
            gal_prefer_inav: true,
            retention_s: RETENTION_FLUX_S,
        }
    }

    /// Magasin d'un fichier ou d'un rejeu : tout est gardé, quelle que soit la durée couverte.
    pub fn unbounded() -> Self {
        NavStore {
            retention_s: f64::INFINITY,
            ..Self::new()
        }
    }

    /// Toutes les éphémérides d'un autre magasin (deux flux d'un même réseau : base et rover).
    /// L'historique gardé devient le plus long des deux : réunir un rejeu ne le tronque pas.
    pub fn merge(&mut self, other: &NavStore) {
        self.retention_s = self.retention_s.max(other.retention_s);
        for list in other.ephs.values() {
            for e in list {
                self.insert(e.clone());
            }
        }
    }

    /// Ajoute une éphéméride ; retourne faux si elle était déjà connue.
    pub fn insert(&mut self, eph: Ephemeris) -> bool {
        // Date de référence non finie (fichier de navigation altéré) : inutilisable, et le tri
        // ci-dessous n'aurait pas d'ordre à lui donner.
        if !eph.toe().frac.is_finite() {
            return false;
        }
        let key = (eph.sat(), eph.source());
        let list = self.ephs.entry(key).or_default();
        if let Some(old) = list
            .iter_mut()
            .find(|e| e.toe() == eph.toe() && e.iode() == eph.iode())
        {
            // Même jeu : rien de nouveau. Contenu différent sous le même identifiant (nouvel
            // envoi corrigé, ou source relancée) : la dernière reçue fait foi.
            if *old == eph {
                return false;
            }
            *old = eph;
            return true;
        }
        list.push(eph);
        list.sort_by(|a, b| a.toe().diff(b.toe()).total_cmp(&0.0));
        // Purge par ancienneté, pas par nombre : la cadence dépend de la constellation (2 h en
        // GPS, 10 min en Galileo, soit plus de cent jeux par jour et par message). Un plafond de
        // douze jeux ne gardait d'un fichier Galileo du jour que ses deux dernières heures.
        if self.retention_s.is_finite() {
            let limite = list[list.len() - 1].toe().add_secs(-self.retention_s);
            while list.len() > PLANCHER_PURGE && list[0].toe().diff(limite) < 0.0 {
                list.remove(0);
            }
        }
        true
    }

    pub fn len(&self) -> usize {
        self.ephs.values().map(|v| v.len()).sum()
    }

    pub fn is_empty(&self) -> bool {
        self.len() == 0
    }

    pub fn sats(&self) -> Vec<Sat> {
        let mut v: Vec<Sat> = self.ephs.keys().map(|(s, _)| *s).collect();
        v.sort();
        v.dedup();
        v
    }

    /// Toutes les éphémérides connues d'un satellite, sources préférées d'abord.
    pub fn all(&self, sat: Sat) -> impl Iterator<Item = &Ephemeris> {
        self.candidates(sat)
    }

    fn candidates(&self, sat: Sat) -> impl Iterator<Item = &Ephemeris> {
        let sources: &[EphSource] = match sat.sys {
            Sys::Galileo if self.gal_prefer_inav => &[EphSource::GalInav, EphSource::GalFnav],
            Sys::Galileo => &[EphSource::GalFnav, EphSource::GalInav],
            Sys::Gps => &[EphSource::GpsLnav],
            Sys::Beidou => &[EphSource::BdsD1D2],
            Sys::Qzss => &[EphSource::QzssLnav],
            Sys::Glonass => &[EphSource::Glonass],
            _ => &[],
        };
        sources
            .iter()
            .filter_map(move |s| self.ephs.get(&(sat, *s)))
            .flatten()
    }

    /// Éphéméride la plus proche de `t` (toe), saine, dans sa validité.
    pub fn select(&self, sat: Sat, t: Epoch) -> Option<&Ephemeris> {
        let mut best: Option<(f64, &Ephemeris)> = None;
        for (rank, src) in self.source_order(sat).iter().enumerate() {
            let Some(list) = self.ephs.get(&(sat, *src)) else {
                continue;
            };
            for e in list.iter().filter(|e| e.healthy()) {
                let age = t.diff(e.toe()).abs();
                if age > e.max_age() {
                    continue;
                }
                // La source préférée gagne tant qu'elle a une éphéméride valide.
                let score = age + rank as f64 * 1e6;
                if best.is_none_or(|(s, _)| score < s) {
                    best = Some((score, e));
                }
            }
        }
        best.map(|(_, e)| e)
    }

    /// Éphéméride d'IODE donné (pour les SSR), la plus récente parmi celles valides à `t`.
    pub fn select_iode(&self, sat: Sat, iode: u32, t: Epoch) -> Option<&Ephemeris> {
        let mut best: Option<&Ephemeris> = None;
        for e in self.candidates(sat) {
            if e.iode() != iode || !e.healthy() {
                continue;
            }
            // Un IODE se répète : garder celle dont toe est la plus proche, dans 1,5 × validité.
            if t.diff(e.toe()).abs() > 1.5 * e.max_age() {
                continue;
            }
            if best.is_none_or(|b| t.diff(e.toe()).abs() < t.diff(b.toe()).abs()) {
                best = Some(e);
            }
        }
        best
    }

    fn source_order(&self, sat: Sat) -> Vec<EphSource> {
        match sat.sys {
            Sys::Galileo if self.gal_prefer_inav => vec![EphSource::GalInav, EphSource::GalFnav],
            Sys::Galileo => vec![EphSource::GalFnav, EphSource::GalInav],
            Sys::Gps => vec![EphSource::GpsLnav],
            Sys::Beidou => vec![EphSource::BdsD1D2],
            Sys::Qzss => vec![EphSource::QzssLnav],
            Sys::Glonass => vec![EphSource::Glonass],
            _ => vec![],
        }
    }

    /// Canal de fréquence GLONASS d'un satellite, d'après sa dernière éphéméride.
    pub fn glo_channel(&self, sat: Sat) -> Option<i8> {
        self.ephs
            .get(&(sat, EphSource::Glonass))?
            .last()
            .and_then(|e| match e {
                Ephemeris::Glonass(g) => Some(g.channel),
                _ => None,
            })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn norm(v: &[f64; 3]) -> f64 {
        (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt()
    }
    fn cross(a: &[f64; 3], b: &[f64; 3]) -> [f64; 3] {
        [
            a[1] * b[2] - a[2] * b[1],
            a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0],
        ]
    }
    fn dot(a: &[f64; 3], b: &[f64; 3]) -> f64 {
        a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
    }

    /// Éphéméride GPS plausible (orbite excentrique pour éprouver Kepler), termes harmoniques nuls.
    #[test]
    fn meme_identifiant_contenu_different_remplace() {
        let toe = Epoch::from_gps(2390, 7200.0);
        let mut nav = NavStore::new();
        let a = gps_eph(toe);
        assert!(nav.insert(Ephemeris::Kepler(a.clone())));
        // Même jeu reçu de nouveau : rien ne change.
        assert!(!nav.insert(Ephemeris::Kepler(a.clone())));
        // Même toe et IODE, orbite différente (source relancée) : la dernière remplace.
        let mut b = a.clone();
        b.m0 += 1e-3;
        assert!(nav.insert(Ephemeris::Kepler(b.clone())));
        assert_eq!(nav.len(), 1);
        match nav.select(a.sat, toe).unwrap() {
            Ephemeris::Kepler(k) => assert_eq!(k.m0, b.m0),
            _ => unreachable!(),
        }
    }

    /// Date de référence non finie : refusée, et le tri du magasin ne panique pas (avant :
    /// `partial_cmp(..).unwrap()` sur une époque NaN).
    #[test]
    fn toe_non_fini_refuse() {
        let toe = Epoch::from_gps(2442, 302_400.0);
        let mut nav = NavStore::new();
        assert!(nav.insert(Ephemeris::Kepler(gps_eph(toe))));
        for frac in [f64::NAN, f64::INFINITY] {
            let bad = Epoch { sec: toe.sec, frac };
            assert!(!nav.insert(Ephemeris::Kepler(gps_eph(bad))));
        }
        assert!(nav.insert(Ephemeris::Kepler(gps_eph(toe + 7200.0))));
        assert!(nav.insert(Ephemeris::Kepler(gps_eph(toe - 7200.0))));
        assert_eq!(nav.len(), 3);
        let sat = gps_eph(toe).sat;
        let toes: Vec<f64> = nav.all(sat).map(|e| e.toe().diff(toe)).collect();
        assert_eq!(toes, [-7200.0, 0.0, 7200.0], "triées par toe");
    }

    fn gps_eph(toe: Epoch) -> KeplerEph {
        KeplerEph {
            sat: Sat::new(Sys::Gps, 7),
            source: EphSource::GpsLnav,
            iode: 33,
            iodc: 33,
            toe,
            toc: toe,
            sqrt_a: 5_153.7,
            e: 0.0123,
            i0: 0.96,
            omega0: 1.7,
            omega: -0.5,
            m0: 2.1,
            delta_n: 0.0,
            omega_dot: 0.0,
            idot: 0.0,
            cuc: 0.0,
            cus: 0.0,
            crc: 0.0,
            crs: 0.0,
            cic: 0.0,
            cis: 0.0,
            af0: 1.5e-4,
            af1: -2.0e-12,
            af2: 0.0,
            tgd: [0.0; 2],
            ura_index: 0,
            health: 0,
            healthy: true,
        }
    }

    /// Vitesse inertielle = vitesse ECEF + ω × r.
    fn inertial_vel(r: &[f64; 3], v: &[f64; 3], w: f64) -> [f64; 3] {
        [v[0] - w * r[1], v[1] + w * r[0], v[2]]
    }

    #[test]
    fn invariants_orbite_gps() {
        let toe = Epoch::from_gps(2442, 302_400.0);
        let eph = gps_eph(toe);
        let a = eph.sqrt_a * eph.sqrt_a;
        for dt in [-3600.0, -10.0, 0.0, 600.0, 3599.0] {
            let t = toe.add_secs(dt);
            let s = eph.state(t);
            let (_, ek) = eph.position(t);
            let r = norm(&s.pos);
            // r = a(1 − e cos E)
            assert!(
                (r - a * (1.0 - eph.e * ek.cos())).abs() < 1e-3,
                "rayon {dt}"
            );
            // vis-viva en repère inertiel
            let vi = inertial_vel(&s.pos, &s.vel, OMEGA_E_GPS);
            let v2 = dot(&vi, &vi);
            assert!(
                (v2 - MU_GPS * (2.0 / r - 1.0 / a)).abs() / v2 < 1e-6,
                "vis-viva {dt}"
            );
            // moment cinétique : norme et direction (inclinaison, nœud)
            let h = cross(&s.pos, &vi);
            let hn = norm(&h);
            assert!((hn - (MU_GPS * a * (1.0 - eph.e * eph.e)).sqrt()).abs() / hn < 1e-6);
            let inc = (h[2] / hn).acos();
            assert!((inc - eph.i0).abs() < 1e-6, "inclinaison {inc}");
            // Le nœud ascendant en ECEF tourne de −ωe par seconde : Ω(t) = Ω0 − ωe·(toe_sow + dt).
            let node = h[0].atan2(-h[1]).rem_euclid(std::f64::consts::TAU);
            let expected = (eph.omega0 - OMEGA_E_GPS * (toe.to_gps().1 + dt))
                .rem_euclid(std::f64::consts::TAU);
            let d = (node - expected + std::f64::consts::PI).rem_euclid(std::f64::consts::TAU)
                - std::f64::consts::PI;
            assert!(d.abs() < 1e-6, "nœud {d}");
        }
    }

    /// Intégrateur à deux corps indépendant, en repère inertiel, pas de 1 s.
    fn two_body(r0: [f64; 3], v0: [f64; 3], mu: f64, dt: f64) -> ([f64; 3], [f64; 3]) {
        let f = |x: &[f64; 6]| {
            let r = (x[0] * x[0] + x[1] * x[1] + x[2] * x[2]).sqrt();
            let k = -mu / (r * r * r);
            [x[3], x[4], x[5], k * x[0], k * x[1], k * x[2]]
        };
        let mut x = [r0[0], r0[1], r0[2], v0[0], v0[1], v0[2]];
        let n = (dt.abs() / 1.0).ceil().max(1.0) as usize;
        let h = dt / n as f64;
        for _ in 0..n {
            let k1 = f(&x);
            let mut y = x;
            for i in 0..6 {
                y[i] = x[i] + 0.5 * h * k1[i];
            }
            let k2 = f(&y);
            for i in 0..6 {
                y[i] = x[i] + 0.5 * h * k2[i];
            }
            let k3 = f(&y);
            for i in 0..6 {
                y[i] = x[i] + h * k3[i];
            }
            let k4 = f(&y);
            for i in 0..6 {
                x[i] += h / 6.0 * (k1[i] + 2.0 * k2[i] + 2.0 * k3[i] + k4[i]);
            }
        }
        ([x[0], x[1], x[2]], [x[3], x[4], x[5]])
    }

    fn rotz(v: &[f64; 3], th: f64) -> [f64; 3] {
        let (s, c) = th.sin_cos();
        [c * v[0] + s * v[1], -s * v[0] + c * v[1], v[2]]
    }

    #[test]
    fn kepler_contre_integration_deux_corps() {
        let toe = Epoch::from_gps(2442, 100_000.0);
        let eph = gps_eph(toe);
        let s0 = eph.state(toe);
        let v0i = inertial_vel(&s0.pos, &s0.vel, OMEGA_E_GPS);
        for dt in [300.0, 1800.0, 3600.0, -2700.0] {
            let (ri, vi) = two_body(s0.pos, v0i, MU_GPS, dt);
            // Repère inertiel confondu avec l'ECEF à toe : ECEF(t) = Rz(ωe·dt)·inertiel(t).
            let r_ecef = rotz(&ri, OMEGA_E_GPS * dt);
            let vrot = rotz(&vi, OMEGA_E_GPS * dt);
            let v_ecef = [
                vrot[0] + OMEGA_E_GPS * r_ecef[1],
                vrot[1] - OMEGA_E_GPS * r_ecef[0],
                vrot[2],
            ];
            let s = eph.state(toe.add_secs(dt));
            for (k, (p, v)) in r_ecef.iter().zip(v_ecef.iter()).enumerate() {
                assert!((s.pos[k] - p).abs() < 1e-3, "pos {dt} {k} {}", s.pos[k] - p);
                assert!((s.vel[k] - v).abs() < 1e-6, "vel {dt} {k} {}", s.vel[k] - v);
            }
        }
    }

    #[test]
    fn horloge_et_relativite() {
        let toe = Epoch::from_gps(2442, 100_000.0);
        let eph = gps_eph(toe);
        let t = toe.add_secs(1000.0);
        let s = eph.state(t);
        // Relativité : F·e·√A·sin E (IS-GPS-200) doit égaler −2 r·v/c².
        let (_, ek) = eph.position(t);
        let rel = -4.442_807_633e-10 * eph.e * eph.sqrt_a * ek.sin();
        let poly = eph.af0 + eph.af1 * 1000.0;
        assert!((s.clk - poly - rel).abs() < 1e-13, "{}", s.clk - poly - rel);
        assert!(rel.abs() > 1e-9, "cas de test significatif");
    }

    #[test]
    fn beidou_geo_rotation() {
        // Un GEO BeiDou reste quasi immobile en ECEF : orbite circulaire, i ≈ 0, a ≈ 42 164 km.
        // Dans le repère de diffusion, un GEO est incliné de 5° (la rotation de −5° l'annule) ;
        // les éphémérides réelles des GEO BeiDou portent bien i0 ≈ 0,08–0,10 rad.
        let toe = Epoch::from_bdt(900, 86_400.0);
        let mut eph = gps_eph(toe);
        eph.sat = Sat::new(Sys::Beidou, 3);
        eph.source = EphSource::BdsD1D2;
        eph.sqrt_a = 42_164_000f64.sqrt();
        eph.e = 0.0005;
        eph.i0 = 5.0f64.to_radians() + 0.02;
        // Nœud à Ωk = π dans le repère de diffusion, pour que la rotation −5° s'oppose à i0.
        eph.omega0 = std::f64::consts::PI + OMEGA_E_BDS * toe.to_bdt().1;
        let s0 = eph.state(toe);
        let s1 = eph.state(toe.add_secs(3600.0));
        let d = ((s1.pos[0] - s0.pos[0]).powi(2) + (s1.pos[1] - s0.pos[1]).powi(2)).sqrt();
        // Inclinaison résiduelle 0,02 rad : vitesse relative ≈ 3075 × 0,02 ≈ 62 m/s au passage
        // du nœud (six heures après toe, le satellite étant à sa latitude maximale à toe).
        assert!(d < 250_000.0, "{d}");
        assert!((norm(&s0.pos) - 42_164_000.0).abs() < 50_000.0);
        let v = norm(&eph.state(toe.add_secs(21_600.0)).vel);
        assert!(v > 50.0 && v < 75.0, "{v}");
        // Inclinaison en ECEF ≈ 0,02 rad.
        let vi = inertial_vel(&s0.pos, &s0.vel, OMEGA_E_BDS);
        let h = cross(&s0.pos, &vi);
        let inc = (h[2] / norm(&h)).acos();
        assert!((inc - 0.02).abs() < 2e-3, "inclinaison ECEF {inc}");
    }

    fn glo_eph(toe: Epoch, acc: [f64; 3]) -> GloEph {
        // Orbite circulaire inclinée à 64,8°, a = 25 508 km, position choisie sur le nœud.
        let a = 25_508_000.0;
        let v = (MU_GLO / a).sqrt();
        let i: f64 = 64.8f64.to_radians();
        let r = [a, 0.0, 0.0];
        let vi = [0.0, v * i.cos(), v * i.sin()];
        // Vitesse en repère tournant : v_ecef = v_inertiel − ω × r.
        let vel = [
            vi[0] + OMEGA_E_BDS * r[1],
            vi[1] - OMEGA_E_BDS * r[0],
            vi[2],
        ];
        GloEph {
            sat: Sat::new(Sys::Glonass, 1),
            channel: 1,
            iode: 0,
            toe,
            pos: r,
            vel,
            acc,
            taun: 0.0,
            gamn: 0.0,
            dtaun: 0.0,
            age_days: 0,
            healthy: true,
        }
    }

    #[test]
    fn glonass_sans_j2_contre_deux_corps() {
        // Avec J2 = 0 l'intégrateur en repère tournant doit retrouver le mouvement képlérien.
        // On ne peut pas annuler la constante : on compare donc à la solution J2 appliquée en
        // repère inertiel par un intégrateur indépendant (force centrale + J2 zonal).
        let toe = Epoch::from_gps(2442, 200_000.0);
        let eph = glo_eph(toe, [0.0; 3]);
        let f = |x: &[f64; 6]| {
            let r2 = x[0] * x[0] + x[1] * x[1] + x[2] * x[2];
            let r = r2.sqrt();
            let k = -MU_GLO / (r2 * r);
            let a = 1.5 * J2_GLO * MU_GLO * RE_GLO * RE_GLO / (r2 * r2 * r);
            let z2 = x[2] * x[2] / r2;
            [
                x[3],
                x[4],
                x[5],
                k * x[0] - a * x[0] * (1.0 - 5.0 * z2),
                k * x[1] - a * x[1] * (1.0 - 5.0 * z2),
                k * x[2] - a * x[2] * (3.0 - 5.0 * z2),
            ]
        };
        let r0 = eph.pos;
        let v0 = inertial_vel(&eph.pos, &eph.vel, OMEGA_E_BDS);
        for dt in [-900.0f64, 600.0, 1800.0] {
            let mut x = [r0[0], r0[1], r0[2], v0[0], v0[1], v0[2]];
            let n = (dt.abs() / 1.0) as usize;
            let h = dt / n as f64;
            for _ in 0..n {
                let k1 = f(&x);
                let mut y = x;
                for i in 0..6 {
                    y[i] = x[i] + 0.5 * h * k1[i];
                }
                let k2 = f(&y);
                for i in 0..6 {
                    y[i] = x[i] + 0.5 * h * k2[i];
                }
                let k3 = f(&y);
                for i in 0..6 {
                    y[i] = x[i] + h * k3[i];
                }
                let k4 = f(&y);
                for i in 0..6 {
                    x[i] += h / 6.0 * (k1[i] + 2.0 * k2[i] + 2.0 * k3[i] + k4[i]);
                }
            }
            let r_ecef = rotz(&[x[0], x[1], x[2]], OMEGA_E_BDS * dt);
            let s = eph.state(toe.add_secs(dt));
            for (k, p) in r_ecef.iter().enumerate() {
                assert!(
                    (s.pos[k] - p).abs() < 5e-3,
                    "glonass {dt} {k} {}",
                    s.pos[k] - p
                );
            }
        }
    }

    #[test]
    fn glonass_derive_nodale_j2() {
        // Dérive séculaire du nœud : dΩ/dt = −3/2 · J2 · (ae/p)² · n · cos i.
        let toe = Epoch::from_gps(2442, 200_000.0);
        let eph = glo_eph(toe, [0.0; 3]);
        let a = 25_508_000.0f64;
        let n = (MU_GLO / (a * a * a)).sqrt();
        let i: f64 = 64.8f64.to_radians();
        let expected = -1.5 * J2_GLO * (RE_GLO / a).powi(2) * n * i.cos();
        let node = |t: Epoch| {
            let x = eph.integrate(t);
            let r = [x[0], x[1], x[2]];
            let v = inertial_vel(&r, &[x[3], x[4], x[5]], OMEGA_E_BDS);
            let h = cross(&r, &v);
            // Nœud en repère inertiel = nœud ECEF + ωe·(t − toe).
            h[0].atan2(-h[1]) + OMEGA_E_BDS * t.diff(toe)
        };
        let dt = 6.0 * 3600.0;
        let drift = (node(toe.add_secs(dt)) - node(toe)) / dt;
        assert!(
            (drift - expected).abs() < 0.1 * expected.abs(),
            "dérive {drift:e} attendue {expected:e}"
        );
    }

    #[test]
    fn semaines() {
        let now = Epoch::from_gps(2442, 300_000.0);
        assert_eq!(resolve_week(2442 % 1024, 10, now), 2442);
        assert_eq!(resolve_week((2442 + 500) % 1024, 10, now), 2942);
        assert_eq!(resolve_week((2442 - 500) % 1024, 10, now), 1942);
        // toe en fin de semaine reçu juste après le passage de semaine.
        let now = Epoch::from_gps(2443, 100.0);
        assert_eq!(near_week(2443, 604_000.0, now).to_gps(), (2442, 604_000.0));
    }

    #[test]
    fn magasin() {
        let toe = Epoch::from_gps(2442, 100_000.0);
        let mut store = NavStore::new();
        let mut e1 = gps_eph(toe);
        e1.iode = 10;
        let mut e2 = gps_eph(toe.add_secs(7200.0));
        e2.iode = 11;
        assert!(store.insert(Ephemeris::Kepler(e1.clone())));
        assert!(!store.insert(Ephemeris::Kepler(e1.clone())));
        assert!(store.insert(Ephemeris::Kepler(e2)));
        let sat = e1.sat;
        assert_eq!(store.select(sat, toe.add_secs(3000.0)).unwrap().iode(), 10);
        assert_eq!(store.select(sat, toe.add_secs(4000.0)).unwrap().iode(), 11);
        assert!(store.select(sat, toe.add_secs(20_000.0)).is_none());
        assert_eq!(
            store
                .select_iode(sat, 10, toe.add_secs(5000.0))
                .unwrap()
                .iode(),
            10
        );
        assert!(store.select_iode(sat, 12, toe).is_none());
    }

    #[test]
    fn decodage_rtcm_1019_et_1020() {
        use rtcm_rs::msg::{Msg1019T, Msg1020T};
        use rtcm_rs::{Message, MessageBuilder, MessageFrame};
        let now = Epoch::from_utc(2026, 10, 31, 12, 0, 0.0);
        let (week, _) = now.to_gps();
        let m = Msg1019T {
            gps_satellite_id: 7,
            gps_week_number: (week % 1024) as u16,
            ura_index: 0,
            code_on_l2_ind: 1,
            idot_sc_s: 1.0e-10,
            iode: 33,
            toc_s: 302_400.0,
            af2_s_s2: 0.0,
            af1_s_s: -2.0e-12,
            af0_s: 1.5e-4,
            iodc: 33,
            crs_m: 12.5,
            delta_n_sc_s: 1.5e-9,
            m0_sc: 0.3,
            cuc_rad: 6.0e-7,
            eccentricity: 0.0123,
            cus_rad: 7.0e-6,
            sqrt_a_sqrt_m: 5_153.7,
            toe_s: 302_400.0,
            cic_rad: 1.0e-7,
            omega0_sc: -0.6,
            cis_rad: 2.0e-7,
            i0_sc: 0.31,
            crc_m: 200.0,
            omega_sc: 0.9,
            omegadot_sc_s: -2.5e-9,
            tgd_s: 1.0e-8,
            sv_health_ind: 0,
            l2_p_data_flag: 0,
            fit_interval_ind: 0,
        };
        let mut b = MessageBuilder::new();
        let bytes = b.build_message(&Message::Msg1019(m)).unwrap().to_vec();
        let msg = MessageFrame::new(&bytes).unwrap().get_message();
        let Some(Ephemeris::Kepler(e)) = from_rtcm(&msg, now) else {
            panic!("1019 non décodé");
        };
        assert_eq!(e.sat, Sat::new(Sys::Gps, 7));
        assert_eq!(e.toe.to_gps(), (week, 302_400.0));
        assert!((e.m0 - 0.3 * std::f64::consts::PI).abs() < 1e-9);
        // Résolution 2^-43 demi-cercle/s.
        assert!((e.delta_n - 1.5e-9 * std::f64::consts::PI).abs() < 2e-13);
        assert!((e.crc - 200.0).abs() < 1e-9 && (e.crs - 12.5).abs() < 1e-9);
        assert!((e.e - 0.0123).abs() < 1e-9 && (e.sqrt_a - 5_153.7).abs() < 1e-5);
        assert!((e.af0 - 1.5e-4).abs() < 1e-9 && (e.tgd[0] - 1.0e-8).abs() < 1e-9);
        assert!(e.healthy && e.iode == 33);

        let g = Msg1020T {
            glo_satellite_id: 5,
            glo_satellite_freq_chan_number: -3,
            glo_alm_health_flag: 0,
            glo_alm_health_avail_flag: 0,
            p1_ind: 0,
            tk_h: 15,
            tk_min: 0,
            tk_s: 0,
            glo_eph_health_flag: 0,
            p2_flag: 0,
            tb_min: 15 * 61, // 15:15 heure de Moscou
            xn_first_deriv_km_s: -1.234_567,
            xn_km: 12_345.678,
            xn_second_deriv_km_s2: 1.0e-9,
            yn_first_deriv_km_s: 2.5,
            yn_km: -20_000.5,
            yn_second_deriv_km_s2: -1.0e-9,
            zn_first_deriv_km_s: 0.5,
            zn_km: 8_000.25,
            zn_second_deriv_km_s2: 0.0,
            p3_flag: 0,
            gamma_n: 1.0e-12,
            glo_m_p_ind: 0,
            glo_m_3str_ln_flag: 0,
            tau_n_s: -2.0e-5,
            glo_m_delta_tau_n_s: 1.0e-9,
            en_d: 1,
            glo_m_p4_flag: 0,
            glo_m_ft_ind: 0,
            glo_m_nt_d: 0,
            glo_m_m_ind: 1,
            additional_data_flag: 0,
            na_d: 0,
            tau_c_s: 0.0,
            glo_m_n4_year: 2024,
            glo_m_tau_gps_s: 0.0,
            glo_m_5str_ln_flag: 0,
            reserved_353_7: 0,
        };
        let bytes = b.build_message(&Message::Msg1020(g)).unwrap().to_vec();
        let msg = MessageFrame::new(&bytes).unwrap().get_message();
        let Some(Ephemeris::Glonass(e)) = from_rtcm(&msg, now) else {
            panic!("1020 non décodé");
        };
        assert_eq!(e.sat, Sat::new(Sys::Glonass, 5));
        assert_eq!(e.channel, -3);
        // 15:15 MSK = 12:15 UTC.
        assert!((e.toe.diff(Epoch::from_utc(2026, 10, 31, 12, 15, 0.0))).abs() < 1e-6);
        assert!((e.pos[0] - 12_345.678e3).abs() < 1.0 && (e.vel[1] - 2_500.0).abs() < 1e-3);
        assert!((e.taun - -2.0e-5).abs() < 1e-9);
        assert_eq!(e.iode, 61 & 0x7f);
    }

    /// RTCM 1042 en fin de semaine BDT : toe dans la semaine suivante. La semaine du message
    /// peut être celle de l'émission (celle de la sous-trame 1 D1) ou celle de toe (comme l'écrit
    /// `to_rtcm`) ; les deux doivent rendre la même toe. Le décodeur prenait la semaine telle
    /// quelle (toe une semaine trop tôt avec la semaine d'émission).
    #[test]
    fn rtcm_1042_toe_de_la_semaine_suivante() {
        use crate::sim::{SimConfig, SimWorld};
        let start = Epoch::new(Epoch::from_unix_utc(1_795_906_800.0).sec, 0.0);
        let w = SimWorld::new(SimConfig {
            start,
            duration_s: 86_400.0,
            interval_s: 1.0,
            systems: vec![Sys::Beidou],
            seed: 1,
            ..Default::default()
        });
        let now = start.add_secs(600.0);
        let (w_tx, _) = now.to_bdt();
        let mut n = 0;
        for sat in w.nav.sats() {
            let Some(Ephemeris::Kepler(k)) = w.nav.select(sat, now).cloned() else {
                continue;
            };
            assert_eq!(
                k.toe.to_bdt().0,
                w_tx + 1,
                "{sat:?} : toe de la semaine suivante"
            );
            let frame = gnss_codec::frame::encode_frame(&to_rtcm(&k).unwrap());
            let rtcm_rs::Message::Msg1042(m) =
                rtcm_rs::MessageFrame::new(&frame).unwrap().get_message()
            else {
                panic!("1042 attendu");
            };
            for week in [w_tx + 1, w_tx] {
                let mut m = m.clone();
                m.bds_week_number = week as u16;
                let Some(Ephemeris::Kepler(e)) = from_rtcm(&rtcm_rs::Message::Msg1042(m), now)
                else {
                    panic!("{sat:?} : 1042 non décodé");
                };
                assert_eq!((e.toe, e.toc), (k.toe, k.toc), "{sat:?} : semaine {week}");
            }
            n += 1;
        }
        assert!(n >= 4, "{n}");
    }
}

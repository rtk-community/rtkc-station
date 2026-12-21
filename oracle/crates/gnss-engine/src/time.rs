//! Échelles de temps : époque GPS continue (sans seconde intercalaire), conversions UTC, GLONASS
//! (UTC+3 h), BeiDou (GPS − 14 s), Galileo (= GPS), jour julien, temps sidéral de Greenwich.
//!
//! Une époque est un couple (secondes entières, fraction) en temps GPS depuis le 6 janvier 1980 :
//! la fraction garde la précision nanoseconde que ne tient pas un `f64` seul sur 45 ans.

use serde::{Deserialize, Serialize};
use std::fmt;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Mutex, RwLock};

/// Secondes Unix du début du temps GPS (1980-01-06 00:00:00 UTC).
pub const GPS_EPOCH_UNIX: i64 = 315_964_800;
pub const WEEK_S: i64 = 604_800;
pub const DAY_S: i64 = 86_400;
/// Décalage BDT → GPST : BeiDou démarre le 1er janvier 2006 00:00 UTC, quand GPS − UTC valait 14 s.
pub const BDT_GPS_OFFSET_S: i64 = 14;
/// Semaine GPS du début du temps BeiDou (semaine BDT 0).
pub const BDT_WEEK0_GPS: i64 = 1356;
/// Semaine GPS du début du temps Galileo (semaine GST 0, 22 août 1999).
pub const GST_WEEK0_GPS: i64 = 1024;
/// TT − GPS = 19 s (TAI − GPS) + 32,184 s (TT − TAI).
pub const TT_GPS_OFFSET_S: f64 = 51.184;
/// Borne des secondes d'une époque (±2^50 s, des dizaines de millions d'années) : une date
/// absurde lue dans un fichier ou un message (année, semaine ou seconde démesurée) sature ici au
/// lieu de faire déborder les calculs entiers (panique en mise au point, repli silencieux sinon).
const SEC_LIMIT: i64 = 1 << 50;
/// Borne des années civiles acceptées par [`days_from_civil`] (même raison).
const YEAR_LIMIT: i64 = 1_000_000;

/// Seconde intercalaire (GPS − UTC) en vigueur à partir d'une date, en secondes GPS.
/// Source : IERS Bulletin C. Dernière entrée : 1er janvier 2017 (18 s), toujours en vigueur.
const LEAPS: &[(i64, i64)] = &[
    (days_gps(2017, 1, 1), 18),
    (days_gps(2015, 7, 1), 17),
    (days_gps(2012, 7, 1), 16),
    (days_gps(2009, 1, 1), 15),
    (days_gps(2006, 1, 1), 14),
    (days_gps(1999, 1, 1), 13),
    (days_gps(1997, 7, 1), 12),
    (days_gps(1996, 1, 1), 11),
    (days_gps(1994, 7, 1), 10),
    (days_gps(1993, 7, 1), 9),
    (days_gps(1992, 7, 1), 8),
    (days_gps(1991, 1, 1), 7),
    (days_gps(1990, 1, 1), 6),
    (days_gps(1988, 1, 1), 5),
    (days_gps(1985, 7, 1), 4),
    (days_gps(1983, 7, 1), 3),
    (days_gps(1982, 7, 1), 2),
    (days_gps(1981, 7, 1), 1),
];

/// Jours depuis 1970-01-01 d'une date civile (algorithme de H. Hinnant, valable pour tout le
/// calendrier grégorien proleptique).
pub const fn days_from_civil(y: i64, m: u32, d: u32) -> i64 {
    // Année lue telle quelle dans des fichiers : bornée, jamais de débordement.
    let y = if y > YEAR_LIMIT {
        YEAR_LIMIT
    } else if y < -YEAR_LIMIT {
        -YEAR_LIMIT
    } else {
        y
    };
    let y = if m <= 2 { y - 1 } else { y };
    let era = if y >= 0 { y } else { y - 399 } / 400;
    let yoe = y - era * 400;
    let mp = (m as i64 + 9) % 12;
    let doy = (153 * mp + 2) / 5 + d as i64 - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146_097 + doe - 719_468
}

/// Date civile (année, mois, jour) d'un nombre de jours depuis 1970-01-01.
pub fn civil_from_days(z: i64) -> (i64, u32, u32) {
    let z = z + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = z - era * 146_097;
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let y = yoe + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = (doy - (153 * mp + 2) / 5 + 1) as u32;
    let m = if mp < 10 { mp + 3 } else { mp - 9 } as u32;
    (if m <= 2 { y + 1 } else { y }, m, d)
}

/// Secondes GPS « nominales » d'une date UTC à minuit, sans correction de seconde intercalaire
/// (sert à borner la table des sauts : à la seconde près, cela n'a pas d'importance).
const fn days_gps(y: i64, m: u32, d: u32) -> i64 {
    (days_from_civil(y, m, d) * DAY_S) - GPS_EPOCH_UNIX
}

/// GPS − UTC (s) d'après la seule table, à une époque GPS donnée.
pub fn table_leap_seconds(gps_sec: i64) -> i64 {
    for (start, leap) in LEAPS {
        // Le saut prend effet à minuit UTC : en secondes GPS, c'est `start + leap`.
        if gps_sec >= start + leap {
            return *leap;
        }
    }
    0
}

/// GPS − UTC (s) d'après la seule table, pour un instant UTC en « secondes GPS nominales ».
fn table_leap_seconds_utc(nominal: i64) -> i64 {
    for (start, leap) in LEAPS {
        if nominal >= *start {
            return *leap;
        }
    }
    0
}

/// GPS − UTC (s) à une époque GPS donnée : table, complétée par les signaux validés
/// (voir [`LeapSource`]).
pub fn leap_seconds(gps_sec: i64) -> i64 {
    LeapSource::global().at_gps(gps_sec)
}

// ---------------------------------------------------------------------------------------------
// GPS − UTC lu dans les signaux

/// Nombre maximal de sauts appris des signaux (au-delà de la table) : quelques-uns par décennie.
const MAX_SIGNAL_LEAPS: usize = 16;
/// Écart maximal admis entre une valeur annoncée et la table : un saut est d'une seconde, et
/// l'IERS en annonce au plus un tous les six mois.
const MAX_LEAP_STEP_S: i64 = 2;

/// Origine d'une valeur GPS − UTC lue dans un flux.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum LeapOrigin {
    /// UBX-RXM-RAWX, champ `leapS` (validé par le bit `leapSec` de `recStat`).
    UbxRawx,
    /// GPS LNAV, sous-trame 4 page 18 (ΔtLS, WNLSF, DN, ΔtLSF).
    GpsLnav,
    /// Galileo I/NAV, mot 6 (mêmes paramètres, semaines GST).
    GalileoInav,
    /// Autre source (BeiDou, RTCM 1013…), pour les décodeurs à venir.
    Other,
}

/// Saut annoncé : à partir de minuit UTC `utc_nominal` (secondes GPS nominales, comme la table),
/// GPS − UTC vaut `after_s`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub struct LeapAnnouncement {
    pub utc_nominal: i64,
    pub after_s: i64,
}

impl LeapAnnouncement {
    /// Paramètres GPS LNAV ou Galileo (semaine GPS complète `wn_lsf`, jour `dn` de 1 à 7) : le
    /// saut a lieu à la fin du jour `dn` de la semaine `wn_lsf` (IS-GPS-200, 20.3.3.5.2.4).
    pub fn from_week_day(wn_lsf: i64, dn: i64, after_s: i64) -> Self {
        LeapAnnouncement {
            utc_nominal: wn_lsf.saturating_mul(WEEK_S).saturating_add(dn * DAY_S),
            after_s,
        }
    }
}

/// Une lecture de GPS − UTC dans un flux.
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct LeapObservation {
    pub origin: LeapOrigin,
    /// Valeur sûre : drapeau de validité du récepteur, CRC, ou deux décodages identiques.
    pub validated: bool,
    /// Instant de la lecture (temps GPS).
    pub at: Epoch,
    /// GPS − UTC en vigueur (ΔtLS).
    pub current_s: i64,
    /// Saut annoncé (ΔtLSF à sa date d'effet), s'il est diffusé.
    pub next: Option<LeapAnnouncement>,
}

/// Semaine complète d'un numéro de semaine tronqué à `bits` bits, la plus proche de `near_week`.
pub fn resolve_week(truncated: i64, bits: u32, near_week: i64) -> i64 {
    let m = 1i64 << bits.min(30);
    let d = (truncated - near_week).rem_euclid(m);
    if d > m / 2 {
        near_week + d - m
    } else {
        near_week + d
    }
}

/// État de la source GPS − UTC, pour le suivi (alerte du hub quand les signaux contredisent la
/// table).
#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
pub struct LeapStatus {
    /// Sauts appris des signaux au-delà de la table : (minuit UTC en secondes GPS nominales,
    /// GPS − UTC).
    pub signal_leaps: Vec<(i64, i64)>,
    /// Lectures dont la valeur (en vigueur ou annoncée) diffère de la table, validées ou non.
    pub disagreements: u64,
    /// Lectures écartées comme invraisemblables (écart de plus de 2 s, valeur hors bornes).
    pub rejected: u64,
    /// Dernière lecture reçue.
    pub last: Option<LeapObservation>,
}

/// Source « GPS − UTC courant », partageable entre fils : la table (IERS) par défaut, complétée
/// par les valeurs que diffusent les signaux. Une valeur des signaux ne s'applique que si au
/// moins une lecture **validée** la donne, et seulement après la dernière entrée de la table
/// (l'historique ne se réécrit pas). Toute lecture contraire à la table, validée ou non, compte
/// dans `disagreements` : c'est le crochet d'alerte (voir [`LeapSource::status`]).
///
/// Sans aucune lecture, le résultat est exactement celui de la table, sans verrou.
#[derive(Debug)]
pub struct LeapSource {
    /// (minuit UTC en secondes GPS nominales, GPS − UTC), croissant, tous après la table.
    events: RwLock<Vec<(i64, i64)>>,
    active: AtomicBool,
    disagreements: AtomicU64,
    rejected: AtomicU64,
    last: Mutex<Option<LeapObservation>>,
    /// Source globale : recopie ses sauts vers `gnss_codec::time` (latences des flux).
    publish: bool,
}

impl Default for LeapSource {
    fn default() -> Self {
        Self::new()
    }
}

static GLOBAL_LEAPS: LeapSource = LeapSource::with_publish(true);

impl LeapSource {
    /// Source indépendante (essais, rejeu d'un fichier) : n'agit pas sur la source globale.
    pub const fn new() -> Self {
        Self::with_publish(false)
    }

    const fn with_publish(publish: bool) -> Self {
        LeapSource {
            events: RwLock::new(Vec::new()),
            active: AtomicBool::new(false),
            disagreements: AtomicU64::new(0),
            rejected: AtomicU64::new(0),
            last: Mutex::new(None),
            publish,
        }
    }

    /// Source du processus, utilisée par les conversions d'[`Epoch`] et nourrie par les
    /// décodeurs (UBX, GPS LNAV, Galileo I/NAV).
    pub fn global() -> &'static LeapSource {
        &GLOBAL_LEAPS
    }

    fn events(&self) -> Vec<(i64, i64)> {
        match self.events.read() {
            Ok(g) => g.clone(),
            Err(p) => p.into_inner().clone(),
        }
    }

    /// GPS − UTC (s) à une époque GPS.
    pub fn at_gps(&self, gps_sec: i64) -> i64 {
        if self.active.load(Ordering::Acquire) {
            let ev = match self.events.read() {
                Ok(g) => g,
                Err(p) => p.into_inner(),
            };
            if let Some(&(_, leap)) = ev
                .iter()
                .rev()
                .find(|(start, leap)| gps_sec >= start.saturating_add(*leap))
            {
                return leap;
            }
        }
        table_leap_seconds(gps_sec)
    }

    /// GPS − UTC (s) à un instant UTC en secondes GPS nominales.
    pub fn at_utc_nominal(&self, nominal: i64) -> i64 {
        if self.active.load(Ordering::Acquire) {
            let ev = match self.events.read() {
                Ok(g) => g,
                Err(p) => p.into_inner(),
            };
            if let Some(&(_, leap)) = ev.iter().rev().find(|(start, _)| nominal >= *start) {
                return leap;
            }
        }
        table_leap_seconds_utc(nominal)
    }

    /// Prend en compte une lecture. Rend vrai si elle a changé la valeur appliquée.
    pub fn observe(&self, o: &LeapObservation) -> bool {
        match self.last.lock() {
            Ok(mut g) => *g = Some(*o),
            Err(p) => *p.into_inner() = Some(*o),
        }
        let t = o.at.sec;
        let table_now = table_leap_seconds(t);
        let plausible =
            |v: i64, table: i64| (0..=100).contains(&v) && (v - table).abs() <= MAX_LEAP_STEP_S;
        let next = o.next.map(|n| (n, table_leap_seconds_utc(n.utc_nominal)));
        let disagree = o.current_s != table_now || next.is_some_and(|(n, tbl)| n.after_s != tbl);
        if disagree {
            self.disagreements.fetch_add(1, Ordering::Relaxed);
        }
        if !plausible(o.current_s, table_now)
            || next.is_some_and(|(n, tbl)| !plausible(n.after_s, tbl))
        {
            self.rejected.fetch_add(1, Ordering::Relaxed);
            return false;
        }
        if !o.validated {
            return false;
        }
        let last_start = LEAPS[0].0;
        let mut added = Vec::new();
        // Valeur en vigueur : connue à partir de l'instant de la lecture au plus tard.
        if t >= last_start + LEAPS[0].1 && self.at_gps(t) != o.current_s {
            added.push((t - o.current_s, o.current_s));
        }
        if let Some((n, _)) = next {
            if n.utc_nominal > last_start && self.at_utc_nominal(n.utc_nominal) != n.after_s {
                added.push((n.utc_nominal, n.after_s));
            }
        }
        if added.is_empty() {
            return false;
        }
        let snapshot = {
            let mut ev = match self.events.write() {
                Ok(g) => g,
                Err(p) => p.into_inner(),
            };
            for (start, leap) in added {
                ev.retain(|(s, _)| *s != start);
                ev.push((start, leap));
            }
            ev.sort_unstable();
            let excess = ev.len().saturating_sub(MAX_SIGNAL_LEAPS);
            ev.drain(..excess);
            ev.clone()
        };
        self.active.store(true, Ordering::Release);
        if self.publish {
            gnss_codec::time::set_signal_leaps(
                &snapshot
                    .iter()
                    .map(|&(start, leap)| (start + GPS_EPOCH_UNIX, leap))
                    .collect::<Vec<_>>(),
            );
        }
        true
    }

    /// État pour le suivi : le hub alerte quand `disagreements` augmente (signaux contraires à
    /// la table : table à mettre à jour, ou récepteur douteux).
    pub fn status(&self) -> LeapStatus {
        LeapStatus {
            signal_leaps: self.events(),
            disagreements: self.disagreements.load(Ordering::Relaxed),
            rejected: self.rejected.load(Ordering::Relaxed),
            last: match self.last.lock() {
                Ok(g) => *g,
                Err(p) => *p.into_inner(),
            },
        }
    }

    /// Vrai si au moins une lecture a contredit la table.
    pub fn disagrees(&self) -> bool {
        self.disagreements.load(Ordering::Relaxed) > 0
    }
}

#[derive(Debug, Clone, Copy, PartialEq, PartialOrd, Serialize, Deserialize)]
pub struct Epoch {
    /// Secondes GPS entières depuis le 6 janvier 1980.
    pub sec: i64,
    /// Fraction de seconde, dans [0, 1).
    pub frac: f64,
}

impl Epoch {
    pub fn new(sec: i64, frac: f64) -> Self {
        let mut e = Epoch { sec, frac };
        e.normalize();
        e
    }

    fn normalize(&mut self) {
        if !(0.0..1.0).contains(&self.frac) {
            let f = self.frac.floor();
            // `f as i64` sature (et vaut 0 pour NaN) : l'addition ne doit pas déborder non plus.
            // Une fraction infinie ou NaN reste NaN : l'époque est alors inutilisable (toute
            // différence vaut NaN), sans panique.
            self.sec = self.sec.saturating_add(f as i64);
            self.frac -= f;
            if self.frac >= 1.0 {
                self.sec = self.sec.saturating_add(1);
                self.frac -= 1.0;
            }
        }
        self.sec = self.sec.clamp(-SEC_LIMIT, SEC_LIMIT);
    }

    pub fn from_gps(week: i64, tow: f64) -> Self {
        Epoch::new(week.saturating_mul(WEEK_S), tow)
    }

    /// Semaine GPS et secondes dans la semaine.
    pub fn to_gps(self) -> (i64, f64) {
        let week = self.sec.div_euclid(WEEK_S);
        (week, (self.sec - week * WEEK_S) as f64 + self.frac)
    }

    pub fn from_gst(week: i64, tow: f64) -> Self {
        Epoch::from_gps(week.saturating_add(GST_WEEK0_GPS), tow)
    }

    pub fn from_bdt(week: i64, tow: f64) -> Self {
        Epoch::new(
            week.saturating_add(BDT_WEEK0_GPS)
                .saturating_mul(WEEK_S)
                .saturating_add(BDT_GPS_OFFSET_S),
            tow,
        )
    }

    /// Semaine et secondes BDT.
    pub fn to_bdt(self) -> (i64, f64) {
        let e = Epoch::new(self.sec - BDT_GPS_OFFSET_S, self.frac);
        let (w, t) = e.to_gps();
        (w - BDT_WEEK0_GPS, t)
    }

    /// Époque d'un instant UTC exprimé en secondes Unix (sans seconde intercalaire).
    pub fn from_unix_utc(unix_s: f64) -> Self {
        Self::from_unix_utc_with(unix_s, LeapSource::global())
    }

    /// [`Epoch::from_unix_utc`] avec une source GPS − UTC donnée.
    pub fn from_unix_utc_with(unix_s: f64, leaps: &LeapSource) -> Self {
        let whole = unix_s.floor();
        // `whole as i64` sature pour un instant démesuré ou infini (0 pour NaN).
        let nominal = (whole as i64).saturating_sub(GPS_EPOCH_UNIX);
        Epoch::new(nominal + leaps.at_utc_nominal(nominal), unix_s - whole)
    }

    pub fn from_utc(y: i64, m: u32, d: u32, h: u32, min: u32, s: f64) -> Self {
        let days = days_from_civil(y, m, d);
        Epoch::from_unix_utc((days * DAY_S + h as i64 * 3600 + min as i64 * 60) as f64 + s)
    }

    /// Secondes Unix UTC (sans seconde intercalaire).
    pub fn to_unix_utc(self) -> f64 {
        self.to_unix_utc_with(LeapSource::global())
    }

    /// [`Epoch::to_unix_utc`] avec une source GPS − UTC donnée.
    pub fn to_unix_utc_with(self, leaps: &LeapSource) -> f64 {
        (self.sec - leaps.at_gps(self.sec) + GPS_EPOCH_UNIX) as f64 + self.frac
    }

    /// Date et heure UTC.
    pub fn to_utc(self) -> (i64, u32, u32, u32, u32, f64) {
        self.to_utc_with(LeapSource::global())
    }

    /// [`Epoch::to_utc`] avec une source GPS − UTC donnée.
    pub fn to_utc_with(self, leaps: &LeapSource) -> (i64, u32, u32, u32, u32, f64) {
        let u = self.sec - leaps.at_gps(self.sec) + GPS_EPOCH_UNIX;
        let days = u.div_euclid(DAY_S);
        let sod = u - days * DAY_S;
        let (y, m, d) = civil_from_days(days);
        (
            y,
            m,
            d,
            (sod / 3600) as u32,
            ((sod % 3600) / 60) as u32,
            (sod % 60) as f64 + self.frac,
        )
    }

    /// Date et heure civiles **en temps GPS** (sans seconde intercalaire) : l'échelle des fichiers
    /// RINEX, SP3 et CLK.
    pub fn to_gps_civil(self) -> (i64, u32, u32, u32, u32, f64) {
        let u = self.sec + GPS_EPOCH_UNIX;
        let days = u.div_euclid(DAY_S);
        let sod = u - days * DAY_S;
        let (y, m, d) = civil_from_days(days);
        (
            y,
            m,
            d,
            (sod / 3600) as u32,
            ((sod % 3600) / 60) as u32,
            (sod % 60) as f64 + self.frac,
        )
    }

    /// Époque d'une date civile exprimée en temps GPS.
    pub fn from_gps_civil(y: i64, m: u32, d: u32, h: u32, min: u32, s: f64) -> Self {
        let days = days_from_civil(y, m, d);
        Epoch::new(
            days * DAY_S + h as i64 * 3600 + min as i64 * 60 - GPS_EPOCH_UNIX,
            s,
        )
    }

    /// Époque GLONASS : `tod_s` secondes dans le jour de Moscou (UTC+3 h), le jour étant celui
    /// le plus proche de `near` (époque de réception). Le temps GLONASS court sur UTC :
    /// on repasse par l'UTC pour appliquer la seconde intercalaire.
    pub fn from_glonass_tod(tod_s: f64, near: Epoch) -> Self {
        Self::from_glonass_tod_with(tod_s, near, LeapSource::global())
    }

    /// [`Epoch::from_glonass_tod`] avec une source GPS − UTC donnée.
    pub fn from_glonass_tod_with(tod_s: f64, near: Epoch, leaps: &LeapSource) -> Self {
        let near_utc = near.to_unix_utc_with(leaps) + 3.0 * 3600.0;
        let day0 = (near_utc / DAY_S as f64).floor() * DAY_S as f64;
        let mut t = day0 + tod_s;
        // Pli au jour le plus proche (±12 h).
        if t - near_utc > DAY_S as f64 / 2.0 {
            t -= DAY_S as f64;
        } else if near_utc - t > DAY_S as f64 / 2.0 {
            t += DAY_S as f64;
        }
        Epoch::from_unix_utc_with(t - 3.0 * 3600.0, leaps)
    }

    /// Secondes dans le jour de Moscou (UTC+3 h).
    pub fn to_glonass_tod(self) -> f64 {
        self.to_glonass_tod_with(LeapSource::global())
    }

    /// [`Epoch::to_glonass_tod`] avec une source GPS − UTC donnée.
    pub fn to_glonass_tod_with(self, leaps: &LeapSource) -> f64 {
        let u = self.to_unix_utc_with(leaps) + 3.0 * 3600.0;
        u.rem_euclid(DAY_S as f64)
    }

    pub fn add_secs(self, dt: f64) -> Self {
        Epoch::new(self.sec, self.frac + dt)
    }

    /// `self − other`, en secondes.
    pub fn diff(self, other: Epoch) -> f64 {
        (self.sec - other.sec) as f64 + (self.frac - other.frac)
    }

    /// Jour julien modifié (UTC).
    pub fn mjd_utc(self) -> f64 {
        self.to_unix_utc() / DAY_S as f64 + 40_587.0
    }

    /// Siècles juliens depuis J2000.0 en temps terrestre (TT = GPS + 51,184 s).
    pub fn julian_centuries_tt(self) -> f64 {
        let jd_tt = (self.sec as f64 + self.frac + TT_GPS_OFFSET_S) / DAY_S as f64 + 2_444_244.5;
        (jd_tt - 2_451_545.0) / 36_525.0
    }

    /// Temps sidéral moyen de Greenwich (radians), IAU 1982, UT1 ≈ UTC.
    pub fn gmst(self) -> f64 {
        let jd_ut = self.to_unix_utc() / DAY_S as f64 + 2_440_587.5;
        let jd0 = (jd_ut - 0.5).floor() + 0.5; // minuit UT précédent
        let ut_s = (jd_ut - jd0) * DAY_S as f64;
        let t = (jd0 - 2_451_545.0) / 36_525.0;
        let gmst0 = 24_110.548_41 + 8_640_184.812_866 * t + 0.093_104 * t * t - 6.2e-6 * t * t * t;
        let gmst_s = gmst0 + 1.002_737_909_350_795 * ut_s;
        (gmst_s.rem_euclid(DAY_S as f64) / DAY_S as f64) * std::f64::consts::TAU
    }
}

impl std::ops::Add<f64> for Epoch {
    type Output = Epoch;
    fn add(self, dt: f64) -> Epoch {
        self.add_secs(dt)
    }
}

impl std::ops::Sub<f64> for Epoch {
    type Output = Epoch;
    fn sub(self, dt: f64) -> Epoch {
        self.add_secs(-dt)
    }
}

impl fmt::Display for Epoch {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let (y, m, d, h, mi, s) = self.to_utc();
        write!(f, "{y:04}-{m:02}-{d:02}T{h:02}:{mi:02}:{s:06.3}Z")
    }
}

/// Repli d'une différence de temps dans une demi-semaine (pour toe/toc exprimés dans la semaine).
pub fn fold_week(dt: f64) -> f64 {
    let w = WEEK_S as f64;
    if dt > w / 2.0 {
        dt - w
    } else if dt < -w / 2.0 {
        dt + w
    } else {
        dt
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Dates absurdes lues dans un fichier (année, semaine, seconde démesurées ou non finies) :
    /// l'époque sature, sans débordement entier (qui paniquait en mise au point et repliait en
    /// silence en production). Trouvé par mutation des lecteurs RINEX, SP3, CLK, BIA et ANTEX.
    #[test]
    fn dates_demesurees_sans_debordement() {
        for frac in [1e300, -1e300, f64::INFINITY, f64::NEG_INFINITY, f64::NAN] {
            let e = Epoch::new(i64::MAX, frac);
            assert!(e.sec.abs() <= SEC_LIMIT);
            let _ = (
                e.to_utc(),
                e.to_gps(),
                e.to_bdt(),
                e.to_unix_utc(),
                e.gmst(),
            );
            let _ = Epoch::from_unix_utc(frac).to_gps_civil();
            let _ = Epoch::from_glonass_tod(frac, Epoch::from_gps(2442, 0.0));
        }
        for w in [i64::MAX, i64::MIN, i64::MAX / WEEK_S + 1] {
            assert!(Epoch::from_gps(w, 0.0).sec.abs() <= SEC_LIMIT);
            assert!(Epoch::from_gst(w, 0.0).sec.abs() <= SEC_LIMIT);
            assert!(Epoch::from_bdt(w, 1e30).sec.abs() <= SEC_LIMIT);
        }
        for y in [i64::MAX, i64::MIN, 99_999_999_999_999] {
            let _ = days_from_civil(y, 1, 1);
            assert!(Epoch::from_gps_civil(y, 12, 31, 23, 59, 60.0).sec.abs() <= SEC_LIMIT);
            assert!(Epoch::from_utc(y, 1, 1, u32::MAX, u32::MAX, 0.0).sec.abs() <= SEC_LIMIT);
        }
        // Une fraction non finie reste visible : aucune comparaison de durée ne passe.
        assert!(Epoch::new(0, f64::NAN).diff(Epoch::new(0, 0.0)).is_nan());
        // Les époques ordinaires ne changent pas.
        assert_eq!(
            Epoch::new(10, 2.25),
            Epoch {
                sec: 12,
                frac: 0.25
            }
        );
        assert_eq!(Epoch::new(10, -0.25), Epoch { sec: 9, frac: 0.75 });
    }

    #[test]
    fn calendrier() {
        assert_eq!(days_from_civil(1970, 1, 1), 0);
        assert_eq!(days_from_civil(1980, 1, 6) * DAY_S, GPS_EPOCH_UNIX);
        assert_eq!(days_from_civil(2000, 3, 1), 11_017);
        for z in [-1000, 0, 10_957, 18_000, 25_000] {
            let (y, m, d) = civil_from_days(z);
            assert_eq!(days_from_civil(y, m, d), z);
        }
    }

    #[test]
    fn sauts_de_seconde() {
        // 2017-01-01 00:00:00 UTC = semaine GPS 1930, 18 s ; une seconde UTC avant, 16 s (saut de 17 à 18).
        assert_eq!(
            Epoch::from_utc(2017, 1, 1, 0, 0, 0.0).to_gps(),
            (1930, 18.0)
        );
        assert_eq!(
            Epoch::from_utc(2016, 12, 31, 23, 59, 59.0).to_gps(),
            (1930, 16.0)
        );
        assert_eq!(leap_seconds(Epoch::from_gps(1930, 17.0).sec), 17);
        assert_eq!(leap_seconds(Epoch::from_gps(1930, 18.0).sec), 18);
        // Aller-retour autour du saut et aujourd'hui.
        for e in [
            Epoch::from_utc(2016, 12, 31, 23, 59, 59.5),
            Epoch::from_utc(2017, 1, 1, 0, 0, 0.25),
            Epoch::from_utc(2026, 10, 31, 12, 0, 0.0),
            Epoch::from_utc(1999, 6, 1, 0, 0, 0.0),
        ] {
            let u = e.to_unix_utc();
            assert!((Epoch::from_unix_utc(u).diff(e)).abs() < 1e-9);
        }
        assert_eq!(
            Epoch::from_utc(2026, 10, 31, 12, 0, 0.0).to_utc(),
            (2026, 10, 31, 12, 0, 0.0)
        );
    }

    #[test]
    fn echelles() {
        // BDT : 2006-01-01 00:00 UTC = GPS 1356 w + 14 s = BDT 0 w + 0 s.
        assert_eq!(Epoch::from_bdt(0, 0.0).to_gps(), (1356, 14.0));
        assert_eq!(Epoch::from_gps(1356, 14.0).to_bdt(), (0, 0.0));
        assert_eq!(Epoch::from_gst(0, 0.0).to_gps(), (1024, 0.0));
        // GLONASS : 2026-10-31 12:00 UTC = 15:00 heure de Moscou.
        let near = Epoch::from_utc(2026, 10, 31, 12, 0, 0.0);
        assert!((near.to_glonass_tod() - 15.0 * 3600.0).abs() < 1e-6);
        let e = Epoch::from_glonass_tod(15.0 * 3600.0 + 900.0, near);
        assert!((e.diff(near) - 900.0).abs() < 1e-6);
        // Pli autour de minuit de Moscou (21:00 UTC) : tb = 00:15 le lendemain, reçu à 23:50 (MSK).
        let near = Epoch::from_utc(2026, 10, 31, 20, 50, 0.0);
        let e = Epoch::from_glonass_tod(15.0 * 60.0, near);
        assert!((e.diff(near) - 25.0 * 60.0).abs() < 1e-6);
    }

    /// Instant UTC (secondes Unix) d'une date civile.
    fn unix(y: i64, m: u32, d: u32, h: i64, mi: i64, s: i64) -> f64 {
        (days_from_civil(y, m, d) * DAY_S + h * 3600 + mi * 60 + s) as f64
    }

    /// Lecture validée annonçant GPS − UTC = 19 s à partir du 1er janvier 2027 0 h UTC.
    fn annonce_2027(validated: bool) -> LeapObservation {
        LeapObservation {
            origin: LeapOrigin::GalileoInav,
            validated,
            at: Epoch::from_utc(2026, 12, 1, 0, 0, 0.0),
            current_s: 18,
            next: Some(LeapAnnouncement {
                utc_nominal: days_gps(2027, 1, 1),
                after_s: 19,
            }),
        }
    }

    /// Sans aucune lecture, une source neuve rend exactement la table.
    #[test]
    fn sans_signal_comme_la_table() {
        let src = LeapSource::new();
        let table = LeapSource::new();
        for e in [
            Epoch::from_gps(0, 0.0),
            Epoch::from_gps(1930, 17.0),
            Epoch::from_gps(1930, 18.0),
            Epoch::from_gps(2442, 3600.5),
            Epoch::from_gps(4000, 0.0),
        ] {
            assert_eq!(src.at_gps(e.sec), table_leap_seconds(e.sec));
            assert_eq!(e.to_unix_utc_with(&src), e.to_unix_utc_with(&table));
            assert_eq!(e.to_glonass_tod_with(&src), e.to_glonass_tod_with(&table));
        }
        assert_eq!(src.status(), LeapStatus::default());
        assert!(!src.disagrees());
    }

    /// Saut simulé (18 → 19 s) annoncé par un signal validé : les conversions UTC et GLONASS se
    /// décalent d'exactement 1 s à partir de l'instant d'effet, et pas avant.
    #[test]
    fn saut_simule_par_un_signal() {
        let table = LeapSource::new();
        let src = LeapSource::new();
        assert!(src.observe(&annonce_2027(true)));
        let st = src.status();
        assert_eq!(st.signal_leaps, vec![(days_gps(2027, 1, 1), 19)]);
        assert_eq!(st.disagreements, 1);
        assert!(src.disagrees());
        // Instant d'effet en temps GPS : minuit UTC + 19 s.
        let eff = days_gps(2027, 1, 1) + 19;
        assert_eq!(src.at_gps(eff - 1), 18);
        assert_eq!(src.at_gps(eff), 19);
        for dt in [-86_400, -3600, -2, -1] {
            let e = Epoch::new(eff + dt, 0.25);
            assert_eq!(e.to_unix_utc_with(&src), e.to_unix_utc_with(&table));
            assert_eq!(e.to_glonass_tod_with(&src), e.to_glonass_tod_with(&table));
            assert_eq!(e.to_utc_with(&src), e.to_utc_with(&table));
        }
        for dt in [0, 1, 3600, 86_400 * 30] {
            let e = Epoch::new(eff + dt, 0.25);
            assert_eq!(e.to_unix_utc_with(&table) - e.to_unix_utc_with(&src), 1.0);
            let d = (e.to_glonass_tod_with(&table) - e.to_glonass_tod_with(&src))
                .rem_euclid(DAY_S as f64);
            assert_eq!(d, 1.0);
        }
        // UTC → GPS : 2027-01-01 00:00:00 UTC = minuit nominal + 19 s ; une seconde UTC avant,
        // + 18 s comme dans la table.
        let u = unix(2027, 1, 1, 0, 0, 0);
        assert_eq!(Epoch::from_unix_utc_with(u, &src).sec, eff);
        assert_eq!(Epoch::from_unix_utc_with(u - 1.0, &src).sec, eff - 2);
        assert_eq!(
            Epoch::from_unix_utc_with(u - 1.0, &src),
            Epoch::from_unix_utc_with(u - 1.0, &table)
        );
        assert_eq!(
            Epoch::from_unix_utc_with(u + 10.0, &src)
                .diff(Epoch::from_unix_utc_with(u + 10.0, &table)),
            1.0
        );
        // Aller-retour après le saut.
        let e = Epoch::from_unix_utc_with(u + 1234.5, &src);
        assert_eq!(e.to_unix_utc_with(&src), u + 1234.5);
        // Époque GLONASS (tb dans le jour de Moscou) après le saut : 1 s plus tard en GPS.
        let near = Epoch::new(eff + 7200, 0.0);
        let tod = 6.0 * 3600.0;
        assert_eq!(
            Epoch::from_glonass_tod_with(tod, near, &src)
                .diff(Epoch::from_glonass_tod_with(tod, near, &table)),
            1.0
        );
        // Avant l'effet (31 décembre, 12 h MSK) : identique.
        let near = Epoch::new(eff - 12 * 3600, 0.0);
        assert_eq!(
            Epoch::from_glonass_tod_with(12.0 * 3600.0, near, &src),
            Epoch::from_glonass_tod_with(12.0 * 3600.0, near, &table)
        );
    }

    /// Valeur en vigueur lue sans annonce (UBX `leapS`) : appliquée à partir de l'instant de la
    /// lecture ; non validée, invraisemblable ou antérieure à la table : compte seulement.
    #[test]
    fn saut_lu_sans_annonce_et_lectures_ecartees() {
        let at = Epoch::new(days_gps(2027, 1, 1) + 19 + 30, 0.0);
        let lecture = |validated, current_s, at| LeapObservation {
            origin: LeapOrigin::UbxRawx,
            validated,
            at,
            current_s,
            next: None,
        };
        let src = LeapSource::new();
        assert!(src.observe(&lecture(true, 19, at)));
        assert_eq!(src.at_gps(at.sec - 1), 18);
        assert_eq!(src.at_gps(at.sec), 19);
        // Lecture répétée : rien ne change.
        assert!(!src.observe(&lecture(true, 19, at.add_secs(1.0))));
        assert_eq!(src.status().signal_leaps.len(), 1);
        // Non validée : la table reste, l'écart est compté.
        let src = LeapSource::new();
        assert!(!src.observe(&lecture(false, 19, at)));
        assert_eq!(src.at_gps(at.sec + 100), 18);
        assert_eq!(src.status().disagreements, 1);
        assert!(src.status().signal_leaps.is_empty());
        // Invraisemblable (7 s d'écart) : écartée.
        assert!(!src.observe(&lecture(true, 25, at)));
        assert_eq!(src.at_gps(at.sec + 100), 18);
        assert_eq!(src.status().rejected, 1);
        // Antérieure à la dernière entrée de la table : l'historique ne se réécrit pas.
        let old = Epoch::from_utc(2016, 6, 1, 0, 0, 0.0);
        assert!(!src.observe(&lecture(true, 18, old)));
        assert_eq!(src.at_gps(old.sec), 17);
        // Accord avec la table : aucun écart compté.
        let src = LeapSource::new();
        assert!(!src.observe(&lecture(true, 18, Epoch::from_gps(2442, 0.0))));
        assert_eq!(src.status().disagreements, 0);
        assert!(src.status().last.is_some());
    }

    /// Bascule de semaine GPS : un WNLSF tronqué (8 bits) se rattache à la semaine la plus proche,
    /// de part et d'autre de la bascule ; le saut annoncé en fin de semaine 3071 (jour 7) tombe
    /// au début de la semaine 3072 (bascule des 10 bits : 3 × 1024).
    #[test]
    fn saut_a_la_bascule_de_semaine() {
        assert_eq!(resolve_week(0, 8, 3071), 3072);
        assert_eq!(resolve_week(255, 8, 3072), 3071);
        assert_eq!(resolve_week(0, 10, 1023), 1024);
        assert_eq!(resolve_week(1023, 10, 1024), 1023);
        assert_eq!(resolve_week(137, 8, 1929 + 3), 1929);
        let src = LeapSource::new();
        let table = LeapSource::new();
        let ann = LeapAnnouncement::from_week_day(resolve_week(3071 % 256, 8, 3070), 7, 19);
        assert_eq!(ann.utc_nominal, 3072 * WEEK_S);
        let obs = LeapObservation {
            origin: LeapOrigin::GpsLnav,
            validated: true,
            at: Epoch::from_gps(3070, 0.0),
            current_s: 18,
            next: Some(ann),
        };
        assert!(src.observe(&obs));
        // Minuit UTC de la bascule : semaine 3072, 19 s (18 s selon la table).
        let u = (3072 * WEEK_S + GPS_EPOCH_UNIX) as f64;
        assert_eq!(Epoch::from_unix_utc_with(u, &src).to_gps(), (3072, 19.0));
        assert_eq!(Epoch::from_unix_utc_with(u, &table).to_gps(), (3072, 18.0));
        // Une seconde UTC avant : inchangé, encore 18 s.
        assert_eq!(
            Epoch::from_unix_utc_with(u - 1.0, &src).to_gps(),
            (3072, 17.0)
        );
        // Dernière seconde GPS de la semaine 3071 + 19 s : toujours 18 s.
        assert_eq!(src.at_gps(3072 * WEEK_S + 18), 18);
        assert_eq!(src.at_gps(3072 * WEEK_S + 19), 19);
    }

    /// Source globale : un saut validé (ici en 2100, loin des dates des autres essais du
    /// processus) s'applique aux conversions d'`Epoch` et se recopie vers `gnss_codec::time`
    /// (latences des flux).
    #[test]
    fn source_globale_recopiee_vers_le_codec() {
        let start = days_gps(2100, 1, 1);
        let unix_ms = (start + GPS_EPOCH_UNIX) * 1000;
        let obs = LeapObservation {
            origin: LeapOrigin::Other,
            validated: true,
            at: Epoch::new(start - 86_400, 0.0),
            current_s: 18,
            next: Some(LeapAnnouncement {
                utc_nominal: start,
                after_s: 19,
            }),
        };
        LeapSource::global().observe(&obs);
        assert_eq!(leap_seconds(start + 19), 19);
        assert_eq!(leap_seconds(start + 18), 18);
        assert_eq!(
            Epoch::from_unix_utc((unix_ms / 1000) as f64).sec,
            start + 19
        );
        assert_eq!(gnss_codec::time::gps_utc_leap_s(unix_ms), 19);
        assert_eq!(gnss_codec::time::gps_utc_leap_s(unix_ms - 1), 18);
        // Aujourd'hui : inchangé.
        assert_eq!(leap_seconds(Epoch::from_gps(2442, 0.0).sec), 18);
    }

    /// Minuit de Moscou (21 h UTC) après un saut : la frontière du jour GLONASS tombe une
    /// seconde GPS plus tard qu'avec la table, et le pli au jour le plus proche reste exact.
    #[test]
    fn minuit_de_moscou_apres_un_saut() {
        let table = LeapSource::new();
        let src = LeapSource::new();
        src.observe(&annonce_2027(true));
        // 2027-01-01 21:00:00 UTC = 2 janvier 00:00:00 MSK.
        let midnight = Epoch::from_unix_utc_with(unix(2027, 1, 1, 21, 0, 0), &src);
        assert_eq!(midnight.to_glonass_tod_with(&src), 0.0);
        assert_eq!(midnight.to_glonass_tod_with(&table), 1.0);
        let before = midnight.add_secs(-1.0);
        assert_eq!(before.to_glonass_tod_with(&src), 86_399.0);
        assert_eq!(before.to_glonass_tod_with(&table), 0.0);
        // Reçu à 23:50 MSK, tb = 00:15 MSK le lendemain : 25 min plus tard exactement.
        let near = Epoch::from_unix_utc_with(unix(2027, 1, 1, 20, 50, 0), &src);
        assert_eq!(near.to_glonass_tod_with(&src), 23.0 * 3600.0 + 50.0 * 60.0);
        let e = Epoch::from_glonass_tod_with(15.0 * 60.0, near, &src);
        assert_eq!(e.diff(near), 25.0 * 60.0);
        // Reçu à 00:10 MSK, tb = 23:45 MSK la veille : 25 min plus tôt.
        let near = Epoch::from_unix_utc_with(unix(2027, 1, 1, 21, 10, 0), &src);
        let e = Epoch::from_glonass_tod_with(23.0 * 3600.0 + 45.0 * 60.0, near, &src);
        assert_eq!(e.diff(near), -25.0 * 60.0);
    }

    #[test]
    fn temps_sideral() {
        // J2000.0 (2000-01-01 12:00 UT) : GMST = 18 h 41 min 50,548 s (Meeus, 12.4).
        let e = Epoch::from_utc(2000, 1, 1, 12, 0, 0.0);
        let h = e.gmst() / std::f64::consts::TAU * 24.0;
        assert!(
            (h - (18.0 + 41.0 / 60.0 + 50.548 / 3600.0)).abs() < 0.5 / 3600.0,
            "{h}"
        );
        // 12:00 UTC est 64,184 s (= 13 s GPS − UTC + 51,184 s) après J2000.0 = 12:00 TT.
        assert!((e.julian_centuries_tt() - 64.184 / (36_525.0 * 86_400.0)).abs() < 1e-12);
        assert!((e.mjd_utc() - 51_544.5).abs() < 1e-9);
    }

    #[test]
    fn affichage() {
        assert_eq!(
            Epoch::from_utc(2026, 10, 31, 11, 48, 24.141).to_string(),
            "2026-10-31T11:48:24.141Z"
        );
    }
}

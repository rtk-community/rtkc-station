//! Instants UTC de RTK Community, sur la bibliothèque `time`.
//!
//! Remplace `chrono` (RUSTSEC-2026-0543, non maintenu). Tous les formats qui sortent du
//! programme ou qu'il lit restent ceux de chrono 0.4.45, au même octet près :
//!
//! - JSON (serde) et `{:?}` : RFC 3339 en `Z`, fraction de 0, 3, 6 ou 9 chiffres ;
//! - [`Horodate::to_rfc3339`] (`+00:00`), [`Horodate::to_rfc3339_secs`] et
//!   [`Horodate::to_rfc3339_millis`] (`Z`, fraction tronquée) ;
//! - [`Horodate::format`] : motifs strftime de chrono (sous-ensemble utilisé) ;
//! - lectures : [`Horodate::parse_from_rfc3339`] (stricte), `str::parse` et serde
//!   (souple), [`Horodate::parse_from_str`] et [`parse_date`] (motifs), avec les mêmes
//!   messages d'erreur ;
//! - bornes : années -262143 à 262142, comme chrono.
//!
//! Seule différence connue : une seconde intercalaire (`23:59:60`) est lue comme
//! `23:59:59.999999999` (convention de `time`), là où chrono gardait `:60`.

mod ecriture;
mod lecture;
#[cfg(feature = "local")]
mod local;
#[cfg(feature = "sqlx")]
mod postgres;

use std::fmt;
use std::ops::{Add, AddAssign, Sub, SubAssign};
use std::time::SystemTime;

use time::{OffsetDateTime, UtcOffset};

pub use lecture::{parse_date, ErreurLecture};
pub use time::{Date, Duration};

/// Première année représentable (comme `chrono::NaiveDate::MIN`).
const ANNEE_MIN: i32 = -262_143;
/// Dernière année représentable (comme `chrono::NaiveDate::MAX`).
const ANNEE_MAX: i32 = 262_142;

/// Instant UTC, à la nanoseconde. Remplace `chrono::DateTime<chrono::Utc>`.
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash)]
pub struct Horodate(OffsetDateTime);

impl Horodate {
    /// 1970-01-01T00:00:00Z.
    pub const UNIX_EPOCH: Horodate = Horodate(OffsetDateTime::UNIX_EPOCH);

    /// Heure du système, en UTC.
    pub fn now() -> Horodate {
        Horodate(OffsetDateTime::now_utc())
    }

    /// Instant UTC s'il est dans les bornes de chrono.
    fn borne(t: OffsetDateTime) -> Option<Horodate> {
        let t = t.to_offset(UtcOffset::UTC);
        (ANNEE_MIN..=ANNEE_MAX)
            .contains(&t.year())
            .then_some(Horodate(t))
    }

    /// Comme `DateTime::from_timestamp` : `None` hors bornes ou si `nsecs` ≥ 2·10⁹. Une
    /// seconde intercalaire (`nsecs` ≥ 10⁹ sur une seconde 59) devient `:59.999999999`.
    pub fn from_timestamp(secs: i64, nsecs: u32) -> Option<Horodate> {
        let nanos = match nsecs {
            0..=999_999_999 => nsecs,
            1_000_000_000..=1_999_999_999 if secs.rem_euclid(60) == 59 => 999_999_999,
            _ => return None,
        };
        let t = OffsetDateTime::from_unix_timestamp(secs).ok()?;
        Self::borne(t.replace_nanosecond(nanos).ok()?)
    }

    /// Comme `DateTime::from_timestamp_millis`.
    pub fn from_timestamp_millis(millis: i64) -> Option<Horodate> {
        let nanos = millis.rem_euclid(1000) as u32 * 1_000_000;
        Self::from_timestamp(millis.div_euclid(1000), nanos)
    }

    /// Comme `Utc.with_ymd_and_hms(..).single()` : `None` si la date ou l'heure n'existe pas.
    pub fn from_ymd_hms(
        year: i32,
        month: u32,
        day: u32,
        hour: u32,
        min: u32,
        sec: u32,
    ) -> Option<Horodate> {
        Self::from_date_hms(lecture::date(year, month, day)?, hour, min, sec)
    }

    /// Comme `date.and_hms_opt(h, mi, s).map(|d| d.and_utc())`.
    pub fn from_date_hms(date: Date, hour: u32, min: u32, sec: u32) -> Option<Horodate> {
        let heure = time::Time::from_hms(
            u8::try_from(hour).ok()?,
            u8::try_from(min).ok()?,
            u8::try_from(sec).ok()?,
        )
        .ok()?;
        Self::borne(date.with_time(heure).assume_utc())
    }

    /// Minuit UTC du jour `date` (comme `date.and_time(NaiveTime::MIN).and_utc()`).
    pub fn at_midnight(date: Date) -> Option<Horodate> {
        Self::borne(date.midnight().assume_utc())
    }

    /// Secondes depuis 1970 (arrondi vers le bas).
    pub fn timestamp(&self) -> i64 {
        self.0.unix_timestamp()
    }

    /// Millisecondes depuis 1970, comme chrono : secondes (vers le bas) × 1000 + fraction.
    pub fn timestamp_millis(&self) -> i64 {
        self.timestamp() * 1000 + i64::from(self.0.nanosecond() / 1_000_000)
    }

    /// Nanosecondes dans la seconde (0 à 999 999 999).
    pub fn timestamp_subsec_nanos(&self) -> u32 {
        self.0.nanosecond()
    }

    /// Jour civil UTC.
    pub fn date(&self) -> Date {
        self.0.date()
    }

    pub fn year(&self) -> i32 {
        self.0.year()
    }

    /// Mois, de 1 à 12.
    pub fn month(&self) -> u32 {
        u32::from(u8::from(self.0.month()))
    }

    pub fn day(&self) -> u32 {
        u32::from(self.0.day())
    }

    /// Jour de l'année, de 1 à 366.
    pub fn ordinal(&self) -> u32 {
        u32::from(self.0.ordinal())
    }

    pub fn hour(&self) -> u32 {
        u32::from(self.0.hour())
    }

    pub fn minute(&self) -> u32 {
        u32::from(self.0.minute())
    }

    pub fn second(&self) -> u32 {
        u32::from(self.0.second())
    }

    pub fn nanosecond(&self) -> u32 {
        self.0.nanosecond()
    }

    /// `None` hors des bornes (comme `checked_add_signed`).
    pub fn checked_add(self, d: Duration) -> Option<Horodate> {
        self.0.checked_add(d).and_then(Self::borne)
    }

    /// `None` hors des bornes (comme `checked_sub_signed`).
    pub fn checked_sub(self, d: Duration) -> Option<Horodate> {
        self.0.checked_sub(d).and_then(Self::borne)
    }

    /// `2026-11-25T12:34:56.123+00:00` (comme `to_rfc3339`).
    pub fn to_rfc3339(&self) -> String {
        ecriture::rfc3339(self.0, ecriture::Fraction::Auto, false)
    }

    /// `2026-11-25T12:34:56Z` (comme `to_rfc3339_opts(SecondsFormat::Secs, true)`).
    pub fn to_rfc3339_secs(&self) -> String {
        ecriture::rfc3339(self.0, ecriture::Fraction::Aucune, true)
    }

    /// `2026-11-25T12:34:56.123Z` (comme `to_rfc3339_opts(SecondsFormat::Millis, true)`).
    pub fn to_rfc3339_millis(&self) -> String {
        ecriture::rfc3339(self.0, ecriture::Fraction::Millis, true)
    }

    /// Motif strftime de chrono, en UTC. Reconnus : `%Y %y %m %b %B %d %e %j %H %M %S
    /// %f %.f %.3f %.6f %.9f %Z %z %:z %% %n %t` ; tout autre `%x` est recopié tel quel.
    pub fn format(&self, motif: &str) -> String {
        ecriture::motif(self.0, motif)
    }

    /// Motif strftime à l'heure locale du système, comme `with_timezone(&Local).format(..)`.
    #[cfg(feature = "local")]
    pub fn format_local(&self, motif: &str) -> String {
        ecriture::motif(local::vers_local(self.0), motif)
    }

    /// Lecture RFC 3339 stricte, comme `DateTime::parse_from_rfc3339(s)` puis
    /// `with_timezone(&Utc)` : tout décalage est accepté et ramené en UTC.
    pub fn parse_from_rfc3339(s: &str) -> Result<Horodate, ErreurLecture> {
        lecture::rfc3339_strict(s).map(|(t, _)| t)
    }

    /// Comme [`Horodate::parse_from_rfc3339`], avec le décalage lu en secondes (ce que
    /// donnait `offset().local_minus_utc()` ; `Z`, `+00:00` et `-00:00` donnent 0).
    pub fn parse_from_rfc3339_with_offset(s: &str) -> Result<(Horodate, i32), ErreurLecture> {
        lecture::rfc3339_strict(s)
    }

    /// Lecture selon un motif strftime avec décalage (`%:z`), comme
    /// `DateTime::parse_from_str(s, motif)` puis `with_timezone(&Utc)`.
    pub fn parse_from_str(s: &str, motif: &str) -> Result<Horodate, ErreurLecture> {
        lecture::selon_motif(s, motif)?.instant()
    }
}

/// Comme `chrono::Duration::from_std` : `None` au-delà de `i64::MAX` millisecondes.
pub fn duration_from_std(d: std::time::Duration) -> Option<Duration> {
    const MAX_S: u64 = (i64::MAX / 1000) as u64;
    const MAX_NS: u32 = (i64::MAX % 1000) as u32 * 1_000_000;
    if d.as_secs() > MAX_S || (d.as_secs() == MAX_S && d.subsec_nanos() > MAX_NS) {
        return None;
    }
    Duration::try_from(d).ok()
}

impl Default for Horodate {
    /// 1970-01-01T00:00:00Z, comme `DateTime::<Utc>::default()`.
    fn default() -> Horodate {
        Horodate::UNIX_EPOCH
    }
}

impl From<SystemTime> for Horodate {
    /// Comme `DateTime::<Utc>::from(SystemTime)`. Hors des bornes (impossible pour une
    /// horloge ou un système de fichiers réels), chrono s'arrêtait en erreur ; ici l'instant
    /// est ramené à la borne la plus proche.
    fn from(t: SystemTime) -> Horodate {
        let (secs, nanos) = match t.duration_since(SystemTime::UNIX_EPOCH) {
            Ok(d) => (i64::try_from(d.as_secs()).ok(), d.subsec_nanos()),
            Err(e) => {
                let d = e.duration();
                let s = i64::try_from(d.as_secs()).ok();
                match d.subsec_nanos() {
                    0 => (s.map(|s| -s), 0),
                    n => (s.map(|s| -s - 1), 1_000_000_000 - n),
                }
            }
        };
        let avant = t < SystemTime::UNIX_EPOCH;
        secs.and_then(|s| Horodate::from_timestamp(s, nanos))
            .unwrap_or(if avant { BORNE_MIN } else { BORNE_MAX })
    }
}

impl From<Horodate> for SystemTime {
    fn from(t: Horodate) -> SystemTime {
        SystemTime::from(t.0)
    }
}

/// -262143-01-01T00:00:00Z.
const BORNE_MIN: Horodate = Horodate(match Date::from_ordinal_date(ANNEE_MIN, 1) {
    Ok(d) => d.midnight().assume_utc(),
    Err(_) => OffsetDateTime::UNIX_EPOCH,
});
/// +262142-12-31T23:59:59.999999999Z.
const BORNE_MAX: Horodate = Horodate(match Date::from_ordinal_date(ANNEE_MAX, 365) {
    Ok(d) => match d.with_hms_nano(23, 59, 59, 999_999_999) {
        Ok(t) => t.assume_utc(),
        Err(_) => OffsetDateTime::UNIX_EPOCH,
    },
    Err(_) => OffsetDateTime::UNIX_EPOCH,
});

impl Add<Duration> for Horodate {
    type Output = Horodate;
    /// S'arrête en erreur hors des bornes, comme `DateTime + TimeDelta` de chrono.
    fn add(self, d: Duration) -> Horodate {
        match self.checked_add(d) {
            Some(t) => t,
            None => panic!("`Horodate + Duration` overflowed"),
        }
    }
}

impl Sub<Duration> for Horodate {
    type Output = Horodate;
    /// S'arrête en erreur hors des bornes, comme `DateTime - TimeDelta` de chrono.
    fn sub(self, d: Duration) -> Horodate {
        match self.checked_sub(d) {
            Some(t) => t,
            None => panic!("`Horodate - Duration` overflowed"),
        }
    }
}

impl AddAssign<Duration> for Horodate {
    fn add_assign(&mut self, d: Duration) {
        *self = *self + d;
    }
}

impl SubAssign<Duration> for Horodate {
    fn sub_assign(&mut self, d: Duration) {
        *self = *self - d;
    }
}

impl Sub<Horodate> for Horodate {
    type Output = Duration;
    /// Écart exact, à la nanoseconde.
    fn sub(self, autre: Horodate) -> Duration {
        self.0 - autre.0
    }
}

impl fmt::Debug for Horodate {
    /// `2026-11-25T12:34:56.123Z`, comme chrono.
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&ecriture::rfc3339(self.0, ecriture::Fraction::Auto, true))
    }
}

impl fmt::Display for Horodate {
    /// `2026-11-25 12:34:56.123 UTC`, comme chrono.
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&ecriture::affichage(self.0))
    }
}

impl std::str::FromStr for Horodate {
    type Err = ErreurLecture;
    /// Lecture RFC 3339 souple de chrono (`str::parse::<DateTime<Utc>>`).
    fn from_str(s: &str) -> Result<Horodate, ErreurLecture> {
        lecture::rfc3339_souple(s)
    }
}

impl serde::Serialize for Horodate {
    fn serialize<S: serde::Serializer>(&self, serializer: S) -> Result<S::Ok, S::Error> {
        serializer.collect_str(&format_args!("{self:?}"))
    }
}

impl<'de> serde::Deserialize<'de> for Horodate {
    fn deserialize<D: serde::Deserializer<'de>>(deserializer: D) -> Result<Horodate, D::Error> {
        struct Visiteur;
        impl serde::de::Visitor<'_> for Visiteur {
            type Value = Horodate;
            fn expecting(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
                f.write_str("an RFC 3339 formatted date and time string")
            }
            fn visit_str<E: serde::de::Error>(self, v: &str) -> Result<Horodate, E> {
                v.parse().map_err(E::custom)
            }
        }
        deserializer.deserialize_str(Visiteur)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn bornes_constantes() {
        assert_eq!(format!("{BORNE_MIN:?}"), "-262143-01-01T00:00:00Z");
        assert_eq!(
            format!("{BORNE_MAX:?}"),
            "+262142-12-31T23:59:59.999999999Z"
        );
        assert_eq!(BORNE_MIN.timestamp(), -8_334_601_228_800);
        assert_eq!(BORNE_MAX.timestamp(), 8_210_266_876_799);
        assert_eq!(BORNE_MAX.checked_add(Duration::nanoseconds(1)), None);
        assert_eq!(BORNE_MIN.checked_sub(Duration::nanoseconds(1)), None);
    }

    #[test]
    fn systeme_hors_bornes_ramene_aux_bornes() {
        let loin = std::time::Duration::from_secs(9_000_000_000_000);
        if let Some(t) = SystemTime::UNIX_EPOCH.checked_add(loin) {
            assert_eq!(Horodate::from(t), BORNE_MAX);
        }
        if let Some(t) = SystemTime::UNIX_EPOCH.checked_sub(loin) {
            assert_eq!(Horodate::from(t), BORNE_MIN);
        }
        let t = Horodate::from_timestamp(1_795_610_096, 123).unwrap();
        assert_eq!(Horodate::from(SystemTime::from(t)), t);
    }

    #[test]
    fn composantes_et_minuit() {
        let t = Horodate::from_ymd_hms(2026, 11, 25, 12, 34, 56).unwrap();
        assert_eq!(t.timestamp(), 1_795_610_096);
        assert_eq!(Horodate::from_ymd_hms(2026, 2, 29, 0, 0, 0), None);
        assert_eq!(Horodate::from_ymd_hms(2026, 1, 1, 0, 0, 60), None);
        assert_eq!(Horodate::from_ymd_hms(2026, 1, 1, 24, 0, 0), None);
        assert_eq!(Horodate::from_ymd_hms(262_143, 1, 1, 0, 0, 0), None);
        let m = Horodate::at_midnight(t.date()).unwrap();
        assert_eq!(format!("{m:?}"), "2026-11-25T00:00:00Z");
    }

    #[test]
    fn decalage_lu() {
        for (texte, decalage) in [
            ("2026-11-25T12:34:56Z", 0),
            ("2026-11-25T12:34:56-00:00", 0),
            ("2026-11-25T12:34:56+02:00", 7200),
            ("2026-11-25T12:34:56-05:30", -19_800),
        ] {
            let (t, d) = Horodate::parse_from_rfc3339_with_offset(texte).unwrap();
            assert_eq!(d, decalage, "{texte}");
            assert_eq!(t, Horodate::parse_from_rfc3339(texte).unwrap());
        }
    }

    #[test]
    fn durees_std() {
        assert_eq!(
            duration_from_std(std::time::Duration::new(1, 5)),
            Some(Duration::new(1, 5))
        );
        assert_eq!(
            duration_from_std(std::time::Duration::new(9_223_372_036_854_775, 807_000_001)),
            None
        );
    }
}

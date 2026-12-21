//! Lectures, recopiées de chrono 0.4.45 (`format/parse.rs`, `format/scan.rs`,
//! `format/parsed.rs`) : mêmes textes acceptés, mêmes erreurs, dans le même ordre.

use std::fmt;

use time::{Date, Month, OffsetDateTime, Time, UtcOffset};

use crate::{Horodate, ANNEE_MAX, ANNEE_MIN};

/// Erreur de lecture, avec les messages de `chrono::ParseError`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ErreurLecture {
    HorsLimites,
    Impossible,
    Insuffisant,
    Invalide,
    TropCourt,
    TropLong,
    MotifInconnu,
}

impl fmt::Display for ErreurLecture {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(match self {
            ErreurLecture::HorsLimites => "input is out of range",
            ErreurLecture::Impossible => "no possible date and time matching input",
            ErreurLecture::Insuffisant => "input is not enough for unique date and time",
            ErreurLecture::Invalide => "input contains invalid characters",
            ErreurLecture::TropCourt => "premature end of input",
            ErreurLecture::TropLong => "trailing input",
            ErreurLecture::MotifInconnu => "bad or unsupported format string",
        })
    }
}

impl std::error::Error for ErreurLecture {}

use ErreurLecture::*;

type R<T> = Result<T, ErreurLecture>;

/// Date du calendrier grégorien dans les bornes de chrono.
pub(crate) fn date(annee: i32, mois: u32, jour: u32) -> Option<Date> {
    if !(ANNEE_MIN..=ANNEE_MAX).contains(&annee) {
        return None;
    }
    let mois = Month::try_from(u8::try_from(mois).ok()?).ok()?;
    Date::from_calendar_date(annee, mois, u8::try_from(jour).ok()?).ok()
}

// ------------------------------------------------------------------ scan.rs

/// `scan::number` : de `min` à `max` chiffres ASCII.
fn nombre(s: &str, min: usize, max: usize) -> R<(&str, i64)> {
    let octets = s.as_bytes();
    if octets.len() < min {
        return Err(TropCourt);
    }
    let mut n = 0i64;
    for (i, c) in octets.iter().take(max).copied().enumerate() {
        if !c.is_ascii_digit() {
            if i < min {
                return Err(Invalide);
            }
            return Ok((&s[i..], n));
        }
        n = n
            .checked_mul(10)
            .and_then(|n| n.checked_add(i64::from(c - b'0')))
            .ok_or(HorsLimites)?;
    }
    Ok((&s[max.min(octets.len())..], n))
}

/// `scan::nanosecond` : au moins un chiffre, mis à l'échelle ; au-delà de 9, ignorés.
fn nanoseconde(s: &str) -> R<(&str, u32)> {
    let long = s.len();
    let (s, v) = nombre(s, 1, 9)?;
    const ECHELLE: [i64; 10] = [
        0,
        100_000_000,
        10_000_000,
        1_000_000,
        100_000,
        10_000,
        1_000,
        100,
        10,
        1,
    ];
    let v = v.checked_mul(ECHELLE[long - s.len()]).ok_or(HorsLimites)?;
    let s = s.trim_start_matches(|c: char| c.is_ascii_digit());
    Ok((s, u32::try_from(v).map_err(|_| HorsLimites)?))
}

fn deux_points(s: &str) -> R<&str> {
    match s.as_bytes().first() {
        Some(b':') => Ok(&s[1..]),
        Some(_) => Err(Invalide),
        None => Err(TropCourt),
    }
}

fn deux_points_ou_espace(s: &str) -> R<&str> {
    Ok(s.trim_start_matches(|c: char| c == ':' || c.is_whitespace()))
}

/// `scan::timezone_offset` (sans minutes facultatives, signe moins U+2212 admis).
fn decalage(mut s: &str, separateur: fn(&str) -> R<&str>, zulu: bool) -> R<(&str, i32)> {
    if zulu {
        if let Some(b'Z' | b'z') = s.as_bytes().first() {
            return Ok((&s[1..], 0));
        }
    }
    fn chiffres(s: &str) -> R<(u8, u8)> {
        match s.as_bytes() {
            [a, b, ..] => Ok((*a, *b)),
            _ => Err(TropCourt),
        }
    }
    let negatif = match s.chars().next() {
        Some('+') => false,
        Some('-') | Some('\u{2212}') => true,
        Some(_) => return Err(Invalide),
        None => return Err(TropCourt),
    };
    s = &s[s.chars().next().map_or(0, char::len_utf8)..];
    let heures = match chiffres(s)? {
        (a @ b'0'..=b'9', b @ b'0'..=b'9') => i32::from((a - b'0') * 10 + (b - b'0')),
        _ => return Err(Invalide),
    };
    s = separateur(&s[2..])?;
    let minutes = match chiffres(s) {
        Ok((a @ b'0'..=b'5', b @ b'0'..=b'9')) => i32::from((a - b'0') * 10 + (b - b'0')),
        Ok((b'6'..=b'9', b'0'..=b'9')) => return Err(HorsLimites),
        Ok(_) => return Err(Invalide),
        Err(_) => return Err(TropCourt),
    };
    s = &s[2..];
    let secondes = heures * 3600 + minutes * 60;
    Ok((s, if negatif { -secondes } else { secondes }))
}

// ------------------------------------------------------------------ parsed.rs

/// Champs lus (`chrono::format::Parsed`), chacun une seule fois dans nos motifs.
#[derive(Default)]
pub(crate) struct Champs {
    annee: Option<i32>,
    mois: Option<u32>,
    jour: Option<u32>,
    heure: Option<u32>,
    minute: Option<u32>,
    seconde: Option<u32>,
    nanoseconde: Option<u32>,
    decalage: Option<i32>,
}

/// `set_if_consistent`.
fn poser<T: PartialEq>(champ: &mut Option<T>, v: T) -> R<()> {
    match champ {
        Some(ancien) if *ancien != v => Err(Impossible),
        _ => {
            *champ = Some(v);
            Ok(())
        }
    }
}

fn dans(v: i64, bornes: std::ops::RangeInclusive<i64>) -> R<u32> {
    if bornes.contains(&v) {
        Ok(v as u32)
    } else {
        Err(HorsLimites)
    }
}

impl Champs {
    fn poser_annee(&mut self, v: i64) -> R<()> {
        poser(&mut self.annee, i32::try_from(v).map_err(|_| HorsLimites)?)
    }
    fn poser_mois(&mut self, v: i64) -> R<()> {
        poser(&mut self.mois, dans(v, 1..=12)?)
    }
    fn poser_jour(&mut self, v: i64) -> R<()> {
        poser(&mut self.jour, dans(v, 1..=31)?)
    }
    fn poser_heure(&mut self, v: i64) -> R<()> {
        poser(&mut self.heure, dans(v, 0..=23)?)
    }
    fn poser_minute(&mut self, v: i64) -> R<()> {
        poser(&mut self.minute, dans(v, 0..=59)?)
    }
    fn poser_seconde(&mut self, v: i64) -> R<()> {
        poser(&mut self.seconde, dans(v, 0..=60)?)
    }
    fn poser_nanoseconde(&mut self, v: i64) -> R<()> {
        poser(&mut self.nanoseconde, dans(v, 0..=999_999_999)?)
    }
    fn poser_decalage(&mut self, v: i64) -> R<()> {
        poser(
            &mut self.decalage,
            i32::try_from(v).map_err(|_| HorsLimites)?,
        )
    }

    /// `to_naive_date` pour année, mois et jour.
    fn date(&self) -> R<Date> {
        match (self.annee, self.mois, self.jour) {
            (Some(a), Some(m), Some(j)) => date(a, m, j).ok_or(HorsLimites),
            _ => Err(Insuffisant),
        }
    }

    /// `to_naive_time` : une seconde 60 (intercalaire) devient 59,999999999.
    fn heure(&self) -> R<Time> {
        let (Some(h), Some(mi)) = (self.heure, self.minute) else {
            return Err(Insuffisant);
        };
        let (s, intercalaire) = match self.seconde.unwrap_or(0) {
            v @ 0..=59 => (v, false),
            60 => (59, true),
            _ => return Err(HorsLimites),
        };
        let ns = match self.nanoseconde {
            Some(v) if self.seconde.is_some() => v,
            Some(_) => return Err(Insuffisant),
            None => 0,
        };
        let ns = if intercalaire { 999_999_999 } else { ns };
        Time::from_hms_nano(h as u8, mi as u8, s as u8, ns).map_err(|_| HorsLimites)
    }

    /// `to_datetime` puis `with_timezone(&Utc)`.
    pub(crate) fn instant(&self) -> R<Horodate> {
        let Some(decalage) = self.decalage else {
            return Err(Insuffisant);
        };
        let local = self.date()?.with_time(self.heure()?);
        if decalage.abs() >= 86_400 {
            return Err(HorsLimites);
        }
        let offset = UtcOffset::from_whole_seconds(decalage).map_err(|_| HorsLimites)?;
        let t: OffsetDateTime = local.assume_offset(offset);
        Horodate::borne(t).ok_or(Impossible)
    }
}

// ------------------------------------------------------------------ parse.rs

#[derive(Clone, Copy)]
enum Element<'a> {
    Litteral(&'a str),
    Espace,
    Annee,
    Mois,
    Jour,
    Heure,
    Minute,
    Seconde,
    /// `%f` : nombre brut de nanosecondes (jusqu'à 9 chiffres, sans mise à l'échelle).
    NanosecondeBrute,
    /// `Fixed::Nanosecond` : `.` suivi de chiffres, facultatif.
    Fraction,
    /// `%:z` / `%z` : décalage obligatoire, sans `Z`.
    Decalage,
}

/// `parse_internal` : lit les éléments dans l'ordre et renvoie le reste du texte.
fn lire_elements<'s>(champs: &mut Champs, mut s: &'s str, elements: &[Element<'_>]) -> R<&'s str> {
    for e in elements {
        match *e {
            Element::Litteral(l) => {
                if s.len() < l.len() {
                    return Err(TropCourt);
                }
                if !s.starts_with(l) {
                    return Err(Invalide);
                }
                s = &s[l.len()..];
            }
            Element::Espace => s = s.trim_start(),
            Element::Annee => {
                s = s.trim_start();
                let (r, v) = if let Some(r) = s.strip_prefix('-') {
                    let (r, v) = nombre(r, 1, usize::MAX)?;
                    (r, 0i64.checked_sub(v).ok_or(HorsLimites)?)
                } else if let Some(r) = s.strip_prefix('+') {
                    nombre(r, 1, usize::MAX)?
                } else {
                    nombre(s, 1, 4)?
                };
                s = r;
                champs.poser_annee(v)?;
            }
            Element::Mois
            | Element::Jour
            | Element::Heure
            | Element::Minute
            | Element::Seconde
            | Element::NanosecondeBrute => {
                s = s.trim_start();
                let largeur = if matches!(e, Element::NanosecondeBrute) {
                    9
                } else {
                    2
                };
                let (r, v) = nombre(s, 1, largeur)?;
                s = r;
                match e {
                    Element::Mois => champs.poser_mois(v)?,
                    Element::Jour => champs.poser_jour(v)?,
                    Element::Heure => champs.poser_heure(v)?,
                    Element::Minute => champs.poser_minute(v)?,
                    Element::Seconde => champs.poser_seconde(v)?,
                    _ => champs.poser_nanoseconde(v)?,
                }
            }
            Element::Fraction => {
                if let Some(r) = s.strip_prefix('.') {
                    let (r, ns) = nanoseconde(r)?;
                    s = r;
                    champs.poser_nanoseconde(i64::from(ns))?;
                }
            }
            Element::Decalage => {
                let (r, d) = decalage(s.trim_start(), deux_points_ou_espace, false)?;
                s = r;
                champs.poser_decalage(i64::from(d))?;
            }
        }
    }
    Ok(s)
}

/// Motif strftime réduit aux spécifications utiles à la lecture (`StrftimeItems`).
fn elements(motif: &str) -> R<Vec<Element<'_>>> {
    let mut out = Vec::new();
    let mut reste = motif;
    while !reste.is_empty() {
        if let Some(spec) = reste.strip_prefix('%') {
            let (e, lus) = match spec.as_bytes() {
                [b'Y', ..] => (Element::Annee, 1),
                [b'm', ..] => (Element::Mois, 1),
                [b'd', ..] => (Element::Jour, 1),
                [b'H', ..] => (Element::Heure, 1),
                [b'M', ..] => (Element::Minute, 1),
                [b'S', ..] => (Element::Seconde, 1),
                [b'f', ..] => (Element::NanosecondeBrute, 1),
                [b'.', b'f', ..] => (Element::Fraction, 2),
                [b'z', ..] => (Element::Decalage, 1),
                [b':', b'z', ..] => (Element::Decalage, 2),
                [b'%', ..] => (Element::Litteral("%"), 1),
                _ => return Err(MotifInconnu),
            };
            out.push(e);
            reste = &spec[lus..];
        } else {
            let fin = reste.find('%').unwrap_or(reste.len());
            let texte = &reste[..fin];
            // Comme StrftimeItems : suites d'espaces d'un côté, texte de l'autre.
            let mut debut = 0;
            for (i, c) in texte.char_indices() {
                let suivant = texte[i + c.len_utf8()..].chars().next();
                if suivant.is_none_or(|n| n.is_whitespace() != c.is_whitespace()) {
                    let morceau = &texte[debut..i + c.len_utf8()];
                    out.push(if c.is_whitespace() {
                        Element::Espace
                    } else {
                        Element::Litteral(morceau)
                    });
                    debut = i + c.len_utf8();
                }
            }
            reste = &reste[fin..];
        }
    }
    Ok(out)
}

/// `format::parse` : tout le texte doit être lu.
pub(crate) fn selon_motif(s: &str, motif: &str) -> R<Champs> {
    let mut champs = Champs::default();
    let reste = lire_elements(&mut champs, s, &elements(motif)?)?;
    if !reste.is_empty() {
        return Err(TropLong);
    }
    Ok(champs)
}

/// Comme `chrono::NaiveDate::parse_from_str(s, motif)` (`%Y-%m-%d`, `%Y%m%d`…).
pub fn parse_date(s: &str, motif: &str) -> Result<Date, ErreurLecture> {
    selon_motif(s, motif)?.date()
}

/// `parse_rfc3339` de chrono (lecture stricte) : l'instant et le décalage lu, en secondes.
pub(crate) fn rfc3339_strict(s: &str) -> R<(Horodate, i32)> {
    let o = s.as_bytes();
    if o.len() < 19 {
        return Err(TropCourt);
    }
    let c = |i: usize| -> R<u32> {
        if o[i].is_ascii_digit() {
            Ok(u32::from(o[i] - b'0'))
        } else {
            Err(Invalide)
        }
    };
    let annee = c(0)? * 1000 + c(1)? * 100 + c(2)? * 10 + c(3)?;
    if o[4] != b'-' {
        return Err(Invalide);
    }
    let mois = c(5)? * 10 + c(6)?;
    if o[7] != b'-' {
        return Err(Invalide);
    }
    let jour = c(8)? * 10 + c(9)?;
    let jour_civil = date(annee as i32, mois, jour).ok_or(HorsLimites)?;
    if !matches!(o[10], b't' | b'T' | b' ') {
        return Err(Invalide);
    }
    let h = c(11)? * 10 + c(12)?;
    if o[13] != b':' {
        return Err(Invalide);
    }
    let mi = c(14)? * 10 + c(15)?;
    if o[16] != b':' {
        return Err(Invalide);
    }
    let sec = c(17)? * 10 + c(18)?;
    let (sec, intercalaire) = match sec {
        60 => (59, true),
        _ => (sec, false),
    };
    let (reste, ns) = if o.get(19) == Some(&b'.') {
        nanoseconde(&s[20..])?
    } else {
        (&s[19..], 0)
    };
    if h > 23 || mi > 59 || sec > 59 {
        return Err(HorsLimites);
    }
    let ns = if intercalaire { 999_999_999 } else { ns };
    let heure = Time::from_hms_nano(h as u8, mi as u8, sec as u8, ns).map_err(|_| HorsLimites)?;
    let (reste, decalage) = decalage(reste, deux_points, true)?;
    if !reste.is_empty() {
        return Err(TropLong);
    }
    if decalage.abs() >= 86_400 {
        return Err(HorsLimites);
    }
    let offset = UtcOffset::from_whole_seconds(decalage).map_err(|_| HorsLimites)?;
    let t = Horodate::borne(jour_civil.with_time(heure).assume_offset(offset)).ok_or(Impossible)?;
    Ok((t, decalage))
}

/// `parse_rfc3339_relaxed` + `FromStr for DateTime<FixedOffset>` (lecture souple).
pub(crate) fn rfc3339_souple(s: &str) -> R<Horodate> {
    const DATE: &[Element<'static>] = &[
        Element::Annee,
        Element::Espace,
        Element::Litteral("-"),
        Element::Mois,
        Element::Espace,
        Element::Litteral("-"),
        Element::Jour,
    ];
    const HEURE: &[Element<'static>] = &[
        Element::Heure,
        Element::Espace,
        Element::Litteral(":"),
        Element::Minute,
        Element::Espace,
        Element::Litteral(":"),
        Element::Seconde,
        Element::Fraction,
        Element::Espace,
    ];
    let mut champs = Champs::default();
    let mut s = lire_elements(&mut champs, s, DATE)?;
    s = match s.as_bytes().first() {
        Some(b't' | b'T' | b' ') => &s[1..],
        Some(_) => return Err(Invalide),
        None => return Err(TropCourt),
    };
    s = lire_elements(&mut champs, s, HEURE)?;
    s = s.trim_start();
    let (s, d) = if s.len() >= 3 && s.as_bytes()[..3].eq_ignore_ascii_case(b"UTC") {
        (&s[3..], 0)
    } else {
        decalage(s, deux_points_ou_espace, true)?
    };
    champs.poser_decalage(i64::from(d))?;
    if !s.trim_start().is_empty() {
        return Err(TropLong);
    }
    champs.instant()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn motif_inconnu() {
        assert_eq!(parse_date("2026", "%Q").unwrap_err(), MotifInconnu);
        assert_eq!(parse_date("2026-11-05", "%Y-%m").unwrap_err(), TropLong);
        assert_eq!(parse_date("2026-11", "%Y-%m").unwrap_err(), Insuffisant);
    }

    #[test]
    fn espaces_dans_le_motif() {
        let d = parse_date("2026  11 05", "%Y %m %d").unwrap();
        assert_eq!(d.to_string(), "2026-11-05");
        let d = parse_date("2026/11/05", "%Y/%m/%d").unwrap();
        assert_eq!(d.ordinal(), 309);
    }

    #[test]
    fn fraction_facultative_et_decalage() {
        let t = Horodate::parse_from_str("2026-11-25 12:34:56.5 +0100", "%Y-%m-%d %H:%M:%S%.f %z")
            .unwrap();
        assert_eq!(format!("{t:?}"), "2026-11-25T11:34:56.500Z");
        let e = Horodate::parse_from_str("2026-11-25 12:34:56", "%Y-%m-%d %H:%M:%S").unwrap_err();
        assert_eq!(e, Insuffisant);
    }
}

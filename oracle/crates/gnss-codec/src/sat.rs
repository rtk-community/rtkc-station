//! Satellites, signaux et fréquences.

pub use crate::msm::Constellation as Sys;
use serde::{Deserialize, Serialize};
use std::fmt;

/// Vitesse de la lumière (m/s).
pub const C: f64 = 299_792_458.0;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord, Serialize, Deserialize)]
pub struct Sat {
    pub sys: Sys,
    pub prn: u8,
}

impl Sat {
    pub const fn new(sys: Sys, prn: u8) -> Self {
        Sat { sys, prn }
    }

    /// Lettre RINEX du système.
    pub fn letter(&self) -> char {
        sys_letter(self.sys)
    }

    /// Identifiant RINEX (« G05 », « E11 »…).
    pub fn parse(s: &str) -> Option<Sat> {
        let mut c = s.chars();
        let sys = sys_from_letter(c.next()?)?;
        let prn: u8 = c.as_str().trim().parse().ok()?;
        (prn > 0).then_some(Sat { sys, prn })
    }
}

impl fmt::Display for Sat {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}{:02}", self.letter(), self.prn)
    }
}

pub fn sys_letter(sys: Sys) -> char {
    match sys {
        Sys::Gps => 'G',
        Sys::Glonass => 'R',
        Sys::Galileo => 'E',
        Sys::Beidou => 'C',
        Sys::Qzss => 'J',
        Sys::Sbas => 'S',
        Sys::Navic => 'I',
    }
}

pub fn sys_from_letter(c: char) -> Option<Sys> {
    Some(match c {
        'G' => Sys::Gps,
        'R' => Sys::Glonass,
        'E' => Sys::Galileo,
        'C' => Sys::Beidou,
        'J' => Sys::Qzss,
        'S' => Sys::Sbas,
        'I' => Sys::Navic,
        _ => return None,
    })
}

/// Signal au sens RINEX 3 : bande (chiffre) et attribut (lettre), par exemple `1C`, `2W`, `5Q`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord, Serialize, Deserialize)]
pub struct Signal {
    pub band: u8,
    pub attr: char,
}

impl Signal {
    pub const fn new(band: u8, attr: char) -> Self {
        Signal { band, attr }
    }

    pub fn parse(s: &str) -> Option<Signal> {
        let s = s.trim();
        let s = s.strip_prefix(['L', 'C', 'D', 'S']).unwrap_or(s);
        let mut c = s.chars();
        let band = c.next()?.to_digit(10)? as u8;
        let attr = c.next()?;
        Some(Signal { band, attr })
    }
}

impl fmt::Display for Signal {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}{}", self.band, self.attr)
    }
}

/// Fréquence porteuse (Hz) d'une bande ; GLONASS FDMA demande le numéro de canal k (−7…+6).
pub fn frequency(sys: Sys, band: u8, glo_channel: Option<i8>) -> Option<f64> {
    let f = match (sys, band) {
        (Sys::Gps | Sys::Qzss | Sys::Sbas, 1) => 1_575.42e6,
        (Sys::Gps | Sys::Qzss, 2) => 1_227.60e6,
        (Sys::Gps | Sys::Qzss | Sys::Sbas, 5) => 1_176.45e6,
        (Sys::Qzss, 6) => 1_278.75e6,
        (Sys::Glonass, 1) => 1_602.0e6 + glo_channel? as f64 * 562.5e3,
        (Sys::Glonass, 2) => 1_246.0e6 + glo_channel? as f64 * 437.5e3,
        (Sys::Glonass, 3) => 1_202.025e6,
        (Sys::Glonass, 4) => 1_600.995e6,
        (Sys::Glonass, 6) => 1_248.06e6,
        (Sys::Galileo, 1) => 1_575.42e6,
        (Sys::Galileo, 5) => 1_176.45e6,
        (Sys::Galileo, 6) => 1_278.75e6,
        (Sys::Galileo, 7) => 1_207.14e6,
        (Sys::Galileo, 8) => 1_191.795e6,
        (Sys::Beidou, 1) => 1_575.42e6,
        (Sys::Beidou, 2) => 1_561.098e6,
        (Sys::Beidou, 5) => 1_176.45e6,
        (Sys::Beidou, 6) => 1_268.52e6,
        (Sys::Beidou, 7) => 1_207.14e6,
        (Sys::Beidou, 8) => 1_191.795e6,
        (Sys::Navic, 5) => 1_176.45e6,
        (Sys::Navic, 9) => 2_492.028e6,
        _ => return None,
    };
    Some(f)
}

/// Longueur d'onde (m).
pub fn wavelength(sys: Sys, band: u8, glo_channel: Option<i8>) -> Option<f64> {
    frequency(sys, band, glo_channel).map(|f| C / f)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn identifiants() {
        assert_eq!(Sat::parse("G05"), Some(Sat::new(Sys::Gps, 5)));
        assert_eq!(Sat::new(Sys::Galileo, 11).to_string(), "E11");
        assert_eq!(Signal::parse("L2W"), Some(Signal::new(2, 'W')));
        assert_eq!(Signal::parse("5Q").unwrap().to_string(), "5Q");
    }

    #[test]
    fn frequences() {
        assert_eq!(frequency(Sys::Gps, 1, None), Some(1_575.42e6));
        assert_eq!(frequency(Sys::Glonass, 1, Some(-7)), Some(1_598.062_5e6));
        assert_eq!(frequency(Sys::Glonass, 2, Some(6)), Some(1_248.625e6));
        assert_eq!(frequency(Sys::Glonass, 1, None), None);
        assert!((wavelength(Sys::Gps, 1, None).unwrap() - 0.190_293_672_798).abs() < 1e-9);
        assert_eq!(frequency(Sys::Beidou, 2, None), Some(1_561.098e6));
    }
}

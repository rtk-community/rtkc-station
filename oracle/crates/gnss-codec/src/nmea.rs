//! Phrases NMEA GGA : construction (pour annoncer une position au caster) et lecture.

use serde::{Deserialize, Serialize};

fn checksum(body: &str) -> u8 {
    body.bytes().fold(0u8, |acc, b| acc ^ b)
}

/// Construit une phrase $GPGGA avec la position donnée (degrés, mètres) et l'heure UTC.
pub fn build_gga(lat: f64, lon: f64, alt_m: f64, utc_hms: (u32, u32, f64)) -> String {
    build_gga_full(&GgaFields {
        lat,
        lon,
        alt_m,
        utc_hms,
        quality: 1,
        nsats: 12,
        hdop: 1.0,
        diff_age_s: None,
    })
}

/// Champs d'une trame GGA à construire.
#[derive(Debug, Clone, Copy)]
pub struct GgaFields {
    pub lat: f64,
    pub lon: f64,
    pub alt_m: f64,
    pub utc_hms: (u32, u32, f64),
    /// 0 invalide, 1 GNSS, 2 DGNSS, 4 RTK fixe, 5 RTK flottant.
    pub quality: u8,
    pub nsats: u8,
    pub hdop: f64,
    pub diff_age_s: Option<f64>,
}

/// Trame GGA complète, somme de contrôle comprise.
pub fn build_gga_full(g: &GgaFields) -> String {
    let (h, m, s) = g.utc_hms;
    // Minutes arrondies à la précision écrite avant de séparer les degrés : 43° 59,99999999′
    // s'écrit 44° 00,0000000′, jamais « 4360.0000000 ».
    let split = |abs_deg: f64| {
        let total_min = (abs_deg * 60.0 * 1e7).round() / 1e7;
        let deg = (total_min / 60.0).floor();
        (deg, total_min - deg * 60.0)
    };
    let (lat_deg, lat_min) = split(g.lat.abs());
    let (lon_deg, lon_min) = split(g.lon.abs());
    let (age, station) = match g.diff_age_s {
        Some(a) => (format!("{a:.1}"), "0000"),
        None => (String::new(), ""),
    };
    let body = format!(
        "GPGGA,{h:02}{m:02}{s:05.2},{:02}{:010.7},{},{:03}{:010.7},{},{},{:02},{:.1},{:.3},M,0.0,M,{age},{station}",
        lat_deg as u32,
        lat_min,
        if g.lat >= 0.0 { 'N' } else { 'S' },
        lon_deg as u32,
        lon_min,
        if g.lon >= 0.0 { 'E' } else { 'W' },
        g.quality,
        g.nsats,
        g.hdop,
        g.alt_m,
    );
    format!("${body}*{:02X}\r\n", checksum(&body))
}

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct Gga {
    pub lat: f64,
    pub lon: f64,
    /// 0 invalide, 1 GNSS, 2 DGNSS, 4 RTK fixe, 5 RTK flottant…
    pub quality: u8,
    pub satellites: u8,
    pub hdop: Option<f64>,
    pub alt_m: Option<f64>,
}

/// Lit une phrase GGA de n'importe quel talker ($GP, $GN, $GA…). Somme de contrôle vérifiée si présente.
pub fn parse_gga(line: &str) -> Option<Gga> {
    let line = line.trim();
    let body = line.strip_prefix('$')?;
    let (body, cs) = match body.split_once('*') {
        Some((b, c)) => (b, Some(c)),
        None => (body, None),
    };
    if let Some(cs) = cs {
        if u8::from_str_radix(cs.get(..2)?, 16).ok()? != checksum(body) {
            return None;
        }
    }
    let f: Vec<&str> = body.split(',').collect();
    if f.len() < 10 || !f[0].ends_with("GGA") {
        return None;
    }
    let dm = |v: &str, deg_len: usize| -> Option<f64> {
        // Champ reçu du réseau : découpe par octets sur de l'ASCII seulement (un caractère
        // multi-octet faisait paniquer la découpe, audit du 8/11).
        if !v.is_ascii() || v.len() < deg_len + 2 {
            return None;
        }
        // Chiffres et point seulement : `parse` accepte aussi « inf », « nan », un signe ou un
        // exposant, qui donnaient une position infinie, NaN ou hors du globe.
        if !v.bytes().all(|c| c.is_ascii_digit() || c == b'.') {
            return None;
        }
        let d: f64 = v[..deg_len].parse().ok()?;
        let m: f64 = v[deg_len..].parse().ok()?;
        (m < 60.0).then_some(d + m / 60.0)
    };
    let mut lat = dm(f[2], 2)?;
    if f[3] == "S" {
        lat = -lat;
    }
    let mut lon = dm(f[4], 3)?;
    if f[5] == "W" {
        lon = -lon;
    }
    if lat.abs() > 90.0 || lon.abs() > 180.0 {
        return None;
    }
    Some(Gga {
        lat,
        lon,
        quality: f[6].parse().unwrap_or(0),
        satellites: f[7].parse().unwrap_or(0),
        hdop: f[8].parse().ok().filter(|v: &f64| v.is_finite()),
        alt_m: f[9].parse().ok().filter(|v: &f64| v.is_finite()),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Position non finie ou hors du globe, somme de contrôle juste : refusée (audit du 10/11 ;
    /// « 48inf » donnait une latitude infinie, « 99 » degrés passait tel quel).
    #[test]
    fn gga_position_non_finie_ou_hors_globe_refusee() {
        for (lat, lon) in [
            ("48inf", "01131.000"),
            ("48nan", "01131.000"),
            ("4807.038", "011inf"),
            ("4807.038", "011NaN"),
            ("48infinity", "01131.000"),
            ("481e99", "01131.000"),
            ("-807.038", "01131.000"),
            ("9907.038", "01131.000"),
            ("4807.038", "18131.000"),
            ("4875.000", "01131.000"),
            ("4807.038", "01199.000"),
        ] {
            let body = format!("GPGGA,123519,{lat},N,{lon},E,1,08,0.9,545.4,M,46.9,M,,");
            let line = format!("${body}*{:02X}", checksum(&body));
            assert!(parse_gga(&line).is_none(), "{line}");
        }
        // HDOP et altitude non finis : absents plutôt que NaN.
        let body = "GPGGA,123519,4807.038,N,01131.000,E,1,08,nan,inf,M,46.9,M,,";
        let g = parse_gga(&format!("${body}*{:02X}", checksum(body))).unwrap();
        assert_eq!((g.hdop, g.alt_m), (None, None));
        // Minutes qui s'arrondissent à 60 : le degré est incrémenté, la phrase reste lisible.
        let s = build_gga(43.999_999_999_9, -4.999_999_999_9, 0.0, (0, 0, 0.0));
        assert!(s.contains(",4400.0000000,N,00500.0000000,W,"), "{s}");
        assert!(parse_gga(&s).is_some());
        // Les bornes restent admises.
        let body = "GPGGA,123519,9000.000,S,18000.000,W,1,08,0.9,545.4,M,46.9,M,,";
        let g = parse_gga(&format!("${body}*{:02X}", checksum(body))).unwrap();
        assert_eq!((g.lat, g.lon), (-90.0, -180.0));
    }

    /// Champ non ASCII avec une somme de contrôle juste : refusé, jamais de panique (audit du 8/11).
    #[test]
    fn gga_non_ascii_refusee() {
        for body in [
            "GPGGA,123519,1é07.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,",
            "GPGGA,123519,4807.038,N,0113é.000,E,1,08,0.9,545.4,M,46.9,M,,",
        ] {
            let line = format!("${body}*{:02X}", checksum(body));
            assert!(parse_gga(&line).is_none(), "{line}");
        }
    }

    #[test]
    fn construction_puis_lecture() {
        let s = build_gga(43.949_317, -4.805_528, 87.3, (9, 5, 3.0));
        assert!(s.starts_with("$GPGGA,090503.00,4356.95902"));
        let g = parse_gga(&s).unwrap();
        assert!((g.lat - 43.949_317).abs() < 1e-7);
        assert!((g.lon + 4.805_528).abs() < 1e-7);
        assert_eq!(g.quality, 1);
    }

    #[test]
    fn phrase_reelle_et_somme_fausse() {
        let g =
            parse_gga("$GPGGA,123519,4807.038,N,01131.000,E,4,08,0.9,545.4,M,46.9,M,,*42").unwrap();
        assert!((g.lat - 48.1173).abs() < 1e-4);
        assert_eq!(g.quality, 4);
        assert!(
            parse_gga("$GPGGA,123519,4807.038,N,01131.000,E,4,08,0.9,545.4,M,46.9,M,,*00")
                .is_none()
        );
    }
}

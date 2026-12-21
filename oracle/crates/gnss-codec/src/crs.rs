//! Messages RTCM 1300 (Service CRS) et 1302 (RTCM CRS) : le repère de coordonnées annoncé par un
//! service. Les fournisseurs SSR d'IGS les émettent (« IGS20 ») ; le hub s'en sert pour vérifier le
//! repère qu'il suppose au lieu de le deviner.
//!
//! Champs (RTCM 10403.3, amendement 2) : 1300 = DF562 compteur (5 bits), DF563 nom (8 bits par
//! caractère), DF564 époque des coordonnées (16 bits, 0,01 an ; 0 = non indiquée). 1302 = DF565
//! compteur, DF566 nom, DF567 ancrage (0 global, 1 lié à une plaque), DF149 plaque (5 bits), puis
//! des liens vers des bases de données, ignorés ici (contenus incohérents constatés dans des flux
//! réels). Les noms sont souvent complétés par des octets nuls : ils sont retirés.

use crate::bits::BitReader;

pub mod transfo;

pub const MSG_SERVICE_CRS: u16 = 1300;
pub const MSG_RTCM_CRS: u16 = 1302;

/// Repère annoncé par un service.
#[derive(Debug, Clone, PartialEq)]
pub struct AnnouncedCrs {
    /// 1300 ou 1302.
    pub msg_type: u16,
    /// Nom du repère, sans les octets nuls ni les espaces de bord.
    pub name: String,
    /// 1300 : époque des coordonnées, valeur brute en centièmes d'année (None si 0).
    pub coord_epoch_raw: Option<u16>,
    /// 1302 : repère lié à une plaque (vrai) ou global (faux).
    pub plate_fixed: Option<bool>,
    /// 1302 : numéro de plaque (0 si global).
    pub plate: Option<u8>,
}

fn read_name(r: &mut BitReader) -> Option<String> {
    let n = r.u(5)? as usize;
    let mut bytes = Vec::with_capacity(n);
    for _ in 0..n {
        bytes.push(r.u(8)? as u8);
    }
    let s: String = bytes
        .into_iter()
        .filter(|&b| b != 0)
        .map(|b| {
            if b.is_ascii_graphic() || b == b' ' {
                b as char
            } else {
                '?'
            }
        })
        .collect();
    Some(s.trim().to_string())
}

/// Décode une charge utile 1300 ou 1302 (sans tramage).
pub fn decode_crs(payload: &[u8]) -> Option<AnnouncedCrs> {
    let mut r = BitReader::new(payload);
    let msg_type = r.u(12)? as u16;
    match msg_type {
        MSG_SERVICE_CRS => {
            let name = read_name(&mut r)?;
            let ce = r.u(16)? as u16;
            Some(AnnouncedCrs {
                msg_type,
                name,
                coord_epoch_raw: (ce != 0).then_some(ce),
                plate_fixed: None,
                plate: None,
            })
        }
        MSG_RTCM_CRS => {
            let name = read_name(&mut r)?;
            let plate_fixed = r.bool()?;
            let plate = r.u(5)? as u8;
            Some(AnnouncedCrs {
                msg_type,
                name,
                coord_epoch_raw: None,
                plate_fixed: Some(plate_fixed),
                plate: Some(plate),
            })
        }
        _ => None,
    }
}

/// Charge utile 1300 (Service CRS) : nom (31 caractères au plus), époque brute (0 = non indiquée).
pub fn encode_service_crs(name: &str, coord_epoch_raw: u16) -> Vec<u8> {
    let b: Vec<u8> = name.bytes().take(31).collect();
    let mut w = crate::bits::BitWriter::new();
    w.u(MSG_SERVICE_CRS as u64, 12);
    w.u(b.len() as u64, 5);
    for c in b {
        w.u(c as u64, 8);
    }
    w.u(coord_epoch_raw as u64, 16);
    w.into_bytes()
}

/// Famille de repère reconnue dans un nom annoncé.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CrsFamily {
    /// IGS20, IGb20, ITRF2020.
    Itrf2020,
    /// IGS14, IGb14, ITRF2014.
    Itrf2014,
    /// ETRF/ETRS89 et réalisations nationales (RGF93…).
    Etrs89,
    /// Nom non reconnu.
    Unknown,
}

/// Classe un nom de repère annoncé.
pub fn crs_family(name: &str) -> CrsFamily {
    let n: String = name
        .to_ascii_uppercase()
        .chars()
        .filter(|c| c.is_ascii_alphanumeric())
        .collect();
    if n.contains("IGS20") || n.contains("IGB20") || n.contains("ITRF2020") {
        CrsFamily::Itrf2020
    } else if n.contains("IGS14") || n.contains("IGB14") || n.contains("ITRF2014") {
        CrsFamily::Itrf2014
    } else if n.contains("ETRF") || n.contains("ETRS") || n.contains("RGF93") {
        CrsFamily::Etrs89
    } else {
        CrsFamily::Unknown
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn hex(h: &str) -> Vec<u8> {
        (0..h.len())
            .step_by(2)
            .map(|i| u8::from_str_radix(&h[i..i + 2], 16).unwrap())
            .collect()
    }

    /// Charges utiles relevées dans un enregistrement public du flux IGS (corpus d’un agent).
    #[test]
    fn flux_igs_annonce_igs20() {
        let p1302 = hex(concat!(
            "516fa4a3a999180000000000000000000000000000000000000000000000000000",
            "009254d3cb9254d3cb80"
        ));
        let c = decode_crs(&p1302).unwrap();
        assert_eq!(c.msg_type, 1302);
        assert_eq!(c.name, "IGS20");
        assert_eq!(c.plate_fixed, Some(false));
        assert_eq!(c.plate, Some(0));
        assert_eq!(crs_family(&c.name), CrsFamily::Itrf2020);
    }

    #[test]
    fn service_crs_et_familles() {
        // 1300 construit : nom « ITRF2014 », époque 0.
        let mut w = crate::bits::BitWriter::new();
        w.u(1300, 12);
        w.u(8, 5);
        for b in b"ITRF2014" {
            w.u(*b as u64, 8);
        }
        w.u(0, 16);
        let c = decode_crs(&w.into_bytes()).unwrap();
        assert_eq!(c.name, "ITRF2014");
        assert_eq!(c.coord_epoch_raw, None);
        assert_eq!(crs_family(&c.name), CrsFamily::Itrf2014);
        assert_eq!(crs_family("ETRF2000"), CrsFamily::Etrs89);
        assert_eq!(crs_family("IGb20"), CrsFamily::Itrf2020);
        assert_eq!(crs_family("WGS84"), CrsFamily::Unknown);
        assert!(decode_crs(&[0x3e, 0xd0]).is_none());
        let e = decode_crs(&encode_service_crs("IGS20", 2025)).unwrap();
        assert_eq!((e.name.as_str(), e.coord_epoch_raw), ("IGS20", Some(2025)));
    }
}

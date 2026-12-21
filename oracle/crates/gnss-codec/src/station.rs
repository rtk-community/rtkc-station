//! Messages de description de station : 1005/1006 (position de l'ARP) et 1033 (matériel).

use crate::bits::{BitReader, BitWriter};
use serde::{Deserialize, Serialize};

/// Position de la station de référence (1005, ou 1006 avec hauteur d'antenne).
#[derive(Debug, Clone, Copy, PartialEq, Default, Serialize, Deserialize)]
pub struct StationPosition {
    pub msg_type: u16,
    pub station_id: u16,
    pub itrf_year: u8,
    pub gps: bool,
    pub glonass: bool,
    pub galileo: bool,
    /// DF141 : station calculée (base virtuelle), pas une antenne physique.
    #[serde(default)]
    pub non_physical: bool,
    /// DF142 : oscillateur unique (toutes les observations mesurées au même instant).
    #[serde(default)]
    pub single_oscillator: bool,
    /// DF364 : indicateur de quart de cycle (0 : non précisé ; 1 : phases corrigées ; 2 : non corrigées).
    #[serde(default)]
    pub quarter_cycle: u8,
    /// ECEF de l'ARP, en mètres.
    pub x: f64,
    pub y: f64,
    pub z: f64,
    /// Hauteur d'antenne (1006 seulement), en mètres.
    pub antenna_height: Option<f64>,
}

fn to_units(v: f64) -> i64 {
    (v * 10_000.0).round() as i64
}

/// Hauteur d'antenne maximale représentable (DF028 : 16 bits de 0,1 mm).
pub const MAX_ANTENNA_HEIGHT_M: f64 = 6.5535;

/// Décode une charge utile 1005 ou 1006.
pub fn decode_1005(payload: &[u8]) -> Option<StationPosition> {
    let mut r = BitReader::new(payload);
    let msg_type = r.u(12)? as u16;
    if msg_type != 1005 && msg_type != 1006 {
        return None;
    }
    let station_id = r.u(12)? as u16;
    let itrf_year = r.u(6)? as u8;
    let gps = r.bool()?;
    let glonass = r.bool()?;
    let galileo = r.bool()?;
    let non_physical = r.bool()?; // DF141
    let x = r.i(38)? as f64 * 1e-4;
    let single_oscillator = r.bool()?; // DF142
    r.skip(1)?; // DF001 réservé
    let y = r.i(38)? as f64 * 1e-4;
    let quarter_cycle = r.u(2)? as u8; // DF364
    let z = r.i(38)? as f64 * 1e-4;
    let antenna_height = if msg_type == 1006 {
        Some(r.u(16)? as f64 * 1e-4)
    } else {
        None
    };
    Some(StationPosition {
        msg_type,
        station_id,
        itrf_year,
        gps,
        glonass,
        galileo,
        non_physical,
        single_oscillator,
        quarter_cycle,
        x,
        y,
        z,
        antenna_height,
    })
}

/// Encode une charge utile 1005 (ou 1006 si `antenna_height` est fourni).
pub fn encode_1005(p: &StationPosition) -> Vec<u8> {
    let mut w = BitWriter::new();
    let t = if p.antenna_height.is_some() {
        1006
    } else {
        1005
    };
    w.u(t, 12);
    w.u(p.station_id as u64, 12);
    w.u(p.itrf_year as u64, 6);
    w.bool(p.gps);
    w.bool(p.glonass);
    w.bool(p.galileo);
    w.bool(p.non_physical);
    w.i(to_units(p.x), 38);
    w.bool(p.single_oscillator);
    w.u(0, 1);
    w.i(to_units(p.y), 38);
    w.u((p.quarter_cycle & 0x03) as u64, 2);
    w.i(to_units(p.z), 38);
    if let Some(h) = p.antenna_height {
        // Borné plutôt que replié : 7 m deviendraient 0,45 m sur 16 bits.
        w.u(to_units(h).clamp(0, 0xFFFF) as u64, 16);
    }
    w.into_bytes()
}

/// Réécrit la position d'une charge 1005/1006 existante en conservant ses autres champs (drapeaux
/// DF141, DF142, DF364 et hauteur d'antenne compris).
pub fn rewrite_1005(payload: &[u8], x: f64, y: f64, z: f64) -> Option<Vec<u8>> {
    let mut p = decode_1005(payload)?;
    p.x = x;
    p.y = y;
    p.z = z;
    Some(encode_1005(&p))
}

/// Description du matériel de la station (1033).
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
pub struct ReceiverInfo {
    pub station_id: u16,
    pub antenna: String,
    pub antenna_setup_id: u8,
    pub antenna_serial: String,
    pub receiver: String,
    pub firmware: String,
    pub receiver_serial: String,
}

fn rtcm_string(r: &mut BitReader) -> Option<String> {
    let n = r.u(8)? as usize;
    let b = r.bytes(n)?;
    Some(String::from_utf8_lossy(&b).trim().to_string())
}

pub fn decode_1033(payload: &[u8]) -> Option<ReceiverInfo> {
    let mut r = BitReader::new(payload);
    if r.u(12)? != 1033 {
        return None;
    }
    let station_id = r.u(12)? as u16;
    let antenna = rtcm_string(&mut r)?;
    let antenna_setup_id = r.u(8)? as u8;
    let antenna_serial = rtcm_string(&mut r)?;
    let receiver = rtcm_string(&mut r)?;
    let firmware = rtcm_string(&mut r)?;
    let receiver_serial = rtcm_string(&mut r)?;
    Some(ReceiverInfo {
        station_id,
        antenna,
        antenna_setup_id,
        antenna_serial,
        receiver,
        firmware,
        receiver_serial,
    })
}

pub fn encode_1033(i: &ReceiverInfo) -> Vec<u8> {
    let mut w = BitWriter::new();
    let put = |w: &mut BitWriter, s: &str| {
        let b = &s.as_bytes()[..s.len().min(31)];
        w.u(b.len() as u64, 8);
        for &c in b {
            w.u(c as u64, 8);
        }
    };
    w.u(1033, 12);
    w.u(i.station_id as u64, 12);
    put(&mut w, &i.antenna);
    w.u(i.antenna_setup_id as u64, 8);
    put(&mut w, &i.antenna_serial);
    put(&mut w, &i.receiver);
    put(&mut w, &i.firmware);
    put(&mut w, &i.receiver_serial);
    w.into_bytes()
}

/// Biais code-phase GLONASS (1230) : indicateur d'alignement (DF421) et biais L1 C/A, L1 P,
/// L2 C/A, L2 P (m) présents selon le masque DF422.
#[derive(Debug, Clone, PartialEq, Default, Serialize, Deserialize)]
pub struct GlonassBias {
    pub station_id: u16,
    /// Pseudodistances et phases alignées par le récepteur (les biais donnés, s'il y en a, sont
    /// ceux déjà appliqués).
    pub aligned: bool,
    pub l1ca: Option<f64>,
    pub l1p: Option<f64>,
    pub l2ca: Option<f64>,
    pub l2p: Option<f64>,
}

pub fn decode_1230(payload: &[u8]) -> Option<GlonassBias> {
    let mut r = BitReader::new(payload);
    if r.u(12)? != 1230 {
        return None;
    }
    let station_id = r.u(12)? as u16;
    let aligned = r.bool()?;
    r.u(3)?;
    let mask = r.u(4)?;
    let mut out = GlonassBias {
        station_id,
        aligned,
        ..Default::default()
    };
    for (bit, slot) in [
        (0, &mut out.l1ca),
        (1, &mut out.l1p),
        (2, &mut out.l2ca),
        (3, &mut out.l2p),
    ] {
        if mask & (1 << bit) != 0 {
            *slot = Some(r.i(16)? as f64 * 0.02);
        }
    }
    Some(out)
}

/// Encode une charge 1230. Un récepteur aux observations alignées et sans biais connu émet
/// `aligned = true` sans aucun champ de biais (masque nul), comme le font les u-blox F9/X20.
pub fn encode_1230(b: &GlonassBias) -> Vec<u8> {
    let mut w = BitWriter::new();
    w.u(1230, 12);
    w.u(b.station_id as u64, 12);
    w.bool(b.aligned);
    w.u(0, 3);
    let fields = [b.l1ca, b.l1p, b.l2ca, b.l2p];
    let mask = fields
        .iter()
        .enumerate()
        .filter(|(_, v)| v.is_some())
        .fold(0u64, |m, (i, _)| m | (1 << i));
    w.u(mask, 4);
    for v in fields.into_iter().flatten() {
        w.i((v / 0.02).round().clamp(-32768.0, 32767.0) as i64, 16);
    }
    w.into_bytes()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn biais_glonass_1230() {
        let aligned = GlonassBias {
            station_id: 1234,
            aligned: true,
            ..Default::default()
        };
        let p = encode_1230(&aligned);
        assert_eq!(p.len(), 4);
        assert_eq!(decode_1230(&p).unwrap(), aligned);
        let with = GlonassBias {
            station_id: 7,
            aligned: false,
            l1ca: Some(0.5),
            l1p: None,
            l2ca: Some(-1.26),
            l2p: Some(0.0),
        };
        let d = decode_1230(&encode_1230(&with)).unwrap();
        assert_eq!((d.station_id, d.aligned), (7, false));
        assert!((d.l1ca.unwrap() - 0.5).abs() < 1e-9 && d.l1p.is_none());
        assert!((d.l2ca.unwrap() + 1.26).abs() < 1e-9 && d.l2p == Some(0.0));
        assert!(decode_1230(&encode_1005(&StationPosition::default())).is_none());
    }

    #[test]
    fn aller_retour_1005_1006() {
        let p = StationPosition {
            msg_type: 1006,
            station_id: 2003,
            itrf_year: 0,
            gps: true,
            glonass: true,
            galileo: true,
            x: 4_627_851.765_2,
            y: 119_640.071_1,
            z: 4_372_993.526_3,
            antenna_height: Some(1.2345),
            ..Default::default()
        };
        let enc = encode_1005(&p);
        let d = decode_1005(&enc).unwrap();
        assert_eq!(d.msg_type, 1006);
        assert_eq!(d.station_id, 2003);
        assert!((d.x - p.x).abs() < 1e-4 && (d.y - p.y).abs() < 1e-4 && (d.z - p.z).abs() < 1e-4);
        assert!((d.antenna_height.unwrap() - 1.2345).abs() < 1e-4);

        let mut p5 = p;
        p5.antenna_height = None;
        let d5 = decode_1005(&encode_1005(&p5)).unwrap();
        assert_eq!(d5.msg_type, 1005);
        assert!((d5.z - p.z).abs() < 1e-4);
        // Coordonnée négative (hémisphère ouest).
        p5.y = -1_234_567.890_1;
        assert!((decode_1005(&encode_1005(&p5)).unwrap().y - p5.y).abs() < 1e-4);
    }

    #[test]
    fn reecriture_position() {
        let p = StationPosition {
            msg_type: 1005,
            station_id: 7,
            itrf_year: 0,
            gps: true,
            glonass: false,
            galileo: true,
            x: 1.0,
            y: 2.0,
            z: 3.0,
            antenna_height: None,
            ..Default::default()
        };
        let out = rewrite_1005(&encode_1005(&p), 10.0, 20.0, 30.0).unwrap();
        let d = decode_1005(&out).unwrap();
        assert_eq!((d.station_id, d.galileo, d.glonass), (7, true, false));
        assert!((d.x - 10.0).abs() < 1e-6 && (d.z - 30.0).abs() < 1e-6);
    }

    /// La réécriture garde les drapeaux du récepteur (DF141, DF142, DF364) ; une hauteur d'antenne
    /// hors domaine est bornée, jamais repliée sur 16 bits.
    #[test]
    fn reecriture_garde_les_drapeaux_et_borne_la_hauteur() {
        let p = StationPosition {
            msg_type: 1005,
            station_id: 12,
            gps: true,
            non_physical: true,
            single_oscillator: true,
            quarter_cycle: 1,
            x: 4_627_851.0,
            y: 119_640.0,
            z: 4_372_993.0,
            ..Default::default()
        };
        let d = decode_1005(&rewrite_1005(&encode_1005(&p), 1.0, 2.0, 3.0).unwrap()).unwrap();
        assert_eq!(
            (d.non_physical, d.single_oscillator, d.quarter_cycle),
            (true, true, 1)
        );
        assert!((d.y - 2.0).abs() < 1e-6);

        let mut h = p;
        h.antenna_height = Some(7.0);
        let d = decode_1005(&encode_1005(&h)).unwrap();
        assert!((d.antenna_height.unwrap() - MAX_ANTENNA_HEIGHT_M).abs() < 1e-9);
        h.antenna_height = Some(-0.2);
        assert_eq!(
            decode_1005(&encode_1005(&h)).unwrap().antenna_height,
            Some(0.0)
        );
    }

    #[test]
    fn aller_retour_1033() {
        let i = ReceiverInfo {
            station_id: 12,
            antenna: "SEPCHOKE_B3E6   NONE".into(),
            antenna_setup_id: 0,
            antenna_serial: "5123".into(),
            receiver: "SEPT MOSAIC-X5".into(),
            firmware: "4.14.4".into(),
            receiver_serial: "3912345".into(),
        };
        assert_eq!(decode_1033(&encode_1033(&i)).unwrap(), i);
    }
}

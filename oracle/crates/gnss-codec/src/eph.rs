//! Messages d'éphémérides RTCM 3 (1019 GPS, 1020 GLONASS, 1041 NavIC, 1042 BeiDou, 1044 QZSS,
//! 1045/1046 Galileo F/NAV et I/NAV) : identité du satellite et numéro de publication, pour
//! dédoublonner et rediffuser les éphémérides d'un réseau de bases.

use crate::bits::BitReader;

/// Types RTCM 3 qui portent une éphéméride.
pub const EPHEMERIS_TYPES: [u16; 7] = [1019, 1020, 1041, 1042, 1044, 1045, 1046];

pub fn is_ephemeris(msg_type: u16) -> bool {
    EPHEMERIS_TYPES.contains(&msg_type)
}

/// Identité d'une éphéméride : système (lettre RINEX), numéro de satellite, et numéro de
/// publication (IODE, IODnav, t_b…) qui change à chaque nouvelle éphéméride du satellite.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct EphId {
    pub msg_type: u16,
    pub sys: char,
    pub prn: u8,
    pub issue: u32,
}

/// Durée de validité usuelle d'une éphéméride, en secondes (GLONASS : 30 min ; les autres :
/// fenêtre d'ajustement de 2 à 4 h).
pub fn validity_s(msg_type: u16) -> u64 {
    match msg_type {
        1020 => 30 * 60,
        _ => 4 * 3600,
    }
}

/// Lit l'identité d'une éphéméride dans la charge utile d'un message RTCM 3.
pub fn ephemeris_id(payload: &[u8]) -> Option<EphId> {
    let mut r = BitReader::new(payload);
    let msg_type = r.u(12)? as u16;
    let (sys, prn, issue) = match msg_type {
        1019 => {
            // DF009 PRN (6), DF076 semaine (10), DF077 URA (4), DF078 code L2 (2),
            // DF079 IDOT (14), DF071 IODE (8).
            let prn = r.u(6)? as u8;
            r.skip(10 + 4 + 2 + 14)?;
            ('G', prn, r.u(8)? as u32)
        }
        1020 => {
            // DF038 numéro (6), DF040 canal (5), DF104 (1), DF105 (1), DF106 P1 (2), DF107 t_k
            // (12 : 5 h + 6 min + 1 pour 30 s), DF108 Bn (1), DF109 P2 (1), puis DF110 t_b (7).
            // (Audit du 8/11 : t_k était compté sur 5 bits, t_b lu dans t_k.)
            let prn = r.u(6)? as u8;
            r.skip(5 + 1 + 1 + 2 + 12 + 1 + 1)?;
            ('R', prn, r.u(7)? as u32)
        }
        1041 => {
            // DF516 satellite (6), DF517 semaine (10), DF518 a_f0 (22), DF519 a_f1 (16),
            // DF520 a_f2 (8), DF521 URA (4), DF522 t_oc (16), DF523 Δn (22), DF524 IODEC (8).
            let prn = r.u(6)? as u8;
            r.skip(10 + 22 + 16 + 8 + 4 + 16 + 22)?;
            ('I', prn, r.u(8)? as u32)
        }
        1042 => {
            // DF488 satellite (6), DF489 semaine (13), DF490 URAI (4), DF491 IDOT (14),
            // DF492 AODE (5), DF493 t_oc (17), DF494 a2 (11), DF495 a1 (22), DF496 a0 (24),
            // DF497 AODC (5), DF498 C_rs (18), DF499 Δn (16), DF500 M0 (32), DF501 C_uc (18),
            // DF502 e (32), DF503 C_us (18), DF504 √A (32), DF505 t_oe (17).
            let prn = r.u(6)? as u8;
            r.skip(13 + 4 + 14)?;
            let aode = r.u(5)? as u32;
            r.skip(17 + 11 + 22 + 24 + 5 + 18 + 16 + 32 + 18 + 32 + 18 + 32)?;
            let toe = r.u(17)? as u32;
            ('C', prn, (toe << 5) | aode)
        }
        1044 => {
            // DF429 satellite (4), DF430 t_oc (16), DF431 a_f2 (8), DF432 a_f1 (16), DF433 a_f0
            // (22), DF434 IODE (8).
            let prn = r.u(4)? as u8;
            r.skip(16 + 8 + 16 + 22)?;
            ('J', prn, r.u(8)? as u32)
        }
        1045 | 1046 => {
            // DF252 satellite (6), DF289 semaine (12), DF290 IODnav (10).
            let prn = r.u(6)? as u8;
            r.skip(12)?;
            ('E', prn, r.u(10)? as u32)
        }
        _ => return None,
    };
    Some(EphId {
        msg_type,
        sys,
        prn,
        issue,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::bits::BitWriter;

    #[test]
    fn identite_gps_galileo_glonass() {
        let mut w = BitWriter::new();
        w.u(1019, 12);
        w.u(7, 6); // PRN
        w.u(2300, 10);
        w.u(0, 4);
        w.u(1, 2);
        w.u(0, 14);
        w.u(0x5A, 8); // IODE
        w.u(0, 64);
        let id = ephemeris_id(&w.into_bytes()).unwrap();
        assert_eq!(
            (id.sys, id.prn, id.issue, id.msg_type),
            ('G', 7, 0x5A, 1019)
        );

        let mut w = BitWriter::new();
        w.u(1046, 12);
        w.u(12, 6);
        w.u(1300, 12);
        w.u(77, 10); // IODnav
        w.u(0, 64);
        let id = ephemeris_id(&w.into_bytes()).unwrap();
        assert_eq!((id.sys, id.prn, id.issue), ('E', 12, 77));

        let mut w = BitWriter::new();
        w.u(1020, 12);
        w.u(3, 6);
        w.u(0, 5 + 1 + 1 + 2); // canal, DF104, DF105, P1
        w.u(11, 5); // t_k : 11 h
        w.u(14, 6); // 14 min
        w.u(1, 1); // 30 s
        w.u(1, 1); // Bn
        w.u(1, 1); // P2
        w.u(45, 7); // t_b
        w.u(0, 64);
        let id = ephemeris_id(&w.into_bytes()).unwrap();
        assert_eq!((id.sys, id.prn, id.issue), ('R', 3, 45));
        assert_eq!(validity_s(1020), 1800);

        assert!(ephemeris_id(&[0x3E, 0xD0, 0x00]).is_none()); // 1005
        assert!(is_ephemeris(1042) && !is_ephemeris(1077));
    }
}

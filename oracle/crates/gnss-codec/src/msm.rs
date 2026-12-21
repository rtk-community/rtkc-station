//! En-têtes MSM (Multiple Signal Messages, 1071–1137) : constellation, époque,
//! satellites, signaux et bandes de fréquence suivis.

use crate::bits::BitReader;
use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Constellation {
    Gps,
    Glonass,
    Galileo,
    Sbas,
    Qzss,
    Beidou,
    Navic,
}

impl Constellation {
    pub fn code(&self) -> &'static str {
        match self {
            Constellation::Gps => "G",
            Constellation::Glonass => "R",
            Constellation::Galileo => "E",
            Constellation::Sbas => "S",
            Constellation::Qzss => "J",
            Constellation::Beidou => "C",
            Constellation::Navic => "I",
        }
    }

    pub fn all() -> [Constellation; 7] {
        use Constellation::*;
        [Gps, Glonass, Galileo, Sbas, Qzss, Beidou, Navic]
    }
}

/// Constellation et niveau MSM (1 à 7) d'un numéro de message, si c'est un MSM.
pub fn msm_kind(msg_type: u16) -> Option<(Constellation, u8)> {
    if !(1071..=1137).contains(&msg_type) {
        return None;
    }
    let level = (msg_type % 10) as u8;
    if !(1..=7).contains(&level) {
        return None;
    }
    let c = match msg_type / 10 {
        107 => Constellation::Gps,
        108 => Constellation::Glonass,
        109 => Constellation::Galileo,
        110 => Constellation::Sbas,
        111 => Constellation::Qzss,
        112 => Constellation::Beidou,
        113 => Constellation::Navic,
        _ => return None,
    };
    Some((c, level))
}

/// Bande de fréquence correspondant à un identifiant de signal MSM (1..=32).
pub fn signal_band(c: Constellation, sig: u8) -> Option<&'static str> {
    use Constellation::*;
    Some(match (c, sig) {
        (Gps, 2..=4) | (Gps, 30..=32) => "L1",
        (Gps, 8..=17) => "L2",
        (Gps, 22..=24) => "L5",
        (Glonass, 2..=3) => "G1",
        (Glonass, 8..=9) => "G2",
        (Galileo, 2..=6) => "E1",
        (Galileo, 8..=12) => "E6",
        (Galileo, 14..=16) => "E5b",
        (Galileo, 18..=20) => "E5",
        (Galileo, 22..=24) => "E5a",
        (Beidou, 2..=4) => "B1I",
        (Beidou, 8..=10) => "B3",
        // B2I (BDS-2, RINEX 7I/7Q/7X) et B2b (BDS-3, 7D) partagent la porteuse 1207,14 MHz.
        (Beidou, 14..=16) => "B2I",
        (Beidou, 25) => "B2b",
        (Beidou, 22..=24) => "B2a",
        (Beidou, 30..=32) => "B1C",
        (Qzss, 2) | (Qzss, 30..=32) => "L1",
        (Qzss, 9..=11) => "L6",
        (Qzss, 15..=17) => "L2",
        (Qzss, 22..=24) => "L5",
        (Sbas, 2) => "L1",
        (Sbas, 22..=24) => "L5",
        (Navic, 22) => "L5",
        (Navic, 8) => "S",
        _ => return None,
    })
}

/// Époque d'un MSM, dans l'échelle de temps propre à sa constellation.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub enum MsmEpoch {
    /// Millisecondes dans la semaine (GPS, Galileo, QZSS, SBAS, NavIC : temps GPS).
    GpsTow(u32),
    /// Millisecondes dans la semaine en temps BeiDou (GPST − 14 s).
    BdsTow(u32),
    /// Jour de la semaine (0 = dimanche, 7 = inconnu) et ms du jour en temps GLONASS (UTC + 3 h).
    Glonass { day: u8, tod_ms: u32 },
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct MsmHeader {
    pub msg_type: u16,
    pub constellation: Constellation,
    pub level: u8,
    pub station_id: u16,
    pub epoch: MsmEpoch,
    pub multiple_message: bool,
    /// Identifiants (1..=64) des satellites présents.
    pub satellites: Vec<u8>,
    /// Identifiants (1..=32) des signaux présents.
    pub signals: Vec<u8>,
    /// Nombre de cellules satellite × signal effectivement observées.
    pub cells: u32,
}

impl MsmHeader {
    /// Bandes distinctes observées (L1, L2, L5, E5b…).
    pub fn bands(&self) -> Vec<&'static str> {
        let mut v: Vec<&'static str> = self
            .signals
            .iter()
            .filter_map(|&s| signal_band(self.constellation, s))
            .collect();
        v.sort_unstable();
        v.dedup();
        v
    }
}

pub fn decode_msm_header(payload: &[u8]) -> Option<MsmHeader> {
    let mut r = BitReader::new(payload);
    let msg_type = r.u(12)? as u16;
    let (constellation, level) = msm_kind(msg_type)?;
    let station_id = r.u(12)? as u16;
    let epoch = match constellation {
        Constellation::Glonass => {
            let day = r.u(3)? as u8;
            let tod_ms = r.u(27)? as u32;
            MsmEpoch::Glonass { day, tod_ms }
        }
        Constellation::Beidou => MsmEpoch::BdsTow(r.u(30)? as u32),
        _ => MsmEpoch::GpsTow(r.u(30)? as u32),
    };
    let multiple_message = r.bool()?;
    r.skip(3 + 7 + 2 + 2 + 1 + 3)?; // IODS, réservé, pilotage d'horloge, horloge externe, lissage
    let sat_mask = r.u(64)?;
    let sig_mask = r.u(32)?;
    let satellites: Vec<u8> = (0..64u8)
        .filter(|i| sat_mask & (1u64 << (63 - i)) != 0)
        .map(|i| i + 1)
        .collect();
    let signals: Vec<u8> = (0..32u8)
        .filter(|i| sig_mask & (1u64 << (31 - i)) != 0)
        .map(|i| i + 1)
        .collect();
    let ncell = satellites.len() * signals.len();
    if ncell > 64 {
        return None;
    }
    let cell_mask = r.u(ncell)?;
    Some(MsmHeader {
        msg_type,
        constellation,
        level,
        station_id,
        epoch,
        multiple_message,
        satellites,
        signals,
        cells: cell_mask.count_ones(),
    })
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use crate::bits::BitWriter;

    /// Construit l'en-tête d'un MSM synthétique (sans les données satellites).
    pub fn build_msm(
        msg_type: u16,
        station: u16,
        epoch30: u32,
        sats: &[u8],
        sigs: &[u8],
    ) -> Vec<u8> {
        let mut w = BitWriter::new();
        w.u(msg_type as u64, 12);
        w.u(station as u64, 12);
        w.u(epoch30 as u64, 30);
        w.u(0, 1);
        w.u(0, 3 + 7 + 2 + 2 + 1 + 3);
        let mut sat_mask = 0u64;
        for &s in sats {
            sat_mask |= 1u64 << (64 - s as u32);
        }
        let mut sig_mask = 0u64;
        for &s in sigs {
            sig_mask |= 1u64 << (32 - s as u32);
        }
        w.u(sat_mask, 64);
        w.u(sig_mask, 32);
        let n = sats.len() * sigs.len();
        w.u(if n == 64 { u64::MAX } else { (1u64 << n) - 1 }, n);
        w.into_bytes()
    }

    #[test]
    fn entete_msm7_galileo_tri_bande() {
        let p = build_msm(1097, 42, 345_600_000, &[1, 5, 12, 33], &[2, 14, 22]);
        let h = decode_msm_header(&p).unwrap();
        assert_eq!(h.constellation, Constellation::Galileo);
        assert_eq!(h.level, 7);
        assert_eq!(h.station_id, 42);
        assert_eq!(h.epoch, MsmEpoch::GpsTow(345_600_000));
        assert_eq!(h.satellites, vec![1, 5, 12, 33]);
        assert_eq!(h.cells, 12);
        assert_eq!(h.bands(), vec!["E1", "E5a", "E5b"]);
    }

    /// BeiDou : B2I (BDS-2, identifiants 14 à 16) n'est pas B2b (BDS-3, identifiant 25).
    #[test]
    fn beidou_b2i_et_b2b_distincts() {
        assert_eq!(signal_band(Constellation::Beidou, 14), Some("B2I"));
        assert_eq!(signal_band(Constellation::Beidou, 16), Some("B2I"));
        assert_eq!(signal_band(Constellation::Beidou, 25), Some("B2b"));
        assert_eq!(signal_band(Constellation::Beidou, 22), Some("B2a"));
        assert_eq!(signal_band(Constellation::Navic, 8), Some("S"));
    }

    #[test]
    fn epoque_glonass() {
        let epoch = (3u32 << 27) | 12_345_678;
        let h = decode_msm_header(&build_msm(1084, 1, epoch, &[1, 2], &[2, 8])).unwrap();
        assert_eq!(
            h.epoch,
            MsmEpoch::Glonass {
                day: 3,
                tod_ms: 12_345_678
            }
        );
        assert_eq!(h.bands(), vec!["G1", "G2"]);
    }

    #[test]
    fn pas_un_msm() {
        assert!(msm_kind(1005).is_none());
        assert!(msm_kind(1078).is_none());
        assert_eq!(msm_kind(1127), Some((Constellation::Beidou, 7)));
    }
}

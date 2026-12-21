//! État matériel publié par le récepteur lui-même (audit Spider/Pivot, point 6).
//!
//! - **Septentrio** : bloc SBF `ReceiverStatus` (4014). Il donne la température du récepteur, la
//!   charge de son processeur, le défaut d'antenne (`RxError` bit 5, surintensité : court-circuit
//!   du câble ou de l'antenne), le courant tiré par une antenne active (`RxState` bit 1), la
//!   surcharge du processeur (`RxError` bit 9).
//! - **u-blox** : `UBX-MON-RF` (0x0A 0x38), par bande : état de l'antenne vu par le superviseur
//!   (OK, court-circuit, coupure), alimentation de l'antenne, indicateur de brouillage.
//!
//! Aucun de ces récepteurs ne publie la tension de sa propre alimentation : un module (mosaic-X5,
//! ZED-F9P, UM982) est alimenté en 3,3 V régulé par sa carte et ne mesure pas l'entrée. La tension
//! d'alimentation se surveille donc côté micro-ordinateur (sous-tension du Pi, page Système).
//!
//! Le superviseur d'antenne u-blox ne voit rien sans le montage prévu sur la carte (détection de
//! court-circuit et de coupure) : il répond alors « inconnu », qui ne déclenche aucune alerte.
//! Derrière un séparateur, le récepteur du port sans courant continu ne voit pas l'antenne tirer
//! de courant : c'est normal et ce n'est pas une panne.

use serde::Serialize;

/// Numéro du bloc SBF `ReceiverStatus`.
pub const SBF_RECEIVER_STATUS: u16 = 4014;
/// Classe et identifiant de `UBX-MON-RF`.
pub const UBX_MON: u8 = 0x0A;
pub const UBX_MON_RF: u8 = 0x38;

/// Antenne vue par le récepteur.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Antenna {
    /// Antenne alimentée, courant normal.
    Ok,
    /// Court-circuit ou surintensité (câble écrasé, connecteur humide, antenne en panne).
    Short,
    /// Circuit ouvert : câble coupé ou débranché (u-blox avec superviseur).
    Open,
    /// Le récepteur n'alimente pas l'antenne, ou elle ne tire aucun courant (antenne passive, port
    /// sans courant continu d'un séparateur, ou câble coupé si elle en tirait avant).
    NoCurrent,
    /// Le récepteur ne sait pas (pas de superviseur d'antenne).
    Unknown,
}

/// État matériel publié par le récepteur.
#[derive(Debug, Clone, Copy, PartialEq, Serialize)]
pub struct RxHealth {
    pub antenna: Antenna,
    /// Température du récepteur (°C), si publiée.
    pub temperature_c: Option<f64>,
    /// Charge du processeur du récepteur (%), si publiée.
    pub cpu_load_pct: Option<u8>,
    /// Le récepteur signale une surcharge de son processeur (époques perdues possibles).
    pub cpu_overload: bool,
    /// Brouillage selon le récepteur : 0 inconnu, 1 aucun, 2 avertissement, 3 critique (u-blox).
    pub jamming: Option<u8>,
    /// Temps de marche du récepteur (s), s'il le publie (Septentrio) : un recul trahit un
    /// redémarrage.
    pub uptime_s: Option<u32>,
}

/// Bloc SBF complet (en-tête de 8 octets compris) → état matériel.
///
/// Disposition (corps après l'en-tête) : TOW u4 (8), WNc u2 (12), CPULoad u1 (14), ExtError u1
/// (15), UpTime u4 (16), RxState u4 (20), RxError u4 (24), N u1 (28), SBLength u1 (29), CmdCount
/// u1 (30), Temperature u1 (31, décalée de 100 °C, 0 : non disponible), puis les AGCState.
pub fn from_sbf_receiver_status(b: &[u8]) -> Option<RxHealth> {
    if b.len() < 32 || crate::sbf::block_id(b) != SBF_RECEIVER_STATUS {
        return None;
    }
    let u4 = |o: usize| u32::from_le_bytes([b[o], b[o + 1], b[o + 2], b[o + 3]]);
    let cpu = b[14];
    let rx_state = u4(20);
    let rx_error = u4(24);
    let temp = b[31];
    let antenna = if rx_error & (1 << 5) != 0 {
        Antenna::Short
    } else if rx_state & (1 << 1) != 0 {
        Antenna::Ok
    } else {
        Antenna::NoCurrent
    };
    Some(RxHealth {
        antenna,
        temperature_c: (temp != 0).then(|| f64::from(temp) - 100.0),
        cpu_load_pct: (cpu <= 100).then_some(cpu),
        cpu_overload: rx_error & (1 << 9) != 0,
        jamming: None,
        uptime_s: Some(u4(16)),
    })
}

/// Charge utile de `UBX-MON-RF` → état matériel (la pire des bandes).
///
/// Disposition : version u1, nBlocks u1, 2 réservés, puis 24 octets par bande : blockId u1, flags
/// u1 (bits 0–1 : jammingState), antStatus u1 (0 INIT, 1 DONTKNOW, 2 OK, 3 SHORT, 4 OPEN),
/// antPower u1 (0 OFF, 1 ON, 2 DONTKNOW), postStatus u4, 4 réservés, noisePerMS u2, agcCnt u2,
/// jamInd u1, ofsI, magI, ofsQ, magQ, 3 réservés.
pub fn from_ubx_mon_rf(p: &[u8]) -> Option<RxHealth> {
    if p.len() < 4 {
        return None;
    }
    let n = usize::from(p[1]);
    if n == 0 || p.len() < 4 + 24 * n {
        return None;
    }
    let rank = |a: Antenna| match a {
        Antenna::Short => 4,
        Antenna::Open => 3,
        Antenna::NoCurrent => 2,
        Antenna::Ok => 1,
        Antenna::Unknown => 0,
    };
    let mut antenna = Antenna::Unknown;
    let mut jamming = 0u8;
    for k in 0..n {
        let r = &p[4 + 24 * k..4 + 24 * (k + 1)];
        let a = match (r[2], r[3]) {
            (3, _) => Antenna::Short,
            (4, _) => Antenna::Open,
            (_, 0) => Antenna::NoCurrent,
            (2, _) => Antenna::Ok,
            _ => Antenna::Unknown,
        };
        if rank(a) > rank(antenna) {
            antenna = a;
        }
        jamming = jamming.max(r[1] & 0x03);
    }
    Some(RxHealth {
        antenna,
        temperature_c: None,
        cpu_load_pct: None,
        cpu_overload: false,
        jamming: Some(jamming),
        uptime_s: None,
    })
}

/// Bloc SBF `ReceiverStatus` (essais, simulateur).
pub fn encode_sbf_receiver_status(
    cpu: u8,
    rx_state: u32,
    rx_error: u32,
    temperature_c: Option<f64>,
) -> Vec<u8> {
    let mut body = vec![0u8; 24];
    // TOW et WNc inconnus (valeurs « ne pas utiliser »).
    body[0..4].copy_from_slice(&u32::MAX.to_le_bytes());
    body[4..6].copy_from_slice(&u16::MAX.to_le_bytes());
    body[6] = cpu;
    body[12..16].copy_from_slice(&rx_state.to_le_bytes());
    body[16..20].copy_from_slice(&rx_error.to_le_bytes());
    body[21] = 4; // SBLength des AGCState
    body[23] = temperature_c.map_or(0, |t| (t + 100.0).round().clamp(1.0, 255.0) as u8);
    crate::sbf::block(SBF_RECEIVER_STATUS, 1, &body)
}

/// Charge utile `UBX-MON-RF` (essais, simulateur) : une entrée (antStatus, antPower, jamming)
/// par bande.
pub fn encode_ubx_mon_rf(blocks: &[(u8, u8, u8)]) -> Vec<u8> {
    let mut p = vec![0u8, blocks.len() as u8, 0, 0];
    for (k, &(status, power, jam)) in blocks.iter().enumerate() {
        let mut r = [0u8; 24];
        r[0] = k as u8;
        r[1] = jam & 0x03;
        r[2] = status;
        r[3] = power;
        p.extend_from_slice(&r);
    }
    p
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn septentrio_receiver_status() {
        let b = encode_sbf_receiver_status(37, 1 << 1, 0, Some(48.0));
        let h = from_sbf_receiver_status(&b).unwrap();
        assert_eq!(h.antenna, Antenna::Ok);
        assert_eq!(h.temperature_c, Some(48.0));
        assert_eq!(h.cpu_load_pct, Some(37));
        assert!(!h.cpu_overload);
        // Surintensité d'antenne et surcharge : le défaut l'emporte sur le courant tiré.
        let b = encode_sbf_receiver_status(99, 1 << 1, (1 << 5) | (1 << 9), None);
        let h = from_sbf_receiver_status(&b).unwrap();
        assert_eq!(h.antenna, Antenna::Short);
        assert_eq!(h.temperature_c, None);
        assert!(h.cpu_overload);
        // Port sans courant continu (séparateur) : aucun courant tiré.
        let b = encode_sbf_receiver_status(20, 0, 0, Some(-5.0));
        let h = from_sbf_receiver_status(&b).unwrap();
        assert_eq!(h.antenna, Antenna::NoCurrent);
        assert_eq!(h.temperature_c, Some(-5.0));
        // Le bloc passe par le dégroupeur SBF comme les autres.
        let mut d = crate::sbf::Deframer::default();
        d.push(&b);
        assert_eq!(d.next_block().as_deref(), Some(&b[..]));
        assert!(from_sbf_receiver_status(&crate::sbf::block(4027, 1, &[0; 24])).is_none());
    }

    #[test]
    fn ublox_mon_rf() {
        // L1 correcte, L2 inconnue : OK.
        let h = from_ubx_mon_rf(&encode_ubx_mon_rf(&[(2, 1, 1), (1, 2, 0)])).unwrap();
        assert_eq!(h.antenna, Antenna::Ok);
        assert_eq!(h.jamming, Some(1));
        // Court-circuit sur une bande : la pire l'emporte.
        let h = from_ubx_mon_rf(&encode_ubx_mon_rf(&[(2, 1, 1), (3, 1, 3)])).unwrap();
        assert_eq!(h.antenna, Antenna::Short);
        assert_eq!(h.jamming, Some(3));
        let h = from_ubx_mon_rf(&encode_ubx_mon_rf(&[(4, 1, 0)])).unwrap();
        assert_eq!(h.antenna, Antenna::Open);
        // Antenne non alimentée par ce récepteur.
        let h = from_ubx_mon_rf(&encode_ubx_mon_rf(&[(1, 0, 0)])).unwrap();
        assert_eq!(h.antenna, Antenna::NoCurrent);
        // Superviseur absent.
        let h = from_ubx_mon_rf(&encode_ubx_mon_rf(&[(1, 2, 0), (0, 2, 0)])).unwrap();
        assert_eq!(h.antenna, Antenna::Unknown);
        assert!(from_ubx_mon_rf(&[0, 2, 0, 0, 1]).is_none());
    }
}

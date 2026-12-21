//! Famille fonctionnelle d'un numéro de message RTCM3, et décodage complet en JSON.

use crate::msm::msm_kind;
use crate::ssr::{rtcm_ssr_kind, IGS_SSR_MSG};
use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Family {
    /// Observations MSM (1071–1137).
    Msm,
    /// Observations RTK historiques (1001–1004, 1009–1012).
    LegacyObs,
    /// Description de station (1005–1008, 1033).
    Station,
    /// Éphémérides radiodiffusées.
    Ephemeris,
    /// Biais code-phase GLONASS (1230).
    GlonassBias,
    /// Corrections SSR RTCM.
    Ssr,
    /// IGS SSR (4076).
    IgsSsr,
    /// Corrections réseau RTK (MAC, FKP : 1014–1017, 1030–1031, 1034–1035, 1037–1039).
    NetworkRtk,
    /// Paramètres de transformation (1021–1027).
    Transformation,
    /// Messages propriétaires (4001–4095, hors 4076).
    Proprietary,
    Other,
}

pub fn family(msg_type: u16) -> Family {
    if msm_kind(msg_type).is_some() {
        return Family::Msm;
    }
    if rtcm_ssr_kind(msg_type).is_some() {
        return Family::Ssr;
    }
    match msg_type {
        1001..=1004 | 1009..=1012 => Family::LegacyObs,
        1005..=1008 | 1033 => Family::Station,
        1019 | 1020 | 1041 | 1042 | 1044 | 1045 | 1046 => Family::Ephemeris,
        1230 => Family::GlonassBias,
        1014..=1017 | 1030 | 1031 | 1034 | 1035 | 1037..=1039 => Family::NetworkRtk,
        1021..=1027 => Family::Transformation,
        IGS_SSR_MSG => Family::IgsSsr,
        4001..=4095 => Family::Proprietary,
        _ => Family::Other,
    }
}

/// Décodage complet d'une trame RTCM3 (tous messages RTCM 3.4) en JSON, via la crate rtcm-rs.
/// L'IGS SSR (4076), propriétaire, est décodé par ce crate (en-tête) puisque rtcm-rs ne le couvre pas.
pub fn decode_full_json(frame: &[u8]) -> serde_json::Value {
    if frame.len() > 6 {
        let payload = &frame[3..frame.len() - 3];
        if crate::frame::msg_type(payload) == IGS_SSR_MSG {
            return match crate::ssr::decode_igs_ssr_header(payload) {
                Some(h) => serde_json::json!({ "IgsSsr": h }),
                None => serde_json::json!({ "Unsupported": IGS_SSR_MSG }),
            };
        }
    }
    match rtcm_rs::MessageFrame::new(frame) {
        Ok(mf) => serde_json::to_value(mf.get_message()).unwrap_or(serde_json::Value::Null),
        Err(e) => serde_json::json!({ "error": format!("{e:?}") }),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::frame::encode_frame;
    use crate::station::{encode_1005, StationPosition};

    #[test]
    fn familles() {
        assert_eq!(family(1077), Family::Msm);
        assert_eq!(family(1006), Family::Station);
        assert_eq!(family(1046), Family::Ephemeris);
        assert_eq!(family(1060), Family::Ssr);
        assert_eq!(family(4076), Family::IgsSsr);
        assert_eq!(family(4072), Family::Proprietary);
        assert_eq!(family(1015), Family::NetworkRtk);
    }

    #[test]
    fn decodage_complet_1005() {
        let p = StationPosition {
            msg_type: 1005,
            station_id: 5,
            itrf_year: 0,
            gps: true,
            glonass: true,
            galileo: true,
            x: 4_627_851.765_2,
            y: 119_640.071_1,
            z: 4_372_993.526_3,
            antenna_height: None,
            ..Default::default()
        };
        let v = decode_full_json(&encode_frame(&encode_1005(&p)));
        let s = v.to_string();
        assert!(s.contains("1005"), "{s}");
    }
}

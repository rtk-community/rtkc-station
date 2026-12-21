//! Profils de récepteurs (jalon 3) : commandes qui mettent un u-blox ZED-X20P, un Unicore UM980 ou
//! un Septentrio mosaic (X5, G5) en station de base RTCM 3 (MSM, position fixe, éphémérides), ou
//! un u-blox (ZED-F9P neuf) en sortie de données brutes UBX comme RTKBase, que la station
//! convertit elle-même en RTCM 3 (`ublox_raw`). Générées et vérifiées ici par un
//! récepteur simulé qui les relit ; **jamais envoyées à un vrai récepteur** par la station tant
//! que le propriétaire ne l'a pas décidé (jalon 5) : `--print-profile` les affiche pour relecture.
//!
//! Clés u-blox (UBX-CFG-VALSET) : 1005, 1074, 1077 et CFG-TMODE vérifiées sur des descriptions
//! publiques ; les autres suivent la même table (UART1 = n, UART2 = n+1, USB = n+2) et restent
//! **à confirmer** sur la description d'interface du X20P avant tout envoi. Commandes Unicore :
//! syntaxe du manuel des commandes UM980 (N4), **à confirmer** de même. Commandes Septentrio :
//! syntaxe ASCII des « Reference Guide » mosaic (`setDataInOut`, `setRTCMv3Output`,
//! `setRTCMv3Interval`, `setStaticPosCartesian`, `setPVTMode`, `exeCopyConfigFile`), noms de
//! groupes de messages **à confirmer** sur le guide du micrologiciel installé.

use anyhow::{bail, Result};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum ReceiverModel {
    /// u-blox en base RTCM 3 native (ZED-X20P, et ZED-F9P : mêmes clés CFG-MSGOUT et CFG-TMODE).
    UbloxX20p,
    /// u-blox (ZED-F9P, ZED-X20P) en sortie brute comme RTKBase : UBX-RXM-RAWX, RXM-SFRBX et
    /// NAV-PVT ; la station en fait du RTCM 3 (MSM7, éphémérides) et ajoute la 1005 déclarée.
    /// Ni mode base (TMODE) ni sortie RTCM dans le récepteur : la position vient de la station.
    UbloxRaw,
    /// UM980 et UM982 (même puce NebulasIV, mêmes commandes ; UM982 : seconde antenne en plus).
    /// Défaut connu du UM980 (retours d'exploitation du VBS Centipède, octobre 2026) : biais de code GPS L2
    /// P(Y) (C2W) propre à chaque unité, non calibré, qu'aucun redémarrage n'efface (3,24 m
    /// d'étalement sur la flotte) ; sans effet en simple base, bloquant pour le VRS/VBS. Les
    /// micrologiciels 20739 et 25621 ne le corrigent pas. Le UM982 n'utilise pas P(Y).
    UnicoreUm980,
    /// Septentrio mosaic-X5 et mosaic-G5 (même jeu de commandes ASCII). La position fixe est donnée
    /// en ECEF (`setStaticPosCartesian`), sans conversion de repère dans le récepteur.
    SeptentrioMosaic,
}

impl ReceiverModel {
    pub fn parse(s: &str) -> Result<Self> {
        Ok(match s {
            "ublox_x20p" | "x20p" => Self::UbloxX20p,
            "ublox_brut" | "ublox_raw" | "f9p_brut" | "x20p_brut" => Self::UbloxRaw,
            "unicore_um980" | "um980" | "unicore_um982" | "um982" => Self::UnicoreUm980,
            "septentrio_mosaic" | "mosaic" | "mosaic_x5" | "mosaic_g5" | "septentrio_mosaic_x5"
            | "septentrio_mosaic_g5" => Self::SeptentrioMosaic,
            o => bail!(
                "récepteur « {o} » inconnu (ublox_x20p, ublox_brut, unicore_um980, unicore_um982, septentrio_mosaic)"
            ),
        })
    }

    /// Nom court, celui que `parse` reconnaît.
    pub fn name(self) -> &'static str {
        match self {
            Self::UbloxX20p => "ublox_x20p",
            Self::UbloxRaw => "ublox_brut",
            Self::UnicoreUm980 => "unicore_um980",
            Self::SeptentrioMosaic => "septentrio_mosaic",
        }
    }

    /// Récepteur u-blox (UBX-CFG-VALSET, aperçu VALGET et retour arrière possibles).
    pub fn is_ublox(self) -> bool {
        matches!(self, Self::UbloxX20p | Self::UbloxRaw)
    }
}

/// Port du récepteur relié à la station.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum RxPort {
    #[default]
    Uart1,
    Uart2,
    Usb,
    /// Second port USB virtuel (Septentrio mosaic : `USB2`). Permet de sortir du RTCM 3 natif sur
    /// un port libre sans toucher à celui qu'un autre logiciel lit déjà (SBF de RTKBase sur
    /// `USB1`) : essai côte à côte, sans coupure.
    Usb2,
}

impl RxPort {
    pub fn parse(s: &str) -> Result<Self> {
        Ok(match s.trim().to_ascii_lowercase().as_str() {
            "uart1" | "com1" => Self::Uart1,
            "uart2" | "com2" => Self::Uart2,
            "usb" | "usb1" => Self::Usb,
            "usb2" => Self::Usb2,
            o => bail!("port « {o} » inconnu (uart1, uart2, usb, usb2)"),
        })
    }
}

/// Ce que la base doit émettre.
#[derive(Debug, Clone, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct BaseSetup {
    #[serde(default)]
    pub port: RxPort,
    /// Cadence des observations (Hz, 1 par défaut).
    #[serde(default = "one")]
    pub rate_hz: u32,
    /// MSM4 (compact) ou MSM7 (pleine résolution, défaut).
    #[serde(default = "seven")]
    pub msm: u8,
    /// Constellations : G, R, E, C (défaut toutes).
    #[serde(default = "all_systems")]
    pub systems: Vec<char>,
    /// Position fixe de l'ARP (ECEF, m) ; sans elle, levé automatique (survey-in) de `survey_s`.
    #[serde(default)]
    pub ecef: Option<[f64; 3]>,
    #[serde(default = "survey_default")]
    pub survey_s: u32,
    /// Période des 1005 et des éphémérides (s).
    #[serde(default = "ten")]
    pub position_every_s: u32,
    #[serde(default = "ten")]
    pub ephemeris_every_s: u32,
    /// Graver la configuration (mémoire permanente). Par défaut non : un essai se défait en
    /// coupant l'alimentation du récepteur ; on grave une fois l'essai validé.
    #[serde(default)]
    pub persist: bool,
}

fn one() -> u32 {
    1
}
fn seven() -> u8 {
    7
}
fn ten() -> u32 {
    10
}
fn survey_default() -> u32 {
    300
}
fn all_systems() -> Vec<char> {
    vec!['G', 'R', 'E', 'C']
}

impl BaseSetup {
    pub fn validate(&self) -> Result<()> {
        if !(1..=20).contains(&self.rate_hz) {
            bail!("rate_hz : 1 à 20");
        }
        if self.msm != 4 && self.msm != 7 {
            bail!("msm : 4 ou 7");
        }
        if self.systems.is_empty() || self.systems.iter().any(|c| !"GREC".contains(*c)) {
            bail!("systems : G, R, E, C");
        }
        if let Some(p) = self.ecef {
            let r = (p[0] * p[0] + p[1] * p[1] + p[2] * p[2]).sqrt();
            if !(6.3e6..6.4e6).contains(&r) {
                bail!("ecef : position hors de la surface terrestre");
            }
        }
        Ok(())
    }

    /// Messages RTCM et période (s) : MSM par constellation, 1005, éphémérides, 1230 si GLONASS.
    pub fn messages(&self) -> Vec<(u16, u32)> {
        let mut v = vec![(1005, self.position_every_s)];
        let msm = |base: u16| base + self.msm as u16;
        for c in &self.systems {
            let (m, eph) = match c {
                'G' => (msm(1070), 1019),
                'R' => (msm(1080), 1020),
                'E' => (msm(1090), 1046),
                _ => (msm(1120), 1042),
            };
            v.push((m, 1));
            v.push((eph, self.ephemeris_every_s));
        }
        if self.systems.contains(&'R') {
            v.push((1230, self.position_every_s));
        }
        v
    }
}

// ---------------------------------------------------------------------------------------------
// u-blox : UBX-CFG-VALSET.

const CFG_RATE_MEAS: u32 = 0x3021_0001;
const TMODE_MODE: u32 = 0x2003_0001;
const TMODE_POS_TYPE: u32 = 0x2003_0002;
const TMODE_ECEF: [u32; 3] = [0x4003_0003, 0x4003_0004, 0x4003_0005];
const TMODE_ECEF_HP: [u32; 3] = [0x2003_0006, 0x2003_0007, 0x2003_0008];
const TMODE_SVIN_MIN_DUR: u32 = 0x4003_0010;
const TMODE_SVIN_ACC_LIMIT: u32 = 0x4003_0011;

/// Clé CFG-MSGOUT (UART1) d'un message RTCM ; UART2 = +1, USB = +2. Éphémérides : le X20P ne
/// les sort pas en RTCM (la station les reçoit en UBX ou d'ailleurs) → absentes de la table.
fn ublox_msgout_uart1(t: u16) -> Option<u32> {
    Some(match t {
        1005 => 0x2091_02BE,
        1074 => 0x2091_035F,
        1077 => 0x2091_02CD,
        1084 => 0x2091_0364,
        1087 => 0x2091_02D2,
        1094 => 0x2091_0369,
        1097 => 0x2091_0319,
        1124 => 0x2091_036E,
        1127 => 0x2091_02D7,
        1230 => 0x2091_0304,
        _ => return None,
    })
}

fn ubx_frame(class: u8, id: u8, payload: &[u8]) -> Vec<u8> {
    let mut f = vec![0xB5, 0x62, class, id];
    f.extend((payload.len() as u16).to_le_bytes());
    f.extend(payload);
    let (mut a, mut b) = (0u8, 0u8);
    for &x in &f[2..] {
        a = a.wrapping_add(x);
        b = b.wrapping_add(a);
    }
    f.extend([a, b]);
    f
}

/// Taille de la valeur d'une clé (bits 28 à 30 de l'identifiant).
fn key_size(key: u32) -> usize {
    match (key >> 28) & 7 {
        1 | 2 => 1,
        3 => 2,
        4 => 4,
        5 => 8,
        _ => 0,
    }
}

fn valset(items: &[(u32, i64)], persist: bool) -> Vec<u8> {
    // Version 0 ; couche RAM seulement (rien n'est gravé), ou RAM + BBR + flash si `persist`.
    let layers = if persist { 0x07 } else { 0x01 };
    let mut p = vec![0u8, layers, 0, 0];
    for &(k, v) in items {
        p.extend(k.to_le_bytes());
        p.extend(&v.to_le_bytes()[..key_size(k)]);
    }
    ubx_frame(0x06, 0x8A, &p)
}

/// Messages UBX-CFG-VALSET (64 clés au plus chacun).
///
/// Les sorties UBX existantes ne sont pas touchées : sur un port partagé (USB), le RTCM 3 s'ajoute
/// à l'UBX qu'un autre logiciel décode déjà (RTKBase ignore les trames RTCM, la station les octets
/// UBX). Le X20P ne sort pas d'éphémérides en RTCM.
pub fn ublox_x20p(s: &BaseSetup) -> Result<Vec<Vec<u8>>> {
    s.validate()?;
    let off = match s.port {
        RxPort::Uart1 => 0,
        RxPort::Uart2 => 1,
        RxPort::Usb => 2,
        RxPort::Usb2 => bail!("le X20P n'a qu'un port USB (usb)"),
    };
    let mut items: Vec<(u32, i64)> = vec![(CFG_RATE_MEAS, (1000 / s.rate_hz) as i64)];
    for (t, every) in s.messages() {
        if let Some(k) = ublox_msgout_uart1(t) {
            // Période en nombre d'époques de navigation.
            items.push((k + off, (every * s.rate_hz).min(255) as i64));
        }
    }
    match s.ecef {
        Some(p) => {
            items.push((TMODE_MODE, 2));
            items.push((TMODE_POS_TYPE, 0));
            for i in 0..3 {
                // cm entiers + reste en 0,1 mm (−99 à +99).
                let tenth_mm = (p[i] * 10_000.0).round() as i64;
                let cm = tenth_mm / 100;
                items.push((TMODE_ECEF[i], cm));
                items.push((TMODE_ECEF_HP[i], tenth_mm - cm * 100));
            }
        }
        None => {
            items.push((TMODE_MODE, 1));
            items.push((TMODE_SVIN_MIN_DUR, s.survey_s as i64));
            items.push((TMODE_SVIN_ACC_LIMIT, 20_000)); // 2 m, en 0,1 mm
        }
    }
    Ok(items.chunks(64).map(|c| valset(c, s.persist)).collect())
}

/// Sorties UBX de la sortie brute (clé UART1 ; UART2 = +1, USB = +2, comme pour le RTCM).
/// Clés UART1 de RAWX, SFRBX et NAV-PVT vérifiées sur des sources publiques (enregistreur RAWX
/// pour ZED-F9P de P. Clark, repris par Centipède ; forum SparkFun pour le ZED-X20P) ; décalages
/// des ports, protocole de sortie et modèle dynamique d'après la table de l'« interface
/// description » ZED-F9P, **à confirmer** au premier envoi (l'aperçu VALGET le montre : une clé
/// inconnue y apparaît comme telle et l'envoi serait refusé).
pub const UBX_RXM_RAWX_UART1: u32 = 0x2091_02A5;
pub const UBX_RXM_SFRBX_UART1: u32 = 0x2091_0232;
pub const UBX_NAV_PVT_UART1: u32 = 0x2091_0007;
/// UBX-MON-RF (état de l'antenne, brouillage) : clé UART1 relevée le 6/11 dans la table des clés
/// de pyubx2 1.4.1 (I2C 0x20910359, UART1 …5A, UART2 …5B, USB …5C, SPI …5D : même ordre des ports).
pub const UBX_MON_RF_UART1: u32 = 0x2091_035A;
/// Protocole UBX autorisé en sortie du port (UART2 n'émet que du RTCM 3 d'usine).
pub const UART1_OUTPROT_UBX: u32 = 0x1074_0001;
pub const UART2_OUTPROT_UBX: u32 = 0x1076_0001;
pub const USB_OUTPROT_UBX: u32 = 0x1078_0001;
/// Modèle dynamique de navigation (2 : stationnaire).
pub const NAVSPG_DYNMODEL: u32 = 0x2011_0021;

/// u-blox en sortie brute comme RTKBase (ZED-F9P neuf, ou X20P) : mesures RXM-RAWX et trames
/// de navigation RXM-SFRBX à chaque époque, NAV-PVT pour la position de l'assistant, MON-RF
/// toutes les 10 s (état de l'antenne et brouillage, lus par la Station), modèle stationnaire,
/// cadence `rate_hz`. Rien d'autre n'est touché (NMEA, RTCM, signaux, débit du
/// port) : un récepteur déjà réglé garde le reste. `msm`, `systems`, position et périodes ne
/// servent pas ici (la station convertit tout ce que le récepteur mesure, en MSM7).
pub fn ublox_raw(s: &BaseSetup) -> Result<Vec<Vec<u8>>> {
    s.validate()?;
    if s.rate_hz > 10 {
        bail!("sortie brute : 10 Hz au plus (RAWX de quatre constellations)");
    }
    let (off, outprot) = match s.port {
        RxPort::Uart1 => (0, UART1_OUTPROT_UBX),
        RxPort::Uart2 => (1, UART2_OUTPROT_UBX),
        RxPort::Usb => (2, USB_OUTPROT_UBX),
        RxPort::Usb2 => bail!("le récepteur u-blox n'a qu'un port USB (usb)"),
    };
    let items: Vec<(u32, i64)> = vec![
        (CFG_RATE_MEAS, (1000 / s.rate_hz) as i64),
        (NAVSPG_DYNMODEL, 2),
        (outprot, 1),
        (UBX_RXM_RAWX_UART1 + off, 1),
        (UBX_RXM_SFRBX_UART1 + off, 1),
        (UBX_NAV_PVT_UART1 + off, 1),
        (UBX_MON_RF_UART1 + off, 10 * s.rate_hz as i64),
    ];
    Ok(vec![valset(&items, s.persist)])
}

/// Débit des ports série u-blox (U4, bauds) : CFG-UART1-BAUDRATE, CFG-UART2-BAUDRATE.
pub const UART1_BAUDRATE: u32 = 0x4052_0001;
pub const UART2_BAUDRATE: u32 = 0x4053_0001;
/// Débits acceptés pour un port série u-blox.
pub const UBLOX_BAUDS: [u32; 6] = [38_400, 57_600, 115_200, 230_400, 460_800, 921_600];

/// Changement du débit d'un port série u-blox (UART1 ou UART2) : une trame VALSET à envoyer en
/// dernier, après quoi le port est rouvert au nouveau débit. Un ZED-F9P sort d'usine à 38 400
/// bauds sur l'UART1 : trop peu pour les données brutes de quatre constellations.
pub fn ublox_uart_baud(port: RxPort, baud: u32, persist: bool) -> Result<Vec<u8>> {
    let key = match port {
        RxPort::Uart1 => UART1_BAUDRATE,
        RxPort::Uart2 => UART2_BAUDRATE,
        _ => bail!("débit : port série UART1 ou UART2 seulement"),
    };
    if !UBLOX_BAUDS.contains(&baud) {
        bail!("débit {baud} : 38 400, 57 600, 115 200, 230 400, 460 800 ou 921 600 bauds");
    }
    Ok(valset(&[(key, baud as i64)], persist))
}

// ---------------------------------------------------------------------------------------------
// Unicore : commandes ASCII.

/// Commandes Unicore UM980 (une par ligne, terminées par CR LF à l'envoi).
pub fn unicore_um980(s: &BaseSetup) -> Result<Vec<String>> {
    s.validate()?;
    let port = match s.port {
        RxPort::Uart1 => "COM1",
        RxPort::Uart2 => "COM2",
        RxPort::Usb => "COM3",
        RxPort::Usb2 => bail!("le UM980 n'a qu'un port USB (usb)"),
    };
    let mut v = vec![format!("UNLOG {port}")];
    match s.ecef {
        Some(p) => {
            let g = gnss_codec::geo::ecef_to_llh(gnss_codec::geo::Ecef {
                x: p[0],
                y: p[1],
                z: p[2],
            });
            v.push(format!("MODE BASE {:.10} {:.10} {:.4}", g.lat, g.lon, g.h));
        }
        None => v.push(format!("MODE BASE TIME {} 2", s.survey_s)),
    }
    let period = |every: u32| -> String {
        if every == 1 && s.rate_hz > 1 {
            format!("{}", 1.0 / s.rate_hz as f64)
        } else {
            every.to_string()
        }
    };
    for (t, every) in s.messages() {
        v.push(format!("RTCM{t} {port} {}", period(every)));
    }
    v.push("RTCM1033 ".to_string() + port + " 10");
    if s.persist {
        v.push("SAVECONFIG".into());
    }
    Ok(v)
}

// ---------------------------------------------------------------------------------------------
// Septentrio : commandes ASCII (mosaic-X5, mosaic-G5).

/// Nom de groupe de `setRTCMv3Interval` pour un message : les MSM partagent l'intervalle de leur
/// niveau (`MSM7`), 1005 et 1006 forment `RTCM1005|6`.
fn septentrio_interval_group(t: u16) -> String {
    match t {
        1071..=1137 => format!("MSM{}", t % 10),
        1005 | 1006 => "RTCM1005|6".into(),
        o => format!("RTCM{o}"),
    }
}

/// Commandes Septentrio (une par ligne, terminées par CR LF à l'envoi).
pub fn septentrio_mosaic(s: &BaseSetup) -> Result<Vec<String>> {
    s.validate()?;
    let port = match s.port {
        RxPort::Uart1 => "COM1",
        RxPort::Uart2 => "COM2",
        RxPort::Usb => "USB1",
        RxPort::Usb2 => "USB2",
    };
    let mut v = Vec::new();
    // Cadence des observations : intervalle de PVT et de mesure (1 Hz par défaut).
    let obs_s = 1.0 / s.rate_hz as f64;
    match s.ecef {
        Some(p) => {
            v.push(format!(
                "setStaticPosCartesian, Cartesian1, {:.4}, {:.4}, {:.4}",
                p[0], p[1], p[2]
            ));
            v.push("setPVTMode, Static, , Cartesian1".into());
        }
        // Moyenne automatique de la position par le récepteur.
        None => v.push("setPVTMode, Static, , auto".into()),
    }
    let mut msgs: Vec<(u16, u32)> = s.messages();
    msgs.push((1033, 10));
    let names: Vec<String> = msgs.iter().map(|(t, _)| format!("RTCM{t}")).collect();
    // SBF à côté du RTCM : `ReceiverStatus` (température, antenne, surcharge) toutes les 10 s sur
    // le flux SBF 10, lu par la Station ; les casters ne reçoivent que le RTCM.
    v.push(format!("setDataInOut, {port}, , RTCMv3+SBF"));
    v.push(format!("setRTCMv3Output, {port}, {}", names.join("+")));
    let mut groups: BTreeMap<String, f64> = BTreeMap::new();
    for (t, every) in msgs {
        let per = if every == 1 { obs_s } else { every as f64 };
        groups.insert(septentrio_interval_group(t), per);
    }
    for (g, per) in groups {
        v.push(format!("setRTCMv3Interval, {g}, {}", fmt_period(per)));
    }
    v.push(format!(
        "setSBFOutput, {SEPTENTRIO_STATUS_STREAM}, {port}, ReceiverStatus, sec10"
    ));
    if s.persist {
        v.push("exeCopyConfigFile, Current, Boot".into());
    }
    Ok(v)
}

/// Flux SBF réservé par la Station à `ReceiverStatus` (le dernier des dix du mosaic, pour ne pas
/// remplacer un flux réglé à la main ou par RTKBase, qui prend le premier). Syntaxe relevée le
/// 6/11 : `sso, StreamN, port, blocs, intervalle` (guide d'intégration Septentrio de MicroStrain),
/// nom du bloc `ReceiverStatus` (guide GPSPatron). Le récepteur accuse chaque commande ; l'envoi
/// s'arrête au premier refus.
pub const SEPTENTRIO_STATUS_STREAM: &str = "Stream10";

fn fmt_period(p: f64) -> String {
    if (p - p.round()).abs() < 1e-9 {
        format!("{}", p.round() as i64)
    } else {
        format!("{p}")
    }
}

// ---------------------------------------------------------------------------------------------
// Récepteurs simulés : relisent les commandes et rendent l'état obtenu (vérification).

/// État d'un récepteur après les commandes.
#[derive(Debug, Default, Clone, PartialEq)]
pub struct SimState {
    /// Message RTCM → période (s).
    pub rtcm: BTreeMap<u16, f64>,
    /// `fixed`, `survey` ou vide.
    pub mode: String,
    pub ecef: Option<[f64; 3]>,
    pub llh: Option<[f64; 3]>,
    pub rate_hz: Option<f64>,
    pub saved: bool,
    /// u-blox : messages UBX en sortie (« RXM-RAWX »…) → période (s).
    pub ubx: BTreeMap<String, f64>,
    /// u-blox : protocole UBX autorisé en sortie du port, modèle dynamique.
    pub ubx_out: Option<bool>,
    pub dynmodel: Option<i64>,
    /// Septentrio : blocs SBF en sortie → intervalle (« sec10 »…).
    pub sbf: BTreeMap<String, String>,
}

/// Commandes lisibles d'un profil, pour relecture (`--print-profile`) : hexadécimal pour u-blox,
/// lignes ASCII pour Unicore.
pub fn render(model: ReceiverModel, s: &BaseSetup) -> Result<String> {
    Ok(match model {
        ReceiverModel::UbloxX20p | ReceiverModel::UbloxRaw => {
            let frames = if model == ReceiverModel::UbloxRaw {
                ublox_raw(s)?
            } else {
                ublox_x20p(s)?
            };
            frames
                .iter()
                .map(|f| {
                    f.iter()
                        .map(|b| format!("{b:02X}"))
                        .collect::<Vec<_>>()
                        .join(" ")
                })
                .collect::<Vec<_>>()
                .join("\n")
        }
        ReceiverModel::UnicoreUm980 => unicore_um980(s)?.join("\n"),
        ReceiverModel::SeptentrioMosaic => septentrio_mosaic(s)?.join("\n"),
    })
}

/// Récepteur u-blox simulé : vérifie trames et sommes de contrôle, applique les clés connues.
pub fn sim_ublox(frames: &[Vec<u8>], port: RxPort) -> Result<SimState> {
    let off = match port {
        RxPort::Uart1 => 0,
        RxPort::Uart2 => 1,
        RxPort::Usb => 2,
        RxPort::Usb2 => bail!("le X20P n'a qu'un port USB"),
    };
    let rev: BTreeMap<u32, u16> = [
        1005u16, 1074, 1077, 1084, 1087, 1094, 1097, 1124, 1127, 1230,
    ]
    .into_iter()
    .filter_map(|t| ublox_msgout_uart1(t).map(|k| (k + off, t)))
    .collect();
    let ubx_rev: BTreeMap<u32, &str> = [
        (UBX_RXM_RAWX_UART1, "RXM-RAWX"),
        (UBX_RXM_SFRBX_UART1, "RXM-SFRBX"),
        (UBX_NAV_PVT_UART1, "NAV-PVT"),
        (UBX_MON_RF_UART1, "MON-RF"),
    ]
    .into_iter()
    .map(|(k, n)| (k + off, n))
    .collect();
    let outprot = [UART1_OUTPROT_UBX, UART2_OUTPROT_UBX, USB_OUTPROT_UBX][off as usize];
    let mut st = SimState::default();
    let mut ecef = [0i64; 3];
    let mut hp = [0i64; 3];
    for f in frames {
        if f.len() < 8 || f[0] != 0xB5 || f[1] != 0x62 {
            bail!("trame UBX sans synchronisation");
        }
        let len = u16::from_le_bytes([f[4], f[5]]) as usize;
        if f.len() != len + 8 {
            bail!("longueur UBX incohérente");
        }
        let (mut a, mut b) = (0u8, 0u8);
        for &x in &f[2..6 + len] {
            a = a.wrapping_add(x);
            b = b.wrapping_add(a);
        }
        if [a, b] != f[6 + len..] {
            bail!("somme de contrôle UBX fausse");
        }
        if (f[2], f[3]) != (0x06, 0x8A) {
            bail!("seul UBX-CFG-VALSET est attendu");
        }
        let p = &f[6..6 + len];
        if p[0] != 0 || p[1] & 0x01 == 0 {
            bail!("VALSET : version 0, couche RAM attendues");
        }
        if p[1] & 0x06 != 0 {
            st.saved = true;
        }
        let mut i = 4;
        while i < p.len() {
            let k = u32::from_le_bytes(p[i..i + 4].try_into()?);
            let n = key_size(k);
            if n == 0 || i + 4 + n > p.len() {
                bail!("clé {k:#010x} : taille invalide");
            }
            let mut raw = [0u8; 8];
            raw[..n].copy_from_slice(&p[i + 4..i + 4 + n]);
            // Valeurs signées pour TMODE (I4/I1), non signées ailleurs.
            let signed = |n: usize| -> i64 {
                let v = i64::from_le_bytes(raw);
                let sh = 64 - 8 * n as u32;
                (v << sh) >> sh
            };
            let v = i64::from_le_bytes(raw);
            if let Some(t) = rev.get(&k) {
                if v > 0 {
                    st.rtcm.insert(*t, v as f64);
                } else {
                    st.rtcm.remove(t);
                }
            } else if let Some(n) = ubx_rev.get(&k) {
                if v > 0 {
                    st.ubx.insert((*n).to_string(), v as f64);
                } else {
                    st.ubx.remove(*n);
                }
            } else if k == outprot {
                st.ubx_out = Some(v != 0);
            } else if k == NAVSPG_DYNMODEL {
                st.dynmodel = Some(v);
            } else if k == CFG_RATE_MEAS {
                st.rate_hz = Some(1000.0 / v as f64);
            } else if k == TMODE_MODE {
                st.mode = match v {
                    1 => "survey",
                    2 => "fixed",
                    _ => "",
                }
                .into();
            } else if let Some(j) = TMODE_ECEF.iter().position(|&x| x == k) {
                ecef[j] = signed(4);
            } else if let Some(j) = TMODE_ECEF_HP.iter().position(|&x| x == k) {
                hp[j] = signed(1);
            }
            i += 4 + n;
        }
    }
    // Périodes en époques → secondes.
    if let Some(r) = st.rate_hz {
        for v in st.rtcm.values_mut() {
            *v /= r;
        }
        for v in st.ubx.values_mut() {
            *v /= r;
        }
    }
    if st.mode == "fixed" {
        st.ecef = Some([0, 1, 2].map(|j| (ecef[j] * 100 + hp[j]) as f64 / 10_000.0));
    }
    Ok(st)
}

/// Récepteur Unicore simulé : syntaxe des commandes attendues.
pub fn sim_unicore(lines: &[String]) -> Result<SimState> {
    let mut st = SimState::default();
    for l in lines {
        let w: Vec<&str> = l.split_whitespace().collect();
        match w.as_slice() {
            ["UNLOG", p] if p.starts_with("COM") => st.rtcm.clear(),
            ["MODE", "BASE", "TIME", s, _] if s.parse::<u32>().is_ok() => st.mode = "survey".into(),
            ["MODE", "BASE", la, lo, h] => {
                let v: Vec<f64> = [la, lo, h]
                    .iter()
                    .map(|x| x.parse::<f64>())
                    .collect::<Result<_, _>>()?;
                if !(-90.0..=90.0).contains(&v[0]) || !(-180.0..=180.0).contains(&v[1]) {
                    bail!("MODE BASE : latitude ou longitude hors domaine");
                }
                st.mode = "fixed".into();
                st.llh = Some([v[0], v[1], v[2]]);
            }
            [m, p, per] if m.starts_with("RTCM") && p.starts_with("COM") => {
                let t: u16 = m[4..].parse()?;
                let per: f64 = per.parse()?;
                if per <= 0.0 {
                    bail!("{m} : période nulle");
                }
                st.rtcm.insert(t, per);
            }
            ["SAVECONFIG"] => st.saved = true,
            _ => bail!("commande Unicore inattendue : « {l} »"),
        }
    }
    Ok(st)
}

/// Récepteur Septentrio simulé : syntaxe des commandes attendues, groupes d'intervalles connus,
/// messages sélectionnés sur le port configuré en sortie RTCMv3.
pub fn sim_septentrio(lines: &[String]) -> Result<SimState> {
    let mut st = SimState::default();
    let mut rtcm_port: Option<String> = None;
    let mut sbf_port: Option<String> = None;
    let mut selected: Vec<u16> = Vec::new();
    let mut intervals: BTreeMap<String, f64> = BTreeMap::new();
    let mut cartesian1: Option<[f64; 3]> = None;
    for l in lines {
        let a: Vec<&str> = l.split(',').map(str::trim).collect();
        match a.as_slice() {
            ["setStaticPosCartesian", "Cartesian1", x, y, z] => {
                let p = [x, y, z]
                    .map(|v| v.parse::<f64>())
                    .into_iter()
                    .collect::<Result<Vec<_>, _>>()?;
                let r = (p[0] * p[0] + p[1] * p[1] + p[2] * p[2]).sqrt();
                if !(6.3e6..6.4e6).contains(&r) {
                    bail!("setStaticPosCartesian : position hors de la surface terrestre");
                }
                cartesian1 = Some([p[0], p[1], p[2]]);
            }
            ["setPVTMode", "Static", "", "Cartesian1"] => {
                let Some(p) = cartesian1 else {
                    bail!("setPVTMode Cartesian1 avant setStaticPosCartesian");
                };
                st.mode = "fixed".into();
                st.ecef = Some(p);
            }
            ["setPVTMode", "Static", "", "auto"] => st.mode = "survey".into(),
            ["setDataInOut", p, "", out] if p.starts_with("COM") || p.starts_with("USB") => {
                let protos: Vec<&str> = out.split('+').collect();
                if let Some(x) = protos
                    .iter()
                    .find(|x| !matches!(**x, "RTCMv3" | "SBF" | "NMEA"))
                {
                    bail!("setDataInOut : protocole de sortie inconnu « {x} »");
                }
                if protos.contains(&"RTCMv3") {
                    rtcm_port = Some(p.to_string());
                }
                if protos.contains(&"SBF") {
                    sbf_port = Some(p.to_string());
                }
            }
            ["setSBFOutput", stream, p, blocks, iv] => {
                let n = stream
                    .strip_prefix("Stream")
                    .and_then(|n| n.parse::<u8>().ok());
                if !n.is_some_and(|n| (1..=10).contains(&n)) {
                    bail!("setSBFOutput : flux « {stream} » inconnu (Stream1 à Stream10)");
                }
                if sbf_port.as_deref() != Some(*p) {
                    bail!("setSBFOutput sur {p}, port non configuré en sortie SBF");
                }
                const IV: [&str; 21] = [
                    "OnChange", "msec10", "msec20", "msec40", "msec50", "msec100", "msec200",
                    "msec500", "sec1", "sec2", "sec5", "sec10", "sec15", "sec30", "sec60", "min2",
                    "min5", "min10", "min15", "min30", "min60",
                ];
                if !IV.contains(iv) {
                    bail!("setSBFOutput : intervalle « {iv} » inconnu");
                }
                for b in blocks.split('+') {
                    if !matches!(
                        b,
                        "ReceiverStatus"
                            | "MeasEpoch"
                            | "MeasExtra"
                            | "EndOfMeas"
                            | "PVTGeodetic"
                            | "GPSRawCA"
                            | "GALRawINAV"
                            | "GLORawCA"
                            | "BDSRaw"
                            | "RFStatus"
                    ) {
                        bail!("setSBFOutput : bloc « {b} » inconnu");
                    }
                    st.sbf.insert(b.to_string(), iv.to_string());
                }
            }
            ["setRTCMv3Output", p, list] => {
                if rtcm_port.as_deref() != Some(*p) {
                    bail!("setRTCMv3Output sur {p}, port non configuré en sortie RTCMv3");
                }
                selected = list
                    .split('+')
                    .map(|m| {
                        m.strip_prefix("RTCM")
                            .and_then(|n| n.parse::<u16>().ok())
                            .ok_or_else(|| anyhow::anyhow!("message RTCM inconnu « {m} »"))
                    })
                    .collect::<Result<_>>()?;
            }
            ["setRTCMv3Interval", g, per] => {
                let ok = g.starts_with("MSM")
                    && g[3..].parse::<u8>().is_ok_and(|n| (1..=7).contains(&n))
                    || *g == "RTCM1005|6"
                    || g.strip_prefix("RTCM")
                        .is_some_and(|n| n.parse::<u16>().is_ok());
                if !ok {
                    bail!("groupe d'intervalle inconnu « {g} »");
                }
                let per: f64 = per.parse()?;
                if !(0.05..=3600.0).contains(&per) {
                    bail!("{g} : intervalle hors domaine");
                }
                intervals.insert(g.to_string(), per);
            }
            ["exeCopyConfigFile", "Current", "Boot"] => st.saved = true,
            _ => bail!("commande Septentrio inattendue : « {l} »"),
        }
    }
    for t in selected {
        let g = septentrio_interval_group(t);
        let Some(per) = intervals.get(&g) else {
            bail!("RTCM{t} sélectionné sans intervalle ({g})");
        };
        st.rtcm.insert(t, *per);
    }
    if let Some(min) = st
        .rtcm
        .iter()
        .filter(|(t, _)| (1071..=1137).contains(*t))
        .map(|(_, p)| *p)
        .reduce(f64::min)
    {
        st.rate_hz = Some(1.0 / min);
    }
    Ok(st)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn setup(ecef: Option<[f64; 3]>) -> BaseSetup {
        BaseSetup {
            port: RxPort::Uart2,
            rate_hz: 1,
            msm: 7,
            systems: vec!['G', 'R', 'E', 'C'],
            ecef,
            survey_s: 300,
            position_every_s: 10,
            ephemeris_every_s: 10,
            persist: true,
        }
    }

    /// Essai côte à côte sur le banc : RTCM natif du mosaic sur USB2 (USB1 garde le SBF), rien
    /// de gravé ; X20P en USB, rien de gravé, sorties UBX laissées telles quelles.
    #[test]
    fn essai_sans_gravure_sur_port_libre() {
        let mut s = setup(Some(pos()));
        s.port = RxPort::Usb2;
        s.persist = false;
        let lines = septentrio_mosaic(&s).unwrap();
        assert!(
            lines
                .iter()
                .any(|l| l == "setDataInOut, USB2, , RTCMv3+SBF"),
            "{lines:?}"
        );
        assert!(lines.iter().all(|l| !l.contains("USB1")), "{lines:?}");
        assert!(lines.iter().all(|l| !l.starts_with("exeCopyConfigFile")));
        let st = sim_septentrio(&lines).unwrap();
        assert!(!st.saved);
        assert_eq!(st.rtcm.get(&1077), Some(&1.0));
        // X20P : un seul port USB ; couche RAM seulement sans gravure.
        assert!(ublox_x20p(&s).is_err());
        s.port = RxPort::Usb;
        let frames = ublox_x20p(&s).unwrap();
        assert!(frames.iter().all(|f| f[7] == 0x01), "couche RAM seule");
        let st = sim_ublox(&frames, RxPort::Usb).unwrap();
        assert!(!st.saved);
        assert_eq!(st.mode, "fixed");
        // Gravure demandée : RAM + BBR + flash.
        s.persist = true;
        let st = sim_ublox(&ublox_x20p(&s).unwrap(), RxPort::Usb).unwrap();
        assert!(st.saved);
        assert_eq!(RxPort::parse("USB2").unwrap(), RxPort::Usb2);
        assert!(RxPort::parse("usb3").is_err());
    }

    fn pos() -> [f64; 3] {
        let e = gnss_codec::geo::llh_to_ecef(gnss_codec::geo::Llh {
            lat: 45.123456789,
            lon: 3.987654321,
            h: 412.3456,
        });
        [e.x, e.y, e.z]
    }

    #[test]
    fn x20p_base_fixe_relue_par_le_simulateur() {
        let s = setup(Some(pos()));
        let frames = ublox_x20p(&s).unwrap();
        let st = sim_ublox(&frames, RxPort::Uart2).unwrap();
        assert_eq!(st.mode, "fixed");
        let p = pos();
        let e = st.ecef.unwrap();
        for i in 0..3 {
            assert!((e[i] - p[i]).abs() < 0.0001, "{i} : {} {}", e[i], p[i]);
        }
        // MSM7 des quatre constellations à 1 s, 1005 et 1230 à 10 s ; pas d'éphémérides RTCM.
        for t in [1077, 1087, 1097, 1127] {
            assert_eq!(st.rtcm.get(&t), Some(&1.0), "{t}");
        }
        assert_eq!(st.rtcm.get(&1005), Some(&10.0));
        assert_eq!(st.rtcm.get(&1230), Some(&10.0));
        assert_eq!(st.rate_hz, Some(1.0));
        // Clé 1005 sur UART2 = UART1 + 1 (table publique : UART1 0x209102BE).
        assert!(frames[0]
            .windows(4)
            .any(|w| w == 0x2091_02BFu32.to_le_bytes()));
    }

    #[test]
    fn x20p_leve_automatique_msm4_a_5_hz() {
        let mut s = setup(None);
        s.msm = 4;
        s.rate_hz = 5;
        s.systems = vec!['G', 'E'];
        let st = sim_ublox(&ublox_x20p(&s).unwrap(), RxPort::Uart2).unwrap();
        assert_eq!(st.mode, "survey");
        assert_eq!(
            st.rtcm.keys().copied().collect::<Vec<_>>(),
            vec![1005, 1074, 1094]
        );
        assert_eq!(st.rtcm[&1074], 1.0);
        // Trame altérée : refusée par le simulateur.
        let mut f = ublox_x20p(&s).unwrap();
        let n = f[0].len();
        f[0][n - 1] ^= 1;
        assert!(sim_ublox(&f, RxPort::Uart2).is_err());
    }

    #[test]
    fn um980_base_fixe_relue_par_le_simulateur() {
        let lines = unicore_um980(&setup(Some(pos()))).unwrap();
        assert_eq!(lines[0], "UNLOG COM2");
        let st = sim_unicore(&lines).unwrap();
        assert_eq!(st.mode, "fixed");
        let l = st.llh.unwrap();
        assert!((l[0] - 45.123456789).abs() < 1e-9 && (l[1] - 3.987654321).abs() < 1e-9);
        assert!((l[2] - 412.3456).abs() < 0.001);
        for (t, p) in [
            (1077, 1.0),
            (1019, 10.0),
            (1042, 10.0),
            (1046, 10.0),
            (1020, 10.0),
            (1005, 10.0),
            (1033, 10.0),
        ] {
            assert_eq!(st.rtcm.get(&t), Some(&p), "{t}");
        }
        assert!(st.saved);
        assert!(sim_unicore(&["MODE ROVER".into()]).is_err());
    }

    #[test]
    fn reglages_invalides_refuses() {
        let mut s = setup(None);
        s.msm = 5;
        assert!(ublox_x20p(&s).is_err());
        let mut s = setup(Some([1.0, 2.0, 3.0]));
        s.msm = 7;
        assert!(unicore_um980(&s).is_err());
        assert_eq!(
            ReceiverModel::parse("um980").unwrap(),
            ReceiverModel::UnicoreUm980
        );
    }

    #[test]
    fn mosaic_base_fixe_relue_par_le_simulateur() {
        let lines = septentrio_mosaic(&setup(Some(pos()))).unwrap();
        assert!(
            lines[0].starts_with("setStaticPosCartesian, Cartesian1, "),
            "{lines:?}"
        );
        assert_eq!(lines.last().unwrap(), "exeCopyConfigFile, Current, Boot");
        let st = sim_septentrio(&lines).unwrap();
        assert_eq!(st.mode, "fixed");
        let (p, e) = (pos(), st.ecef.unwrap());
        for i in 0..3 {
            assert!((e[i] - p[i]).abs() < 0.0001, "{i}");
        }
        for (t, per) in [
            (1077, 1.0),
            (1087, 1.0),
            (1097, 1.0),
            (1127, 1.0),
            (1005, 10.0),
            (1019, 10.0),
            (1020, 10.0),
            (1042, 10.0),
            (1046, 10.0),
            (1230, 10.0),
            (1033, 10.0),
        ] {
            assert_eq!(st.rtcm.get(&t), Some(&per), "{t} : {lines:?}");
        }
        assert_eq!(st.rate_hz, Some(1.0));
        assert!(st.saved);
        assert!(lines
            .iter()
            .any(|l| l == "setDataInOut, COM2, , RTCMv3+SBF"));
        // État du récepteur (antenne, température) toutes les 10 s, sur le flux SBF réservé.
        assert_eq!(
            st.sbf.get("ReceiverStatus").map(String::as_str),
            Some("sec10")
        );
        assert!(lines
            .iter()
            .any(|l| l == "setSBFOutput, Stream10, COM2, ReceiverStatus, sec10"));
        // Le RTCM reste la seule chose que voient les casters : flux SBF sur un port non ouvert au
        // SBF, flux ou intervalle inconnus refusés.
        let sbf_sans_port: Vec<String> = vec![
            "setDataInOut, COM1, , RTCMv3".into(),
            "setSBFOutput, Stream10, COM1, ReceiverStatus, sec10".into(),
        ];
        assert!(sim_septentrio(&sbf_sans_port).is_err());
        for l in [
            "setSBFOutput, Stream11, COM1, ReceiverStatus, sec10",
            "setSBFOutput, Stream10, COM1, ReceiverStatus, sec7",
            "setSBFOutput, Stream10, COM1, Inconnu, sec10",
        ] {
            let v = vec![
                "setDataInOut, COM1, , RTCMv3+SBF".to_string(),
                l.to_string(),
            ];
            assert!(sim_septentrio(&v).is_err(), "{l}");
        }
    }

    #[test]
    fn mosaic_leve_automatique_msm4_a_5_hz_en_usb() {
        let mut s = setup(None);
        s.port = RxPort::Usb;
        s.msm = 4;
        s.rate_hz = 5;
        s.systems = vec!['G', 'E'];
        let lines = septentrio_mosaic(&s).unwrap();
        assert_eq!(lines[0], "setPVTMode, Static, , auto");
        let st = sim_septentrio(&lines).unwrap();
        assert_eq!(st.mode, "survey");
        assert_eq!(st.rtcm[&1074], 0.2);
        assert_eq!(st.rtcm[&1094], 0.2);
        assert_eq!(st.rate_hz, Some(5.0));
        // mosaic-X5 reference guide v4.14.10, pp. 166-167 and 199-201:
        // output protocol and SBF stream configuration are separate commands.
        assert!(lines
            .iter()
            .any(|l| l == "setDataInOut, USB1, , RTCMv3+SBF"));
        assert!(lines
            .iter()
            .any(|l| l == "setSBFOutput, Stream10, USB1, ReceiverStatus, sec10"));
        assert_eq!(
            st.sbf.get("ReceiverStatus").map(String::as_str),
            Some("sec10")
        );
        assert!(lines.iter().all(|l| !l.contains("USB2")));

        assert!(!st.rtcm.contains_key(&1230), "sans GLONASS, pas de 1230");
        assert!(
            lines.iter().any(|l| l == "setRTCMv3Interval, MSM4, 0.2"),
            "{lines:?}"
        );
        // Commande inconnue ou message sans intervalle : refusés.
        assert!(sim_septentrio(&["setPVTMode, Rover".into()]).is_err());
        let sans_intervalle: Vec<String> = vec![
            "setDataInOut, COM1, , RTCMv3".into(),
            "setRTCMv3Output, COM1, RTCM1077".into(),
        ];
        assert!(sim_septentrio(&sans_intervalle).is_err());
        assert_eq!(
            ReceiverModel::parse("mosaic_x5").unwrap(),
            ReceiverModel::SeptentrioMosaic
        );
        assert!(render(ReceiverModel::SeptentrioMosaic, &s)
            .unwrap()
            .contains("setPVTMode"));
    }

    /// F9P neuf en sortie brute comme RTKBase : RAWX, SFRBX et NAV-PVT à chaque époque sur le
    /// port choisi, UBX autorisé en sortie (UART2 ne sort que du RTCM d'usine), modèle
    /// stationnaire ; ni TMODE ni RTCM ; rien de gravé sans `persist`.
    #[test]
    fn f9p_neuf_en_sortie_brute() {
        let mut s = setup(None);
        s.persist = false;
        for (port, rawx) in [
            (RxPort::Uart1, 0x2091_02A5u32),
            (RxPort::Uart2, 0x2091_02A6),
            (RxPort::Usb, 0x2091_02A7),
        ] {
            s.port = port;
            let frames = ublox_raw(&s).unwrap();
            assert_eq!(frames.len(), 1);
            assert_eq!(frames[0][7], 0x01, "couche RAM seule");
            assert!(frames[0].windows(4).any(|w| w == rawx.to_le_bytes()));
            let st = sim_ublox(&frames, port).unwrap();
            assert_eq!(st.ubx.get("RXM-RAWX"), Some(&1.0), "{port:?}");
            assert_eq!(st.ubx.get("RXM-SFRBX"), Some(&1.0));
            assert_eq!(st.ubx.get("NAV-PVT"), Some(&1.0));
            assert_eq!(
                st.ubx.get("MON-RF"),
                Some(&10.0),
                "état de l'antenne toutes les 10 s"
            );
            assert_eq!(st.ubx_out, Some(true));
            assert_eq!(st.dynmodel, Some(2));
            assert_eq!(st.rate_hz, Some(1.0));
            assert!(st.rtcm.is_empty() && st.mode.is_empty() && !st.saved);
        }
        s.port = RxPort::Usb2;
        assert!(ublox_raw(&s).is_err());
        s.port = RxPort::Usb;
        s.rate_hz = 20;
        assert!(ublox_raw(&s).is_err(), "20 Hz refusé en brut");
        s.rate_hz = 5;
        s.persist = true;
        let st = sim_ublox(&ublox_raw(&s).unwrap(), RxPort::Usb).unwrap();
        assert!(st.saved);
        assert_eq!(st.ubx.get("RXM-RAWX"), Some(&0.2));
        assert_eq!(
            st.ubx.get("MON-RF"),
            Some(&10.0),
            "toutes les 10 s à 5 Hz aussi"
        );
        assert_eq!(
            ReceiverModel::parse("ublox_brut").unwrap(),
            ReceiverModel::UbloxRaw
        );
        assert_eq!(
            ReceiverModel::parse(ReceiverModel::UbloxRaw.name()).unwrap(),
            ReceiverModel::UbloxRaw
        );
        assert!(ReceiverModel::UbloxRaw.is_ublox() && !ReceiverModel::UnicoreUm980.is_ublox());
        // Débit de l'UART : clé U4 propre au port, valeurs connues seulement.
        let f = ublox_uart_baud(RxPort::Uart1, 115_200, false).unwrap();
        assert!(f.windows(4).any(|w| w == 0x4052_0001u32.to_le_bytes()));
        assert!(f.windows(4).any(|w| w == 115_200u32.to_le_bytes()));
        assert_eq!(f[7], 0x01);
        assert!(ublox_uart_baud(RxPort::Uart2, 230_400, true).unwrap()[7] == 0x07);
        assert!(ublox_uart_baud(RxPort::Usb, 115_200, false).is_err());
        assert!(ublox_uart_baud(RxPort::Uart1, 100_000, false).is_err());
    }
}

//! Lot H, récepteurs u-blox (ZED-F9P, X20P) : **aperçu différentiel** d'un profil avant son
//! envoi. Les clés d'un profil (UBX-CFG-VALSET, `receivers::ublox_x20p`) sont relues dans le
//! récepteur par UBX-CFG-VALGET (couche RAM = configuration en vigueur) et comparées une à une :
//! le propriétaire voit ce qui change avant de dire « oui ». Rien n'est écrit ici.
//!
//! Protocole (documenté par u-blox, interface description F9/X20) : VALGET `06 8B`, requête
//! version 0, couche (0 RAM, 1 BBR, 2 flash, 7 défaut), position u16, puis les identifiants de
//! clés ; réponse même classe/identifiant, version 1, paires clé/valeur, taille de la valeur
//! dans les bits 28 à 30 de la clé. Une clé inconnue du récepteur vaut un UBX-ACK-NAK sur VALGET.
//!
//! La doublure `Simulator` répond aux VALGET à partir d'un état en mémoire et accuse (ACK) les
//! VALSET en l'appliquant : elle sert aux tests et à l'essai de bout en bout.

use std::collections::BTreeMap;
use std::time::{Duration, Instant};

use anyhow::{bail, Result};
use serde::Serialize;
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};

/// Trame UBX (en-tête, classe, identifiant, longueur, charge, somme de Fletcher).
pub fn ubx_frame(class: u8, id: u8, payload: &[u8]) -> Vec<u8> {
    let mut f = vec![0xB5, 0x62, class, id];
    f.extend((payload.len() as u16).to_le_bytes());
    f.extend(payload);
    let (a, b) = fletcher(&f[2..]);
    f.extend([a, b]);
    f
}

fn fletcher(bytes: &[u8]) -> (u8, u8) {
    let (mut a, mut b) = (0u8, 0u8);
    for &x in bytes {
        a = a.wrapping_add(x);
        b = b.wrapping_add(a);
    }
    (a, b)
}

/// Taille de la valeur d'une clé (bits 28 à 30) ; 0 : clé invalide.
pub fn key_size(key: u32) -> usize {
    match (key >> 28) & 7 {
        1 | 2 => 1,
        3 => 2,
        4 => 4,
        5 => 8,
        _ => 0,
    }
}

/// Valeur lue en entier signé sur sa taille (TMODE ECEF et HP sont signées ; pour les autres
/// clés, les valeurs restent dans la plage positive).
fn value(raw: &[u8]) -> i64 {
    let mut b = [0u8; 8];
    b[..raw.len()].copy_from_slice(raw);
    let v = i64::from_le_bytes(b);
    let sh = 64 - 8 * raw.len() as u32;
    (v << sh) >> sh
}

/// Nom lisible d'une clé connue du profil (sinon l'identifiant en hexadécimal).
pub fn key_name(key: u32) -> String {
    let base = match key {
        0x3021_0001 => return "CFG-RATE-MEAS (ms)".into(),
        0x2003_0001 => return "CFG-TMODE-MODE".into(),
        0x2003_0002 => return "CFG-TMODE-POS_TYPE".into(),
        0x4003_0003 => return "CFG-TMODE-ECEF_X (cm)".into(),
        0x4003_0004 => return "CFG-TMODE-ECEF_Y (cm)".into(),
        0x4003_0005 => return "CFG-TMODE-ECEF_Z (cm)".into(),
        0x2003_0006 => return "CFG-TMODE-ECEF_X_HP (0,1 mm)".into(),
        0x2003_0007 => return "CFG-TMODE-ECEF_Y_HP (0,1 mm)".into(),
        0x2003_0008 => return "CFG-TMODE-ECEF_Z_HP (0,1 mm)".into(),
        0x4003_0010 => return "CFG-TMODE-SVIN_MIN_DUR (s)".into(),
        0x4003_0011 => return "CFG-TMODE-SVIN_ACC_LIMIT (0,1 mm)".into(),
        0x2011_0021 => return "CFG-NAVSPG-DYNMODEL (2 : stationnaire)".into(),
        0x1074_0001 => return "CFG-UART1OUTPROT-UBX".into(),
        0x1076_0001 => return "CFG-UART2OUTPROT-UBX".into(),
        0x1078_0001 => return "CFG-USBOUTPROT-UBX".into(),
        0x4052_0001 => return "CFG-UART1-BAUDRATE (bauds)".into(),
        0x4053_0001 => return "CFG-UART2-BAUDRATE (bauds)".into(),
        k => k,
    };
    // Ordre des ports dans la table u-blox : I2C, UART1, UART2, USB, SPI.
    let port_of = |uart1: u32| -> Option<&'static str> {
        Some(match base.wrapping_sub(uart1) {
            0 => "UART1",
            1 => "UART2",
            2 => "USB",
            3 => "SPI",
            u32::MAX => "I2C",
            _ => return None,
        })
    };
    for (uart1, name) in [
        (0x2091_02A5u32, "UBX_RXM_RAWX"),
        (0x2091_0232, "UBX_RXM_SFRBX"),
        (0x2091_0007, "UBX_NAV_PVT"),
        (0x2091_035A, "UBX_MON_RF"),
    ] {
        if let Some(port) = port_of(uart1) {
            return format!("CFG-MSGOUT-{name}_{port} (époques)");
        }
    }
    let msg = |uart1: u32, name: &str| -> Option<String> {
        let port = port_of(uart1)?;
        Some(format!("CFG-MSGOUT-RTCM_3X_TYPE{name}_{port} (époques)"))
    };
    for (uart1, name) in [
        (0x2091_02BE, "1005"),
        (0x2091_035F, "1074"),
        (0x2091_02CD, "1077"),
        (0x2091_0364, "1084"),
        (0x2091_02D2, "1087"),
        (0x2091_0369, "1094"),
        (0x2091_0319, "1097"),
        (0x2091_036E, "1124"),
        (0x2091_02D7, "1127"),
        (0x2091_0304, "1230"),
    ] {
        if let Some(n) = msg(uart1, name) {
            return n;
        }
    }
    format!("{key:#010x}")
}

/// Paires clé/valeur d'une trame UBX-CFG-VALSET.
pub fn valset_items(frame: &[u8]) -> Result<Vec<(u32, i64)>> {
    let p = payload(frame, 0x06, 0x8A)?;
    if p.len() < 4 || p[0] != 0 {
        bail!("VALSET : version 0 attendue");
    }
    items(&p[4..])
}

fn payload(frame: &[u8], class: u8, id: u8) -> Result<&[u8]> {
    if frame.len() < 8 || frame[..2] != [0xB5, 0x62] {
        bail!("trame UBX attendue");
    }
    let len = u16::from_le_bytes([frame[4], frame[5]]) as usize;
    if frame.len() != len + 8 {
        bail!("longueur UBX incohérente");
    }
    let (a, b) = fletcher(&frame[2..6 + len]);
    if [a, b] != frame[6 + len..] {
        bail!("somme de contrôle UBX fausse");
    }
    if (frame[2], frame[3]) != (class, id) {
        bail!("trame UBX {:02X} {:02X} inattendue", frame[2], frame[3]);
    }
    Ok(&frame[6..6 + len])
}

fn items(mut p: &[u8]) -> Result<Vec<(u32, i64)>> {
    let mut out = Vec::new();
    while !p.is_empty() {
        if p.len() < 4 {
            bail!("clé tronquée");
        }
        let k = u32::from_le_bytes(p[..4].try_into()?);
        let n = key_size(k);
        if n == 0 || p.len() < 4 + n {
            bail!("clé {k:#010x} : taille invalide");
        }
        out.push((k, value(&p[4..4 + n])));
        p = &p[4 + n..];
    }
    Ok(out)
}

/// Requête UBX-CFG-VALGET (64 clés au plus) sur la couche `layer` (0 RAM).
pub fn valget_request(keys: &[u32], layer: u8) -> Vec<u8> {
    let mut p = vec![0u8, layer, 0, 0];
    for k in keys {
        p.extend(k.to_le_bytes());
    }
    ubx_frame(0x06, 0x8B, &p)
}

/// Ce qu'une lecture a trouvé dans les octets reçus.
pub enum Seen {
    Values(Vec<(u32, i64)>),
    Nak,
}

/// Cherche une réponse VALGET (version 1) ou un ACK-NAK sur VALGET dans les octets reçus.
pub fn find_valget_reply(rx: &[u8]) -> Option<Seen> {
    let mut i = 0;
    while i + 8 <= rx.len() {
        if rx[i] == 0xB5 && rx[i + 1] == 0x62 {
            let len = u16::from_le_bytes([rx[i + 4], rx[i + 5]]) as usize;
            if i + 8 + len <= rx.len() {
                let f = &rx[i..i + 8 + len];
                let (a, b) = fletcher(&f[2..6 + len]);
                if [a, b] == f[6 + len..] {
                    if (f[2], f[3]) == (0x06, 0x8B) && len >= 4 && f[6] == 1 {
                        return items(&f[10..6 + len]).ok().map(Seen::Values);
                    }
                    if (f[2], f[3], len) == (0x05, 0x00, 2) && (f[6], f[7]) == (0x06, 0x8B) {
                        return Some(Seen::Nak);
                    }
                }
            }
        }
        i += 1;
    }
    None
}

/// Une ligne de l'aperçu.
#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct Line {
    pub key: u32,
    pub name: String,
    pub current: Option<i64>,
    pub wanted: i64,
    pub changes: bool,
}

#[derive(Debug, Clone, Serialize, Default)]
pub struct Diff {
    pub lines: Vec<Line>,
    /// Clés que le récepteur ne connaît pas (lecture refusée) : `current` absent.
    pub unknown: Vec<u32>,
    pub changed: usize,
}

/// Relit dans le récepteur (couche RAM) les clés des trames VALSET et compare.
pub async fn diff<L>(link: &mut L, frames: &[Vec<u8>], timeout: Duration) -> Result<Diff>
where
    L: AsyncRead + AsyncWrite + Unpin,
{
    let mut wanted: Vec<(u32, i64)> = Vec::new();
    for f in frames {
        wanted.extend(valset_items(f)?);
    }
    let mut current: BTreeMap<u32, i64> = BTreeMap::new();
    let mut unknown: Vec<u32> = Vec::new();
    let keys: Vec<u32> = wanted.iter().map(|(k, _)| *k).collect();
    for chunk in keys.chunks(64) {
        match read_chunk(link, chunk, timeout).await? {
            Some(Seen::Values(v)) => current.extend(v),
            // Une clé inconnue fait refuser toute la requête : relire clé par clé.
            Some(Seen::Nak) => {
                for &k in chunk {
                    match read_chunk(link, &[k], timeout).await? {
                        Some(Seen::Values(v)) => current.extend(v),
                        _ => unknown.push(k),
                    }
                }
            }
            None => bail!("le récepteur ne répond pas à UBX-CFG-VALGET"),
        }
    }
    let lines: Vec<Line> = wanted
        .iter()
        .map(|&(k, w)| {
            let c = current.get(&k).copied();
            Line {
                key: k,
                name: key_name(k),
                current: c,
                wanted: w,
                changes: c != Some(w),
            }
        })
        .collect();
    let changed = lines.iter().filter(|l| l.changes).count();
    Ok(Diff {
        lines,
        unknown,
        changed,
    })
}

async fn read_chunk<L>(link: &mut L, keys: &[u32], timeout: Duration) -> Result<Option<Seen>>
where
    L: AsyncRead + AsyncWrite + Unpin,
{
    link.write_all(&valget_request(keys, 0)).await?;
    link.flush().await?;
    let t0 = Instant::now();
    let mut rx: Vec<u8> = Vec::new();
    let mut buf = vec![0u8; 4096];
    loop {
        if let Some(s) = find_valget_reply(&rx) {
            return Ok(Some(s));
        }
        let left = timeout.saturating_sub(t0.elapsed());
        if left.is_zero() {
            return Ok(None);
        }
        match tokio::time::timeout(left, link.read(&mut buf)).await {
            Ok(Ok(0)) | Err(_) => return Ok(None),
            Ok(Ok(n)) => {
                rx.extend_from_slice(&buf[..n]);
                if rx.len() > 1 << 16 {
                    rx.drain(..rx.len() - (1 << 15));
                }
            }
            Ok(Err(e)) => return Err(e.into()),
        }
    }
}

/// Trames UBX-CFG-VALSET (64 clés au plus chacune) pour des valeurs données ; couche RAM, ou
/// RAM + BBR + flash si `persist`.
pub fn valset_frames(items: &[(u32, i64)], persist: bool) -> Vec<Vec<u8>> {
    let layers = if persist { 0x07 } else { 0x01 };
    items
        .chunks(64)
        .map(|c| {
            let mut p = vec![0u8, layers, 0, 0];
            for &(k, v) in c {
                p.extend(k.to_le_bytes());
                p.extend(&v.to_le_bytes()[..key_size(k)]);
            }
            ubx_frame(0x06, 0x8A, &p)
        })
        .collect()
}

/// Sauvegarde des valeurs en vigueur avant un envoi de profil (retour arrière).
#[derive(Debug, Clone, Serialize, serde::Deserialize, PartialEq)]
pub struct Backup {
    pub kind: String,
    pub at_utc: String,
    pub device: String,
    pub values: Vec<SavedValue>,
}

#[derive(Debug, Clone, Serialize, serde::Deserialize, PartialEq)]
pub struct SavedValue {
    pub key: u32,
    pub name: String,
    pub value: i64,
}

pub const BACKUP_KIND: &str = "ublox_config_backup";

impl Backup {
    /// Valeurs relues par `diff` (clés connues du récepteur seulement).
    pub fn from_diff(d: &Diff, device: &str) -> Self {
        Backup {
            kind: BACKUP_KIND.into(),
            at_utc: horodate::Horodate::now().to_rfc3339_secs(),
            device: device.into(),
            values: d
                .lines
                .iter()
                .filter_map(|l| {
                    l.current.map(|v| SavedValue {
                        key: l.key,
                        name: l.name.clone(),
                        value: v,
                    })
                })
                .collect(),
        }
    }

    /// Écrit la sauvegarde dans `dir` ; rend son chemin.
    pub fn save(&self, dir: &std::path::Path) -> Result<std::path::PathBuf> {
        let stamp = horodate::Horodate::now().format("%Y%m%dT%H%M%SZ");
        let path = dir.join(format!("ubx-config-avant-{stamp}.json"));
        std::fs::write(&path, serde_json::to_vec_pretty(self)?)?;
        Ok(path)
    }

    pub fn load(path: &std::path::Path) -> Result<Self> {
        let b: Backup = serde_json::from_slice(&std::fs::read(path)?)?;
        if b.kind != BACKUP_KIND {
            bail!(
                "{} : sauvegarde de configuration u-blox attendue",
                path.display()
            );
        }
        if b.values.is_empty() {
            bail!("{} : sauvegarde vide", path.display());
        }
        for v in &b.values {
            if key_size(v.key) == 0 {
                bail!("{} : clé {:#010x} invalide", path.display(), v.key);
            }
        }
        Ok(b)
    }

    pub fn items(&self) -> Vec<(u32, i64)> {
        self.values.iter().map(|v| (v.key, v.value)).collect()
    }
}

/// Texte de l'aperçu, une ligne par clé.
pub fn render(d: &Diff) -> String {
    let mut out = String::new();
    for l in &d.lines {
        let cur = match l.current {
            Some(c) => c.to_string(),
            None => "(inconnue du récepteur)".into(),
        };
        out.push_str(&format!(
            "  {} {:<42} {:>12} → {}\n",
            if l.changes { "≠" } else { "=" },
            l.name,
            cur,
            l.wanted
        ));
    }
    out.push_str(&format!(
        "  {} clé(s) sur {} changent{}\n",
        d.changed,
        d.lines.len(),
        if d.unknown.is_empty() {
            String::new()
        } else {
            format!(" ; {} clé(s) inconnue(s) du récepteur", d.unknown.len())
        }
    ));
    out
}

/// Trame RTCM 3 minimale (type seul, CRC-24Q), pour la doublure.
fn rtcm_frame(t: u16) -> Vec<u8> {
    let payload = [(t >> 4) as u8, ((t & 0xF) << 4) as u8];
    let mut f = vec![0xD3, 0, payload.len() as u8];
    f.extend(payload);
    let mut crc: u32 = 0;
    for &b in &f {
        crc ^= (b as u32) << 16;
        for _ in 0..8 {
            crc <<= 1;
            if crc & 0x100_0000 != 0 {
                crc ^= 0x186_4CFB;
            }
        }
    }
    f.extend([(crc >> 16) as u8, (crc >> 8) as u8, crc as u8]);
    f
}

/// Types RTCM dont une clé CFG-MSGOUT (n'importe quel port) vaut plus que 0.
fn rtcm_enabled(values: &BTreeMap<u32, i64>) -> Vec<u16> {
    let mut out = Vec::new();
    for (uart1, t) in [
        (0x2091_02BEu32, 1005u16),
        (0x2091_035F, 1074),
        (0x2091_02CD, 1077),
        (0x2091_0364, 1084),
        (0x2091_02D2, 1087),
        (0x2091_0369, 1094),
        (0x2091_0319, 1097),
        (0x2091_036E, 1124),
        (0x2091_02D7, 1127),
        (0x2091_0304, 1230),
    ] {
        if (0..5).any(|o| values.get(&(uart1 + o)).copied().unwrap_or(0) > 0) {
            out.push(t);
        }
    }
    out
}

/// Doublure d'un récepteur u-blox : état de configuration en mémoire, VALGET répondu, VALSET
/// appliqué et accusé (ACK-ACK), clé inconnue → ACK-NAK ; une fois des sorties RTCM activées,
/// une trame de chaque type par seconde, et de même RXM-RAWX, RXM-SFRBX (sortie brute) et
/// NAV-PVT, pour la vérification de `apply` et la moyenne de position.
pub struct Simulator {
    pub values: BTreeMap<u32, i64>,
    pub unknown: Vec<u32>,
}

impl Simulator {
    pub async fn run<L>(&mut self, mut link: L) -> Result<()>
    where
        L: AsyncRead + AsyncWrite + Unpin,
    {
        let mut rx: Vec<u8> = Vec::new();
        let mut buf = vec![0u8; 4096];
        loop {
            let n = match tokio::time::timeout(Duration::from_secs(1), link.read(&mut buf)).await {
                Ok(r) => r?,
                Err(_) => {
                    for t in rtcm_enabled(&self.values) {
                        link.write_all(&rtcm_frame(t)).await?;
                    }
                    // Sortie brute : une mesure RXM-RAWX (en-tête seul) et une trame RXM-SFRBX.
                    let on = |uart1: u32| {
                        (0..3).any(|o| self.values.get(&(uart1 + o)).copied().unwrap_or(0) > 0)
                    };
                    if on(0x2091_02A5) {
                        link.write_all(&ubx_frame(0x02, 0x15, &[0u8; 16])).await?;
                    }
                    if on(0x2091_0232) {
                        link.write_all(&ubx_frame(0x02, 0x13, &[0u8; 8])).await?;
                    }
                    // NAV-PVT (position 3D fixe : 47° N, 1° E, 150 m) pour la moyenne de position.
                    if on(0x2091_0007) {
                        let mut p = [0u8; 92];
                        p[20] = 3;
                        p[21] = 0x01;
                        p[24..28].copy_from_slice(&10_000_000i32.to_le_bytes());
                        p[28..32].copy_from_slice(&470_000_000i32.to_le_bytes());
                        p[32..36].copy_from_slice(&150_000i32.to_le_bytes());
                        p[36..40].copy_from_slice(&100_000i32.to_le_bytes());
                        link.write_all(&ubx_frame(0x01, 0x07, &p)).await?;
                    }
                    link.flush().await?;
                    continue;
                }
            };
            if n == 0 {
                return Ok(());
            }
            rx.extend_from_slice(&buf[..n]);
            // Trames complètes en tête du tampon.
            loop {
                let Some(start) = rx.windows(2).position(|w| w == [0xB5, 0x62]) else {
                    rx.clear();
                    break;
                };
                if start > 0 {
                    rx.drain(..start);
                }
                if rx.len() < 8 {
                    break;
                }
                let len = u16::from_le_bytes([rx[4], rx[5]]) as usize;
                if rx.len() < 8 + len {
                    break;
                }
                let f: Vec<u8> = rx.drain(..8 + len).collect();
                let (a, b) = fletcher(&f[2..6 + len]);
                if [a, b] != f[6 + len..] {
                    continue;
                }
                let (cls, id) = (f[2], f[3]);
                let p = &f[6..6 + len];
                match (cls, id) {
                    (0x06, 0x8B) => {
                        let keys: Vec<u32> = p[4..]
                            .as_chunks::<4>()
                            .0
                            .iter()
                            .map(|c| u32::from_le_bytes(*c))
                            .collect();
                        if keys.iter().any(|k| self.unknown.contains(k)) {
                            link.write_all(&ubx_frame(0x05, 0x00, &[0x06, 0x8B]))
                                .await?;
                        } else {
                            let mut out = vec![1u8, p[1], 0, 0];
                            for k in keys {
                                let v = *self.values.get(&k).unwrap_or(&0);
                                out.extend(k.to_le_bytes());
                                out.extend(&v.to_le_bytes()[..key_size(k)]);
                            }
                            link.write_all(&ubx_frame(0x06, 0x8B, &out)).await?;
                        }
                    }
                    (0x06, 0x8A) => match items(&p[4..]) {
                        Ok(kv) if kv.iter().all(|(k, _)| !self.unknown.contains(k)) => {
                            self.values.extend(kv);
                            link.write_all(&ubx_frame(0x05, 0x01, &[0x06, 0x8A]))
                                .await?;
                        }
                        _ => {
                            link.write_all(&ubx_frame(0x05, 0x00, &[0x06, 0x8A]))
                                .await?
                        }
                    },
                    _ => {}
                }
                link.flush().await?;
            }
        }
    }

    /// Sert la doublure en TCP, une connexion après l'autre, en gardant la configuration (un
    /// envoi de profil puis un retour arrière se font par deux connexions successives).
    pub async fn serve(mut self, listen: &str) -> Result<()> {
        let l = tokio::net::TcpListener::bind(listen).await?;
        loop {
            let (s, _) = l.accept().await?;
            if let Err(e) = self.run(s).await {
                eprintln!("doublure u-blox : connexion terminée ({e})");
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::receivers::{ublox_x20p, BaseSetup, RxPort};
    use tokio::io::duplex;

    fn setup() -> BaseSetup {
        BaseSetup {
            port: RxPort::Uart2,
            rate_hz: 1,
            msm: 7,
            systems: vec!['G', 'E'],
            ecef: Some([4_597_000.123_4, 403_000.0, 4_381_000.987_6]),
            survey_s: 300,
            position_every_s: 10,
            ephemeris_every_s: 10,
            persist: false,
        }
    }

    #[test]
    fn trames_et_noms() {
        let frames = ublox_x20p(&setup()).unwrap();
        let items = valset_items(&frames[0]).unwrap();
        assert!(items.iter().any(|&(k, v)| k == 0x3021_0001 && v == 1000));
        assert!(items
            .iter()
            .any(|&(k, v)| k == 0x4003_0003 && v == 459_700_012));
        assert_eq!(
            key_name(0x2091_02BF),
            "CFG-MSGOUT-RTCM_3X_TYPE1005_UART2 (époques)"
        );
        assert_eq!(key_name(0x4003_0003), "CFG-TMODE-ECEF_X (cm)");
        assert_eq!(key_name(0x1234_5678), "0x12345678");
        let req = valget_request(&[0x3021_0001], 0);
        assert_eq!(&req[..6], &[0xB5, 0x62, 0x06, 0x8B, 8, 0]);
        assert!(valset_items(&req).is_err());
    }

    #[tokio::test]
    async fn sauvegarde_puis_retour_arriere() {
        let frames = ublox_x20p(&setup()).unwrap();
        let mut values = BTreeMap::new();
        values.insert(0x3021_0001, 200); // 5 Hz avant le profil
        values.insert(0x2003_0001, 1); // levé automatique avant le profil
        let (a, b) = duplex(8192);
        let s = tokio::spawn(async move {
            let mut sim = Simulator {
                values,
                unknown: vec![],
            };
            sim.run(b).await
        });
        let mut link = a;
        let t = Duration::from_secs(2);
        let before = diff(&mut link, &frames, t).await.unwrap();
        let backup = Backup::from_diff(&before, "essai");
        let d = tempfile::tempdir().unwrap();
        let path = backup.save(d.path()).unwrap();
        let loaded = Backup::load(&path).unwrap();
        assert_eq!(loaded, backup);
        assert!(loaded.items().contains(&(0x3021_0001, 200)));
        // Profil envoyé : la cadence passe à 1000 ms.
        let o = crate::apply::ApplyOptions {
            ack_timeout: t,
            verify_for: Duration::ZERO,
        };
        let cmds: Vec<crate::apply::Command> = frames
            .iter()
            .cloned()
            .map(crate::apply::Command::Ubx)
            .collect();
        let m = crate::receivers::ReceiverModel::UbloxX20p;
        assert!(
            crate::apply::apply(&mut link, m, &cmds, &[], &o)
                .await
                .unwrap()
                .completed
        );
        assert_eq!(diff(&mut link, &frames, t).await.unwrap().changed, 0);
        // Retour arrière : les valeurs sauvegardées reviennent, clé par clé.
        let back = valset_frames(&loaded.items(), false);
        let cmds: Vec<crate::apply::Command> = back
            .iter()
            .cloned()
            .map(crate::apply::Command::Ubx)
            .collect();
        assert!(
            crate::apply::apply(&mut link, m, &cmds, &[], &o)
                .await
                .unwrap()
                .completed
        );
        let after = diff(&mut link, &back, t).await.unwrap();
        assert_eq!(after.changed, 0);
        let again = diff(&mut link, &frames, t).await.unwrap();
        assert_eq!(again.lines, before.lines);
        drop(link);
        let _ = s.await;
        // Fichier d'une autre nature : refusé.
        let other = d.path().join("x.json");
        std::fs::write(
            &other,
            b"{\"kind\":\"autre\",\"at_utc\":\"\",\"device\":\"\",\"values\":[]}",
        )
        .unwrap();
        assert!(Backup::load(&other).is_err());
    }

    #[tokio::test]
    async fn apercu_differentiel_sur_doublure() {
        let frames = ublox_x20p(&setup()).unwrap();
        let items = valset_items(&frames[0]).unwrap();
        // Doublure : la cadence et la 1005 déjà bonnes, le reste différent ; une clé inconnue.
        let mut values = BTreeMap::new();
        values.insert(0x3021_0001, 1000);
        values.insert(0x2091_02BF, 10);
        let unknown = vec![0x2091_031A]; // 1097 UART2 : « inconnue »
        let (a, b) = duplex(8192);
        let s = tokio::spawn(async move {
            let mut sim = Simulator { values, unknown };
            sim.run(b).await
        });
        let mut link = a;
        let d = diff(&mut link, &frames, Duration::from_secs(2))
            .await
            .unwrap();
        assert_eq!(d.lines.len(), items.len());
        // Inchangées : les deux clés posées, et celles dont la valeur voulue est 0 (la doublure
        // rend 0 pour une clé jamais écrite : POS_TYPE, et l'ECEF_Y_HP de cette position ronde).
        let same: Vec<u32> = d
            .lines
            .iter()
            .filter(|l| !l.changes)
            .map(|l| l.key)
            .collect();
        let expect: Vec<u32> = items
            .iter()
            .filter(|&&(k, v)| k == 0x3021_0001 || k == 0x2091_02BF || v == 0)
            .map(|&(k, _)| k)
            .collect();
        assert_eq!(same, expect);
        assert_eq!(d.unknown, vec![0x2091_031A]);
        assert!(d
            .lines
            .iter()
            .any(|l| l.key == 0x2091_031A && l.current.is_none() && l.changes));
        assert_eq!(d.changed, items.len() - expect.len());
        let text = render(&d);
        assert!(text.contains("≠ CFG-TMODE-ECEF_X (cm)") && text.contains("= CFG-RATE-MEAS"));
        // Après envoi du profil (ACK), plus rien ne change sauf la clé inconnue.
        let r = crate::apply::apply(
            &mut link,
            crate::receivers::ReceiverModel::UbloxX20p,
            &[crate::apply::Command::Ubx(frames[0].clone())],
            &[],
            &crate::apply::ApplyOptions {
                ack_timeout: Duration::from_secs(2),
                verify_for: Duration::ZERO,
            },
        )
        .await
        .unwrap();
        assert!(!r.completed, "clé inconnue : le récepteur refuse la trame");
        drop(link);
        let _ = s.await;
    }
}

// Le protocole du chargeur de ce fichier est réécrit d'après `src/um980_fw.c` de Decipede
// (https://github.com/philippebourcier/decipede). Comme sa licence l'exige, sa mention de droits
// et sa licence sont reproduites ci-dessous en entier. Le reste du fichier est à nous, sous
// AGPL-3.0-or-later (voir THIRD_PARTY.md).
//
// BSD 3-Clause License
//
// Copyright (c) 2026, the decipede authors
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
// 1. Redistributions of source code must retain the above copyright notice, this
//    list of conditions and the following disclaimer.
//
// 2. Redistributions in binary form must reproduce the above copyright notice,
//    this list of conditions and the following disclaimer in the documentation
//    and/or other materials provided with the distribution.
//
// 3. Neither the name of the copyright holder nor the names of its
//    contributors may be used to endorse or promote products derived from
//    this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
// DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
// FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
// DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
// SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
// CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
// OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

//! Lot H, récepteurs : mise à jour du firmware d'un récepteur **Unicore UM980/UM982** depuis la
//! Station, sans UPrecise, par le chargeur série du récepteur. Le protocole n'est pas publié par
//! Unicore ; il est réécrit ici d'après la mise en œuvre ouverte de **Decipede**
//! (`src/um980_fw.c`, BSD-3, Philippe Bourcier), qui l'exerce sur un UM980 réel :
//!
//! 1. le récepteur est redémarré et, pendant son amorçage, la séquence « T@ » est répétée sur le
//!    port jusqu'au menu du chargeur (texte « efuse from uart ») ;
//! 2. « 2 » → « download to … », puis le chargeur envoie des NAK (0x15) : il attend le fichier ;
//! 3. le fichier `.pkg` part en paquets XMODEM-1K : `STX, n, 255−n, 1024 octets, somme`, le
//!    dernier paquet complété par 0x1A puis des zéros, **somme = (somme des octets du paquet) − 1**
//!    (particularité du chargeur) ; ACK → paquet suivant, NAK → renvoi (3 au plus), CAN → abandon ;
//!    une attente d'ACK peut durer plusieurs secondes (effacement de la flash) ;
//! 4. EOT → le récepteur vérifie et écrit (« backup succeed », jusqu'à 90 s) ;
//! 5. « 6 » quitte le chargeur (« resetting the cpu ») ; le récepteur redémarre
//!    (`$devicename,COM…`) ; `VERSIONA` relit modèle et version
//!    (`#VERSIONA,…;"UM980","R4.10Build11833",…`), comparée par numéro de build.
//!
//! Différence avec Decipede : le RP2350 tient la ligne de remise à zéro du récepteur ; depuis une
//! liaison série ordinaire, la Station envoie la commande `RESET` à la place. **À confirmer sur un
//! UM980 de banc avant tout usage réel** (comme le menu « T@ », le texte des invites et la somme
//! de contrôle, repris de Decipede sans récepteur sous la main). Fichier : en-tête `.pkg` vérifié
//! (nombre magique `A5 A4 A3 A2`, nom du produit à l'octet 0x9C) avant tout envoi.

use std::time::{Duration, Instant};

use anyhow::{bail, Context, Result};
use serde::Serialize;
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};

use crate::firmware::{read_until, sha256_hex};

pub const MAX_PKG_BYTES: u64 = 64 << 20;
const PKG_HEADER: usize = 0xC0;
const PKG_MAGIC: [u8; 4] = [0xA5, 0xA4, 0xA3, 0xA2];
const PKG_PRODUCT_AT: usize = 0x9C;
const PKT_DATA: usize = 1024;
const STX: u8 = 0x02;
const EOT: u8 = 0x04;
const ACK: u8 = 0x06;
const NAK: u8 = 0x15;
const CAN: u8 = 0x18;
const TRIGGER: &[u8] = b"T@T@T@T@T@T@T@T@";
pub const MENU_PROMPT: &str = "efuse from uart";

/// Fichier `.pkg` vérifié.
#[derive(Debug, Clone, Serialize)]
pub struct PkgFile {
    pub name: String,
    pub size: u64,
    pub sha256: String,
    /// Produit inscrit dans l'en-tête (« UM980 », « UM982 »).
    pub product: String,
    #[serde(skip)]
    pub bytes: Vec<u8>,
}

/// Produit lu dans l'en-tête d'un paquet, s'il en a la forme.
pub fn pkg_product(bytes: &[u8]) -> Option<String> {
    if bytes.len() < PKG_HEADER || bytes[..4] != PKG_MAGIC {
        return None;
    }
    let name = &bytes[PKG_PRODUCT_AT..PKG_HEADER];
    let end = name.iter().position(|&b| b == 0)?;
    let s = std::str::from_utf8(&name[..end]).ok()?;
    (!s.is_empty() && s.chars().all(|c| c.is_ascii_alphanumeric())).then(|| s.to_string())
}

pub fn load_pkg(path: &std::path::Path) -> Result<PkgFile> {
    let name = path
        .file_name()
        .and_then(|n| n.to_str())
        .unwrap_or("")
        .to_string();
    if !name.to_ascii_lowercase().ends_with(".pkg") {
        bail!("{name} : un fichier .pkg (paquet de firmware Unicore) est attendu");
    }
    let bytes = std::fs::read(path).with_context(|| format!("lecture de {}", path.display()))?;
    if bytes.is_empty() {
        bail!("{name} : fichier vide");
    }
    if bytes.len() as u64 > MAX_PKG_BYTES {
        bail!(
            "{name} : {} octets, au-delà de {} Mio",
            bytes.len(),
            MAX_PKG_BYTES >> 20
        );
    }
    let product = pkg_product(&bytes).with_context(|| {
        format!("{name} : en-tête de paquet Unicore absent (nombre magique, nom du produit)")
    })?;
    Ok(PkgFile {
        name,
        size: bytes.len() as u64,
        sha256: sha256_hex(&bytes),
        product,
        bytes,
    })
}

/// Modèle et version lus par `VERSIONA`.
#[derive(Debug, Clone, Default, PartialEq, Serialize)]
pub struct Version {
    pub model: String,
    pub firmware: String,
}

impl Version {
    /// `#VERSIONA,COM1,0,…;"UM980","R4.10Build11833",…` → modèle, version.
    pub fn parse(text: &str) -> Option<Self> {
        for line in text.lines() {
            let Some(at) = line.find("#VERSIONA") else {
                continue;
            };
            let l = &line[at..];
            let fields = l.rsplit_once(';').map(|(_, f)| f).unwrap_or(l);
            let mut it = fields.split(',');
            let model = it.next()?.trim().trim_matches('"').to_string();
            let firmware = it.next()?.trim().trim_matches('"').to_string();
            if !model.is_empty() && !firmware.is_empty() {
                return Some(Version { model, firmware });
            }
        }
        None
    }

    /// Numéro de build (« R4.10Build11833 » → 11833).
    pub fn build(&self) -> Option<u64> {
        let p = self.firmware.find("Build")?;
        let digits: String = self.firmware[p + 5..]
            .chars()
            .take_while(|c| c.is_ascii_digit())
            .collect();
        digits.parse().ok()
    }
}

#[derive(Debug, Clone)]
pub struct Options {
    pub version_timeout: Duration,
    /// Attente du menu du chargeur après `RESET`.
    pub menu_timeout: Duration,
    pub ack_timeout: Duration,
    pub verify_timeout: Duration,
    pub restart_timeout: Duration,
    /// Numéro de build attendu (sinon : celui du fichier n'est pas connu, la version doit changer).
    pub expect_build: Option<u64>,
}

impl Default for Options {
    fn default() -> Self {
        Options {
            version_timeout: Duration::from_secs(3),
            menu_timeout: Duration::from_secs(15),
            ack_timeout: Duration::from_secs(30),
            verify_timeout: Duration::from_secs(90),
            restart_timeout: Duration::from_secs(60),
            expect_build: None,
        }
    }
}

#[derive(Debug, Clone, Serialize)]
pub struct Report {
    pub file: String,
    pub size: u64,
    pub sha256: String,
    pub product: String,
    pub before: Option<Version>,
    pub menu_ms: Option<u64>,
    pub packets: u32,
    pub resent: u32,
    pub bytes_sent: u64,
    pub send_ms: u64,
    pub verified: bool,
    pub after: Option<Version>,
    pub ok: bool,
    pub message: String,
}

/// `VERSIONA` : modèle et version, ou `None` sans réponse.
pub async fn version<L>(link: &mut L, timeout: Duration) -> Result<Option<Version>>
where
    L: AsyncRead + AsyncWrite + Unpin,
{
    link.write_all(b"VERSIONA\r\n").await?;
    link.flush().await?;
    read_until(link, timeout, Version::parse).await
}

/// Attend un des octets `wanted` (les autres sont ignorés), ou `None` au délai.
async fn wait_byte<L>(link: &mut L, wanted: &[u8], timeout: Duration) -> Result<Option<u8>>
where
    L: AsyncRead + Unpin,
{
    let t0 = Instant::now();
    let mut b = [0u8; 1];
    loop {
        let left = timeout.saturating_sub(t0.elapsed());
        if left.is_zero() {
            return Ok(None);
        }
        match tokio::time::timeout(left, link.read(&mut b)).await {
            Ok(Ok(0)) => return Ok(None),
            Ok(Ok(_)) => {
                if wanted.contains(&b[0]) {
                    return Ok(Some(b[0]));
                }
            }
            Ok(Err(e)) => return Err(e.into()),
            Err(_) => return Ok(None),
        }
    }
}

async fn wait_text<L>(link: &mut L, needle: &str, timeout: Duration) -> Result<bool>
where
    L: AsyncRead + Unpin,
{
    let n = needle.to_ascii_lowercase();
    Ok(read_until(link, timeout, |t| {
        t.to_ascii_lowercase().contains(&n).then_some(())
    })
    .await?
    .is_some())
}

/// Un paquet XMODEM-1K du chargeur Unicore (somme de contrôle « − 1 »).
pub fn packet(seq: u8, data: &[u8]) -> Vec<u8> {
    let mut p = Vec::with_capacity(3 + PKT_DATA + 1);
    p.push(STX);
    p.push(seq);
    p.push(0xFF - seq);
    p.extend_from_slice(data);
    if data.len() < PKT_DATA {
        p.push(0x1A);
        p.resize(3 + PKT_DATA, 0);
    }
    let sum = p.iter().fold(0u8, |a, &b| a.wrapping_add(b));
    p.push(sum.wrapping_sub(1));
    p
}

/// Redémarre le récepteur et entre dans le chargeur : `RESET`, puis « T@ » répété pendant
/// l'amorçage jusqu'au menu.
async fn enter_bootloader<L>(link: &mut L, timeout: Duration) -> Result<bool>
where
    L: AsyncRead + AsyncWrite + Unpin,
{
    link.write_all(b"RESET\r\n").await?;
    link.flush().await?;
    let t0 = Instant::now();
    let needle = MENU_PROMPT.as_bytes();
    let mut window: Vec<u8> = Vec::new();
    let mut b = [0u8; 256];
    while t0.elapsed() < timeout {
        link.write_all(TRIGGER).await?;
        link.flush().await?;
        match tokio::time::timeout(Duration::from_millis(20), link.read(&mut b)).await {
            Ok(Ok(0)) => return Ok(false),
            Ok(Ok(n)) => {
                window.extend(b[..n].iter().map(u8::to_ascii_lowercase));
                if window.windows(needle.len()).any(|w| w == needle) {
                    return Ok(true);
                }
                if window.len() > 4096 {
                    window.drain(..window.len() - needle.len());
                }
            }
            Ok(Err(e)) => return Err(e.into()),
            Err(_) => {}
        }
    }
    Ok(false)
}

/// Procédure complète.
pub async fn upgrade<L>(link: &mut L, pkg: &PkgFile, o: &Options) -> Result<Report>
where
    L: AsyncRead + AsyncWrite + Unpin,
{
    let mut r = Report {
        file: pkg.name.clone(),
        size: pkg.size,
        sha256: pkg.sha256.clone(),
        product: pkg.product.clone(),
        before: None,
        menu_ms: None,
        packets: 0,
        resent: 0,
        bytes_sent: 0,
        send_ms: 0,
        verified: false,
        after: None,
        ok: false,
        message: String::new(),
    };
    // 1. Le récepteur répond, et c'est le produit du paquet.
    let Some(before) = version(link, o.version_timeout).await? else {
        r.message = "le récepteur ne répond pas à VERSIONA : rien n'a été envoyé".into();
        return Ok(r);
    };
    r.before = Some(before.clone());
    if !before.model.eq_ignore_ascii_case(&pkg.product) {
        r.message = format!(
            "le récepteur est un {} et le paquet est fait pour {} : rien n'a été envoyé",
            before.model, pkg.product
        );
        return Ok(r);
    }
    if let (Some(e), Some(b)) = (o.expect_build, before.build()) {
        if e == b {
            r.message = format!("build {e} déjà installé : rien n'a été envoyé");
            return Ok(r);
        }
    }
    // 2. Chargeur.
    let t0 = Instant::now();
    if !enter_bootloader(link, o.menu_timeout).await? {
        r.message = "menu du chargeur non atteint après RESET : le récepteur redémarre en mode normal, rien n'a été envoyé".into();
        return Ok(r);
    }
    r.menu_ms = Some(t0.elapsed().as_millis() as u64);
    link.write_all(b"\r\n2\r\n").await?;
    link.flush().await?;
    if !wait_text(link, "download to", Duration::from_secs(10)).await? {
        r.message = "mode de téléchargement non entré (« download to » absent)".into();
        leave_bootloader(link).await?;
        return Ok(r);
    }
    if wait_byte(link, &[NAK], Duration::from_secs(10))
        .await?
        .is_none()
    {
        r.message = "le chargeur n'est pas prêt (pas de 0x15)".into();
        leave_bootloader(link).await?;
        return Ok(r);
    }
    tokio::time::sleep(Duration::from_millis(50)).await;
    // 3. Paquets.
    let t0 = Instant::now();
    let mut seq: u8 = 1;
    for chunk in pkg.bytes.chunks(PKT_DATA) {
        let p = packet(seq, chunk);
        let (mut naks, mut timeouts) = (0, 0);
        loop {
            link.write_all(&p).await?;
            link.flush().await?;
            match wait_byte(link, &[ACK, NAK, CAN], o.ack_timeout).await? {
                Some(ACK) => break,
                Some(CAN) => {
                    r.message = format!(
                        "transfert annulé par le récepteur au paquet {}",
                        r.packets + 1
                    );
                    r.send_ms = t0.elapsed().as_millis() as u64;
                    leave_bootloader(link).await?;
                    r.after = version_after_restart(link, o).await?;
                    return Ok(r);
                }
                Some(_) => {
                    naks += 1;
                    r.resent += 1;
                    if naks > 3 {
                        r.message = format!("paquet {} refusé trois fois", r.packets + 1);
                        r.send_ms = t0.elapsed().as_millis() as u64;
                        leave_bootloader(link).await?;
                        r.after = version_after_restart(link, o).await?;
                        return Ok(r);
                    }
                }
                None => {
                    timeouts += 1;
                    r.resent += 1;
                    if timeouts > 1 {
                        r.message = format!("pas d'ACK du récepteur au paquet {}", r.packets + 1);
                        r.send_ms = t0.elapsed().as_millis() as u64;
                        leave_bootloader(link).await?;
                        r.after = version_after_restart(link, o).await?;
                        return Ok(r);
                    }
                }
            }
        }
        r.packets += 1;
        r.bytes_sent += chunk.len() as u64;
        seq = seq.wrapping_add(1);
    }
    link.write_all(&[EOT]).await?;
    link.flush().await?;
    r.send_ms = t0.elapsed().as_millis() as u64;
    // 4. Vérification et écriture par le récepteur.
    r.verified = read_until(link, o.verify_timeout, |t| {
        let low = t.to_ascii_lowercase();
        if low.contains("backup succeed") {
            Some(true)
        } else if low.contains("backup fail") || low.contains("check error") {
            Some(false)
        } else {
            None
        }
    })
    .await?
    .unwrap_or(false);
    if !r.verified {
        r.message = "le récepteur n'a pas confirmé l'écriture (« backup succeed » absent)".into();
    }
    // 5. Sortie du chargeur et redémarrage.
    let _ = wait_text(link, MENU_PROMPT, Duration::from_secs(10)).await?;
    leave_bootloader(link).await?;
    r.after = version_after_restart(link, o).await?;
    let Some(after) = r.after.clone() else {
        if r.message.is_empty() {
            r.message = format!(
                "paquet envoyé et confirmé, mais le récepteur ne répond pas à VERSIONA dans les {} s",
                o.restart_timeout.as_secs()
            );
        }
        return Ok(r);
    };
    if !r.verified {
        return Ok(r);
    }
    let changed = after.firmware != before.firmware;
    let ok = match o.expect_build {
        Some(e) => after.build() == Some(e),
        None => changed,
    };
    r.ok = ok;
    r.message = if ok {
        format!(
            "firmware {} → {} ; relire la configuration du récepteur",
            before.firmware, after.firmware
        )
    } else {
        format!(
            "version relue {} (avant : {}){} : le récepteur n'a pas installé le paquet",
            after.firmware,
            before.firmware,
            o.expect_build
                .map(|e| format!(", build attendu {e}"))
                .unwrap_or_default()
        )
    };
    Ok(r)
}

async fn leave_bootloader<L>(link: &mut L) -> Result<()>
where
    L: AsyncWrite + Unpin,
{
    link.write_all(b"6\r\n6\r\n6\r\n").await?;
    link.flush().await?;
    Ok(())
}

/// Attend le redémarrage (`resetting the cpu`, `$devicename`) puis relit `VERSIONA`.
async fn version_after_restart<L>(link: &mut L, o: &Options) -> Result<Option<Version>>
where
    L: AsyncRead + AsyncWrite + Unpin,
{
    let _ = wait_text(link, "resetting the cpu", Duration::from_secs(10)).await?;
    let _ = wait_text(link, "$devicename", Duration::from_secs(8)).await?;
    let t0 = Instant::now();
    loop {
        tokio::time::sleep(Duration::from_secs(1)).await;
        if let Some(v) = version(link, o.version_timeout).await? {
            return Ok(Some(v));
        }
        if t0.elapsed() >= o.restart_timeout {
            return Ok(None);
        }
    }
}

/// Doublure d'un UM980 : `VERSIONA`, `RESET` + « T@ » → menu, « 2 » → téléchargement XMODEM-1K
/// (séquence et somme vérifiées), EOT → compare aux octets attendus, « 6 » → redémarrage.
pub struct Simulator {
    pub model: String,
    pub firmware: String,
    pub new_firmware: String,
    pub expected: Vec<u8>,
}

impl Simulator {
    pub async fn run<L>(&mut self, mut link: L) -> Result<()>
    where
        L: AsyncRead + AsyncWrite + Unpin,
    {
        let mut buf = vec![0u8; 4096];
        let mut line: Vec<u8> = Vec::new();
        loop {
            let n = link.read(&mut buf).await?;
            if n == 0 {
                return Ok(());
            }
            let chunk = buf[..n].to_vec();
            for &b in &chunk {
                if b != b'\n' {
                    if b != b'\r' {
                        line.push(b);
                    }
                    continue;
                }
                let cmd = String::from_utf8_lossy(&line).trim().to_string();
                line.clear();
                let up = cmd.to_ascii_uppercase();
                if up == "VERSIONA" {
                    link.write_all(
                        format!(
                            "#VERSIONA,COM1,0,97.0,FINE,2290,375490,0,0,18,813;\"{}\",\"{}\",\"ff3bac1f0b56c5a5\",\"2023/01/19\",\"00:35:59\"*a2d9\r\n",
                            self.model, self.firmware
                        )
                        .as_bytes(),
                    )
                    .await?;
                    link.flush().await?;
                } else if up == "RESET" {
                    // Amorçage : le trigger doit arriver pendant cette fenêtre.
                    link.write_all(b"\r\nbooting...\r\n").await?;
                    link.flush().await?;
                    let mut got = Vec::new();
                    let t0 = Instant::now();
                    let mut triggered = false;
                    while t0.elapsed() < Duration::from_millis(800) {
                        if let Ok(Ok(n)) =
                            tokio::time::timeout(Duration::from_millis(50), link.read(&mut buf))
                                .await
                        {
                            got.extend_from_slice(&buf[..n]);
                            if got.windows(2).any(|w| w == b"T@") {
                                triggered = true;
                                break;
                            }
                        }
                    }
                    if !triggered {
                        link.write_all(b"$devicename,COM1*67\r\n").await?;
                        link.flush().await?;
                        continue;
                    }
                    self.bootloader(&mut link, &mut buf).await?;
                } else if !cmd.is_empty() && !cmd.contains("T@") {
                    link.write_all(
                        format!(
                            "$command,{cmd},response: PARSING FAILD NO MATCHING FUNC  {cmd}*00\r\n"
                        )
                        .as_bytes(),
                    )
                    .await?;
                    link.flush().await?;
                }
            }
        }
    }

    async fn bootloader<L>(&mut self, link: &mut L, buf: &mut [u8]) -> Result<()>
    where
        L: AsyncRead + AsyncWrite + Unpin,
    {
        link.write_all(b"\r\n1. write efuse from uart\r\n2. download to flash\r\n6. exit\r\n> ")
            .await?;
        link.flush().await?;
        // Menu : lignes jusqu'à « 2 » ou « 6 ».
        let mut pending: Vec<u8> = Vec::new();
        loop {
            let n = link.read(buf).await?;
            if n == 0 {
                return Ok(());
            }
            pending.extend_from_slice(&buf[..n]);
            if pending.contains(&b'6') {
                link.write_all(b"resetting the cpu\r\n").await?;
                link.flush().await?;
                tokio::time::sleep(Duration::from_millis(300)).await;
                link.write_all(b"$devicename,COM1*67\r\n").await?;
                link.flush().await?;
                return Ok(());
            }
            if pending.contains(&b'2') {
                break;
            }
        }
        link.write_all(b"download to flash, waiting for file\r\n")
            .await?;
        link.flush().await?;
        let mut got: Vec<u8> = Vec::new();
        let mut expect_seq: u8 = 1;
        let mut pkt: Vec<u8> = Vec::new();
        let mut ok = true;
        loop {
            // Comme un vrai chargeur XMODEM : un NAK par seconde tant que rien n'est arrivé.
            let n = match tokio::time::timeout(Duration::from_millis(300), link.read(buf)).await {
                Ok(r) => r?,
                Err(_) => {
                    if got.is_empty() && pkt.is_empty() {
                        link.write_all(&[NAK]).await?;
                        link.flush().await?;
                    }
                    continue;
                }
            };
            if n == 0 {
                return Ok(());
            }
            pkt.extend_from_slice(&buf[..n]);
            loop {
                if pkt.first() == Some(&EOT) {
                    pkt.remove(0);
                    let size = self.expected.len();
                    let installed = ok && got.len() >= size && got[..size] == self.expected[..];
                    tokio::time::sleep(Duration::from_millis(300)).await;
                    if installed {
                        self.firmware = self.new_firmware.clone();
                        link.write_all(b"backup succeed\r\n").await?;
                    } else {
                        link.write_all(b"backup failed, image check error\r\n")
                            .await?;
                    }
                    link.write_all(
                        b"\r\n1. write efuse from uart\r\n2. download to flash\r\n6. exit\r\n> ",
                    )
                    .await?;
                    link.flush().await?;
                    // Attente de « 6 ».
                    loop {
                        let n = link.read(buf).await?;
                        if n == 0 || buf[..n].contains(&b'6') {
                            break;
                        }
                    }
                    link.write_all(b"resetting the cpu\r\n").await?;
                    link.flush().await?;
                    tokio::time::sleep(Duration::from_millis(300)).await;
                    link.write_all(b"$devicename,COM1*67\r\n").await?;
                    link.flush().await?;
                    return Ok(());
                }
                if pkt.len() < 3 + PKT_DATA + 1 {
                    break;
                }
                let p: Vec<u8> = pkt.drain(..3 + PKT_DATA + 1).collect();
                let sum = p[..3 + PKT_DATA]
                    .iter()
                    .fold(0u8, |a, &b| a.wrapping_add(b))
                    .wrapping_sub(1);
                if p[0] != STX
                    || p[1] != expect_seq
                    || p[2] != 0xFF - p[1]
                    || p[3 + PKT_DATA] != sum
                {
                    link.write_all(&[NAK]).await?;
                    link.flush().await?;
                    continue;
                }
                got.extend_from_slice(&p[3..3 + PKT_DATA]);
                expect_seq = expect_seq.wrapping_add(1);
                if got.len() > self.expected.len() + PKT_DATA {
                    ok = false;
                }
                link.write_all(&[ACK]).await?;
                link.flush().await?;
            }
        }
    }

    /// Sert la doublure en TCP, une connexion après l'autre, en gardant la version installée.
    pub async fn serve(mut self, listen: &str) -> Result<()> {
        let l = tokio::net::TcpListener::bind(listen).await?;
        loop {
            let (s, _) = l.accept().await?;
            if let Err(e) = self.run(s).await {
                eprintln!("doublure Unicore : connexion terminée ({e})");
            }
        }
    }
}

/// Fabrique un paquet d'essai : en-tête Unicore (magique, produit) suivi de `payload`.
pub fn test_pkg(product: &str, payload: &[u8]) -> Vec<u8> {
    let mut v = vec![0u8; PKG_HEADER];
    v[..4].copy_from_slice(&PKG_MAGIC);
    v[PKG_PRODUCT_AT..PKG_PRODUCT_AT + product.len()].copy_from_slice(product.as_bytes());
    v.extend_from_slice(payload);
    v
}

#[cfg(test)]
mod tests {
    use super::*;
    use tokio::io::duplex;

    fn pkg(bytes: &[u8]) -> PkgFile {
        PkgFile {
            name: "UM980_R4.10Build20739.pkg".into(),
            size: bytes.len() as u64,
            sha256: sha256_hex(bytes),
            product: pkg_product(bytes).unwrap(),
            bytes: bytes.to_vec(),
        }
    }

    fn sim(expected: Vec<u8>) -> Simulator {
        Simulator {
            model: "UM980".into(),
            firmware: "R4.10Build11833".into(),
            new_firmware: "R4.10Build20739".into(),
            expected,
        }
    }

    fn opts() -> Options {
        Options {
            version_timeout: Duration::from_millis(500),
            menu_timeout: Duration::from_secs(3),
            ack_timeout: Duration::from_secs(3),
            verify_timeout: Duration::from_secs(5),
            restart_timeout: Duration::from_secs(10),
            expect_build: Some(20739),
        }
    }

    #[test]
    fn en_tete_version_et_paquet() {
        let b = test_pkg("UM980", &[1, 2, 3]);
        assert_eq!(pkg_product(&b).as_deref(), Some("UM980"));
        assert!(pkg_product(&[0u8; 300]).is_none());
        let v = Version::parse("$junk\r\n#VERSIONA,COM1,0,97.0,FINE,2290,375490,0,0,18,813;\"UM980\",\"R4.10Build11833\",\"ff3b\",\"2023/01/19\",\"00:35:59\"*a2d9\r\n").unwrap();
        assert_eq!(v.model, "UM980");
        assert_eq!(v.build(), Some(11833));
        let p = packet(1, &[7u8; 10]);
        assert_eq!(p.len(), 3 + 1024 + 1);
        assert_eq!((p[0], p[1], p[2], p[13]), (STX, 1, 0xFE, 0x1A));
        let sum = p[..1027].iter().fold(0u8, |a, &b| a.wrapping_add(b));
        assert_eq!(p[1027], sum.wrapping_sub(1));
    }

    #[tokio::test]
    async fn mise_a_jour_um980_simulee() {
        let payload: Vec<u8> = (0..3000u32).map(|i| (i * 13 % 251) as u8).collect();
        let bytes = test_pkg("UM980", &payload);
        let (a, b) = duplex(8192);
        let b2 = bytes.clone();
        let s = tokio::spawn(async move { sim(b2).run(b).await });
        let mut link = a;
        let r = upgrade(&mut link, &pkg(&bytes), &opts()).await.unwrap();
        assert!(r.ok, "{}", r.message);
        assert_eq!(r.packets, 4);
        assert!(r.verified && r.menu_ms.is_some());
        assert_eq!(r.after.unwrap().build(), Some(20739));
        drop(link);
        let _ = s.await;
    }

    #[tokio::test]
    async fn paquet_corrompu_et_mauvais_produit() {
        let payload = vec![9u8; 2500];
        let bytes = test_pkg("UM980", &payload);
        let mut bad = bytes.clone();
        bad[PKG_HEADER + 100] ^= 1;
        let (a, b) = duplex(8192);
        let b2 = bytes.clone();
        let s = tokio::spawn(async move { sim(b2).run(b).await });
        let mut link = a;
        let r = upgrade(&mut link, &pkg(&bad), &opts()).await.unwrap();
        assert!(
            !r.ok && !r.verified && r.message.contains("backup succeed"),
            "{}",
            r.message
        );
        assert_eq!(r.after.unwrap().build(), Some(11833));
        drop(link);
        let _ = s.await;
        // Paquet pour un UM982 sur un UM980 : rien n'est envoyé.
        let other = test_pkg("UM982", &payload);
        let (a, b) = duplex(8192);
        let b2 = bytes.clone();
        let s = tokio::spawn(async move { sim(b2).run(b).await });
        let mut link = a;
        let r = upgrade(&mut link, &pkg(&other), &opts()).await.unwrap();
        assert!(
            !r.ok && r.packets == 0 && r.message.contains("UM982"),
            "{}",
            r.message
        );
        drop(link);
        let _ = s.await;
    }
}

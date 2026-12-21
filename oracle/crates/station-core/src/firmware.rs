//! Lot H, récepteurs : mise à jour du firmware d'un récepteur **Septentrio** (mosaic, PolaRx)
//! depuis la Station, sans RxTools, par la procédure documentée du constructeur (guide de
//! référence mosaic, § « Upgrade the Receiver ») :
//!
//! 1. `exeResetReceiver, Upgrade, none` → le récepteur répond « Ready for SUF download... » ;
//! 2. le fichier `.suf` est envoyé tel quel (binaire) sur la même liaison, **dans les 200 s** ;
//! 3. le récepteur vérifie l'intégrité du fichier, l'installe et redémarre ; un fichier invalide
//!    ou une coupure → il revient en mode normal après 200 s, sans changement ;
//! 4. `lif, Identification` rend la version installée.
//!
//! Garde-fous : jamais sans ordre explicite du propriétaire (le lanceur demande « oui », ou
//! `--yes`), identification du récepteur **avant** (un récepteur muet ou d'une autre marque
//! n'est pas touché), fichier `.suf` seulement (taille bornée, SHA-256 dans le journal), aucune
//! retouche du fichier, version relue **après**, journal `firmware.jsonl` à côté de la
//! configuration. La mise à jour peut effacer la configuration non volatile du récepteur : le
//! propriétaire relit sa configuration (profil) ensuite ; le rapport le rappelle.
//!
//! Le format de la réponse à `lif, Identification` est lu de façon tolérante (lignes
//! « clé : valeur ») : **à confirmer sur un vrai récepteur** avant le premier usage hors
//! simulateur (`Simulator` ci-dessous, utilisé par les tests et l'essai de bout en bout).

use std::collections::BTreeMap;
use std::path::Path;
use std::time::{Duration, Instant};

use anyhow::{bail, Context, Result};
use serde::Serialize;
use serde_json::json;
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};

/// Taille maximale acceptée d'un fichier `.suf` (les firmwares mosaic font quelques dizaines de Mio).
pub const MAX_SUF_BYTES: u64 = 128 << 20;
/// Journal des mises à jour de firmware, à côté de la configuration.
pub const JOURNAL_FILE: &str = "firmware.jsonl";
/// Ce que le récepteur imprime quand il attend le fichier.
pub const READY_PROMPT: &str = "ready for suf download";

/// Fichier de firmware vérifié (sans en modifier un octet).
#[derive(Debug, Clone, Serialize)]
pub struct SufFile {
    pub name: String,
    pub size: u64,
    pub sha256: String,
    #[serde(skip)]
    pub bytes: Vec<u8>,
}

/// Charge un `.suf` : extension, taille (non vide, bornée), empreinte.
pub fn load_suf(path: &Path) -> Result<SufFile> {
    let name = path
        .file_name()
        .and_then(|n| n.to_str())
        .unwrap_or("")
        .to_string();
    if !name.to_ascii_lowercase().ends_with(".suf") {
        bail!("{name} : un fichier .suf (Septentrio Upgrade File) est attendu");
    }
    let meta = std::fs::metadata(path).with_context(|| format!("lecture de {}", path.display()))?;
    if meta.len() == 0 {
        bail!("{name} : fichier vide");
    }
    if meta.len() > MAX_SUF_BYTES {
        bail!(
            "{name} : {} octets, au-delà de {} Mio",
            meta.len(),
            MAX_SUF_BYTES >> 20
        );
    }
    let bytes = std::fs::read(path)?;
    Ok(SufFile {
        name,
        size: bytes.len() as u64,
        sha256: sha256_hex(&bytes),
        bytes,
    })
}

pub fn sha256_hex(b: &[u8]) -> String {
    ring::digest::digest(&ring::digest::SHA256, b)
        .as_ref()
        .iter()
        .map(|x| format!("{x:02x}"))
        .collect()
}

/// Identité lue par `lif, Identification`.
#[derive(Debug, Clone, Default, PartialEq, Serialize)]
pub struct Identification {
    pub product: Option<String>,
    pub firmware: Option<String>,
    pub serial: Option<String>,
    /// Toutes les lignes « clé : valeur » reçues (clé en minuscules).
    pub fields: BTreeMap<String, String>,
}

impl Identification {
    /// Lit la réponse : à partir de l'écho `$R: lif, Identification`, jusqu'à l'invite
    /// (« USB1> », « COM1> »…) ou la fin ; `None` si l'écho manque encore.
    pub fn parse(text: &str) -> Option<Self> {
        let low = text.to_ascii_lowercase();
        let at = low.find("$r: lif")?;
        let body = &text[at..];
        let mut id = Identification::default();
        let mut complete = false;
        for line in body.lines().skip(1) {
            let l = line.trim();
            if is_prompt(l) {
                complete = true;
                break;
            }
            if let Some((k, v)) = l.split_once(':') {
                let k = k.trim().to_ascii_lowercase();
                let v = v.trim().to_string();
                if k.is_empty() || v.is_empty() {
                    continue;
                }
                if k.contains("product") || k == "hwplatform" && id.product.is_none() {
                    id.product.get_or_insert(v.clone());
                }
                if k.contains("firmware") {
                    id.firmware.get_or_insert(v.clone());
                }
                if k.contains("serial") {
                    id.serial.get_or_insert(v.clone());
                }
                id.fields.insert(k, v);
            }
        }
        // Sans invite finale, la réponse peut encore arriver : on ne conclut qu'avec une version.
        if complete || id.firmware.is_some() {
            Some(id)
        } else {
            None
        }
    }
}

/// Une invite de commande Septentrio : « USB1> », « COM2> », « IP10> »…
fn is_prompt(l: &str) -> bool {
    l.len() <= 8
        && l.ends_with('>')
        && l[..l.len() - 1].chars().all(|c| c.is_ascii_alphanumeric())
        && l.chars().any(|c| c.is_ascii_alphabetic())
}

#[derive(Debug, Clone)]
pub struct UpgradeOptions {
    /// Attente de la réponse à `lif, Identification`.
    pub identify_timeout: Duration,
    /// Attente de « Ready for SUF download » après `exeResetReceiver, Upgrade, none`.
    pub ready_timeout: Duration,
    /// Taille des blocs envoyés (une liaison série lente les absorbe à son rythme).
    pub chunk: usize,
    /// Attente du redémarrage (version relue), au-delà : échec.
    pub restart_timeout: Duration,
    /// Version attendue après mise à jour (sinon : la version doit avoir changé).
    pub expect_version: Option<String>,
    /// Produit pour lequel le fichier est fait (ordre du hub) : un autre récepteur n'est pas touché.
    pub expect_product: Option<String>,
    /// Utilisateur du récepteur (firmware ≥ 4.15 : commandes refusées sans connexion).
    pub login: Option<crate::rxlogin::RxLogin>,
}

impl Default for UpgradeOptions {
    fn default() -> Self {
        UpgradeOptions {
            identify_timeout: Duration::from_secs(5),
            ready_timeout: Duration::from_secs(30),
            chunk: 4096,
            restart_timeout: Duration::from_secs(240),
            expect_version: None,
            expect_product: None,
            login: None,
        }
    }
}

/// Résultat d'une mise à jour (journalisé, rendu au propriétaire).
#[derive(Debug, Clone, Serialize)]
pub struct UpgradeReport {
    pub file: String,
    pub size: u64,
    pub sha256: String,
    pub before: Identification,
    /// Délai jusqu'à « Ready for SUF download » (ms).
    pub ready_ms: Option<u64>,
    pub bytes_sent: u64,
    pub send_ms: u64,
    /// Identité relue après redémarrage ; absente si le récepteur n'a pas répondu à temps.
    pub after: Option<Identification>,
    pub restart_ms: Option<u64>,
    pub ok: bool,
    pub message: String,
}

/// Lit la liaison jusqu'à ce que `done` reconnaisse la réponse, ou jusqu'au délai.
pub(crate) async fn read_until<L, T>(
    link: &mut L,
    timeout: Duration,
    mut done: impl FnMut(&str) -> Option<T>,
) -> Result<Option<T>>
where
    L: AsyncRead + Unpin,
{
    let t0 = Instant::now();
    let mut rx: Vec<u8> = Vec::new();
    let mut buf = vec![0u8; 4096];
    loop {
        if let Some(t) = done(&String::from_utf8_lossy(&rx)) {
            return Ok(Some(t));
        }
        let left = timeout.saturating_sub(t0.elapsed());
        if left.is_zero() {
            return Ok(None);
        }
        match tokio::time::timeout(left, link.read(&mut buf)).await {
            Ok(Ok(0)) => return Ok(None),
            Ok(Ok(n)) => {
                rx.extend_from_slice(&buf[..n]);
                if rx.len() > 1 << 16 {
                    rx.drain(..rx.len() - (1 << 15));
                }
            }
            Ok(Err(e)) => return Err(e.into()),
            Err(_) => return Ok(None),
        }
    }
}

/// `lif, Identification` : identité du récepteur, ou `None` s'il ne répond pas.
pub async fn identify<L>(link: &mut L, timeout: Duration) -> Result<Option<Identification>>
where
    L: AsyncRead + AsyncWrite + Unpin,
{
    link.write_all(b"lif, Identification\r\n").await?;
    link.flush().await?;
    read_until(link, timeout, Identification::parse).await
}

/// Procédure complète. Ne rend `ok` que si la version relue après redémarrage est celle
/// attendue (ou, sans attente précisée, une version différente de celle d'avant).
pub async fn upgrade<L>(link: &mut L, suf: &SufFile, o: &UpgradeOptions) -> Result<UpgradeReport>
where
    L: AsyncRead + AsyncWrite + Unpin,
{
    let mut report = UpgradeReport {
        file: suf.name.clone(),
        size: suf.size,
        sha256: suf.sha256.clone(),
        before: Identification::default(),
        ready_ms: None,
        bytes_sent: 0,
        send_ms: 0,
        after: None,
        restart_ms: None,
        ok: false,
        message: String::new(),
    };
    // 1. Le récepteur répond et c'est un Septentrio.
    let Some(before) = identify(link, o.identify_timeout).await? else {
        report.message =
            "le récepteur ne répond pas à « lif, Identification » : rien n'a été envoyé".into();
        return Ok(report);
    };
    report.before = before.clone();
    if let Some(p) = &o.expect_product {
        let got = before.product.clone().unwrap_or_default();
        if !got.trim().eq_ignore_ascii_case(p.trim()) {
            report.message = format!(
                "le récepteur est un « {} » et le firmware est fait pour « {p} » : rien n'a été envoyé",
                if got.is_empty() { "?" } else { got.as_str() }
            );
            return Ok(report);
        }
    }
    if let Some(v) = &o.expect_version {
        if before.firmware.as_deref() == Some(v.as_str()) {
            report.message = format!("version {v} déjà installée : rien n'a été envoyé");
            return Ok(report);
        }
    }
    // 1 bis. Connexion de l'utilisateur, si un identifiant est enregistré (firmware ≥ 4.15).
    if let Some(l) = &o.login {
        link.write_all(format!("{}\r\n", l.command_line()).as_bytes())
            .await?;
        link.flush().await?;
        match read_until(link, o.identify_timeout, |t| {
            crate::rxlogin::login_reply(l, t)
        })
        .await?
        {
            Some(Ok(())) => {}
            Some(Err(refused)) => {
                report.message =
                    format!("connexion refusée par le récepteur : {refused} ; rien n'a été envoyé");
                return Ok(report);
            }
            None => {
                report.message =
                    "pas de réponse à la connexion (login) : rien n'a été envoyé".into();
                return Ok(report);
            }
        }
    }
    // 2. Passage en mode mise à jour.
    link.write_all(b"exeResetReceiver, Upgrade, none\r\n")
        .await?;
    link.flush().await?;
    let t0 = Instant::now();
    let ready = read_until(link, o.ready_timeout, |t| {
        let low = t.to_ascii_lowercase();
        if low.contains(READY_PROMPT) {
            return Some(Ok(()));
        }
        low.find("$r? exeresetreceiver")
            .map(|at| Err(t[at..].lines().next().unwrap_or("").trim().to_string()))
    })
    .await?;
    match ready {
        Some(Ok(())) => report.ready_ms = Some(t0.elapsed().as_millis() as u64),
        Some(Err(refused)) => {
            report.message = if refused.to_ascii_lowercase().contains("not authorized") {
                format!("mode mise à jour refusé par le récepteur : {refused} — firmware ≥ 4.15 : enregistrer l'utilisateur du récepteur (rtkc-station --septentrio-login <fichier>, ou reprise de RTKBase)")
            } else {
                format!("mode mise à jour refusé par le récepteur : {refused}")
            };
            return Ok(report);
        }
        None => {
            report.message = "pas de « Ready for SUF download » : le récepteur reste en mode normal, rien n'a été envoyé".into();
            return Ok(report);
        }
    }
    // 3. Envoi du fichier, tel quel.
    let t0 = Instant::now();
    for c in suf.bytes.chunks(o.chunk.max(1)) {
        link.write_all(c).await?;
        report.bytes_sent += c.len() as u64;
    }
    link.flush().await?;
    report.send_ms = t0.elapsed().as_millis() as u64;
    // 4. Redémarrage : on interroge l'identité toutes les 5 s jusqu'à réponse.
    let t0 = Instant::now();
    let after = loop {
        if t0.elapsed() >= o.restart_timeout {
            break None;
        }
        // Un récepteur en train d'écrire sa flash ignore la commande : attendre avant d'insister.
        tokio::time::sleep(Duration::from_secs(5)).await;
        if let Some(id) = identify(link, o.identify_timeout).await? {
            break Some(id);
        }
    };
    report.restart_ms = after.as_ref().map(|_| t0.elapsed().as_millis() as u64);
    let Some(after) = after else {
        report.message = format!(
            "fichier envoyé ({} octets), mais le récepteur n'a pas répondu dans les {} s : vérifier l'alimentation, puis « lif, Identification » à la main",
            report.bytes_sent,
            o.restart_timeout.as_secs()
        );
        return Ok(report);
    };
    report.after = Some(after.clone());
    let fw_before = before.firmware.clone().unwrap_or_default();
    let fw_after = after.firmware.clone().unwrap_or_default();
    match &o.expect_version {
        Some(v) if &fw_after == v => {
            report.ok = true;
            report.message = format!("firmware {fw_before} → {fw_after} ; relire la configuration du récepteur (elle peut avoir été effacée)");
        }
        Some(v) => {
            report.message = format!("version attendue {v}, version relue {fw_after} (avant : {fw_before}) : fichier refusé par le récepteur, ou mauvais fichier");
        }
        None if fw_after != fw_before && !fw_after.is_empty() => {
            report.ok = true;
            report.message = format!("firmware {fw_before} → {fw_after} ; relire la configuration du récepteur (elle peut avoir été effacée)");
        }
        None => {
            report.message = format!("version inchangée ({fw_after}) : fichier refusé par le récepteur, ou déjà installé");
        }
    }
    Ok(report)
}

/// Une ligne de journal par mise à jour tentée (jamais le fichier lui-même).
pub fn journal(base: &Path, device: &str, r: &UpgradeReport) {
    let line = json!({
        "at_utc": horodate::Horodate::now().to_rfc3339_secs(),
        "device": device, "file": r.file, "size": r.size, "sha256": r.sha256,
        "before": r.before.firmware, "after": r.after.as_ref().and_then(|a| a.firmware.clone()),
        "product": r.before.product, "bytes_sent": r.bytes_sent, "ok": r.ok, "message": r.message,
    });
    journal_value(base, &line);
}

/// Ajoute une ligne JSON au journal des firmwares (toutes marques).
pub fn journal_value(base: &Path, line: &serde_json::Value) {
    use std::io::Write;
    if let Ok(mut f) = std::fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(base.join(JOURNAL_FILE))
    {
        let _ = writeln!(f, "{line}");
    }
}

/// Doublure d'un récepteur Septentrio pour les essais : répond à `lif, Identification`, passe en
/// mode mise à jour sur `exeResetReceiver, Upgrade, none`, lit `expected.len()` octets, et
/// n'installe la « nouvelle version » que si les octets reçus sont exactement `expected`
/// (sinon : retour en mode normal, version inchangée). Un flux RTCM factice est mêlé aux
/// réponses, comme sur un vrai port.
pub struct Simulator {
    pub product: String,
    pub firmware: String,
    pub new_firmware: String,
    pub expected: Vec<u8>,
    pub prompt: String,
    /// Délai simulé de redémarrage après réception.
    pub restart: Duration,
    /// Firmware ≥ 4.15 : utilisateur exigé avant les commandes `exe…`.
    pub login: Option<crate::rxlogin::RxLogin>,
}

impl Simulator {
    pub async fn run<L>(&mut self, mut link: L) -> Result<()>
    where
        L: AsyncRead + AsyncWrite + Unpin,
    {
        let mut buf = vec![0u8; 4096];
        let mut line: Vec<u8> = Vec::new();
        let mut logged = self.login.is_none();
        loop {
            let n = link.read(&mut buf).await?;
            if n == 0 {
                return Ok(());
            }
            let chunk = buf[..n].to_vec();
            for &b in &chunk {
                if b == b'\n' {
                    let cmd = String::from_utf8_lossy(&line).trim().to_string();
                    line.clear();
                    let low = cmd.to_ascii_lowercase();
                    if low.starts_with("lif") {
                        // Trame RTCM factice avant la réponse, comme un flux en cours.
                        link.write_all(&[0xD3, 0x00, 0x02, 0x3E, 0xD0, 0x11, 0x22, 0x33])
                            .await?;
                        link.write_all(
                            format!(
                                "$R: lif, Identification\r\nProduct: {}\r\nSerial number: 3081234\r\nFirmware version: {}\r\nhwplatform: {}\r\n{}",
                                self.product, self.firmware, self.product, self.prompt
                            )
                            .as_bytes(),
                        )
                        .await?;
                        link.flush().await?;
                    } else if low.starts_with("login") {
                        let ok = self.login.as_ref().is_some_and(|l| cmd == l.command_line());
                        logged |= ok;
                        let r = if ok {
                            "$R: login\r\n".to_string()
                        } else {
                            "$R? login: Invalid user name or password!\r\n".to_string()
                        };
                        link.write_all(format!("{r}{}", self.prompt).as_bytes())
                            .await?;
                        link.flush().await?;
                    } else if low.starts_with("exe") && !logged {
                        let name = cmd.split(',').next().unwrap_or("").trim().to_string();
                        link.write_all(
                            format!("$R? {name}: Not authorized! Please use the \"login\" command to create a user and get authorization.\r\n").as_bytes(),
                        )
                        .await?;
                        link.flush().await?;
                    } else if low.starts_with("exeresetreceiver, upgrade") {
                        link.write_all(
                            b"$R: exeResetReceiver, Upgrade, none\r\nReady for SUF download...\r\n",
                        )
                        .await?;
                        link.flush().await?;
                        // Lecture du fichier : autant d'octets qu'attendu.
                        let mut got = Vec::with_capacity(self.expected.len());
                        while got.len() < self.expected.len() {
                            let n = link.read(&mut buf).await?;
                            if n == 0 {
                                return Ok(());
                            }
                            got.extend_from_slice(&buf[..n]);
                        }
                        tokio::time::sleep(self.restart).await;
                        if got == self.expected {
                            self.firmware = self.new_firmware.clone();
                            link.write_all(b"Upgrade successful, restarting...\r\n")
                                .await?;
                        } else {
                            link.write_all(b"Invalid upgrade file, restarting in normal mode\r\n")
                                .await?;
                        }
                        link.flush().await?;
                    } else if low.starts_with("exeresetreceiver") {
                        link.write_all(b"$R? exeResetReceiver: Invalid argument\r\n")
                            .await?;
                        link.flush().await?;
                    } else if !cmd.is_empty() {
                        link.write_all(format!("$R? {cmd}: Unknown command\r\n").as_bytes())
                            .await?;
                        link.flush().await?;
                    }
                } else if b != b'\r' {
                    line.push(b);
                }
            }
        }
    }

    /// Sert la doublure en TCP (essai de bout en bout, `--simulate-septentrio`), une connexion
    /// après l'autre, en gardant la version installée.
    pub async fn serve(mut self, listen: &str) -> Result<()> {
        let l = tokio::net::TcpListener::bind(listen).await?;
        loop {
            let (s, _) = l.accept().await?;
            if let Err(e) = self.run(s).await {
                eprintln!("doublure Septentrio : connexion terminée ({e})");
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use tokio::io::duplex;

    fn sim(expected: Vec<u8>) -> Simulator {
        Simulator {
            product: "mosaic-X5".into(),
            firmware: "4.14.10.1".into(),
            new_firmware: "4.15.0".into(),
            expected,
            prompt: "USB1>".into(),
            restart: Duration::from_millis(200),
            login: None,
        }
    }

    fn suf(bytes: &[u8]) -> SufFile {
        SufFile {
            name: "mosaic-x5-4.15.0.suf".into(),
            size: bytes.len() as u64,
            sha256: sha256_hex(bytes),
            bytes: bytes.to_vec(),
        }
    }

    fn opts() -> UpgradeOptions {
        UpgradeOptions {
            identify_timeout: Duration::from_millis(500),
            ready_timeout: Duration::from_secs(2),
            chunk: 100,
            restart_timeout: Duration::from_secs(20),
            expect_version: None,
            expect_product: None,
            login: None,
        }
    }

    /// Firmware 4.15 : sans utilisateur, la mise à jour est refusée (rien n'est envoyé) ; avec le
    /// bon, elle passe ; un mauvais est refusé sans que le mot de passe apparaisse.
    #[tokio::test]
    async fn firmware_4_15_utilisateur_exige() {
        use crate::rxlogin::RxLogin;
        let fw: Vec<u8> = vec![7u8; 2000];
        let good = RxLogin::new("base", "bon-mot").unwrap();
        for (given, ok, msg) in [
            (None, false, "4.15"),
            (
                Some(RxLogin::new("base", "faux-mot").unwrap()),
                false,
                "connexion refusée",
            ),
            (Some(good.clone()), true, ""),
        ] {
            let (a, b) = duplex(1024);
            let (fw2, need) = (fw.clone(), good.clone());
            let s = tokio::spawn(async move {
                let mut sim = sim(fw2);
                sim.login = Some(need);
                sim.run(b).await
            });
            let mut link = a;
            let o = UpgradeOptions {
                login: given,
                ..opts()
            };
            let r = upgrade(&mut link, &suf(&fw), &o).await.unwrap();
            assert_eq!(r.ok, ok, "{}", r.message);
            if !ok {
                assert!(
                    r.bytes_sent == 0 && r.message.contains(msg),
                    "{}",
                    r.message
                );
                assert!(!r.message.contains("faux-mot"));
            }
            drop(link);
            let _ = s.await;
        }
    }

    #[test]
    fn identification_lue_de_facon_tolerante() {
        let t = "\u{d3}\0garbage$R: lif, Identification\r\nProduct: mosaic-X5\r\nSerial number: 3081234\r\nFirmware version: 4.14.10.1\r\nUSB1>";
        let id = Identification::parse(t).unwrap();
        assert_eq!(id.product.as_deref(), Some("mosaic-X5"));
        assert_eq!(id.firmware.as_deref(), Some("4.14.10.1"));
        assert_eq!(id.serial.as_deref(), Some("3081234"));
        assert!(Identification::parse("rien").is_none());
        assert!(Identification::parse("$R: lif, Identification\r\nProduct: x\r\n").is_none());
        assert!(
            is_prompt("COM2>")
                && is_prompt("IP10>")
                && !is_prompt("3>")
                && !is_prompt("Ready for SUF download...>")
        );
    }

    #[tokio::test]
    async fn mise_a_jour_simulee_reussie() {
        let fw: Vec<u8> = (0..5000u32).map(|i| (i * 7 % 251) as u8).collect();
        let (a, b) = duplex(1024);
        let fw2 = fw.clone();
        let s = tokio::spawn(async move { sim(fw2).run(b).await });
        let mut link = a;
        let r = upgrade(&mut link, &suf(&fw), &opts()).await.unwrap();
        assert!(r.ok, "{}", r.message);
        assert_eq!(r.before.firmware.as_deref(), Some("4.14.10.1"));
        assert_eq!(r.after.unwrap().firmware.as_deref(), Some("4.15.0"));
        assert_eq!(r.bytes_sent, 5000);
        assert!(r.ready_ms.is_some() && r.restart_ms.is_some());
        drop(link);
        let _ = s.await;
    }

    #[tokio::test]
    async fn fichier_refuse_version_inchangee_et_version_attendue() {
        let fw: Vec<u8> = vec![1u8; 3000];
        let mut bad = fw.clone();
        bad[1500] ^= 0xFF;
        let (a, b) = duplex(1024);
        let fw2 = fw.clone();
        let s = tokio::spawn(async move { sim(fw2).run(b).await });
        let mut link = a;
        let r = upgrade(&mut link, &suf(&bad), &opts()).await.unwrap();
        assert!(!r.ok && r.message.contains("inchangée"), "{}", r.message);
        drop(link);
        let _ = s.await;
        // Version attendue déjà installée : rien n'est envoyé.
        let (a, b) = duplex(1024);
        let fw2 = fw.clone();
        let s = tokio::spawn(async move { sim(fw2).run(b).await });
        let mut link = a;
        let o = UpgradeOptions {
            expect_version: Some("4.14.10.1".into()),
            ..opts()
        };
        let r = upgrade(&mut link, &suf(&fw), &o).await.unwrap();
        assert!(!r.ok && r.bytes_sent == 0 && r.message.contains("déjà installée"));
        drop(link);
        let _ = s.await;
    }

    #[tokio::test]
    async fn recepteur_muet_rien_envoye() {
        let (a, b) = duplex(1024);
        let mut link = a;
        let o = UpgradeOptions {
            identify_timeout: Duration::from_millis(200),
            ..opts()
        };
        let r = upgrade(&mut link, &suf(&[1, 2, 3]), &o).await.unwrap();
        assert!(!r.ok && r.bytes_sent == 0 && r.message.contains("ne répond pas"));
        drop(b);
    }

    #[test]
    fn chargement_du_fichier() {
        let d = tempfile::tempdir().unwrap();
        let p = d.path().join("x.bin");
        std::fs::write(&p, b"abc").unwrap();
        assert!(load_suf(&p).unwrap_err().to_string().contains(".suf"));
        let p = d.path().join("mosaic.SUF");
        std::fs::write(&p, b"").unwrap();
        assert!(load_suf(&p).unwrap_err().to_string().contains("vide"));
        std::fs::write(&p, b"abc").unwrap();
        let s = load_suf(&p).unwrap();
        assert_eq!(s.size, 3);
        assert_eq!(s.sha256.len(), 64);
    }
}

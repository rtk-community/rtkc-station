//! Contrat 18 : mise à jour du firmware du récepteur sur ordre du hub.
//!
//! Double accord : le propriétaire de la station l'a permis (`receiver_updates = true` dans la
//! section `[hub]`), et l'opérateur du hub a donné au jeton la portée `receiver:update`. L'ordre
//! (lu par la boucle du hub, ressource `receiver_update`) n'est exécuté que dans sa fenêtre, avec
//! un fichier dont le manifeste est signé par la clé du hub épinglée (contrat 17) et dont la
//! taille et le SHA-256 correspondent.
//!
//! La chaîne tient le port du récepteur : l'ordre ne s'exécute pas pendant qu'elle tourne. La
//! station télécharge et vérifie le fichier, écrit `receiver/job.json` à côté de ses versions
//! (`STATION_BASE_DIR`), rapporte `running` et s'arrête avec le code 77 ; relancée (systemd,
//! Docker, lanceur), elle exécute la tâche **avant** d'ouvrir ses entrées (`run_pending`), écrit
//! `receiver/result-<id>.json`, puis démarre normalement et rapporte le résultat au hub.
//! Une tâche interrompue (coupure pendant la mise à jour) est rapportée en échec au démarrage
//! suivant, jamais rejouée d'elle-même. Une seule tâche à la fois par station.

use crate::sync::Recover;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Duration;

use anyhow::{Context, Result};
use horodate::Horodate;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};

use crate::hub::{Client, HubHandle};

/// Code de sortie : « relance-moi, une tâche récepteur attend ».
pub const EXIT_RECEIVER_JOB: i32 = 77;
const TICK: Duration = Duration::from_secs(10);
const JOB: &str = "job.json";
const RUNNING: &str = "job.running.json";

/// Dossier des tâches : `<STATION_BASE_DIR>/receiver` (ou à côté de la configuration).
pub fn dir(state_dir: &Path) -> PathBuf {
    state_dir.join("receiver")
}

/// Dossier d'état de la station : `STATION_BASE_DIR`, sinon celui de la configuration.
pub fn state_dir(config_dir: &Path) -> PathBuf {
    std::env::var_os("STATION_BASE_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|| config_dir.to_path_buf())
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct Job {
    pub receiver_update_id: i64,
    pub pipeline: String,
    pub brand: String,
    pub product: String,
    pub version: String,
    pub file: PathBuf,
    pub file_name: String,
    pub sha256: String,
    pub size: u64,
    /// `tcp:hôte:port` ou chemin du port série.
    pub target: String,
    pub baud: u32,
    pub not_after_utc: Horodate,
    pub created_at_utc: Horodate,
    /// Retained signed artifact, never a token or a signing private key.
    /// Historical jobs without proof are refused at restart.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub proof: Option<FirmwareProof>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct FirmwareProof {
    pub hub_url: String,
    pub not_before_utc: Horodate,
    pub manifest: Value,
    pub signature: String,
}

fn authorize_restart(job: &Job, cfg: &crate::config::Config, now: Horodate) -> Result<()> {
    let proof = job
        .proof
        .as_ref()
        .context("preuve signée absente : nouvel ordre requis")?;
    anyhow::ensure!(
        job.receiver_update_id > 0
            && job.created_at_utc <= now
            && proof.not_before_utc <= job.created_at_utc
            && job.created_at_utc <= job.not_after_utc
            && now >= proof.not_before_utc,
        "fenêtre de tâche incohérente"
    );
    let pipeline = cfg
        .pipelines
        .iter()
        .find(|p| p.id == job.pipeline)
        .context("chaîne de la tâche supprimée")?;
    let h = cfg
        .hub
        .iter()
        .find(|h| {
            h.url == proof.hub_url
                && h.pipeline.as_ref().map_or_else(
                    || cfg.pipelines.first().is_some_and(|p| p.id == job.pipeline),
                    |p| p == &job.pipeline,
                )
        })
        .context("liaison Hub de la tâche changée")?;
    anyhow::ensure!(h.receiver_updates, "permission de firmware révoquée");
    let serial = pipeline.inputs.iter().find_map(|i| match i {
        crate::config::Input::Serial { device, baud, .. } => Some((device.as_str(), *baud)),
        _ => None,
    });
    let target = h.receiver_target.as_deref().or_else(|| serial.map(|s| s.0));
    // Match the default used when the running Hub loop prepared the task.
    let baud = h
        .receiver_baud
        .or_else(|| {
            if h.receiver_target.is_none() {
                serial.map(|s| s.1)
            } else {
                None
            }
        })
        .unwrap_or(115_200);
    anyhow::ensure!(
        target == Some(job.target.as_str()) && baud == job.baud,
        "port ou débit de la tâche changé"
    );
    let key = h
        .update_signing_key
        .as_deref()
        .filter(|k| !k.is_empty())
        .context("clé publique non épinglée dans la configuration actuelle")?;
    let body = json!({"firmware": {
        "brand": job.brand, "product": job.product, "version": job.version,
        "file_name": job.file_name, "size": job.size, "sha256": job.sha256,
        "manifest": proof.manifest, "signature": proof.signature,
    }});
    check_order(&body, key).map_err(anyhow::Error::msg)?;
    Ok(())
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq)]
pub struct JobResult {
    pub receiver_update_id: i64,
    pub pipeline: String,
    /// `installed`, `failed` (fichier envoyé, version non confirmée) ou `refused` (rien envoyé).
    pub state: String,
    pub before_version: Option<String>,
    pub after_version: Option<String>,
    pub reason: String,
    pub at_utc: Horodate,
}

fn write_json<T: Serialize>(p: &Path, v: &T) -> Result<()> {
    use std::io::Write;
    let bytes = serde_json::to_vec_pretty(v)?;
    anyhow::ensure!(bytes.len() <= 64 * 1024, "tâche trop longue");
    let parent = p.parent().context("tâche sans dossier")?;
    let tmp = parent.join(format!(".job-{}.tmp", uuid::Uuid::new_v4()));
    let mut options = std::fs::OpenOptions::new();
    options.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.mode(0o600).custom_flags(libc::O_NOFOLLOW);
    }
    let mut file = options.open(&tmp)?;
    let result = (|| -> Result<()> {
        file.write_all(&bytes)?;
        file.sync_all()?;
        std::fs::rename(&tmp, p)?;
        std::fs::File::open(parent)?.sync_all()?;
        Ok(())
    })();
    if result.is_err() {
        let _ = std::fs::remove_file(&tmp);
    }
    result
}

fn file_name_ok(name: &str) -> bool {
    !name.is_empty()
        && name.len() <= 128
        && name.as_bytes()[0].is_ascii_alphanumeric()
        && name
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || b"._-+".contains(&c))
        && !name.contains("..")
}

fn managed_firmware(job: &Job, directory: &Path) -> Result<PathBuf> {
    anyhow::ensure!(
        job.receiver_update_id > 0 && file_name_ok(&job.file_name),
        "identité de fichier invalide"
    );
    let expected = directory.join(format!("{}-{}", job.receiver_update_id, job.file_name));
    anyhow::ensure!(job.file == expected, "fichier hors de la tâche : refus");
    Ok(expected)
}

fn read_firmware(path: &Path, expected: u64) -> Result<Vec<u8>> {
    use std::io::Read;
    anyhow::ensure!(
        expected > 0 && expected <= crate::firmware::MAX_SUF_BYTES,
        "taille firmware invalide"
    );
    let mut options = std::fs::OpenOptions::new();
    options.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let file = options.open(path)?;
    let meta = file.metadata()?;
    anyhow::ensure!(
        meta.is_file() && meta.len() == expected,
        "fichier altéré ou non ordinaire"
    );
    let mut bytes = Vec::new();
    file.take(expected + 1).read_to_end(&mut bytes)?;
    anyhow::ensure!(bytes.len() as u64 == expected, "taille du fichier altérée");
    Ok(bytes)
}

fn write_firmware_new(path: &Path, bytes: &[u8]) -> std::io::Result<()> {
    use std::io::Write;
    let mut options = std::fs::OpenOptions::new();
    options.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.mode(0o600).custom_flags(libc::O_NOFOLLOW);
    }
    let mut file = options.open(path)?;
    file.write_all(bytes)?;
    file.sync_all()?;
    std::fs::File::open(path.parent().unwrap_or(Path::new(".")))?.sync_all()
}

struct JobGuard {
    _lock: std::fs::File,
    _directory: std::fs::File,
    path: PathBuf,
}

impl JobGuard {
    fn firmware(&self, job: &Job, logical: &Path) -> Result<PathBuf> {
        let file = managed_firmware(job, logical)?;
        Ok(self
            .path
            .join(file.file_name().context("firmware sans nom")?))
    }
}

fn job_lock(directory: &Path) -> Result<JobGuard> {
    #[cfg(target_os = "linux")]
    let retained = crate::archive_dir::open(directory)?;
    #[cfg(not(target_os = "linux"))]
    let retained = std::fs::File::open(directory)?;
    #[cfg(target_os = "linux")]
    let path = crate::archive_dir::anchor(&retained);
    #[cfg(not(target_os = "linux"))]
    let path = directory.to_path_buf();
    anyhow::ensure!(
        std::fs::symlink_metadata(directory)?.is_dir(),
        "dossier des tâches invalide"
    );
    let mut options = std::fs::OpenOptions::new();
    options.read(true).write(true).create(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options
            .mode(0o600)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let file = options.open(path.join(".job.lock"))?;
    let meta = file.metadata()?;
    anyhow::ensure!(meta.is_file(), "verrou de tâche invalide");
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        anyhow::ensure!(
            meta.nlink() == 1
                && meta.mode() & 0o077 == 0
                && meta.uid() == unsafe { libc::geteuid() },
            "verrou de tâche non privé"
        );
    }
    file.try_lock()
        .context("une tâche récepteur est déjà en cours")?;
    Ok(JobGuard {
        _lock: file,
        _directory: retained,
        path,
    })
}

fn queue_job(directory: &Path, job: &Job, bytes: &[u8]) -> Result<()> {
    let guard = job_lock(directory)?;
    for name in [JOB, RUNNING] {
        match std::fs::symlink_metadata(guard.path.join(name)) {
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
            _ => anyhow::bail!("une tâche récepteur attend déjà ou ne peut être inspectée"),
        }
    }
    let file = guard.firmware(job, directory)?;
    anyhow::ensure!(
        bytes.len() as u64 == job.size
            && job.size <= crate::firmware::MAX_SUF_BYTES
            && crate::firmware::sha256_hex(bytes) == job.sha256,
        "firmware différent de la tâche"
    );
    write_firmware_new(&file, bytes)?;
    write_json(&guard.path.join(JOB), job)
}

fn result_path(d: &Path, id: i64) -> PathBuf {
    d.join(format!("result-{id}.json"))
}

/// Vérifie l'ordre lu sur le hub : manifeste signé (clé épinglée), champs concordants, marque
/// connue. Rend (marque, produit, version, nom, taille, SHA-256).
pub fn check_order(
    body: &Value,
    pinned_key: &str,
) -> Result<(String, String, String, String, u64, String), String> {
    let f = &body["firmware"];
    let m = &f["manifest"];
    if pinned_key.is_empty() {
        return Err("clé de signature du hub inconnue".into());
    }
    if !crate::update::verify(pinned_key, m, f["signature"].as_str().unwrap_or("")) {
        return Err("signature du manifeste invalide".into());
    }
    if m["kind"] != "receiver_firmware" {
        return Err("manifeste d'une autre nature".into());
    }
    for k in ["brand", "product", "version", "file_name", "size", "sha256"] {
        if m[k] != f[k] {
            return Err(format!("champ {k} différent du manifeste signé"));
        }
    }
    let brand = m["brand"].as_str().unwrap_or("").to_string();
    if !matches!(brand.as_str(), "septentrio" | "unicore") {
        return Err(format!("marque non prise en charge : {brand}"));
    }
    let sha = m["sha256"].as_str().unwrap_or("").to_string();
    let size = m["size"].as_u64().unwrap_or(0);
    if sha.len() != 64
        || !sha.bytes().all(|c| c.is_ascii_hexdigit())
        || size == 0
        || size > crate::firmware::MAX_SUF_BYTES
    {
        return Err("taille ou empreinte absente".into());
    }
    let name = m["file_name"].as_str().unwrap_or("").to_string();
    if !file_name_ok(&name) {
        return Err("nom de fichier invalide".into());
    }
    Ok((
        brand,
        m["product"].as_str().unwrap_or("").to_string(),
        m["version"].as_str().unwrap_or("").to_string(),
        name,
        size,
        sha,
    ))
}

/// Au démarrage, avant d'ouvrir les entrées : exécute la tâche en attente, s'il y en a une.
pub async fn run_pending(
    state_dir: &Path,
    config_dir: &Path,
    cfg: &crate::config::Config,
) -> Option<JobResult> {
    let d = dir(state_dir);
    if !std::fs::symlink_metadata(&d).ok()?.is_dir() {
        tracing::error!("récepteur : dossier de tâches non ordinaire ; reprise refusée");
        return None;
    }
    let guard = match job_lock(&d) {
        Ok(lock) => lock,
        Err(e) => {
            tracing::error!("récepteur : tâche non acquise ({e})");
            return None;
        }
    };
    let logical = d;
    let d = &guard.path;
    // Tâche commencée et jamais finie : coupure pendant la mise à jour.
    if let Some(b) = crate::update::read_json(&d.join(RUNNING)) {
        if let Ok(job) = serde_json::from_value::<Job>(b) {
            let r = JobResult {
                receiver_update_id: job.receiver_update_id,
                pipeline: job.pipeline.clone(),
                state: "failed".into(),
                before_version: None,
                after_version: None,
                reason: "mise à jour interrompue (redémarrage pendant l'opération) : vérifier le récepteur".into(),
                at_utc: Horodate::now(),
            };
            if write_json(&result_path(d, job.receiver_update_id), &r).is_ok() {
                let _ = std::fs::remove_file(d.join(RUNNING));
                if let Ok(file) = guard.firmware(&job, &logical) {
                    let _ = std::fs::remove_file(file);
                }
            }
            tracing::error!("récepteur : {}", r.reason);
            return Some(r);
        }
    }
    // An invalid running marker is not permission to start another task.
    if std::fs::symlink_metadata(d.join(RUNNING)).is_ok() {
        tracing::error!("récepteur : marqueur de tâche commencée illisible ; reprise refusée");
        return None;
    }
    let b = crate::update::read_json(&d.join(JOB))?;
    let job: Job = match serde_json::from_value(b) {
        Ok(j) => j,
        Err(e) => {
            tracing::error!("récepteur : tâche illisible ({e}) : écartée");
            let _ = std::fs::rename(d.join(JOB), d.join("job.illisible.json"));
            return None;
        }
    };
    // Marqueur posé avant de toucher au récepteur.
    if std::fs::rename(d.join(JOB), d.join(RUNNING)).is_err() {
        return None;
    }
    // No command before the interrupted-task marker has reached stable storage.
    if std::fs::File::open(d).and_then(|f| f.sync_all()).is_err() {
        tracing::error!("récepteur : marqueur non synchronisé ; rien n'est envoyé");
        return None;
    }
    // Le chien de garde systemd est armé dès le lancement, et la boucle de surveillance (qui le
    // nourrit) ne tourne pas encore : battement pendant toute l'opération sur le récepteur.
    let keepalive = crate::system::WatchdogKeepalive::start();
    let r = execute(&job, config_dir, &logical, &guard, cfg).await;
    drop(keepalive);
    if write_json(&result_path(d, job.receiver_update_id), &r).is_ok() {
        let _ = std::fs::remove_file(d.join(RUNNING));
        if let Ok(file) = guard.firmware(&job, &logical) {
            let _ = std::fs::remove_file(file);
        }
    }
    Some(r)
}

async fn execute(
    job: &Job,
    config_dir: &Path,
    directory: &Path,
    guard: &JobGuard,
    cfg: &crate::config::Config,
) -> JobResult {
    let mut r = JobResult {
        receiver_update_id: job.receiver_update_id,
        pipeline: job.pipeline.clone(),
        state: "refused".into(),
        before_version: None,
        after_version: None,
        reason: String::new(),
        at_utc: Horodate::now(),
    };
    // Fenêtre : un quart d'heure de grâce pour le redémarrage.
    if job
        .not_after_utc
        .checked_add(horodate::Duration::minutes(15))
        .is_none_or(|until| Horodate::now() > until)
    {
        r.reason = "fenêtre de l'ordre dépassée au redémarrage : rien n'a été envoyé".into();
        return r;
    }
    if let Err(e) = authorize_restart(job, cfg, Horodate::now()) {
        r.reason = format!("autorisation au redémarrage refusée ({e}) : rien n'a été envoyé");
        return r;
    }
    let bytes = match guard
        .firmware(job, directory)
        .and_then(|p| read_firmware(&p, job.size))
    {
        Ok(b) => b,
        Err(e) => {
            r.reason = format!("fichier téléchargé illisible ({e}) : rien n'a été envoyé");
            return r;
        }
    };
    if bytes.len() as u64 != job.size || crate::firmware::sha256_hex(&bytes) != job.sha256 {
        r.reason =
            "fichier altéré depuis le téléchargement (taille ou SHA-256) : rien n'a été envoyé"
                .into();
        return r;
    }
    tracing::warn!(
        "récepteur : mise à jour {} {} {} sur {} (ordre du hub n° {})",
        job.brand,
        job.product,
        job.version,
        job.target,
        job.receiver_update_id
    );
    let out = match job.brand.as_str() {
        "septentrio" => run_septentrio(job, bytes, config_dir).await,
        "unicore" => run_unicore(job, bytes).await,
        b => Err(anyhow::anyhow!("marque non prise en charge : {b}")),
    };
    match out {
        Ok((ok, sent, before, after, msg, journal)) => {
            crate::firmware::journal_value(config_dir, &journal);
            r.before_version = before;
            r.after_version = after;
            r.state = if ok {
                "installed"
            } else if sent == 0 {
                "refused"
            } else {
                "failed"
            }
            .into();
            r.reason = msg;
        }
        Err(e) => {
            r.reason = format!("liaison avec le récepteur : {e:#} ; rien n'a été envoyé");
        }
    }
    r.at_utc = Horodate::now();
    tracing::warn!("récepteur : {} — {}", r.state, r.reason);
    r
}

type Outcome = (bool, u64, Option<String>, Option<String>, String, Value);

/// Mise à jour lancée depuis la page (maintenance du récepteur, entrée en pause) : mêmes
/// procédures que sur ordre du hub, sans manifeste ; la version attendue est facultative.
pub async fn flash_local(
    brand: &str,
    file_name: &str,
    bytes: Vec<u8>,
    target: &str,
    baud: u32,
    expect_version: Option<String>,
    config_dir: &Path,
) -> Result<Value> {
    let sha = crate::firmware::sha256_hex(&bytes);
    let size = bytes.len() as u64;
    let out = match brand {
        "septentrio" => {
            let suf = crate::firmware::SufFile {
                name: file_name.to_string(),
                size,
                sha256: sha.clone(),
                bytes,
            };
            let o = crate::firmware::UpgradeOptions {
                expect_version: expect_version.clone().filter(|v| !v.is_empty()),
                login: crate::rxlogin::RxLogin::load(config_dir)?,
                ..Default::default()
            };
            let t = target.to_string();
            open_and(target, baud, |mut link| async move {
                let r = crate::firmware::upgrade(&mut link, &suf, &o).await?;
                let journal = json!({
                    "at_utc": Horodate::now().to_rfc3339_secs(),
                    "device": t, "file": r.file, "size": r.size, "sha256": r.sha256,
                    "product": r.before.product, "before": r.before.firmware,
                    "after": r.after.as_ref().and_then(|a| a.firmware.clone()),
                    "bytes_sent": r.bytes_sent, "ok": r.ok, "message": r.message, "order": "page",
                });
                Ok((
                    r.ok,
                    r.bytes_sent,
                    r.before.firmware.clone(),
                    r.after.as_ref().and_then(|a| a.firmware.clone()),
                    r.message.clone(),
                    journal,
                ))
            })
            .await?
        }
        "unicore" => {
            let product = crate::firmware_unicore::pkg_product(&bytes)
                .context("paquet Unicore sans produit lisible dans l'en-tête")?;
            let job = Job {
                receiver_update_id: 0,
                pipeline: String::new(),
                brand: "unicore".into(),
                product,
                version: expect_version.clone().unwrap_or_default(),
                file: PathBuf::new(),
                file_name: file_name.to_string(),
                sha256: sha.clone(),
                size,
                target: target.to_string(),
                baud,
                not_after_utc: Horodate::now(),
                created_at_utc: Horodate::now(),
                proof: None,
            };
            run_unicore(&job, bytes).await?
        }
        b => anyhow::bail!("marque non prise en charge : {b}"),
    };
    let (ok, sent, before, after, msg, mut journal) = out;
    journal["order"] = json!("page");
    crate::firmware::journal_value(config_dir, &journal);
    let state = if ok {
        "installed"
    } else if sent == 0 {
        "refused"
    } else {
        "failed"
    };
    tracing::warn!("récepteur (maintenance) : {state} — {msg}");
    Ok(json!({
        "state": state, "bytes_sent": sent, "before_version": before, "after_version": after,
        "reason": msg, "sha256": sha, "size": size,
    }))
}

async fn open_and<F, Fut>(target: &str, baud: u32, f: F) -> Result<Outcome>
where
    F: FnOnce(Box<dyn Link>) -> Fut,
    Fut: std::future::Future<Output = Result<Outcome>>,
{
    let link: Box<dyn Link> = match target.strip_prefix("tcp:") {
        Some(addr) => Box::new(
            tokio::net::TcpStream::connect(addr)
                .await
                .with_context(|| format!("connexion à {addr}"))?,
        ),
        None => Box::new(crate::apply::open_serial(target, baud)?),
    };
    f(link).await
}

/// Liaison quelconque vers le récepteur (port série ou TCP).
pub trait Link: tokio::io::AsyncRead + tokio::io::AsyncWrite + Unpin + Send {}
impl<T: tokio::io::AsyncRead + tokio::io::AsyncWrite + Unpin + Send> Link for T {}

async fn run_septentrio(job: &Job, bytes: Vec<u8>, config_dir: &Path) -> Result<Outcome> {
    let suf = crate::firmware::SufFile {
        name: job.file_name.clone(),
        size: bytes.len() as u64,
        sha256: job.sha256.clone(),
        bytes,
    };
    let o = crate::firmware::UpgradeOptions {
        expect_version: Some(job.version.clone()),
        expect_product: Some(job.product.clone()),
        login: crate::rxlogin::RxLogin::load(config_dir)?,
        ..Default::default()
    };
    let target = job.target.clone();
    open_and(&job.target, job.baud, |mut link| async move {
        let r = crate::firmware::upgrade(&mut link, &suf, &o).await?;
        let journal = json!({
            "at_utc": Horodate::now().to_rfc3339_secs(),
            "device": target, "file": r.file, "size": r.size, "sha256": r.sha256,
            "product": r.before.product, "before": r.before.firmware,
            "after": r.after.as_ref().and_then(|a| a.firmware.clone()),
            "bytes_sent": r.bytes_sent, "ok": r.ok, "message": r.message, "order": "hub",
        });
        Ok((
            r.ok,
            r.bytes_sent,
            r.before.firmware.clone(),
            r.after.as_ref().and_then(|a| a.firmware.clone()),
            r.message.clone(),
            journal,
        ))
    })
    .await
}

async fn run_unicore(job: &Job, bytes: Vec<u8>) -> Result<Outcome> {
    let product = crate::firmware_unicore::pkg_product(&bytes).unwrap_or_default();
    if !product.eq_ignore_ascii_case(&job.product) {
        return Ok((
            false,
            0,
            None,
            None,
            format!(
                "paquet fait pour {product}, ordre pour {} : rien n'a été envoyé",
                job.product
            ),
            json!({ "file": job.file_name, "ok": false, "order": "hub", "message": "produit du paquet différent" }),
        ));
    }
    let pkg = crate::firmware_unicore::PkgFile {
        name: job.file_name.clone(),
        size: bytes.len() as u64,
        sha256: job.sha256.clone(),
        product,
        bytes,
    };
    let digits: String = job
        .version
        .find("Build")
        .map(|i| &job.version[i + 5..])
        .unwrap_or(&job.version)
        .chars()
        .take_while(|c| c.is_ascii_digit())
        .collect();
    let o = crate::firmware_unicore::Options {
        expect_build: digits.parse().ok(),
        ..Default::default()
    };
    let target = job.target.clone();
    open_and(&job.target, job.baud, |mut link| async move {
        let r = crate::firmware_unicore::upgrade(&mut link, &pkg, &o).await?;
        let journal = json!({
            "at_utc": Horodate::now().to_rfc3339_secs(),
            "device": target, "file": r.file, "size": r.size, "sha256": r.sha256, "product": r.product,
            "before": r.before.as_ref().map(|v| v.firmware.clone()),
            "after": r.after.as_ref().map(|v| v.firmware.clone()),
            "packets": r.packets, "resent": r.resent, "bytes_sent": r.bytes_sent,
            "verified": r.verified, "ok": r.ok, "message": r.message, "order": "hub",
        });
        Ok((
            r.ok,
            r.bytes_sent,
            r.before.as_ref().map(|v| v.firmware.clone()),
            r.after.as_ref().map(|v| v.firmware.clone()),
            r.message.clone(),
            journal,
        ))
    })
    .await
}

fn set_status(st: &HubHandle, v: Value) {
    st.recover().receiver_update = v;
}

#[derive(Debug, PartialEq, Eq)]
enum ReportOutcome {
    Accepted,
    Retry,
    Refused,
}

async fn report(client: &Client, id: i64, body: &Value) -> ReportOutcome {
    for attempt in 0..3u64 {
        match client
            .post_json(
                &format!("/api/v1/station/receiver-update/{id}/report"),
                body,
            )
            .await
        {
            Ok(_) => return ReportOutcome::Accepted,
            // Ordre inconnu ou déjà clos côté hub : rien de plus à dire.
            Err(e) if matches!(e.http, Some(404) | Some(409)) => return ReportOutcome::Accepted,
            Err(e) => {
                tracing::warn!("récepteur : rapport refusé : {e}");
                if !e.retryable {
                    return ReportOutcome::Refused;
                }
                tokio::time::sleep(Duration::from_secs(3 * (attempt + 1))).await;
            }
        }
    }
    ReportOutcome::Retry
}

#[derive(Debug)]
struct ResultSnapshot {
    name: String,
    file: std::fs::File,
    digest: ring::digest::Digest,
}

fn result_bytes(file: &std::fs::File) -> Result<Vec<u8>> {
    use std::io::{Read, Seek};
    anyhow::ensure!(file.metadata()?.len() <= 64 * 1024, "résultat trop long");
    let mut reader = file;
    reader.rewind()?;
    let mut bytes = Vec::new();
    reader.take(64 * 1024 + 1).read_to_end(&mut bytes)?;
    anyhow::ensure!(bytes.len() <= 64 * 1024, "résultat trop long");
    Ok(bytes)
}

impl ResultSnapshot {
    fn unchanged(&self, path: &Path) -> Result<()> {
        let current = std::fs::symlink_metadata(path)?;
        let held = self.file.metadata()?;
        anyhow::ensure!(
            current.is_file(),
            "résultat remplacé par un fichier non ordinaire"
        );
        #[cfg(unix)]
        {
            use std::os::unix::fs::MetadataExt;
            anyhow::ensure!(
                current.dev() == held.dev() && current.ino() == held.ino(),
                "identité du résultat changée"
            );
        }
        #[cfg(not(unix))]
        anyhow::ensure!(
            current.len() == held.len() && current.modified()? == held.modified()?,
            "résultat changé"
        );
        let digest = ring::digest::digest(&ring::digest::SHA256, &result_bytes(&self.file)?);
        anyhow::ensure!(
            digest.as_ref() == self.digest.as_ref(),
            "contenu du résultat changé"
        );
        Ok(())
    }
}

/// Répertoire de résultats retenu pendant les échanges réseau, sans suivre d'ancêtre Linux.
struct ResultDirectory {
    file: std::fs::File,
    path: PathBuf,
}

impl ResultDirectory {
    fn create(logical: &Path) -> Result<Self> {
        #[cfg(target_os = "linux")]
        let file = crate::archive_dir::create(logical)?;
        #[cfg(not(target_os = "linux"))]
        let file = {
            std::fs::create_dir_all(logical)?;
            std::fs::File::open(logical)?
        };
        #[cfg(target_os = "linux")]
        let path = crate::archive_dir::anchor(&file);
        #[cfg(not(target_os = "linux"))]
        let path = logical.to_path_buf();
        Ok(Self { file, path })
    }

    fn admit_order(&self, id: i64, body: &Value) -> Result<()> {
        anyhow::ensure!(
            id > 0 && body["state"].as_str() != Some("running"),
            "ordre déjà lancé ou identifiant invalide"
        );
        let name = format!("result-{id}.json");
        for path in [self.path.join(&name), self.path.join("history").join(&name)] {
            match std::fs::symlink_metadata(path) {
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => (),
                _ => anyhow::bail!("résultat présent ou stockage incertain : rejeu interdit"),
            }
        }
        // A dangling history symlink must not turn into an apparent empty history.
        match std::fs::symlink_metadata(self.path.join("history")) {
            Ok(meta) => anyhow::ensure!(meta.is_dir(), "historique non ordinaire"),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => (),
            Err(e) => return Err(e.into()),
        }
        Ok(())
    }

    fn snapshot(&self, name: &str) -> Result<(ResultSnapshot, Vec<u8>)> {
        anyhow::ensure!(file_name_ok(name), "nom de résultat invalide");
        let file = {
            let mut options = std::fs::OpenOptions::new();
            options.read(true);
            #[cfg(unix)]
            {
                use std::os::unix::fs::OpenOptionsExt;
                options.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
            }
            let file = options.open(self.path.join(name))?;
            anyhow::ensure!(file.metadata()?.is_file(), "résultat non ordinaire");
            file
        };
        #[cfg(unix)]
        {
            use std::os::unix::fs::MetadataExt;
            let meta = file.metadata()?;
            if meta.nlink() != 1 {
                anyhow::ensure!(meta.nlink() == 2, "nombre de liens du résultat inattendu");
                #[cfg(target_os = "linux")]
                let history =
                    crate::archive_dir::child(&self.file, std::ffi::OsStr::new("history"))?;
                #[cfg(target_os = "linux")]
                let path = crate::archive_dir::anchor(&history).join(name);
                #[cfg(not(target_os = "linux"))]
                let path = self.path.join("history").join(name);
                let retained = std::fs::symlink_metadata(path)?;
                anyhow::ensure!(
                    retained.is_file()
                        && retained.dev() == meta.dev()
                        && retained.ino() == meta.ino(),
                    "liens étrangers au résultat"
                );
            }
        }
        let bytes = result_bytes(&file)?;
        let digest = ring::digest::digest(&ring::digest::SHA256, &bytes);
        Ok((
            ResultSnapshot {
                name: name.into(),
                file,
                digest,
            },
            bytes,
        ))
    }

    fn pending(
        &self,
        pipeline: &str,
        entry_limit: usize,
        result_limit: usize,
    ) -> Result<Vec<(ResultSnapshot, JobResult)>> {
        let mut pending = Vec::new();
        for (seen, entry) in std::fs::read_dir(&self.path)?.enumerate() {
            anyhow::ensure!(
                seen < entry_limit,
                "inventaire des résultats incomplet : trop d'entrées"
            );
            let entry = entry?;
            if !entry.file_type()?.is_file() {
                continue;
            }
            let name = entry.file_name();
            let Some(name) = name.to_str() else { continue };
            let Some(id) = name
                .strip_prefix("result-")
                .and_then(|s| s.strip_suffix(".json"))
                .and_then(|s| s.parse::<i64>().ok())
            else {
                continue;
            };
            if id <= 0 || name != format!("result-{id}.json") {
                continue;
            }
            let (snapshot, bytes) = self.snapshot(name)?;
            let Ok(result) = serde_json::from_slice::<JobResult>(&bytes) else {
                continue;
            };
            if result.pipeline != pipeline || result.receiver_update_id != id {
                continue;
            }
            anyhow::ensure!(
                pending.len() < result_limit,
                "inventaire des résultats incomplet : trop de résultats"
            );
            pending.push((snapshot, result));
        }
        Ok(pending)
    }

    fn archive(&self, snapshot: &ResultSnapshot) -> Result<()> {
        let name = &snapshot.name;
        let source = self.path.join(name);
        snapshot.unchanged(&source)?;
        let history = self.path.join("history");
        match std::fs::create_dir(&history) {
            Ok(()) => self.file.sync_all()?,
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => (),
            Err(e) => return Err(e.into()),
        }
        #[cfg(target_os = "linux")]
        let retained = crate::archive_dir::child(&self.file, std::ffi::OsStr::new("history"))?;
        #[cfg(target_os = "linux")]
        let history = crate::archive_dir::anchor(&retained);
        #[cfg(not(target_os = "linux"))]
        let retained = {
            anyhow::ensure!(
                std::fs::symlink_metadata(&history)?.is_dir(),
                "historique non ordinaire"
            );
            std::fs::File::open(&history)?
        };
        // Publication exclusive : une ancienne preuve ne doit jamais être remplacée.
        let destination = history.join(name);
        match std::fs::hard_link(&source, &destination) {
            Ok(()) => (),
            // A crash after link publication leaves both names. Only the exact held
            // inode with unchanged content is an idempotent completion.
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {
                snapshot.unchanged(&destination)?;
            }
            Err(e) => return Err(e.into()),
        }
        retained.sync_all()?;
        snapshot.unchanged(&destination)?;
        snapshot.unchanged(&source)?;
        std::fs::remove_file(source)?;
        self.file.sync_all()?;
        Ok(())
    }
}

/// Boucle d'une liaison au hub (une chaîne) : rapporte les résultats en attente, puis lit l'ordre
/// et prépare la tâche dans sa fenêtre.
#[allow(clippy::too_many_arguments)]
pub async fn run(
    client: Arc<Client>,
    state_dir: PathBuf,
    st: HubHandle,
    pipeline: String,
    hub_url: String,
    target: String,
    baud: u32,
    pinned_key: Option<String>,
) {
    let logical = dir(&state_dir);
    let results = match ResultDirectory::create(&logical) {
        Ok(results) => Arc::new(results),
        Err(e) => {
            set_status(
                &st,
                json!({"state":"refused", "reason":format!("stockage des tâches : {e}"), "target":target}),
            );
            return;
        }
    };
    let d = &results.path;
    set_status(&st, json!({ "state": "idle", "target": target }));
    // 1. Inventaire complet et borné avant tout envoi, hors du fil asynchrone.
    let inventory_directory = results.clone();
    let inventory_pipeline = pipeline.clone();
    let pending = match tokio::task::spawn_blocking(move || {
        inventory_directory.pending(&inventory_pipeline, 4096, 128)
    })
    .await
    {
        Ok(Ok(pending)) => pending,
        outcome => {
            tracing::error!("récepteur : inventaire des résultats refusé ({outcome:?})");
            set_status(
                &st,
                json!({"state":"refused", "reason":"inventaire des résultats incomplet ou illisible : revue locale requise", "target":target}),
            );
            return;
        }
    };
    for (snapshot, r) in pending {
        set_status(
            &st,
            json!({ "state": r.state, "receiver_update_id": r.receiver_update_id,
                        "before_version": r.before_version, "after_version": r.after_version,
                        "reason": r.reason, "at_utc": r.at_utc, "target": target }),
        );
        let body = json!({ "state": r.state, "reason": r.reason,
                               "before_version": r.before_version, "after_version": r.after_version });
        // Le hub peut être injoignable au démarrage : on réessaie jusqu'à ce qu'il réponde.
        let mut delay = 5;
        let accepted = loop {
            match report(&client, r.receiver_update_id, &body).await {
                ReportOutcome::Accepted => break true,
                ReportOutcome::Refused => break false,
                ReportOutcome::Retry => {
                    tokio::time::sleep(Duration::from_secs(delay)).await;
                    delay = (delay * 2).min(300);
                }
            }
        };
        if !accepted {
            set_status(
                &st,
                json!({"state":"report_refused", "receiver_update_id":r.receiver_update_id,
                "reason":"rapport refusé définitivement ; preuve locale conservée", "target":target}),
            );
            continue;
        }
        if let Err(e) = results.archive(&snapshot) {
            tracing::error!("récepteur : résultat conservé, archivage refusé ({e})");
        }
    }
    // 2. Ordres.
    let mut busy: Option<i64> = None;
    loop {
        tokio::time::sleep(TICK).await;
        if pinned_key.is_none() {
            set_status(
                &st,
                json!({"state":"disabled", "reason":"clé publique de firmware à épingler dans la configuration", "target":target}),
            );
            continue;
        }
        let body = st
            .recover()
            .resources
            .get("receiver_update")
            .map(|r| r.body.clone())
            .unwrap_or(Value::Null);
        let Some(id) = body["receiver_update_id"].as_i64() else {
            let keep = matches!(
                st.recover().receiver_update["state"].as_str(),
                Some("installed" | "failed" | "refused")
            );
            if !keep {
                match body["unavailable"].as_str() {
                    Some(code) => set_status(
                        &st,
                        json!({ "state": "unavailable", "reason": code, "target": target }),
                    ),
                    None => set_status(&st, json!({ "state": "idle", "target": target })),
                }
            }
            continue;
        };
        if busy == Some(id) {
            continue;
        }
        if let Err(reason) = results.admit_order(id, &body) {
            set_status(
                &st,
                json!({"state":"refused", "receiver_update_id":id,
                "reason":reason.to_string(), "target":target}),
            );
            continue;
        }
        let version = body["firmware"]["version"]
            .as_str()
            .unwrap_or("?")
            .to_string();
        let product = body["firmware"]["product"]
            .as_str()
            .unwrap_or("?")
            .to_string();
        let nb = body["not_before_utc"]
            .as_str()
            .and_then(|s| s.parse::<Horodate>().ok());
        let na = body["not_after_utc"]
            .as_str()
            .and_then(|s| s.parse::<Horodate>().ok());
        let (Some(nb), Some(na)) = (nb, na) else {
            continue;
        };
        let now = Horodate::now();
        if now < nb {
            set_status(
                &st,
                json!({ "state": "planned", "receiver_update_id": id, "product": product,
                        "version": version, "not_before_utc": nb, "target": target }),
            );
            continue;
        }
        if now > na {
            set_status(
                &st,
                json!({ "state": "window_passed", "receiver_update_id": id, "version": version, "target": target }),
            );
            continue;
        }
        if d.join(JOB).exists() || d.join(RUNNING).exists() {
            // Une autre chaîne (Master) a déjà une tâche : chacune son tour.
            set_status(
                &st,
                json!({ "state": "waiting", "receiver_update_id": id, "version": version,
                        "reason": "une autre mise à jour de récepteur est en cours", "target": target }),
            );
            continue;
        }
        busy = Some(id);
        let (brand, product, version, file_name, size, sha) = match check_order(
            &body,
            pinned_key.as_deref().unwrap_or(""),
        ) {
            Ok(v) => v,
            Err(e) => {
                tracing::error!("récepteur : ordre n° {id} refusé : {e}");
                set_status(
                    &st,
                    json!({ "state": "refused", "receiver_update_id": id, "reason": e, "target": target }),
                );
                report(&client, id, &json!({ "state": "refused", "reason": e })).await;
                continue;
            }
        };
        set_status(
            &st,
            json!({ "state": "downloading", "receiver_update_id": id, "product": product,
                    "version": version, "target": target }),
        );
        report(&client, id, &json!({ "state": "downloading" })).await;
        let url = body["firmware"]["url"].as_str().unwrap_or("").to_string();
        let bytes = match crate::update::download(&client, &url, size).await {
            Ok(b) => b,
            Err(e) => {
                let reason = format!("téléchargement : {e}");
                set_status(
                    &st,
                    json!({ "state": "refused", "receiver_update_id": id, "reason": reason, "target": target }),
                );
                report(
                    &client,
                    id,
                    &json!({ "state": "refused", "reason": reason }),
                )
                .await;
                continue;
            }
        };
        if bytes.len() as u64 != size || crate::firmware::sha256_hex(&bytes) != sha {
            let reason = "fichier reçu différent du manifeste (taille ou SHA-256)".to_string();
            set_status(
                &st,
                json!({ "state": "refused", "receiver_update_id": id, "reason": reason, "target": target }),
            );
            report(
                &client,
                id,
                &json!({ "state": "refused", "reason": reason }),
            )
            .await;
            continue;
        }
        let file = logical.join(format!("{id}-{file_name}"));
        let job = Job {
            receiver_update_id: id,
            pipeline: pipeline.clone(),
            brand,
            product: product.clone(),
            version: version.clone(),
            file: file.clone(),
            file_name,
            sha256: sha,
            size,
            target: target.clone(),
            baud,
            not_after_utc: na,
            created_at_utc: Horodate::now(),
            proof: Some(FirmwareProof {
                hub_url: hub_url.clone(),
                not_before_utc: nb,
                manifest: body["firmware"]["manifest"].clone(),
                signature: body["firmware"]["signature"]
                    .as_str()
                    .unwrap_or("")
                    .to_string(),
            }),
        };
        let Some(permit) = crate::settings::WritePermit::acquire() else {
            set_status(
                &st,
                json!({"state":"deferred", "receiver_update_id":id,
                "reason":"configuration ou autre mise à jour en cours ; reprise au redémarrage"}),
            );
            return;
        };
        if let Err(e) = queue_job(&logical, &job, &bytes) {
            drop(permit);
            let reason = format!("écriture de la tâche : {e}");
            set_status(
                &st,
                json!({ "state": "refused", "receiver_update_id": id, "reason": reason, "target": target }),
            );
            report(
                &client,
                id,
                &json!({ "state": "refused", "reason": reason }),
            )
            .await;
            continue;
        }
        permit.commit();
        set_status(
            &st,
            json!({ "state": "running", "receiver_update_id": id, "product": product,
                    "version": version, "target": target }),
        );
        report(&client, id, &json!({ "state": "running" })).await;
        tracing::warn!(
            "récepteur : {product} {version} téléchargé et vérifié ; arrêt de la chaîne pour la mise à jour (code {EXIT_RECEIVER_JOB})"
        );
        tokio::time::sleep(Duration::from_millis(500)).await;
        std::process::exit(EXIT_RECEIVER_JOB);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use ring::signature::{Ed25519KeyPair, KeyPair};

    fn signed(m: &Value) -> (String, String) {
        let rng = ring::rand::SystemRandom::new();
        let pkcs8 = Ed25519KeyPair::generate_pkcs8(&rng).unwrap();
        let k = Ed25519KeyPair::from_pkcs8(pkcs8.as_ref()).unwrap();
        use base64::Engine;
        let b64 = base64::engine::general_purpose::STANDARD;
        let public = format!("ed25519:{}", b64.encode(k.public_key().as_ref()));
        let sig = format!(
            "ed25519:{}",
            b64.encode(k.sign(crate::update::canonical(m).as_bytes()).as_ref())
        );
        (public, sig)
    }

    fn order(m: &Value, sig: &str) -> Value {
        let mut f = m.clone();
        f["manifest"] = m.clone();
        f["signature"] = sig.into();
        json!({ "receiver_update_id": 4, "firmware": f })
    }

    fn authorized_fixture(job: &mut Job) -> crate::config::Config {
        let manifest = json!({"kind":"receiver_firmware", "brand":job.brand,
            "product":job.product, "version":job.version, "file_name":job.file_name,
            "size":job.size, "sha256":job.sha256});
        let (key, signature) = signed(&manifest);
        job.proof = Some(FirmwareProof {
            hub_url: "http://127.0.0.1:1".into(),
            not_before_utc: job.created_at_utc - horodate::Duration::minutes(1),
            manifest,
            signature,
        });
        crate::config::Config::parse(&format!(
            r#"
[[pipeline]]
id = {:?}
input = []
[[hub]]
url = "http://127.0.0.1:1"
token_file = "unused-local-fixture"
pipeline = {:?}
receiver_updates = true
receiver_target = {:?}
receiver_baud = {}
update_signing_key = {:?}
"#,
            job.pipeline, job.pipeline, job.target, job.baud, key
        ))
        .unwrap()
    }

    #[test]
    fn ordre_signe_verifie() {
        let m = json!({ "kind": "receiver_firmware", "brand": "septentrio", "product": "mosaic-X5",
                        "version": "4.15.0", "file_name": "x.suf", "size": 10,
                        "sha256": "a".repeat(64), "published_at_utc": "2026-11-04T20:00:00Z",
                        "hub_instance_id": "i" });
        let (pk, sig) = signed(&m);
        let o = order(&m, &sig);
        let r = check_order(&o, &pk).unwrap();
        assert_eq!(
            (r.0.as_str(), r.1.as_str(), r.4),
            ("septentrio", "mosaic-X5", 10)
        );
        // Un champ de l'annonce différent du manifeste signé.
        let mut bad = o.clone();
        bad["firmware"]["version"] = "9.9.9".into();
        assert!(check_order(&bad, &pk).unwrap_err().contains("version"));
        // Signature d'une autre clé.
        let (pk2, _) = signed(&m);
        assert!(check_order(&o, &pk2).unwrap_err().contains("signature"));
        // Nom de fichier avec chemin, même signé.
        let mut m3 = m.clone();
        m3["file_name"] = "../x.suf".into();
        let (pk3, sig3) = signed(&m3);
        assert!(check_order(&order(&m3, &sig3), &pk3)
            .unwrap_err()
            .contains("nom"));
        assert!(check_order(&o, "").is_err());
    }

    #[tokio::test]
    async fn tache_executee_au_demarrage_puis_interrompue() {
        let d = tempfile::tempdir().unwrap();
        let rd = dir(d.path());
        std::fs::create_dir_all(&rd).unwrap();
        let fw: Vec<u8> = (0..3000u32).map(|i| (i % 251) as u8).collect();
        // Doublure Septentrio en TCP.
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = l.local_addr().unwrap();
        let expected = fw.clone();
        tokio::spawn(async move {
            let mut sim = crate::firmware::Simulator {
                product: "mosaic-X5".into(),
                firmware: "4.14.10.1".into(),
                new_firmware: "4.15.0".into(),
                expected,
                prompt: "USB1>".into(),
                restart: Duration::from_millis(100),
                login: None,
            };
            loop {
                let (s, _) = l.accept().await.unwrap();
                let _ = sim.run(s).await;
            }
        });
        let file = rd.join("4-x.suf");
        std::fs::write(&file, &fw).unwrap();
        let mut job = Job {
            receiver_update_id: 4,
            pipeline: "base".into(),
            brand: "septentrio".into(),
            product: "mosaic-X5".into(),
            version: "4.15.0".into(),
            file: file.clone(),
            file_name: "x.suf".into(),
            sha256: crate::firmware::sha256_hex(&fw),
            size: fw.len() as u64,
            target: format!("tcp:{addr}"),
            baud: 115_200,
            not_after_utc: Horodate::now() + horodate::Duration::minutes(30),
            created_at_utc: Horodate::now(),
            proof: None,
        };
        let cfg = authorized_fixture(&mut job);
        write_json(&rd.join(JOB), &job).unwrap();
        let r = run_pending(d.path(), d.path(), &cfg).await.unwrap();
        assert_eq!(r.state, "installed", "{}", r.reason);
        assert_eq!(r.after_version.as_deref(), Some("4.15.0"));
        assert!(!rd.join(JOB).exists() && !rd.join(RUNNING).exists() && !file.exists());
        assert!(result_path(&rd, 4).exists());
        assert!(d.path().join(crate::firmware::JOURNAL_FILE).exists());
        // Rien en attente : rien ne se passe.
        assert!(run_pending(d.path(), d.path(), &cfg).await.is_none());
        // Autre produit : refusé, rien envoyé.
        let mut j2 = job.clone();
        j2.receiver_update_id = 5;
        j2.file = rd.join("5-x.suf");
        j2.product = "PolaRx5".into();
        std::fs::write(&j2.file, &fw).unwrap();
        write_json(&rd.join(JOB), &j2).unwrap();
        let r = run_pending(d.path(), d.path(), &cfg).await.unwrap();
        assert_eq!(r.state, "refused", "{}", r.reason);
        // Fichier altéré : refusé.
        let mut j3 = job.clone();
        j3.receiver_update_id = 6;
        j3.file = rd.join("6-x.suf");
        std::fs::write(&j3.file, b"altere").unwrap();
        write_json(&rd.join(JOB), &j3).unwrap();
        assert!(run_pending(d.path(), d.path(), &cfg)
            .await
            .unwrap()
            .reason
            .contains("altéré"));
        // Coupure pendant une mise à jour : échec rapporté, jamais rejouée.
        let mut j4 = job.clone();
        j4.receiver_update_id = 7;
        write_json(&rd.join(RUNNING), &j4).unwrap();
        let r = run_pending(d.path(), d.path(), &cfg).await.unwrap();
        assert_eq!((r.state.as_str(), r.receiver_update_id), ("failed", 7));
        assert!(!rd.join(RUNNING).exists());
    }

    #[cfg(unix)]
    #[tokio::test]
    async fn unsafe_job_files_never_connect_or_delete_external_files() {
        let dir = tempfile::tempdir().unwrap();
        let rd = super::dir(dir.path());
        std::fs::create_dir(&rd).unwrap();
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let victim = dir.path().join("outside.suf");
        std::fs::write(&victim, b"keep").unwrap();
        let mut job = Job {
            receiver_update_id: 1,
            pipeline: "test".into(),
            brand: "septentrio".into(),
            product: "mosaic-X5".into(),
            version: "test".into(),
            file: victim.clone(),
            file_name: "x.suf".into(),
            sha256: crate::firmware::sha256_hex(b"keep"),
            size: 4,
            target: format!("tcp:{}", listener.local_addr().unwrap()),
            baud: 115200,
            not_after_utc: Horodate::now() + horodate::Duration::minutes(1),
            created_at_utc: Horodate::now(),
            proof: None,
        };
        let cfg = authorized_fixture(&mut job);
        assert!(authorize_restart(&job, &cfg, Horodate::now()).is_ok());
        // Current configuration, not the former process, authorizes the device at boot.
        for case in 0..8 {
            let mut changed = cfg.clone();
            match case {
                0 => changed.hub[0].receiver_updates = false,
                1 => changed.hub[0].receiver_target = Some("tcp:127.0.0.1:2".into()),
                2 => changed.hub[0].receiver_baud = Some(9600),
                3 => changed.hub[0].update_signing_key = None,
                4 => changed.hub[0].update_signing_key = Some(signed(&json!({})).0),
                5 => changed.hub[0].url = "http://127.0.0.1:2".into(),
                6 => changed.hub.clear(),
                _ => changed.pipelines.clear(),
            }
            write_json(&rd.join(JOB), &job).unwrap();
            let rejected = run_pending(dir.path(), dir.path(), &changed).await.unwrap();
            assert_eq!(rejected.state, "refused", "configuration case {case}");
            assert!(
                rejected.reason.contains("autorisation"),
                "{}",
                rejected.reason
            );
        }
        for case in 0..6 {
            let mut changed = job.clone();
            match case {
                0 => changed.proof = None,
                1 => changed.version = "different".into(),
                2 => changed.proof.as_mut().unwrap().signature = "ed25519:invalid".into(),
                3 => changed.proof.as_mut().unwrap().manifest["size"] = json!(99),
                4 => changed.created_at_utc = Horodate::now() + horodate::Duration::hours(1),
                _ => {
                    changed.proof.as_mut().unwrap().not_before_utc =
                        Horodate::now() + horodate::Duration::hours(1)
                }
            }
            write_json(&rd.join(JOB), &changed).unwrap();
            let rejected = run_pending(dir.path(), dir.path(), &cfg).await.unwrap();
            assert_eq!(rejected.state, "refused", "proof case {case}");
            assert!(
                rejected.reason.contains("autorisation"),
                "{}",
                rejected.reason
            );
        }
        write_json(&rd.join(JOB), &job).unwrap();
        let r = run_pending(dir.path(), dir.path(), &cfg).await.unwrap();
        assert_eq!(r.state, "refused");
        assert!(r.reason.contains("hors de la tâche"));
        assert_eq!(std::fs::read(&victim).unwrap(), b"keep");
        // Interrupted jobs cannot use their file field as an arbitrary delete command either.
        write_json(&rd.join(RUNNING), &job).unwrap();
        assert_eq!(
            run_pending(dir.path(), dir.path(), &cfg)
                .await
                .unwrap()
                .state,
            "failed"
        );
        assert_eq!(std::fs::read(&victim).unwrap(), b"keep");
        job.file = rd.join("1-x.suf");
        std::os::unix::fs::symlink(&victim, &job.file).unwrap();
        write_json(&rd.join(JOB), &job).unwrap();
        assert_eq!(
            run_pending(dir.path(), dir.path(), &cfg)
                .await
                .unwrap()
                .state,
            "refused"
        );
        assert_eq!(std::fs::read(&victim).unwrap(), b"keep");
        use std::os::unix::ffi::OsStrExt;
        let fifo = std::ffi::CString::new(job.file.as_os_str().as_bytes()).unwrap();
        assert_eq!(unsafe { libc::mkfifo(fifo.as_ptr(), 0o600) }, 0);
        write_json(&rd.join(JOB), &job).unwrap();
        assert_eq!(
            run_pending(dir.path(), dir.path(), &cfg)
                .await
                .unwrap()
                .state,
            "refused"
        );
        assert!(
            tokio::time::timeout(Duration::from_millis(30), listener.accept())
                .await
                .is_err()
        );
        // An unreadable running marker blocks another queued task and remains available for review.
        std::fs::write(rd.join(RUNNING), b"{}").unwrap();
        write_json(&rd.join(JOB), &job).unwrap();
        assert!(run_pending(dir.path(), dir.path(), &cfg).await.is_none());
        assert!(rd.join(JOB).exists() && rd.join(RUNNING).exists());
    }

    #[cfg(unix)]
    #[test]
    fn firmware_storage_bounds_and_exclusive_writes() {
        let d = tempfile::tempdir().unwrap();
        let file = d.path().join("firmware");
        write_firmware_new(&file, b"original").unwrap();
        assert!(write_firmware_new(&file, b"replace").is_err());
        assert_eq!(read_firmware(&file, 8).unwrap(), b"original");
        assert!(read_firmware(&file, 7).is_err());
        assert!(read_firmware(&file, crate::firmware::MAX_SUF_BYTES + 1).is_err());
        assert!(read_firmware(&file, 0).is_err());
        let link = d.path().join("link");
        std::os::unix::fs::symlink(&file, &link).unwrap();
        assert!(write_firmware_new(&link, b"replace").is_err());
        assert!(read_firmware(&link, 8).is_err());
        use std::os::unix::fs::PermissionsExt;
        assert_eq!(
            std::fs::metadata(&file).unwrap().permissions().mode() & 0o777,
            0o600
        );
        let trap = d.path().join("job.tmp");
        std::os::unix::fs::symlink(&file, &trap).unwrap();
        write_json(&d.path().join(JOB), &json!({"ok":true})).unwrap();
        assert_eq!(std::fs::read(&file).unwrap(), b"original");
        assert_eq!(
            std::fs::metadata(d.path().join(JOB))
                .unwrap()
                .permissions()
                .mode()
                & 0o777,
            0o600
        );
    }

    #[test]
    fn concurrent_job_producers_cannot_replace_the_winner() {
        let d = tempfile::tempdir().unwrap();
        let directory = d.path().to_path_buf();
        let barrier = std::sync::Arc::new(std::sync::Barrier::new(2));
        let handles: Vec<_> = (1..=2)
            .map(|id| {
                let directory = directory.clone();
                let barrier = barrier.clone();
                std::thread::spawn(move || {
                    let job = Job {
                        receiver_update_id: id,
                        pipeline: format!("test-{id}"),
                        brand: "septentrio".into(),
                        product: "mosaic-X5".into(),
                        version: "test".into(),
                        file: directory.join(format!("{id}-x.suf")),
                        file_name: "x.suf".into(),
                        sha256: crate::firmware::sha256_hex(b"test"),
                        size: 4,
                        target: "tcp:127.0.0.1:1".into(),
                        baud: 115200,
                        created_at_utc: Horodate::now(),
                        not_after_utc: Horodate::now() + horodate::Duration::minutes(1),
                        proof: None,
                    };
                    barrier.wait();
                    (id, queue_job(&directory, &job, b"test").is_ok())
                })
            })
            .collect();
        let results: Vec<_> = handles.into_iter().map(|h| h.join().unwrap()).collect();
        assert_eq!(results.iter().filter(|(_, ok)| *ok).count(), 1);
        let winner = results.iter().find(|(_, ok)| *ok).unwrap().0;
        let saved: Job =
            serde_json::from_value(crate::update::read_json(&directory.join(JOB)).unwrap())
                .unwrap();
        assert_eq!(saved.receiver_update_id, winner);
        assert_eq!(std::fs::read(saved.file).unwrap(), b"test");
        assert!(!directory.join(format!("{}-x.suf", 3 - winner)).exists());
        let guard = job_lock(&directory).unwrap();
        assert!(job_lock(&directory).is_err());
        drop(guard);
        assert!(job_lock(&directory).is_ok());
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn changed_result_is_not_archived_after_acknowledgement() {
        let root = tempfile::tempdir().unwrap();
        let directory = ResultDirectory::create(root.path()).unwrap();
        let path = root.path().join("result-1.json");
        std::fs::write(&path, b"original").unwrap();
        let (snapshot, _) = directory.snapshot("result-1.json").unwrap();
        std::fs::write(&path, b"modified").unwrap();
        assert!(directory.archive(&snapshot).is_err());
        assert_eq!(std::fs::read(&path).unwrap(), b"modified");
        assert!(!root.path().join("history").exists());
        std::fs::remove_file(&path).unwrap();
        std::fs::write(&path, b"original").unwrap();
        assert!(directory.archive(&snapshot).is_err());
        assert_eq!(std::fs::read(&path).unwrap(), b"original");
        let (fresh, _) = directory.snapshot("result-1.json").unwrap();
        directory.archive(&fresh).unwrap();
        assert!(!path.exists());
        assert_eq!(
            std::fs::read(root.path().join("history/result-1.json")).unwrap(),
            b"original"
        );
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn result_inventory_is_bounded_and_checks_identity() {
        let root = tempfile::tempdir().unwrap();
        let directory = ResultDirectory::create(root.path()).unwrap();
        let result = |id, pipeline: &str| JobResult {
            receiver_update_id: id,
            pipeline: pipeline.into(),
            state: "refused".into(),
            before_version: None,
            after_version: None,
            reason: "fixture".into(),
            at_utc: Horodate::now(),
        };
        write_json(&root.path().join("result-1.json"), &result(1, "a")).unwrap();
        write_json(&root.path().join("result-2.json"), &result(2, "b")).unwrap();
        write_json(&root.path().join("result-3.json"), &result(999, "a")).unwrap();
        write_json(&root.path().join("result-01.json"), &result(1, "a")).unwrap();
        std::os::unix::fs::symlink(
            root.path().join("result-1.json"),
            root.path().join("result-4.json"),
        )
        .unwrap();
        let pending = directory.pending("a", 5, 1).unwrap();
        assert_eq!(pending.len(), 1);
        assert_eq!(pending[0].0.name, "result-1.json");
        assert!(directory.pending("a", 4, 1).is_err());
        assert!(directory.pending("a", 5, 0).is_err());
        assert_eq!(std::fs::read_dir(root.path()).unwrap().count(), 5);
        assert!(directory.pending("missing", 5, 0).unwrap().is_empty());
    }

    #[tokio::test]
    async fn permanent_report_refusal_is_not_retry_or_ack() {
        use tokio::io::{AsyncReadExt, AsyncWriteExt};
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let address = listener.local_addr().unwrap();
        let server = tokio::spawn(async move {
            let (mut socket, _) = listener.accept().await.unwrap();
            let mut request = [0; 8192];
            let received = socket.read(&mut request).await.unwrap();
            assert!(received > 0, "request must precede the fixture response");
            let body = r#"{"code":"scope_missing","error":"fixture","retryable":false}"#;
            let response = format!("HTTP/1.1 403 Forbidden\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}", body.len());
            socket.write_all(response.as_bytes()).await.unwrap();
        });
        let root = tempfile::tempdir().unwrap();
        std::fs::write(root.path().join("token"), "st1.fixture.synthetic").unwrap();
        let cfg = serde_json::from_value(
            json!({"url":format!("http://{address}"), "token_file":"token"}),
        )
        .unwrap();
        let client = Client::new(&cfg, root.path()).unwrap();
        let outcome = tokio::time::timeout(
            Duration::from_secs(2),
            report(&client, 1, &json!({"state":"installed"})),
        )
        .await
        .unwrap();
        assert_eq!(outcome, ReportOutcome::Refused);
        server.await.unwrap();
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn interrupted_archive_and_replayed_order() {
        let root = tempfile::tempdir().unwrap();
        let directory = ResultDirectory::create(root.path()).unwrap();
        assert!(directory.admit_order(1, &json!({})).is_ok());
        assert!(directory
            .admit_order(1, &json!({"state":"running"}))
            .is_err());
        assert!(directory.admit_order(-1, &json!({})).is_err());
        let source = root.path().join("result-1.json");
        std::fs::write(&source, b"proof").unwrap();
        assert!(directory.admit_order(1, &json!({})).is_err());
        std::fs::create_dir(root.path().join("history")).unwrap();
        let destination = root.path().join("history/result-1.json");
        std::fs::hard_link(&source, &destination).unwrap();
        directory
            .archive(&directory.snapshot("result-1.json").unwrap().0)
            .unwrap();
        assert!(!source.exists());
        assert_eq!(std::fs::read(&destination).unwrap(), b"proof");
        assert!(directory.admit_order(1, &json!({})).is_err());
        // Equal bytes but a different inode are not a crash continuation.
        std::fs::write(&source, b"proof").unwrap();
        assert!(directory
            .archive(&directory.snapshot("result-1.json").unwrap().0)
            .is_err());
        assert!(source.exists());
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn result_history_refuses_links_and_preserves_existing_proofs() {
        let root = tempfile::tempdir().unwrap();
        let outside = root.path().join("outside");
        std::fs::create_dir(&outside).unwrap();
        let alias = root.path().join("alias");
        std::os::unix::fs::symlink(&outside, &alias).unwrap();
        assert!(ResultDirectory::create(&alias.join("receiver")).is_err());
        assert!(!outside.join("receiver").exists());
        let logical = root.path().join("receiver");
        let directory = ResultDirectory::create(&logical).unwrap();
        std::fs::write(logical.join("result-1.json"), b"original").unwrap();
        std::os::unix::fs::symlink(&outside, logical.join("history")).unwrap();
        assert!(directory
            .archive(&directory.snapshot("result-1.json").unwrap().0)
            .is_err());
        assert_eq!(std::fs::read_dir(&outside).unwrap().count(), 0);
        std::fs::remove_file(logical.join("history")).unwrap();
        directory
            .archive(&directory.snapshot("result-1.json").unwrap().0)
            .unwrap();
        assert!(!logical.join("result-1.json").exists());
        std::fs::write(logical.join("result-1.json"), b"new").unwrap();
        assert!(directory
            .archive(&directory.snapshot("result-1.json").unwrap().0)
            .is_err());
        assert_eq!(
            std::fs::read(logical.join("result-1.json")).unwrap(),
            b"new"
        );
        assert_eq!(
            std::fs::read(logical.join("history/result-1.json")).unwrap(),
            b"original"
        );
        std::fs::write(logical.join("result-2.json"), b"retained").unwrap();
        let retained = root.path().join("retained");
        std::fs::rename(&logical, &retained).unwrap();
        std::os::unix::fs::symlink(&outside, &logical).unwrap();
        directory
            .archive(&directory.snapshot("result-2.json").unwrap().0)
            .unwrap();
        assert_eq!(
            std::fs::read(retained.join("history/result-2.json")).unwrap(),
            b"retained"
        );
        assert_eq!(std::fs::read_dir(&outside).unwrap().count(), 0);
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn job_directory_ancestors_and_replacement_stay_local() {
        let root = tempfile::tempdir().unwrap();
        let outside = root.path().join("outside");
        std::fs::create_dir_all(outside.join("receiver")).unwrap();
        let alias = root.path().join("alias");
        std::os::unix::fs::symlink(&outside, &alias).unwrap();
        assert!(job_lock(&alias.join("receiver")).is_err());
        assert_eq!(
            std::fs::read_dir(outside.join("receiver")).unwrap().count(),
            0
        );
        let original = root.path().join("receiver");
        std::fs::create_dir(&original).unwrap();
        let guard = job_lock(&original).unwrap();
        let retained = root.path().join("retained");
        std::fs::rename(&original, &retained).unwrap();
        std::os::unix::fs::symlink(outside.join("receiver"), &original).unwrap();
        write_json(&guard.path.join(JOB), &json!({"synthetic":true})).unwrap();
        assert!(retained.join(JOB).is_file());
        assert!(job_lock(&retained).is_err());
        assert_eq!(
            std::fs::read_dir(outside.join("receiver")).unwrap().count(),
            0
        );
        drop(guard);
        assert!(job_lock(&retained).is_ok());
    }

    #[cfg(unix)]
    #[test]
    fn job_lock_refuses_links_special_files_and_shared_permissions() {
        let d = tempfile::tempdir().unwrap();
        let lock = d.path().join(".job.lock");
        let target = d.path().join("target");
        std::fs::write(&target, b"keep").unwrap();
        std::os::unix::fs::symlink(&target, &lock).unwrap();
        assert!(job_lock(d.path()).is_err());
        std::fs::remove_file(&lock).unwrap();
        use std::os::unix::ffi::OsStrExt;
        let fifo = std::ffi::CString::new(lock.as_os_str().as_bytes()).unwrap();
        assert_eq!(unsafe { libc::mkfifo(fifo.as_ptr(), 0o600) }, 0);
        assert!(job_lock(d.path()).is_err());
        std::fs::remove_file(&lock).unwrap();
        std::fs::write(&lock, b"").unwrap();
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(&lock, std::fs::Permissions::from_mode(0o666)).unwrap();
        assert!(job_lock(d.path()).is_err());
        assert_eq!(std::fs::read(target).unwrap(), b"keep");
    }
}

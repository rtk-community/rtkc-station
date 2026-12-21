//! Mise à jour de la Station par le hub (contrat 17) : lecture du plan, préconditions,
//! téléchargement, vérification (taille, SHA-256, signature Ed25519 du manifeste avec la clé
//! épinglée), bascule A/B dans `<base_dir>/bin/`, rapport, puis arrêt avec le code 75 pour que le
//! lanceur (systemd + `station-launcher.sh`) relance la nouvelle version ; confirmation au
//! redémarrage, retour arrière par le lanceur si la nouvelle version ne confirme pas.
//!
//! Disposition : `bin/<version>/rtkc-station`, `bin/current` et `bin/previous` (liens
//! symboliques vers un dossier de version), `bin/pending.json` (bascule en attente de
//! confirmation), `bin/rollback.json` (écrit par le lanceur), `bin/history/`.

use crate::hub::{Client, HubHandle};
use crate::state::Shared;
use crate::sync::Recover;
use horodate::Horodate;
use ring::signature::{UnparsedPublicKey, ED25519};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Duration;

/// Code de sortie après bascule : « relance-moi » (le lanceur exécute `bin/current`).
pub const EXIT_RESTART: i32 = 75;
/// Délai de confirmation après redémarrage (le hub en annonce un ; celui-ci borne).
const CONFIRM_MAX_S: i64 = 600;
/// Lecture du plan et contrôle de la fenêtre.
const TICK: Duration = Duration::from_secs(30);
/// Local budget for Station and receiver update downloads, independent of signed size claims.
pub(crate) const MAX_BINARY_BYTES: u64 = 128 * 1024 * 1024;

/// Édition et architecture de ce binaire, comme le hub les nomme (`station`, `aarch64-musl`).
pub fn identity(edition: crate::Edition) -> (&'static str, String) {
    let e = match edition {
        crate::Edition::Station => "station",
        crate::Edition::Master => "master",
    };
    let env = if cfg!(target_env = "musl") {
        "musl"
    } else {
        "gnu"
    };
    let arch = match std::env::consts::ARCH {
        "arm" => "armv7",
        a => a,
    };
    (e, format!("{arch}-{env}"))
}

fn sha256_hex(b: &[u8]) -> String {
    ring::digest::digest(&ring::digest::SHA256, b)
        .as_ref()
        .iter()
        .map(|x| format!("{x:02x}"))
        .collect()
}

/// JSON canonique (clés triées, compact), identique à celui du hub.
pub fn canonical(v: &Value) -> String {
    fn sort(v: &Value) -> Value {
        match v {
            Value::Object(m) => {
                let mut b: Vec<(&String, &Value)> = m.iter().collect();
                b.sort_by(|a, c| a.0.cmp(c.0));
                let mut out = serde_json::Map::new();
                for (k, x) in b {
                    out.insert(k.clone(), sort(x));
                }
                Value::Object(out)
            }
            Value::Array(a) => Value::Array(a.iter().map(sort).collect()),
            x => x.clone(),
        }
    }
    serde_json::to_string(&sort(v)).unwrap_or_default()
}

fn decode(prefixed: &str) -> Option<Vec<u8>> {
    use base64::Engine;
    let b64 = prefixed.strip_prefix("ed25519:")?;
    base64::engine::general_purpose::STANDARD.decode(b64).ok()
}

/// Validate an operator-supplied Ed25519 trust anchor without fetching a remote key.
pub fn public_key_valid(key: &str) -> bool {
    key.len() == 52 && decode(key).is_some_and(|bytes| bytes.len() == 32)
}

/// Vérification de la signature d'un manifeste avec la clé `ed25519:<base64>`.
pub fn verify(public: &str, manifest: &Value, signature: &str) -> bool {
    let (Some(pk), Some(sig)) = (decode(public), decode(signature)) else {
        return false;
    };
    UnparsedPublicKey::new(&ED25519, pk)
        .verify(canonical(manifest).as_bytes(), &sig)
        .is_ok()
}

/// Contrôle d'une annonce du hub avant tout téléchargement : cohérence annonce ↔ manifeste,
/// signature, édition et architecture, version différente.
pub fn check_announce(
    body: &Value,
    pinned_key: &str,
    edition: &str,
    arch: &str,
    current_version: &str,
) -> Result<(), String> {
    if !body["update_id"].as_i64().is_some_and(|id| id > 0)
        || (!body["confirm_within_s"].is_null()
            && !body["confirm_within_s"]
                .as_u64()
                .is_some_and(|n| (1..=999_999_999).contains(&n)))
    {
        return Err("identifiant ou délai de confirmation hors limites".into());
    }
    let r = &body["release"];
    let m = &r["manifest"];
    if !m.is_object() {
        return Err("manifeste absent".into());
    }
    for k in ["version", "edition", "arch", "size", "sha256"] {
        if r[k] != m[k] {
            return Err(format!("annonce et manifeste diffèrent sur {k}"));
        }
    }
    if !verify(pinned_key, m, r["signature"].as_str().unwrap_or("")) {
        return Err("signature du manifeste invalide".into());
    }
    if m["edition"].as_str() != Some(edition) || m["arch"].as_str() != Some(arch) {
        return Err(format!(
            "édition ou architecture étrangère ({}/{} ≠ {edition}/{arch})",
            m["edition"].as_str().unwrap_or("?"),
            m["arch"].as_str().unwrap_or("?")
        ));
    }
    let candidate = semver::Version::parse(m["version"].as_str().unwrap_or(""))
        .map_err(|_| "version annoncée non conforme à SemVer")?;
    let installed = semver::Version::parse(current_version)
        .map_err(|_| "version installée non conforme à SemVer")?;
    // Build metadata is not precedence: a differently named build is not an upgrade.
    if !candidate.cmp_precedence(&installed).is_gt() {
        return Err("version déjà installée ou antérieure".into());
    }
    let size = m["size"].as_u64().unwrap_or(0);
    if size == 0 || size > MAX_BINARY_BYTES || m["sha256"].as_str().map(str::len) != Some(64) {
        return Err("taille ou empreinte invalide".into());
    }
    Ok(())
}

/// Vérification du binaire téléchargé contre le manifeste.
pub fn check_binary(bytes: &[u8], manifest: &Value) -> Result<(), String> {
    if bytes.len() as u64 != manifest["size"].as_u64().unwrap_or(0) {
        return Err(format!("taille {} ≠ {}", bytes.len(), manifest["size"]));
    }
    if sha256_hex(bytes) != manifest["sha256"].as_str().unwrap_or("") {
        return Err("SHA-256 différent du manifeste".into());
    }
    if !bytes.starts_with(b"\x7fELF") {
        return Err("pas un exécutable ELF".into());
    }
    Ok(())
}

/// Dossier des versions : `<base_dir>/bin`.
pub fn bin_dir(base_dir: &Path) -> PathBuf {
    base_dir.join("bin")
}

/// Keep version operations anchored to an opened directory on Linux.
pub(crate) struct VersionDirectory {
    pub(crate) file: std::fs::File,
    pub(crate) path: PathBuf,
}

impl VersionDirectory {
    fn open(path: &Path) -> anyhow::Result<Self> {
        let mut options = std::fs::OpenOptions::new();
        options.read(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            options.custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_NONBLOCK);
        }
        let file = options.open(path)?;
        anyhow::ensure!(file.metadata()?.is_dir(), "dossier de version attendu");
        #[cfg(target_os = "linux")]
        let path = {
            use std::os::fd::AsRawFd;
            PathBuf::from(format!("/proc/self/fd/{}", file.as_raw_fd()))
        };
        #[cfg(not(target_os = "linux"))]
        let path = path.to_path_buf();
        Ok(Self { file, path })
    }

    pub(crate) fn versions(base: &Path) -> anyhow::Result<Self> {
        #[cfg(target_os = "linux")]
        let base = {
            let file = crate::archive_dir::create(base)?;
            let path = crate::archive_dir::anchor(&file);
            Self { file, path }
        };
        #[cfg(not(target_os = "linux"))]
        let base = {
            std::fs::create_dir_all(base)?;
            Self::open(base)?
        };
        let path = base.path.join("bin");
        match std::fs::create_dir(&path) {
            Ok(()) => base.file.sync_all()?,
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
            Err(e) => return Err(e.into()),
        }
        Self::open(&path)
    }
}

fn private_update_lock(directory: &VersionDirectory) -> anyhow::Result<std::fs::File> {
    let mut options = std::fs::OpenOptions::new();
    options.read(true).write(true).create(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options
            .mode(0o600)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let file = options.open(directory.path.join(".update.lock"))?;
    let m = file.metadata()?;
    anyhow::ensure!(m.is_file(), "verrou de mise à jour invalide");
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        anyhow::ensure!(
            m.nlink() == 1 && m.mode() & 0o077 == 0 && m.uid() == unsafe { libc::geteuid() },
            "verrou de mise à jour non privé"
        );
    }
    file.try_lock()?;
    Ok(file)
}

/// Internal launcher entry point: share the update lock and retain the version directory.
/// No configuration is loaded and no receiver or network connection is opened.
#[cfg(target_os = "linux")]
pub fn launcher_guard(arguments: &[std::ffi::OsString]) -> anyhow::Result<()> {
    use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
    use std::os::unix::process::CommandExt;
    anyhow::ensure!(arguments.len() >= 2, "script et binaire du lanceur requis");
    let base = std::env::var_os("STATION_BASE_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("/var/lib/rtkc-station"));
    let directory = VersionDirectory::versions(&base)?;
    let lock = private_update_lock(&directory)?;
    fn inherit(file: &std::fs::File) -> std::io::Result<OwnedFd> {
        // Keep away from Bash's own small descriptor numbers. F_DUPFD clears CLOEXEC.
        let fd = unsafe { libc::fcntl(file.as_raw_fd(), libc::F_DUPFD, 64) };
        if fd < 0 {
            return Err(std::io::Error::last_os_error());
        }
        Ok(unsafe { OwnedFd::from_raw_fd(fd) })
    }
    fn retained_version(
        directory: &VersionDirectory,
        link: &str,
    ) -> anyhow::Result<(String, Option<OwnedFd>)> {
        use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
        let target = match std::fs::read_link(directory.path.join(link)) {
            Ok(target) => target,
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
                return Ok(("-".into(), None))
            }
            Err(error) => return Err(error.into()),
        };
        let name = target
            .to_str()
            .ok_or_else(|| anyhow::anyhow!("version non textuelle"))?;
        anyhow::ensure!(
            (version_name_ok(name) || name == "system") && !name.contains(".."),
            "version hors dossier"
        );
        let child = match crate::archive_dir::child(&directory.file, target.as_os_str()) {
            Ok(child) => child,
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
                return Ok((name.into(), None))
            }
            Err(error) => return Err(error.into()),
        };
        let file = match std::fs::OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
            .open(crate::archive_dir::anchor(&child).join("rtkc-station"))
        {
            Ok(file) => file,
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
                return Ok((name.into(), None))
            }
            Err(error) => return Err(error.into()),
        };
        let metadata = file.metadata()?;
        anyhow::ensure!(
            metadata.is_file() && metadata.nlink() == 1,
            "binaire de version non ordinaire"
        );
        if metadata.mode() & 0o111 == 0 {
            return Ok((name.into(), None));
        }
        Ok((name.into(), Some(inherit(&file)?)))
    }
    let (current_name, current_file) = retained_version(&directory, "current")?;
    let (previous_name, previous_file) = retained_version(&directory, "previous")?;
    let descriptor = |file: &Option<OwnedFd>| {
        file.as_ref()
            .map_or("-".into(), |f| f.as_raw_fd().to_string())
    };
    let history_path = directory.path.join("history");
    match std::fs::create_dir(&history_path) {
        Ok(()) => directory.file.sync_all()?,
        Err(error) if error.kind() == std::io::ErrorKind::AlreadyExists => (),
        Err(error) => return Err(error.into()),
    }
    let history = crate::archive_dir::child(&directory.file, std::ffi::OsStr::new("history"))?;
    let history_fd = inherit(&history)?;
    let directory_fd = inherit(&directory.file)?;
    let lock_fd = inherit(&lock)?;
    let error = std::process::Command::new("/bin/bash")
        .arg(&arguments[0])
        .arg("--native-guarded")
        .arg(directory_fd.as_raw_fd().to_string())
        .arg(lock_fd.as_raw_fd().to_string())
        .arg(history_fd.as_raw_fd().to_string())
        .arg(&current_name)
        .arg(descriptor(&current_file))
        .arg(&previous_name)
        .arg(descriptor(&previous_file))
        .args(&arguments[1..])
        .exec();
    Err(error.into())
}

#[cfg(not(target_os = "linux"))]
pub fn launcher_guard(_arguments: &[std::ffi::OsString]) -> anyhow::Result<()> {
    anyhow::bail!("coordination native du lanceur réservée à Linux")
}

fn version_name_ok(version: &str) -> bool {
    !version.is_empty()
        && version.len() <= 128
        && version.as_bytes()[0].is_ascii_alphanumeric()
        && version
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || b".-+".contains(&c))
        && !matches!(version, "current" | "previous" | "system" | "history")
}

fn write_executable_new(path: &Path, reader: &mut impl std::io::Read) -> anyhow::Result<()> {
    let mut options = std::fs::OpenOptions::new();
    options.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.mode(0o755).custom_flags(libc::O_NOFOLLOW);
    }
    let mut file = options.open(path)?;
    std::io::copy(reader, &mut file)?;
    file.sync_all()?;
    Ok(())
}

/// Restart metadata is local input, not trusted just because Station created it once.
/// A FIFO must not stall boot or the HTTP status endpoint; neither may allocate from an
/// unbounded file. This does not authenticate metadata or resolve ancestor-directory races.
pub(crate) fn read_json(p: &Path) -> Option<Value> {
    use std::io::Read;
    const MAX: u64 = 64 * 1024;
    let mut options = std::fs::OpenOptions::new();
    options.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let file = options.open(p).ok()?;
    let metadata = file.metadata().ok()?;
    if !metadata.is_file() || metadata.len() > MAX {
        return None;
    }
    let mut bytes = Vec::new();
    file.take(MAX + 1).read_to_end(&mut bytes).ok()?;
    if bytes.len() as u64 > MAX {
        return None;
    }
    let value: Value = serde_json::from_slice(&bytes).ok()?;
    value.is_object().then_some(value)
}

fn executable_sha256(path: &Path) -> std::io::Result<String> {
    use std::io::Read;
    let mut file = std::fs::File::open(path)?;
    let mut digest = ring::digest::Context::new(&ring::digest::SHA256);
    let mut buffer = [0; 64 * 1024];
    loop {
        let n = file.read(&mut buffer)?;
        if n == 0 {
            break;
        }
        digest.update(&buffer[..n]);
    }
    Ok(digest
        .finish()
        .as_ref()
        .iter()
        .map(|x| format!("{x:02x}"))
        .collect())
}

/// Bascule A/B : écrit le binaire dans `bin/<version>/`, `previous` ← `current` (ou l'exécutable
/// courant si aucune version gérée), `current` ← `<version>`, marqueur `pending.json`.
pub fn apply(base_dir: &Path, version: &str, bytes: &[u8], pending: &Value) -> anyhow::Result<()> {
    apply_with_snapshot(base_dir, version, bytes, pending, || {
        std::fs::File::open(std::env::current_exe()?)
    })
}

fn apply_with_snapshot<R: std::io::Read>(
    base_dir: &Path,
    version: &str,
    bytes: &[u8],
    pending: &Value,
    open_snapshot: impl FnOnce() -> std::io::Result<R>,
) -> anyhow::Result<()> {
    use std::io::Write;
    anyhow::ensure!(version_name_ok(version), "nom de version invalide");
    let pending_bytes = serde_json::to_vec_pretty(pending)?;
    anyhow::ensure!(
        pending.is_object() && pending_bytes.len() <= 64 * 1024,
        "marqueur invalide"
    );
    let versions = VersionDirectory::versions(base_dir)?;
    let _lock = private_update_lock(&versions)?;
    let bin = &versions.path;
    // Reject unusable marker destinations before creating an immutable version.
    match std::fs::symlink_metadata(bin.join("pending.json")) {
        Ok(_) => anyhow::bail!("une mise à jour attend déjà confirmation ou revue"),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
        Err(e) => return Err(e.into()),
    }
    let current = bin.join("current");
    let prev_target = match std::fs::read_link(&current) {
        Ok(t) => {
            let name = t.to_str().unwrap_or("");
            anyhow::ensure!(
                version_name_ok(name) || name == "system",
                "lien courant hors versions"
            );
            let old = VersionDirectory::open(&bin.join(&t))?;
            let m = std::fs::symlink_metadata(old.path.join("rtkc-station"))?;
            anyhow::ensure!(m.is_file(), "ancien binaire non ordinaire");
            t
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            // Keep legacy snapshots intact. Never reuse a previous installed binary
            // after an operator installation changed the running executable.
            let legacy = bin.join("system");
            match std::fs::symlink_metadata(&legacy) {
                Ok(m) => anyhow::ensure!(m.is_dir(), "ancien dossier de secours non ordinaire"),
                Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
                Err(e) => return Err(e.into()),
            }
            let name = format!("system-{}", uuid::Uuid::new_v4());
            let sys_path = bin.join(&name);
            std::fs::create_dir(&sys_path)?;
            versions.file.sync_all()?;
            let sys = VersionDirectory::open(&sys_path)?;
            let mut source = open_snapshot()?;
            write_executable_new(&sys.path.join("rtkc-station"), &mut source)?;
            sys.file.sync_all()?;
            PathBuf::from(name)
        }
        Err(e) => return Err(e.into()),
    };
    // Versions are immutable. An existing directory (including an interrupted install)
    // must be reviewed, never reused or followed as a link.
    let vpath = bin.join(version);
    std::fs::create_dir(&vpath)?;
    let vdir = VersionDirectory::open(&vpath)?;
    write_executable_new(&vdir.path.join("rtkc-station"), &mut &bytes[..])?;
    vdir.file.sync_all()?;
    versions.file.sync_all()?;
    let id = uuid::Uuid::new_v4();
    let previous_tmp = bin.join(format!(".previous-{id}"));
    #[cfg(unix)]
    std::os::unix::fs::symlink(&prev_target, &previous_tmp)?;
    std::fs::rename(&previous_tmp, bin.join("previous"))?;
    let new_link = bin.join(format!(".current-{id}"));
    #[cfg(unix)]
    std::os::unix::fs::symlink(version, &new_link)?;
    // Publier le marqueur avant le lien courant pour garantir le retour arrière
    // si le processus s'arrête immédiatement après la bascule.
    let pending_tmp = bin.join(format!(".pending-{id}.tmp"));
    {
        let mut options = std::fs::OpenOptions::new();
        options.write(true).create_new(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            options.mode(0o600).custom_flags(libc::O_NOFOLLOW);
        }
        let mut file = options.open(&pending_tmp)?;
        let result = (|| -> anyhow::Result<()> {
            file.write_all(&pending_bytes)?;
            file.sync_all()?;
            std::fs::rename(&pending_tmp, bin.join("pending.json"))?;
            Ok(())
        })();
        if result.is_err() {
            let _ = std::fs::remove_file(&pending_tmp);
            let _ = std::fs::remove_file(&new_link);
        }
        result?;
    }
    versions.file.sync_all()?;
    std::fs::rename(&new_link, &current)?;
    versions.file.sync_all()?;
    Ok(())
}

/// Au démarrage : si `pending.json` désigne ce binaire (même SHA-256), la confirmation est due ;
/// si `rollback.json` est présent, le lanceur est revenu en arrière.
#[derive(Debug, Clone, Default)]
pub struct StartState {
    pub pending: Option<Value>,
    pub rollback: Option<Value>,
}

pub fn start_state(base_dir: &Path) -> StartState {
    let bin = bin_dir(base_dir);
    let mut s = StartState::default();
    if let Some(p) = read_json(&bin.join("pending.json")) {
        let ours = std::env::current_exe()
            .ok()
            .and_then(|e| executable_sha256(&e).ok());
        if ours.as_deref() == p["sha256"].as_str() {
            s.pending = Some(p);
        } else {
            // Ancienne version relancée avec un marqueur : le lanceur n'a pas (encore) tranché.
            tracing::warn!(
                "mise à jour : marqueur pending.json d'une autre version, laissé au lanceur"
            );
        }
    }
    if let Some(r) = read_json(&bin.join("rollback.json")) {
        s.rollback = Some(r);
    }
    s
}

fn marker_unchanged(file: &std::fs::File, path: &Path, expected: &Value) -> anyhow::Result<()> {
    let current = std::fs::symlink_metadata(path)?;
    let held = file.metadata()?;
    anyhow::ensure!(
        current.is_file() && held.is_file(),
        "marqueur non ordinaire"
    );
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        anyhow::ensure!(
            current.dev() == held.dev() && current.ino() == held.ino(),
            "marqueur remplacé"
        );
    }
    anyhow::ensure!(
        read_json(path).as_ref() == Some(expected),
        "marqueur modifié"
    );
    Ok(())
}

pub(crate) fn archive(base_dir: &Path, name: &str, v: &Value) -> anyhow::Result<()> {
    anyhow::ensure!(matches!(name, "pending" | "rollback"), "marqueur inconnu");
    let bin = VersionDirectory::versions(base_dir)?;
    let _lock = private_update_lock(&bin)?;
    let source = bin.path.join(format!("{name}.json"));
    let mut options = std::fs::OpenOptions::new();
    options.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let marker = options.open(&source)?;
    marker_unchanged(&marker, &source, v)?;
    let history_path = bin.path.join("history");
    match std::fs::create_dir(&history_path) {
        Ok(()) => bin.file.sync_all()?,
        Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
        Err(e) => return Err(e.into()),
    }
    let history = VersionDirectory::open(&history_path)?;
    let destination = history
        .path
        .join(format!("{}-{name}.json", uuid::Uuid::new_v4()));
    // Exclusive link preserves the original document; never overwrite an old proof.
    std::fs::hard_link(&source, &destination)?;
    marker_unchanged(&marker, &destination, v)?;
    history.file.sync_all()?;
    marker_unchanged(&marker, &source, v)?;
    std::fs::remove_file(&source)?;
    bin.file.sync_all()?;
    Ok(())
}

#[derive(Debug, Clone)]
struct Settings {
    min_uptime_s: i64,
    pinned_key: Option<String>,
}

fn set_status(st: &HubHandle, v: Value) {
    st.recover().update = v;
}

/// Chaîne en service : au moins une sortie connectée (ou aucune sortie configurée), et la
/// liaison au hub en état `ok`.
fn chain_up(shared: &Shared, st: &HubHandle) -> bool {
    let outputs_ok = shared.pipelines.iter().all(|p| {
        let p = p.recover();
        p.outputs.is_empty()
            || p.outputs
                .iter()
                .any(|o| matches!(o.state, "connected" | "listening" | "writing"))
    });
    outputs_ok && st.recover().state == "ok"
}

/// Boucle de mise à jour (une par station, sur la première liaison au hub).
pub async fn run(
    client: Arc<Client>,
    base_dir: PathBuf,
    shared: Arc<Shared>,
    st: HubHandle,
    edition: crate::Edition,
    min_uptime_s: u64,
    pinned_key: Option<String>,
) {
    let (ed, arch) = identity(edition);
    let current_version = env!("CARGO_PKG_VERSION");
    let started = Horodate::now();
    let settings = Settings {
        min_uptime_s: min_uptime_s as i64,
        pinned_key,
    };
    // 1. Suites d'un redémarrage : confirmation due, ou retour arrière à rapporter.
    let start = start_state(&base_dir);
    if let Some(r) = &start.rollback {
        let id = r["update_id"].as_i64().unwrap_or(0);
        let reason = r["reason"]
            .as_str()
            .unwrap_or("retour arrière par le lanceur");
        tracing::warn!("mise à jour : retour arrière ({reason})");
        set_status(
            &st,
            json!({ "state": "rolled_back", "update_id": id, "reason": reason }),
        );
        if id > 0 {
            report(&client, id, "rolled_back", Some(reason), None, None).await;
        }
        if let Err(error) = archive(&base_dir, "rollback", r) {
            set_status(
                &st,
                json!({"state": "failed", "reason": format!("archivage : {error}")}),
            );
            return;
        }
    }
    // Une mise à jour envoyée depuis la page se confirme seule (`manualupd::confirm`).
    if let Some(p) = start.pending.as_ref().filter(|p| p["origin"] != "manual") {
        let id = p["update_id"].as_i64().unwrap_or(0);
        let version = p["version"].as_str().unwrap_or("?").to_string();
        let within = p["confirm_within_s"]
            .as_i64()
            .unwrap_or(300)
            .clamp(60, CONFIRM_MAX_S);
        set_status(
            &st,
            json!({ "state": "confirming", "update_id": id, "version": version }),
        );
        tracing::info!("mise à jour {version} : confirmation attendue sous {within} s");
        loop {
            tokio::time::sleep(Duration::from_secs(5)).await;
            let elapsed = (Horodate::now() - started).whole_seconds();
            if chain_up(&shared, &st) {
                let applied_at = p["applied_at_utc"]
                    .as_str()
                    .and_then(|s| s.parse::<Horodate>().ok());
                let duration =
                    applied_at.map(|a| (Horodate::now() - a).whole_milliseconds() as f64 / 1000.0);
                let gap = p["stream_gap_s"].as_f64().or(duration);
                if let Err(error) = archive(&base_dir, "pending", p) {
                    set_status(
                        &st,
                        json!({"state": "failed", "reason": format!("archivage : {error}")}),
                    );
                    return;
                }
                tracing::info!("mise à jour {version} confirmée");
                set_status(
                    &st,
                    json!({ "state": "confirmed", "update_id": id, "version": version }),
                );
                if id > 0 {
                    report(&client, id, "confirmed", None, duration, gap).await;
                }
                break;
            }
            if elapsed > within {
                tracing::error!("mise à jour {version} : pas de confirmation possible en {within} s ; arrêt pour retour arrière");
                crate::lifecycle::exit(EXIT_RESTART, "mise à jour par le hub");
            }
        }
    }
    // 2. Plan : lecture périodique de la ressource `update` tenue par la boucle du hub.
    let mut busy_id: Option<i64> = None;
    loop {
        tokio::time::sleep(TICK).await;
        if settings
            .pinned_key
            .as_deref()
            .is_none_or(|key| key.trim().is_empty())
        {
            set_status(
                &st,
                json!({"state":"disabled", "reason":"clé publique de mise à jour à épingler dans [hub] update_signing_key"}),
            );
            continue;
        }
        let body = st
            .recover()
            .resources
            .get("update")
            .map(|r| r.body.clone())
            .unwrap_or(Value::Null);
        if body["update_id"].as_i64().is_none() {
            // Rien de planifié : « idle », sauf pour garder visible le dernier état final ;
            // hors tunnel (contrat 17), « unavailable » avec la raison.
            let keep = {
                let s = st.recover();
                matches!(
                    s.update["state"].as_str(),
                    Some("confirmed" | "failed" | "rolled_back" | "skipped")
                )
            };
            if busy_id.is_none() && !keep {
                match body["unavailable"].as_str() {
                    Some(code) => set_status(
                        &st,
                        json!({ "state": "unavailable", "reason": code,
                                "message": body["message"].clone() }),
                    ),
                    None => set_status(&st, json!({ "state": "idle" })),
                }
            }
            continue;
        }
        let id = body["update_id"].as_i64().unwrap_or(0);
        if busy_id == Some(id) {
            continue;
        }
        let version = body["release"]["version"]
            .as_str()
            .unwrap_or("?")
            .to_string();
        let nb = body["not_before_utc"]
            .as_str()
            .and_then(|s| s.parse::<Horodate>().ok());
        let na = body["not_after_utc"]
            .as_str()
            .and_then(|s| s.parse::<Horodate>().ok());
        let now = Horodate::now();
        match (nb, na) {
            (Some(b), Some(_)) if now < b => {
                set_status(
                    &st,
                    json!({ "state": "planned", "update_id": id, "version": version, "not_before_utc": b }),
                );
                continue;
            }
            (Some(_), Some(a)) if now > a => {
                set_status(
                    &st,
                    json!({ "state": "window_passed", "update_id": id, "version": version }),
                );
                continue;
            }
            (Some(_), Some(_)) => {}
            _ => continue,
        }
        let key = settings.pinned_key.clone().unwrap_or_default();
        if let Err(e) = check_announce(&body, &key, ed, &arch, current_version) {
            let state = if e.contains("signature") {
                "failed"
            } else {
                "skipped"
            };
            tracing::warn!("mise à jour {version} : {e}");
            set_status(
                &st,
                json!({ "state": state, "update_id": id, "version": version, "reason": e }),
            );
            busy_id = Some(id);
            report(&client, id, state, Some(&e), None, None).await;
            continue;
        }
        let uptime = (now - started).whole_seconds();
        if uptime < settings.min_uptime_s || !chain_up(&shared, &st) {
            let reason = format!("chaîne pas encore stable ({uptime} s)");
            set_status(
                &st,
                json!({ "state": "waiting", "update_id": id, "version": version, "reason": reason }),
            );
            continue;
        }
        busy_id = Some(id);
        set_status(
            &st,
            json!({ "state": "downloading", "update_id": id, "version": version }),
        );
        report(&client, id, "downloading", None, None, None).await;
        let t0 = Horodate::now();
        let url = body["release"]["url"].as_str().unwrap_or("").to_string();
        let bytes = match download(&client, &url, body["release"]["size"].as_u64().unwrap_or(0))
            .await
        {
            Ok(b) => b,
            Err(e) => {
                tracing::error!("mise à jour {version} : téléchargement : {e}");
                set_status(
                    &st,
                    json!({ "state": "failed", "update_id": id, "version": version, "reason": e }),
                );
                report(
                    &client,
                    id,
                    "failed",
                    Some(&format!("download: {e}")),
                    None,
                    None,
                )
                .await;
                continue;
            }
        };
        if let Err(e) = check_binary(&bytes, &body["release"]["manifest"]) {
            tracing::error!("mise à jour {version} : {e}");
            set_status(
                &st,
                json!({ "state": "failed", "update_id": id, "version": version, "reason": e }),
            );
            report(
                &client,
                id,
                "failed",
                Some(&format!("checksum: {e}")),
                None,
                None,
            )
            .await;
            continue;
        }
        let pending = json!({
            "update_id": id, "version": version, "sha256": body["release"]["sha256"],
            "applied_at_utc": Horodate::now(), "attempts": 0,
            "confirm_within_s": body["confirm_within_s"].as_u64().unwrap_or(300),
        });
        // Configuration changes, pairing and firmware staging share this gate.
        // A task admitted under the old configuration must not publish after it changes.
        let Some(permit) = crate::settings::WritePermit::acquire() else {
            set_status(
                &st,
                json!({"state":"deferred", "update_id":id,
                "reason":"configuration ou autre mise à jour en cours ; reprise au redémarrage"}),
            );
            return;
        };
        if let Err(e) = apply(&base_dir, &version, &bytes, &pending) {
            drop(permit);
            tracing::error!("mise à jour {version} : bascule : {e:#}");
            set_status(
                &st,
                json!({ "state": "failed", "update_id": id, "version": version, "reason": e.to_string() }),
            );
            report(
                &client,
                id,
                "failed",
                Some(&format!("apply: {e}")),
                None,
                None,
            )
            .await;
            continue;
        }
        permit.commit();
        let dl = (Horodate::now() - t0).whole_milliseconds() as f64 / 1000.0;
        set_status(
            &st,
            json!({ "state": "applied", "update_id": id, "version": version }),
        );
        report(&client, id, "applied", None, Some(dl), None).await;
        tracing::warn!("mise à jour {version} installée ; arrêt pour relance par le lanceur (code {EXIT_RESTART})");
        tokio::time::sleep(Duration::from_millis(500)).await;
        crate::lifecycle::exit(EXIT_RESTART, "mise à jour par le hub");
    }
}

pub(crate) async fn download(
    client: &Client,
    path: &str,
    expected: u64,
) -> Result<Vec<u8>, String> {
    if expected == 0 || expected > MAX_BINARY_BYTES {
        return Err("taille du binaire hors budget (1 à 128 Mio)".into());
    }
    client.resource_url(path)?;
    let mut out: Vec<u8> = Vec::new();
    for tries in 1..=5 {
        match client.get_bytes(path, out.len() as u64, expected).await {
            Ok((status, chunk)) => {
                if status == 206 {
                    if chunk.len() as u64 > expected - out.len() as u64 {
                        return Err("réponse au-delà de la taille annoncée".into());
                    }
                    out.extend_from_slice(&chunk);
                } else {
                    out = chunk;
                }
                if out.len() as u64 == expected {
                    return Ok(out);
                }
            }
            Err(e) => {
                if tries >= 5 {
                    return Err(e);
                }
                tokio::time::sleep(Duration::from_secs(5 * tries)).await;
            }
        }
    }
    Err("téléchargement incomplet après cinq réponses".into())
}

async fn report(
    client: &Client,
    id: i64,
    state: &str,
    reason: Option<&str>,
    duration_s: Option<f64>,
    gap_s: Option<f64>,
) {
    let body = json!({
        "state": state, "version": env!("CARGO_PKG_VERSION"), "reason": reason,
        "duration_s": duration_s, "stream_gap_s": gap_s,
        "occurred_at_utc": Horodate::now().to_rfc3339_millis(),
    });
    for attempt in 0..3u64 {
        match client
            .post_json(&format!("/api/v1/station/update/{id}/report"), &body)
            .await
        {
            Ok(_) => return,
            Err(e) => {
                tracing::warn!("mise à jour : rapport « {state} » refusé : {e}");
                if !e.retryable {
                    return;
                }
                tokio::time::sleep(Duration::from_secs(3 * (attempt + 1))).await;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use ring::signature::{Ed25519KeyPair, KeyPair};

    #[test]
    fn metadata_bounded_and_object_only() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("metadata.json");
        for bad in [b"null".as_slice(), b"[]", b"42", b"{}{}", b"{", b"\xff"] {
            std::fs::write(&path, bad).unwrap();
            assert!(read_json(&path).is_none());
        }
        let mut exact = b"{}".to_vec();
        exact.resize(64 * 1024, b' ');
        std::fs::write(&path, &exact).unwrap();
        assert_eq!(read_json(&path), Some(json!({})));
        exact.push(b' ');
        std::fs::write(&path, exact).unwrap();
        assert!(read_json(&path).is_none());
        assert!(read_json(dir.path()).is_none());
        assert!(read_json(&dir.path().join("missing")).is_none());
    }

    #[cfg(unix)]
    #[test]
    fn metadata_special_files_do_not_block_boot_or_status() {
        let dir = tempfile::tempdir().unwrap();
        let bin = bin_dir(dir.path());
        std::fs::create_dir(&bin).unwrap();
        let ordinary = dir.path().join("ordinary.json");
        std::fs::write(&ordinary, b"{\"version\":\"unchanged\"}").unwrap();
        std::os::unix::fs::symlink(&ordinary, bin.join("pending.json")).unwrap();
        use std::os::unix::ffi::OsStrExt;
        let fifo =
            std::ffi::CString::new(bin.join("rollback.json").as_os_str().as_bytes()).unwrap();
        assert_eq!(unsafe { libc::mkfifo(fifo.as_ptr(), 0o600) }, 0);
        let started = std::time::Instant::now();
        let boot = start_state(dir.path());
        assert!(boot.pending.is_none() && boot.rollback.is_none());
        let status = crate::manualupd::state(dir.path(), crate::Edition::Station);
        assert!(status["pending"].is_null() && status["rollback"].is_null());
        assert!(started.elapsed() < Duration::from_secs(2));
        assert_eq!(
            std::fs::read(&ordinary).unwrap(),
            b"{\"version\":\"unchanged\"}"
        );
    }

    #[test]
    fn executable_hash_streams_across_buffer_boundaries() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("binary");
        for length in [0, 1, 65535, 65536, 65537, 131073] {
            let bytes: Vec<u8> = (0..length).map(|i| (i % 251) as u8).collect();
            std::fs::write(&path, &bytes).unwrap();
            assert_eq!(executable_sha256(&path).unwrap(), sha256_hex(&bytes));
        }
    }

    fn key() -> (Ed25519KeyPair, String) {
        use base64::Engine;
        let rng = ring::rand::SystemRandom::new();
        let doc = Ed25519KeyPair::generate_pkcs8(&rng).unwrap();
        let k = Ed25519KeyPair::from_pkcs8(doc.as_ref()).unwrap();
        let pk = format!(
            "ed25519:{}",
            base64::engine::general_purpose::STANDARD.encode(k.public_key().as_ref())
        );
        (k, pk)
    }

    fn announce(k: &Ed25519KeyPair, bytes: &[u8], version: &str, arch: &str) -> Value {
        use base64::Engine;
        let m = json!({ "edition": "station", "arch": arch, "version": version, "size": bytes.len(),
            "sha256": sha256_hex(bytes), "published_at_utc": "2026-11-04T12:00:00Z", "hub_instance_id": "h" });
        let sig = format!(
            "ed25519:{}",
            base64::engine::general_purpose::STANDARD
                .encode(k.sign(canonical(&m).as_bytes()).as_ref())
        );
        json!({ "update_id": 1, "release": { "version": version, "edition": "station", "arch": arch, "size": bytes.len(),
            "sha256": sha256_hex(bytes), "url": "/api/v1/station/update/1/binary", "manifest": m, "signature": sig },
            "not_before_utc": "2026-11-04T12:00:00Z", "not_after_utc": "2026-11-04T14:00:00Z", "confirm_within_s": 300 })
    }

    #[test]
    fn refuse_downgrade_and_build_only_replay() {
        let (key, public) = key();
        for (candidate, installed, accepted) in [
            ("1.0.0", "2.0.0", false),
            ("2.0.0+new", "2.0.0+old", false),
            ("2.0.0-rc.1", "2.0.0", false),
            ("2.0.0", "2.0.0-rc.1", true),
            ("2.0.0-rc.10", "2.0.0-rc.2", true),
            ("1.10.0", "1.9.0", true),
            ("invalid", "1.0.0", false),
            ("2.0.0", "invalid", false),
        ] {
            let body = announce(&key, b"binary", candidate, "aarch64-linux-musl");
            assert_eq!(
                check_announce(&body, &public, "station", "aarch64-linux-musl", installed).is_ok(),
                accepted,
                "{candidate} vs {installed}"
            );
        }
    }

    #[test]
    fn limites_du_marqueur_avant_telechargement() {
        let (k, pk) = key();
        let good = announce(&k, b"fixture", "9.9.9", "x86_64-gnu");
        for (field, value) in [
            ("update_id", json!(-1)),
            ("update_id", json!(0)),
            ("confirm_within_s", json!(1_000_000_000u64)),
            ("confirm_within_s", json!(-1)),
        ] {
            let mut bad = good.clone();
            bad[field] = value;
            assert!(check_announce(&bad, &pk, "station", "x86_64-gnu", "0.1.0").is_err());
        }
        assert!(check_announce(&good, "", "station", "x86_64-gnu", "0.1.0").is_err());
    }

    #[test]
    fn annonce_et_binaire() {
        let (k, pk) = key();
        let bytes = b"\x7fELF-faux-binaire".to_vec();
        let a = announce(&k, &bytes, "9.9.9", "x86_64-gnu");
        assert_eq!(
            check_announce(&a, &pk, "station", "x86_64-gnu", "0.1.0"),
            Ok(())
        );
        assert!(check_announce(&a, &pk, "master", "x86_64-gnu", "0.1.0")
            .unwrap_err()
            .contains("édition"));
        assert!(check_announce(&a, &pk, "station", "x86_64-gnu", "9.9.9")
            .unwrap_err()
            .contains("déjà"));
        let (_, other) = key();
        assert!(check_announce(&a, &other, "station", "x86_64-gnu", "0.1.0")
            .unwrap_err()
            .contains("signature"));
        let mut tampered = a.clone();
        tampered["release"]["size"] = json!(1);
        assert!(
            check_announce(&tampered, &pk, "station", "x86_64-gnu", "0.1.0")
                .unwrap_err()
                .contains("diffèrent")
        );
        assert_eq!(check_binary(&bytes, &a["release"]["manifest"]), Ok(()));
        assert!(check_binary(b"\x7fELF-autre", &a["release"]["manifest"]).is_err());
    }

    #[test]
    fn installed_snapshot_never_reuses_legacy_backup() {
        let root = tempfile::tempdir().unwrap();
        let legacy = root.path().join("bin/system");
        std::fs::create_dir_all(&legacy).unwrap();
        std::fs::write(legacy.join("rtkc-station"), b"obsolete").unwrap();
        apply_with_snapshot(root.path(), "2.0.0", b"candidate", &json!({}), || {
            Ok(&b"installed-v1"[..])
        })
        .unwrap();
        let bin = bin_dir(root.path());
        let first = std::fs::read_link(bin.join("previous")).unwrap();
        assert_eq!(
            std::fs::read(bin.join(&first).join("rtkc-station")).unwrap(),
            b"installed-v1"
        );
        std::fs::remove_file(bin.join("pending.json")).unwrap();
        std::fs::remove_file(bin.join("current")).unwrap();
        apply_with_snapshot(root.path(), "3.0.0", b"candidate2", &json!({}), || {
            Ok(&b"installed-v2"[..])
        })
        .unwrap();
        let second = std::fs::read_link(bin.join("previous")).unwrap();
        assert_ne!(first, second);
        assert_eq!(
            std::fs::read(bin.join(first).join("rtkc-station")).unwrap(),
            b"installed-v1"
        );
        assert_eq!(
            std::fs::read(bin.join(second).join("rtkc-station")).unwrap(),
            b"installed-v2"
        );
        assert_eq!(
            std::fs::read(legacy.join("rtkc-station")).unwrap(),
            b"obsolete"
        );
    }

    #[test]
    fn bascule_ab() {
        let dir = tempfile::tempdir().unwrap();
        let bytes = b"\x7fELF-v2".to_vec();
        let pending = json!({ "update_id": 3, "version": "2.0.0", "sha256": sha256_hex(&bytes), "attempts": 0 });
        apply(dir.path(), "2.0.0", &bytes, &pending).unwrap();
        let bin = bin_dir(dir.path());
        assert_eq!(
            std::fs::read_link(bin.join("current")).unwrap(),
            PathBuf::from("2.0.0")
        );
        let backup = std::fs::read_link(bin.join("previous")).unwrap();
        assert!(backup.to_str().unwrap().starts_with("system-"));
        assert!(bin.join(&backup).join("rtkc-station").is_file());
        assert_eq!(
            std::fs::read(bin.join("current/rtkc-station")).unwrap(),
            bytes
        );
        assert!(bin.join("pending.json").is_file());
        // A second update cannot overwrite an unconfirmed first one.
        let b3 = b"\x7fELF-v3".to_vec();
        assert!(apply(dir.path(), "3.0.0", &b3, &json!({ "version": "3.0.0" })).is_err());
        std::fs::remove_file(bin.join("pending.json")).unwrap();
        // After confirmation: previous ← 2.0.0.
        apply(dir.path(), "3.0.0", &b3, &json!({ "version": "3.0.0" })).unwrap();
        assert_eq!(
            std::fs::read_link(bin.join("current")).unwrap(),
            PathBuf::from("3.0.0")
        );
        assert_eq!(
            std::fs::read_link(bin.join("previous")).unwrap(),
            PathBuf::from("2.0.0")
        );
    }

    #[test]
    fn noms_de_version_refuses_avant_ecriture() {
        let root = tempfile::tempdir().unwrap();
        let base = root.path().join("untouched");
        for version in [
            "",
            ".",
            "..",
            "../escape",
            "/tmp/escape",
            "a/b",
            "a\\b",
            "current",
            "previous",
            "system",
            "history",
            "a\n",
        ] {
            assert!(
                apply(&base, version, b"unused", &json!({})).is_err(),
                "{version:?}"
            );
            assert!(!base.exists(), "no directory or file before validation");
        }
        assert!(apply(&base, &"a".repeat(129), b"unused", &json!({})).is_err());
        assert!(!base.exists());
    }

    #[cfg(unix)]
    #[test]
    fn fichier_temporaire_preexistant_jamais_tronque() {
        let root = tempfile::tempdir().unwrap();
        let vdir = bin_dir(root.path()).join("2.0.0");
        std::fs::create_dir_all(&vdir).unwrap();
        let victim = root.path().join("victim");
        std::fs::write(&victim, b"preserve").unwrap();
        let part = vdir.join("rtkc-station.part");
        std::os::unix::fs::symlink(&victim, &part).unwrap();
        assert!(apply(root.path(), "2.0.0", b"replacement", &json!({})).is_err());
        assert_eq!(std::fs::read(&victim).unwrap(), b"preserve");
        std::fs::remove_file(&part).unwrap();
        std::fs::write(&part, b"incomplete").unwrap();
        assert!(apply(root.path(), "2.0.0", b"replacement", &json!({})).is_err());
        assert_eq!(std::fs::read(&part).unwrap(), b"incomplete");
        assert!(!bin_dir(root.path()).join("current").exists());
    }

    #[test]
    fn marqueur_impossible_conserve_la_version_courante() {
        let dir = tempfile::tempdir().unwrap();
        apply(dir.path(), "2.0.0", b"version2", &json!({})).unwrap();
        let bin = bin_dir(dir.path());
        std::fs::remove_file(bin.join("pending.json")).unwrap();
        std::fs::create_dir(bin.join("pending.json")).unwrap();
        assert!(apply(dir.path(), "3.0.0", b"version3", &json!({})).is_err());
        assert_eq!(
            std::fs::read_link(bin.join("current")).unwrap(),
            PathBuf::from("2.0.0")
        );
        assert!(!bin.join("pending.json.part").exists());
        std::fs::remove_dir(bin.join("pending.json")).unwrap();
        apply(dir.path(), "3.0.0", b"version3", &json!({})).unwrap();
    }

    #[cfg(unix)]
    #[test]
    fn version_store_refuses_directory_links_and_reused_versions() {
        for kind in ["base", "bin", "system", "version", "current"] {
            let root = tempfile::tempdir().unwrap();
            let outside = root.path().join("outside");
            std::fs::create_dir(&outside).unwrap();
            std::fs::write(outside.join("rtkc-station"), b"preserve").unwrap();
            let base = root.path().join("base");
            if kind == "base" {
                std::os::unix::fs::symlink(&outside, &base).unwrap();
            } else {
                std::fs::create_dir(&base).unwrap();
                if kind == "bin" {
                    std::os::unix::fs::symlink(&outside, base.join("bin")).unwrap();
                } else {
                    let bin = base.join("bin");
                    std::fs::create_dir(&bin).unwrap();
                    let name = match kind {
                        "system" => "system",
                        "version" => "2.0.0",
                        _ => "current",
                    };
                    std::os::unix::fs::symlink(&outside, bin.join(name)).unwrap();
                }
            }
            assert!(
                apply(&base, "2.0.0", b"replacement", &json!({})).is_err(),
                "{kind}"
            );
            assert_eq!(
                std::fs::read(outside.join("rtkc-station")).unwrap(),
                b"preserve"
            );
            assert_eq!(std::fs::read_dir(&outside).unwrap().count(), 1, "{kind}");
        }
        let d = tempfile::tempdir().unwrap();
        apply(d.path(), "2.0.0", b"original", &json!({})).unwrap();
        let bin = bin_dir(d.path());
        std::fs::remove_file(bin.join("pending.json")).unwrap();
        assert!(apply(d.path(), "2.0.0", b"replacement", &json!({})).is_err());
        assert_eq!(
            std::fs::read(bin.join("2.0.0/rtkc-station")).unwrap(),
            b"original"
        );
        assert_eq!(
            std::fs::read_link(bin.join("current")).unwrap(),
            PathBuf::from("2.0.0")
        );
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn version_store_refuses_ancestor_before_creation() {
        let root = tempfile::tempdir().unwrap();
        let outside = root.path().join("outside");
        std::fs::create_dir(&outside).unwrap();
        let alias = root.path().join("alias");
        std::os::unix::fs::symlink(&outside, &alias).unwrap();
        assert!(VersionDirectory::versions(&alias.join("new/base")).is_err());
        assert_eq!(std::fs::read_dir(&outside).unwrap().count(), 0);
        std::fs::create_dir_all(outside.join("existing/base")).unwrap();
        assert!(VersionDirectory::versions(&alias.join("existing/base")).is_err());
        assert!(!outside.join("existing/base/bin").exists());
        let normal = root.path().join("normal/new/base");
        let versions = VersionDirectory::versions(&normal).unwrap();
        assert!(normal.join("bin").is_dir());
        assert!(versions.file.metadata().unwrap().is_dir());
    }

    #[cfg(target_os = "linux")]
    #[cfg(unix)]
    #[test]
    fn marker_replacement_and_mutation_refused_even_with_same_json() {
        let d = tempfile::tempdir().unwrap();
        let p = d.path().join("pending.json");
        let value = json!({"update_id": 1});
        std::fs::write(&p, serde_json::to_vec(&value).unwrap()).unwrap();
        let held = std::fs::File::open(&p).unwrap();
        marker_unchanged(&held, &p, &value).unwrap();
        std::fs::rename(&p, d.path().join("old")).unwrap();
        std::fs::write(&p, serde_json::to_vec(&value).unwrap()).unwrap();
        assert!(marker_unchanged(&held, &p, &value).is_err());
        let replacement = std::fs::File::open(&p).unwrap();
        std::fs::write(&p, b"{\"update_id\":2}").unwrap();
        assert!(marker_unchanged(&replacement, &p, &value).is_err());
        assert!(p.exists());
    }

    #[test]
    fn archive_failure_preserves_pending_and_success_keeps_exact_document() {
        let temp = tempfile::tempdir().unwrap();
        let bin = VersionDirectory::versions(temp.path()).unwrap();
        let source = bin.path.join("pending.json");
        let raw = b"{ \"update_id\": 12, \"attempts\": 1 }";
        let value: Value = serde_json::from_slice(raw).unwrap();
        std::fs::write(&source, raw).unwrap();
        std::fs::write(bin.path.join("history"), b"blocked").unwrap();
        assert!(archive(temp.path(), "pending", &value).is_err());
        assert_eq!(std::fs::read(&source).unwrap(), raw);
        std::fs::remove_file(bin.path.join("history")).unwrap();
        assert!(archive(temp.path(), "pending", &json!({"other": 1})).is_err());
        assert!(source.exists());
        archive(temp.path(), "pending", &value).unwrap();
        assert!(!source.exists());
        let files: Vec<_> = std::fs::read_dir(bin.path.join("history"))
            .unwrap()
            .collect();
        assert_eq!(files.len(), 1);
        assert_eq!(
            std::fs::read(files[0].as_ref().unwrap().path()).unwrap(),
            raw
        );
    }

    #[test]
    fn version_directory_anchor_and_lock_remain_local() {
        let root = tempfile::tempdir().unwrap();
        let versions = VersionDirectory::versions(root.path()).unwrap();
        let lock = private_update_lock(&versions).unwrap();
        assert!(private_update_lock(&versions).is_err());
        let outside = root.path().join("outside");
        std::fs::create_dir(&outside).unwrap();
        std::fs::rename(root.path().join("bin"), root.path().join("retained")).unwrap();
        std::os::unix::fs::symlink(&outside, root.path().join("bin")).unwrap();
        write_executable_new(&versions.path.join("fixture"), &mut &b"local"[..]).unwrap();
        assert_eq!(
            std::fs::read(root.path().join("retained/fixture")).unwrap(),
            b"local"
        );
        assert_eq!(std::fs::read_dir(outside).unwrap().count(), 0);
        drop(lock);
        assert!(private_update_lock(&versions).is_ok());
    }
}

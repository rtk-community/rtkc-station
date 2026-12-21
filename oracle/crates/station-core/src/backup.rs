//! Sauvegarde automatique de la station (jalon 10, demande du 4/11) : `station.toml`, `secrets/`,
//! journaux (`corrections.jsonl`, `firmware.jsonl`…), curseurs du hub, copies d'avant correction
//! et sauvegardes de configuration des récepteurs, dans une archive `tar.gz` **chiffrée par age**
//! vers les clés publiques du propriétaire (`recipients`). La station ne détient jamais la clé qui
//! déchiffre : une archive volée ne révèle ni jeton ni mot de passe.
//!
//! Destinations : un dossier local (`dir`, clé USB ou second disque) et/ou un dépôt distant par
//! rclone (`remote = "nom:chemin"`) ; les identifiants du dépôt restent dans la configuration de
//! rclone du propriétaire, jamais dans `station.toml` (une chaîne de connexion avec paramètres
//! est refusée). Conservation : les `keep` dernières archives de cette station, de chaque côté.
//!
//! Restauration sans la station : `age -d -i clé.txt <archive> | tar xz` ; ou
//! `--restore-backup <archive> --identity <clé.txt>` (vers un dossier neuf, jamais par-dessus).

use std::io::{BufReader, Read, Write};
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::time::Duration;

use anyhow::{bail, Context, Result};
use serde::{Deserialize, Serialize};

/// Fichier plus gros : écarté (noté dans le manifeste) — flux RTCM, binaires, firmwares.
const MAX_FILE: u64 = 4 << 20;
/// Archive en clair au-delà : refus (configuration anormale, sauvegarde inutilisable).
const MAX_TOTAL: u64 = 64 << 20;
/// Dossiers retenus au premier niveau (le reste du dossier — binaires, sorties de fichiers,
/// autres logiciels si la configuration est rangée dans un dossier partagé — n'est pas parcouru).
const KEEP_DIRS: &[&str] = &["secrets", "receiver"];

/// Fichiers retenus au premier niveau : configuration et ses copies, journaux, curseurs du hub,
/// sauvegardes de configuration des récepteurs, autorités de certification.
fn keep_file(name: &str) -> bool {
    name.ends_with(".toml")
        || name.contains(".toml.")
        || name.ends_with(".jsonl")
        || name.ends_with(".json")
        || name.ends_with(".pem")
}
pub const PREFIX: &str = "rtkc-station-";
pub const EXT: &str = ".tar.gz.age";
pub const JOURNAL: &str = "backups.jsonl";
pub const MANIFEST: &str = "MANIFEST.json";
const RCLONE_TIMEOUT: Duration = Duration::from_secs(30 * 60);

#[derive(Debug, Clone, Deserialize, Serialize, PartialEq)]
#[serde(deny_unknown_fields)]
pub struct BackupConfig {
    /// Dossier local des archives (clé USB, second disque).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub dir: Option<PathBuf>,
    /// Dépôt distant rclone, « nom:chemin » (S3, SFTP, Drive… configuré par `rclone config`).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub remote: Option<String>,
    /// Clés publiques age du propriétaire (`age1…`) : au moins une.
    pub recipients: Vec<String>,
    /// Rythme, en heures (1 à 168).
    #[serde(default = "default_every_h")]
    pub every_h: u32,
    /// Archives gardées de chaque côté (1 à 365).
    #[serde(default = "default_keep")]
    pub keep: usize,
}

fn default_every_h() -> u32 {
    24
}

fn default_keep() -> usize {
    14
}

impl BackupConfig {
    pub fn validate(&self) -> Result<()> {
        if self.dir.is_none() && self.remote.is_none() {
            bail!("[backup] : dir (dossier local) ou remote (dépôt rclone), au moins un");
        }
        recipients(&self.recipients)?;
        if !(1..=168).contains(&self.every_h) {
            bail!("[backup] every_h : 1 à 168 heures");
        }
        if !(1..=365).contains(&self.keep) {
            bail!("[backup] keep : 1 à 365 archives");
        }
        if let Some(r) = &self.remote {
            check_remote(r)?;
        }
        Ok(())
    }
}

/// « nom:chemin » seulement : pas de dépôt à la volée (« :s3,access_key_id=…: ») ni d'option, pour
/// que les identifiants restent dans la configuration de rclone.
pub fn check_remote(r: &str) -> Result<()> {
    let Some((name, path)) = r.split_once(':') else {
        bail!("[backup] remote : « nom:chemin » attendu (dépôt déclaré par rclone config)");
    };
    if name.is_empty()
        || !name
            .chars()
            .all(|c| c.is_ascii_alphanumeric() || "_-. ".contains(c))
        || name.starts_with('-')
        || path.starts_with('-')
        || r.contains(',')
        || r.contains('\n')
    {
        bail!("[backup] remote : « nom:chemin » attendu, sans paramètre ni identifiant (ils restent dans rclone.conf)");
    }
    Ok(())
}

pub fn recipients(list: &[String]) -> Result<Vec<age::x25519::Recipient>> {
    if list.is_empty() {
        bail!("[backup] recipients : au moins une clé publique age (age1…) ; jamais de sauvegarde en clair");
    }
    list.iter()
        .map(|s| {
            s.trim()
                .parse::<age::x25519::Recipient>()
                .map_err(|e| anyhow::anyhow!("[backup] recipients : « {s} » : {e}"))
        })
        .collect()
}

/// État de la dernière sauvegarde, exposé dans `/api/status` (`backup`).
#[derive(Debug, Clone, Default, Serialize, Deserialize, PartialEq)]
pub struct Status {
    pub at_utc: String,
    pub ok: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub file: Option<String>,
    pub size: u64,
    pub files: usize,
    pub skipped: usize,
    pub local: bool,
    pub remote: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub error: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub next_utc: Option<String>,
}

pub static STATUS: Mutex<Option<Status>> = Mutex::new(None);

pub fn status_json() -> serde_json::Value {
    STATUS
        .lock()
        .ok()
        .and_then(|s| s.clone())
        .map(|s| serde_json::to_value(s).unwrap_or_default())
        .unwrap_or(serde_json::Value::Null)
}

/// Fichiers retenus : (chemin réel, chemin dans l'archive).
#[derive(Debug, Default)]
pub struct Collected {
    pub files: Vec<(PathBuf, String)>,
    pub skipped: Vec<(String, &'static str)>,
    pub total: u64,
}

/// Parcourt le dossier de la configuration (et le dossier d'état s'il est ailleurs, rangé sous
/// `etat/`) : au premier niveau, `secrets/`, `receiver/` et les fichiers de la station
/// (`keep_file`) ; fichiers ordinaires de 4 Mio au plus ; jamais le dossier des sauvegardes.
pub fn collect(config_dir: &Path, state_dir: &Path, exclude: &[PathBuf]) -> Result<Collected> {
    let dot = |p: &Path| -> PathBuf {
        if p.as_os_str().is_empty() {
            PathBuf::from(".")
        } else {
            p.to_path_buf()
        }
    };
    let (config_dir, state_dir) = (dot(config_dir), dot(state_dir));
    let mut c = Collected::default();
    let ex: Vec<PathBuf> = exclude
        .iter()
        .filter_map(|p| p.canonicalize().ok())
        .collect();
    let cd = config_dir
        .canonicalize()
        .with_context(|| format!("dossier {}", config_dir.display()))?;
    walk(&cd, "", 0, &ex, &mut c)?;
    if let Ok(sd) = state_dir.canonicalize() {
        if sd != cd && !sd.starts_with(&cd) {
            walk(&sd, "etat/", 0, &ex, &mut c)?;
        }
    }
    c.files.sort_by(|a, b| a.1.cmp(&b.1));
    Ok(c)
}

fn walk(dir: &Path, rel: &str, depth: usize, ex: &[PathBuf], c: &mut Collected) -> Result<()> {
    let mut entries: Vec<_> = std::fs::read_dir(dir)
        .with_context(|| format!("lecture de {}", dir.display()))?
        .filter_map(|e| e.ok())
        .collect();
    entries.sort_by_key(|e| e.file_name());
    for e in entries {
        let name = e.file_name().to_string_lossy().into_owned();
        let path = e.path();
        let r = format!("{rel}{name}");
        let Ok(meta) = std::fs::symlink_metadata(&path) else {
            continue;
        };
        if meta.file_type().is_symlink() {
            c.skipped.push((r, "lien symbolique"));
            continue;
        }
        if meta.is_dir() {
            if name.starts_with('.')
                || (depth == 0 && !KEEP_DIRS.contains(&name.as_str()))
                || depth >= 3
                || path
                    .canonicalize()
                    .map(|p| ex.iter().any(|x| p.starts_with(x)))
                    .unwrap_or(true)
            {
                continue;
            }
            walk(&path, &format!("{r}/"), depth + 1, ex, c)?;
            continue;
        }
        if !meta.is_file()
            || name.ends_with(EXT)
            || name.ends_with(".part")
            || (depth == 0 && !keep_file(&name))
        {
            continue;
        }
        if meta.len() > MAX_FILE {
            c.skipped.push((r, "plus de 4 Mio"));
            continue;
        }
        c.total += meta.len();
        if c.total > MAX_TOTAL {
            bail!("plus de 64 Mio à sauvegarder : dossier de sortie de fichiers dans le dossier de la configuration ?");
        }
        c.files.push((path, r));
    }
    Ok(())
}

fn sha256_hex(b: &[u8]) -> String {
    ring::digest::digest(&ring::digest::SHA256, b)
        .as_ref()
        .iter()
        .map(|x| format!("{x:02x}"))
        .collect()
}

/// Écrit l'archive chiffrée : `MANIFEST.json` d'abord (fichiers, tailles, SHA-256, écartés), puis
/// les fichiers avec leurs droits. Rend le nombre de fichiers archivés.
pub fn write_archive<W: Write>(
    c: &Collected,
    recips: &[age::x25519::Recipient],
    station: &str,
    out: W,
) -> Result<(usize, W)> {
    let enc = age::Encryptor::with_recipients(recips.iter().map(|r| r as &dyn age::Recipient))
        .map_err(|e| anyhow::anyhow!("chiffrement : {e}"))?;
    let aw = enc.wrap_output(out)?;
    let gz = flate2::write::GzEncoder::new(aw, flate2::Compression::default());
    let mut tar = tar::Builder::new(gz);
    let mut list = Vec::new();
    let mut data = Vec::new();
    for (path, rel) in &c.files {
        let mut b = Vec::new();
        match std::fs::File::open(path).and_then(|mut f| f.read_to_end(&mut b)) {
            Ok(_) => {}
            // Fichier disparu entre le parcours et la lecture (rotation) : noté, pas une erreur.
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => continue,
            Err(e) => return Err(e).with_context(|| format!("lecture de {}", path.display())),
        }
        let meta = std::fs::metadata(path)?;
        list.push(serde_json::json!({ "path": rel, "size": b.len(), "sha256": sha256_hex(&b) }));
        data.push((rel.clone(), b, meta));
    }
    let manifest = serde_json::to_vec_pretty(&serde_json::json!({
        "kind": "rtkc-station-backup",
        "version": 1,
        "station": station,
        "software": env!("CARGO_PKG_VERSION"),
        "created_utc": horodate::Horodate::now().to_rfc3339_secs(),
        "files": list,
        "skipped": c.skipped.iter().map(|(p, why)| serde_json::json!({ "path": p, "reason": why })).collect::<Vec<_>>(),
    }))?;
    let now = horodate::Horodate::now().timestamp().max(0) as u64;
    let mut h = tar::Header::new_gnu();
    h.set_size(manifest.len() as u64);
    h.set_mode(0o600);
    h.set_mtime(now);
    h.set_cksum();
    tar.append_data(&mut h, MANIFEST, manifest.as_slice())?;
    for (rel, b, meta) in &data {
        let mut h = tar::Header::new_gnu();
        h.set_size(b.len() as u64);
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            h.set_mode(meta.permissions().mode() & 0o777);
        }
        #[cfg(not(unix))]
        h.set_mode(0o600);
        h.set_mtime(
            meta.modified()
                .ok()
                .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
                .map(|d| d.as_secs())
                .unwrap_or(now),
        );
        h.set_cksum();
        tar.append_data(&mut h, rel, b.as_slice())?;
    }
    let gz = tar.into_inner()?;
    let aw = gz.finish()?;
    let out = aw.finish()?;
    Ok((data.len(), out))
}

/// Ouvre une archive avec la clé privée du propriétaire (fichier d'`age-keygen`).
pub fn open_archive(file: &Path, identity_file: &Path) -> Result<tar::Archive<impl Read>> {
    let ids = age::IdentityFile::from_buffer(BufReader::new(
        std::fs::File::open(identity_file)
            .with_context(|| format!("clé {}", identity_file.display()))?,
    ))?
    .into_identities()
    .map_err(|e| anyhow::anyhow!("clé {} : {e}", identity_file.display()))?;
    let f = BufReader::new(
        std::fs::File::open(file).with_context(|| format!("archive {}", file.display()))?,
    );
    let d = age::Decryptor::new(f).map_err(|e| anyhow::anyhow!("archive illisible : {e}"))?;
    let r = d
        .decrypt(ids.iter().map(|i| i.as_ref() as &dyn age::Identity))
        .map_err(|e| anyhow::anyhow!("déchiffrement : {e} (autre clé ?)"))?;
    Ok(tar::Archive::new(flate2::read::GzDecoder::new(r)))
}

/// Contenu d'une archive : (chemin, taille), manifeste compris.
pub fn list(file: &Path, identity_file: &Path) -> Result<Vec<(String, u64)>> {
    let mut a = open_archive(file, identity_file)?;
    let mut v = Vec::new();
    for e in a.entries()? {
        let e = e?;
        v.push((e.path()?.to_string_lossy().into_owned(), e.size()));
    }
    Ok(v)
}

/// Extrait vers un dossier neuf (ou vide), puis vérifie chaque fichier contre le manifeste.
pub fn restore(file: &Path, identity_file: &Path, to: &Path) -> Result<usize> {
    if to.exists() && std::fs::read_dir(to)?.next().is_some() {
        bail!(
            "{} n'est pas vide : la restauration ne remplace rien",
            to.display()
        );
    }
    std::fs::create_dir_all(to)?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(to, std::fs::Permissions::from_mode(0o700))?;
    }
    let mut a = open_archive(file, identity_file)?;
    a.set_preserve_permissions(true);
    for e in a.entries()? {
        let mut e = e?;
        // unpack_in refuse les chemins absolus et « .. ».
        if !e.unpack_in(to)? {
            bail!("chemin refusé dans l'archive : {}", e.path()?.display());
        }
    }
    let m: serde_json::Value =
        serde_json::from_slice(&std::fs::read(to.join(MANIFEST)).context("manifeste absent")?)?;
    let files = m["files"].as_array().cloned().unwrap_or_default();
    for f in &files {
        let rel = f["path"].as_str().unwrap_or_default();
        let b = std::fs::read(to.join(rel)).with_context(|| format!("{rel} absent"))?;
        if Some(sha256_hex(&b).as_str()) != f["sha256"].as_str() {
            bail!("{rel} : SHA-256 différent du manifeste");
        }
    }
    Ok(files.len())
}

/// Crée une paire de clés age : la clé privée dans `path` (0600, refus s'il existe), la publique
/// rendue. À faire de préférence sur l'ordinateur du propriétaire ; sur la station, déplacer
/// ensuite la clé privée hors de la station.
pub fn keygen(path: &Path) -> Result<String> {
    use age::secrecy::ExposeSecret;
    let id = age::x25519::Identity::generate();
    let public = id.to_public().to_string();
    let mut o = std::fs::OpenOptions::new();
    o.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        o.mode(0o600);
    }
    let mut f = o
        .open(path)
        .with_context(|| format!("{} (existe déjà ?)", path.display()))?;
    writeln!(
        f,
        "# created: {}\n# public key: {public}\n{}",
        horodate::Horodate::now().to_rfc3339_secs(),
        id.to_string().expose_secret()
    )?;
    f.sync_all()?;
    Ok(public)
}

/// Nom de fichier sûr d'après le nom de la station.
pub fn slug(name: &str) -> String {
    let s: String = name
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() {
                c.to_ascii_lowercase()
            } else {
                '-'
            }
        })
        .collect();
    let s = s
        .split('-')
        .filter(|x| !x.is_empty())
        .collect::<Vec<_>>()
        .join("-");
    if s.is_empty() {
        "station".into()
    } else {
        s.chars().take(40).collect()
    }
}

/// Archives de cette station, de la plus ancienne à la plus récente.
fn ours(names: impl Iterator<Item = String>, slug: &str) -> Vec<String> {
    let p = format!("{PREFIX}{slug}-");
    let mut v: Vec<String> = names
        .filter(|n| n.starts_with(&p) && n.ends_with(EXT))
        .collect();
    v.sort();
    v
}

pub(crate) async fn rclone(args: &[&str]) -> Result<String> {
    let bin = std::env::var("STATION_RCLONE").unwrap_or_else(|_| "rclone".into());
    rclone_with(&bin, args).await
}

/// `rclone` par son chemin (`STATION_RCLONE` en service ; doublure dans les essais).
pub(crate) async fn rclone_with(bin: &str, args: &[&str]) -> Result<String> {
    use tokio::io::AsyncReadExt;
    let operation = args.first().copied().unwrap_or("commande");
    let mut child = tokio::process::Command::new(bin)
        .args(args)
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped())
        .kill_on_drop(true)
        .spawn()
        .with_context(|| format!("{bin} introuvable (paquet rclone, puis « rclone config »)"))?;
    async fn bounded<R: tokio::io::AsyncRead + Unpin>(reader: R, limit: usize) -> Result<Vec<u8>> {
        let mut bytes = Vec::new();
        reader
            .take(limit as u64 + 1)
            .read_to_end(&mut bytes)
            .await?;
        if bytes.len() > limit {
            bail!("sortie rclone trop volumineuse");
        }
        Ok(bytes)
    }
    let stdout = child.stdout.take().context("stdout rclone absent")?;
    let stderr = child.stderr.take().context("stderr rclone absent")?;
    let result = tokio::time::timeout(RCLONE_TIMEOUT, async {
        tokio::try_join!(
            async { child.wait().await.map_err(anyhow::Error::from) },
            bounded(stdout, 1024 * 1024),
            bounded(stderr, 64 * 1024)
        )
    })
    .await;
    let (status, stdout, stderr) = match result {
        Ok(Ok(output)) => output,
        other => {
            let _ = child.kill().await;
            let _ = child.wait().await;
            return match other {
                Ok(Err(error)) => Err(error),
                Err(_) => Err(anyhow::anyhow!("rclone {operation} : plus de 30 min")),
                _ => unreachable!(),
            };
        }
    };
    if !status.success() {
        let err = String::from_utf8_lossy(&stderr);
        bail!(
            "rclone {operation} : {}",
            err.lines().last().unwrap_or("échec").trim()
        );
    }
    Ok(String::from_utf8_lossy(&stdout).into_owned())
}

/// Une sauvegarde complète : archive, copie locale, envoi distant, rotation, journal.
pub async fn run_once(
    cfg: &BackupConfig,
    station: &str,
    config_dir: &Path,
    state_dir: &Path,
    exclude: Vec<PathBuf>,
) -> Status {
    let mut st = Status {
        at_utc: horodate::Horodate::now().to_rfc3339_secs(),
        ..Default::default()
    };
    if let Err(e) = run_inner(cfg, station, config_dir, state_dir, exclude, &mut st).await {
        st.ok = false;
        st.error = Some(format!("{e:#}"));
    }
    let line = serde_json::to_string(&st).unwrap_or_default();
    if let Ok(mut f) = std::fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(state_dir.join(JOURNAL))
    {
        let _ = writeln!(f, "{line}");
    }
    st
}

async fn run_inner(
    cfg: &BackupConfig,
    station: &str,
    config_dir: &Path,
    state_dir: &Path,
    mut exclude: Vec<PathBuf>,
    st: &mut Status,
) -> Result<()> {
    let recips = recipients(&cfg.recipients)?;
    let slug = slug(station);
    let name = format!(
        "{PREFIX}{slug}-{}{EXT}",
        horodate::Horodate::now().format("%Y%m%dT%H%M%SZ")
    );
    let tmp_dir = state_dir.join("sauvegardes-envoi");
    let dir = cfg.dir.clone().unwrap_or_else(|| tmp_dir.clone());
    std::fs::create_dir_all(&dir).with_context(|| {
        format!(
            "dossier des sauvegardes {} (clé USB montée ?)",
            dir.display()
        )
    })?;
    exclude.push(dir.clone());
    exclude.push(tmp_dir.clone());
    let file = dir.join(&name);
    let part = dir.join(format!("{name}.part"));
    let (cd, sd, station_s) = (
        config_dir.to_path_buf(),
        state_dir.to_path_buf(),
        station.to_string(),
    );
    let part2 = part.clone();
    let (files, skipped, size) = tokio::task::spawn_blocking(move || -> Result<_> {
        let c = collect(&cd, &sd, &exclude)?;
        // Audit ST-14 : le nom du « .part » est prévisible (daté à la seconde). Un « .part » déjà
        // là (par exemple un lien posé dans le dossier vers un fichier d'un autre compte) est
        // retiré, puis le fichier est créé à neuf, en exclusif et sans suivre de lien.
        match std::fs::remove_file(&part2) {
            Err(e) if e.kind() != std::io::ErrorKind::NotFound => return Err(e.into()),
            _ => {}
        }
        let mut o = std::fs::OpenOptions::new();
        o.write(true).create_new(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            o.mode(0o600).custom_flags(libc::O_NOFOLLOW);
        }
        let f = o.open(&part2)?;
        let (n, f) = write_archive(&c, &recips, &station_s, std::io::BufWriter::new(f))?;
        let f = f.into_inner().map_err(|e| e.into_error())?;
        f.sync_all()?;
        Ok((n, c.skipped.len(), f.metadata()?.len()))
    })
    .await??;
    // `rename` ne suit aucun lien : ni le « .part », créé ci-dessus, ni un lien posé sous le nom
    // final, qui est remplacé et non suivi.
    std::fs::rename(&part, &file)?;
    st.file = Some(name.clone());
    st.files = files;
    st.skipped = skipped;
    st.size = size;
    st.local = cfg.dir.is_some();
    // Rotation locale.
    if cfg.dir.is_some() {
        let names = std::fs::read_dir(&dir)?
            .filter_map(|e| e.ok())
            .map(|e| e.file_name().to_string_lossy().into_owned());
        let v = ours(names, &slug);
        for old in v.iter().take(v.len().saturating_sub(cfg.keep)) {
            let _ = std::fs::remove_file(dir.join(old));
        }
    }
    let mut remote_err = None;
    if let Some(r) = &cfg.remote {
        let base = r.trim_end_matches('/');
        let target = format!("{base}/{name}");
        match rclone(&["copyto", &file.to_string_lossy(), &target]).await {
            Ok(_) => {
                st.remote = true;
                if let Ok(listing) = rclone(&["lsf", "--files-only", base]).await {
                    let v = ours(listing.lines().map(|l| l.trim().to_string()), &slug);
                    for old in v.iter().take(v.len().saturating_sub(cfg.keep)) {
                        let _ = rclone(&["deletefile", &format!("{base}/{old}")]).await;
                    }
                }
            }
            Err(e) => remote_err = Some(e),
        }
        if cfg.dir.is_none() {
            let _ = std::fs::remove_file(&file);
        }
    }
    if let Some(e) = remote_err {
        return Err(e);
    }
    st.ok = true;
    Ok(())
}

/// Boucle de la station : première sauvegarde quelques minutes après le démarrage
/// (`STATION_BACKUP_DELAY_S`, défaut 300), puis toutes les `every_h` heures ; après un échec,
/// nouvel essai dans l'heure.
pub async fn run(
    cfg: BackupConfig,
    station: String,
    config_dir: PathBuf,
    state_dir: PathBuf,
    exclude: Vec<PathBuf>,
) {
    let first = std::env::var("STATION_BACKUP_DELAY_S")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(300u64);
    let mut wait = Duration::from_secs(first);
    loop {
        let next =
            horodate::Horodate::now() + horodate::duration_from_std(wait).unwrap_or_default();
        if let Ok(mut s) = STATUS.lock() {
            let mut cur = s.clone().unwrap_or_default();
            cur.next_utc = Some(next.to_rfc3339_secs());
            *s = Some(cur);
        }
        tokio::time::sleep(wait).await;
        let mut st = run_once(&cfg, &station, &config_dir, &state_dir, exclude.clone()).await;
        wait = if st.ok {
            tracing::info!(
                "sauvegarde {} : {} fichiers, {} octets{}{}",
                st.file.as_deref().unwrap_or(""),
                st.files,
                st.size,
                if st.local { ", copie locale" } else { "" },
                if st.remote { ", dépôt distant" } else { "" }
            );
            Duration::from_secs(u64::from(cfg.every_h) * 3600)
        } else {
            tracing::warn!(
                "sauvegarde en échec : {}",
                st.error.as_deref().unwrap_or("?")
            );
            Duration::from_secs(3600).min(Duration::from_secs(u64::from(cfg.every_h) * 3600))
        };
        st.next_utc = Some(
            (horodate::Horodate::now() + horodate::duration_from_std(wait).unwrap_or_default())
                .to_rfc3339_secs(),
        );
        if let Ok(mut s) = STATUS.lock() {
            *s = Some(st);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[cfg(unix)]
    #[tokio::test]
    async fn rclone_sorties_bornees_et_erreur_preservee() {
        assert_eq!(
            rclone_with("/bin/sh", &["-c", "printf normal"])
                .await
                .unwrap(),
            "normal"
        );
        let error = rclone_with("/bin/sh", &["-c", "printf refuse >&2; exit 1"])
            .await
            .unwrap_err();
        assert!(error.to_string().contains("refuse"));
        for command in ["head -c 1048577 /dev/zero", "head -c 65537 /dev/zero >&2"] {
            let result = tokio::time::timeout(
                Duration::from_secs(5),
                rclone_with("/bin/sh", &["-c", command]),
            )
            .await
            .unwrap();
            assert!(result.unwrap_err().to_string().contains("trop volumineuse"));
        }
    }

    #[test]
    fn remote_sans_identifiant() {
        assert!(check_remote("s3perso:rtkc/station-b").is_ok());
        assert!(check_remote("nas:").is_ok());
        assert!(check_remote(":s3,access_key_id=AK,secret_access_key=SK:bucket").is_err());
        assert!(check_remote("s3:bucket,x=y").is_err());
        assert!(check_remote("sans-deux-points").is_err());
        assert!(check_remote("--config=/tmp/x:y").is_err());
    }

    #[test]
    fn slug_et_rotation() {
        assert_eq!(slug("Base de l'Église n°2"), "base-de-l-glise-n-2");
        assert_eq!(slug("  "), "station");
        let v = ours(
            [
                "rtkc-station-a-20261104T010000Z.tar.gz.age",
                "rtkc-station-ab-20261101T010000Z.tar.gz.age",
                "rtkc-station-a-20261103T010000Z.tar.gz.age",
                "autre.tar.gz.age",
                "rtkc-station-a-20261105T010000Z.tar.gz.age.part",
            ]
            .into_iter()
            .map(String::from),
            "a",
        );
        assert_eq!(
            v,
            vec![
                "rtkc-station-a-20261103T010000Z.tar.gz.age",
                "rtkc-station-a-20261104T010000Z.tar.gz.age"
            ]
        );
    }

    /// Audit ST-14 : le « .part » (nom daté à la seconde, donc prévisible) est créé à neuf, en
    /// exclusif, sans suivre de lien. Des liens posés à l'avance sous les noms des 10 prochaines
    /// secondes, vers un fichier « victime », ne font écrire ni la victime ni rien à travers eux ;
    /// la sauvegarde publiée est un vrai fichier, pas le lien renommé.
    #[cfg(unix)]
    #[tokio::test]
    async fn sauvegarde_part_lien_pose_a_l_avance() {
        let d = tempfile::tempdir().unwrap();
        let conf = d.path().join("conf");
        let dir = d.path().join("cle-usb");
        std::fs::create_dir_all(&conf).unwrap();
        std::fs::create_dir_all(&dir).unwrap();
        std::fs::write(conf.join("station.toml"), "[station]\nname = \"x\"\n").unwrap();
        let victime = d.path().join("victime");
        std::fs::write(&victime, "V").unwrap();
        let public = keygen(&d.path().join("cle.txt")).unwrap();
        let t0 = horodate::Horodate::now().timestamp();
        for s in 0..10 {
            let t = horodate::Horodate::from_timestamp(t0 + s, 0).unwrap();
            let n = format!("{PREFIX}base-{}{EXT}.part", t.format("%Y%m%dT%H%M%SZ"));
            std::os::unix::fs::symlink(&victime, dir.join(n)).unwrap();
        }
        let cfg = BackupConfig {
            dir: Some(dir.clone()),
            remote: None,
            recipients: vec![public],
            every_h: 24,
            keep: 14,
        };
        let st = run_once(&cfg, "Base", &conf, &conf, vec![]).await;
        assert!(st.ok, "{:?}", st.error);
        assert!(std::fs::read(&victime).unwrap() == b"V", "victime écrasée");
        let file = dir.join(st.file.as_deref().unwrap());
        let m = std::fs::symlink_metadata(&file).unwrap();
        assert!(m.file_type().is_file(), "sauvegarde publiée : {m:?}");
        assert_eq!(m.len(), st.size);
        assert!(!dir
            .join(format!("{}.part", st.file.as_deref().unwrap()))
            .exists());
    }

    #[test]
    fn archive_chiffree_aller_retour() {
        let d = tempfile::tempdir().unwrap();
        let conf = d.path().join("conf");
        std::fs::create_dir_all(conf.join("secrets")).unwrap();
        std::fs::create_dir_all(conf.join("bin/history")).unwrap();
        std::fs::create_dir_all(conf.join("sauvegardes")).unwrap();
        std::fs::write(conf.join("station.toml"), "[station]\nname = \"x\"\n").unwrap();
        std::fs::write(conf.join("secrets/jeton"), "JETON-SECRET-123").unwrap();
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(
                conf.join("secrets/jeton"),
                std::fs::Permissions::from_mode(0o600),
            )
            .unwrap();
        }
        std::fs::write(conf.join("corrections.jsonl"), "{}\n").unwrap();
        std::fs::write(conf.join("bin/history/station"), vec![0u8; 100]).unwrap();
        std::fs::write(conf.join("autre.txt"), "hors station").unwrap();
        std::fs::create_dir_all(conf.join("receiver")).unwrap();
        std::fs::write(
            conf.join("receiver/um980.pkg"),
            vec![1u8; (MAX_FILE + 1) as usize],
        )
        .unwrap();
        std::fs::write(
            conf.join("station.toml.avant-correction-20261104"),
            "[station]\n",
        )
        .unwrap();
        std::fs::write(conf.join("sauvegardes/vieille.tar.gz.age"), "x").unwrap();
        let key = d.path().join("cle.txt");
        let public = keygen(&key).unwrap();
        assert!(public.starts_with("age1"));
        assert!(keygen(&key).is_err());
        let c = collect(&conf, &conf, &[conf.join("sauvegardes")]).unwrap();
        let names: Vec<_> = c.files.iter().map(|f| f.1.as_str()).collect();
        assert_eq!(
            names,
            [
                "corrections.jsonl",
                "secrets/jeton",
                "station.toml",
                "station.toml.avant-correction-20261104"
            ]
        );
        assert_eq!(
            c.skipped,
            vec![("receiver/um980.pkg".to_string(), "plus de 4 Mio")]
        );
        let r = recipients(std::slice::from_ref(&public)).unwrap();
        let (n, buf) = write_archive(&c, &r, "x", Vec::new()).unwrap();
        assert_eq!(n, 4);
        assert!(!buf.windows(16).any(|w| w == b"JETON-SECRET-123"));
        let arch = d.path().join("a.tar.gz.age");
        std::fs::write(&arch, &buf).unwrap();
        let l = list(&arch, &key).unwrap();
        assert_eq!(l[0].0, MANIFEST);
        assert_eq!(l.len(), 5);
        let to = d.path().join("restaure");
        assert_eq!(restore(&arch, &key, &to).unwrap(), 4);
        assert_eq!(
            std::fs::read_to_string(to.join("secrets/jeton")).unwrap(),
            "JETON-SECRET-123"
        );
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let m = std::fs::metadata(to.join("secrets/jeton")).unwrap();
            assert_eq!(m.permissions().mode() & 0o777, 0o600);
        }
        // Jamais par-dessus un dossier existant ; autre clé refusée.
        assert!(restore(&arch, &key, &to).is_err());
        let key2 = d.path().join("cle2.txt");
        keygen(&key2).unwrap();
        assert!(list(&arch, &key2).is_err());
        assert!(recipients(&[]).is_err());
        assert!(recipients(&["age1pasunecle".into()]).is_err());
    }
}

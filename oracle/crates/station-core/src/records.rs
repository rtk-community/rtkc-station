//! Archive des enregistrements (fin du lot S3 de l'audit RTKBase) : fichiers RINEX et RTCM écrits
//! par les sorties `rinex` et `file`, rangés par jour (`<dossier>/AAAAMMJJ/…`) ; liste, taille,
//! téléchargement, suppression (code du propriétaire).
//!
//! Seuls les fichiers des dossiers déclarés dans `station.toml` sont servis : le chemin demandé
//! est un jour (`AAAAMMJJ`) et un nom de fichier sans séparateur, résolu puis vérifié sous le
//! dossier de la sortie.

use std::path::{Path, PathBuf};

use anyhow::{bail, Context, Result};
use serde_json::{json, Value};

#[cfg(target_os = "linux")]
use crate::archive_dir::{child as directory_child, open as anchored_directory};
use crate::config::{Config, Output};

const QC_RAW_BYTES: u64 = 16 * 1024 * 1024;
const QC_TEXT_BYTES: u64 = 64 * 1024 * 1024;
const QC_LINES: usize = 500_000;

pub fn check_permit() -> Result<tokio::sync::OwnedSemaphorePermit> {
    static LIMIT: std::sync::OnceLock<std::sync::Arc<tokio::sync::Semaphore>> =
        std::sync::OnceLock::new();
    LIMIT
        .get_or_init(|| std::sync::Arc::new(tokio::sync::Semaphore::new(1)))
        .clone()
        .try_acquire_owned()
        .context("un contrôle RINEX est déjà en cours")
}

/// Le contrôle web est un diagnostic limité ; les archives plus grandes restent téléchargeables.
pub fn check_text(path: &Path) -> Result<String> {
    let mut text = read_check_text(path, QC_RAW_BYTES, QC_TEXT_BYTES)?;
    if !text.is_ascii() {
        bail!("contrôle RINEX : texte ASCII attendu");
    }
    if text.lines().take(QC_LINES + 1).count() > QC_LINES {
        bail!(
            "contrôle RINEX limité à 500000 lignes : téléchargez le fichier pour analyse externe"
        );
    }
    if text.starts_with("3.0")
        && text
            .lines()
            .next()
            .is_some_and(|l| l.contains("CRINEX VERS"))
    {
        text = gnss_engine::crinex::decompress_limited(&text, QC_TEXT_BYTES as usize)?;
    }
    Ok(text)
}

fn read_check_text(path: &Path, raw_limit: u64, text_limit: u64) -> Result<String> {
    use std::io::Read;
    let mut options = std::fs::OpenOptions::new();
    options.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let file = options.open(path)?;
    let metadata = file.metadata()?;
    if !metadata.is_file() || metadata.len() > raw_limit {
        bail!("contrôle RINEX : fichier ordinaire de {raw_limit} octets au plus attendu");
    }
    let mut text = String::new();
    if path.extension().is_some_and(|e| e == "gz") {
        let mut compressed = file.take(raw_limit + 1);
        flate2::read::MultiGzDecoder::new(&mut compressed)
            .take(text_limit + 1)
            .read_to_string(&mut text)?;
        if compressed.limit() == 0 {
            bail!("contrôle RINEX : fichier compressé trop long");
        }
    } else {
        file.take(raw_limit.min(text_limit) + 1)
            .read_to_string(&mut text)?;
        if text.len() as u64 > raw_limit {
            bail!("contrôle RINEX : fichier trop long");
        }
    }
    if text.len() as u64 > text_limit {
        bail!("contrôle RINEX : limite de décompression dépassée ; téléchargez le fichier pour analyse externe");
    }
    Ok(text)
}

/// Téléchargement borné à la taille constatée à l'ouverture, sans charger l'archive en RAM.
/// Le permis reste détenu jusqu'à fermeture du corps HTTP, y compris après déconnexion.
pub struct Download {
    pub size: u64,
    reader: tokio::io::Take<tokio::fs::File>,
    _permit: tokio::sync::OwnedSemaphorePermit,
}

impl tokio::io::AsyncRead for Download {
    fn poll_read(
        self: std::pin::Pin<&mut Self>,
        cx: &mut std::task::Context<'_>,
        buf: &mut tokio::io::ReadBuf<'_>,
    ) -> std::task::Poll<std::io::Result<()>> {
        std::pin::Pin::new(&mut self.get_mut().reader).poll_read(cx, buf)
    }
}

pub async fn open_download(path: &Path) -> Result<Download> {
    static LIMIT: std::sync::OnceLock<std::sync::Arc<tokio::sync::Semaphore>> =
        std::sync::OnceLock::new();
    let limit = LIMIT
        .get_or_init(|| std::sync::Arc::new(tokio::sync::Semaphore::new(4)))
        .clone();
    open_download_with_limit(path, limit).await
}

async fn open_download_with_limit(
    path: &Path,
    limit: std::sync::Arc<tokio::sync::Semaphore>,
) -> Result<Download> {
    use tokio::io::AsyncReadExt;
    let permit = limit
        .try_acquire_owned()
        .context("quatre téléchargements déjà en cours : réessayez après leur fin")?;
    let mut options = tokio::fs::OpenOptions::new();
    options.read(true);
    #[cfg(unix)]
    options.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    let file = options.open(path).await?;
    let metadata = file.metadata().await?;
    if !metadata.is_file() {
        bail!("fichier d'enregistrement non ordinaire");
    }
    let size = metadata.len();
    Ok(Download {
        size,
        reader: file.take(size),
        _permit: permit,
    })
}

/// Dossier absolu d'une sortie d'enregistrement.
fn record_dir(o: &Output, base: &Path) -> Option<(PathBuf, &'static str)> {
    let (dir, kind) = match o {
        Output::File { dir, .. } => (dir, "rtcm"),
        Output::Rinex { dir, .. } => (dir, "rinex"),
        _ => return None,
    };
    Some((
        if dir.is_absolute() {
            dir.clone()
        } else {
            base.join(dir)
        },
        kind,
    ))
}

fn is_day(s: &str) -> bool {
    s.len() == 8 && s.bytes().all(|b| b.is_ascii_digit())
}

fn is_name(s: &str) -> bool {
    !s.is_empty()
        && s.len() <= 120
        && !s.starts_with('.')
        && s.chars()
            .all(|c| c.is_ascii_alphanumeric() || matches!(c, '.' | '_' | '-'))
}

const LIST_ENTRIES: usize = 16_384;
const LIST_FILES: usize = 4_096;
const LIST_DAYS: usize = 366;
const LIST_OUTPUTS: usize = 64;

pub fn list_permit() -> Result<tokio::sync::OwnedSemaphorePermit> {
    static LIMIT: std::sync::OnceLock<std::sync::Arc<tokio::sync::Semaphore>> =
        std::sync::OnceLock::new();
    LIMIT
        .get_or_init(|| std::sync::Arc::new(tokio::sync::Semaphore::new(1)))
        .clone()
        .try_acquire_owned()
        .context("une liste d'archives est déjà en cours")
}

fn bounded_entries(
    path: &Path,
    remaining: &mut usize,
    partial: &mut bool,
) -> Vec<std::fs::DirEntry> {
    let mut entries = Vec::new();
    let rd = match std::fs::read_dir(path) {
        Ok(rd) => rd,
        Err(_) => {
            *partial = true;
            return entries;
        }
    };
    for entry in rd {
        if *remaining == 0 {
            *partial = true;
            break;
        }
        *remaining -= 1;
        match entry {
            Ok(entry) => entries.push(entry),
            Err(_) => *partial = true,
        }
    }
    entries
}

fn listing_root(path: &Path) -> Result<ResolvedRecord> {
    #[cfg(target_os = "linux")]
    {
        use std::os::fd::AsRawFd;
        let parent = anchored_directory(path)?;
        Ok(ResolvedRecord {
            path: PathBuf::from(format!("/proc/self/fd/{}", parent.as_raw_fd())),
            _parent: parent,
        })
    }
    #[cfg(not(target_os = "linux"))]
    {
        anyhow::ensure!(
            std::fs::symlink_metadata(path)?.is_dir(),
            "dossier non ordinaire"
        );
        Ok(ResolvedRecord {
            path: path.to_path_buf(),
        })
    }
}

fn listing_child(root: &ResolvedRecord, day: &str) -> Result<ResolvedRecord> {
    #[cfg(target_os = "linux")]
    {
        use std::os::fd::AsRawFd;
        let parent = directory_child(&root._parent, std::ffi::OsStr::new(day))?;
        Ok(ResolvedRecord {
            path: PathBuf::from(format!("/proc/self/fd/{}", parent.as_raw_fd())),
            _parent: parent,
        })
    }
    #[cfg(not(target_os = "linux"))]
    {
        listing_root(&root.join(day))
    }
}

/// Liste bornée : les tailles sont celles des seuls fichiers affichés si `partial` est vrai.
pub fn list(cfg: &Config, base: &Path) -> Value {
    list_bounded(cfg, base, LIST_ENTRIES, LIST_FILES, LIST_DAYS, LIST_OUTPUTS)
}

fn list_bounded(
    cfg: &Config,
    base: &Path,
    mut entries_left: usize,
    mut files_left: usize,
    mut days_left: usize,
    outputs_max: usize,
) -> Value {
    let mut outs = Vec::new();
    let mut partial = false;
    'pipelines: for p in &cfg.pipelines {
        for (k, o) in p.outputs.iter().enumerate() {
            let Some((dir, kind)) = record_dir(o, base) else {
                continue;
            };
            if outs.len() == outputs_max {
                partial = true;
                break 'pipelines;
            }
            let mut days = Vec::new();
            let mut total = 0u64;
            let root = listing_root(&dir);
            let unavailable = root.is_err();
            if let Ok(root) = root {
                let mut names: Vec<String> =
                    bounded_entries(&root, &mut entries_left, &mut partial)
                        .into_iter()
                        .filter(|e| e.file_type().is_ok_and(|t| t.is_dir()))
                        .map(|e| e.file_name().to_string_lossy().into_owned())
                        .filter(|n| is_day(n))
                        .collect();
                names.sort();
                names.reverse();
                for day in names {
                    if days_left == 0 {
                        partial = true;
                        break;
                    }
                    days_left -= 1;
                    let day_root = match listing_child(&root, &day) {
                        Ok(v) => v,
                        Err(_) => {
                            partial = true;
                            continue;
                        }
                    };
                    let mut files = Vec::new();
                    for entry in bounded_entries(&day_root, &mut entries_left, &mut partial) {
                        let name = entry.file_name().to_string_lossy().into_owned();
                        if !is_name(&name) || name.ends_with(".tmp") {
                            continue;
                        }
                        let metadata = match entry.metadata() {
                            Ok(m) => m,
                            Err(_) => {
                                partial = true;
                                continue;
                            }
                        };
                        if !metadata.is_file() {
                            continue;
                        }
                        if files_left == 0 {
                            partial = true;
                            break;
                        }
                        files_left -= 1;
                        files.push(json!({"name": name, "size": metadata.len(), "modified_utc": metadata.modified().ok().map(|t| horodate::Horodate::from(t).to_rfc3339_secs())}));
                    }
                    files.sort_by(|a, b| a["name"].as_str().cmp(&b["name"].as_str()));
                    let size = files
                        .iter()
                        .filter_map(|f| f["size"].as_u64())
                        .fold(0u64, u64::saturating_add);
                    total = total.saturating_add(size);
                    days.push(json!({"day": day, "files": files, "size": size}));
                }
            } else {
                partial = true;
            }
            outs.push(json!({"pipeline": p.id, "index": k, "kind": kind, "label": o.label(),
                "dir": dir.display().to_string(), "size": total, "days": days, "unavailable": unavailable,
                "keep_days": match o {Output::File {keep_days,..} | Output::Rinex {keep_days,..} => *keep_days, _=>0}}));
        }
    }
    json!({"recordings": outs, "partial": partial})
}

/// Sous Linux, garde le dossier parent ouvert jusqu'à la fin de l'opération.
/// Le chemin /proc ne doit jamais être conservé après la destruction de cet objet.
pub struct ResolvedRecord {
    path: PathBuf,
    #[cfg(target_os = "linux")]
    _parent: std::fs::File,
}

impl std::ops::Deref for ResolvedRecord {
    type Target = Path;
    fn deref(&self) -> &Path {
        &self.path
    }
}

/// Chemin vérifié d'un fichier (`AAAAMMJJ/nom`) ou d'un jour (`AAAAMMJJ`) d'une sortie.
pub fn resolve(
    cfg: &Config,
    base: &Path,
    pipeline: &str,
    index: usize,
    rel: &str,
) -> Result<ResolvedRecord> {
    let p = cfg
        .pipelines
        .iter()
        .find(|p| p.id == pipeline)
        .with_context(|| format!("chaîne {pipeline} inconnue"))?;
    let o = p
        .outputs
        .get(index)
        .with_context(|| format!("sortie {index} inconnue"))?;
    let (dir, _) = record_dir(o, base).context("cette sortie n'est pas un enregistrement")?;
    let mut parts = rel.split('/');
    let day = parts.next().unwrap_or("");
    let name = parts.next();
    if parts.next().is_some() || !is_day(day) || name.is_some_and(|n| !is_name(n)) {
        bail!("chemin invalide (AAAAMMJJ ou AAAAMMJJ/fichier)");
    }
    #[cfg(target_os = "linux")]
    {
        use std::os::fd::AsRawFd;
        let root = anchored_directory(&dir).context("dossier d'enregistrement non ordinaire")?;
        let parent = if name.is_some() {
            directory_child(&root, std::ffi::OsStr::new(day))?
        } else {
            root
        };
        let path = PathBuf::from(format!("/proc/self/fd/{}", parent.as_raw_fd()))
            .join(name.unwrap_or(day));
        let metadata = std::fs::symlink_metadata(&path)?;
        if !(if name.is_some() {
            metadata.is_file()
        } else {
            metadata.is_dir()
        }) {
            bail!("enregistrement non ordinaire");
        }
        Ok(ResolvedRecord {
            path,
            _parent: parent,
        })
    }
    #[cfg(not(target_os = "linux"))]
    {
        let day_path = dir.join(day);
        if !std::fs::symlink_metadata(&day_path)?.is_dir() {
            bail!("jour d'enregistrement non ordinaire");
        }
        let path = match name {
            Some(n) => {
                let file = day_path.join(n);
                if !std::fs::symlink_metadata(&file)?.is_file() {
                    bail!("fichier d'enregistrement non ordinaire");
                }
                file
            }
            None => day_path,
        };
        // Défense en profondeur : le chemin résolu reste sous le dossier de la sortie.
        let real = std::fs::canonicalize(&path).with_context(|| format!("{rel} introuvable"))?;
        let root = std::fs::canonicalize(&dir).context("dossier d'enregistrement introuvable")?;
        if real == root || !real.starts_with(&root) {
            bail!("chemin hors du dossier d'enregistrement");
        }
        Ok(ResolvedRecord { path: real })
    }
}

/// Supprime un fichier ou un jour entier ; rend les octets libérés.
pub fn delete(path: &Path) -> Result<u64> {
    let m = std::fs::symlink_metadata(path)?;
    if m.is_file() {
        std::fs::remove_file(path)?;
        return Ok(m.len());
    }
    if m.is_dir() {
        let size: u64 = std::fs::read_dir(path)?
            .flatten()
            .filter_map(|e| e.metadata().ok())
            .filter(|m| m.is_file())
            .map(|m| m.len())
            .sum();
        std::fs::remove_dir_all(path)?;
        return Ok(size);
    }
    bail!("ni fichier ni dossier")
}

fn delete_slots() -> std::sync::Arc<tokio::sync::Semaphore> {
    static LIMIT: std::sync::OnceLock<std::sync::Arc<tokio::sync::Semaphore>> =
        std::sync::OnceLock::new();
    LIMIT
        .get_or_init(|| std::sync::Arc::new(tokio::sync::Semaphore::new(1)))
        .clone()
}

/// Une suppression déjà autorisée continue si le navigateur part, sans libérer son créneau.
pub async fn delete_async(path: ResolvedRecord) -> Result<u64> {
    run_delete(move || delete(&path)).await
}

async fn run_delete(operation: impl FnOnce() -> Result<u64> + Send + 'static) -> Result<u64> {
    let permit = delete_slots()
        .try_acquire_owned()
        .context("une suppression d'archives est déjà en cours")?;
    tokio::task::spawn_blocking(move || {
        let _permit = permit;
        operation()
    })
    .await
    .context("traitement de suppression interrompu")?
}

#[cfg(test)]
mod tests {
    use super::*;

    #[tokio::test]
    async fn suppression_abandon_http_garde_le_permis_jusqua_la_fin() {
        let (started, ready) = tokio::sync::oneshot::channel();
        let (finish, wait) = std::sync::mpsc::channel();
        let request = tokio::spawn(run_delete(move || {
            started.send(()).unwrap();
            wait.recv_timeout(std::time::Duration::from_secs(3))
                .unwrap();
            Ok(7)
        }));
        ready.await.unwrap();
        request.abort();
        assert!(request.await.unwrap_err().is_cancelled());
        let error = run_delete(|| Ok(0)).await.unwrap_err();
        assert!(error.is::<tokio::sync::TryAcquireError>());
        finish.send(()).unwrap();
        let permit = tokio::time::timeout(
            std::time::Duration::from_secs(2),
            delete_slots().acquire_owned(),
        )
        .await
        .unwrap()
        .unwrap();
        drop(permit);
        assert_eq!(run_delete(|| Ok(11)).await.unwrap(), 11);
    }

    #[test]
    fn liste_budgets_partages_et_erreurs_visibles() {
        let root = tempfile::tempdir().unwrap();
        let cfg = Config::parse(
            r#"
[[pipeline]]
id = "test"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:1"
[[pipeline.output]]
kind = "file"
dir = "archive"
[[pipeline.output]]
kind = "file"
dir = "archive"
"#,
        )
        .unwrap();
        let day = root.path().join("archive/20261107");
        std::fs::create_dir_all(&day).unwrap();
        for name in ["a.rnx", "b.rnx", "c.rnx"] {
            std::fs::write(day.join(name), b"123").unwrap();
        }
        let whole = list_bounded(&cfg, root.path(), 100, 10, 10, 10);
        assert_eq!(whole["partial"], false);
        assert_eq!(whole["recordings"][0]["size"], 9);
        for (entries, files, days, outputs) in [
            (1, 10, 10, 10),
            (100, 4, 10, 10),
            (100, 10, 1, 10),
            (100, 10, 10, 1),
        ] {
            let bounded = list_bounded(&cfg, root.path(), entries, files, days, outputs);
            assert_eq!(bounded["partial"], true);
            let recs = bounded["recordings"].as_array().unwrap();
            assert!(recs.len() <= outputs);
            let shown_days: Vec<_> = recs
                .iter()
                .flat_map(|o| o["days"].as_array().unwrap())
                .collect();
            assert!(shown_days.len() <= days);
            let count: usize = shown_days
                .iter()
                .map(|d| d["files"].as_array().unwrap().len())
                .sum();
            assert!(count <= files);
        }
        let missing = tempfile::tempdir().unwrap();
        let unavailable = list(&cfg, missing.path());
        assert_eq!(unavailable["partial"], true);
        assert_eq!(unavailable["recordings"][0]["unavailable"], true);
        let permit = list_permit().unwrap();
        assert!(list_permit().is_err());
        drop(permit);
        assert!(list_permit().is_ok());
    }

    #[tokio::test]
    #[cfg(target_os = "linux")]
    async fn lecture_et_suppression_restent_dans_le_dossier_ouvert() {
        use tokio::io::AsyncReadExt;
        let root = tempfile::tempdir().unwrap();
        let cfg = Config::parse(
            r#"
[[pipeline]]
id = "test"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:1"
[[pipeline.output]]
kind = "file"
dir = "archive"
"#,
        )
        .unwrap();
        let archive = root.path().join("archive");
        let day = archive.join("20261107");
        std::fs::create_dir_all(&day).unwrap();
        std::fs::write(day.join("sample.rnx"), b"original").unwrap();
        let outside = root.path().join("outside");
        std::fs::create_dir_all(outside.join("20261107")).unwrap();
        std::fs::write(outside.join("20261107/sample.rnx"), b"outside").unwrap();
        let resolved = resolve(&cfg, root.path(), "test", 0, "20261107/sample.rnx").unwrap();
        let old = root.path().join("archive-original");
        std::fs::rename(&archive, &old).unwrap();
        std::os::unix::fs::symlink(&outside, &archive).unwrap();
        assert_eq!(check_text(&resolved).unwrap(), "original");
        let mut download = open_download(&resolved).await.unwrap();
        let mut bytes = Vec::new();
        download.read_to_end(&mut bytes).await.unwrap();
        assert_eq!(bytes, b"original");
        assert_eq!(delete(&resolved).unwrap(), 8);
        assert_eq!(
            std::fs::read(outside.join("20261107/sample.rnx")).unwrap(),
            b"outside"
        );
        assert!(resolve(&cfg, root.path(), "test", 0, "20261107/sample.rnx").is_err());
        std::fs::remove_file(&archive).unwrap();
        std::fs::rename(&old, &archive).unwrap();
        std::fs::write(day.join("sample.rnx"), b"day-original").unwrap();
        let resolved = resolve(&cfg, root.path(), "test", 0, "20261107/sample.rnx").unwrap();
        std::fs::rename(&day, archive.join("old-day")).unwrap();
        std::os::unix::fs::symlink(outside.join("20261107"), &day).unwrap();
        assert_eq!(check_text(&resolved).unwrap(), "day-original");
        assert_eq!(delete(&resolved).unwrap(), 12);
        assert_eq!(
            std::fs::read(outside.join("20261107/sample.rnx")).unwrap(),
            b"outside"
        );
        // Suppression d'un jour : parent ancré, liens internes jamais parcourus.
        std::fs::remove_file(&day).unwrap();
        std::fs::create_dir(&day).unwrap();
        std::os::unix::fs::symlink(&outside, day.join("linked-directory")).unwrap();
        let selected_day = resolve(&cfg, root.path(), "test", 0, "20261107").unwrap();
        std::fs::rename(&archive, &old).unwrap();
        std::os::unix::fs::symlink(&outside, &archive).unwrap();
        delete(&selected_day).unwrap();
        assert!(!old.join("20261107").exists());
        assert_eq!(
            std::fs::read(outside.join("20261107/sample.rnx")).unwrap(),
            b"outside"
        );
    }

    #[test]
    fn controle_borne_plain_gzip_crc_et_membres() {
        use std::io::Write;
        fn gzip(bytes: &[u8]) -> Vec<u8> {
            let mut encoder =
                flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::default());
            encoder.write_all(bytes).unwrap();
            encoder.finish().unwrap()
        }
        let root = tempfile::tempdir().unwrap();
        let plain = root.path().join("sample.rnx");
        std::fs::write(&plain, b"abcd").unwrap();
        assert_eq!(read_check_text(&plain, 4, 4).unwrap(), "abcd");
        assert!(read_check_text(&plain, 3, 4).is_err());
        assert!(read_check_text(&plain, 4, 3).is_err());
        let packed = root.path().join("sample.rnx.gz");
        let mut bytes = gzip(b"ab");
        bytes.extend(gzip(b"cd"));
        std::fs::write(&packed, &bytes).unwrap();
        assert_eq!(
            read_check_text(&packed, bytes.len() as u64, 4).unwrap(),
            "abcd"
        );
        assert!(read_check_text(&packed, bytes.len() as u64 - 1, 4).is_err());
        assert!(read_check_text(&packed, 4096, 3).is_err());
        bytes.pop();
        std::fs::write(&packed, &bytes).unwrap();
        assert!(read_check_text(&packed, 4096, 4096).is_err());
        let mut bytes = gzip(b"abcd");
        let crc = bytes.len() - 8;
        bytes[crc] ^= 1;
        std::fs::write(&packed, bytes).unwrap();
        assert!(read_check_text(&packed, 4096, 4096).is_err());
        std::fs::write(&packed, gzip(&vec![b'a'; 100_000])).unwrap();
        assert!(read_check_text(&packed, 4096, 1024).is_err());
    }

    #[test]
    fn controle_ascii_lignes_et_exclusion_concurrente() {
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("sample.rnx");
        std::fs::write(&path, "é").unwrap();
        assert!(check_text(&path).is_err());
        std::fs::write(&path, "x\n".repeat(QC_LINES + 1)).unwrap();
        assert!(check_text(&path).is_err());
        std::fs::write(&path, "x\n".repeat(QC_LINES)).unwrap();
        assert!(check_text(&path).is_ok());
        let permit = check_permit().unwrap();
        assert!(check_permit().is_err());
        drop(permit);
        assert!(check_permit().is_ok());
    }

    #[test]
    #[cfg(unix)]
    fn controle_refuse_lien_fifo_et_dossier() {
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("sample.rnx");
        std::os::unix::fs::symlink("missing", &path).unwrap();
        assert!(check_text(&path).is_err());
        std::fs::remove_file(&path).unwrap();
        assert!(std::process::Command::new("mkfifo")
            .arg(&path)
            .status()
            .unwrap()
            .success());
        assert!(check_text(&path).is_err());
        assert!(check_text(root.path()).is_err());
    }

    #[tokio::test]
    async fn telechargement_progressif_taille_figee_et_permis() {
        use tokio::io::AsyncReadExt;
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("archive.rtcm");
        std::fs::write(&path, b"original").unwrap();
        let limit = std::sync::Arc::new(tokio::sync::Semaphore::new(1));
        let mut download = open_download_with_limit(&path, limit.clone())
            .await
            .unwrap();
        assert_eq!(download.size, 8);
        assert!(open_download_with_limit(&path, limit.clone())
            .await
            .is_err());
        std::fs::write(&path, b"original-new-data").unwrap();
        let mut bytes = Vec::new();
        download.read_to_end(&mut bytes).await.unwrap();
        assert_eq!(bytes, b"original");
        drop(download);
        let download = open_download_with_limit(&path, limit.clone())
            .await
            .unwrap();
        drop(download); // Corps abandonné sans le lire : le créneau est rendu.
        assert_eq!(limit.available_permits(), 1);
        // Un gros fichier creux est ouvert sans allocation de sa taille.
        let file = std::fs::File::create(&path).unwrap();
        file.set_len(1024 * 1024 * 1024).unwrap();
        let mut download = open_download_with_limit(&path, limit).await.unwrap();
        assert_eq!(download.size, 1024 * 1024 * 1024);
        let mut prefix = [1u8; 64];
        download.read_exact(&mut prefix).await.unwrap();
        assert_eq!(prefix, [0u8; 64]);
    }

    #[tokio::test]
    #[cfg(unix)]
    async fn telechargement_refuse_lien_et_fifo_apres_resolution() {
        use std::os::unix::fs::symlink;
        let root = tempfile::tempdir().unwrap();
        let source = root.path().join("source");
        std::fs::write(&source, b"private fixture").unwrap();
        let path = root.path().join("archive");
        symlink(&source, &path).unwrap();
        assert!(open_download(&path).await.is_err());
        std::fs::remove_file(&path).unwrap();
        assert!(std::process::Command::new("mkfifo")
            .arg(&path)
            .status()
            .unwrap()
            .success());
        assert!(open_download(&path).await.is_err());
        assert!(open_download(root.path()).await.is_err());
    }

    #[test]
    fn liste_resolution_et_suppression() {
        let d = tempfile::tempdir().unwrap();
        let toml = r#"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:1"
[[pipeline.output]]
kind = "rinex"
dir = "rinex"
[[pipeline.output]]
kind = "file"
dir = "rtcm"
"#;
        let cfg = Config::parse(toml).unwrap();
        std::fs::create_dir_all(d.path().join("rinex/20261105")).unwrap();
        std::fs::create_dir_all(d.path().join("rinex/20261104")).unwrap();
        std::fs::write(
            d.path()
                .join("rinex/20261105/BASE00FRA_R_20263091400_01H_01S_MO.rnx.gz"),
            b"12345",
        )
        .unwrap();
        std::fs::write(d.path().join("rinex/20261105/x.tmp"), b"1").unwrap();
        std::fs::write(d.path().join("rinex/20261104/a.rnx"), b"123").unwrap();
        std::fs::write(d.path().join("secret.txt"), b"non").unwrap();
        let v = list(&cfg, d.path());
        let r = &v["recordings"][0];
        assert_eq!(r["kind"], "rinex");
        assert_eq!(r["size"], 8);
        assert_eq!(r["days"][0]["day"], "20261105");
        assert_eq!(r["days"][0]["files"].as_array().unwrap().len(), 1);
        assert_eq!(v["recordings"][1]["kind"], "rtcm");
        assert_eq!(v["recordings"][1]["size"], 0);
        let f = resolve(
            &cfg,
            d.path(),
            "base",
            0,
            "20261105/BASE00FRA_R_20263091400_01H_01S_MO.rnx.gz",
        )
        .unwrap();
        assert!(f.ends_with("BASE00FRA_R_20263091400_01H_01S_MO.rnx.gz"));
        for bad in [
            "../secret.txt",
            "20261105/../../secret.txt",
            "2026110/a",
            "20261105/a/b",
            "20261105/.x",
        ] {
            assert!(resolve(&cfg, d.path(), "base", 0, bad).is_err(), "{bad}");
        }
        assert!(resolve(&cfg, d.path(), "base", 5, "20261105").is_err());
        // Lien symbolique vers l'extérieur : refusé.
        #[cfg(unix)]
        {
            std::os::unix::fs::symlink(
                d.path().join("secret.txt"),
                d.path().join("rinex/20261105/lien.rnx"),
            )
            .unwrap();
            assert!(resolve(&cfg, d.path(), "base", 0, "20261105/lien.rnx").is_err());
            let outside = d.path().join("outside");
            std::fs::create_dir(&outside).unwrap();
            std::fs::write(outside.join("private.rnx"), b"not an archive").unwrap();
            std::os::unix::fs::symlink(&outside, d.path().join("rinex/20261103")).unwrap();
            std::os::unix::fs::symlink(d.path().join("rinex"), d.path().join("rinex/20261102"))
                .unwrap();
            for rel in ["20261103", "20261103/private.rnx", "20261102"] {
                assert!(resolve(&cfg, d.path(), "base", 0, rel).is_err(), "{rel}");
            }
            let socket_path = d.path().join("rinex/20261105/socket.rnx");
            let _socket = std::os::unix::net::UnixListener::bind(&socket_path).unwrap();
            assert!(resolve(&cfg, d.path(), "base", 0, "20261105/socket.rnx").is_err());
            let listing = list(&cfg, d.path());
            let days = listing["recordings"][0]["days"].as_array().unwrap();
            assert_eq!(days.len(), 2, "symlink days must not be enumerated");
            assert!(!listing.to_string().contains("private.rnx"));
        }
        let day = resolve(&cfg, d.path(), "base", 0, "20261104").unwrap();
        assert_eq!(delete(&day).unwrap(), 3);
        assert!(!d.path().join("rinex/20261104").exists());
    }
}

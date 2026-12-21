//! Copie à l'identique de station-core/src/config_file.rs (module privé ou fonctions pub(crate)),
//! essais retirés ; seuls les chemins `crate::` sont ajustés.
#![allow(dead_code)]
//! Bounded, no-follow configuration snapshots and private atomic replacement.
//! The lock serializes participating Station writers, not external editors.
use anyhow::{bail, Context, Result};
use std::fs::{File, OpenOptions};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};

const MAX_BYTES: u64 = 4 * 1024 * 1024;

fn read_regular(path: &Path) -> Result<(File, String)> {
    read_bounded(path, MAX_BYTES)
}

fn read_bounded(path: &Path, limit: u64) -> Result<(File, String)> {
    let mut options = OpenOptions::new();
    options.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let file = options.open(path)?;
    let metadata = file.metadata()?;
    if !metadata.is_file() || metadata.len() > limit {
        bail!("fichier ordinaire de {limit} octets au plus attendu");
    }
    let mut text = String::new();
    (&file).take(limit + 1).read_to_string(&mut text)?;
    if text.len() as u64 > limit {
        bail!("fichier trop long");
    }
    Ok((file, text))
}

fn same_file(a: &File, b: &File) -> Result<bool> {
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        let a = a.metadata()?;
        let b = b.metadata()?;
        Ok(a.dev() == b.dev() && a.ino() == b.ino())
    }
    #[cfg(not(unix))]
    {
        Ok(a.metadata()?.modified()? == b.metadata()?.modified()?)
    }
}

#[cfg(target_os = "linux")]
fn directory(path: &Path) -> Result<File> {
    Ok(crate::copie_archive_dir::open(path)?)
}

#[cfg(not(target_os = "linux"))]
fn directory(path: &Path) -> Result<File> {
    let mut options = OpenOptions::new();
    options.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let file = options.open(path)?;
    if !file.metadata()?.is_dir() {
        bail!("dossier de configuration attendu");
    }
    Ok(file)
}

fn new_private(path: &Path, contents: &[u8]) -> Result<()> {
    let mut options = OpenOptions::new();
    options.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.mode(0o600).custom_flags(libc::O_NOFOLLOW);
    }
    let mut file = options.open(path)?;
    file.write_all(contents)?;
    file.sync_all()?;
    Ok(())
}

/// Replace a secret through its opened directory; never chmod or follow a directory link.
pub(crate) fn replace_secret(path: &Path, contents: &[u8]) -> Result<()> {
    write_secret(path, contents, true)
}

/// Publication exclusive : un secret existant, même un lien, ne peut pas être remplacé.
pub(crate) fn create_secret(path: &Path, contents: &[u8]) -> Result<()> {
    write_secret(path, contents, false)
}

/// Lecture bornée sans suivre le fichier ; parcours de tous les ancêtres sous Linux.
pub(crate) fn read_secret(path: &Path, limit: u64) -> Result<String> {
    if limit > MAX_BYTES {
        bail!("limite de lecture trop grande");
    }
    let parent = path.parent().context("secret sans dossier")?;
    let name = path.file_name().context("secret sans nom")?;
    let dir = directory(parent)?;
    #[cfg(target_os = "linux")]
    let anchor = {
        use std::os::fd::AsRawFd;
        PathBuf::from(format!("/proc/self/fd/{}", dir.as_raw_fd()))
    };
    #[cfg(not(target_os = "linux"))]
    let anchor = parent.to_path_buf();
    let (_, text) = read_bounded(&anchor.join(name), limit)?;
    if !same_file(&dir, &directory(parent)?)? {
        bail!("dossier de secret remplacé");
    }
    Ok(text)
}

/// Read an operator-supplied configuration without a writer lock or any mutation.
/// Same 4 MiB ceiling as configuration snapshots; reject special files and links.
pub fn read_external(path: &Path) -> Result<String> {
    read_secret(&std::path::absolute(path)?, MAX_BYTES)
}

/// Retrait dans le dossier ouvert, sans suivre un lien ni lire un fichier spécial.
pub fn remove_secret(path: &Path) -> Result<bool> {
    let parent = path.parent().context("secret sans dossier")?;
    let name = path.file_name().context("secret sans nom")?;
    let dir = match directory(parent) {
        Ok(dir) => dir,
        Err(e)
            if e.downcast_ref::<std::io::Error>()
                .is_some_and(|e| e.kind() == std::io::ErrorKind::NotFound) =>
        {
            return Ok(false)
        }
        Err(e) => return Err(e),
    };
    #[cfg(target_os = "linux")]
    let anchor = {
        use std::os::fd::AsRawFd;
        PathBuf::from(format!("/proc/self/fd/{}", dir.as_raw_fd()))
    };
    #[cfg(not(target_os = "linux"))]
    let anchor = parent.to_path_buf();
    let file = anchor.join(name);
    let metadata = match std::fs::symlink_metadata(&file) {
        Ok(metadata) => metadata,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(false),
        Err(e) => return Err(e.into()),
    };
    if !metadata.is_file() || !same_file(&dir, &directory(parent)?)? {
        bail!("retrait du secret refusé : lien, fichier spécial ou dossier remplacé");
    }
    std::fs::remove_file(file)?;
    dir.sync_all()?;
    Ok(true)
}

#[cfg(target_os = "linux")]
fn secret_directory(parent: &Path) -> Result<File> {
    use std::os::unix::fs::DirBuilderExt;
    let grand = parent
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or(Path::new("."));
    let name = parent.file_name().context("dossier de secret sans nom")?;
    let ancestor = directory(grand)?;
    let target = crate::copie_archive_dir::anchor(&ancestor).join(name);
    match std::fs::DirBuilder::new().mode(0o700).create(&target) {
        Ok(()) => ancestor.sync_all()?,
        Err(error) if error.kind() == std::io::ErrorKind::AlreadyExists => (),
        Err(error) => return Err(error.into()),
    }
    Ok(crate::copie_archive_dir::child(&ancestor, name)?)
}

#[cfg(not(target_os = "linux"))]
fn secret_directory(parent: &Path) -> Result<File> {
    let mut builder = std::fs::DirBuilder::new();
    #[cfg(unix)]
    {
        use std::os::unix::fs::DirBuilderExt;
        builder.mode(0o700);
    }
    match builder.create(parent) {
        Ok(()) => {
            if let Some(p) = parent.parent() {
                File::open(p)?.sync_all()?;
            }
        }
        Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
        Err(e) => return Err(e.into()),
    }
    let dir = directory(parent)?;
    Ok(dir)
}

fn write_secret(path: &Path, contents: &[u8], replace: bool) -> Result<()> {
    let parent = path.parent().context("secret sans dossier")?;
    let name = path.file_name().context("secret sans nom")?;
    if contents.len() as u64 > MAX_BYTES {
        bail!("secret trop long");
    }
    let dir = secret_directory(parent)?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::{MetadataExt, PermissionsExt};
        if dir.metadata()?.uid() != unsafe { libc::geteuid() } {
            bail!("dossier de secret d'un autre propriétaire");
        }
        dir.set_permissions(std::fs::Permissions::from_mode(0o700))?;
    }
    #[cfg(target_os = "linux")]
    let anchor = {
        use std::os::fd::AsRawFd;
        PathBuf::from(format!("/proc/self/fd/{}", dir.as_raw_fd()))
    };
    #[cfg(not(target_os = "linux"))]
    let anchor = parent.to_path_buf();
    let temporary = anchor.join(format!(".secret-{}.tmp", uuid::Uuid::new_v4()));
    let result = (|| -> Result<()> {
        new_private(&temporary, contents)?;
        if !same_file(&dir, &directory(parent)?)? {
            bail!("dossier de secret remplacé");
        }
        if replace {
            std::fs::rename(&temporary, anchor.join(name))?;
        } else {
            // Le lien dur publie le fichier complet sans jamais écraser une entrée existante.
            std::fs::hard_link(&temporary, anchor.join(name))?;
            std::fs::remove_file(&temporary)?;
        }
        dir.sync_all()?;
        Ok(())
    })();
    if result.is_err() {
        let _ = std::fs::remove_file(&temporary);
    }
    result
}

pub struct Snapshot {
    _lock: File,
    source: File,
    dir: File,
    parent: PathBuf,
    anchor: PathBuf,
    name: String,
    pub text: String,
}

impl Snapshot {
    pub fn open(path: &Path) -> Result<Self> {
        Self::open_bounded(path, MAX_BYTES)
    }

    pub(crate) fn open_bounded(path: &Path, limit: u64) -> Result<Self> {
        if limit > MAX_BYTES {
            bail!("limite de lecture trop grande");
        }
        let parent = path
            .parent()
            .filter(|p| !p.as_os_str().is_empty())
            .unwrap_or(Path::new("."))
            .to_path_buf();
        let name = path
            .file_name()
            .and_then(|s| s.to_str())
            .context("nom de configuration invalide")?
            .to_string();
        let dir = directory(&parent)?;
        #[cfg(target_os = "linux")]
        let anchor = {
            use std::os::fd::AsRawFd;
            PathBuf::from(format!("/proc/self/fd/{}", dir.as_raw_fd()))
        };
        #[cfg(not(target_os = "linux"))]
        let anchor = parent.clone();
        let mut options = OpenOptions::new();
        options.read(true).write(true).create(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            options
                .mode(0o600)
                .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
        }
        let lock = options.open(anchor.join(format!(".{name}.write.lock")))?;
        if !lock.metadata()?.is_file() {
            bail!("verrou de configuration invalide");
        }
        #[cfg(unix)]
        {
            use std::os::unix::fs::MetadataExt;
            let m = lock.metadata()?;
            if m.nlink() != 1 || m.mode() & 0o077 != 0 || m.uid() != unsafe { libc::geteuid() } {
                bail!("verrou de configuration non privé");
            }
        }
        lock.try_lock()
            .context("configuration déjà en cours de modification")?;
        let (source, text) = read_bounded(&anchor.join(&name), limit)?;
        Ok(Self {
            _lock: lock,
            source,
            dir,
            parent,
            anchor,
            name,
            text,
        })
    }

    /// Additional admission for private trust journals; ordinary configuration remains compatible.
    pub(crate) fn require_private(&self) -> Result<()> {
        #[cfg(unix)]
        {
            use std::os::unix::fs::MetadataExt;
            let metadata = self.source.metadata()?;
            if metadata.nlink() != 1
                || metadata.mode() & 0o077 != 0
                || metadata.uid() != unsafe { libc::geteuid() }
            {
                bail!("journal de confiance non privé");
            }
        }
        Ok(())
    }

    pub fn read_copy(&self, name: &str) -> Result<String> {
        if !station_core::settings::copy_name_ok(&self.name, name) {
            bail!("nom de copie invalide");
        }
        Ok(read_regular(&self.anchor.join(name))?.1)
    }

    pub fn commit(&self, new: &str, kind: &str) -> Result<PathBuf> {
        if !matches!(kind, "reglage" | "conseil" | "correction") || new.len() as u64 > MAX_BYTES {
            bail!("écriture de configuration invalide");
        }
        let current_dir = directory(&self.parent)?;
        let (current, text) = read_regular(&self.anchor.join(&self.name))?;
        if !same_file(&self.dir, &current_dir)?
            || !same_file(&self.source, &current)?
            || text != self.text
        {
            bail!("configuration changée pendant la préparation : écriture refusée");
        }
        let id = uuid::Uuid::new_v4();
        let stamp = horodate::Horodate::now().format("%Y%m%dT%H%M%SZ");
        let backup_name = format!("{}.avant-{kind}-{stamp}-{id}", self.name);
        new_private(&self.anchor.join(&backup_name), self.text.as_bytes())?;
        self.dir.sync_all()?;
        let temporary = self.anchor.join(format!(".{}.{id}.tmp", self.name));
        let result = (|| -> Result<()> {
            new_private(&temporary, new.as_bytes())?;
            std::fs::rename(&temporary, self.anchor.join(&self.name))?;
            self.dir.sync_all()?;
            Ok(())
        })();
        if result.is_err() {
            let _ = std::fs::remove_file(&temporary);
        }
        result?;
        Ok(self.parent.join(backup_name))
    }
}


//! Copie à l'identique de station-core/src/archive_dir.rs (module privé ou fonctions pub(crate)),
//! essais retirés ; seuls les chemins `crate::` sont ajustés.
#![allow(dead_code)]
//! Dossiers d'archives ouverts sans suivre leurs ancêtres sous Linux.
//! Partagé par les lectures web et l'enregistrement, sans lien avec un service distant.

use std::fs::File;
use std::path::Path;

#[cfg(target_os = "linux")]
pub(crate) fn anchor(file: &File) -> std::path::PathBuf {
    use std::os::fd::AsRawFd;
    std::path::PathBuf::from(format!("/proc/self/fd/{}", file.as_raw_fd()))
}

#[cfg(target_os = "linux")]
pub(crate) fn child(parent: &File, name: &std::ffi::OsStr) -> std::io::Result<File> {
    use std::os::unix::fs::OpenOptionsExt;
    std::fs::OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(anchor(parent).join(name))
}

#[cfg(target_os = "linux")]
fn walk(path: &Path, create: bool) -> std::io::Result<File> {
    use std::path::Component;
    let absolute = std::path::absolute(path)?;
    let mut directory = File::open("/")?;
    for part in absolute.components() {
        match part {
            Component::RootDir | Component::CurDir => (),
            Component::Normal(name) => {
                directory = match child(&directory, name) {
                    Ok(next) => next,
                    Err(e) if create && e.kind() == std::io::ErrorKind::NotFound => {
                        match std::fs::create_dir(anchor(&directory).join(name)) {
                            Ok(()) => (),
                            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => (),
                            Err(e) => return Err(e),
                        }
                        child(&directory, name)?
                    }
                    Err(e) => return Err(e),
                };
            }
            _ => {
                return Err(std::io::Error::new(
                    std::io::ErrorKind::InvalidInput,
                    "dossier d'archive non normalisé",
                ))
            }
        }
    }
    Ok(directory)
}

#[cfg(target_os = "linux")]
pub(crate) fn open(path: &Path) -> std::io::Result<File> {
    walk(path, false)
}

/// Création de dossiers manquants en conservant chaque ancêtre ouvert.
#[cfg(target_os = "linux")]
pub(crate) fn create(path: &Path) -> std::io::Result<File> {
    walk(path, true)
}

/// Ajout sans suivre le nom final ; pas d'écriture avant validation du fichier ouvert.
pub(crate) fn append(path: &Path) -> std::io::Result<File> {
    open_file(path, true, false)
}

pub(crate) fn append_read(path: &Path) -> std::io::Result<File> {
    open_file(path, true, true)
}

pub(crate) fn read(path: &Path) -> std::io::Result<File> {
    open_file(path, false, true)
}

fn open_file(path: &Path, append: bool, readable: bool) -> std::io::Result<File> {
    let parent = path.parent().ok_or_else(|| {
        std::io::Error::new(std::io::ErrorKind::InvalidInput, "archive sans dossier")
    })?;
    let name = path
        .file_name()
        .ok_or_else(|| std::io::Error::new(std::io::ErrorKind::InvalidInput, "archive sans nom"))?;
    #[cfg(target_os = "linux")]
    let directory = walk(parent, append)?;
    #[cfg(target_os = "linux")]
    let target = anchor(&directory).join(name);
    #[cfg(not(target_os = "linux"))]
    let target = {
        if append {
            std::fs::create_dir_all(parent)?;
        }
        parent.join(name)
    };
    open_leaf(&target, append, readable)
}

#[cfg(target_os = "linux")]
pub(crate) fn read_child(parent: &File, name: &std::ffi::OsStr) -> std::io::Result<File> {
    open_leaf(&anchor(parent).join(name), false, true)
}

fn open_leaf(target: &Path, append: bool, readable: bool) -> std::io::Result<File> {
    let mut options = std::fs::OpenOptions::new();
    options.append(append).create(append).read(readable);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let file = options.open(target)?;
    let metadata = file.metadata()?;
    if !metadata.is_file() {
        return Err(std::io::Error::new(
            std::io::ErrorKind::InvalidInput,
            "archive non ordinaire",
        ));
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        if metadata.nlink() != 1 {
            return Err(std::io::Error::new(
                std::io::ErrorKind::InvalidInput,
                "archive avec plusieurs liens",
            ));
        }
    }
    Ok(file)
}

/// Publication d'un fichier complet dans le dossier retenu, sans temporaire partagé.
pub(crate) fn publish<F>(path: &Path, write: F) -> anyhow::Result<u64>
where
    F: FnOnce(&mut File) -> anyhow::Result<()>,
{
    let parent = path
        .parent()
        .ok_or_else(|| std::io::Error::other("archive sans dossier"))?;
    let name = path
        .file_name()
        .ok_or_else(|| std::io::Error::other("archive sans nom"))?;
    #[cfg(target_os = "linux")]
    let directory = walk(parent, true)?;
    #[cfg(target_os = "linux")]
    let base = anchor(&directory);
    #[cfg(not(target_os = "linux"))]
    let base = {
        std::fs::create_dir_all(parent)?;
        parent.to_path_buf()
    };
    struct Temporary(std::path::PathBuf);
    impl Drop for Temporary {
        fn drop(&mut self) {
            let _ = std::fs::remove_file(&self.0);
        }
    }
    let temporary_path = base.join(format!(".station-{}.tmp", uuid::Uuid::new_v4()));
    let mut file = std::fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&temporary_path)?;
    let temporary = Temporary(temporary_path);
    write(&mut file)?;
    file.sync_all()?;
    let size = file.metadata()?.len();
    drop(file);
    std::fs::rename(&temporary.0, base.join(name))?;
    #[cfg(target_os = "linux")]
    directory.sync_all()?;
    Ok(size)
}

/// Les archives produites sont plates : un sous-dossier inattendu interdit la purge.
#[cfg(target_os = "linux")]
pub(crate) fn remove_flat_day(
    parent: &File,
    name: &std::ffi::OsStr,
    max_files: usize,
) -> std::io::Result<()> {
    let day = child(parent, name)?;
    let base = anchor(&day);
    let mut names = Vec::new();
    for entry in std::fs::read_dir(&base)? {
        let entry = entry?;
        if names.len() == max_files {
            return Err(std::io::Error::other(
                "jour trop volumineux pour la purge bornee",
            ));
        }
        if !entry.file_type()?.is_file() {
            return Err(std::io::Error::other(
                "entree inattendue dans un jour d'archives",
            ));
        }
        names.push(entry.file_name());
    }
    for entry in names {
        std::fs::remove_file(base.join(entry))?;
    }
    std::fs::remove_dir(anchor(parent).join(name))
}


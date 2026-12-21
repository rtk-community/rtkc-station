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

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    #[test]
    #[cfg(target_os = "linux")]
    #[ignore = "processus enfant du test publication_crash_preserves_previous ; pas un essai autonome"]
    fn publication_crash_child() {
        let root = std::path::PathBuf::from(
            std::env::var_os("STATION_PUBLICATION_CRASH_ROOT").expect("dossier de test explicite"),
        );
        publish(&root.join("archive.rnx"), |file| {
            file.write_all(b"incomplete replacement")?;
            file.sync_all()?;
            std::fs::write(root.join("ready"), b"temporary synced")?;
            std::thread::sleep(std::time::Duration::from_secs(30));
            anyhow::bail!("le parent devait interrompre ce processus")
        })
        .unwrap();
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn publication_crash_preserves_previous() {
        use std::process::{Command, Stdio};
        use std::time::{Duration, Instant};
        struct ChildGuard(std::process::Child);
        impl Drop for ChildGuard {
            fn drop(&mut self) {
                let _ = self.0.kill();
                let _ = self.0.wait();
            }
        }
        let root = tempfile::tempdir().unwrap();
        let target = root.path().join("archive.rnx");
        std::fs::write(&target, b"previous complete").unwrap();
        let mut child = ChildGuard(
            Command::new(std::env::current_exe().unwrap())
                .args([
                    "--exact",
                    "archive_dir::tests::publication_crash_child",
                    "--ignored",
                    "--nocapture",
                ])
                .env("STATION_PUBLICATION_CRASH_ROOT", root.path())
                .stdout(Stdio::null())
                .stderr(Stdio::null())
                .spawn()
                .unwrap(),
        );
        let deadline = Instant::now() + Duration::from_secs(10);
        while !root.path().join("ready").exists() {
            assert!(Instant::now() < deadline, "enfant sans rendez-vous");
            assert!(
                child.0.try_wait().unwrap().is_none(),
                "enfant terminé prématurément"
            );
            std::thread::sleep(Duration::from_millis(5));
        }
        child.0.kill().unwrap();
        let status = child.0.wait().unwrap();
        use std::os::unix::process::ExitStatusExt;
        assert_eq!(status.signal(), Some(libc::SIGKILL));
        assert_eq!(std::fs::read(&target).unwrap(), b"previous complete");
        let orphans: Vec<_> = std::fs::read_dir(root.path())
            .unwrap()
            .map(|e| e.unwrap().path())
            .filter(|p| {
                p.file_name()
                    .unwrap()
                    .to_string_lossy()
                    .starts_with(".station-")
            })
            .collect();
        assert_eq!(orphans.len(), 1);
        assert_eq!(
            publish(&target, |file| {
                file.write_all(b"next complete")?;
                Ok(())
            })
            .unwrap(),
            13
        );
        assert_eq!(std::fs::read(&target).unwrap(), b"next complete");
        assert_eq!(
            std::fs::read(&orphans[0]).unwrap(),
            b"incomplete replacement"
        );
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn purge_plate_precontrole_budget_et_sous_dossiers() {
        let root = tempfile::tempdir().unwrap();
        let day = root.path().join("20200101");
        std::fs::create_dir(&day).unwrap();
        std::fs::write(day.join("a"), b"a").unwrap();
        std::fs::write(day.join("b"), b"b").unwrap();
        let parent = open(root.path()).unwrap();
        let name = std::ffi::OsStr::new("20200101");
        assert!(remove_flat_day(&parent, name, 1).is_err());
        assert!(day.join("a").exists() && day.join("b").exists());
        std::fs::create_dir(day.join("unexpected")).unwrap();
        assert!(remove_flat_day(&parent, name, 4).is_err());
        assert!(day.join("a").exists() && day.join("b").exists());
        std::fs::remove_dir(day.join("unexpected")).unwrap();
        std::os::unix::fs::symlink(root.path(), day.join("link")).unwrap();
        assert!(remove_flat_day(&parent, name, 4).is_err());
        assert!(day.join("a").exists());
        std::fs::remove_file(day.join("link")).unwrap();
        remove_flat_day(&parent, name, 2).unwrap();
        assert!(!day.exists());
    }

    #[test]
    fn publication_echec_preserve_original_et_nettoie() {
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("result");
        std::fs::write(&path, b"original").unwrap();
        assert!(publish(&path, |file| {
            file.write_all(b"partial")?;
            anyhow::bail!("interruption simulee")
        })
        .is_err());
        assert_eq!(std::fs::read(&path).unwrap(), b"original");
        assert_eq!(std::fs::read_dir(root.path()).unwrap().count(), 1);
        assert_eq!(
            publish(&path, |file| {
                file.write_all(b"complete")?;
                Ok(())
            })
            .unwrap(),
            8
        );
        assert_eq!(std::fs::read(&path).unwrap(), b"complete");
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn publication_reste_dans_dossier_ouvert() {
        let root = tempfile::tempdir().unwrap();
        let dir = root.path().join("day");
        let moved = root.path().join("old");
        let outside = root.path().join("outside");
        std::fs::create_dir(&outside).unwrap();
        publish(&dir.join("result"), |file| {
            std::fs::rename(&dir, &moved)?;
            std::os::unix::fs::symlink(&outside, &dir)?;
            file.write_all(b"local")?;
            Ok(())
        })
        .unwrap();
        assert_eq!(std::fs::read(moved.join("result")).unwrap(), b"local");
        assert!(!outside.join("result").exists());
        assert!(publish(&dir.join("other"), |_| Ok(())).is_err());
    }

    #[test]
    fn creation_et_ajout_conservent_les_octets() {
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("new/day/file");
        append(&path).unwrap().write_all(b"first").unwrap();
        append(&path).unwrap().write_all(b"second").unwrap();
        assert_eq!(std::fs::read(path).unwrap(), b"firstsecond");
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn ajout_refuse_liens_fifo_et_ancetres_lies() {
        let root = tempfile::tempdir().unwrap();
        let witness = root.path().join("witness");
        std::fs::write(&witness, b"unchanged").unwrap();
        let path = root.path().join("archive");
        std::os::unix::fs::symlink(&witness, &path).unwrap();
        assert!(append(&path).is_err());
        assert!(read(&path).is_err());
        std::fs::remove_file(&path).unwrap();
        std::fs::hard_link(&witness, &path).unwrap();
        assert!(append(&path).is_err());
        assert!(read(&path).is_err());
        std::fs::remove_file(&path).unwrap();
        assert!(std::process::Command::new("mkfifo")
            .arg(&path)
            .status()
            .unwrap()
            .success());
        assert!(append(&path).is_err());
        std::fs::remove_file(&path).unwrap();
        std::os::unix::fs::symlink(root.path(), &path).unwrap();
        assert!(append(&path.join("new/file")).is_err());
        assert!(read(&path.join("witness")).is_err());
        assert!(!root.path().join("new").exists());
        assert_eq!(std::fs::read(&witness).unwrap(), b"unchanged");
    }
}

//! Opt-in process-lifetime writer leases; compatible with Python DatasetLease.
//! No provisioning or production changes. All writers must share the same directory.
use std::path::Path;

pub struct ProducerLeases {
    #[cfg(target_os = "linux")]
    _files: Vec<std::fs::File>,
}

impl ProducerLeases {
    pub fn from_environment() -> anyhow::Result<Option<Self>> {
        match (
            std::env::var_os("RTKC_STORAGE_LOCK_DIR"),
            std::env::var_os("RTKC_STORAGE_DATASETS"),
        ) {
            (None, None) => Ok(None),
            (Some(directory), Some(ids)) => {
                let ids = ids
                    .to_str()
                    .ok_or_else(|| anyhow::anyhow!("invalid dataset list"))?;
                Self::acquire(Path::new(&directory), ids).map(Some)
            }
            _ => anyhow::bail!("both storage lease settings are required"),
        }
    }

    pub fn acquire(directory: &Path, list: &str) -> anyhow::Result<Self> {
        let ids: Vec<_> = list.split(',').collect();
        anyhow::ensure!(
            ids.len() <= 128 && list.len() <= 8192,
            "lease budget exceeded"
        );
        let mut sorted = std::collections::BTreeSet::new();
        for id in ids {
            anyhow::ensure!(
                !id.is_empty()
                    && id.len() <= 64
                    && id != "maintenance-gate"
                    && id
                        .bytes()
                        .all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'-')
                    && sorted.insert(id),
                "invalid or duplicate dataset ID"
            );
        }
        #[cfg(target_os = "linux")]
        {
            let parent = private_directory(directory)?;
            // Gate is held only while entering. Maintenance takes EX on this gate,
            // stops registered writers, then takes EX on their dataset locks.
            let _gate = shared_lock(&parent, "maintenance-gate", false)?;
            let mut files = Vec::new();
            for id in sorted {
                files.push(shared_lock(&parent, id, true)?);
            }
            Ok(Self { _files: files })
        }
        #[cfg(not(target_os = "linux"))]
        {
            let _ = directory;
            anyhow::bail!("configured storage leases require Linux")
        }
    }
}

#[cfg(target_os = "linux")]
fn private_directory(path: &Path) -> anyhow::Result<std::fs::File> {
    use std::os::fd::{AsRawFd, FromRawFd};
    use std::os::unix::{ffi::OsStrExt, fs::MetadataExt};
    use std::path::Component;
    anyhow::ensure!(path.is_absolute(), "absolute lease directory required");
    let mut parent = std::fs::File::open("/")?;
    for part in path.components().skip(1) {
        let Component::Normal(name) = part else {
            anyhow::bail!("ordinary directory required")
        };
        let name = std::ffi::CString::new(name.as_bytes())?;
        // SAFETY: valid descriptor and NUL-terminated path; no links followed.
        let fd = unsafe {
            libc::openat(
                parent.as_raw_fd(),
                name.as_ptr(),
                libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
            )
        };
        anyhow::ensure!(fd >= 0, "lease directory unavailable");
        // SAFETY: fd is a newly owned descriptor.
        parent = unsafe { std::fs::File::from_raw_fd(fd) };
    }
    let meta = parent.metadata()?;
    // SAFETY: geteuid takes no pointer arguments.
    let uid = unsafe { libc::geteuid() };
    anyhow::ensure!(
        meta.uid() == uid && meta.mode() & 0o777 == 0o700,
        "private owned lease directory required"
    );
    Ok(parent)
}

#[cfg(target_os = "linux")]
fn shared_lock(parent: &std::fs::File, id: &str, inherit: bool) -> anyhow::Result<std::fs::File> {
    use std::os::fd::{AsRawFd, FromRawFd};
    use std::os::unix::fs::MetadataExt;
    let name = std::ffi::CString::new(format!("{id}.lock"))?;
    // SAFETY: valid directory/name, no create, no symlink, bounded ordinary-file check below.
    let fd = unsafe {
        libc::openat(
            parent.as_raw_fd(),
            name.as_ptr(),
            libc::O_RDWR | libc::O_NOFOLLOW | libc::O_NONBLOCK | libc::O_CLOEXEC,
        )
    };
    anyhow::ensure!(fd >= 0, "preprovisioned dataset lease unavailable");
    // SAFETY: newly owned descriptor transferred exactly once.
    let file = unsafe { std::fs::File::from_raw_fd(fd) };
    let meta = file.metadata()?;
    // SAFETY: geteuid takes no pointer arguments.
    let uid = unsafe { libc::geteuid() };
    anyhow::ensure!(
        meta.is_file() && meta.uid() == uid && meta.mode() & 0o777 == 0o600 && meta.nlink() == 1,
        "private ordinary lease required"
    );
    // SAFETY: live descriptor, advisory lock operation without pointer arguments.
    anyhow::ensure!(
        unsafe { libc::flock(fd, libc::LOCK_SH | libc::LOCK_NB) } == 0,
        "storage maintenance in progress"
    );
    let after =
        std::fs::symlink_metadata(format!("/proc/self/fd/{}/{id}.lock", parent.as_raw_fd()))?;
    anyhow::ensure!(
        (meta.dev(), meta.ino()) == (after.dev(), after.ino()),
        "lease replaced"
    );
    if inherit {
        // Children which may finish recordings/conversions after parent exit keep
        // the data lease. The admission gate is never inherited.
        // SAFETY: valid descriptor; clear FD_CLOEXEC only on this lock file.
        anyhow::ensure!(
            unsafe { libc::fcntl(fd, libc::F_SETFD, 0) } == 0,
            "child lease inheritance unavailable"
        );
    }
    Ok(file)
}

#[cfg(all(test, target_os = "linux"))]
mod tests {
    use super::*;
    use std::os::fd::AsRawFd;
    use std::os::unix::fs::PermissionsExt;
    fn fixture() -> tempfile::TempDir {
        let dir = tempfile::tempdir().unwrap();
        std::fs::set_permissions(dir.path(), std::fs::Permissions::from_mode(0o700)).unwrap();
        for id in ["maintenance-gate", "archives", "database"] {
            let path = dir.path().join(format!("{id}.lock"));
            std::fs::write(&path, b"").unwrap();
            std::fs::set_permissions(path, std::fs::Permissions::from_mode(0o600)).unwrap();
        }
        dir
    }
    #[test]
    fn writers_share_and_exclusive_requires_exit() {
        let dir = fixture();
        let first = ProducerLeases::acquire(dir.path(), "database,archives").unwrap();
        let second = ProducerLeases::acquire(dir.path(), "archives").unwrap();
        let file = std::fs::File::open(dir.path().join("archives.lock")).unwrap();
        // SAFETY: valid test file descriptor.
        assert_ne!(
            unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) },
            0
        );
        drop(first);
        drop(second);
        // SAFETY: valid test file descriptor.
        assert_eq!(
            unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) },
            0
        );
    }
    #[test]
    fn child_keeps_lease_after_parent_guard_is_dropped() {
        let dir = fixture();
        let lease = ProducerLeases::acquire(dir.path(), "archives").unwrap();
        let mut child = std::process::Command::new("/bin/sleep")
            .arg("10")
            .spawn()
            .unwrap();
        drop(lease);
        let file = std::fs::File::open(dir.path().join("archives.lock")).unwrap();
        // SAFETY: valid test descriptor, nonblocking advisory lock.
        let busy = unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0;
        child.kill().unwrap();
        child.wait().unwrap();
        assert!(busy);
        // SAFETY: valid test descriptor.
        assert_eq!(
            unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) },
            0
        );
    }

    #[test]
    fn maintenance_gate_refuses_new_producer() {
        let dir = fixture();
        let gate = std::fs::File::open(dir.path().join("maintenance-gate.lock")).unwrap();
        // SAFETY: valid test file descriptor.
        assert_eq!(
            unsafe { libc::flock(gate.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) },
            0
        );
        assert!(ProducerLeases::acquire(dir.path(), "archives").is_err());
    }
    #[test]
    fn invalid_missing_and_linked_leases_refused() {
        let dir = fixture();
        for ids in [
            "",
            "../archives",
            "archives,archives",
            "maintenance-gate",
            "missing",
        ] {
            assert!(ProducerLeases::acquire(dir.path(), ids).is_err());
        }
        std::fs::remove_file(dir.path().join("archives.lock")).unwrap();
        std::os::unix::fs::symlink("database.lock", dir.path().join("archives.lock")).unwrap();
        assert!(ProducerLeases::acquire(dir.path(), "archives").is_err());
    }
}

//! Same-user Unix control client. No TCP endpoint, shell, retries or caller evidence.
#[cfg(unix)]
pub(crate) async fn request_at(
    environment: &str,
    body: serde_json::Value,
) -> anyhow::Result<serde_json::Value> {
    use std::ffi::CString;
    use std::fs::File;
    use std::os::fd::{AsRawFd, FromRawFd};
    use std::os::unix::ffi::OsStrExt;
    use std::os::unix::fs::{FileTypeExt, MetadataExt};
    use std::path::{Component, PathBuf};
    use tokio::io::{AsyncReadExt, AsyncWriteExt};
    let path = PathBuf::from(
        std::env::var_os(environment)
            .ok_or_else(|| anyhow::anyhow!("local control not configured"))?,
    );
    anyhow::ensure!(path.is_absolute(), "absolute control socket required");
    let parts: Vec<_> = path.components().collect();
    anyhow::ensure!(parts.len() > 1, "invalid control socket");
    let mut directory = File::open("/")?;
    for part in &parts[1..parts.len() - 1] {
        let Component::Normal(name) = part else {
            anyhow::bail!("invalid control directory")
        };
        let name = CString::new(name.as_bytes())?;
        // SAFETY: a live owned directory descriptor and a NUL-terminated component.
        let fd = unsafe {
            libc::openat(
                directory.as_raw_fd(),
                name.as_ptr(),
                libc::O_RDONLY | libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_CLOEXEC,
            )
        };
        anyhow::ensure!(fd >= 0, "control directory unavailable");
        // SAFETY: fd was newly opened and ownership is transferred exactly once.
        directory = unsafe { File::from_raw_fd(fd) };
    }
    let Component::Normal(leaf) = parts[parts.len() - 1] else {
        anyhow::bail!("invalid control socket")
    };
    // SAFETY: geteuid has no pointer arguments or side effects.
    let uid = unsafe { libc::geteuid() };
    let meta = directory.metadata()?;
    anyhow::ensure!(
        meta.uid() == uid && meta.mode() & 0o777 == 0o700,
        "private control directory required"
    );
    let pinned = PathBuf::from(format!("/proc/self/fd/{}", directory.as_raw_fd())).join(leaf);
    let before = std::fs::symlink_metadata(&pinned)?;
    anyhow::ensure!(
        before.file_type().is_socket() && before.uid() == uid && before.mode() & 0o777 == 0o600,
        "private control socket required"
    );
    let operation = async {
        let mut stream = tokio::net::UnixStream::connect(&pinned).await?;
        anyhow::ensure!(stream.peer_cred()?.uid() == uid, "control peer refused");
        let after = std::fs::symlink_metadata(&pinned)?;
        anyhow::ensure!(
            (before.dev(), before.ino()) == (after.dev(), after.ino()),
            "control socket changed"
        );
        let mut raw = serde_json::to_vec(&body)?;
        anyhow::ensure!(raw.len() <= 4095, "control request too large");
        raw.push(b'\n');
        stream.write_all(&raw).await?;
        let mut response = Vec::new();
        let mut buf = [0u8; 512];
        loop {
            let n = stream.read(&mut buf).await?;
            anyhow::ensure!(n > 0, "control reply missing; inspect status before retry");
            response.extend_from_slice(&buf[..n]);
            anyhow::ensure!(response.len() <= 4096, "control reply too large");
            if response.contains(&b'\n') {
                break;
            }
        }
        anyhow::ensure!(
            response.last() == Some(&b'\n')
                && response.iter().filter(|&&b| b == b'\n').count() == 1,
            "invalid control reply"
        );
        let reply: serde_json::Value = serde_json::from_slice(&response)?;
        anyhow::ensure!(
            reply.get("ok") == Some(&serde_json::Value::Bool(true)),
            "operation refused; inspect current status"
        );
        Ok::<_, anyhow::Error>(reply)
    };
    tokio::time::timeout(std::time::Duration::from_secs(30), operation)
        .await
        .map_err(|_| anyhow::anyhow!("control timeout; inspect status before retry"))?
}
#[cfg(not(unix))]
pub(crate) async fn request_at(_: &str, _: serde_json::Value) -> anyhow::Result<serde_json::Value> {
    anyhow::bail!("local control requires Linux")
}

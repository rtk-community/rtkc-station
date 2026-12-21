//! Shared read-only Linux storage inventory. No serial numbers or filesystem UUIDs.
use serde_json::{json, Value};
use std::path::{Path, PathBuf};

fn read(path: &Path) -> String {
    std::fs::read_to_string(path)
        .unwrap_or_default()
        .trim()
        .to_owned()
}

fn kind(sys: &Path) -> &'static str {
    match read(&sys.join("device/type")).as_str() {
        "SD" => "SD",
        "MMC" => "eMMC",
        _ => match read(&sys.join("queue/rotational")).as_str() {
            "1" => "HDD",
            "0" if read(&sys.join("device/model")).contains("SSD")
                || sys
                    .file_name()
                    .is_some_and(|s| s.to_string_lossy().starts_with("nvme")) =>
            {
                "SSD"
            }
            _ => "unknown", // Non-rotating USB media is not necessarily an SSD.
        },
    }
}

fn unescape(s: &str) -> String {
    s.replace("\\040", " ")
        .replace("\\011", "\t")
        .replace("\\012", "\n")
        .replace("\\134", "\\")
}

fn smart_health(bytes: &[u8], code: i32) -> &'static str {
    let Ok(v) = serde_json::from_slice::<Value>(bytes) else {
        return "unknown";
    };
    if code < 0 || code & 7 != 0 {
        return "unknown";
    }
    match v["smart_status"]["passed"].as_bool() {
        Some(false) => "failed",
        Some(true) if code & 248 != 0 => "warning",
        Some(true) => "passed",
        None => "unknown",
    }
}

/// Read SMART health only. Never enable SMART, start a self-test or wake a
/// sleeping disk intentionally. Missing utilities/permissions remain unknown.
/// `native` must be false for a container observing another host namespace.
pub async fn enrich_smart(report: &mut Value, native: bool) {
    use std::process::Stdio;
    use tokio::io::AsyncReadExt;
    if !native {
        return;
    }
    let Some(disks) = report["disks"].as_array_mut() else {
        return;
    };
    let deadline = tokio::time::Instant::now() + std::time::Duration::from_secs(8);
    for disk in disks.iter_mut().take(32) {
        if disk["kind"] == "SD" || disk["kind"] == "eMMC" {
            disk["smart_reason"] = json!("unsupported");
            continue;
        }
        let dev = disk["device"].as_str().unwrap_or("");
        if !dev.strip_prefix("/dev/").is_some_and(|s| {
            !s.is_empty()
                && s.bytes()
                    .all(|b| b.is_ascii_alphanumeric() || b == b'-' || b == b'_')
        }) {
            continue;
        }
        if tokio::time::Instant::now() >= deadline {
            break;
        }
        let mut command = tokio::process::Command::new("/usr/sbin/smartctl");
        command
            .args(["-j", "-H", "-n", "standby", dev])
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::null())
            .kill_on_drop(true);
        let Ok(mut child) = command.spawn() else {
            disk["smart_reason"] = json!("unavailable");
            continue;
        };
        let Some(stdout) = child.stdout.take() else {
            disk["smart_reason"] = json!("unavailable");
            continue;
        };
        let timeout = deadline.min(tokio::time::Instant::now() + std::time::Duration::from_secs(2));
        let result = tokio::time::timeout_at(timeout, async {
            let mut bytes = Vec::new();
            stdout.take(65537).read_to_end(&mut bytes).await.ok()?;
            if bytes.len() > 65536 {
                return None;
            }
            let code = child.wait().await.ok()?.code()?;
            Some(smart_health(&bytes, code))
        })
        .await;
        let health = match result {
            Ok(Some(v)) => v,
            _ => {
                let _ = child.kill().await;
                "unknown"
            }
        };
        disk["smart"] = json!(health);
        disk["smart_reason"] = json!(if health == "unknown" {
            "unavailable_or_standby"
        } else {
            "read_only_health"
        });
    }
}

#[cfg(unix)]
fn capacity(path: &Path) -> Option<(u64, u64)> {
    use std::os::unix::ffi::OsStrExt;
    let p = std::ffi::CString::new(path.as_os_str().as_bytes()).ok()?;
    let mut s: libc::statvfs = unsafe { std::mem::zeroed() };
    if unsafe { libc::statvfs(p.as_ptr(), &mut s) } != 0 {
        return None;
    }
    Some((
        (s.f_blocks as u64).checked_mul(s.f_frsize as u64)?,
        (s.f_bavail as u64).checked_mul(s.f_frsize as u64)?,
    ))
}
#[cfg(not(unix))]
fn capacity(_: &Path) -> Option<(u64, u64)> {
    None
}

/// `root` and `sys` belong to the same host namespace. Important paths are supplied
/// by the application, never by an untrusted HTTP request.
pub fn collect(sys: &Path, mounts: &Path, root: &Path, important: &[(&str, PathBuf)]) -> Value {
    let mut disks = Vec::new();
    let mut partitions = Vec::new();
    let Ok(entries) = std::fs::read_dir(sys.join("block")) else {
        return json!({"available":false,"disks":[],"placements":[],"reason":"inventory_unavailable"});
    };
    for entry in entries.flatten().take(256) {
        let name = entry.file_name().to_string_lossy().into_owned();
        if name.starts_with("loop") || name.starts_with("ram") || name.starts_with("zram") {
            continue;
        }
        let p = entry.path();
        let size = read(&p.join("size"))
            .parse::<u64>()
            .ok()
            .and_then(|s| s.checked_mul(512));
        let typ = kind(&p);
        let dev = read(&p.join("dev"));
        partitions.push((dev.clone(), disks.len()));
        if let Ok(children) = std::fs::read_dir(&p) {
            for child in children.flatten().take(256) {
                if child.path().join("partition").is_file() {
                    partitions.push((read(&child.path().join("dev")), disks.len()));
                }
            }
        }
        disks.push(
            json!({"device":format!("/dev/{name}"),"kind":typ,"size_bytes":size,
            "dev_major_minor":dev,"diskseq":read(&p.join("diskseq")),
            "smart":"unknown","smart_reason":"not_collected","volumes":[]}),
        );
    }
    let mut placements = Vec::new();
    let text = read(mounts);
    let mut mounted = Vec::new();
    for line in text.lines().take(8192) {
        let f: Vec<_> = line.split_whitespace().collect();
        if f.len() < 7 {
            continue;
        }
        let Some((_, index)) = partitions.iter().find(|(dev, _)| dev == f[2]) else {
            continue;
        };
        let mount = unescape(f[4]);
        let local = root.join(mount.trim_start_matches('/'));
        let (total, free) = capacity(&local)
            .map(|(a, b)| (Some(a), Some(b)))
            .unwrap_or((None, None));
        let used = total
            .zip(free)
            .filter(|(a, _)| *a > 0)
            .map(|(a, b)| 100.0 * (a.saturating_sub(b)) as f64 / a as f64);
        let alert = match used {
            Some(v) if v >= 95.0 => "critical",
            Some(v) if v >= 90.0 => "warning",
            Some(_) => "ok",
            _ => "unknown",
        };
        let writable = f[5].split(',').any(|v| v == "rw");
        if let Some(v) = disks[*index]["volumes"].as_array_mut() {
            v.push(json!({"mount":mount,"total_bytes":total,"free_bytes":free,"used_pct":used,"alert":alert,"writable":writable}));
        }
        mounted.push((PathBuf::from(mount), *index));
    }
    let ssd = disks.iter().any(|d| {
        d["kind"] == "SSD"
            && d["volumes"]
                .as_array()
                .into_iter()
                .flatten()
                .any(|v| v["writable"] == true && v["free_bytes"].as_u64().unwrap_or(0) > 0)
    });
    for (label, path) in important {
        // Resolve symlinks for placement, but do not expose the full private path.
        let local = root.join(path.strip_prefix("/").unwrap_or(path));
        let resolved = std::fs::canonicalize(local)
            .ok()
            .and_then(|p| p.strip_prefix(root).ok().map(|r| Path::new("/").join(r)));
        let hit = resolved.as_ref().and_then(|p| {
            mounted
                .iter()
                .filter(|(m, _)| p.starts_with(m))
                .max_by_key(|(m, _)| m.components().count())
        });
        let disk = hit.map(|(_, i)| &disks[*i]);
        placements.push(json!({"data":label,"device":disk.map(|d|&d["device"]),"kind":disk.map(|d|&d["kind"]),"sd_with_ssd_available":ssd && disk.is_some_and(|d|d["kind"]=="SD")}));
    }
    let boot = read(&root.join("proc/sys/kernel/random/boot_id"));
    let boot_generation = if boot.is_empty() {
        String::new()
    } else {
        ring::digest::digest(&ring::digest::SHA256, boot.as_bytes())
            .as_ref()
            .iter()
            .map(|b| format!("{b:02x}"))
            .collect::<String>()
    };
    json!({"available":true,"boot_generation":boot_generation,"disks":disks,"placements":placements,"placement_scope":"registered_paths_only","migration_available":false})
}

/// Import a sanitized host-side report only when fresh and bound to the current
/// kernel disk generation. A reused /dev name is insufficient identity evidence.
pub fn merge_smart(report: &mut Value, snapshot: &Value, now: u64) {
    if snapshot["schema"] != 1 {
        return;
    }
    if !report["boot_generation"]
        .as_str()
        .is_some_and(|s| s.len() == 64 && s.bytes().all(|b| b.is_ascii_hexdigit()))
        || report["boot_generation"] != snapshot["boot_generation"]
    {
        return;
    }
    let Some(at) = snapshot["captured_unix_s"].as_u64() else {
        return;
    };
    if at > now || now - at > 360 {
        return;
    }
    let Some(rows) = snapshot["disks"].as_array().filter(|r| r.len() <= 32) else {
        return;
    };
    let Some(disks) = report["disks"].as_array_mut() else {
        return;
    };
    for disk in disks {
        let matches: Vec<_> = rows
            .iter()
            .filter(|r| r["device"] == disk["device"])
            .collect();
        if matches.len() != 1 {
            continue;
        }
        let row = matches[0];
        if !disk["diskseq"]
            .as_str()
            .is_some_and(|s| !s.is_empty() && s.bytes().all(|b| b.is_ascii_digit()))
            || row["diskseq"] != disk["diskseq"]
            || row["dev_major_minor"] != disk["dev_major_minor"]
            || row["size_bytes"] != disk["size_bytes"]
        {
            continue;
        }
        if matches!(
            row["smart"].as_str(),
            Some("passed" | "failed" | "warning" | "unknown")
        ) {
            disk["smart"] = row["smart"].clone();
            disk["smart_reason"] = json!("host_read_only_report");
            disk["smart_at_unix_s"] = json!(at);
        }
    }
}

#[cfg(unix)]
pub fn load_host_smart(report: &mut Value, path: &Path) {
    use std::io::Read;
    use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
    let Ok(file) = std::fs::OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
        .open(path)
    else {
        return;
    };
    let Ok(meta) = file.metadata() else {
        return;
    };
    if !meta.is_file()
        || meta.nlink() != 1
        || meta.len() > 65536
        || meta.mode() & 0o022 != 0
        || (meta.uid() != 0 && meta.uid() != unsafe { libc::geteuid() })
    {
        return;
    }
    let mut bytes = Vec::new();
    if file.take(65537).read_to_end(&mut bytes).is_err() || bytes.len() > 65536 {
        return;
    }
    let Ok(snapshot) = serde_json::from_slice(&bytes) else {
        return;
    };
    let Ok(now) = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH) else {
        return;
    };
    merge_smart(report, &snapshot, now.as_secs());
}
#[cfg(not(unix))]
pub fn load_host_smart(_: &mut Value, _: &Path) {}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn smart_host_report_requires_fresh_exact_disk_generation() {
        let disk = json!({"device":"/dev/test","diskseq":"12","dev_major_minor":"8:0","size_bytes":100,"smart":"unknown"});
        let boot = "a".repeat(64);
        let snapshot = json!({"schema":1,"boot_generation":boot,"captured_unix_s":1000,"disks":[{"device":"/dev/test","diskseq":"12","dev_major_minor":"8:0","size_bytes":100,"smart":"passed"}]});
        let mut report = json!({"boot_generation":boot,"disks":[disk.clone()]});
        merge_smart(&mut report, &snapshot, 1001);
        assert_eq!(report["disks"][0]["smart"], "passed");
        for now in [999, 1361] {
            let mut r = json!({"boot_generation":boot,"disks":[disk.clone()]});
            merge_smart(&mut r, &snapshot, now);
            assert_eq!(r["disks"][0]["smart"], "unknown");
        }
        for key in ["diskseq", "dev_major_minor", "size_bytes"] {
            let mut s = snapshot.clone();
            s["disks"][0][key] = json!("changed");
            let mut r = json!({"boot_generation":boot,"disks":[disk.clone()]});
            merge_smart(&mut r, &s, 1001);
            assert_eq!(r["disks"][0]["smart"], "unknown");
        }
        let mut s = snapshot.clone();
        s["disks"]
            .as_array_mut()
            .unwrap()
            .push(snapshot["disks"][0].clone());
        let mut r = json!({"boot_generation":boot,"disks":[disk]});
        merge_smart(&mut r, &s, 1001);
        assert_eq!(r["disks"][0]["smart"], "unknown");
        r["boot_generation"] = json!("b".repeat(64));
        merge_smart(&mut r, &snapshot, 1001);
        assert_eq!(r["disks"][0]["smart"], "unknown");
    }
    #[cfg(unix)]
    #[test]
    fn smart_host_report_file_refuses_links_and_writable_reports() {
        use std::os::unix::fs::PermissionsExt;
        let d = tempfile::tempdir().unwrap();
        let p = d.path().join("report.json");
        let boot = "a".repeat(64);
        let disk = json!({"device":"/dev/test","diskseq":"1","dev_major_minor":"8:0","size_bytes":100,"smart":"unknown"});
        let mut row = disk.clone();
        row["smart"] = json!("passed");
        let now = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_secs();
        std::fs::write(
            &p,
            serde_json::to_vec(
                &json!({"schema":1,"captured_unix_s":now,"boot_generation":boot,"disks":[row]}),
            )
            .unwrap(),
        )
        .unwrap();
        std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o600)).unwrap();
        let base = json!({"boot_generation":boot,"disks":[disk]});
        let mut r = base.clone();
        load_host_smart(&mut r, &p);
        assert_eq!(r["disks"][0]["smart"], "passed");
        std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o666)).unwrap();
        let mut r = base.clone();
        load_host_smart(&mut r, &p);
        assert_eq!(r["disks"][0]["smart"], "unknown");
        std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o600)).unwrap();
        std::fs::hard_link(&p, d.path().join("hard")).unwrap();
        let mut r = base.clone();
        load_host_smart(&mut r, &p);
        assert_eq!(r["disks"][0]["smart"], "unknown");
        std::os::unix::fs::symlink(&p, d.path().join("link")).unwrap();
        let mut r = base;
        load_host_smart(&mut r, &d.path().join("link"));
        assert_eq!(r["disks"][0]["smart"], "unknown");
    }
    #[test]
    fn storage_types_do_not_label_all_flash_as_ssd() {
        let d = tempfile::tempdir().unwrap();
        let p = d.path();
        std::fs::create_dir_all(p.join("device")).unwrap();
        std::fs::create_dir(p.join("queue")).unwrap();
        std::fs::write(p.join("queue/rotational"), "0").unwrap();
        assert_eq!(kind(p), "unknown");
        std::fs::write(p.join("device/type"), "SD").unwrap();
        assert_eq!(kind(p), "SD");
        std::fs::write(p.join("device/type"), "MMC").unwrap();
        assert_eq!(kind(p), "eMMC");
        std::fs::write(p.join("device/type"), "").unwrap();
        std::fs::write(p.join("device/model"), "Test SSD").unwrap();
        assert_eq!(kind(p), "SSD");
        assert_eq!(unescape("/media/a\\040b"), "/media/a b");
    }
    #[test]
    fn storage_missing_is_not_healthy() {
        let v = collect(
            Path::new("/nonexistent-storage-fixture"),
            Path::new("/none"),
            Path::new("/"),
            &[],
        );
        assert_eq!(v["available"], false);
    }
    #[test]
    fn storage_smart_permission_and_error_bits_are_not_green() {
        let good = br#"{"smart_status":{"passed":true}}"#;
        assert_eq!(smart_health(good, 0), "passed");
        assert_eq!(smart_health(good, 2), "unknown");
        assert_eq!(smart_health(good, 64), "warning");
        assert_eq!(
            smart_health(br#"{"smart_status":{"passed":false}}"#, 8),
            "failed"
        );
        assert_eq!(smart_health(b"{}", 0), "unknown");
    }
    #[cfg(unix)]
    #[test]
    fn storage_partition_placement_and_ssd_warning() {
        let d = tempfile::tempdir().unwrap();
        let sys = d.path().join("sys");
        let root = d.path().join("root");
        for (name, typ, dev, part, pdev) in [
            ("mmcblk0", "SD", "179:0", "mmcblk0p1", "179:1"),
            ("nvme0n1", "", "259:0", "nvme0n1p1", "259:1"),
        ] {
            let p = sys.join("block").join(name);
            std::fs::create_dir_all(p.join("device")).unwrap();
            std::fs::create_dir(p.join("queue")).unwrap();
            std::fs::write(p.join("device/type"), typ).unwrap();
            std::fs::write(p.join("queue/rotational"), "0").unwrap();
            std::fs::write(p.join("dev"), dev).unwrap();
            std::fs::write(p.join("size"), "2097152").unwrap();
            std::fs::create_dir(p.join(part)).unwrap();
            std::fs::write(p.join(part).join("partition"), "1").unwrap();
            std::fs::write(p.join(part).join("dev"), pdev).unwrap();
        }
        std::fs::create_dir_all(root.join("state")).unwrap();
        std::fs::create_dir_all(root.join("ssd/archive")).unwrap();
        std::os::unix::fs::symlink(root.join("ssd/archive"), root.join("archives")).unwrap();
        let mounts = d.path().join("mounts");
        std::fs::write(&mounts,"1 0 179:1 / / rw - ext4 /dev/mmcblk0p1 rw\n2 1 259:1 / /ssd rw - ext4 /dev/nvme0n1p1 rw\n").unwrap();
        let v = collect(
            &sys,
            &mounts,
            &root,
            &[
                ("state", PathBuf::from("/state")),
                ("archives", PathBuf::from("/archives")),
                ("missing", PathBuf::from("/missing")),
            ],
        );
        assert_eq!(v["disks"].as_array().unwrap().len(), 2);
        assert_eq!(v["placements"][0]["sd_with_ssd_available"], true);
        assert_eq!(v["placements"][1]["kind"], "SSD");
        assert_eq!(v["placements"][2]["kind"], Value::Null);
        assert_eq!(v["migration_available"], false);
    }
}

//! Mise à jour du système d'exploitation depuis la page Système (demande du propriétaire, 7/11).
//!
//! La station tourne sans privilège : comme pour le redémarrage de la machine, elle dépose une
//! demande (`<STATION_BASE_DIR>/os/request`, « refresh » ou « upgrade ») qu'un service système
//! installé par `install.sh` (`rtkc-station-os.path` → `station-os.sh`, root) exécute :
//!
//! - `refresh` : `apt-get update` (liste des paquets) ;
//! - `upgrade` : `apt-get update` puis `apt-get upgrade --with-new-pkgs` (jamais de paquet retiré ;
//!   fichiers de configuration locaux gardés), sans question.
//!
//! Le service écrit dans un dossier à root, lisible par le groupe rtkc
//! (`/var/lib/rtkc-station-os`, [`status_dir`]) — jamais dans le dossier de la station, où un
//! lien posé par le compte de la station détournerait une écriture de root (revue, 7/11) :
//! - `state` : `running <action> <unix>`, `done <action> <unix> reboot=<0|1>` ou
//!   `failed <action> <unix> <étape>` ;
//! - `progress` : marqueurs `phase:update` / `phase:upgrade` et lignes `APT::Status-Fd`
//!   (`dlstatus:…`, `pmstatus:…`, `pmerror:…`) : l'avancement réel d'apt ;
//! - `log` : sortie d'apt (fin montrée en cas d'échec).
//!
//! Les mises à jour en attente se comptent sans privilège (`apt-get -s`, simulation) ; le résultat
//! est gardé dix minutes.

use crate::sync::Recover;
use serde::Serialize;
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::time::{Duration, Instant};

/// Dossier de la demande (écrit par la station).
pub fn os_dir(state_dir: &Path) -> PathBuf {
    state_dir.join("os")
}

/// Dossier d'état écrit par le service système (root) : `STATION_OS_STATUS_DIR`, sinon
/// `/var/lib/rtkc-station-os` s'il existe, sinon le dossier de la demande (installation
/// antérieure au 7/11, essais).
pub fn status_dir(state_dir: &Path) -> PathBuf {
    if let Some(d) = std::env::var_os("STATION_OS_STATUS_DIR") {
        return PathBuf::from(d);
    }
    let root = Path::new("/var/lib/rtkc-station-os");
    if root.is_dir() {
        return root.to_path_buf();
    }
    os_dir(state_dir)
}

/// Le service système qui exécute les demandes est installé (`STATION_OS_HELPER_UNIT` : autre
/// chemin d'unité, pour les essais).
pub fn helper_installed() -> bool {
    let unit = std::env::var("STATION_OS_HELPER_UNIT")
        .unwrap_or_else(|_| "/etc/systemd/system/rtkc-station-os.path".into());
    Path::new(&unit).exists()
}

#[derive(Debug, Clone, Serialize, PartialEq, Default)]
pub struct Progress {
    /// `idle`, `running`, `done` ou `failed`.
    pub phase: String,
    pub action: Option<String>,
    pub started_unix: Option<i64>,
    pub finished_unix: Option<i64>,
    /// Avancement global (0 à 100).
    pub pct: f64,
    /// Ce que fait apt en ce moment (message d'apt, en anglais).
    pub step: Option<String>,
    pub reboot_required: bool,
    /// Étape en échec (`update`, `upgrade`) et fin du journal d'apt.
    pub failed_step: Option<String>,
    pub log_tail: Vec<String>,
}

/// Demande au service système (refusée si une mise à jour est déjà en cours).
pub fn request(state_dir: &Path, action: &str) -> anyhow::Result<()> {
    anyhow::ensure!(
        matches!(action, "refresh" | "upgrade"),
        "demande inconnue : {action}"
    );
    anyhow::ensure!(
        helper_installed(),
        "service système rtkc-station-os absent (relancez install.sh pour l'installer)"
    );
    let d = os_dir(state_dir);
    let p = progress(&status_dir(state_dir), now_unix());
    anyhow::ensure!(
        p.phase != "running",
        "une mise à jour du système est déjà en cours"
    );
    anyhow::ensure!(
        !d.join("request").exists(),
        "demande déjà déposée : le service système ne l'a pas encore prise"
    );
    std::fs::create_dir_all(&d)?;
    let tmp = d.join("request.tmp");
    std::fs::write(&tmp, action)?;
    std::fs::rename(&tmp, d.join("request"))?;
    Ok(())
}

fn now_unix() -> i64 {
    horodate::Horodate::now().timestamp()
}

/// Au-delà, un état « running » sans nouvelles est tenu pour interrompu (coupure de courant).
const STALE_S: i64 = 3 * 3600;

/// État et avancement lus dans le dossier du service.
pub fn progress(dir: &Path, now: i64) -> Progress {
    let state = std::fs::read_to_string(dir.join("state")).unwrap_or_default();
    let lines = std::fs::read_to_string(dir.join("progress")).unwrap_or_default();
    let mut p = parse(&state, &lines, now);
    if p.phase == "failed" || p.phase == "running" {
        p.log_tail = tail(
            &std::fs::read_to_string(dir.join("log")).unwrap_or_default(),
            20,
        );
    }
    if p.phase != "running" {
        p.reboot_required |= reboot_required();
    }
    p
}

fn tail(s: &str, n: usize) -> Vec<String> {
    let v: Vec<String> = s
        .lines()
        .filter(|l| !l.trim().is_empty())
        .map(|l| crate::system::redact(l).chars().take(300).collect())
        .collect();
    v[v.len().saturating_sub(n)..].to_vec()
}

/// Analyse pure (essais) : fichier `state` et lignes d'avancement.
pub fn parse(state: &str, progress: &str, now: i64) -> Progress {
    let mut p = Progress {
        phase: "idle".into(),
        ..Default::default()
    };
    let f: Vec<&str> = state.split_whitespace().collect();
    match f.first().copied() {
        Some("running") => {
            p.phase = "running".into();
            p.action = f.get(1).map(|s| s.to_string());
            p.started_unix = f.get(2).and_then(|t| t.parse().ok());
            if p.started_unix.is_some_and(|t| now - t > STALE_S) {
                p.phase = "failed".into();
                p.failed_step = Some("interrupted".into());
            }
        }
        Some("done") => {
            p.phase = "done".into();
            p.action = f.get(1).map(|s| s.to_string());
            p.finished_unix = f.get(2).and_then(|t| t.parse().ok());
            p.reboot_required = f.contains(&"reboot=1");
        }
        Some("failed") => {
            p.phase = "failed".into();
            p.action = f.get(1).map(|s| s.to_string());
            p.finished_unix = f.get(2).and_then(|t| t.parse().ok());
            p.failed_step = f.get(3).map(|s| s.to_string());
        }
        _ => return p,
    }
    let upgrade = p.action.as_deref() == Some("upgrade");
    let mut phase = "update";
    let mut pct: f64 = 0.0;
    for l in progress.lines() {
        let l = l.trim();
        if let Some(ph) = l.strip_prefix("phase:") {
            phase = if ph == "upgrade" { "upgrade" } else { "update" };
            if phase == "upgrade" {
                pct = pct.max(if upgrade { 10.0 } else { 100.0 });
            }
            continue;
        }
        // kind:élément:pourcentage:message (le message peut contenir des deux-points).
        let mut it = l.splitn(4, ':');
        let (Some(kind), Some(_item), Some(v), msg) = (it.next(), it.next(), it.next(), it.next())
        else {
            continue;
        };
        let Ok(v) = v.trim().parse::<f64>() else {
            continue;
        };
        let v = v.clamp(0.0, 100.0);
        let g = match (kind, phase, upgrade) {
            ("dlstatus", "update", true) => v * 0.10,
            ("dlstatus", "update", false) => v,
            ("dlstatus", "upgrade", _) => 10.0 + v * 0.40,
            ("pmstatus", _, _) => 50.0 + v * 0.50,
            ("pmerror", _, _) => {
                p.step = msg.map(|m| m.trim().to_string());
                continue;
            }
            _ => continue,
        };
        pct = pct.max(g);
        if let Some(m) = msg.map(str::trim).filter(|m| !m.is_empty()) {
            p.step = Some(m.chars().take(200).collect());
        }
    }
    p.pct = match p.phase.as_str() {
        "done" => 100.0,
        _ => (pct * 10.0).round() / 10.0,
    };
    p
}

/// Redémarrage nécessaire : `/run/reboot-required` (Debian), ou noyau plus récent installé que
/// celui en marche, de la même variante (Raspberry Pi : `-v8`, `-2712`…).
pub fn reboot_required() -> bool {
    if Path::new("/run/reboot-required").exists() {
        return true;
    }
    let running = std::fs::read_to_string("/proc/sys/kernel/osrelease").unwrap_or_default();
    let installed: Vec<String> = std::fs::read_dir("/lib/modules")
        .map(|rd| {
            rd.flatten()
                .map(|e| e.file_name().to_string_lossy().to_string())
                .collect()
        })
        .unwrap_or_default();
    newer_kernel(running.trim(), &installed)
}

fn version_key(v: &str) -> Vec<u64> {
    v.split(|c: char| !c.is_ascii_digit())
        .filter(|s| !s.is_empty())
        .filter_map(|s| s.parse().ok())
        .collect()
}

/// Un noyau de la même variante (suffixe après le dernier tiret) et de version supérieure est
/// installé.
pub fn newer_kernel(running: &str, installed: &[String]) -> bool {
    if running.is_empty() {
        return false;
    }
    let flavor = running.rsplit_once('-').map(|(_, f)| f).unwrap_or("");
    let cur = version_key(running);
    installed.iter().any(|k| {
        k != running
            && k.rsplit_once('-').map(|(_, f)| f).unwrap_or("") == flavor
            && version_key(k) > cur
    })
}

#[derive(Debug, Clone, Serialize, Default)]
pub struct Pending {
    pub count: Option<usize>,
    /// Paquets (100 au plus) : nom et version proposée.
    pub packages: Vec<(String, String)>,
    pub checked_unix: i64,
    pub error: Option<String>,
    /// Date de la liste des paquets (dernier `apt-get update`, de la machine ou de la page).
    pub lists_unix: Option<i64>,
}

static PENDING: Mutex<Option<(Instant, Pending)>> = Mutex::new(None);
const PENDING_TTL: Duration = Duration::from_secs(600);

/// Lignes `Inst paquet [ancienne] (nouvelle …)` d'une simulation `apt-get -s`.
pub fn parse_simulation(out: &str) -> Vec<(String, String)> {
    out.lines()
        .filter_map(|l| {
            let rest = l.strip_prefix("Inst ")?;
            let name = rest.split_whitespace().next()?.to_string();
            let ver = rest
                .split_once('(')
                .and_then(|(_, r)| r.split_whitespace().next())
                .unwrap_or("")
                .to_string();
            Some((name, ver))
        })
        .collect()
}

fn lists_unix() -> Option<i64> {
    let stamp = |p: &str| {
        std::fs::metadata(p)
            .and_then(|m| m.modified())
            .ok()
            .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
            .map(|d| d.as_secs() as i64)
    };
    [
        "/var/lib/apt/periodic/update-success-stamp",
        "/var/lib/apt/lists/partial",
        "/var/lib/apt/lists",
    ]
    .iter()
    .filter_map(|p| stamp(p))
    .max()
}

/// Mises à jour en attente (simulation, sans privilège), gardées dix minutes ; `fresh_after` :
/// recalcul si une mise à jour s'est terminée depuis.
pub async fn pending(fresh_after: Option<i64>) -> Pending {
    if let Some((at, p)) = PENDING.recover().clone() {
        let stale_by_run = fresh_after.is_some_and(|t| t >= p.checked_unix);
        if at.elapsed() < PENDING_TTL && !stale_by_run {
            return p;
        }
    }
    let mut p = Pending {
        checked_unix: now_unix(),
        lists_unix: lists_unix(),
        ..Default::default()
    };
    let run = tokio::process::Command::new("apt-get")
        .args([
            "-s",
            "-o",
            "Debug::NoLocking=1",
            "upgrade",
            "--with-new-pkgs",
        ])
        .env("LANG", "C")
        .env("LC_ALL", "C")
        .kill_on_drop(true)
        .output();
    match tokio::time::timeout(Duration::from_secs(120), run).await {
        Ok(Ok(o)) if o.status.success() => {
            let all = parse_simulation(&String::from_utf8_lossy(&o.stdout));
            p.count = Some(all.len());
            p.packages = all.into_iter().take(100).collect();
        }
        Ok(Ok(o)) => {
            p.error = Some(format!(
                "apt-get -s : {}",
                String::from_utf8_lossy(&o.stderr)
                    .lines()
                    .last()
                    .unwrap_or("échec")
            ))
        }
        Ok(Err(e)) if e.kind() == std::io::ErrorKind::NotFound => {
            p.error = Some("apt-get absent : système sans apt (conteneur ?)".into())
        }
        Ok(Err(e)) => p.error = Some(format!("apt-get : {e}")),
        Err(_) => p.error = Some("apt-get -s : pas de réponse en 2 min".into()),
    }
    *PENDING.recover() = Some((Instant::now(), p.clone()));
    p
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn avancement_d_une_mise_a_jour() {
        let now = 1_794_052_800;
        // Rien encore.
        assert_eq!(parse("", "", now).phase, "idle");
        // Liste, puis téléchargement, puis installation.
        let lines = "phase:update\n\
                     dlstatus:1:20.0:Retrieving file 1 of 5\n\
                     dlstatus:5:100:Retrieving file 5 of 5\n\
                     phase:upgrade\n\
                     dlstatus:3:50.0:Retrieving file 3 of 6 (libc6)\n";
        let p = parse(&format!("running upgrade {now}"), lines, now + 60);
        assert_eq!(
            (p.phase.as_str(), p.action.as_deref()),
            ("running", Some("upgrade"))
        );
        assert_eq!(p.pct, 30.0);
        assert_eq!(p.step.as_deref(), Some("Retrieving file 3 of 6 (libc6)"));
        let lines2 = format!("{lines}pmstatus:libc6:40.0000:Installing libc6 (arm64)\n");
        let p = parse(&format!("running upgrade {now}"), &lines2, now + 90);
        assert_eq!(p.pct, 70.0);
        assert_eq!(p.step.as_deref(), Some("Installing libc6 (arm64)"));
        // Message avec deux-points gardé entier.
        let p = parse(
            &format!("running upgrade {now}"),
            "phase:upgrade\npmstatus:dpkg-exec:90:Running dpkg: triggers\n",
            now,
        );
        assert_eq!(p.step.as_deref(), Some("Running dpkg: triggers"));
        assert_eq!(p.pct, 95.0);
        // Liste seule : avancement du téléchargement de la liste.
        let p = parse(
            &format!("running refresh {now}"),
            "phase:update\ndlstatus:2:40:Retrieving file 2 of 5\n",
            now,
        );
        assert_eq!(p.pct, 40.0);
        // Fin, redémarrage nécessaire.
        let p = parse(
            &format!("done upgrade {} reboot=1", now + 600),
            lines,
            now + 700,
        );
        assert_eq!(
            (p.phase.as_str(), p.pct, p.reboot_required),
            ("done", 100.0, true)
        );
        // Échec à l'installation.
        let p = parse(
            &format!("failed upgrade {} upgrade", now + 30),
            lines,
            now + 40,
        );
        assert_eq!(
            (p.phase.as_str(), p.failed_step.as_deref()),
            ("failed", Some("upgrade"))
        );
        // « running » sans fin depuis plus de 3 h : interrompue (coupure de courant).
        let p = parse(&format!("running upgrade {now}"), lines, now + 4 * 3600);
        assert_eq!(
            (p.phase.as_str(), p.failed_step.as_deref()),
            ("failed", Some("interrupted"))
        );
        // Lignes illisibles ignorées.
        let p = parse(
            &format!("running upgrade {now}"),
            "n'importe quoi\ndlstatus:x:abc:y\n",
            now,
        );
        assert_eq!(p.pct, 0.0);
    }

    #[test]
    fn simulation_apt() {
        let out = "NOTE: This is only a simulation!\n\
                   Inst libc6 [2.36-9+deb12u7] (2.36-9+deb12u9 Debian-Security:12/stable-security [arm64])\n\
                   Inst linux-image-rpi-v8 (1:6.6.62-1+rpt1 Raspberry Pi Foundation:stable [arm64])\n\
                   Conf libc6 (2.36-9+deb12u9 Debian-Security:12/stable-security [arm64])\n";
        let v = parse_simulation(out);
        assert_eq!(
            v,
            vec![
                ("libc6".to_string(), "2.36-9+deb12u9".to_string()),
                (
                    "linux-image-rpi-v8".to_string(),
                    "1:6.6.62-1+rpt1".to_string()
                )
            ]
        );
    }

    #[test]
    fn noyau_plus_recent() {
        let inst = |v: &[&str]| v.iter().map(|s| s.to_string()).collect::<Vec<_>>();
        let r = "6.6.51+rpt-rpi-v8";
        assert!(!newer_kernel(
            r,
            &inst(&["6.6.51+rpt-rpi-v8", "6.6.51+rpt-rpi-2712"])
        ));
        assert!(newer_kernel(
            r,
            &inst(&["6.6.51+rpt-rpi-v8", "6.6.62+rpt-rpi-v8"])
        ));
        // Variante différente : pas concernée.
        assert!(!newer_kernel(r, &inst(&["6.6.62+rpt-rpi-2712"])));
        assert!(newer_kernel("6.1.0-26-arm64", &inst(&["6.1.0-28-arm64"])));
        assert!(!newer_kernel("", &inst(&["6.1.0-28-arm64"])));
    }

    #[test]
    fn demande_deposee_une_fois() {
        let d = tempfile::tempdir().unwrap();
        let unit = d.path().join("unit.path");
        std::fs::write(&unit, "").unwrap();
        std::env::set_var("STATION_OS_HELPER_UNIT", &unit);
        assert!(request(d.path(), "rm -rf").is_err());
        request(d.path(), "upgrade").unwrap();
        assert_eq!(
            std::fs::read_to_string(os_dir(d.path()).join("request")).unwrap(),
            "upgrade"
        );
        // Demande pas encore prise : refus.
        assert!(request(d.path(), "refresh").is_err());
        std::fs::remove_file(os_dir(d.path()).join("request")).unwrap();
        // En cours : refus.
        std::fs::write(
            os_dir(d.path()).join("state"),
            format!("running upgrade {}", now_unix()),
        )
        .unwrap();
        assert!(request(d.path(), "refresh")
            .unwrap_err()
            .to_string()
            .contains("déjà en cours"));
        std::env::remove_var("STATION_OS_HELPER_UNIT");
    }
}

//! Page « Système » (lot S3 de l'audit RTKBase) : version et installation, journaux de la station
//! consultables dans la page, redémarrage de la station, redémarrage ou extinction de la machine.
//!
//! - Journal : les 2 000 derniers événements (niveau, module, message) gardés en mémoire par une
//!   couche `tracing` ; tout ce qui ressemble à un code d'action ou de mise en route
//!   (`ABCDE-FGHJK`) est masqué, si bien que la page ne le livre jamais.
//! - Machine : le service tourne sans privilège (`NoNewPrivileges`) ; la station dépose une demande
//!   (`<STATION_BASE_DIR>/power/request`, « reboot » ou « poweroff ») qu'un service système
//!   installé par `install.sh` (`rtkc-station-power.path`) exécute. Sans ce service (conteneur,
//!   installation ancienne), le bouton est absent.

use crate::sync::Recover;
use std::collections::VecDeque;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use serde_json::{json, Value};

/// Événements gardés.
pub const LOG_MAX: usize = 2000;

pub static LOGS: Mutex<VecDeque<Value>> = Mutex::new(VecDeque::new());

/// Alphabet des codes (setup::CODE_ALPHABET) : sans I, O, 0, 1.
fn code_char(c: u8) -> bool {
    c.is_ascii_uppercase() && !matches!(c, b'I' | b'O') || (b'2'..=b'9').contains(&c)
}

/// Masque les codes `XXXXX-XXXXX` (code d'action, de mise en route, jeton de maintenance).
pub fn redact(s: &str) -> String {
    let b = s.as_bytes();
    let mut out = String::with_capacity(s.len());
    let mut i = 0;
    while i < b.len() {
        if i + 11 <= b.len()
            && b[i + 5] == b'-'
            && b[i..i + 5].iter().all(|&c| code_char(c))
            && b[i + 6..i + 11].iter().all(|&c| code_char(c))
            && (i == 0 || !b[i - 1].is_ascii_alphanumeric())
            && (i + 11 == b.len() || !b[i + 11].is_ascii_alphanumeric())
        {
            out.push_str("•••••-•••••");
            i += 11;
            continue;
        }
        // Avance d'un caractère UTF-8 entier.
        let Some(ch) = s[i..].chars().next() else {
            break;
        };
        out.push(ch);
        i += ch.len_utf8();
    }
    out
}

struct Visitor(String);

impl tracing::field::Visit for Visitor {
    fn record_debug(&mut self, field: &tracing::field::Field, value: &dyn std::fmt::Debug) {
        if field.name() == "message" {
            self.0 = format!("{value:?}{}", self.0);
        } else {
            self.0.push_str(&format!(" {}={value:?}", field.name()));
        }
    }
    fn record_str(&mut self, field: &tracing::field::Field, value: &str) {
        if field.name() == "message" {
            self.0 = format!("{value}{}", self.0);
        } else {
            self.0.push_str(&format!(" {}={value}", field.name()));
        }
    }
}

/// Couche `tracing` du journal de la page.
pub struct LogLayer;

impl<S: tracing::Subscriber> tracing_subscriber::Layer<S> for LogLayer {
    fn on_event(
        &self,
        event: &tracing::Event<'_>,
        _ctx: tracing_subscriber::layer::Context<'_, S>,
    ) {
        let meta = event.metadata();
        let mut v = Visitor(String::new());
        event.record(&mut v);
        let line = json!({
            "at_utc": horodate::Horodate::now().to_rfc3339_millis(),
            "level": meta.level().as_str().to_ascii_lowercase(),
            "target": meta.target(),
            "message": redact(&v.0),
        });
        let mut q = LOGS.recover();
        if q.len() >= LOG_MAX {
            q.pop_front();
        }
        q.push_back(line);
    }
}

/// Derniers événements, filtrés par niveau minimal (`error`, `warn`, `info`, `debug`) et texte.
pub fn logs(n: usize, min_level: &str, contains: &str) -> Vec<Value> {
    let rank = |l: &str| match l {
        "error" => 4,
        "warn" => 3,
        "info" => 2,
        "debug" => 1,
        _ => 0,
    };
    let min = rank(min_level);
    let needle = contains.to_lowercase();
    let q = LOGS.recover();
    let v: Vec<Value> = q
        .iter()
        .filter(|e| rank(e["level"].as_str().unwrap_or("")) >= min)
        .filter(|e| {
            needle.is_empty()
                || e["message"]
                    .as_str()
                    .is_some_and(|m| m.to_lowercase().contains(&needle))
                || e["target"]
                    .as_str()
                    .is_some_and(|m| m.to_lowercase().contains(&needle))
        })
        .cloned()
        .collect();
    let skip = v.len().saturating_sub(n);
    v.into_iter().skip(skip).collect()
}

/// Journal en texte (téléchargement).
pub fn logs_text() -> String {
    let q = LOGS.recover();
    let mut out = String::new();
    for e in q.iter() {
        out.push_str(&format!(
            "{} {:5} {} {}\n",
            e["at_utc"].as_str().unwrap_or(""),
            e["level"].as_str().unwrap_or("").to_uppercase(),
            e["target"].as_str().unwrap_or(""),
            e["message"].as_str().unwrap_or("")
        ));
    }
    out
}

/// Demande de redémarrage ou d'extinction de la machine (exécutée par le service système).
pub fn power_dir(state_dir: &Path) -> PathBuf {
    state_dir.join("power")
}

/// Le service système qui exécute les demandes est installé.
pub fn power_helper_installed() -> bool {
    Path::new("/etc/systemd/system/rtkc-station-power.path").exists()
}

pub fn request_power(state_dir: &Path, what: &str) -> anyhow::Result<()> {
    anyhow::ensure!(
        matches!(what, "reboot" | "poweroff"),
        "demande inconnue : {what}"
    );
    anyhow::ensure!(
        power_helper_installed(),
        "service système rtkc-station-power absent (relancez install.sh pour l'installer)"
    );
    let d = power_dir(state_dir);
    std::fs::create_dir_all(&d)?;
    let tmp = d.join("request.tmp");
    std::fs::write(&tmp, what)?;
    std::fs::rename(&tmp, d.join("request"))?;
    Ok(())
}

fn read_link_name(p: &Path) -> Option<String> {
    std::fs::read_link(p)
        .ok()
        .and_then(|t| t.file_name().map(|n| n.to_string_lossy().to_string()))
}

/// Ce que la page Système montre (aucun secret).
pub fn info(
    state_dir: &Path,
    config_path: &Path,
    edition: crate::Edition,
    started_ms: i64,
) -> Value {
    let os = std::fs::read_to_string("/etc/os-release")
        .ok()
        .and_then(|s| {
            s.lines()
                .find_map(|l| l.strip_prefix("PRETTY_NAME="))
                .map(|v| v.trim_matches('"').to_string())
        })
        .unwrap_or_default();
    let bin = state_dir.join("bin");
    let mut versions: Vec<String> = std::fs::read_dir(&bin)
        .map(|rd| {
            rd.flatten()
                .filter(|e| e.path().is_dir() && !e.path().is_symlink())
                .map(|e| e.file_name().to_string_lossy().to_string())
                .filter(|n| n != "history")
                .collect()
        })
        .unwrap_or_default();
    versions.sort();
    let supervisor = if std::env::var_os("INVOCATION_ID").is_some() {
        "systemd"
    } else if Path::new("/.dockerenv").exists() || Path::new("/run/.containerenv").exists() {
        "conteneur"
    } else {
        "lancée à la main"
    };
    json!({
        "version": env!("CARGO_PKG_VERSION"),
        "edition": edition.code(),
        "edition_name": edition.name(),
        "executable": std::env::current_exe().ok().map(|p| p.display().to_string()),
        "config": config_path.display().to_string(),
        "state_dir": state_dir.display().to_string(),
        "os": os,
        "supervisor": supervisor,
        "pid": std::process::id(),
        "started_at_utc": horodate::Horodate::from_timestamp_millis(started_ms)
            .map(|t| t.to_rfc3339_secs()),
        "ab": {
            "current": read_link_name(&bin.join("current")),
            "previous": read_link_name(&bin.join("previous")),
            "installed": versions,
        },
        "power_helper": power_helper_installed(),
        "watchdog": watchdog_info(),
        "uptime_s": (crate::state::now_ms() - started_ms).max(0) / 1000,
        "last_restart": crate::lifecycle::view(),
    })
}

/// Chien de garde systemd : `NOTIFY_SOCKET` présent (service avec `WatchdogSec=` ou
/// `NotifyAccess=`), délai annoncé par `WATCHDOG_USEC` (s).
pub fn watchdog_info() -> Value {
    let sock = std::env::var_os("NOTIFY_SOCKET").is_some();
    let usec: Option<u64> = std::env::var("WATCHDOG_USEC")
        .ok()
        .and_then(|v| v.parse().ok());
    json!({
        "notify_socket": sock,
        "timeout_s": usec.map(|u| u / 1_000_000),
    })
}

/// `sd_notify(3)` sans dépendance : un datagramme sur `NOTIFY_SOCKET` (`READY=1`, `WATCHDOG=1`,
/// `STATUS=…`). Sans ce socket (conteneur, lancement à la main, essais), rien n'est fait.
pub fn sd_notify(state: &str) {
    let Some(path) = std::env::var_os("NOTIFY_SOCKET") else {
        return;
    };
    notify_socket(&path, state);
}

/// Battement du chien de garde pendant une opération longue menée **avant** la boucle de
/// surveillance (mise à jour du récepteur au démarrage, contrat 18 : plusieurs minutes). Sans
/// lui, `WatchdogSec=120` tuerait la station au milieu de l'envoi du firmware. Le battement
/// cesse quand la garde est lâchée : la boucle de surveillance reprend alors seule ce rôle.
pub struct WatchdogKeepalive(Option<tokio::task::AbortHandle>);

impl WatchdogKeepalive {
    /// Toutes les 20 s (six battements par délai de 120 s) ; rien sans `NOTIFY_SOCKET`.
    pub fn start() -> Self {
        Self::start_on(
            std::env::var_os("NOTIFY_SOCKET"),
            std::time::Duration::from_secs(20),
        )
    }

    fn start_on(socket: Option<std::ffi::OsString>, every: std::time::Duration) -> Self {
        let Some(path) = socket else {
            return Self(None);
        };
        let task = tokio::spawn(async move {
            let mut tick = tokio::time::interval(every);
            loop {
                tick.tick().await;
                notify_socket(&path, "WATCHDOG=1");
            }
        });
        Self(Some(task.abort_handle()))
    }
}

impl Drop for WatchdogKeepalive {
    fn drop(&mut self) {
        if let Some(task) = self.0.take() {
            task.abort();
        }
    }
}

fn notify_socket(path: &std::ffi::OsStr, state: &str) {
    #[cfg(unix)]
    {
        use std::os::unix::net::UnixDatagram;
        let p = path.to_string_lossy();
        // Socket abstrait (`@/…`) : premier octet nul.
        let target: Vec<u8> = if let Some(rest) = p.strip_prefix('@') {
            let mut v = vec![0u8];
            v.extend_from_slice(rest.as_bytes());
            v
        } else {
            p.as_bytes().to_vec()
        };
        let Ok(sock) = UnixDatagram::unbound() else {
            return;
        };
        if target.first() == Some(&0) {
            // `send_to` ne prend qu'un chemin ; les sockets abstraits passent par libc.
            unsafe {
                use std::os::fd::AsRawFd;
                let mut addr: libc::sockaddr_un = std::mem::zeroed();
                addr.sun_family = libc::AF_UNIX as libc::sa_family_t;
                let n = target.len().min(addr.sun_path.len());
                for (i, b) in target[..n].iter().enumerate() {
                    addr.sun_path[i] = *b as libc::c_char;
                }
                let len = (std::mem::size_of::<libc::sa_family_t>() + n) as libc::socklen_t;
                let _ = libc::sendto(
                    sock.as_raw_fd(),
                    state.as_ptr() as *const libc::c_void,
                    state.len(),
                    0,
                    &addr as *const libc::sockaddr_un as *const libc::sockaddr,
                    len,
                );
            }
        } else {
            let _ = sock.send_to(state.as_bytes(), std::path::Path::new(&*p));
        }
    }
    #[cfg(not(unix))]
    {
        let _ = (path, state);
    }
}

/// QR code d'une adresse `otpauth://` en SVG (modules noirs sur fond blanc, zone calme de 4).
pub fn qr_svg(data: &str) -> Option<String> {
    let q = qrcode::QrCode::new(data.as_bytes()).ok()?;
    let w = q.width();
    let colors = q.to_colors();
    let m = 4;
    let size = w + 2 * m;
    let mut path = String::new();
    for (i, c) in colors.iter().enumerate() {
        if *c == qrcode::Color::Dark {
            let (x, y) = (i % w + m, i / w + m);
            path.push_str(&format!("M{x} {y}h1v1h-1z"));
        }
    }
    Some(format!(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 {size} {size}\" width=\"220\" height=\"220\" shape-rendering=\"crispEdges\"><rect width=\"{size}\" height=\"{size}\" fill=\"#fff\"/><path d=\"{path}\" fill=\"#000\"/></svg>"
    ))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn qr_code_svg() {
        let s = qr_svg("otpauth://totp/Station%20de%20RTK%20Community:essai?secret=ABC").unwrap();
        assert!(s.starts_with("<svg") && s.contains("<path d=\"M") && s.ends_with("</svg>"));
    }

    #[test]
    fn codes_masques_dans_le_journal() {
        assert_eq!(
            redact("code d'action : NBV83-8TTQN — fichier secrets/action-code"),
            "code d'action : •••••-••••• — fichier secrets/action-code"
        );
        assert_eq!(
            redact("assistant — code ABCDE-FGHJK"),
            "assistant — code •••••-•••••"
        );
        // Pas un code : I, O, 0, 1 hors alphabet ; mot plus long ; minuscules.
        assert_eq!(redact("EXA1A-B0001"), "EXA1A-B0001");
        assert_eq!(redact("XABCDE-FGHJK"), "XABCDE-FGHJK");
        assert_eq!(redact("abcde-fghjk é"), "abcde-fghjk é");
        assert_eq!(redact("é ABCDE-FGHJK."), "é •••••-•••••.");
    }

    /// Le battement part aussitôt, se répète, puis cesse quand la garde est lâchée ; sans
    /// socket systemd, rien n'est lancé.
    #[cfg(unix)]
    #[tokio::test]
    async fn battement_du_chien_de_garde_pendant_une_operation_longue() {
        use std::time::Duration;
        let d = tempfile::tempdir().unwrap();
        let path = d.path().join("notify");
        let sock = tokio::net::UnixDatagram::bind(&path).unwrap();
        let guard =
            WatchdogKeepalive::start_on(Some(path.clone().into()), Duration::from_millis(20));
        let mut buf = [0u8; 64];
        for _ in 0..3 {
            let n = tokio::time::timeout(Duration::from_secs(5), sock.recv(&mut buf))
                .await
                .expect("battement attendu")
                .unwrap();
            assert_eq!(&buf[..n], b"WATCHDOG=1");
        }
        drop(guard);
        // Les battements déjà partis sont vidés ; ensuite, plus rien n'arrive.
        tokio::time::sleep(Duration::from_millis(100)).await;
        while sock.try_recv(&mut buf).is_ok() {}
        assert!(
            tokio::time::timeout(Duration::from_millis(200), sock.recv(&mut buf))
                .await
                .is_err(),
            "plus de battement après la fin de l'opération"
        );
        assert!(WatchdogKeepalive::start_on(None, Duration::from_millis(20))
            .0
            .is_none());
    }

    #[test]
    fn journal_filtre() {
        {
            let mut q = LOGS.lock().unwrap();
            q.clear();
            for (l, m) in [
                ("info", "démarrage"),
                ("warn", "caster EXA1 coupé"),
                ("error", "port absent"),
                ("info", "EXA1 relié"),
            ] {
                q.push_back(json!({"at_utc": "t", "level": l, "target": "station_core::output", "message": m}));
            }
        }
        assert_eq!(logs(10, "warn", "").len(), 2);
        assert_eq!(logs(10, "info", "exa1").len(), 2);
        assert_eq!(logs(1, "info", "")[0]["message"], "EXA1 relié");
        assert!(logs_text().contains("WARN  station_core::output caster EXA1 coupé"));
    }
}

//! Durée de service et cause du dernier redémarrage du programme (11/11/2026, point 9) : montrées
//! dans Système › Machine (et non plus en haut de la page), et rappelées dans Diagnostics quand
//! un redémarrage inattendu a eu lieu dans les dernières 24 h.
//!
//! Au démarrage, la Station lit `etat-programme.json` (dossier d'état) : le démarrage précédent
//! (version, heure) et, s'il a pu l'écrire, la cause de sa sortie (`exit`) : changement de
//! réglage, mise à jour, redémarrage demandé. Sans cause écrite : arrêt sans message — arrêt du
//! service, coupure de courant, plantage ou chien de garde ; si la machine a redémarré depuis,
//! c'est dit. Une version différente signale une mise à jour.

use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::sync::OnceLock;

const FILE: &str = "etat-programme.json";

#[derive(Debug, Clone, Default, Serialize, Deserialize, PartialEq)]
struct Run {
    version: String,
    started_ms: i64,
    #[serde(default)]
    exit_ms: Option<i64>,
    #[serde(default)]
    exit_cause: Option<String>,
}

/// Ce qu'on sait du redémarrage qui a mené au programme en cours.
#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct LastRestart {
    /// `first_start`, `requested`, `update`, `machine_reboot`, `unexpected`.
    pub kind: &'static str,
    /// Explication en clair.
    pub cause: String,
    /// Fin du programme précédent, si connue.
    pub previous_exit_ms: Option<i64>,
    pub previous_version: Option<String>,
}

static PATH: OnceLock<PathBuf> = OnceLock::new();
static LAST: OnceLock<LastRestart> = OnceLock::new();

/// Démarrage de la machine (ms Unix), d'après `/proc/stat` (`btime`).
fn machine_boot_ms() -> Option<i64> {
    let s = std::fs::read_to_string("/proc/stat").ok()?;
    s.lines()
        .find_map(|l| l.strip_prefix("btime "))
        .and_then(|v| v.trim().parse::<i64>().ok())
        .map(|s| s * 1000)
}

/// Classe le redémarrage d'après l'état laissé par le programme précédent.
fn classify(prev: Option<&Run>, version: &str, boot_ms: Option<i64>) -> LastRestart {
    let Some(p) = prev else {
        return LastRestart {
            kind: "first_start",
            cause: "premier démarrage enregistré".into(),
            previous_exit_ms: None,
            previous_version: None,
        };
    };
    let machine = boot_ms.is_some_and(|b| b > p.started_ms);
    let (kind, cause) = if p.version != version {
        ("update", format!("mise à jour ({} → {version})", p.version))
    } else if let Some(c) = &p.exit_cause {
        ("requested", c.clone())
    } else if machine {
        (
            "machine_reboot",
            "la machine a redémarré (coupure de courant, redémarrage demandé ou chien de garde)"
                .into(),
        )
    } else {
        (
            "unexpected",
            "arrêt sans message du programme : arrêt du service, plantage ou chien de garde".into(),
        )
    };
    LastRestart {
        kind,
        cause,
        previous_exit_ms: p.exit_ms,
        previous_version: Some(p.version.clone()),
    }
}

fn write(path: &Path, run: &Run) {
    if let Ok(t) = serde_json::to_vec_pretty(run) {
        let tmp = path.with_extension("json.tmp");
        if std::fs::write(&tmp, t).is_ok() {
            let _ = std::fs::rename(&tmp, path);
        }
    }
}

/// À appeler une fois au démarrage du service.
pub fn start(state_dir: &Path, started_ms: i64) {
    let path = state_dir.join(FILE);
    let prev: Option<Run> = std::fs::read(&path)
        .ok()
        .and_then(|b| serde_json::from_slice(&b).ok());
    let version = env!("CARGO_PKG_VERSION");
    let last = classify(prev.as_ref(), version, machine_boot_ms());
    tracing::info!("démarrage du programme : {}", last.cause);
    let _ = LAST.set(last);
    write(
        &path,
        &Run {
            version: version.into(),
            started_ms,
            exit_ms: None,
            exit_cause: None,
        },
    );
    let _ = PATH.set(path);
}

/// Note la cause de la sortie, puis quitte avec ce code (relance par systemd ou le lanceur).
pub fn exit(code: i32, cause: &str) -> ! {
    if let Some(path) = PATH.get() {
        if let Some(mut run) = std::fs::read(path)
            .ok()
            .and_then(|b| serde_json::from_slice::<Run>(&b).ok())
        {
            run.exit_ms = Some(crate::state::now_ms());
            run.exit_cause = Some(cause.chars().take(200).collect());
            write(path, &run);
        }
    }
    std::process::exit(code)
}

/// Date et heure locales lisibles.
pub fn fmt_ms(ms: i64) -> String {
    horodate::Horodate::from_timestamp_millis(ms)
        .map(|t| t.format_local("%d/%m/%Y à %H:%M"))
        .unwrap_or_else(|| "?".into())
}

/// Pour `/api/system` et les diagnostics.
pub fn view() -> Value {
    json!(LAST.get())
}

/// Redémarrage inattendu récent (24 h) : constat pour Diagnostics › Micro-ordinateur.
pub fn recent_unexpected(started_ms: i64, now_ms: i64) -> Option<&'static LastRestart> {
    LAST.get().filter(|l| {
        matches!(l.kind, "unexpected" | "machine_reboot") && now_ms - started_ms < 86_400_000
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn cause_du_redemarrage() {
        let run = |v: &str, cause: Option<&str>| Run {
            version: v.into(),
            started_ms: 1_000_000,
            exit_ms: cause.map(|_| 2_000_000),
            exit_cause: cause.map(String::from),
        };
        assert_eq!(classify(None, "1.0", None).kind, "first_start");
        let r = classify(Some(&run("0.9", None)), "1.0", None);
        assert_eq!(r.kind, "update");
        assert!(r.cause.contains("0.9 → 1.0"));
        let r = classify(
            Some(&run("1.0", Some("changement de réglage"))),
            "1.0",
            None,
        );
        assert_eq!(
            (r.kind, r.cause.as_str()),
            ("requested", "changement de réglage")
        );
        assert_eq!(
            classify(Some(&run("1.0", None)), "1.0", Some(500_000)).kind,
            "unexpected"
        );
        assert_eq!(
            classify(Some(&run("1.0", None)), "1.0", Some(1_500_000)).kind,
            "machine_reboot"
        );
    }

    #[test]
    fn sortie_notee_puis_relue() {
        let d = tempfile::tempdir().unwrap();
        let path = d.path().join(FILE);
        write(
            &path,
            &Run {
                version: env!("CARGO_PKG_VERSION").into(),
                started_ms: 1,
                exit_ms: None,
                exit_cause: None,
            },
        );
        let mut r: Run = serde_json::from_slice(&std::fs::read(&path).unwrap()).unwrap();
        r.exit_cause = Some("mise à jour du système".into());
        write(&path, &r);
        let back: Run = serde_json::from_slice(&std::fs::read(&path).unwrap()).unwrap();
        assert_eq!(
            classify(Some(&back), env!("CARGO_PKG_VERSION"), None).cause,
            "mise à jour du système"
        );
    }
}

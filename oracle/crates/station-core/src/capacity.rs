//! La machine suffit-elle à ce qu'on lui demande ? (11/11/2026, point 13)
//!
//! Seuils décidés par le propriétaire (repris tels quels dans le manuel et l'aide de la page) :
//! - Station simple (un récepteur, NTRIP + RINEX) : **512 Mo** de mémoire au moins ; **256 Mo**
//!   tolérés avec un avertissement ; en dessous de 256 Mo, critique.
//! - Plusieurs récepteurs ou mode base SSR : **2 Go** au moins ; en dessous, bandeau animé dans
//!   l'onglet État et le mode base SSR ne peut pas être mis en place.
//!
//! Mesures réelles, en plus du modèle : mémoire disponible (moins de 10 % : avertissement, moins de
//! 5 % : critique), charge du processeur (moyenne d'une minute au-delà de 1,5 par cœur :
//! avertissement), retard de traitement des époques (latence du flux au-delà de 2 s :
//! avertissement) et trames perdues par une sortie qui ne suit pas. Rien de ce qui tourne déjà
//! n'est jamais coupé : la Station le dit, c'est tout.

use serde::Serialize;

/// Mémoire minimale d'une station simple (Mio).
pub const SIMPLE_MIN_MB: u64 = 512;
/// Mémoire tolérée avec avertissement pour une station simple (Mio).
pub const SIMPLE_TOLERATED_MB: u64 = 256;
/// Mémoire minimale pour plusieurs récepteurs ou le mode base SSR (Mio).
pub const MULTI_MIN_MB: u64 = 2048;
/// Mémoire disponible sous laquelle on avertit / on alarme (%).
pub const AVAIL_WARN_PCT: f64 = 10.0;
pub const AVAIL_CRIT_PCT: f64 = 5.0;
/// Charge d'une minute par cœur au-delà de laquelle le processeur est saturé.
pub const LOAD_PER_CORE_WARN: f64 = 1.5;
/// Retard de traitement des époques (latence du flux, ms).
pub const LATENCY_WARN_MS: i64 = 2000;

/// La machine et ce qu'on lui demande.
#[derive(Debug, Clone, Default, Serialize, PartialEq)]
pub struct Inputs {
    pub model: Option<String>,
    pub arch: String,
    pub cores: usize,
    pub mem_total_mb: Option<u64>,
    pub mem_available_mb: Option<u64>,
    pub load1: Option<f64>,
    /// Récepteurs branchés (chaînes actives).
    pub receivers: usize,
    /// Mode base SSR en place.
    pub ssr: bool,
    /// Plus grande latence du flux en ce moment (ms).
    pub max_latency_ms: Option<i64>,
    /// Trames perdues par les sorties (cumul).
    pub lagged_frames: u64,
}

/// Verdict.
#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct Verdict {
    /// `ok`, `warning`, `critical`.
    pub level: &'static str,
    pub title: String,
    pub reasons: Vec<String>,
    pub recommendation: Option<String>,
    /// Le mode base SSR peut être mis en place sur cette machine.
    pub ssr_allowed: bool,
    pub machine: Inputs,
}

const RECO: &str = "Orange Pi Zero 3 ou Raspberry Pi 4 (2 Go ou plus) conseillé pour plusieurs récepteurs ou le mode base SSR";

pub fn evaluate(m: &Inputs) -> Verdict {
    let mut level = "ok";
    let mut reasons = Vec::new();
    let mut raise = |l: &'static str, why: String| {
        let rank = |x: &str| match x {
            "critical" => 2,
            "warning" => 1,
            _ => 0,
        };
        if rank(l) > rank(level) {
            level = l;
        }
        reasons.push(why);
    };
    let multi = m.receivers > 1 || m.ssr;
    let need = if m.ssr {
        "le mode base SSR"
    } else {
        "plusieurs récepteurs"
    };
    let ssr_allowed = m.mem_total_mb.is_none_or(|t| t >= MULTI_MIN_MB);
    if let Some(t) = m.mem_total_mb {
        if multi && t < MULTI_MIN_MB {
            raise(
                "critical",
                format!("{t} Mo de mémoire pour {need} : il en faut {MULTI_MIN_MB} au moins"),
            );
        } else if t < SIMPLE_TOLERATED_MB {
            raise("critical", format!("{t} Mo de mémoire : il en faut {SIMPLE_MIN_MB} au moins ({SIMPLE_TOLERATED_MB} tolérés)"));
        } else if t < SIMPLE_MIN_MB {
            raise(
                "warning",
                format!("{t} Mo de mémoire : toléré, {SIMPLE_MIN_MB} Mo conseillés"),
            );
        }
        if let Some(a) = m.mem_available_mb {
            let pct = a as f64 * 100.0 / t.max(1) as f64;
            if pct < AVAIL_CRIT_PCT {
                raise(
                    "critical",
                    format!("mémoire presque épuisée : {a} Mo libres sur {t}"),
                );
            } else if pct < AVAIL_WARN_PCT {
                raise("warning", format!("mémoire libre faible : {a} Mo sur {t}"));
            }
        }
    }
    if let Some(l) = m.load1 {
        let per = l / m.cores.max(1) as f64;
        if per > LOAD_PER_CORE_WARN {
            raise(
                "warning",
                format!(
                    "processeur saturé : charge {l:.1} pour {} cœur(s)",
                    m.cores.max(1)
                ),
            );
        }
    }
    if let Some(ms) = m.max_latency_ms.filter(|ms| *ms > LATENCY_WARN_MS) {
        raise(
            "warning",
            format!(
                "retard de traitement des époques : {:.1} s",
                ms as f64 / 1000.0
            ),
        );
    }
    if m.lagged_frames > 0 {
        raise(
            "warning",
            format!(
                "{} trame(s) perdue(s) : une sortie ne suit pas",
                m.lagged_frames
            ),
        );
    }
    let title = match level {
        "ok" => "La machine suffit".to_string(),
        _ => format!(
            "Machine trop juste{}",
            m.model
                .as_deref()
                .map(|x| format!(" ({x})"))
                .unwrap_or_default()
        ),
    };
    Verdict {
        level,
        title,
        recommendation: (level != "ok" || !ssr_allowed).then(|| RECO.to_string()),
        reasons,
        ssr_allowed,
        machine: m.clone(),
    }
}

fn meminfo(key: &str, text: &str) -> Option<u64> {
    text.lines()
        .find_map(|l| l.strip_prefix(key))
        .and_then(|v| v.trim().trim_end_matches("kB").trim().parse::<u64>().ok())
        .map(|kb| kb / 1024)
}

/// Lit la machine (Linux) ; le reste vient de l'état de la station.
pub fn machine() -> Inputs {
    let mem = std::fs::read_to_string("/proc/meminfo").unwrap_or_default();
    Inputs {
        model: std::fs::read_to_string("/proc/device-tree/model")
            .ok()
            .map(|s| s.trim_end_matches('\0').trim().to_string())
            .filter(|s| !s.is_empty()),
        arch: std::env::consts::ARCH.into(),
        cores: std::thread::available_parallelism()
            .map(|n| n.get())
            .unwrap_or(1),
        mem_total_mb: meminfo("MemTotal:", &mem),
        mem_available_mb: meminfo("MemAvailable:", &mem),
        load1: std::fs::read_to_string("/proc/loadavg")
            .ok()
            .and_then(|s| s.split_whitespace().next()?.parse().ok()),
        ..Default::default()
    }
}

/// Verdict pour l'état courant (`api/status`) : récepteurs actifs, mode SSR, latence, pertes.
pub fn current(snapshot: &serde_json::Value, ssr: bool) -> Verdict {
    let mut m = machine();
    let pipes = snapshot["pipelines"]
        .as_array()
        .cloned()
        .unwrap_or_default();
    let active: Vec<&serde_json::Value> = pipes
        .iter()
        .filter(|p| {
            p["inputs"].as_array().is_some_and(|i| {
                i.iter()
                    .any(|i| !matches!(i["state"].as_str(), Some("absent" | "disabled")))
            })
        })
        .collect();
    m.receivers = active.len();
    m.ssr = ssr;
    m.max_latency_ms = active
        .iter()
        .filter_map(|p| p["obs"]["latency_ms"].as_i64())
        .max();
    m.lagged_frames = active
        .iter()
        .flat_map(|p| p["outputs"].as_array().cloned().unwrap_or_default())
        .filter_map(|o| o["lagged_frames"].as_u64())
        .sum();
    evaluate(&m)
}

static CACHE: std::sync::Mutex<Option<(std::time::Instant, serde_json::Value)>> =
    std::sync::Mutex::new(None);

/// Verdict courant, relu au plus toutes les 10 s (la page interroge l'état toutes les 2 s).
pub fn cached(snapshot: &serde_json::Value) -> serde_json::Value {
    use crate::sync::Recover;
    let mut g = CACHE.recover();
    if let Some((at, v)) = g.as_ref() {
        if at.elapsed() < std::time::Duration::from_secs(10) {
            return v.clone();
        }
    }
    let v = serde_json::to_value(current(snapshot, false)).unwrap_or_default();
    *g = Some((std::time::Instant::now(), v.clone()));
    v
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pi(mb: u64, receivers: usize, ssr: bool) -> Inputs {
        Inputs {
            model: Some("Xunlong Orange Pi Zero LTS".into()),
            arch: "arm".into(),
            cores: 4,
            mem_total_mb: Some(mb),
            mem_available_mb: Some(mb / 2),
            load1: Some(0.5),
            receivers,
            ssr,
            ..Default::default()
        }
    }

    #[test]
    fn seuils_de_memoire_du_proprietaire() {
        // Station simple : 512 Mo suffisent, 256 Mo tolérés avec avertissement, moins : critique.
        assert_eq!(evaluate(&pi(512, 1, false)).level, "ok");
        assert_eq!(evaluate(&pi(256, 1, false)).level, "warning");
        assert_eq!(evaluate(&pi(200, 1, false)).level, "critical");
        // Plusieurs récepteurs ou SSR : 2 Go au moins.
        let v = evaluate(&pi(512, 2, false));
        assert_eq!(v.level, "critical");
        assert!(
            v.reasons[0].contains("plusieurs récepteurs")
                && v.recommendation.unwrap().contains("Raspberry Pi 4")
        );
        assert_eq!(evaluate(&pi(1024, 1, true)).level, "critical");
        assert_eq!(evaluate(&pi(2048, 4, true)).level, "ok");
        // Mode base SSR : pas sous 2 Go, même avec un seul récepteur aujourd'hui.
        assert!(!evaluate(&pi(1024, 1, false)).ssr_allowed);
        assert!(evaluate(&pi(4096, 1, false)).ssr_allowed);
        // Mémoire inconnue (hors Linux) : rien n'est interdit.
        let mut m = pi(0, 1, false);
        m.mem_total_mb = None;
        assert!(evaluate(&m).ssr_allowed && evaluate(&m).level == "ok");
    }

    #[test]
    fn mesures_reelles() {
        let mut m = pi(4096, 1, false);
        m.mem_available_mb = Some(300);
        assert_eq!(evaluate(&m).level, "warning");
        m.mem_available_mb = Some(150);
        assert_eq!(evaluate(&m).level, "critical");
        let mut m = pi(4096, 1, false);
        m.load1 = Some(6.5);
        assert!(evaluate(&m).reasons[0].contains("processeur saturé"));
        let mut m = pi(4096, 1, false);
        m.max_latency_ms = Some(3500);
        assert!(evaluate(&m).reasons[0].contains("3.5 s"));
        let mut m = pi(4096, 1, false);
        m.lagged_frames = 12;
        assert_eq!(evaluate(&m).level, "warning");
        assert_eq!(
            meminfo("MemTotal:", "MemTotal:  509732 kB\nMemAvailable: 1000 kB"),
            Some(497)
        );
    }
}

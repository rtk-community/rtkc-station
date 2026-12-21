//! Surveillance (lot S2 bis de l'audit RTKBase) : le micro-ordinateur et les flux, toutes les
//! 10 s, avec 24 h d'historique en mémoire et des alertes.
//!
//! - Machine : processeur (charge, %, fréquence), température, mémoire et échange, disque du
//!   dossier de configuration, réseau par interface, durée de fonctionnement, modèle, état
//!   d'alimentation du Raspberry Pi (sous-tension, limitation, lu dans `get_throttled` du
//!   firmware, sans commande), synchronisation de l'horloge (`adjtimex`), mémoire de la station.
//! - Flux : par chaîne, entrée active (octets/s, trames/s, âge de la dernière trame, erreurs
//!   CRC), satellites, latence ; par sortie, octets/s, état, reconnexions.
//! - Alertes : levées et résolues avec hystérésis, journal des 200 derniers changements, écrites
//!   dans le journal de la station.
//!
//! Rien n'est envoyé ailleurs : `GET /api/monitor` et `GET /api/monitor/history` seulement.

use crate::sync::Recover;
use std::collections::{BTreeMap, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use serde::Serialize;
use serde_json::{json, Value};

use crate::state::{now_ms, Shared};

/// Pas d'échantillonnage.
pub const STEP_S: u64 = 10;
/// Historique gardé : 24 h.
pub const HISTORY: usize = (24 * 3600 / STEP_S) as usize;

// ---------------------------------------------------------------------------------------------
// Machine

/// Compteurs cumulés lus à chaque pas (pour les débits et le % processeur).
#[derive(Debug, Clone, Default)]
pub struct Counters {
    pub cpu_busy: u64,
    pub cpu_total: u64,
    /// Octets reçus et envoyés par interface (hors boucle locale).
    pub net: BTreeMap<String, (u64, u64)>,
}

#[derive(Debug, Clone, Serialize, Default)]
pub struct Host {
    pub hostname: String,
    pub model: String,
    pub kernel: String,
    pub cpus: usize,
    pub cpu_pct: Option<f32>,
    pub load: [f32; 3],
    pub cpu_freq_mhz: Option<f32>,
    pub temp_c: Option<f32>,
    pub mem_total_mb: Option<f32>,
    pub mem_used_pct: Option<f32>,
    pub swap_used_pct: Option<f32>,
    pub disk_path: String,
    pub disk_total_gb: Option<f32>,
    pub disk_used_pct: Option<f32>,
    pub uptime_s: Option<u64>,
    /// Débits par interface (octets/s), et totaux.
    pub net: Vec<NetIf>,
    /// Mot `get_throttled` du firmware du Raspberry Pi, et son décodage.
    pub throttled: Option<u32>,
    pub power: Vec<&'static str>,
    /// L'alimentation est mesurable : mot `get_throttled` ou capteur `rpi_volt` lisible.
    pub power_measured: bool,
    /// Horloge synchronisée (NTP ou autre) selon le noyau ; `None` si inconnu.
    pub clock_synced: Option<bool>,
    /// Mémoire résidente de la station (Mo).
    pub station_rss_mb: Option<f32>,
}

#[derive(Debug, Clone, Serialize, Default)]
pub struct NetIf {
    pub name: String,
    pub rx_bps: f32,
    pub tx_bps: f32,
    pub rx_bytes: u64,
    pub tx_bytes: u64,
}

/// Lecture de `/proc/stat` : (occupé, total) en jiffies, et nombre de processeurs.
pub fn parse_stat(s: &str) -> Option<(u64, u64, usize)> {
    let first = s.lines().next()?;
    let v: Vec<u64> = first
        .split_whitespace()
        .skip(1)
        .filter_map(|x| x.parse().ok())
        .collect();
    if v.len() < 4 {
        return None;
    }
    // user nice system idle iowait irq softirq steal (guest déjà compté dans user).
    let total: u64 = v.iter().take(8).sum();
    let idle = v[3] + v.get(4).copied().unwrap_or(0);
    let cpus = s
        .lines()
        .filter(|l| l.starts_with("cpu") && l.as_bytes().get(3).is_some_and(u8::is_ascii_digit))
        .count();
    Some((total - idle, total, cpus.max(1)))
}

/// Lecture de `/proc/meminfo` : (total Mo, % utilisé, % d'échange utilisé).
pub fn parse_meminfo(s: &str) -> (Option<f32>, Option<f32>, Option<f32>) {
    let get = |k: &str| -> Option<f64> {
        s.lines()
            .find(|l| l.starts_with(k))?
            .split_whitespace()
            .nth(1)?
            .parse()
            .ok()
    };
    let (t, a) = (get("MemTotal:"), get("MemAvailable:"));
    let used = match (t, a) {
        (Some(t), Some(a)) if t > 0.0 => Some(((t - a) / t * 100.0) as f32),
        _ => None,
    };
    let swap = match (get("SwapTotal:"), get("SwapFree:")) {
        (Some(t), Some(f)) if t > 0.0 => Some(((t - f) / t * 100.0) as f32),
        (Some(_), Some(_)) => Some(0.0),
        _ => None,
    };
    (t.map(|t| (t / 1024.0) as f32), used, swap)
}

/// Lecture de `/proc/net/dev` : octets reçus et envoyés par interface, hors `lo`.
pub fn parse_net_dev(s: &str) -> BTreeMap<String, (u64, u64)> {
    let mut out = BTreeMap::new();
    for l in s.lines().skip(2) {
        let Some((name, rest)) = l.split_once(':') else {
            continue;
        };
        let name = name.trim();
        if name == "lo" {
            continue;
        }
        let v: Vec<u64> = rest
            .split_whitespace()
            .filter_map(|x| x.parse().ok())
            .collect();
        // Interfaces jamais utilisées (ifb, tunnels inertes) écartées.
        if v.len() >= 9 && (v[0] > 0 || v[8] > 0) {
            out.insert(name.to_string(), (v[0], v[8]));
        }
    }
    out
}

/// Décodage du mot `get_throttled` du firmware du Raspberry Pi.
pub fn decode_throttled(w: u32) -> Vec<&'static str> {
    const BITS: &[(u32, &str)] = &[
        (0x1, "under_voltage"),
        (0x2, "freq_capped"),
        (0x4, "throttled"),
        (0x8, "soft_temp_limit"),
        (0x10000, "under_voltage_occurred"),
        (0x20000, "freq_capped_occurred"),
        (0x40000, "throttled_occurred"),
        (0x80000, "soft_temp_limit_occurred"),
    ];
    BITS.iter()
        .filter(|(b, _)| w & b != 0)
        .map(|(_, n)| *n)
        .collect()
}

fn read(p: impl AsRef<Path>) -> Option<String> {
    std::fs::read_to_string(p).ok()
}

/// Température du processeur : la zone « cpu-thermal » (Raspberry Pi) ou « x86_pkg_temp », sinon
/// la plus chaude.
fn temperature() -> Option<f32> {
    let mut best: Option<(bool, f32)> = None;
    let rd = std::fs::read_dir("/sys/class/thermal").ok()?;
    for e in rd.flatten() {
        let n = e.file_name().to_string_lossy().to_string();
        if !n.starts_with("thermal_zone") {
            continue;
        }
        let Some(t) = read(e.path().join("temp")).and_then(|s| s.trim().parse::<f32>().ok()) else {
            continue;
        };
        let t = t / 1000.0;
        let kind = read(e.path().join("type")).unwrap_or_default();
        let preferred = matches!(kind.trim(), "cpu-thermal" | "x86_pkg_temp" | "soc_thermal");
        best = match best {
            Some((true, _)) if !preferred => best,
            Some((p, b)) if p == preferred && b >= t => best,
            _ => Some((preferred, t)),
        };
    }
    best.map(|(_, t)| t)
}

fn model() -> String {
    read("/proc/device-tree/model")
        .or_else(|| read("/sys/firmware/devicetree/base/model"))
        .or_else(|| read("/sys/class/dmi/id/product_name"))
        .map(|s| s.trim_matches(['\0', '\n', ' ']).to_string())
        .unwrap_or_default()
}

/// Mot `get_throttled` du firmware : `/sys/devices/platform/soc/soc:firmware/get_throttled`
/// (Pi 4 sous Raspberry Pi OS) ou ailleurs sous `/sys/devices/platform` selon le noyau (Pi 5 :
/// `soc@107c000000/…:firmware/`). Absent sous bien des noyaux Armbian.
fn throttled() -> Option<u32> {
    let mut paths = vec![std::path::PathBuf::from(
        "/sys/devices/platform/soc/soc:firmware/get_throttled",
    )];
    for e in std::fs::read_dir("/sys/devices/platform")
        .into_iter()
        .flatten()
        .flatten()
    {
        for f in std::fs::read_dir(e.path()).into_iter().flatten().flatten() {
            if f.file_name().to_string_lossy().ends_with("firmware") {
                paths.push(f.path().join("get_throttled"));
            }
        }
    }
    paths.iter().find_map(|p| {
        let s = read(p)?;
        u32::from_str_radix(s.trim().trim_start_matches("0x"), 16).ok()
    })
}

/// Alarme de sous-tension du capteur `rpi_volt` (hwmon), quand le noyau l'expose.
pub fn under_voltage_alarm() -> Option<bool> {
    for e in std::fs::read_dir("/sys/class/hwmon").ok()?.flatten() {
        if read(e.path().join("name")).as_deref().map(str::trim) == Some("rpi_volt") {
            return read(e.path().join("in0_lcrit_alarm")).map(|s| s.trim() == "1");
        }
    }
    None
}

#[cfg(target_os = "linux")]
fn disk(path: &Path) -> Option<(f32, f32)> {
    use std::os::unix::ffi::OsStrExt;
    let c = std::ffi::CString::new(path.as_os_str().as_bytes()).ok()?;
    let mut st: libc::statvfs = unsafe { std::mem::zeroed() };
    // SAFETY : chemin terminé par NUL, structure possédée et initialisée à zéro.
    if unsafe { libc::statvfs(c.as_ptr(), &mut st) } != 0 {
        return None;
    }
    let bs = st.f_frsize as f64;
    let total = st.f_blocks as f64 * bs;
    let avail = st.f_bavail as f64 * bs;
    let free = st.f_bfree as f64 * bs;
    if total <= 0.0 {
        return None;
    }
    // Comme `df` : utilisé / (utilisé + disponible), la réserve de root mise à part.
    let used = total - free;
    Some(((total / 1e9) as f32, (used / (used + avail) * 100.0) as f32))
}

#[cfg(not(target_os = "linux"))]
fn disk(_: &Path) -> Option<(f32, f32)> {
    None
}

#[cfg(target_os = "linux")]
fn clock_synced() -> Option<bool> {
    let mut t: libc::timex = unsafe { std::mem::zeroed() };
    // SAFETY : `modes` à 0 : lecture seule de l'état de l'horloge du noyau.
    let r = unsafe { libc::adjtimex(&mut t) };
    if r < 0 {
        return None;
    }
    Some(r != libc::TIME_ERROR && (t.status & libc::STA_UNSYNC) == 0)
}

#[cfg(not(target_os = "linux"))]
fn clock_synced() -> Option<bool> {
    None
}

fn rss_mb() -> Option<f32> {
    let s = read("/proc/self/status")?;
    let kb: f32 = s
        .lines()
        .find(|l| l.starts_with("VmRSS:"))?
        .split_whitespace()
        .nth(1)?
        .parse()
        .ok()?;
    Some(kb / 1024.0)
}

/// Relève la machine ; `prev` sert aux débits et au % processeur (rien au premier pas).
pub fn sample_host(base: &Path, prev: Option<&Counters>, dt_s: f64) -> (Host, Counters) {
    let mut h = Host {
        hostname: read("/proc/sys/kernel/hostname")
            .map(|s| s.trim().to_string())
            .unwrap_or_default(),
        model: model(),
        kernel: read("/proc/sys/kernel/osrelease")
            .map(|s| s.trim().to_string())
            .unwrap_or_default(),
        disk_path: base.display().to_string(),
        ..Default::default()
    };
    let mut c = Counters::default();
    if let Some((busy, total, cpus)) = read("/proc/stat").as_deref().and_then(parse_stat) {
        h.cpus = cpus;
        c.cpu_busy = busy;
        c.cpu_total = total;
        if let Some(p) = prev {
            let dt = total.saturating_sub(p.cpu_total);
            if dt > 0 {
                h.cpu_pct = Some(busy.saturating_sub(p.cpu_busy) as f32 / dt as f32 * 100.0);
            }
        }
    }
    if let Some(l) = read("/proc/loadavg") {
        let v: Vec<f32> = l
            .split_whitespace()
            .take(3)
            .filter_map(|x| x.parse().ok())
            .collect();
        if v.len() == 3 {
            h.load = [v[0], v[1], v[2]];
        }
    }
    h.cpu_freq_mhz = read("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq")
        .and_then(|s| s.trim().parse::<f32>().ok())
        .map(|k| k / 1000.0);
    h.temp_c = temperature();
    if let Some(m) = read("/proc/meminfo") {
        (h.mem_total_mb, h.mem_used_pct, h.swap_used_pct) = parse_meminfo(&m);
    }
    if let Some((t, u)) = disk(base) {
        h.disk_total_gb = Some(t);
        h.disk_used_pct = Some(u);
    }
    h.uptime_s = read("/proc/uptime")
        .and_then(|s| s.split_whitespace().next()?.parse::<f64>().ok())
        .map(|v| v as u64);
    c.net = read("/proc/net/dev")
        .map(|s| parse_net_dev(&s))
        .unwrap_or_default();
    for (name, (rx, tx)) in &c.net {
        let (rx_bps, tx_bps) = match prev.and_then(|p| p.net.get(name)) {
            Some((prx, ptx)) if dt_s > 0.0 => (
                (rx.saturating_sub(*prx) as f64 / dt_s) as f32,
                (tx.saturating_sub(*ptx) as f64 / dt_s) as f32,
            ),
            _ => (0.0, 0.0),
        };
        h.net.push(NetIf {
            name: name.clone(),
            rx_bps,
            tx_bps,
            rx_bytes: *rx,
            tx_bytes: *tx,
        });
    }
    h.throttled = throttled();
    h.power = h.throttled.map(decode_throttled).unwrap_or_default();
    let alarm = under_voltage_alarm();
    if alarm == Some(true) && !h.power.contains(&"under_voltage") {
        h.power.push("under_voltage");
    }
    h.power_measured = h.throttled.is_some() || alarm.is_some();
    h.clock_synced = clock_synced();
    h.station_rss_mb = rss_mb();
    (h, c)
}

// ---------------------------------------------------------------------------------------------
// Flux

#[derive(Debug, Clone, Serialize, Default)]
pub struct PipeNow {
    pub id: String,
    /// Chaîne suspendue (`enabled = false`) : ni lecture ni alerte.
    pub suspended: bool,
    /// Récepteur débranché : en attente de son retour, sans alerte.
    pub unplugged: bool,
    pub active_input: Option<usize>,
    pub input_label: Option<String>,
    pub input_state: Option<&'static str>,
    pub in_bps: f32,
    pub in_fps: f32,
    pub last_frame_age_s: Option<f32>,
    pub crc_errors_step: u64,
    pub satellites: usize,
    pub latency_ms: Option<i64>,
    /// Écart entre la position fixe du récepteur et la position déclarée (m).
    pub receiver_offset_m: Option<f64>,
    /// État matériel publié par le récepteur actif (moins de 2 min), et si son antenne a déjà
    /// tiré du courant depuis le démarrage.
    pub rx_health: Option<gnss_engine::rxhealth::RxHealth>,
    pub antenna_seen_ok: bool,
    pub outputs: Vec<OutNow>,
}

#[derive(Debug, Clone, Serialize, Default)]
pub struct OutNow {
    /// `ntrip`, `tcp_server`, `file` ou `rinex` (tiré du libellé de la sortie).
    pub kind: &'static str,
    pub label: String,
    pub name: Option<String>,
    pub state: &'static str,
    pub bps: f32,
    /// Octets envoyés (casters, serveur, RTCM brut : cumul ; RINEX : taille du fichier en cours).
    pub bytes: u64,
    pub reconnects_step: u64,
    pub connected_for_s: Option<f32>,
    pub last_error: Option<String>,
}

/// Cumuls d'un pas à l'autre, par chaîne : (octets entrée, trames entrée, CRC, octets et
/// sessions de chaque sortie).
#[derive(Debug, Clone, Default)]
struct PipeCounters {
    in_bytes: u64,
    in_frames: u64,
    crc: u64,
    out: Vec<(u64, u64)>,
}

fn kind_of(label: &str) -> &'static str {
    if label.starts_with("ntrip") {
        "ntrip"
    } else if label.starts_with("serveur tcp") {
        "tcp_server"
    } else if label.starts_with("caster local") {
        "ntrip_caster"
    } else if label.starts_with("série") {
        "serial"
    } else if label.starts_with("rinex") {
        "rinex"
    } else {
        "file"
    }
}

fn sample_pipes(
    shared: &Shared,
    prev: &[PipeCounters],
    dt_s: f64,
    now: i64,
) -> (Vec<PipeNow>, Vec<PipeCounters>) {
    let mut out = Vec::new();
    let mut counters = Vec::new();
    for (k, h) in shared.pipelines.iter().enumerate() {
        let p = h.recover().clone();
        let pc = prev.get(k);
        let inp = p.active_input.and_then(|i| p.inputs.get(i));
        // Débits : toutes les entrées de la chaîne (une bascule ne fait pas de pic).
        let in_bytes: u64 = p.inputs.iter().map(|i| i.bytes).sum();
        let in_frames: u64 = p.inputs.iter().map(|i| i.frames).sum();
        let crc: u64 = p.inputs.iter().map(|i| i.crc_errors).sum();
        let rate = |now: u64, before: Option<u64>| -> f32 {
            match before {
                Some(b) if dt_s > 0.0 => (now.saturating_sub(b) as f64 / dt_s) as f32,
                _ => 0.0,
            }
        };
        let last = p.inputs.iter().filter_map(|i| i.last_frame_ms).max();
        let mut pn = PipeNow {
            suspended: !p.inputs.is_empty() && p.inputs.iter().all(|i| i.state == "disabled"),
            unplugged: crate::state::unplugged(&p),
            id: p.id.clone(),
            active_input: p.active_input,
            input_label: inp.map(|i| i.label.clone()),
            input_state: inp.map(|i| i.state),
            in_bps: rate(in_bytes, pc.map(|c| c.in_bytes)),
            in_fps: rate(in_frames, pc.map(|c| c.in_frames)),
            last_frame_age_s: last.map(|t| (now - t) as f32 / 1000.0),
            crc_errors_step: pc.map(|c| crc.saturating_sub(c.crc)).unwrap_or(0),
            satellites: p.obs.satellites.values().sum(),
            latency_ms: p.obs.latency_ms,
            receiver_offset_m: p.obs.receiver_offset_m,
            rx_health: inp
                .filter(|i| i.rx_health_ms.is_some_and(|t| now - t < RX_HEALTH_FRESH_MS))
                .and_then(|i| i.rx_health),
            antenna_seen_ok: inp.is_some_and(|i| i.antenna_seen_ok),
            outputs: vec![],
        };
        let mut oc = Vec::new();
        for (j, o) in p.outputs.iter().enumerate() {
            let before = pc.and_then(|c| c.out.get(j));
            pn.outputs.push(OutNow {
                kind: kind_of(&o.label),
                bytes: o.bytes_sent,
                label: o.label.clone(),
                name: o.name.clone(),
                state: o.state,
                bps: rate(o.bytes_sent, before.map(|b| b.0)),
                reconnects_step: before.map(|b| o.sessions.saturating_sub(b.1)).unwrap_or(0),
                connected_for_s: o.connected_since_ms.map(|t| (now - t) as f32 / 1000.0),
                last_error: o.last_error.clone(),
            });
            oc.push((o.bytes_sent, o.sessions));
        }
        out.push(pn);
        counters.push(PipeCounters {
            in_bytes,
            in_frames,
            crc,
            out: oc,
        });
    }
    (out, counters)
}

// ---------------------------------------------------------------------------------------------
// Alertes

#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct Alert {
    /// Clé stable : `temp`, `power:under_voltage`, `disk`, `input:<chaîne>`, `output:<chaîne>:<n>`…
    pub key: String,
    /// `warning` ou `critical`.
    pub level: &'static str,
    pub message: String,
    pub since_ms: i64,
}

/// Âge au-delà duquel l'état matériel publié par le récepteur n'est plus pris en compte (ms).
pub const RX_HEALTH_FRESH_MS: i64 = 120_000;

/// Température du récepteur : avertissement, puis alerte critique (°C ; modules donnés jusqu'à
/// 85 °C).
pub const RX_TEMP_WARN_C: f64 = 75.0;
pub const RX_TEMP_CRIT_C: f64 = 85.0;

/// Conditions tirées de l'état matériel publié par le récepteur d'une chaîne.
fn rx_conditions(p: &PipeNow, was: &dyn Fn(&str) -> bool) -> Vec<(String, &'static str, String)> {
    use gnss_engine::rxhealth::Antenna;
    let mut v = Vec::new();
    let Some(h) = p.rx_health else {
        return v;
    };
    let id = &p.id;
    match h.antenna {
        Antenna::Short => v.push((
            format!("rx:{id}:antenna"),
            "critical",
            format!("chaîne {id} : le récepteur signale un court-circuit ou une surintensité sur l'antenne (câble écrasé, connecteur humide, antenne en panne)"),
        )),
        Antenna::Open => v.push((
            format!("rx:{id}:antenna"),
            "critical",
            format!("chaîne {id} : le récepteur voit l'antenne en circuit ouvert (câble coupé ou débranché)"),
        )),
        Antenna::NoCurrent if p.antenna_seen_ok => v.push((
            format!("rx:{id}:antenna"),
            "critical",
            format!("chaîne {id} : l'antenne ne tire plus de courant alors qu'elle en tirait (câble coupé ou débranché ?)"),
        )),
        _ => {}
    }
    if let Some(t) = h.temperature_c {
        let key = format!("rx:{id}:temp");
        let warn = if was(&key) {
            RX_TEMP_WARN_C - 3.0
        } else {
            RX_TEMP_WARN_C
        };
        if t >= RX_TEMP_CRIT_C {
            v.push((key, "critical", format!("chaîne {id} : récepteur à {t:.0} °C, à la limite de fonctionnement : ombrer ou aérer le boîtier")));
        } else if t >= warn {
            v.push((
                key,
                "warning",
                format!("chaîne {id} : récepteur à {t:.0} °C"),
            ));
        }
    }
    if h.cpu_overload {
        v.push((
            format!("rx:{id}:cpu"),
            "warning",
            format!("chaîne {id} : processeur du récepteur surchargé (époques perdues possibles : trop de messages ou de signaux)"),
        ));
    }
    if h.jamming == Some(3) {
        v.push((
            format!("rx:{id}:jam"),
            "warning",
            format!("chaîne {id} : le récepteur signale un brouillage"),
        ));
    }
    v
}

/// Écart toléré entre la position fixe du récepteur et la position déclarée (m) : au-delà, l'un
/// des deux est faux (antenne déplacée, récepteur reconfiguré, coordonnée mal saisie).
pub const POSITION_OFFSET_M: f64 = 0.30;

/// Conditions du moment (avant hystérésis) : (clé, niveau, message).
pub fn conditions(
    h: &Host,
    pipes: &[PipeNow],
    active: &[Alert],
) -> Vec<(String, &'static str, String)> {
    let mut v = Vec::new();
    let was = |k: &str| active.iter().any(|a| a.key == k);
    if let Some(t) = h.temp_c {
        // Hystérésis : levée à 80 °C, retombée sous 77 °C.
        let lim = if was("temp") { 77.0 } else { 80.0 };
        if t >= 85.0 {
            v.push((
                "temp".into(),
                "critical",
                format!("processeur à {t:.0} °C : le Pi va se brider ; aérer le boîtier"),
            ));
        } else if t >= lim {
            v.push(("temp".into(), "warning", format!("processeur à {t:.0} °C")));
        }
    }
    for p in &h.power {
        let (level, msg) = match *p {
            "under_voltage" => ("critical", "sous-tension en ce moment : alimentation ou câble insuffisants (5,1 V, 3 A conseillés)"),
            "throttled" => ("warning", "processeur bridé en ce moment"),
            "freq_capped" => ("warning", "fréquence du processeur plafonnée"),
            "soft_temp_limit" => ("warning", "limite de température douce atteinte"),
            "under_voltage_occurred" => ("warning", "une sous-tension a eu lieu depuis le démarrage"),
            _ => continue,
        };
        v.push((format!("power:{p}"), level, msg.to_string()));
    }
    if let Some(d) = h.disk_used_pct {
        let lim = if was("disk") { 88.0 } else { 90.0 };
        if d >= 97.0 {
            v.push((
                "disk".into(),
                "critical",
                format!("disque plein à {d:.0} % : enregistrements et journaux vont échouer"),
            ));
        } else if d >= lim {
            v.push((
                "disk".into(),
                "warning",
                format!("disque rempli à {d:.0} %"),
            ));
        }
    }
    if let Some(m) = h.mem_used_pct {
        if m >= if was("mem") { 88.0 } else { 92.0 } {
            v.push((
                "mem".into(),
                "warning",
                format!("mémoire utilisée à {m:.0} %"),
            ));
        }
    }
    if h.cpus > 0 && h.load[1] > 2.0 * h.cpus as f32 {
        v.push((
            "load".into(),
            "warning",
            format!(
                "charge de {:.1} sur 5 min pour {} processeur(s)",
                h.load[1], h.cpus
            ),
        ));
    }
    if h.clock_synced == Some(false) {
        v.push(("clock".into(), "warning", "horloge du système non synchronisée (NTP) : horodatage des journaux et des fichiers douteux".into()));
    }
    // Contrôle de position de l'antenne par la station (mouvement brusque, écart durable).
    if !cfg!(test) {
        v.extend(crate::pilier::conditions());
    }
    for p in pipes {
        if p.suspended || p.unplugged {
            continue;
        }
        if p.input_state == Some("maintenance") {
            v.push((
                format!("input:{}", p.id),
                "warning",
                format!(
                    "chaîne {} : récepteur en maintenance (lecture suspendue)",
                    p.id
                ),
            ));
            continue;
        }
        match p.last_frame_age_s {
            None => v.push((
                format!("input:{}", p.id),
                "critical",
                format!("chaîne {} : aucune donnée reçue du récepteur", p.id),
            )),
            Some(a) if a > 30.0 => v.push((
                format!("input:{}", p.id),
                "critical",
                format!("chaîne {} : récepteur muet depuis {a:.0} s", p.id),
            )),
            _ => {}
        }
        if p.crc_errors_step > 0 {
            v.push((
                format!("crc:{}", p.id),
                "warning",
                format!(
                    "chaîne {} : {} trame(s) corrompue(s) en {STEP_S} s (câble, vitesse du port)",
                    p.id, p.crc_errors_step
                ),
            ));
        }
        v.extend(rx_conditions(p, &was));
        if let Some(d) = p.receiver_offset_m {
            if d > POSITION_OFFSET_M {
                v.push((
                    format!("position:{}", p.id),
                    "warning",
                    format!(
                        "chaîne {} : la position fixe du récepteur est à {d:.2} m de la position déclarée (récepteur à remettre sur la position de la station, ou coordonnée déclarée à vérifier) ; le flux porte la position déclarée",
                        p.id
                    ),
                ));
            }
        }
        if let Some(l) = p.latency_ms {
            if l > 3000 {
                v.push((
                    format!("latency:{}", p.id),
                    "warning",
                    format!("chaîne {} : latence de {:.1} s", p.id, l as f64 / 1000.0),
                ));
            }
        }
        for (k, o) in p.outputs.iter().enumerate() {
            let key = format!("output:{}:{k}", p.id);
            let who = o.name.clone().unwrap_or_else(|| o.label.clone());
            match o.state {
                "auth_refused" => v.push((
                    key,
                    "critical",
                    format!("{who} : mot de passe refusé par le caster"),
                )),
                "not_found" => v.push((
                    key,
                    "critical",
                    format!("{who} : point de montage inconnu du caster"),
                )),
                "error" => v.push((
                    key,
                    "critical",
                    format!(
                        "{who} : {}",
                        o.last_error.clone().unwrap_or_else(|| "erreur".into())
                    ),
                )),
                "retry" | "conflict" => v.push((
                    key,
                    "warning",
                    format!(
                        "{who} : liaison coupée, nouvel essai{}",
                        o.last_error
                            .as_ref()
                            .map(|e| format!(" ({e})"))
                            .unwrap_or_default()
                    ),
                )),
                _ => {}
            }
        }
    }
    v
}

/// Applique les conditions : nouvelles alertes levées, disparues résolues ; rend les changements
/// (événements du journal).
pub fn update_alerts(
    active: &mut Vec<Alert>,
    now_conds: Vec<(String, &'static str, String)>,
    now: i64,
) -> Vec<Value> {
    let mut events = Vec::new();
    let at = horodate::Horodate::from_timestamp_millis(now)
        .unwrap_or_default()
        .to_rfc3339_secs();
    active.retain(|a| {
        let keep = now_conds.iter().any(|(k, _, _)| *k == a.key);
        if !keep {
            events.push(json!({"at_utc": at, "event": "resolved", "key": a.key, "level": a.level, "message": a.message}));
        }
        keep
    });
    for (key, level, message) in now_conds {
        match active.iter_mut().find(|a| a.key == key) {
            Some(a) => {
                if a.level != level {
                    events.push(json!({"at_utc": at, "event": "changed", "key": key, "level": level, "message": message}));
                    a.level = level;
                }
                a.message = message;
            }
            None => {
                events.push(json!({"at_utc": at, "event": "raised", "key": key, "level": level, "message": message}));
                active.push(Alert {
                    key,
                    level,
                    message,
                    since_ms: now,
                });
            }
        }
    }
    events
}

// ---------------------------------------------------------------------------------------------
// Historique

/// Un pas d'historique (valeurs compactes).
#[derive(Debug, Clone, Serialize)]
pub struct Sample {
    pub t: i64,
    pub cpu: Option<f32>,
    pub temp: Option<f32>,
    pub mem: Option<f32>,
    pub disk: Option<f32>,
    pub load1: f32,
    pub rx_bps: f32,
    pub tx_bps: f32,
    pub pipes: Vec<PipeSample>,
}

#[derive(Debug, Clone, Serialize)]
pub struct PipeSample {
    pub in_bps: f32,
    pub sats: u16,
    pub latency_ms: Option<i32>,
    pub out_bps: Vec<f32>,
    /// Sortie en service (reliée, à l'écoute, en écriture) à ce pas.
    pub out_ok: Vec<bool>,
}

#[derive(Default)]
pub struct State {
    pub host: Option<Host>,
    pub pipes: Vec<PipeNow>,
    pub alerts: Vec<Alert>,
    pub events: VecDeque<Value>,
    pub history: VecDeque<Sample>,
    /// Identifiants et libellés des sorties, pour lire l'historique.
    pub layout: Vec<(String, Vec<String>)>,
}

pub type Handle = Arc<Mutex<State>>;

/// État partagé de la surveillance (une seule station par processus).
pub static STATE: std::sync::LazyLock<Handle> = std::sync::LazyLock::new(Handle::default);

fn ok_state(s: &str) -> bool {
    matches!(s, "connected" | "listening" | "writing")
}

/// Une itération : relevés, alertes, historique.
fn tick(
    shared: &Shared,
    base: &Path,
    st: &Handle,
    prev_host: &mut Option<(Counters, std::time::Instant)>,
    prev_pipes: &mut Vec<PipeCounters>,
) {
    let now_i = std::time::Instant::now();
    let dt = prev_host
        .as_ref()
        .map(|(_, t)| now_i.duration_since(*t).as_secs_f64())
        .unwrap_or(0.0);
    let (host, c) = sample_host(base, prev_host.as_ref().map(|(c, _)| c), dt);
    *prev_host = Some((c, now_i));
    let now = now_ms();
    let (pipes, pc) = sample_pipes(shared, prev_pipes, dt, now);
    let first = prev_pipes.is_empty() && dt == 0.0;
    *prev_pipes = pc;
    let mut s = st.recover();
    // Premier pas : pas encore de débit ; les alertes de flux attendent le démarrage (30 s).
    let conds = if first || now - shared.started_ms < 30_000 {
        conditions(&host, &[], &s.alerts)
            .into_iter()
            .filter(|(k, _, _)| !k.starts_with("input:") && !k.starts_with("output:"))
            .collect()
    } else {
        conditions(&host, &pipes, &s.alerts)
    };
    let events = update_alerts(&mut s.alerts, conds, now);
    for e in events {
        match e["event"].as_str() {
            Some("resolved") => tracing::info!(
                "[surveillance] résolu : {}",
                e["message"].as_str().unwrap_or("")
            ),
            _ => tracing::warn!(
                "[surveillance] {} : {}",
                e["level"].as_str().unwrap_or(""),
                e["message"].as_str().unwrap_or("")
            ),
        }
        crate::notify::alert_event(&e);
        if s.events.len() >= 200 {
            s.events.pop_front();
        }
        s.events.push_back(e);
    }
    // Chien de garde systemd : la boucle vit, et l'état en une ligne (`systemctl status`).
    crate::system::sd_notify("WATCHDOG=1");
    crate::system::sd_notify(&format!(
        "STATUS={} chaîne(s), {} alerte(s){}",
        pipes.len(),
        s.alerts.len(),
        s.alerts
            .iter()
            .find(|a| a.level == "critical")
            .or(s.alerts.first())
            .map(|a| format!(" — {}", a.message.chars().take(80).collect::<String>()))
            .unwrap_or_default()
    ));
    if !first {
        let (rx, tx) = host
            .net
            .iter()
            .fold((0.0, 0.0), |(r, t), n| (r + n.rx_bps, t + n.tx_bps));
        let sample = Sample {
            t: now,
            cpu: host.cpu_pct,
            temp: host.temp_c,
            mem: host.mem_used_pct,
            disk: host.disk_used_pct,
            load1: host.load[0],
            rx_bps: rx,
            tx_bps: tx,
            pipes: pipes
                .iter()
                .map(|p| PipeSample {
                    in_bps: p.in_bps,
                    sats: p.satellites.min(u16::MAX as usize) as u16,
                    latency_ms: p.latency_ms.map(|l| l.clamp(-1_000_000, 1_000_000) as i32),
                    out_bps: p.outputs.iter().map(|o| o.bps).collect(),
                    out_ok: p.outputs.iter().map(|o| ok_state(o.state)).collect(),
                })
                .collect(),
        };
        if s.history.len() >= HISTORY {
            s.history.pop_front();
        }
        s.history.push_back(sample);
    }
    s.layout = pipes
        .iter()
        .map(|p| {
            (
                p.id.clone(),
                p.outputs
                    .iter()
                    .map(|o| o.name.clone().unwrap_or_else(|| o.label.clone()))
                    .collect(),
            )
        })
        .collect();
    s.host = Some(host);
    s.pipes = pipes;
}

/// Tâche de surveillance : un relevé tout de suite (base des débits), puis toutes les 10 s.
pub async fn run(shared: Arc<Shared>, base: PathBuf) {
    let st = STATE.clone();
    let mut prev_host = None;
    let mut prev_pipes = Vec::new();
    let mut iv = tokio::time::interval(Duration::from_secs(STEP_S));
    iv.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
    loop {
        iv.tick().await;
        tick(&shared, &base, &st, &mut prev_host, &mut prev_pipes);
    }
}

/// État du moment pour `GET /api/monitor`.
pub fn current() -> Value {
    let s = STATE.recover();
    json!({
        "step_s": STEP_S,
        "host": s.host,
        "pipelines": s.pipes,
        "alerts": s.alerts,
        "events": s.events.iter().rev().take(50).rev().collect::<Vec<_>>(),
        "history_points": s.history.len(),
    })
}

/// Historique des `minutes` dernières minutes, en colonnes, réduit à `max_points` au plus
/// (moyenne par paquet ; une sortie est « en service » sur le paquet si elle l'était à chaque
/// pas).
pub fn history(minutes: u64, max_points: usize) -> Value {
    let s = STATE.recover();
    let since = now_ms() - (minutes as i64) * 60_000;
    let pts: Vec<&Sample> = s.history.iter().filter(|x| x.t >= since).collect();
    history_of(&pts, &s.layout, max_points)
}

pub fn history_of(pts: &[&Sample], layout: &[(String, Vec<String>)], max_points: usize) -> Value {
    let max_points = max_points.max(10);
    let chunk = pts.len().div_ceil(max_points).max(1);
    let avg = |xs: &mut dyn Iterator<Item = Option<f32>>| -> Option<f32> {
        let v: Vec<f32> = xs.flatten().collect();
        (!v.is_empty()).then(|| v.iter().sum::<f32>() / v.len() as f32)
    };
    let round = |v: Option<f32>, d: f32| v.map(|x| (x * d).round() / d);
    let mut t = Vec::new();
    let (mut cpu, mut temp, mut mem, mut disk, mut load, mut rx, mut tx) =
        (vec![], vec![], vec![], vec![], vec![], vec![], vec![]);
    let mut pipes: Vec<Value> = layout
        .iter()
        .map(|(id, outs)| {
            json!({"id": id, "in_bps": [], "sats": [], "latency_ms": [],
                   "outputs": outs.iter().map(|o| json!({"label": o, "bps": [], "ok": []})).collect::<Vec<_>>()})
        })
        .collect();
    for c in pts.chunks(chunk) {
        t.push(c[c.len() / 2].t);
        cpu.push(round(avg(&mut c.iter().map(|x| x.cpu)), 10.0));
        temp.push(round(avg(&mut c.iter().map(|x| x.temp)), 10.0));
        mem.push(round(avg(&mut c.iter().map(|x| x.mem)), 10.0));
        disk.push(round(avg(&mut c.iter().map(|x| x.disk)), 10.0));
        load.push(round(avg(&mut c.iter().map(|x| Some(x.load1))), 100.0));
        rx.push(round(avg(&mut c.iter().map(|x| Some(x.rx_bps))), 1.0));
        tx.push(round(avg(&mut c.iter().map(|x| Some(x.tx_bps))), 1.0));
        for (k, pv) in pipes.iter_mut().enumerate() {
            let ps: Vec<&PipeSample> = c.iter().filter_map(|x| x.pipes.get(k)).collect();
            let a = |f: &dyn Fn(&PipeSample) -> Option<f32>| {
                let v: Vec<f32> = ps.iter().filter_map(|p| f(p)).collect();
                (!v.is_empty()).then(|| v.iter().sum::<f32>() / v.len() as f32)
            };
            push_to(&mut pv["in_bps"], json!(round(a(&|p| Some(p.in_bps)), 1.0)));
            push_to(
                &mut pv["sats"],
                json!(round(a(&|p| Some(p.sats as f32)), 10.0)),
            );
            push_to(
                &mut pv["latency_ms"],
                json!(round(a(&|p| p.latency_ms.map(|l| l as f32)), 1.0)),
            );
            let n_out = pv["outputs"].as_array().map(Vec::len).unwrap_or(0);
            for j in 0..n_out {
                let bps = a(&|p| p.out_bps.get(j).copied());
                let ok =
                    !ps.is_empty() && ps.iter().all(|p| p.out_ok.get(j).copied().unwrap_or(false));
                let o = &mut pv["outputs"][j];
                push_to(&mut o["bps"], json!(round(bps, 1.0)));
                push_to(&mut o["ok"], json!(ok));
            }
        }
    }
    json!({
        "step_s": STEP_S * chunk as u64,
        "t": t, "cpu": cpu, "temp": temp, "mem": mem, "disk": disk, "load1": load,
        "rx_bps": rx, "tx_bps": tx, "pipelines": pipes,
    })
}

/// Ajoute `v` au tableau `a` ; une valeur qui n'est pas un tableau est laissée telle quelle.
fn push_to(a: &mut Value, v: Value) {
    if let Some(a) = a.as_array_mut() {
        a.push(v);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const STAT: &str = "cpu  4705 356 584 3699 23 23 0 0 0 0\ncpu0 1393 280 260 914 4 6 0 0 0 0\ncpu1 1100 20 100 900 6 5 0 0 0 0\nintr 1\n";
    const MEMINFO: &str = "MemTotal:        3884188 kB\nMemFree:          230000 kB\nMemAvailable:    2913141 kB\nSwapTotal:        102396 kB\nSwapFree:          51198 kB\n";
    const NETDEV: &str = "Inter-|   Receive                                                |  Transmit\n face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n    lo:  1000      10    0    0    0     0          0         0     1000      10    0    0    0     0       0          0\n  eth0: 5000000   4000    0    0    0     0          0         0  2000000    3000    0    0    0     0       0          0\n wlan0:       0      0    0    0    0     0          0         0        0       0    0    0    0     0       0          0\n";

    #[test]
    fn lecture_de_proc() {
        let (busy, total, cpus) = parse_stat(STAT).unwrap();
        assert_eq!(cpus, 2);
        assert_eq!(total, 4705 + 356 + 584 + 3699 + 23 + 23);
        assert_eq!(busy, total - 3699 - 23);
        let (t, used, swap) = parse_meminfo(MEMINFO);
        assert!((t.unwrap() - 3793.15).abs() < 0.1);
        assert!((used.unwrap() - 25.0).abs() < 0.1, "{used:?}");
        assert!((swap.unwrap() - 50.0).abs() < 0.1);
        let n = parse_net_dev(NETDEV);
        assert_eq!(n.len(), 1);
        assert_eq!(n["eth0"], (5_000_000, 2_000_000));
        assert_eq!(
            decode_throttled(0x50005),
            vec![
                "under_voltage",
                "throttled",
                "under_voltage_occurred",
                "throttled_occurred"
            ]
        );
        assert!(decode_throttled(0).is_empty());
    }

    /// Relevé réel de la machine d'essai : les champs Linux de base sont lus, sans panique.
    #[test]
    fn releve_de_cette_machine() {
        let d = tempfile::tempdir().unwrap();
        let (h0, c0) = sample_host(d.path(), None, 0.0);
        assert!(h0.cpus >= 1);
        assert!(h0.cpu_pct.is_none());
        assert!(h0.mem_used_pct.is_some());
        assert!(h0.uptime_s.is_some());
        assert!(h0.disk_used_pct.is_some_and(|d| (0.0..=100.0).contains(&d)));
        std::thread::sleep(Duration::from_millis(50));
        let (h1, _) = sample_host(d.path(), Some(&c0), 0.05);
        assert!(
            h1.cpu_pct.is_some_and(|c| (0.0..=100.0).contains(&c)),
            "{:?}",
            h1.cpu_pct
        );
        assert!(h1.station_rss_mb.is_some_and(|m| m > 0.0));
    }

    fn pipe(id: &str, age: Option<f32>, state: &'static str) -> PipeNow {
        PipeNow {
            id: id.into(),
            last_frame_age_s: age,
            outputs: vec![OutNow {
                label: "ntrip v2 c:2101/M".into(),
                name: Some("EXA1".into()),
                state,
                ..Default::default()
            }],
            ..Default::default()
        }
    }

    /// État matériel publié par le récepteur : antenne, température (hystérésis 72–75 °C),
    /// surcharge, brouillage ; un port de séparateur sans courant continu n'alerte pas.
    #[test]
    fn etat_materiel_du_recepteur() {
        use gnss_engine::rxhealth::{Antenna, RxHealth};
        let h = |antenna, temperature_c| RxHealth {
            antenna,
            temperature_c,
            cpu_load_pct: Some(30),
            cpu_overload: false,
            jamming: None,
            uptime_s: None,
        };
        let host = Host::default();
        let keys = |p: &PipeNow, active: &[Alert]| {
            conditions(&host, std::slice::from_ref(p), active)
                .into_iter()
                .filter(|(k, _, _)| k.starts_with("rx:"))
                .map(|(k, l, _)| (k, l))
                .collect::<Vec<_>>()
        };
        let mut p = pipe("b", Some(1.0), "connected");
        assert!(keys(&p, &[]).is_empty(), "sans état publié, rien");
        p.rx_health = Some(h(Antenna::Ok, Some(45.0)));
        assert!(keys(&p, &[]).is_empty());
        p.rx_health = Some(h(Antenna::NoCurrent, Some(45.0)));
        assert!(keys(&p, &[]).is_empty(), "port sans courant continu");
        p.antenna_seen_ok = true;
        assert_eq!(keys(&p, &[]), vec![("rx:b:antenna".into(), "critical")]);
        p.rx_health = Some(h(Antenna::Short, Some(76.0)));
        assert_eq!(
            keys(&p, &[]),
            vec![
                ("rx:b:antenna".into(), "critical"),
                ("rx:b:temp".into(), "warning")
            ]
        );
        // Hystérésis : retombée sous 72 °C seulement.
        p.rx_health = Some(h(Antenna::Ok, Some(73.0)));
        assert!(keys(&p, &[]).is_empty());
        let active = [Alert {
            key: "rx:b:temp".into(),
            level: "warning",
            message: String::new(),
            since_ms: 0,
        }];
        assert_eq!(keys(&p, &active), vec![("rx:b:temp".into(), "warning")]);
        p.rx_health = Some(RxHealth {
            cpu_overload: true,
            jamming: Some(3),
            ..h(Antenna::Unknown, Some(86.0))
        });
        assert_eq!(
            keys(&p, &[]),
            vec![
                ("rx:b:temp".into(), "critical"),
                ("rx:b:cpu".into(), "warning"),
                ("rx:b:jam".into(), "warning")
            ]
        );
    }

    /// Levée, hystérésis (77–80 °C), changement de niveau, résolution ; récepteur muet et
    /// caster refusé ; journal des changements.
    #[test]
    fn alertes_avec_hysteresis_et_journal() {
        let mut active = Vec::new();
        let mut h = Host {
            temp_c: Some(81.0),
            disk_used_pct: Some(50.0),
            cpus: 4,
            power: vec!["under_voltage_occurred"],
            ..Default::default()
        };
        let p = vec![pipe("base", Some(45.0), "auth_refused")];
        let c = conditions(&h, &p, &active);
        let ev = update_alerts(&mut active, c, 1000);
        let keys: Vec<&str> = active.iter().map(|a| a.key.as_str()).collect();
        assert_eq!(
            keys,
            [
                "temp",
                "power:under_voltage_occurred",
                "input:base",
                "output:base:0"
            ]
        );
        assert_eq!(ev.len(), 4);
        assert!(
            active[3].message.contains("EXA1 : mot de passe refusé"),
            "{}",
            active[3].message
        );
        // 78 °C : l'alerte tient (hystérésis) ; 86 °C : passe en critique.
        h.temp_c = Some(78.0);
        let c = conditions(&h, &p, &active);
        let ev = update_alerts(&mut active, c, 2000);
        assert!(ev.is_empty(), "{ev:?}");
        h.temp_c = Some(86.0);
        let c = conditions(&h, &p, &active);
        let ev = update_alerts(&mut active, c, 3000);
        assert_eq!(ev.len(), 1);
        assert_eq!(ev[0]["event"], "changed");
        assert_eq!(active[0].level, "critical");
        assert_eq!(active[0].since_ms, 1000);
        // Tout rentre dans l'ordre.
        h.temp_c = Some(60.0);
        h.power.clear();
        let p = vec![pipe("base", Some(1.0), "connected")];
        let c = conditions(&h, &p, &active);
        let ev = update_alerts(&mut active, c, 4000);
        assert!(active.is_empty());
        assert_eq!(ev.len(), 4);
        assert!(ev.iter().all(|e| e["event"] == "resolved"));
    }

    /// Contrôle de position : écart du récepteur au-delà de 0,30 m signalé, en deçà non.
    #[test]
    fn ecart_de_position_signale() {
        let h = Host {
            cpus: 4,
            ..Default::default()
        };
        let mut p = pipe("base", Some(1.0), "connected");
        p.receiver_offset_m = Some(0.12);
        assert!(conditions(&h, &[p.clone()], &[]).is_empty());
        p.receiver_offset_m = Some(2.5);
        let c = conditions(&h, &[p], &[]);
        assert_eq!(c.len(), 1);
        assert_eq!(c[0].0, "position:base");
        assert!(c[0].2.contains("2.50 m"), "{}", c[0].2);
    }

    /// Historique réduit : moyennes par paquet, sortie « en service » seulement si elle l'était
    /// à chaque pas.
    #[test]
    fn historique_reduit_en_colonnes() {
        let samples: Vec<Sample> = (0..100)
            .map(|k| Sample {
                t: k * 10_000,
                cpu: Some(k as f32),
                temp: Some(50.0),
                mem: None,
                disk: Some(40.0),
                load1: 0.5,
                rx_bps: 100.0,
                tx_bps: 200.0,
                pipes: vec![PipeSample {
                    in_bps: 1000.0,
                    sats: 30,
                    latency_ms: Some(200),
                    out_bps: vec![900.0],
                    out_ok: vec![k != 55],
                }],
            })
            .collect();
        let refs: Vec<&Sample> = samples.iter().collect();
        let layout = vec![("base".to_string(), vec!["EXA1".to_string()])];
        let h = history_of(&refs, &layout, 10);
        assert_eq!(h["t"].as_array().unwrap().len(), 10);
        assert_eq!(h["step_s"], 100);
        assert_eq!(h["cpu"][0], 4.5);
        assert!(h["mem"][0].is_null());
        assert_eq!(h["pipelines"][0]["sats"][3], 30.0);
        assert_eq!(h["pipelines"][0]["outputs"][0]["label"], "EXA1");
        let ok: Vec<bool> = h["pipelines"][0]["outputs"][0]["ok"]
            .as_array()
            .unwrap()
            .iter()
            .map(|v| v.as_bool().unwrap())
            .collect();
        assert_eq!(ok.iter().filter(|x| !**x).count(), 1);
        assert!(!ok[5]);
    }
}

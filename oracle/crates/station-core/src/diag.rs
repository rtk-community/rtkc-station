//! Diagnostic de la station (11/11 ; le propriétaire : « il n'y a pas de diagnostic pour détecter
//! des problèmes liés à un défaut de récepteur, de réseau, du micro-ordinateur, ni de journaux
//! accessibles comme dans RTKBase »).
//!
//! Quatre volets, dans l'onglet Diagnostics, sous les diagnostics des agents :
//!
//! - **Récepteur** (`receiver.rs`) : chaîne par chaîne, une ligne par contrôle (données, trames,
//!   messages, constellations, signal, antenne, redémarrages, USB, heure), avec gravité, depuis
//!   quand, cause probable et gestes ; les constats des agents pour la même chaîne y sont repris.
//! - **Réseau** (`network.rs`) : interfaces, passerelle, noms, Internet, casters (ouverture TCP
//!   seule, aucun identifiant envoyé), reconnexions et débit des sorties, horloge.
//! - **Micro-ordinateur** (`host.rs`) : alimentation, température, mémoire, disques (SD, SSD USB
//!   détecté mais non monté ou non utilisé), appareils USB, erreurs du noyau, démarrages.
//! - **Journaux** : journal de la station (mémoire), du service (`journalctl -u
//!   rtkc-station`) et du noyau (`journalctl -k`, sinon `dmesg`), filtrés, téléchargeables.
//!
//! Et un **rapport** texte à envoyer au support (configuration sans secret, versions, constats,
//! derniers journaux). Les commandes lancées sont fixes (aucun argument venu de la page), leur
//! sortie est masquée (`redact.rs`) ; sans les droits (journal), la page dit ce qui manque.
//! Léger pour le Pi : relevé des récepteurs toutes les 5 s, bilan toutes les 30 s, essais réseau
//! toutes les 60 s, journal du noyau relu au plus toutes les 60 s.

pub mod host;
pub mod kernel;
pub mod network;
pub mod receiver;
pub mod redact;

use crate::sync::Recover;
use std::collections::{BTreeMap, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::{Arc, LazyLock, Mutex};
use std::time::{Duration, Instant};

use serde::Serialize;
use serde_json::{json, Value};

use crate::config::{Config, Output};
use crate::state::{now_ms, Shared};

/// Nom du service systemd de la station (les deux éditions).
pub const UNIT: &str = "rtkc-station";
const STEP: Duration = Duration::from_secs(5);
const EVAL_EVERY_MS: i64 = 30_000;
const PROBE_EVERY_MS: i64 = 60_000;
const KERNEL_EVERY_MS: i64 = 60_000;
const BOOTS_FILE: &str = "diag-demarrages.json";

/// Une ligne de diagnostic.
#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct Check {
    pub key: String,
    pub title: String,
    /// `ok`, `info`, `warning`, `critical`, `unknown` (non mesurable).
    pub level: &'static str,
    pub detail: String,
    pub since_ms: Option<i64>,
    pub cause: Option<String>,
    /// Ce qu'il faut vérifier.
    pub check: Vec<String>,
    /// `agents` : constat repris des agents.
    pub source: Option<String>,
}

impl Check {
    pub fn new(key: &str, title: &str) -> Self {
        Self {
            key: key.into(),
            title: title.into(),
            level: "unknown",
            detail: String::new(),
            since_ms: None,
            cause: None,
            check: vec![],
            source: None,
        }
    }
}

/// Événement daté (reconnexion, interruption, saut d'heure…).
#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct Event {
    pub at_ms: i64,
    pub kind: &'static str,
    pub text: String,
}

/// Durée lisible (`3 j 4 h`, `2 h 5 min`, `12 min`, `40 s`).
pub fn dur(s: i64) -> String {
    let (d, h, m) = (s / 86_400, s % 86_400 / 3600, s % 3600 / 60);
    if d > 0 {
        format!("{d} j {h} h")
    } else if h > 0 {
        format!("{h} h {m} min")
    } else if m > 0 {
        format!("{m} min")
    } else {
        format!("{s} s")
    }
}

/// Heure UTC lisible.
pub fn utc(ms: i64) -> String {
    horodate::Horodate::from_timestamp_millis(ms)
        .map(|t| t.format("%Y-%m-%d %H:%M UTC"))
        .unwrap_or_default()
}

fn rfc3339(ms: i64) -> Option<String> {
    horodate::Horodate::from_timestamp_millis(ms).map(|t| t.to_rfc3339_secs())
}

// ---------------------------------------------------------------------------------------------
// Commandes (liste fixe)

/// Sortie d'une commande : (réussie, sortie standard, erreur standard).
struct Out {
    ok: bool,
    stdout: String,
    stderr: String,
}

/// Lance une commande de la liste fixe, 10 s au plus, sortie limitée à 8 Mo.
async fn command(prog: &'static str, args: &[&str]) -> Result<Out, String> {
    let child = tokio::process::Command::new(prog)
        .args(args)
        .stdin(std::process::Stdio::null())
        .stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::piped())
        .kill_on_drop(true)
        .spawn()
        .map_err(|e| match e.kind() {
            std::io::ErrorKind::NotFound => format!("{prog} absent de ce système"),
            _ => format!("{prog} : {e}"),
        })?;
    let o = tokio::time::timeout(Duration::from_secs(10), child.wait_with_output())
        .await
        .map_err(|_| format!("{prog} : pas de réponse en 10 s"))?
        .map_err(|e| format!("{prog} : {e}"))?;
    let cut = |b: &[u8]| String::from_utf8_lossy(&b[..b.len().min(8 << 20)]).into_owned();
    Ok(Out {
        ok: o.status.success(),
        stdout: cut(&o.stdout),
        stderr: cut(&o.stderr),
    })
}

/// Le journal système refuse ce compte.
fn journal_denied(stderr: &str) -> bool {
    let s = stderr.to_ascii_lowercase();
    s.contains("not seeing messages")
        || s.contains("insufficient permissions")
        || s.contains("permission denied")
}

const JOURNAL_HINT: &str = "journal système non lisible par le compte du service : l'ajouter au groupe systemd-journal (relancer install.sh, ou « usermod -aG systemd-journal rtkc » puis redémarrer la station)";

/// Retire les codes de couleur ANSI.
pub fn strip_ansi(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    let mut it = s.chars().peekable();
    while let Some(c) = it.next() {
        if c == '\u{1b}' {
            if it.peek() == Some(&'[') {
                it.next();
                for d in it.by_ref() {
                    if d.is_ascii_alphabetic() {
                        break;
                    }
                }
            }
            continue;
        }
        out.push(c);
    }
    out
}

/// Niveau d'une ligne du service : le niveau écrit par la station (`WARN`…) prime sur la
/// priorité syslog (tout ce qu'écrit un service sur sa sortie standard est « info »).
pub fn line_level(text: &str, priority: Option<u8>) -> &'static str {
    let head: String = text.chars().take(48).collect();
    for (k, l) in [
        (" ERROR ", "error"),
        (" WARN ", "warn"),
        (" INFO ", "info"),
        (" DEBUG ", "debug"),
        (" TRACE ", "debug"),
    ] {
        if format!(" {head} ").contains(k) {
            return l;
        }
    }
    match priority {
        Some(0..=3) => "error",
        Some(4) => "warn",
        Some(7) => "debug",
        _ => "info",
    }
}

fn rank(l: &str) -> u8 {
    match l {
        "error" => 4,
        "warn" => 3,
        "info" => 2,
        "debug" => 1,
        _ => 0,
    }
}

// ---------------------------------------------------------------------------------------------
// Journal du noyau (mis en cache)

#[derive(Default)]
struct KernelCache {
    at_ms: i64,
    lines: Vec<kernel::Line>,
    source: &'static str,
    error: Option<String>,
}

static KERNEL: LazyLock<tokio::sync::Mutex<KernelCache>> =
    LazyLock::new(|| tokio::sync::Mutex::new(KernelCache::default()));

/// Lignes du noyau depuis le démarrage (3 000 dernières), relues au plus toutes les `max_age_ms`.
async fn kernel_lines(max_age_ms: i64) -> (Vec<kernel::Line>, &'static str, Option<String>) {
    let mut k = KERNEL.lock().await;
    let now = now_ms();
    if k.at_ms > 0 && now - k.at_ms < max_age_ms {
        return (k.lines.clone(), k.source, k.error.clone());
    }
    let mut error = None;
    let mut lines = Vec::new();
    let mut source = "";
    match command(
        "journalctl",
        &[
            "-k",
            "-b",
            "-o",
            "json",
            "--output-fields=MESSAGE,PRIORITY",
            "-n",
            "3000",
            "--no-pager",
            "-q",
        ],
    )
    .await
    {
        Ok(o) => {
            lines = kernel::parse_journal_json(&o.stdout);
            if !lines.is_empty() {
                source = "journalctl -k";
            } else if journal_denied(&o.stderr) || !o.ok {
                error = Some(JOURNAL_HINT.to_string());
            }
        }
        Err(e) => error = Some(e),
    }
    if lines.is_empty() {
        match command("dmesg", &["-x", "--time-format", "iso"]).await {
            Ok(o) if o.ok && !o.stdout.trim().is_empty() => {
                let mut l = kernel::parse_dmesg(&o.stdout);
                let skip = l.len().saturating_sub(3000);
                l.drain(..skip);
                lines = l;
                source = "dmesg";
                error = None;
            }
            Ok(o) => {
                let why = o.stderr.lines().next().unwrap_or("").to_string();
                error = Some(format!(
                    "{} ; dmesg refusé{}",
                    error.unwrap_or_else(|| "journal du noyau vide".into()),
                    if why.is_empty() {
                        String::new()
                    } else {
                        format!(" ({why})")
                    }
                ));
            }
            Err(e) => error = Some(format!("{} ; {e}", error.unwrap_or_default())),
        }
    }
    *k = KernelCache {
        at_ms: now,
        lines: lines.clone(),
        source,
        error: error.clone(),
    };
    (lines, source, error)
}

// ---------------------------------------------------------------------------------------------
// État

#[derive(Default)]
struct State {
    at_ms: i64,
    receivers: Vec<Value>,
    network: Value,
    host: Value,
    access: Value,
    tracks: BTreeMap<String, receiver::Track>,
    probes: Vec<network::Probe>,
    internet: Option<bool>,
    probes_at: i64,
    clock_jumps: VecDeque<Event>,
    boots: Vec<host::Boot>,
}

static STATE: LazyLock<Mutex<State>> = LazyLock::new(|| Mutex::new(State::default()));

/// Dossiers de données déclarés par la configuration (pour savoir sur quel disque ils sont).
pub fn data_paths(cfg: &Config, base: &Path) -> Vec<host::DataPath> {
    let mut v = vec![
        host::DataPath {
            label: "configuration",
            path: base.to_path_buf(),
            relative: false,
            abs: base.to_path_buf(),
        },
        host::DataPath {
            label: "state",
            path: crate::receiver_job::state_dir(base),
            relative: false,
            abs: crate::receiver_job::state_dir(base),
        },
    ];
    for p in &cfg.pipelines {
        for o in &p.outputs {
            let (label, dir) = match o {
                Output::File { dir, .. } => ("recordings", dir),
                Output::Rinex { dir, .. } => ("archives", dir),
                _ => continue,
            };
            v.push(host::DataPath {
                label,
                path: dir.clone(),
                relative: dir.is_relative(),
                abs: base.join(dir),
            });
        }
    }
    v
}

/// Chemins à situer pour l'inventaire des disques (`storage_inventory::collect`).
pub fn storage_paths(cfg: &Config, base: &Path) -> Vec<(&'static str, PathBuf)> {
    data_paths(cfg, base)
        .into_iter()
        .map(|d| {
            (
                d.label,
                if d.relative {
                    base.join(&d.path)
                } else {
                    d.path
                },
            )
        })
        .collect()
}

/// Casters et hub à essayer : (nom, hôte, port).
fn targets(cfg: &Config) -> Vec<(String, String, u16)> {
    let mut v: Vec<(String, String, u16)> = Vec::new();
    for p in &cfg.pipelines {
        for o in &p.outputs {
            if let Output::Ntrip {
                host,
                port,
                enabled: true,
                name,
                ..
            } = o
            {
                if !v.iter().any(|t| t.1 == *host && t.2 == *port) {
                    let name = name.clone().unwrap_or_else(|| host.clone());
                    v.push((name, host.clone(), *port));
                }
            }
        }
    }
    for h in &cfg.hub {
        if let Some((host, port)) = network::host_port(&h.url) {
            if !v.iter().any(|t| t.1 == host && t.2 == port) {
                v.push(("hub".into(), host, port));
            }
        }
    }
    v.truncate(16);
    v
}

fn output_views(shared: &Shared, cfg: &Config) -> Vec<network::OutputView> {
    let mon = crate::monitor::current();
    let mut v = Vec::new();
    for (k, h) in shared.pipelines.iter().enumerate() {
        let st = h.recover().clone();
        let Some(pc) = cfg.pipelines.iter().find(|p| p.id == st.id) else {
            continue;
        };
        let ntrip: Vec<(String, u16)> = pc
            .outputs
            .iter()
            .filter(|o| o.enabled())
            .map(|o| match o {
                Output::Ntrip { host, port, .. } => (host.clone(), *port),
                _ => (String::new(), 0),
            })
            .collect();
        for (j, o) in st.outputs.iter().enumerate() {
            let Some((host, port)) = ntrip.get(j).filter(|x| !x.0.is_empty()) else {
                continue;
            };
            v.push(network::OutputView {
                chain: st.id.clone(),
                name: o.name.clone().unwrap_or_else(|| o.label.clone()),
                host: host.clone(),
                port: *port,
                state: o.state.to_string(),
                sessions: o.sessions,
                bps: mon["pipelines"][k]["outputs"][j]["bps"].as_f64(),
                last_error: o.last_error.as_deref().map(redact::text),
            });
        }
    }
    v
}

fn boot_id() -> String {
    let b = std::fs::read_to_string("/proc/sys/kernel/random/boot_id").unwrap_or_default();
    ring::digest::digest(&ring::digest::SHA256, b.trim().as_bytes())
        .as_ref()
        .iter()
        .take(8)
        .map(|x| format!("{x:02x}"))
        .collect()
}

fn save_boots(path: &Path, boots: &[host::Boot]) {
    if let Ok(s) = serde_json::to_vec_pretty(boots) {
        let tmp = path.with_extension("tmp");
        if std::fs::write(&tmp, s).is_ok() {
            let _ = std::fs::rename(&tmp, path);
        }
    }
}

/// Tâche du diagnostic.
pub async fn run(shared: Arc<Shared>, base: PathBuf, cfg: Arc<Config>) {
    let boots_path = crate::receiver_job::state_dir(&base).join(BOOTS_FILE);
    let uptime = || {
        std::fs::read_to_string("/proc/uptime")
            .ok()
            .and_then(|s| s.split_whitespace().next()?.parse::<f64>().ok())
            .map(|u| u as u64)
    };
    {
        let mut boots: Vec<host::Boot> = std::fs::read(&boots_path)
            .ok()
            .and_then(|b| serde_json::from_slice(&b).ok())
            .unwrap_or_default();
        let now = now_ms();
        let started = now - uptime().unwrap_or(0) as i64 * 1000;
        if host::note_boot(&mut boots, &boot_id(), started, now) && boots.len() > 1 {
            // Fin du démarrage précédent, d'après la fin de son journal (s'il est gardé).
            let end = match command(
                "journalctl",
                &["-b", "-1", "-n", "60", "-o", "cat", "--no-pager", "-q"],
            )
            .await
            {
                Ok(o) if o.ok => host::boot_end(&o.stdout),
                _ => "inconnue",
            };
            let n = boots.len();
            boots[n - 2].end = Some(end.into());
        }
        save_boots(&boots_path, &boots);
        STATE.recover().boots = boots;
    }
    let mut iv = tokio::time::interval(STEP);
    iv.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
    let mut last_wall = now_ms();
    let mut last_mono = Instant::now();
    let mut last_eval = 0i64;
    let mut last_save = now_ms();
    loop {
        iv.tick().await;
        let now = now_ms();
        // Saut de l'heure du système (NTP qui corrige brutalement, horloge remise à zéro).
        let mono = last_mono.elapsed().as_millis() as i64;
        let jump = (now - last_wall) - mono;
        last_wall = now;
        last_mono = Instant::now();
        {
            let mut s = STATE.recover();
            if jump.abs() > 2000 {
                s.clock_jumps.push_back(Event {
                    at_ms: now,
                    kind: "clock_jump",
                    text: format!(
                        "l'heure de la station a sauté de {:+.0} s",
                        jump as f64 / 1000.0
                    ),
                });
                if s.clock_jumps.len() > 50 {
                    s.clock_jumps.pop_front();
                }
            }
            for h in &shared.pipelines {
                let p = h.recover().clone();
                s.tracks.entry(p.id.clone()).or_default().observe(&p, now);
            }
        }
        if now - last_eval < EVAL_EVERY_MS {
            continue;
        }
        last_eval = now;
        evaluate(&shared, &base, &cfg, now, uptime()).await;
        if now - last_save > 300_000 {
            last_save = now;
            let mut s = STATE.recover();
            let id = boot_id();
            if let Some(b) = s.boots.last_mut().filter(|b| b.id == id) {
                b.last_seen_ms = now;
            }
            save_boots(&boots_path, &s.boots);
        }
    }
}

async fn evaluate(shared: &Shared, base: &Path, cfg: &Config, now: i64, uptime_s: Option<u64>) {
    let (klines, ksource, kerror) = kernel_lines(KERNEL_EVERY_MS).await;
    let agents = crate::agents::report_json()["diagnoses"]
        .as_array()
        .cloned()
        .unwrap_or_default();
    // Essais réseau.
    let due = STATE.recover().probes_at;
    if now - due >= PROBE_EVERY_MS {
        let mut probes = Vec::new();
        for (name, host, port) in targets(cfg) {
            probes.push(network::probe(&name, &host, port).await);
        }
        let mut internet = probes.iter().any(|p| p.tcp_ms.is_some()).then_some(true);
        if internet.is_none() {
            // Aucun caster joignable : Internet ou les casters ? Deux serveurs publics (TCP seul).
            let a = network::probe("Cloudflare", "1.1.1.1", 443).await;
            let b = network::probe("Quad9", "9.9.9.9", 443).await;
            internet = Some(a.tcp_ms.is_some() || b.tcp_ms.is_some());
        }
        let mut s = STATE.recover();
        s.probes = probes;
        s.internet = internet;
        s.probes_at = now;
    }
    let sys = Path::new("/sys");
    let usb = host::usb_devices(sys);
    let mountinfo = std::fs::read_to_string("/proc/self/mountinfo").unwrap_or_default();
    let mounts = host::parse_mountinfo(&mountinfo);
    let paths = storage_paths(cfg, base);
    let inv = tokio::task::spawn_blocking(move || {
        crate::storage_inventory::collect(
            sys,
            Path::new("/proc/self/mountinfo"),
            Path::new("/"),
            &paths,
        )
    })
    .await
    .unwrap_or_default();
    let ksum = kernel::summarize(&klines);
    let mon = crate::monitor::current();
    let mh = &mon["host"];
    let alerts = mon["alerts"].as_array().cloned().unwrap_or_default();
    let ifaces = network::interfaces(sys);
    let route4 = std::fs::read_to_string("/proc/net/route")
        .ok()
        .and_then(|s| network::default_route_v4(&s));
    let route6 = std::fs::read_to_string("/proc/net/ipv6_route")
        .ok()
        .and_then(|s| network::default_route_v6(&s));
    let dns =
        network::nameservers(&std::fs::read_to_string("/etc/resolv.conf").unwrap_or_default());
    let outputs = output_views(shared, cfg);
    let clock = network::clock();
    let daemon = network::time_daemon();
    let kernel_ok = !ksource.is_empty();

    let mut s = STATE.recover();
    // Récepteurs.
    let jumps: Vec<Event> = s.clock_jumps.iter().cloned().collect();
    let mut receivers = Vec::new();
    for h in &shared.pipelines {
        let p = h.recover().clone();
        let inp = p
            .active_input
            .and_then(|i| p.inputs.get(i))
            .or(p.inputs.first());
        let link = inp
            .and_then(|i| receiver::serial_device(&i.label))
            .and_then(receiver::usb_link);
        let t = s.tracks.entry(p.id.clone()).or_default();
        let checks = receiver::evaluate(&p, t, now, &agents, link.as_ref(), &klines, &jumps);
        receivers.push(json!({
            "id": p.id,
            "label": inp.map(|i| redact::text(&i.label)),
            "usb": link,
            "checks": checks,
            "events": t.events.iter().rev().take(30).collect::<Vec<_>>(),
        }));
    }
    s.receivers = receivers;
    // Réseau.
    let net_checks = network::checks(&network::Facts {
        ifaces: &ifaces,
        route4: route4.as_ref(),
        route6: route6.as_ref(),
        dns: &dns,
        probes: &s.probes,
        internet: s.internet,
        outputs: &outputs,
        clock,
        daemon,
    });
    s.network = json!({
        "checks": with_since(net_checks, &mut s.tracks, now),
        "interfaces": ifaces,
        "route_v4": route4.map(|(i, g)| json!({"iface": i, "gateway": g})),
        "route_v6": route6,
        "nameservers": dns,
        "probes": s.probes,
        "outputs": outputs,
        "clock_jumps": s.clock_jumps.iter().rev().take(20).collect::<Vec<_>>(),
    });
    // Micro-ordinateur.
    let model = mh["model"].as_str().unwrap_or("").to_string();
    let is_pi = model.contains("Raspberry Pi");
    let throttled = mh["throttled"].as_u64().map(|v| v as u32);
    let under: Vec<&kernel::Line> = klines
        .iter()
        .filter(|l| kernel::classify(&l.text, l.priority) == Some(kernel::Cat::Undervoltage))
        .collect();
    let power = host::Power {
        throttled,
        flags: throttled
            .map(crate::monitor::decode_throttled)
            .unwrap_or_default(),
        rpi_volt_alarm: crate::monitor::under_voltage_alarm(),
        kernel_undervoltage: kernel_ok.then_some(under.len()),
        kernel_last_ms: under.last().and_then(|l| l.at_ms),
    };
    let mut hc = vec![host::power_check(&power, is_pi, now)];
    let alert = |k: &str| alerts.iter().find(|a| a["key"] == k);
    let from_alert =
        |key: &str, title: &str, value: String, alert_key: &str, cause: &str, todo: &[&str]| {
            let mut c = Check::new(key, title);
            c.detail = value;
            match alert(alert_key) {
                Some(a) => {
                    c.level = if a["level"] == "critical" {
                        "critical"
                    } else {
                        "warning"
                    };
                    c.detail = format!("{} : {}", c.detail, a["message"].as_str().unwrap_or(""));
                    c.cause = Some(cause.into());
                    c.check = todo.iter().map(|x| x.to_string()).collect();
                }
                None => c.level = "ok",
            }
            c
        };
    let temp = mh["temp_c"].as_f64();
    let mut c = from_alert(
        "temperature",
        "Température du processeur",
        temp.map(|t| format!("{t:.0} °C")).unwrap_or_default(),
        "temp",
        "boîtier fermé au soleil, sans dissipateur ni ventilateur",
        &["Aérer ou ombrer le boîtier, ajouter un dissipateur ou un ventilateur"],
    );
    if temp.is_none() {
        c.level = "unknown";
        c.detail = "non mesurable sous ce système".into();
    }
    if let Some(k) = ksum.iter().find(|k| k.cat == kernel::Cat::Thermal) {
        c.level = if c.level == "critical" {
            "critical"
        } else {
            "warning"
        };
        c.detail = format!("{} ; noyau : {} ({} fois)", c.detail, k.label, k.count);
    }
    hc.push(c);
    let mut c = from_alert(
        "memory",
        "Mémoire",
        mh["mem_used_pct"]
            .as_f64()
            .map(|m| format!("{m:.0} % utilisée"))
            .unwrap_or_default(),
        "mem",
        "trop de programmes sur la machine, ou fuite de mémoire",
        &[
            "Onglet Machine : mémoire de la station",
            "Arrêter les programmes inutiles (ancien RTKBase)",
        ],
    );
    if let Some(k) = ksum.iter().find(|k| k.cat == kernel::Cat::Oom) {
        c.level = "critical";
        c.detail = format!(
            "{} ; {} processus tué(s) faute de mémoire : {}",
            c.detail,
            k.count,
            redact::text(&k.last)
        );
    }
    hc.push(c);
    hc.push(from_alert(
        "disk_space",
        "Place sur le disque",
        mh["disk_used_pct"]
            .as_f64()
            .map(|d| {
                format!(
                    "{d:.0} % occupé ({})",
                    mh["disk_path"].as_str().unwrap_or("")
                )
            })
            .unwrap_or_default(),
        "disk",
        "enregistrements gardés trop longtemps, journaux trop gros",
        &[
            "Réglages : durée de conservation des enregistrements",
            "Utiliser un SSD pour les enregistrements",
        ],
    ));
    let (storage_checks, disks) =
        host::storage_checks(&inv, &mounts, &usb, &data_paths(cfg, base), sys, &ksum);
    hc.extend(storage_checks);
    // USB.
    let mut c = Check::new("usb", "Appareils USB");
    let kusb: Vec<&kernel::CatSummary> = ksum
        .iter()
        .filter(|k| {
            matches!(
                k.cat,
                kernel::Cat::UsbOvercurrent
                    | kernel::Cat::UsbEnumError
                    | kernel::Cat::Uas
                    | kernel::Cat::UsbReset
            )
        })
        .collect();
    let disconnects = ksum
        .iter()
        .find(|k| k.cat == kernel::Cat::UsbDisconnect)
        .map(|k| k.count)
        .unwrap_or(0);
    c.detail = format!(
        "{} appareil(s) : {}{}",
        usb.len(),
        usb.iter()
            .filter(|u| u.kind != "hub")
            .map(|u| format!(
                "{} ({})",
                if u.name.is_empty() { &u.id } else { &u.name },
                u.kind
            ))
            .collect::<Vec<_>>()
            .join(", "),
        if kernel_ok {
            format!(" ; {disconnects} débranchement(s) depuis le démarrage")
        } else {
            String::new()
        }
    );
    if usb.is_empty() && !sys.join("bus/usb/devices").exists() {
        c.level = "unknown";
        c.detail = "liste des appareils USB non lisible (/sys/bus/usb absent)".into();
    } else if !kusb.is_empty() {
        c.level = if kusb.iter().any(|k| k.cat == kernel::Cat::UsbOvercurrent) {
            "critical"
        } else {
            "warning"
        };
        c.detail = format!(
            "{} ; noyau : {}",
            c.detail,
            kusb.iter()
                .map(|k| format!("{} ({} fois)", k.label, k.count))
                .collect::<Vec<_>>()
                .join(", ")
        );
        c.cause = Some("appareil qui tire trop de courant (disque, récepteur), câble défectueux, adaptateur USB-SATA mal pris en charge (UAS)".into());
        c.check = vec![
            "Journaux › Noyau : lignes USB".into(),
            "Hub USB alimenté pour les disques et récepteurs".into(),
        ];
    } else {
        c.level = "ok";
    }
    hc.push(c);
    // Noyau.
    let mut c = Check::new("kernel", "Journal du noyau");
    if !kernel_ok {
        c.level = "unknown";
        c.detail = kerror.clone().unwrap_or_else(|| "non lisible".into());
    } else {
        let bad: Vec<&kernel::CatSummary> = ksum.iter().filter(|k| k.level != "info").collect();
        c.level = if bad.is_empty() {
            "ok"
        } else if bad.iter().any(|k| k.level == "critical") {
            "critical"
        } else {
            "warning"
        };
        c.detail = if bad.is_empty() {
            format!(
                "{} lignes depuis le démarrage, aucune erreur notable ({ksource})",
                klines.len()
            )
        } else {
            bad.iter()
                .map(|k| format!("{} : {}", k.label, k.count))
                .collect::<Vec<_>>()
                .join(" ; ")
        };
        if !bad.is_empty() {
            c.check = vec!["Journaux › Noyau : lignes utiles".into()];
        }
    }
    hc.push(c);
    hc.push(host::boots_check(&s.boots, uptime_s, now));
    // Machine trop juste pour ce qu'on lui demande (point 13).
    {
        let v = crate::capacity::current(&shared.snapshot(), false);
        let mut c = Check::new("capacity", "Puissance de la machine");
        c.level = match v.level {
            "critical" => "critical",
            "warning" => "warning",
            _ => "ok",
        };
        let m = &v.machine;
        c.detail = format!(
            "{}{} cœur(s), {}, {} Mo de mémoire{}",
            m.model
                .as_deref()
                .map(|x| format!("{x} · "))
                .unwrap_or_default(),
            m.cores,
            m.arch,
            m.mem_total_mb
                .map(|x| x.to_string())
                .unwrap_or_else(|| "?".into()),
            if v.reasons.is_empty() {
                String::new()
            } else {
                format!(" : {}", v.reasons.join(" ; "))
            }
        );
        if let Some(r) = &v.recommendation {
            c.check = vec![r.clone()];
        }
        hc.push(c);
    }
    // Redémarrage inattendu du programme dans les dernières 24 h (point 9) ; rien sinon.
    if let Some(l) = crate::lifecycle::recent_unexpected(shared.started_ms, now) {
        let mut c = Check::new("program_restart", "Redémarrage inattendu du programme");
        c.level = "warning";
        c.detail = format!(
            "{} ; reparti le {}",
            l.cause,
            crate::lifecycle::fmt_ms(shared.started_ms)
        );
        c.since_ms = Some(shared.started_ms);
        c.check = vec![
            "Journaux › Station : les dernières lignes avant le redémarrage".into(),
            "Machine : mémoire et alimentation".into(),
        ];
        hc.push(c);
    }
    s.host = json!({
        "checks": with_since(hc, &mut s.tracks, now),
        "model": model,
        "power": power,
        "usb": usb,
        "disks": disks,
        "kernel": ksum,
        "kernel_source": ksource,
        "boots": s.boots.iter().rev().take(10).collect::<Vec<_>>(),
        "uptime_s": uptime_s,
    });
    s.access = json!({
        "kernel": kernel_ok,
        "kernel_source": ksource,
        "kernel_error": kerror,
    });
    s.at_ms = now;
}

/// « Depuis » des lignes hors récepteur (gardé dans une piste dédiée).
fn with_since(
    mut checks: Vec<Check>,
    tracks: &mut BTreeMap<String, receiver::Track>,
    now: i64,
) -> Vec<Check> {
    let t = tracks.entry("\u{0}machine".into()).or_default();
    for c in &mut checks {
        c.since_ms = t.since(&c.key, c.level, now);
    }
    checks
}

/// `GET /api/diagnostics`.
pub fn report() -> Value {
    let s = STATE.recover();
    json!({
        "at_utc": (s.at_ms > 0).then(|| rfc3339(s.at_ms)).flatten(),
        "receivers": s.receivers,
        "network": s.network,
        "host": s.host,
        "access": s.access,
        "step_s": EVAL_EVERY_MS / 1000,
    })
}

// ---------------------------------------------------------------------------------------------
// Journaux

#[derive(Default)]
struct ServiceCache {
    at_ms: i64,
    n: usize,
    lines: Vec<kernel::Line>,
    error: Option<String>,
}

static SERVICE: LazyLock<tokio::sync::Mutex<ServiceCache>> =
    LazyLock::new(|| tokio::sync::Mutex::new(ServiceCache::default()));

/// Journal du service (`journalctl -u rtkc-station`), relu au plus toutes les 4 s.
async fn service_lines(n: usize) -> (Vec<kernel::Line>, Option<String>) {
    let mut c = SERVICE.lock().await;
    let now = now_ms();
    if c.at_ms > 0 && now - c.at_ms < 4000 && c.n >= n {
        let skip = c.lines.len().saturating_sub(n);
        return (c.lines[skip..].to_vec(), c.error.clone());
    }
    let ns = n.to_string();
    let (lines, error) = match command(
        "journalctl",
        &[
            "-u",
            UNIT,
            "-o",
            "json",
            "--output-fields=MESSAGE,PRIORITY",
            "-n",
            &ns,
            "--no-pager",
            "-q",
        ],
    )
    .await
    {
        Ok(o) => {
            let l = kernel::parse_journal_json(&o.stdout);
            let e = (l.is_empty() && (journal_denied(&o.stderr) || !o.ok))
                .then(|| JOURNAL_HINT.to_string());
            (l, e)
        }
        Err(e) => (vec![], Some(e)),
    };
    *c = ServiceCache {
        at_ms: now,
        n,
        lines: lines.clone(),
        error: error.clone(),
    };
    (lines, error)
}

/// Lignes d'un journal : `station` (mémoire), `service` (journal système), `kernel` (noyau ;
/// `all` : toutes les lignes, sinon les lignes utiles). Filtre par niveau minimal et texte.
pub async fn logs(source: &str, n: usize, level: &str, q: &str, all: bool) -> Value {
    let n = n.clamp(10, 5000);
    let needle = q.to_lowercase();
    let keep = |l: &Value| {
        rank(l["level"].as_str().unwrap_or("")) >= rank(level)
            && (needle.is_empty()
                || l["message"]
                    .as_str()
                    .is_some_and(|m| m.to_lowercase().contains(&needle))
                || l["target"]
                    .as_str()
                    .is_some_and(|m| m.to_lowercase().contains(&needle)))
    };
    let tail = |v: Vec<Value>| {
        let skip = v.len().saturating_sub(n);
        v.into_iter().skip(skip).collect::<Vec<_>>()
    };
    match source {
        "service" => {
            let (lines, error) = service_lines(n.max(500)).await;
            let v: Vec<Value> = lines
                .iter()
                .map(|l| {
                    let t = strip_ansi(&l.text);
                    json!({
                        "at_utc": l.at_ms.and_then(rfc3339),
                        "level": line_level(&t, l.priority),
                        "target": "service",
                        "message": redact::text(&t),
                    })
                })
                .filter(keep)
                .collect();
            json!({"source": "service", "available": error.is_none(), "reason": error, "lines": tail(v),
                   "command": format!("journalctl -u {UNIT}")})
        }
        "kernel" => {
            let (lines, src, error) = kernel_lines(15_000).await;
            let v: Vec<Value> = if all {
                lines
                    .iter()
                    .map(|l| {
                        json!({
                            "at_utc": l.at_ms.and_then(rfc3339),
                            "level": line_level("", l.priority),
                            "target": "noyau",
                            "message": redact::text(&l.text),
                        })
                    })
                    .collect()
            } else {
                kernel::relevant(&lines, usize::MAX)
            };
            let v: Vec<Value> = v.into_iter().filter(keep).collect();
            json!({"source": "kernel", "available": !src.is_empty(), "reason": error, "lines": tail(v), "command": src})
        }
        _ => {
            let v: Vec<Value> = crate::system::logs(crate::system::LOG_MAX, level, q)
                .into_iter()
                .map(|mut l| {
                    if let Some(m) = l["message"].as_str() {
                        l["message"] = Value::String(redact::text(m));
                    }
                    l
                })
                .collect();
            json!({"source": "station", "available": true, "reason": null, "lines": tail(v)})
        }
    }
}

/// Lignes en texte (téléchargement, rapport).
pub fn lines_text(v: &Value) -> String {
    let mut out = String::new();
    for e in v["lines"].as_array().into_iter().flatten() {
        out.push_str(&format!(
            "{} {:5} {} {}\n",
            e["at_utc"].as_str().unwrap_or("-"),
            e["level"].as_str().unwrap_or("").to_uppercase(),
            e["target"].as_str().unwrap_or(""),
            e["message"].as_str().unwrap_or("")
        ));
    }
    if let Some(r) = v["reason"].as_str() {
        out.push_str(&format!("(non disponible : {r})\n"));
    }
    out
}

// ---------------------------------------------------------------------------------------------
// Rapport

fn checks_text(out: &mut String, title: &str, checks: &Value) {
    out.push_str(&format!("\n## {title}\n"));
    for c in checks.as_array().into_iter().flatten() {
        let lvl = match c["level"].as_str() {
            Some("critical") => "CRITIQUE ",
            Some("warning") => "ATTENTION",
            Some("info") => "INFO     ",
            Some("ok") => "BON      ",
            _ => "INCONNU  ",
        };
        out.push_str(&format!(
            "[{lvl}] {} — {}{}\n",
            c["title"].as_str().unwrap_or(""),
            c["detail"].as_str().unwrap_or(""),
            c["since_ms"]
                .as_i64()
                .map(|t| format!(" (depuis {})", utc(t)))
                .unwrap_or_default()
        ));
        if let Some(x) = c["cause"].as_str() {
            out.push_str(&format!("            cause probable : {x}\n"));
        }
        for x in c["check"].as_array().into_iter().flatten() {
            out.push_str(&format!(
                "            à vérifier : {}\n",
                x.as_str().unwrap_or("")
            ));
        }
    }
}

/// Rapport de diagnostic (texte) : versions, constats, configuration sans secret, journaux.
pub async fn report_text(cfg: &Config, system_info: Value) -> String {
    let d = report();
    let mut out = String::new();
    out.push_str("Station de RTK Community — rapport de diagnostic\n");
    out.push_str(&format!("Établi le {}\n", utc(now_ms())));
    out.push_str(
        "Aucun mot de passe, jeton ni code n'y figure (masqués « ••• ») ; aucune coordonnée.\n",
    );
    out.push_str("\n## Versions et machine\n");
    for (k, label) in [
        ("edition_name", "Logiciel"),
        ("version", "Version"),
        ("os", "Système"),
        ("supervisor", "Lancée par"),
        ("started_at_utc", "Démarrée le"),
    ] {
        out.push_str(&format!(
            "{label} : {}\n",
            system_info[k]
                .as_str()
                .map(String::from)
                .unwrap_or_else(|| system_info[k].to_string())
        ));
    }
    let mh = &crate::monitor::current()["host"];
    out.push_str(&format!(
        "Machine : {} · noyau {} · {} processeur(s) · {} Mo de mémoire\n",
        mh["model"].as_str().unwrap_or("?"),
        mh["kernel"].as_str().unwrap_or("?"),
        mh["cpus"],
        mh["mem_total_mb"]
            .as_f64()
            .map(|m| format!("{m:.0}"))
            .unwrap_or_default()
    ));
    for r in d["receivers"].as_array().into_iter().flatten() {
        checks_text(
            &mut out,
            &format!(
                "Récepteur {} ({})",
                r["id"].as_str().unwrap_or(""),
                r["label"].as_str().unwrap_or("")
            ),
            &r["checks"],
        );
        for e in r["events"].as_array().into_iter().flatten().take(15) {
            out.push_str(&format!(
                "            {} : {}\n",
                e["at_ms"].as_i64().map(utc).unwrap_or_default(),
                e["text"].as_str().unwrap_or("")
            ));
        }
    }
    checks_text(&mut out, "Réseau", &d["network"]["checks"]);
    checks_text(&mut out, "Micro-ordinateur", &d["host"]["checks"]);
    out.push_str("\n## Appareils USB\n");
    for u in d["host"]["usb"].as_array().into_iter().flatten() {
        out.push_str(&format!(
            "{} {} {} ({}) pilotes {} disques {}\n",
            u["port"].as_str().unwrap_or(""),
            u["id"].as_str().unwrap_or(""),
            u["name"].as_str().unwrap_or(""),
            u["kind"].as_str().unwrap_or(""),
            u["drivers"],
            u["disks"]
        ));
    }
    out.push_str("\n## Disques\n");
    for x in d["host"]["disks"].as_array().into_iter().flatten() {
        out.push_str(&format!("{x}\n"));
    }
    out.push_str("\n## Diagnostics des agents\n");
    for x in crate::agents::report_json()["diagnoses"]
        .as_array()
        .into_iter()
        .flatten()
    {
        out.push_str(&format!(
            "[{}] {} — {}\n",
            x["level"].as_str().unwrap_or(""),
            x["title"].as_str().unwrap_or(""),
            x["cause"].as_str().unwrap_or("")
        ));
    }
    out.push_str("\n## Alertes de la surveillance\n");
    for x in crate::monitor::current()["alerts"]
        .as_array()
        .into_iter()
        .flatten()
    {
        out.push_str(&format!(
            "[{}] {}\n",
            x["level"].as_str().unwrap_or(""),
            redact::text(x["message"].as_str().unwrap_or(""))
        ));
    }
    out.push_str("\n## Configuration (sans secret ni coordonnée)\n");
    let mut c = crate::api::redacted(cfg);
    redact::json(&mut c);
    out.push_str(&serde_json::to_string_pretty(&c).unwrap_or_default());
    out.push('\n');
    out.push_str("\n## Journal de la station (300 dernières lignes)\n");
    out.push_str(&lines_text(&logs("station", 300, "debug", "", false).await));
    out.push_str("\n## Journal du service (200 dernières lignes)\n");
    out.push_str(&lines_text(&logs("service", 200, "debug", "", false).await));
    out.push_str("\n## Noyau : lignes utiles (200 dernières)\n");
    out.push_str(&lines_text(&logs("kernel", 200, "debug", "", false).await));
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn niveaux_des_lignes_du_service() {
        let t = strip_ansi("\u{1b}[2m2026-11-11T10:00:00.1Z\u{1b}[0m \u{1b}[33m WARN\u{1b}[0m station_core::output: caster coupé");
        assert_eq!(
            t,
            "2026-11-11T10:00:00.1Z  WARN station_core::output: caster coupé"
        );
        assert_eq!(line_level(&t, Some(6)), "warn");
        assert_eq!(line_level("Started rtkc-station.service", Some(6)), "info");
        assert_eq!(
            line_level("Main process exited, code=killed", Some(4)),
            "warn"
        );
        assert_eq!(line_level("x", Some(3)), "error");
        assert_eq!(dur(90_000), "1 j 1 h");
        assert_eq!(dur(3_700), "1 h 1 min");
        assert_eq!(dur(42), "42 s");
    }

    #[test]
    fn journal_en_texte() {
        let v = json!({"lines": [{"at_utc": "t", "level": "warn", "target": "service",
            "message": redact::text("ntrip://base:secret123@caster.example.org:2101/MP refusé")}],
            "reason": "journal non lisible"});
        let t = lines_text(&v);
        assert!(t.contains("t WARN  service ntrip://base:•••@caster.example.org:2101/MP refusé"));
        assert!(t.contains("(non disponible : journal non lisible)"));
    }

    #[test]
    fn chemins_de_donnees() {
        let cfg = Config::parse(
            r#"
[[pipeline]]
id = "A"
[[pipeline.input]]
kind = "serial"
device = "/dev/ttyACM0"
[[pipeline.output]]
kind = "rinex"
dir = "enregistrements"
[[pipeline.output]]
kind = "ntrip"
host = "caster.example.org"
mountpoint = "MP"
"#,
        )
        .unwrap();
        let d = data_paths(&cfg, Path::new("/etc/rtkc-station"));
        let a = d.iter().find(|p| p.label == "archives").unwrap();
        assert!(a.relative);
        let s = storage_paths(&cfg, Path::new("/etc/rtkc-station"));
        assert!(s
            .iter()
            .any(|(l, p)| *l == "archives" && p == Path::new("/etc/rtkc-station/enregistrements")));
        let t = targets(&cfg);
        assert_eq!(t.len(), 1);
        assert_eq!((t[0].1.as_str(), t[0].2), ("caster.example.org", 2101));
    }
}

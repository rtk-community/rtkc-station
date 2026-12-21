//! Diagnostic des récepteurs, chaîne par chaîne : données, trames, messages, constellations,
//! signal, antenne, redémarrages, liaison USB, heure. Les constats déjà faits par les agents
//! (`agents.rs`) pour la même chaîne sont repris tels quels dans la ligne concernée, pas refaits.

use std::collections::{BTreeMap, VecDeque};

use serde_json::Value;

use super::kernel::{self, Cat, Line};
use super::{Check, Event};
use crate::state::PipelineStatus;

/// Fenêtre des taux de trames corrompues et d'octets illisibles.
const RATE_WINDOW_MS: i64 = 300_000;
/// Silence au-delà duquel une reprise sans débranchement compte comme une interruption.
const GAP_MS: i64 = 10_000;
const HOUR_MS: i64 = 3_600_000;
const DAY_MS: i64 = 24 * HOUR_MS;
const EVENTS_MAX: usize = 100;

/// C/N0 médian (dB-Hz, bande 1, satellites au-dessus de 15°) : avertissement, puis critique.
pub const CN0_WARN: f64 = 35.0;
pub const CN0_CRIT: f64 = 28.0;

/// Ce que l'on garde d'un pas à l'autre pour une chaîne.
#[derive(Debug, Clone, Default)]
pub struct Track {
    /// (instant, octets, trames, CRC, octets écartés) : cumuls de l'entrée active.
    window: VecDeque<(i64, u64, u64, u64, u64)>,
    connections: Option<u64>,
    last_frame_ms: Option<i64>,
    silent_since: Option<i64>,
    pub receiving_since: Option<i64>,
    rx_uptime: Option<u32>,
    /// Satellites par constellation, une mesure par minute (1 h).
    sats: VecDeque<(i64, BTreeMap<String, usize>)>,
    sys_gone: BTreeMap<String, i64>,
    latency: Option<i64>,
    pub events: VecDeque<Event>,
    since: BTreeMap<String, i64>,
}

impl Track {
    fn event(&mut self, at_ms: i64, kind: &'static str, text: String) {
        if self.events.len() >= EVENTS_MAX {
            self.events.pop_front();
        }
        self.events.push_back(Event { at_ms, kind, text });
    }

    fn count(&self, kind: &str, now: i64, within: i64) -> usize {
        self.events
            .iter()
            .filter(|e| e.kind == kind && now - e.at_ms <= within)
            .count()
    }

    fn last(&self, kinds: &[&str]) -> Option<&Event> {
        self.events.iter().rev().find(|e| kinds.contains(&e.kind))
    }

    /// Met à jour les cumuls et relève les événements (reconnexion du port, interruption du
    /// flux, redémarrage annoncé par le récepteur, saut de latence).
    pub fn observe(&mut self, p: &PipelineStatus, now: i64) {
        let Some(inp) = p
            .active_input
            .and_then(|i| p.inputs.get(i))
            .or(p.inputs.first())
        else {
            return;
        };
        // Port rouvert : le récepteur a disparu puis est revenu (USB), ou l'ouverture a échoué.
        if let Some(c) = self.connections {
            if inp.connections > c {
                self.event(
                    now,
                    "reconnect",
                    format!(
                        "port rouvert ({} fois depuis le démarrage de la station)",
                        inp.connections.saturating_sub(1)
                    ),
                );
            }
        }
        let reconnected = self.connections.is_some_and(|c| inp.connections > c);
        self.connections = Some(inp.connections);
        // Silence puis reprise sans réouverture du port : redémarrage ou blocage du récepteur.
        let age = inp.last_frame_ms.map(|t| now - t);
        match age {
            Some(a) if a >= GAP_MS => {
                self.silent_since
                    .get_or_insert(inp.last_frame_ms.unwrap_or(now));
            }
            Some(_) => {
                if let Some(s) = self.silent_since.take() {
                    if !reconnected && inp.state == "receiving" {
                        self.event(
                            now,
                            "gap",
                            format!(
                                "flux interrompu {} s puis repris sans débranchement",
                                (now - s) / 1000
                            ),
                        );
                    }
                }
            }
            None => {}
        }
        self.last_frame_ms = inp.last_frame_ms;
        if inp.state == "receiving" && age.is_some_and(|a| a < GAP_MS) {
            self.receiving_since.get_or_insert(now);
        } else if age.is_none_or(|a| a >= 60_000) {
            self.receiving_since = None;
        }
        // Temps de marche publié par le récepteur (Septentrio) : s'il recule, il a redémarré.
        if let Some(u) = inp
            .rx_health
            .filter(|_| inp.rx_health_ms.is_some_and(|t| now - t < 120_000))
            .and_then(|h| h.uptime_s)
        {
            if let Some(prev) = self.rx_uptime {
                if u + 30 < prev {
                    self.event(
                        now,
                        "reset",
                        format!("le récepteur a redémarré (en marche depuis {u} s)"),
                    );
                }
            }
            self.rx_uptime = Some(u);
        }
        // Latence : un saut de plus d'une seconde d'un pas à l'autre trahit un saut d'heure.
        if let Some(l) = p.obs.latency_ms {
            if let Some(prev) = self.latency {
                if (l - prev).abs() > 1000 && age.is_some_and(|a| a < GAP_MS) {
                    self.event(
                        now,
                        "time_jump",
                        format!(
                            "décalage d'heure de {:+.1} s entre le récepteur et la station",
                            (l - prev) as f64 / 1000.0
                        ),
                    );
                }
            }
            self.latency = Some(l);
        }
        self.window.push_back((
            now,
            inp.bytes,
            inp.frames,
            inp.crc_errors,
            inp.discarded_bytes,
        ));
        while self
            .window
            .front()
            .is_some_and(|w| now - w.0 > RATE_WINDOW_MS)
        {
            self.window.pop_front();
        }
        if self.sats.back().is_none_or(|s| now - s.0 >= 60_000) {
            self.sats.push_back((now, p.obs.satellites.clone()));
            while self.sats.front().is_some_and(|s| now - s.0 > HOUR_MS) {
                self.sats.pop_front();
            }
        }
    }

    /// Instant d'apparition d'un constat (gardé tant que la ligne n'est pas revenue à « bon »).
    pub fn since(&mut self, key: &str, level: &str, now: i64) -> Option<i64> {
        if matches!(level, "ok" | "unknown") {
            self.since.remove(key);
            None
        } else {
            Some(*self.since.entry(key.to_string()).or_insert(now))
        }
    }
}

/// Port série d'un libellé d'entrée (`série /dev/ttyACM0 à 115200 bauds`).
pub fn serial_device(label: &str) -> Option<&str> {
    let rest = label.strip_prefix("série ")?;
    Some(rest.split(" à ").next().unwrap_or(rest))
}

/// Système d'un type MSM ou d'éphéméride.
pub fn msm_sys(t: u16) -> Option<char> {
    Some(match t {
        1071..=1077 => 'G',
        1081..=1087 => 'R',
        1091..=1097 => 'E',
        1101..=1107 => 'S',
        1111..=1117 => 'J',
        1121..=1127 => 'C',
        1131..=1137 => 'I',
        _ => return None,
    })
}

pub fn eph_sys(t: u16) -> Option<char> {
    Some(match t {
        1019 => 'G',
        1020 => 'R',
        1045 | 1046 => 'E',
        1042 => 'C',
        1044 => 'J',
        1041 => 'I',
        _ => return None,
    })
}

pub fn sys_name(s: &str) -> &'static str {
    crate::agents::sys_name(s)
}

/// Informations USB d'un port série (lues dans /sys, sans numéro de série).
#[derive(Debug, Clone, Default, serde::Serialize)]
pub struct UsbLink {
    pub port: String,
    pub product: String,
    pub speed_mbps: Option<u32>,
}

/// Port USB (`1-1.2`) et produit d'un périphérique série (`/dev/serial/by-id/…`, `/dev/ttyACM0`).
pub fn usb_link(device: &str) -> Option<UsbLink> {
    let dev = std::fs::canonicalize(device).ok()?;
    let name = dev.file_name()?.to_string_lossy().to_string();
    let sys = std::fs::canonicalize(format!("/sys/class/tty/{name}/device")).ok()?;
    // Le dossier de l'interface (`1-1.2:1.0`) ; le parent (`1-1.2`) est l'appareil USB.
    let mut d = sys.as_path();
    loop {
        let n = d.file_name()?.to_string_lossy().to_string();
        if !n.contains(':') && n.contains('-') && d.join("idVendor").exists() {
            let read = |f: &str| {
                std::fs::read_to_string(d.join(f))
                    .map(|s| s.trim().to_string())
                    .unwrap_or_default()
            };
            let product = format!("{} {}", read("manufacturer"), read("product"))
                .trim()
                .to_string();
            return Some(UsbLink {
                port: n,
                product,
                speed_mbps: read("speed").parse::<f64>().ok().map(|s| s as u32),
            });
        }
        d = d.parent()?;
    }
}

fn worse(a: &'static str, b: &'static str) -> &'static str {
    let r = |l: &str| match l {
        "critical" => 4,
        "warning" => 3,
        "info" => 2,
        "ok" => 1,
        _ => 0,
    };
    if r(b) > r(a) {
        b
    } else {
        a
    }
}

/// Reprend dans une ligne les diagnostics des agents qui la concernent.
fn merge_agents(c: &mut Check, diags: &[&Value]) {
    for d in diags {
        let lvl = match d["level"].as_str() {
            Some("critical") => "critical",
            Some("warning") => "warning",
            _ => "info",
        };
        c.level = worse(c.level, lvl);
        let title = d["title"].as_str().unwrap_or("");
        let cause = d["cause"].as_str().unwrap_or("");
        c.detail = format!("{} · agents : {title}", c.detail);
        if c.cause.is_none() && !cause.is_empty() {
            c.cause = Some(cause.to_string());
        }
        for a in d["actions"].as_array().into_iter().flatten() {
            if let Some(a) = a.as_str() {
                if !c.check.iter().any(|x| x == a) {
                    c.check.push(a.to_string());
                }
            }
        }
        c.source = Some("agents".into());
    }
}

/// Ligne de diagnostic de chaque domaine pour une chaîne.
pub fn evaluate(
    p: &PipelineStatus,
    t: &mut Track,
    now: i64,
    agents: &[Value],
    usb: Option<&UsbLink>,
    klines: &[Line],
    host_clock_jumps: &[Event],
) -> Vec<Check> {
    let id = p.id.as_str();
    let inp = p
        .active_input
        .and_then(|i| p.inputs.get(i))
        .or(p.inputs.first());
    let mine: Vec<&Value> = agents
        .iter()
        .filter(|d| {
            d["chains"]
                .as_array()
                .is_some_and(|c| c.iter().any(|x| x.as_str() == Some(id)))
        })
        .collect();
    let of = |pred: &dyn Fn(&str) -> bool| -> Vec<&Value> {
        mine.iter()
            .copied()
            .filter(|d| pred(d["class"].as_str().unwrap_or("")))
            .collect()
    };
    let mut out = Vec::new();
    let mut push = |t: &mut Track, mut c: Check| {
        c.since_ms = t.since(&c.key, c.level, now);
        out.push(c);
    };
    let suspended = !p.inputs.is_empty() && p.inputs.iter().all(|i| i.state == "disabled");
    let unplugged = crate::state::unplugged(p);

    // 1. Données reçues.
    let mut c = Check::new("donnees", "Données reçues");
    match inp {
        _ if suspended => {
            c.level = "info";
            c.detail = "chaîne suspendue dans les réglages : rien n'est lu".into();
        }
        _ if unplugged => {
            c.level = "warning";
            c.detail = "récepteur débranché : la station attend son retour".into();
            c.cause =
                Some("câble USB retiré, récepteur hors tension ou port USB défaillant".into());
            c.check = vec![
                "Vérifier que le récepteur est sous tension (voyant)".into(),
                "Rebrancher le câble USB, ou essayer un autre port".into(),
                "Micro-ordinateur › Appareils USB : le récepteur doit y figurer".into(),
            ];
        }
        None => {
            c.level = "unknown";
            c.detail = "aucune entrée déclarée".into();
        }
        Some(i) if i.state == "maintenance" => {
            c.level = "info";
            c.detail = "récepteur en maintenance : lecture suspendue".into();
        }
        Some(i) if i.bytes == 0 => {
            c.level = "critical";
            c.detail = match &i.last_error {
                Some(e) => format!("rien n'arrive du récepteur ({})", super::redact::text(e)),
                None => "port ouvert mais rien n'arrive : port silencieux".into(),
            };
            c.cause = Some("récepteur éteint, mauvais port, ou récepteur qui n'émet rien sur ce port (messages non configurés)".into());
            c.check = vec![
                "Vérifier l'alimentation du récepteur (voyant)".into(),
                format!("Vérifier le port de la chaîne {id} (Réglages)"),
                "Récepteur › Écouter : voir ce qu'il émet".into(),
            ];
        }
        Some(i) if i.frames == 0 => {
            c.level = "critical";
            c.detail = format!("{} octets reçus mais aucune trame lisible", i.bytes);
            c.cause = Some("vitesse du port différente de celle du récepteur, ou format non reconnu (NMEA seul, protocole propriétaire non activé)".into());
            c.check = vec![
                "Réglages : vitesse du port (essayer 115 200, 460 800, 921 600 bauds)".into(),
                "Récepteur › Écouter : le format détecté s'affiche".into(),
            ];
        }
        Some(i) => {
            let age = i.last_frame_ms.map(|x| (now - x) / 1000).unwrap_or(0);
            if age > 30 {
                c.level = "critical";
                c.detail = format!("récepteur muet depuis {age} s");
                c.cause = Some(
                    "récepteur figé ou redémarré, câble arraché, ou messages désactivés".into(),
                );
                c.check = vec![
                    "Récepteur › Écouter".into(),
                    "Débrancher et rebrancher le récepteur s'il est figé".into(),
                ];
            } else {
                c.level = "ok";
                c.detail = format!("{} trames reçues ; dernière il y a {age} s", i.frames);
            }
        }
    }
    merge_agents(
        &mut c,
        &of(&|k| {
            matches!(
                k,
                "flux.receiver_silent" | "flux.input_down" | "flux.unplugged_long"
            )
        }),
    );
    push(t, c);

    // 2. Trames lisibles.
    let mut c = Check::new("trames", "Trames intactes");
    match (t.window.front(), t.window.back()) {
        (Some(a), Some(b)) if b.1 > a.1 => {
            let bytes = b.1 - a.1;
            let frames = b.2.saturating_sub(a.2);
            let crc = b.3.saturating_sub(a.3);
            let disc = b.4.saturating_sub(a.4);
            let ratio = disc as f64 / bytes as f64;
            let mins = ((b.0 - a.0) as f64 / 60_000.0).max(0.1);
            c.detail = format!(
                "{crc} trame(s) corrompue(s) et {:.1} % d'octets illisibles sur {mins:.0} min",
                ratio * 100.0
            );
            let cause = "vitesse du port mal réglée, câble trop long ou de mauvaise qualité, deux programmes qui lisent le même port, ou messages autres que RTCM (NMEA) mêlés au flux";
            if ratio > 0.3 || crc > 0 && crc * 20 > frames {
                c.level = "warning";
                c.cause = Some(cause.into());
                c.check = vec![
                    "Réglages : vitesse du port identique à celle du récepteur".into(),
                    "Changer le câble USB (court, blindé)".into(),
                    "Vérifier qu'aucun autre programme (ancien str2str, RTKBase) n'ouvre le port"
                        .into(),
                ];
            } else if ratio > 0.05 || crc > 0 {
                c.level = "info";
                c.cause = Some(cause.into());
            } else {
                c.level = "ok";
            }
        }
        _ => {
            c.level = "unknown";
            c.detail = "pas de données récentes à contrôler".into();
        }
    }
    push(t, c);

    // 3. Messages.
    let mut c = Check::new(
        "messages",
        "Messages RTCM (position, observations, éphémérides)",
    );
    let recent = |ty: u16, ms: i64| p.types.get(&ty).is_some_and(|s| now - s.last_ms <= ms);
    let msm: Vec<char> = {
        let mut v: Vec<char> = p
            .types
            .iter()
            .filter(|(k, s)| now - s.last_ms <= 30_000 && msm_sys(**k).is_some())
            .filter_map(|(k, _)| msm_sys(*k))
            .collect();
        v.dedup();
        v
    };
    let eph: Vec<char> = {
        let mut v: Vec<char> = p
            .types
            .iter()
            .filter(|(k, s)| now - s.last_ms <= 900_000 && eph_sys(**k).is_some())
            .filter_map(|(k, _)| eph_sys(*k))
            .collect();
        v.sort();
        v.dedup();
        v
    };
    let pos = recent(1005, 60_000)
        || recent(1006, 60_000)
        || matches!(p.obs.position_source, Some("declared" | "injected"));
    let long_enough = t.receiving_since.is_some_and(|s| now - s >= 900_000);
    let names = |v: &[char]| {
        v.iter()
            .map(|c| sys_name(&c.to_string()))
            .collect::<Vec<_>>()
            .join(", ")
    };
    let mut missing = Vec::new();
    if msm.is_empty() {
        missing.push("observations MSM");
    }
    if !pos {
        missing.push("position de la base (1005/1006)");
    }
    if eph.is_empty() && long_enough {
        missing.push("éphémérides");
    }
    let no_eph: Vec<char> = msm.iter().copied().filter(|s| !eph.contains(s)).collect();
    if inp.is_none_or(|i| i.frames == 0) || suspended || unplugged {
        c.level = "unknown";
        c.detail = "aucune trame à contrôler".into();
    } else if !missing.is_empty() {
        c.level = if msm.is_empty() {
            "critical"
        } else {
            "warning"
        };
        c.detail = format!("absent du flux : {}", missing.join(", "));
        c.cause = Some(if msm.is_empty() {
            "le récepteur n'émet pas d'observations RTCM 3 MSM (non activées, ou il n'émet que de la navigation / du NMEA) : les mobiles ne peuvent rien corriger".into()
        } else if !pos {
            "sans 1005/1006, les mobiles ne connaissent pas la position de la base : activer 1005 dans le récepteur ou déclarer la position de la station".into()
        } else {
            "aucune éphéméride émise : certains mobiles et le hub en ont besoin pour démarrer vite"
                .into()
        });
        c.check = vec![
            "Système › Récepteur › Configurer : remettre les messages conseillés".into(),
            "Onglet Flux : liste des messages reçus".into(),
        ];
    } else if !no_eph.is_empty() && long_enough {
        c.level = "info";
        c.detail = format!(
            "observations {} ; éphémérides absentes pour {}",
            names(&msm),
            names(&no_eph)
        );
    } else {
        c.level = "ok";
        c.detail = format!(
            "observations {}{}{}",
            names(&msm),
            if pos { " ; position 1005/1006" } else { "" },
            if eph.is_empty() {
                String::new()
            } else {
                format!(" ; éphémérides {}", names(&eph))
            }
        );
    }
    push(t, c);

    // 4. Constellations.
    let mut c = Check::new("constellations", "Constellations et satellites");
    let now_sats = &p.obs.satellites;
    let total: usize = now_sats.values().sum();
    let mut best: BTreeMap<String, usize> = BTreeMap::new();
    let mut best_total = 0usize;
    for (_, m) in &t.sats {
        for (k, v) in m {
            let e = best.entry(k.clone()).or_default();
            *e = (*e).max(*v);
        }
        best_total = best_total.max(m.values().sum());
    }
    let gone: Vec<String> = best
        .iter()
        .filter(|(k, v)| **v >= 4 && now_sats.get(*k).copied().unwrap_or(0) == 0)
        .map(|(k, _)| k.clone())
        .collect();
    for g in &gone {
        t.sys_gone.entry(g.clone()).or_insert(now);
    }
    t.sys_gone.retain(|k, _| gone.contains(k));
    let list = now_sats
        .iter()
        .filter(|(_, v)| **v > 0)
        .map(|(k, v)| format!("{} {v}", sys_name(k)))
        .collect::<Vec<_>>()
        .join(" · ");
    if total == 0 && inp.is_none_or(|i| i.frames == 0) {
        c.level = "unknown";
        c.detail = "pas d'observations".into();
    } else if !gone.is_empty() {
        c.level = "warning";
        c.detail = format!(
            "{} disparu(s) du flux (présent(s) dans l'heure) ; maintenant : {}",
            gone.iter()
                .map(|g| sys_name(g))
                .collect::<Vec<_>>()
                .join(", "),
            if list.is_empty() {
                "aucun".into()
            } else {
                list.clone()
            }
        );
        c.cause = Some("constellation désactivée dans le récepteur (configuration, mise à jour du firmware), message MSM retiré, ou panne de la constellation (alors toutes les bases la perdent)".into());
        c.check = vec![
            "Système › Récepteur › Configurer : constellation et MSM activés".into(),
            "Comparer avec les autres bases du réseau (hub)".into(),
        ];
    } else if best_total >= 8 && total * 2 < best_total {
        c.level = "warning";
        c.detail = format!("{total} satellites contre {best_total} dans l'heure : {list}");
        c.cause = Some(
            "nouvelle obstruction, antenne ou câble qui faiblit, masque d'élévation modifié".into(),
        );
        c.check = vec!["Regarder la vue du ciel (onglet État)".into()];
    } else {
        c.level = "ok";
        c.detail = format!("{total} satellites : {list}");
    }
    merge_agents(
        &mut c,
        &of(&|k| k.starts_with("signal.sats") || k.starts_with("signal.sys_missing")),
    );
    push(t, c);

    // 5. Signal (C/N0, valeur absolue).
    let mut c = Check::new("signal", "Force du signal (C/N0)");
    let mut cn0: Vec<f64> = p
        .sky
        .iter()
        .filter(|s| s.el.is_none_or(|e| e >= 15.0))
        .filter_map(|s| {
            s.cnr
                .iter()
                .filter(|(k, _)| k.starts_with('1'))
                .map(|(_, v)| *v)
                .reduce(f64::max)
        })
        .filter(|v| *v > 0.0)
        .collect();
    cn0.sort_by(|a, b| a.total_cmp(b));
    if cn0.len() < 4 {
        c.level = "unknown";
        c.detail = "C/N0 non mesurable (moins de 4 satellites avec MSM4 ou MSM7)".into();
    } else {
        let med = cn0[cn0.len() / 2];
        c.detail = format!(
            "C/N0 médian en bande L1 : {med:.0} dB-Hz sur {} satellites (normal : 40 à 50)",
            cn0.len()
        );
        if med < CN0_WARN {
            c.level = if med < CN0_CRIT {
                "critical"
            } else {
                "warning"
            };
            c.cause = Some("signal faible sur tous les satellites : antenne, câble ou connecteur endommagé (eau), répartiteur sans amplification, antenne active non alimentée, ou neige sur l'antenne".into());
            c.check = vec![
                "Inspecter l'antenne et serrer les connecteurs".into(),
                "Vérifier l'état de l'antenne ci-dessous (court-circuit, circuit ouvert)".into(),
                "Essayer un autre câble d'antenne".into(),
            ];
        } else {
            c.level = "ok";
        }
    }
    merge_agents(
        &mut c,
        &of(&|k| k.starts_with("signal.cn0") || k.starts_with("signal.band_drop")),
    );
    push(t, c);

    // 6. Antenne.
    let mut c = Check::new("antenne", "Antenne (selon le récepteur)");
    let health = inp
        .filter(|i| i.rx_health_ms.is_some_and(|x| now - x < 120_000))
        .and_then(|i| i.rx_health.map(|h| (h, i.antenna_seen_ok)));
    use gnss_engine::rxhealth::Antenna;
    match health {
        None => {
            c.level = "unknown";
            c.detail = "état non publié par ce récepteur (Septentrio : ReceiverStatus ; u-blox : UBX-MON-RF ; Unicore : non disponible)".into();
        }
        Some((h, seen_ok)) => {
            let temp = h
                .temperature_c
                .map(|t| format!(" ; récepteur à {t:.0} °C"))
                .unwrap_or_default();
            match h.antenna {
                Antenna::Ok => {
                    c.level = "ok";
                    c.detail = format!("alimentée, courant normal{temp}");
                }
                Antenna::Short => {
                    c.level = "critical";
                    c.detail = format!("court-circuit ou surintensité{temp}");
                    c.cause = Some(
                        "câble d'antenne écrasé, connecteur humide ou antenne en panne".into(),
                    );
                    c.check = vec![
                        "Débrancher l'antenne, sécher et contrôler les connecteurs".into(),
                        "Essayer un autre câble ou une autre antenne".into(),
                    ];
                }
                Antenna::Open => {
                    c.level = "critical";
                    c.detail = format!("circuit ouvert{temp}");
                    c.cause = Some("câble d'antenne coupé ou débranché".into());
                    c.check = vec!["Vérifier le câble et les connecteurs d'antenne".into()];
                }
                Antenna::NoCurrent if seen_ok => {
                    c.level = "critical";
                    c.detail =
                        format!("l'antenne ne tire plus de courant alors qu'elle en tirait{temp}");
                    c.cause = Some("câble coupé ou débranché".into());
                    c.check = vec!["Vérifier le câble et les connecteurs d'antenne".into()];
                }
                Antenna::NoCurrent => {
                    c.level = "info";
                    c.detail = format!("aucun courant tiré (antenne passive, ou port d'un répartiteur sans courant continu){temp}");
                }
                Antenna::Unknown => {
                    c.level = "unknown";
                    c.detail = format!("le récepteur ne surveille pas l'antenne{temp}");
                }
            }
        }
    }
    push(t, c);

    // 7. Redémarrages et interruptions.
    let mut c = Check::new("redemarrages", "Redémarrages et interruptions du récepteur");
    let h1 = t.count("reset", now, HOUR_MS) + t.count("gap", now, HOUR_MS);
    let d1 = t.count("reset", now, DAY_MS) + t.count("gap", now, DAY_MS);
    let up = t
        .rx_uptime
        .filter(|u| *u > 0)
        .map(|u| format!(" ; récepteur en marche depuis {}", super::dur(u as i64)))
        .unwrap_or_default();
    if d1 == 0 {
        c.level = "ok";
        c.detail = format!("aucune interruption relevée{up}");
    } else {
        c.level = if h1 > 0 { "warning" } else { "info" };
        let last = t
            .last(&["reset", "gap"])
            .map(|e| e.text.clone())
            .unwrap_or_default();
        c.detail = format!("{d1} sur 24 h (dernière : {last}){up}");
        c.cause = Some("redémarrage du récepteur (chute de tension sur l'USB, alimentation insuffisante), blocage du récepteur ou reconfiguration".into());
        c.check = vec![
            "Micro-ordinateur › Alimentation : sous-tension ?".into(),
            "Alimenter le récepteur par un hub USB alimenté".into(),
        ];
    }
    push(t, c);

    // 8. Liaison USB.
    let mut c = Check::new("usb", "Liaison USB");
    let dev = inp.and_then(|i| serial_device(&i.label));
    match (dev, usb) {
        (None, _) => {
            c.level = "unknown";
            c.detail = "entrée qui n'est pas un port série".into();
        }
        (Some(_), None) if unplugged => {
            c.level = "warning";
            c.detail = "périphérique absent".into();
        }
        (Some(d), None) => {
            c.level = "unknown";
            c.detail = format!("{d} : pas un appareil USB, ou port USB illisible");
        }
        (Some(_), Some(u)) => {
            let port_lines: Vec<&Line> = klines
                .iter()
                .filter(|l| kernel::usb_port(&l.text) == Some(u.port.as_str()))
                .collect();
            let kcount = |cat: Cat, within: i64| {
                port_lines
                    .iter()
                    .filter(|l| {
                        kernel::classify(&l.text, l.priority) == Some(cat)
                            && l.at_ms.is_none_or(|a| now - a <= within)
                    })
                    .count()
            };
            let disc_h = kcount(Cat::UsbDisconnect, HOUR_MS);
            let disc_d = kcount(Cat::UsbDisconnect, DAY_MS);
            let errs = kcount(Cat::UsbEnumError, DAY_MS) + kcount(Cat::UsbReset, DAY_MS);
            let rec_h = t.count("reconnect", now, HOUR_MS);
            let rec_d = t.count("reconnect", now, DAY_MS);
            let speed = u
                .speed_mbps
                .map(|s| format!(", {s} Mb/s"))
                .unwrap_or_default();
            c.detail = format!(
                "port USB {} ({}{speed}) ; 24 h : {} déconnexion(s) vue(s) par le noyau, {} réouverture(s) du port, {} erreur(s) USB",
                u.port,
                if u.product.is_empty() { "appareil" } else { &u.product },
                disc_d,
                rec_d,
                errs
            );
            if disc_h > 0 || rec_h > 0 {
                c.level = "warning";
            } else if disc_d > 0 || rec_d > 0 || errs > 0 {
                c.level = "info";
            } else {
                c.level = "ok";
            }
            if c.level != "ok" {
                c.cause = Some("câble USB abîmé ou trop long, connecteur lâche, port USB partagé ou hub non alimenté, ou récepteur qui se coupe (alimentation)".into());
                c.check = vec![
                    "Changer le câble USB (court, blindé) ou le port".into(),
                    "Brancher le récepteur sur un hub USB alimenté".into(),
                    "Journaux › Noyau : lignes « USB disconnect »".into(),
                ];
            }
        }
    }
    merge_agents(&mut c, &of(&|k| k == "flux.input_flapping"));
    push(t, c);

    // 9. Heure.
    let mut c = Check::new("horloge", "Heure du récepteur et de la station");
    let jumps_h = t.count("time_jump", now, HOUR_MS)
        + host_clock_jumps
            .iter()
            .filter(|e| now - e.at_ms <= HOUR_MS)
            .count();
    let lat = p.obs.latency_ms;
    match lat {
        None => {
            c.level = "unknown";
            c.detail = "pas d'époque d'observation pour comparer".into();
        }
        Some(l) => {
            c.detail = format!("écart époque → réception : {:.2} s", l as f64 / 1000.0);
            if !(-1000..=10_000).contains(&l) || jumps_h > 0 {
                c.level = "warning";
                if let Some(e) = t
                    .last(&["time_jump"])
                    .or(host_clock_jumps.last())
                    .filter(|_| jumps_h > 0)
                {
                    c.detail = format!("{} ; dernier saut : {}", c.detail, e.text);
                }
                c.cause = Some("heure de la station fausse ou corrigée brutalement (NTP), ou récepteur sans heure GNSS valable (antenne, redémarrage)".into());
                c.check = vec![
                    "Réseau › Horloge : synchronisation NTP".into(),
                    "Vérifier que le récepteur a une position (antenne)".into(),
                ];
            } else {
                c.level = "ok";
            }
        }
    }
    push(t, c);
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::state::{InputStatus, TypeStat};
    use serde_json::json;

    fn pipe(now: i64) -> PipelineStatus {
        let mut p = PipelineStatus {
            id: "A".into(),
            position_declared: false,
            active_input: Some(0),
            inputs: vec![InputStatus::new("série /dev/ttyACM0 à 115200 bauds".into())],
            outputs: vec![],
            frames_out: 0,
            filtered: 0,
            rewritten: 0,
            injected: 0,
            standby_frames: 0,
            switches: 0,
            switch_times_ms: vec![],
            types: Default::default(),
            obs: Default::default(),
            sky: vec![],
            sky_position: None,
            autonomous_position: None,
            antenna_group: None,
            complete: None,
        };
        let i: &mut InputStatus = &mut p.inputs[0];
        i.state = "receiving";
        i.bytes = 10_000;
        i.frames = 100;
        i.connections = 1;
        i.last_frame_ms = Some(now - 500);
        p
    }

    fn get<'a>(v: &'a [Check], k: &str) -> &'a Check {
        v.iter().find(|c| c.key == k).unwrap()
    }

    #[test]
    fn port_silencieux_puis_mauvaise_vitesse() {
        let now = 1_000_000_000;
        let mut p = pipe(now);
        p.inputs[0].bytes = 0;
        p.inputs[0].frames = 0;
        p.inputs[0].last_frame_ms = None;
        let mut t = Track::default();
        t.observe(&p, now);
        let v = evaluate(&p, &mut t, now, &[], None, &[], &[]);
        assert_eq!(get(&v, "donnees").level, "critical");
        assert!(get(&v, "donnees").detail.contains("silencieux"));
        assert!(get(&v, "donnees").since_ms.is_some());
        // Des octets, aucune trame : vitesse.
        p.inputs[0].bytes = 5000;
        let v = evaluate(&p, &mut t, now + 5000, &[], None, &[], &[]);
        let d = get(&v, "donnees");
        assert!(d.detail.contains("aucune trame lisible"));
        assert!(d.check[0].contains("vitesse"));
        // Depuis : gardé.
        assert_eq!(d.since_ms, Some(now));
    }

    #[test]
    fn octets_illisibles_et_messages_manquants() {
        let now = 1_000_000_000;
        let mut p = pipe(now);
        let mut t = Track::default();
        t.observe(&p, now - 60_000);
        p.inputs[0].bytes = 20_000;
        p.inputs[0].frames = 150;
        p.inputs[0].discarded_bytes = 5_000;
        p.types.insert(
            1077,
            TypeStat {
                count: 50,
                last_ms: now - 1000,
            },
        );
        t.observe(&p, now);
        let v = evaluate(&p, &mut t, now, &[], None, &[], &[]);
        assert_eq!(get(&v, "trames").level, "warning");
        let m = get(&v, "messages");
        assert_eq!(m.level, "warning");
        assert!(m.detail.contains("1005"));
        p.types.insert(
            1005,
            TypeStat {
                count: 5,
                last_ms: now - 1000,
            },
        );
        p.types.insert(
            1019,
            TypeStat {
                count: 5,
                last_ms: now - 1000,
            },
        );
        let v = evaluate(&p, &mut t, now, &[], None, &[], &[]);
        assert_eq!(get(&v, "messages").level, "ok");
        assert!(get(&v, "messages").detail.contains("GPS"));
    }

    #[test]
    fn interruption_reconnexion_et_constellation_perdue() {
        let now = 1_000_000_000;
        let mut p = pipe(now);
        p.obs.satellites = BTreeMap::from([("G".into(), 10), ("E".into(), 8)]);
        let mut t = Track::default();
        t.observe(&p, now);
        // Silence de 20 s, puis reprise sans réouverture : interruption.
        p.inputs[0].last_frame_ms = Some(now);
        t.observe(&p, now + 20_000);
        p.inputs[0].last_frame_ms = Some(now + 69_000);
        p.obs.satellites = BTreeMap::from([("G".into(), 10)]);
        t.observe(&p, now + 70_000);
        // Port rouvert.
        p.inputs[0].connections = 2;
        t.observe(&p, now + 75_000);
        let v = evaluate(&p, &mut t, now + 75_000, &[], None, &[], &[]);
        assert_eq!(get(&v, "redemarrages").level, "warning");
        assert!(get(&v, "redemarrages")
            .detail
            .contains("sans débranchement"));
        let c = get(&v, "constellations");
        assert_eq!(c.level, "warning");
        assert!(c.detail.contains("Galileo"));
    }

    #[test]
    fn signal_faible_et_constat_des_agents_repris() {
        let now = 1_000_000_000;
        let mut p = pipe(now);
        for k in 0..8 {
            p.sky.push(crate::sky::SatView {
                sat: format!("G{k:02}"),
                sys: "G".into(),
                az: None,
                el: Some(40.0),
                cnr: BTreeMap::from([("1C".into(), 30.0)]),
            });
        }
        let mut t = Track::default();
        t.observe(&p, now);
        let agents = vec![
            json!({"class": "signal.cn0_low", "chains": ["A"], "level": "critical",
            "title": "Signal affaibli sur toutes les bandes", "cause": "antenne", "actions": ["Inspecter l'antenne et son câble"]}),
        ];
        let v = evaluate(&p, &mut t, now, &agents, None, &[], &[]);
        let s = get(&v, "signal");
        assert_eq!(s.level, "critical");
        assert!(s.detail.contains("30 dB-Hz"));
        assert_eq!(s.source.as_deref(), Some("agents"));
        assert!(s
            .check
            .iter()
            .any(|x| x == "Inspecter l'antenne et son câble"));
    }

    #[test]
    fn deconnexions_usb_du_noyau() {
        let now = 1_762_855_300_000;
        let p = pipe(now);
        let mut t = Track::default();
        t.observe(&p, now);
        let k = vec![
            Line {
                at_ms: Some(now - 60_000),
                priority: Some(6),
                text: "usb 1-1.2: USB disconnect, device number 5".into(),
            },
            Line {
                at_ms: Some(now - 60_000),
                priority: Some(6),
                text: "usb 1-1.3: USB disconnect, device number 7".into(),
            },
        ];
        let u = UsbLink {
            port: "1-1.2".into(),
            product: "Septentrio mosaic-X5".into(),
            speed_mbps: Some(480),
        };
        let v = evaluate(&p, &mut t, now, &[], Some(&u), &k, &[]);
        let c = get(&v, "usb");
        assert_eq!(c.level, "warning");
        assert!(c.detail.contains("1 déconnexion"));
        assert_eq!(
            serial_device("série /dev/serial/by-id/usb-x à 115200 bauds"),
            Some("/dev/serial/by-id/usb-x")
        );
    }
}

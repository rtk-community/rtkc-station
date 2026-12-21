//! État partagé, lu par l'API locale et les deux interfaces. Horodatages en ms Unix.

use crate::sync::Recover;
use serde::Serialize;
use std::collections::BTreeMap;
use std::sync::{Arc, Mutex};

use crate::Edition;

pub fn now_ms() -> i64 {
    gnss_codec::time::now_unix_ms()
}

#[derive(Debug, Clone, Serialize, Default)]
pub struct TypeStat {
    pub count: u64,
    pub last_ms: i64,
}

#[derive(Debug, Clone, Serialize)]
pub struct InputStatus {
    pub label: String,
    /// `connecting`, `receiving`, `silent`, `error`.
    pub state: &'static str,
    pub bytes: u64,
    pub frames: u64,
    pub crc_errors: u64,
    pub discarded_bytes: u64,
    pub last_frame_ms: Option<i64>,
    /// Depuis quand l'entrée est dans son état actuel (débranchée depuis…).
    pub state_since_ms: Option<i64>,
    pub connections: u64,
    pub last_error: Option<String>,
    /// Données brutes u-blox (UBX) converties en RTCM 3 par la station.
    pub ubx: bool,
    /// Données brutes Septentrio (SBF) converties en RTCM 3 par la station.
    pub sbf: bool,
    /// État matériel publié par le récepteur (antenne, température, charge, brouillage) :
    /// `ReceiverStatus` Septentrio ou `UBX-MON-RF` u-blox, s'il les émet sur ce port.
    pub rx_health: Option<gnss_engine::rxhealth::RxHealth>,
    pub rx_health_ms: Option<i64>,
    /// L'antenne a tiré du courant depuis le démarrage : ne plus en tirer ensuite est une coupure
    /// (alors qu'un port de séparateur sans courant continu n'en tire jamais).
    pub antenna_seen_ok: bool,
}

impl InputStatus {
    pub fn new(label: String) -> Self {
        Self {
            label,
            state: "connecting",
            bytes: 0,
            frames: 0,
            crc_errors: 0,
            discarded_bytes: 0,
            last_frame_ms: None,
            state_since_ms: None,
            connections: 0,
            last_error: None,
            ubx: false,
            sbf: false,
            rx_health: None,
            rx_health_ms: None,
            antenna_seen_ok: false,
        }
    }
}

#[derive(Debug, Clone, Serialize)]
pub struct OutputStatus {
    pub label: String,
    /// Genre (`Output::kind`) : seules les sorties `ntrip` sont comptées comme casters.
    pub kind: &'static str,
    /// Nom court déclaré (« centipede », « hub »…).
    pub name: Option<String>,
    /// Antenne présentée : `declared` ou `null` (ADVNULLANTENNA).
    pub antenna: &'static str,
    /// `waiting_data`, `connecting`, `connected`, `retry`, `auth_refused`, `not_found`, `conflict`,
    /// `listening` (serveur TCP), `writing` (fichiers), `error`.
    pub state: &'static str,
    pub connected_since_ms: Option<i64>,
    pub bytes_sent: u64,
    pub frames_sent: u64,
    pub sessions: u64,
    pub next_retry_ms: Option<i64>,
    pub last_error: Option<String>,
    /// Indice (pas une preuve) qu'une autre machine alimente ce point de montage (document 7).
    pub conflict_hint: bool,
    /// Trames perdues parce que la sortie n'a pas suivi.
    pub lagged_frames: u64,
    /// Clients connectés (serveur TCP).
    pub clients: usize,
}

impl OutputStatus {
    pub fn new(label: String) -> Self {
        Self {
            label,
            kind: "ntrip",
            name: None,
            antenna: "declared",
            state: "waiting_data",
            connected_since_ms: None,
            bytes_sent: 0,
            frames_sent: 0,
            sessions: 0,
            next_retry_ms: None,
            last_error: None,
            conflict_hint: false,
            lagged_frames: 0,
            clients: 0,
        }
    }
}

#[derive(Debug, Clone, Serialize, Default)]
pub struct ObsSummary {
    /// Satellites du dernier MSM, par constellation (G, R, E, C, J, S, I).
    pub satellites: BTreeMap<String, usize>,
    /// Bandes observées par constellation.
    pub bands: BTreeMap<String, Vec<String>>,
    /// Latence du dernier MSM (ms) : heure de réception − heure de l'époque.
    pub latency_ms: Option<i64>,
    pub station_id: Option<u16>,
    /// Position du flux : `receiver` (1005/1006 du récepteur), `declared` (réécrite d'après la
    /// configuration), `injected` (émise par la station), ou absente.
    pub position_source: Option<&'static str>,
    /// Écart (m) entre la position fixe que le récepteur émet (sa propre 1005/1006) et la
    /// position déclarée que la station réécrit ; absent sans position déclarée, sans 1005 du
    /// récepteur, ou si le récepteur n'a pas de position fixe (zéro).
    pub receiver_offset_m: Option<f64>,
    pub hardware_declared: bool,
    /// Époque en cours par constellation, avec ses satellites et bandes : un MSM découpé en
    /// plusieurs messages (indicateur « message multiple », BeiDou à 64 cellules) est compté en
    /// entier, pas seulement son dernier morceau.
    #[serde(skip)]
    pub pending: BTreeMap<String, PendingEpoch>,
}

/// Satellites et bandes déjà vus pour l'époque en cours d'une constellation.
#[derive(Debug, Clone, Default)]
pub struct PendingEpoch {
    pub epoch: Option<gnss_codec::msm::MsmEpoch>,
    pub sats: std::collections::BTreeSet<u8>,
    pub bands: std::collections::BTreeSet<&'static str>,
}

/// Fenêtre des bascules comptées pour la télémétrie.
pub const SWITCH_WINDOW_MS: i64 = 3_600_000;

#[derive(Debug, Clone, Serialize)]
pub struct PipelineStatus {
    pub id: String,
    /// La chaîne déclare sa coordonnée dans station.toml (la correction du hub peut s'y appliquer).
    #[serde(default)]
    pub position_declared: bool,
    pub active_input: Option<usize>,
    pub inputs: Vec<InputStatus>,
    pub outputs: Vec<OutputStatus>,
    pub frames_out: u64,
    pub filtered: u64,
    pub rewritten: u64,
    pub injected: u64,
    /// Trames d'une entrée de secours écartées tant que l'entrée principale est vivante.
    pub standby_frames: u64,
    pub switches: u64,
    /// Instants des dernières bascules (une heure glissante), pour la télémétrie.
    #[serde(skip)]
    pub switch_times_ms: Vec<i64>,
    pub types: BTreeMap<u16, TypeStat>,
    pub obs: ObsSummary,
    /// Vue polaire : satellites observés, avec azimut et élévation quand ils sont calculables.
    pub sky: Vec<crate::sky::SatView>,
    /// Position utilisée pour la vue polaire : `declared`, `receiver` ou absente.
    pub sky_position: Option<&'static str>,
    pub autonomous_position: Option<crate::autonomous::AutonomousView>,
    /// Groupe d'antenne (récepteurs sur une même antenne, comparés entre eux).
    pub antenna_group: Option<String>,
    /// Complément de constellations (Master) : chaînes qui complètent, constellations prises en
    /// ce moment chez elles, MSM et éphémérides ajoutés.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub complete: Option<CompleteStatus>,
}

/// État du complément de constellations d'une chaîne.
#[derive(Debug, Clone, Serialize, Default)]
pub struct CompleteStatus {
    pub from: Vec<String>,
    pub missing: Vec<char>,
    pub added: u64,
}

impl PipelineStatus {
    /// Note une bascule entre récepteurs (compteur total et fenêtre d'une heure).
    pub fn note_switch(&mut self, now: i64) {
        self.switches += 1;
        self.switch_times_ms.retain(|t| now - *t < SWITCH_WINDOW_MS);
        self.switch_times_ms.push(now);
        if self.switch_times_ms.len() > 200 {
            self.switch_times_ms.remove(0);
        }
    }

    /// Bascules de la dernière heure.
    pub fn switches_last_hour(&self, now: i64) -> usize {
        self.switch_times_ms
            .iter()
            .filter(|t| now - **t < SWITCH_WINDOW_MS)
            .count()
    }
}

pub type PipelineHandle = Arc<Mutex<PipelineStatus>>;

pub struct Shared {
    pub edition: Edition,
    pub name: String,
    pub started_ms: i64,
    pub pipelines: Vec<PipelineHandle>,
    /// Liaisons avec le hub : une par récepteur (chaîne), éventuellement aucune.
    pub hub: Vec<HubLink>,
    /// Dernières corrections de coordonnée appliquées (journal `corrections.jsonl`, sans
    /// coordonnée), la plus récente en dernier.
    pub corrections: Vec<serde_json::Value>,
    /// Derniers conseils du hub appliqués (journal `advice.jsonl`), le plus récent en dernier.
    pub advice_applied: Vec<serde_json::Value>,
}

/// Liaison d'un récepteur avec le hub.
#[derive(Clone)]
pub struct HubLink {
    /// Chaîne décrite (None : la première).
    pub pipeline: Option<String>,
    pub handle: crate::hub::HubHandle,
}

impl Shared {
    /// Constats du contrôle croisé qui concernent une chaîne (groupe d'antenne).
    pub fn crosscheck_for(&self, pipeline: &str) -> Vec<crate::crosscheck::Finding> {
        let pipes: Vec<PipelineStatus> =
            self.pipelines.iter().map(|p| p.recover().clone()).collect();
        crate::crosscheck::check(&pipes)
            .into_iter()
            .filter(|f| f.pipeline == pipeline)
            .collect()
    }

    pub fn snapshot(&self) -> serde_json::Value {
        let now = now_ms();
        let pipes: Vec<PipelineStatus> =
            self.pipelines.iter().map(|p| p.recover().clone()).collect();
        let mut health = overall_health(&pipes, now);
        let crosscheck = crate::crosscheck::check(&pipes);
        if health.0 == "ok" {
            if let Some(f) = crosscheck.first() {
                health = ("warn", f.message.clone());
            }
        }
        let hubs: Vec<serde_json::Value> = self
            .hub
            .iter()
            .map(|l| {
                let h = l.handle.recover().clone();
                let mut v = serde_json::to_value(&h).unwrap_or_default();
                v["pipeline"] = serde_json::json!(l
                    .pipeline
                    .clone()
                    .or_else(|| pipes.first().map(|p| p.id.clone())));
                if health.0 == "ok" && matches!(h.state, "refused" | "error") {
                    health = (
                        "warn",
                        format!(
                            "liaison avec le hub : {}",
                            h.last_error.clone().unwrap_or_default()
                        ),
                    );
                }
                v
            })
            .collect();
        // `hub` : la première liaison (compatibilité des interfaces d'une seule base).
        let hub = hubs.first().cloned();
        serde_json::json!({
            "edition": self.edition.code(),
            "edition_name": self.edition.name(),
            "version": env!("CARGO_PKG_VERSION"),
            "name": self.name,
            "now_ms": now,
            "uptime_s": (now - self.started_ms) / 1000,
            "health": health.0,
            "health_reason": health.1,
            "pipelines": pipes,
            "crosscheck": crosscheck,
            "hub": hub,
            "hubs": hubs,
            "corrections": self.corrections,
            "advice_applied": self.advice_applied,
            "backup": crate::backup::status_json(),
        })
    }
}

impl PipelineStatus {
    /// Chaîne vide, pour les essais.
    #[cfg(test)]
    pub fn for_tests(id: &str) -> Self {
        Self {
            id: id.into(),
            position_declared: false,
            active_input: Some(0),
            inputs: vec![],
            outputs: vec![],
            frames_out: 0,
            filtered: 0,
            rewritten: 0,
            injected: 0,
            standby_frames: 0,
            switches: 0,
            switch_times_ms: Vec::new(),
            types: Default::default(),
            obs: Default::default(),
            sky: vec![],
            sky_position: None,
            autonomous_position: None,
            antenna_group: None,
            complete: None,
        }
    }
}

/// Chaîne dont le récepteur est débranché (entrées `absent`, ou suspendues) : en attente, pas en
/// panne.
pub fn unplugged(p: &PipelineStatus) -> bool {
    p.inputs.iter().any(|i| i.state == "absent")
        && p.inputs
            .iter()
            .all(|i| matches!(i.state, "absent" | "disabled"))
}

/// Voyant général : `ok`, `warn` ou `error`, avec une explication en clair.
pub fn overall_health(pipes: &[PipelineStatus], now: i64) -> (&'static str, String) {
    let mut worst = ("ok", String::from("tout fonctionne"));
    let mut raise = |level: &'static str, why: String| {
        let rank = |l: &str| match l {
            "error" => 2,
            "warn" => 1,
            _ => 0,
        };
        if rank(level) > rank(worst.0) {
            worst = (level, why);
        }
    };
    let mut active = 0usize;
    let mut waiting = Vec::new();
    for p in pipes {
        // Chaîne suspendue : volontaire, pas une panne ; en maintenance : signalé sans alarme.
        if !p.inputs.is_empty() && p.inputs.iter().all(|i| i.state == "disabled") {
            continue;
        }
        // Récepteur débranché : en attente de son retour, pas une panne.
        if unplugged(p) {
            waiting.push(p.id.clone());
            continue;
        }
        active += 1;
        if p.inputs.iter().any(|i| i.state == "maintenance") {
            raise("warn", format!("{} : récepteur en maintenance", p.id));
            continue;
        }
        let live = p
            .active_input
            .and_then(|i| p.inputs.get(i))
            .and_then(|i| i.last_frame_ms)
            .and_then(|t| now.checked_sub(t))
            .map(|age| (0..5_000).contains(&age))
            .unwrap_or(false);
        if !live {
            raise("error", format!("{} : aucune donnée du récepteur", p.id));
            continue;
        }
        if p.active_input != Some(0) {
            raise("warn", format!("{} : entrée de secours en service", p.id));
        }
        for o in &p.outputs {
            match o.state {
                "connected" | "listening" | "writing" | "disabled" => {}
                "auth_refused" => raise(
                    "error",
                    format!("{} : mot de passe refusé par {}", p.id, o.label),
                ),
                "not_found" => raise(
                    "error",
                    format!(
                        "{} : point de montage inconnu ou en quarantaine ({})",
                        p.id, o.label
                    ),
                ),
                "conflict" if o.conflict_hint => raise(
                    "error",
                    format!(
                        "{} : une autre machine alimente sans doute ce point de montage ({})",
                        p.id, o.label
                    ),
                ),
                _ => raise("warn", format!("{} : {} pas encore relié", p.id, o.label)),
            }
        }
    }
    if active == 0 && !waiting.is_empty() {
        raise(
            "warn",
            format!(
                "aucun récepteur branché ({} en attente) : branchez-en un, il est reconnu tout seul",
                waiting.join(", ")
            ),
        );
    }
    if active == 0 && waiting.is_empty() {
        raise(
            "warn",
            "aucune chaîne active : les chaînes sont suspendues ou absentes".into(),
        );
    }
    worst
}

#[cfg(test)]
mod health_tests {
    use super::*;

    fn pipeline(state: &'static str, last: Option<i64>) -> PipelineStatus {
        let mut p = PipelineStatus::for_tests("local");
        let mut input = InputStatus::new("fixture".into());
        input.state = state;
        input.last_frame_ms = last;
        p.inputs.push(input);
        p
    }

    #[test]
    fn no_active_chain_is_not_healthy() {
        assert_eq!(overall_health(&[], 10_000).0, "warn");
        assert_eq!(
            overall_health(&[pipeline("disabled", None)], 10_000).0,
            "warn"
        );
        assert_eq!(
            overall_health(&[pipeline("absent", None)], 10_000).0,
            "warn"
        );
    }

    #[test]
    fn only_recent_nonfuture_frames_are_live() {
        for last in [None, Some(5_000), Some(10_001), Some(i64::MIN)] {
            assert_eq!(
                overall_health(&[pipeline("receiving", last)], 10_000).0,
                "error"
            );
        }
        for last in [Some(5_001), Some(10_000)] {
            assert_eq!(
                overall_health(&[pipeline("receiving", last)], 10_000).0,
                "ok"
            );
        }
    }

    #[test]
    fn suspended_chain_does_not_hide_live_or_failed_chain() {
        let suspended = pipeline("disabled", None);
        assert_eq!(
            overall_health(
                &[suspended.clone(), pipeline("receiving", Some(10_000))],
                10_000
            )
            .0,
            "ok"
        );
        assert_eq!(
            overall_health(&[suspended, pipeline("error", None)], 10_000).0,
            "error"
        );
    }
}

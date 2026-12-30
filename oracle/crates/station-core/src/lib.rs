//! Cœur commun de **Station de RTK Community** (édition conviviale) et **Station de RTK Community Master** (édition
//! professionnelle). Une seule base de code ; l'édition décide de ce que la configuration peut
//! demander et de l'interface servie. Voir `docs/station/PLAN.md`.
//!
//! Chaîne : entrées (récepteur en série ou TCP, rejeu, relais NTRIP) → tramage RTCM → traitement
//! (filtre, position et matériel déclarés, identifiant de station) → sorties (source NTRIP vers un
//! caster, serveur TCP, fichiers). L'état est servi par une API locale (`/api/status`).
// Hors essais, pas d'`unwrap()` : une donnée inattendue devient une erreur, pas une panique.
#![cfg_attr(not(test), deny(clippy::unwrap_used))]

pub mod actionsession;
pub mod advice;
pub mod agents;
pub mod api;
pub mod apply;
mod archive_dir;
pub mod backoff;
pub mod backup;
pub mod capacity;
pub mod complete;
pub mod config;
pub mod config_file;
pub mod correction;
pub mod correction_intent;
pub mod crosscheck;
pub mod devices;
pub mod diag;
pub mod enrollment;
pub mod etats;
pub mod firmware;
pub mod firmware_unicore;
pub mod fluxhist;
pub mod garde;
pub mod hotplug;
pub mod hub;
pub mod input;
pub mod key_rotation;
pub mod key_rotation_journal;
pub mod key_rotation_state;
pub mod lifecycle;
pub mod localcaster;
pub mod maintenance;
pub mod manualupd;
pub mod monitor;
pub mod notify;
pub mod osupdate;
pub mod output;
pub mod pilier;
pub mod pipeline;
pub mod position;
pub mod position_report;
pub mod receiver_job;
pub mod receivers;
pub mod records;
pub mod reports;
pub mod rinex;
pub mod rtkbase;
pub mod rxlogin;
pub mod settings;
pub mod setup;
pub mod sigqual;
pub mod sky;
pub mod snmp;
pub mod state;
#[path = "../../storage_inventory.rs"]
pub mod storage_inventory;
pub mod sync;
pub mod system;
mod texte64;
pub mod ubxcfg;
pub mod uiauth;
pub mod update;
pub mod webrelay;

use crate::sync::Recover;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use anyhow::{Context, Result};
use bytes::Bytes;
use tokio::sync::{broadcast, mpsc};

use config::{Config, Pipeline};
use state::{now_ms, InputStatus, OutputStatus, PipelineHandle, PipelineStatus, Shared};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Edition {
    /// Édition conviviale, pour le plus grand nombre : un récepteur, un caster.
    Station,
    /// Édition professionnelle : plusieurs récepteurs, secours, plusieurs sorties.
    Master,
}

impl Edition {
    pub fn code(&self) -> &'static str {
        match self {
            Edition::Station => "station",
            Edition::Master => "master",
        }
    }
    pub fn name(&self) -> &'static str {
        match self {
            Edition::Station => "Station de RTK Community",
            Edition::Master => "Station de RTK Community Master",
        }
    }
}

pub mod mode;

/// Lance la station et ne rend la main qu'en cas d'erreur de démarrage.
pub async fn run(edition: Edition, config_path: &Path) -> Result<()> {
    // Premier démarrage : pas de configuration → assistant de mise en route seulement.
    if !config_path.exists() {
        let listen = std::env::var("STATION_LISTEN").unwrap_or_else(|_| "0.0.0.0:8080".into());
        return setup::run(edition, config_path, &listen).await;
    }
    let base = config_path
        .parent()
        .map(Path::to_path_buf)
        .unwrap_or_else(|| PathBuf::from("."));
    let cfg = mode::load(config_path, &manualupd::base_dir(&base), edition)?;
    // Contrat 18 : une mise à jour du récepteur attend (ordre du hub) → avant d'ouvrir le port.
    if let Some(r) = receiver_job::run_pending(&receiver_job::state_dir(&base), &base, &cfg).await {
        tracing::warn!(
            "récepteur (ordre n° {}) : {} — {}",
            r.receiver_update_id,
            r.state,
            r.reason
        );
    }
    let shared = start(edition, cfg.clone(), base.clone())?;
    // Mise à jour envoyée depuis la page (sans hub) : confirmée ici après une minute de marche
    // saine, sinon le lanceur revient à la version précédente.
    {
        let upd = manualupd::base_dir(&base);
        if let Some(p) = update::start_state(&upd).pending {
            if p["origin"] == "manual" {
                tokio::spawn(manualupd::confirm(shared.clone(), upd, p));
            }
        }
    }
    // Surveillance de la machine et des flux (toutes les 10 s, 24 h en mémoire).
    tokio::spawn(monitor::run(shared.clone(), base.clone()));
    // Agents internes (diagnostics, sans IA externe), en corrélation avec le hub.
    tokio::spawn(agents::run(shared.clone(), base.clone()));
    // Journal des changements d'état (liaison au hub), lu par Diagnostics › Journaux.
    tokio::spawn(etats::run(shared.clone(), base.clone()));
    // Diagnostic du récepteur, du réseau et du micro-ordinateur ; journaux (onglet Diagnostics).
    tokio::spawn(diag::run(
        shared.clone(),
        base.clone(),
        Arc::new(cfg.clone()),
    ));
    // Contrôle de position de l'antenne par la station (ligne de base depuis une autre chaîne).
    for p in cfg.pipelines.iter().filter(|p| p.enabled) {
        if let Some(m) = &p.monitor {
            let rpos = cfg
                .pipelines
                .iter()
                .find(|q| q.id == m.reference)
                .and_then(|q| q.station.as_ref())
                .and_then(|s| s.position_ecef());
            tokio::spawn(pilier::run(p.clone(), m.reference.clone(), rpos));
        }
    }
    // Qualité du signal (multitrajet, sauts de cycle, complétude ; seuils IGS), chaîne par chaîne.
    for p in cfg.pipelines.iter().filter(|p| p.enabled) {
        if !matches!(p.inputs.first(), Some(config::Input::Chain { .. })) {
            tokio::spawn(sigqual::run(
                p.id.clone(),
                p.station.as_ref().and_then(|s| s.position_ecef()),
            ));
        }
    }
    // Historique des flux RTCM (types, constellations, C/N0 par bande), onglet Flux.
    tokio::spawn(fluxhist::run(shared.clone()));
    // Récepteurs branchés à chaud ou à froid : détectés et ajoutés (plug and play).
    tokio::spawn(hotplug::run(
        config_path.to_path_buf(),
        edition,
        cfg.station.auto_receivers.unwrap_or(true),
    ));
    // Une liaison par récepteur ; les rapports d'erreur (propres à la machine) partent par la
    // première liaison qui les accepte.
    let config_fingerprint = pairing::config_fingerprint(&cfg)?;
    let mut reports_taken = false;
    for (i, (mut h, link)) in cfg
        .hub
        .iter()
        .cloned()
        .zip(shared.hub.iter().cloned())
        .enumerate()
    {
        // Port du récepteur pour les ordres de mise à jour : celui donné, sinon l'entrée série
        // de la chaîne décrite par cette liaison.
        if h.receiver_updates && h.receiver_target.is_none() {
            let serial = cfg
                .pipelines
                .iter()
                .find(|p| h.pipeline.as_ref().is_none_or(|id| &p.id == id))
                .and_then(|p| {
                    p.inputs.iter().find_map(|i| match i {
                        config::Input::Serial { device, baud, .. } => Some((device.clone(), *baud)),
                        _ => None,
                    })
                });
            if let Some((d, b)) = serial {
                h.receiver_target = Some(d);
                h.receiver_baud = h.receiver_baud.or(Some(b));
            }
        }
        let first_link = i == 0;
        let reports = (h.reports && !reports_taken).then(reports::channel);
        reports_taken |= reports.is_some();
        // Chaîne décrite par cette liaison (la nommée, sinon la première) : antenne réelle déclarée.
        let described = cfg
            .pipelines
            .iter()
            .find(|p| h.pipeline.as_ref().is_none_or(|id| &p.id == id));
        let metadata = described.and_then(|p| {
            let mut d = hub::metadata_doc(p)?;
            // Mode base SSR (récepteur B du modèle) : le hub donne la base à Ginan d'office.
            if hub::ssr_mode(&cfg, p) {
                d["ssr_mode"] = serde_json::json!(true);
            }
            Some(d)
        });
        tokio::spawn(hub::run(
            h,
            base.clone(),
            shared.clone(),
            link.handle,
            edition,
            reports,
            metadata,
            first_link,
            config_path.to_path_buf(),
            config_fingerprint.clone(),
        ));
    }
    let listener = tokio::net::TcpListener::bind(&cfg.api.listen)
        .await
        .with_context(|| format!("écoute de l'API locale sur {}", cfg.api.listen))?;
    tracing::info!(
        "{} {} : interface sur http://{}",
        edition.name(),
        env!("CARGO_PKG_VERSION"),
        cfg.api.listen
    );
    // Connexion (décision du propriétaire, 11/11/2026) : un seul mot de passe, demandé une fois.
    if cfg.api.admin_without_code || cfg.api.local_without_code {
        tracing::info!("[api] admin_without_code / local_without_code : anciens réglages du code d'action, sans effet (la connexion par mot de passe les remplace)");
    }
    // Sauvegarde automatique chiffrée (jalon 10).
    if let Some(b) = cfg.backup.clone() {
        let state = receiver_job::state_dir(&base);
        let exclude = cfg
            .file_output_dirs()
            .into_iter()
            .map(|d| if d.is_absolute() { d } else { base.join(d) })
            .collect();
        tracing::info!(
            "sauvegarde chiffrée toutes les {} h{}{}",
            b.every_h,
            b.dir
                .as_ref()
                .map(|d| format!(", copie dans {}", d.display()))
                .unwrap_or_default(),
            b.remote
                .as_ref()
                .map(|r| format!(", dépôt {r}"))
                .unwrap_or_default()
        );
        tokio::spawn(backup::run(
            b,
            cfg.station.name.clone(),
            base.clone(),
            state,
            exclude,
        ));
    }
    // Alertes envoyées (ntfy, webhook, Telegram).
    if let Some(n) = cfg.notify.clone() {
        tracing::info!(
            "alertes envoyées : {} canal(aux), niveau {} et plus",
            n.channels(),
            n.min_level
        );
        tokio::spawn(notify::run(n, base.clone(), cfg.station.name.clone()));
    }
    // Agent SNMP en lecture seule (facultatif).
    if let Some(n) = cfg.snmp.clone() {
        tokio::spawn(snmp::run(n, base.clone(), edition.code()));
    }
    // Chien de garde systemd (WatchdogSec) : prêt maintenant, battement par la surveillance.
    system::sd_notify("READY=1");
    axum::serve(
        listener,
        api::router(shared, cfg, config_path.to_path_buf())
            .into_make_service_with_connect_info::<std::net::SocketAddr>(),
    )
    .await?;
    Ok(())
}

/// Entrée d'une chaîne, relançable : la maintenance du récepteur la met en pause (son port est
/// libéré, la chaîne et les autres récepteurs continuent) puis la relance.
pub struct InputCtl {
    pub pipeline: String,
    pub idx: usize,
    pub input: config::Input,
    base: PathBuf,
    ftx: input::FrameTx,
    st: PipelineHandle,
    task: Mutex<Option<tokio::task::AbortHandle>>,
}

/// Trames brutes du récepteur actif de chaque chaîne, avant traitement : secours par une autre
/// chaîne (`kind = "chain"`) et complément de constellations (`[pipeline.complete]`).
static RAW: std::sync::LazyLock<
    Mutex<std::collections::HashMap<String, broadcast::Sender<gnss_codec::Frame>>>,
> = std::sync::LazyLock::new(Default::default);

/// Émetteur des trames brutes de la chaîne `id` (créé au besoin : l'abonné peut précéder la chaîne).
pub fn raw_tx(id: &str) -> broadcast::Sender<gnss_codec::Frame> {
    RAW.recover()
        .entry(id.to_string())
        .or_insert_with(|| broadcast::channel(512).0)
        .clone()
}

/// Déclarations de station de chaque chaîne (position, groupe d'antenne), pour le secours par une
/// autre chaîne : sa 1005 suit le récepteur actif quand il est sur une autre antenne.
static STATIONS: std::sync::LazyLock<
    Mutex<std::collections::HashMap<String, Option<config::StationRewrite>>>,
> = std::sync::LazyLock::new(Default::default);

/// Toutes les entrées de la station (un processus, une station).
pub static INPUTS: std::sync::LazyLock<Mutex<Vec<Arc<InputCtl>>>> =
    std::sync::LazyLock::new(Default::default);

impl InputCtl {
    fn spawn(&self) {
        let h = tokio::spawn(input::run(
            self.idx,
            self.input.clone(),
            self.base.clone(),
            self.ftx.clone(),
            self.st.clone(),
        ));
        *self.task.recover() = Some(h.abort_handle());
    }

    pub fn paused(&self) -> bool {
        self.task.recover().is_none()
    }

    /// Arrête la lecture (le port série est refermé quand la tâche est abandonnée).
    pub fn pause(&self) {
        if let Some(h) = self.task.recover().take() {
            h.abort();
        }
        let mut s = self.st.recover();
        if let Some(i) = s.inputs.get_mut(self.idx) {
            i.state = "maintenance";
            i.last_error = None;
        }
    }

    pub fn resume(&self) {
        if self.paused() {
            self.spawn();
        }
    }

    /// Entrée d'une chaîne par son rang.
    pub fn find(pipeline: &str, idx: usize) -> Option<Arc<InputCtl>> {
        INPUTS
            .recover()
            .iter()
            .find(|c| c.pipeline == pipeline && c.idx == idx)
            .cloned()
    }
}

/// Démarre toutes les chaînes ; rend l'état partagé.
pub fn start(edition: Edition, cfg: Config, base: PathBuf) -> Result<Arc<Shared>> {
    let mut handles = Vec::new();
    {
        let mut m = STATIONS.recover();
        for p in &cfg.pipelines {
            m.insert(p.id.clone(), p.station.clone());
        }
    }
    for p in &cfg.pipelines {
        handles.push(start_pipeline(p.clone(), base.clone()));
    }
    let started_ms = now_ms();
    lifecycle::start(&receiver_job::state_dir(&base), started_ms);
    Ok(Arc::new(Shared {
        edition,
        name: cfg.station.name.clone(),
        started_ms,
        corrections: correction::read_journal(&base, 10),
        advice_applied: advice::read_journal(&base, 10),
        pipelines: handles,
        hub: cfg
            .hub
            .iter()
            .map(|h| state::HubLink {
                pipeline: h.pipeline.clone(),
                handle: Arc::new(Mutex::new(hub::HubStatus {
                    state: "starting",
                    events_state: "starting",
                    url: h.url.clone(),
                    ..Default::default()
                })),
            })
            .collect(),
    }))
}

fn start_pipeline(p: Pipeline, base: PathBuf) -> PipelineHandle {
    let st: PipelineHandle = Arc::new(Mutex::new(PipelineStatus {
        id: p.id.clone(),
        position_declared: p
            .station
            .as_ref()
            .is_some_and(|s| s.position_ecef().is_some()),
        active_input: None,
        inputs: p
            .inputs
            .iter()
            .map(|i| InputStatus::new(i.label()))
            .collect(),
        outputs: p
            .outputs
            .iter()
            .map(|o| {
                let mut s = OutputStatus::new(o.label());
                (s.name, s.antenna) = o.name_and_antenna();
                s.kind = o.kind();
                s
            })
            .collect(),
        frames_out: 0,
        filtered: 0,
        rewritten: 0,
        injected: 0,
        standby_frames: 0,
        switches: 0,
        switch_times_ms: Vec::new(),
        types: Default::default(),
        sky: vec![],
        sky_position: None,
        autonomous_position: None,
        // Chaîne qui lit le récepteur d'une autre (point de montage expérimental) : pas comparée
        // à son propre récepteur par le contrôle croisé.
        antenna_group: if matches!(p.inputs.first(), Some(config::Input::Chain { .. })) {
            None
        } else {
            p.station.as_ref().and_then(|s| s.antenna_group.clone())
        },
        complete: None,
        obs: state::ObsSummary {
            hardware_declared: p.station.as_ref().is_some_and(|s| s.declares_hardware()),
            ..Default::default()
        },
    }));
    // Chaîne suspendue : montrée, rien n'est lu ni envoyé.
    if !p.enabled {
        let mut s = st.recover();
        for i in s.inputs.iter_mut() {
            i.state = "disabled";
        }
        for o in s.outputs.iter_mut() {
            o.state = "disabled";
        }
        drop(s);
        return st;
    }
    let (ftx, frx) = mpsc::channel(1024);
    for (i, input) in p.inputs.iter().enumerate() {
        let ctl = Arc::new(InputCtl {
            pipeline: p.id.clone(),
            idx: i,
            input: input.clone(),
            base: base.clone(),
            ftx: ftx.clone(),
            st: st.clone(),
            task: Mutex::new(None),
        });
        ctl.spawn();
        INPUTS.recover().push(ctl);
    }
    drop(ftx);
    let (btx, _) = broadcast::channel::<Bytes>(2048);
    for (i, o) in p.outputs.iter().enumerate() {
        if !o.enabled() {
            st.recover().outputs[i].state = "disabled";
            continue;
        }
        tokio::spawn(output::run(
            i,
            o.clone(),
            p.station.clone(),
            base.clone(),
            btx.clone(),
            st.clone(),
        ));
    }
    tokio::spawn(route(p, frx, btx, st.clone()));
    st
}

/// Trame d'observations (MSM, ou anciennes 1001–1004 / 1009–1012) : seule preuve qu'une entrée
/// vit. Un récepteur qui n'émet plus que 1005/1033 (câble d'antenne coupé) est muet.
fn is_observation(t: u16) -> bool {
    matches!(t, 1001..=1004 | 1009..=1012 | 1071..=1137)
}

/// Dernière trame d'observations de son époque : MSM « multiple message » à 0, ou ancienne
/// 1001–1012 dont le drapeau de synchronisation (DF005) est à 0.
fn closes_epoch(payload: &[u8]) -> bool {
    if let Some(h) = gnss_codec::msm::decode_msm_header(payload) {
        return !h.multiple_message;
    }
    let bit = match gnss_codec::frame::msg_type(payload) {
        1001..=1004 => 54, // DF002, DF003, DF004 (30 bits), puis DF005
        1009..=1012 => 51, // DF002, DF003, DF034 (27 bits), puis DF005
        _ => return false,
    };
    payload
        .get(bit / 8)
        .is_some_and(|b| (b >> (7 - bit % 8)) & 1 == 0)
}

/// Attente maximale d'une fin d'époque avant de basculer quand même (récepteur qui ne la marque
/// jamais) : la bascule ne doit pas rester suspendue.
const EPOCH_WAIT_MAX_MS: i64 = 3_000;

/// Choix de l'entrée active d'une chaîne à secours.
///
/// - Vivante = des observations depuis moins de `failover_ms`.
/// - Entrée active morte : bascule aussitôt sur la première vivante.
/// - Retour vers une entrée prioritaire seulement après `failover_ms` de vie continue
///   (hystérésis : une liaison qui bagote ne fait pas alterner les récepteurs).
/// - La bascule n'a lieu qu'en fin d'époque de l'entrée encore active, et la nouvelle entrée n'est
///   émise qu'à partir d'une époque complète : jamais deux récepteurs dans une même époque.
#[derive(Debug)]
struct Selector {
    failover_ms: i64,
    last_obs: Vec<i64>,
    alive_since: Vec<i64>,
    active: Option<usize>,
    /// Entrée retenue, en attente de la fin d'époque de l'entrée active (depuis quand).
    pending: Option<(usize, i64)>,
    /// La nouvelle entrée attend sa prochaine fin d'époque avant d'être émise (depuis quand).
    await_epoch: Option<i64>,
}

/// Décision pour une trame reçue.
#[derive(Debug, PartialEq)]
enum Route {
    /// Trame de l'entrée active, à traiter et émettre.
    Emit,
    /// Trame d'une entrée de secours, ou de la nouvelle entrée avant sa première époque complète.
    Standby,
}

impl Selector {
    fn new(n: usize, failover_ms: i64) -> Self {
        Selector {
            failover_ms,
            last_obs: vec![i64::MIN / 2; n],
            alive_since: vec![i64::MAX; n],
            active: None,
            pending: None,
            await_epoch: None,
        }
    }

    fn alive(&self, i: usize, now: i64) -> bool {
        now - self.last_obs[i] < self.failover_ms
    }

    /// Entrée souhaitée maintenant.
    fn desired(&self, now: i64) -> Option<usize> {
        let active_alive = self.active.is_some_and(|a| self.alive(a, now));
        for i in 0..self.last_obs.len() {
            if !self.alive(i, now) {
                continue;
            }
            if Some(i) == self.active || !active_alive {
                return Some(i);
            }
            // Entrée prioritaire revenue : seulement après une vie continue suffisante.
            if now - self.alive_since[i] >= self.failover_ms {
                return Some(i);
            }
        }
        if active_alive {
            self.active
        } else {
            None
        }
    }

    /// Bascule effective ; rend vrai si l'on passe d'une entrée à une autre.
    fn switch_to(&mut self, to: Option<usize>, now: i64) -> bool {
        self.pending = None;
        if to == self.active {
            return false;
        }
        let had = self.active.is_some();
        // Premier choix : rien n'a encore été émis, inutile d'attendre une fin d'époque.
        self.await_epoch = (had && to.is_some()).then_some(now);
        self.active = to;
        had && to.is_some()
    }

    /// Trame de l'entrée `idx`, de type `t` ; `end_of_epoch` : elle clôt son époque.
    fn on_frame(&mut self, idx: usize, t: u16, end_of_epoch: bool, now: i64) -> (Route, bool) {
        let mut switched = false;
        if is_observation(t) {
            if !self.alive(idx, now) {
                self.alive_since[idx] = now;
            }
            self.last_obs[idx] = now;
        }
        let want = self.desired(now);
        if want != self.active {
            let active_alive = self.active.is_some_and(|a| self.alive(a, now));
            match (active_alive, want, self.pending) {
                // Retour vers une entrée prioritaire : en fin d'époque de l'entrée encore active.
                (true, Some(w), Some((p, since))) if p == w => {
                    if now - since > EPOCH_WAIT_MAX_MS {
                        switched = self.switch_to(want, now);
                    }
                }
                (true, Some(w), _) => self.pending = Some((w, now)),
                _ => switched = self.switch_to(want, now),
            }
        } else {
            self.pending = None;
        }
        if Some(idx) != self.active {
            return (Route::Standby, switched);
        }
        if let Some(since) = self.await_epoch {
            if is_observation(t) {
                // Nouvelle entrée : émise à partir d'une époque complète.
                if end_of_epoch || now - since > EPOCH_WAIT_MAX_MS {
                    self.await_epoch = None;
                }
                if end_of_epoch || self.await_epoch.is_some() {
                    return (Route::Standby, switched);
                }
            }
        }
        if end_of_epoch && is_observation(t) {
            if let Some((next, _)) = self.pending {
                // Cette trame clôt l'époque de l'entrée sortante : elle part, puis on bascule.
                switched |= self.switch_to(Some(next), now);
            }
        }
        (Route::Emit, switched)
    }

    /// Contrôle périodique : entrée active devenue muette, ou fin d'époque jamais marquée.
    fn on_tick(&mut self, now: i64) -> bool {
        let active_alive = self.active.is_some_and(|a| self.alive(a, now));
        if active_alive {
            if let Some((next, since)) = self.pending {
                if now - since > EPOCH_WAIT_MAX_MS {
                    return self.switch_to(Some(next), now);
                }
            }
            return false;
        }
        let want = self.desired(now);
        if want == self.active {
            return false;
        }
        self.switch_to(want, now)
    }
}

/// Éphémérides vues récemment dans la sortie (du récepteur ou du complément) : une entrée
/// « ephemeris » ne double pas ce que le récepteur vient d'émettre, ni ce qu'elle a déjà donné.
#[derive(Default)]
struct EphSeen {
    seen: std::collections::HashMap<(u16, char, u8), (u32, i64)>,
}

/// Délai pendant lequel une même éphéméride n'est pas répétée par le complément (ms).
const EPH_REPEAT_MS: i64 = 25_000;

impl EphSeen {
    /// Note une éphéméride émise par le récepteur.
    fn note_receiver(&mut self, f: &gnss_codec::Frame, now: i64) {
        if let Some(id) = gnss_codec::eph::ephemeris_id(f.payload()) {
            self.seen
                .insert((id.msg_type, id.sys, id.prn), (id.issue, now));
        }
    }

    /// Une trame du complément passe-t-elle ? Seules les éphémérides, et pas celles vues il y a
    /// moins de [`EPH_REPEAT_MS`] avec le même numéro de publication.
    fn admit_supplement(&mut self, f: &gnss_codec::Frame, now: i64) -> bool {
        let Some(id) = gnss_codec::eph::ephemeris_id(f.payload()) else {
            return false;
        };
        let key = (id.msg_type, id.sys, id.prn);
        if let Some((issue, at)) = self.seen.get(&key) {
            if *issue == id.issue && now - at < EPH_REPEAT_MS {
                return false;
            }
        }
        self.seen.insert(key, (id.issue, now));
        true
    }
}

/// Processeur propre d'une entrée « chain » dont le récepteur est sur une autre antenne : sa
/// position (1005) et son matériel (1033) sont ceux de l'autre chaîne, sous l'identifiant de
/// station de celle-ci (décalé du rang de secours). Même antenne : `None` (même déclaration).
fn chain_processor(p: &Pipeline, other: &str) -> Option<pipeline::Processor> {
    let theirs = STATIONS.recover().get(other).cloned().flatten();
    let ours = p.station.as_ref();
    let g = |s: Option<&config::StationRewrite>| s.and_then(|s| s.antenna_group.clone());
    if g(ours).is_some() && g(ours) == g(theirs.as_ref()) {
        return None;
    }
    let mut st = theirs.unwrap_or_default();
    if let Some(o) = ours {
        st.station_id = o.station_id;
    }
    Some(pipeline::Processor::new(Some(st), p.filter.clone()))
}

async fn recv_opt(rx: &mut Option<mpsc::Receiver<gnss_codec::Frame>>) -> Option<gnss_codec::Frame> {
    match rx {
        Some(r) => r.recv().await,
        None => std::future::pending().await,
    }
}

async fn until_ms(deadline: Option<i64>) {
    match deadline {
        Some(d) => tokio::time::sleep(Duration::from_millis((d - now_ms()).max(0) as u64)).await,
        None => std::future::pending().await,
    }
}

/// Choisit l'entrée active ([`Selector`]) parmi les entrées de récepteur, traite ses trames et
/// les diffuse aux sorties ; les entrées « ephemeris » complètent la sortie de leurs seules
/// éphémérides, tant qu'un récepteur émet. Les trames brutes du récepteur actif sont aussi
/// offertes aux autres chaînes ([`raw_tx`]) : secours par une autre chaîne, complément de
/// constellations ([`complete`]).
async fn route(
    p: Pipeline,
    mut frx: mpsc::Receiver<(usize, u64, gnss_codec::Frame)>,
    btx: broadcast::Sender<Bytes>,
    st: PipelineHandle,
) {
    let mut proc = pipeline::Processor::new(p.station.clone(), p.filter.clone());
    let mut sky = sky::Sky::new(p.station.as_ref().and_then(|s| s.position_ecef()));
    let failover_ms = p.failover_after_s.max(1) as i64 * 1000;
    let raw = raw_tx(&p.id);
    // Rang de chaque entrée parmi les récepteurs ; None pour un complément.
    let mut rank: Vec<Option<usize>> = Vec::new();
    let mut n_receivers = 0usize;
    for i in &p.inputs {
        if i.role() == config::InputRole::Receiver {
            rank.push(Some(n_receivers));
            n_receivers += 1;
        } else {
            rank.push(None);
        }
    }
    let is_chain: Vec<bool> = p
        .inputs
        .iter()
        .map(|i| matches!(i, config::Input::Chain { .. }))
        .collect();
    let mut alt: std::collections::HashMap<usize, pipeline::Processor> = p
        .inputs
        .iter()
        .enumerate()
        .filter_map(|(k, i)| match i {
            config::Input::Chain { id } => chain_processor(&p, id).map(|pr| (k, pr)),
            _ => None,
        })
        .collect();
    // Complément de constellations : trames brutes des chaînes `from`, fondues époque par époque.
    let mut completer = p.complete.as_ref().map(|_| complete::Completer::default());
    let mut crx = p.complete.as_ref().map(|c| {
        let (tx, rx) = mpsc::channel::<gnss_codec::Frame>(512);
        for id in &c.from {
            let mut sub = raw_tx(id).subscribe();
            let tx = tx.clone();
            tokio::spawn(async move {
                loop {
                    match sub.recv().await {
                        Ok(f) => {
                            if tx.send(f).await.is_err() {
                                return;
                            }
                        }
                        Err(broadcast::error::RecvError::Lagged(_)) => continue,
                        Err(broadcast::error::RecvError::Closed) => return,
                    }
                }
            });
        }
        rx
    });
    let mut seen_other: Vec<char> = Vec::new();
    if let Some(c) = &p.complete {
        st.recover().complete = Some(state::CompleteStatus {
            from: c.from.clone(),
            ..Default::default()
        });
    }
    let input_of = |r: Option<usize>| r.and_then(|r| rank.iter().position(|x| *x == Some(r)));
    let mut sel = Selector::new(n_receivers, failover_ms);
    let mut eph = EphSeen::default();
    let mut tick = tokio::time::interval(Duration::from_secs(1));
    let emit = |outs: Vec<pipeline::Out>, st: &mut PipelineStatus, now: i64| {
        for o in outs {
            st.frames_out += 1;
            let t = st.types.entry(o.msg_type).or_default();
            t.count += 1;
            t.last_ms = now;
            let _ = btx.send(o.frame);
        }
    };
    loop {
        tokio::select! {
            m = frx.recv() => {
                let Some((idx, connection, frame)) = m else { return };
                let now = now_ms();
                let t = frame.msg_type();
                let active_in = input_of(sel.active);
                let pr = match active_in.and_then(|i| alt.get_mut(&i)) { Some(a) => a, None => &mut proc };
                let Some(r_idx) = rank.get(idx).copied().flatten() else {
                    // Complément d'éphémérides : seulement pendant qu'un récepteur émet.
                    let mut s = st.recover();
                    if sel.active.is_some() && pr.observations_recent(now)
                        && eph.admit_supplement(&frame, now)
                    {
                        sky.push(&frame, now);
                        if let Some(o) = pr.process(&frame, now, &mut s) {
                            emit(vec![o], &mut s, now);
                        }
                    } else {
                        s.standby_frames += 1;
                    }
                    continue;
                };
                let end_of_epoch = closes_epoch(frame.payload());
                let before = sel.active;
                let (r, switched) = sel.on_frame(r_idx, t, end_of_epoch, now);
                let mut s = st.recover();
                // La trame qui clôt l'époque de l'entrée sortante part avant la bascule.
                if r == Route::Emit {
                    if sky.begin_source(idx, connection) {
                        s.autonomous_position = None;
                        eph.seen.clear();
                        if let Some(c) = completer.as_mut() {
                            c.reset_source();
                        }
                    }
                    if !is_chain.get(idx).copied().unwrap_or(false) {
                        let _ = raw.send(frame.clone());
                    }
                    eph.note_receiver(&frame, now);
                    let frames = match completer.as_mut() {
                        Some(c) => c.own(frame, now),
                        None => vec![frame],
                    };
                    for f in frames {
                        sky.push(&f, now);
                        if let Some(o) = pr.process(&f, now, &mut s) {
                            emit(vec![o], &mut s, now);
                        }
                    }
                } else {
                    s.standby_frames += 1;
                }
                if sel.active != before {
                    // The initial emitted frame already established its context above.
                    if before.is_some() {
                        sky.reset_source();
                        s.autonomous_position = None;
                        if let Some(c) = completer.as_mut() {
                            c.reset_source();
                        }
                    }
                    if switched {
                        s.note_switch(now);
                        tracing::warn!("chaîne {} : bascule vers l'entrée {:?}", p.id, input_of(sel.active));
                    }
                    let k = sel.active.unwrap_or(0);
                    proc.set_input(k);
                    for a in alt.values_mut() {
                        a.set_input(k);
                    }
                    s.active_input = input_of(sel.active);
                }
            }
            Some(f) = recv_opt(&mut crx) => {
                let now = now_ms();
                if sel.active.is_none() {
                    continue;
                }
                if let Some(c) = gnss_codec::msm::decode_msm_header(f.payload())
                    .and_then(|h| complete::constellation_of(h.msg_type))
                {
                    if !seen_other.contains(&c) {
                        seen_other.push(c);
                    }
                }
                let Some(c) = completer.as_mut() else { continue };
                let frames = c.other(f, now);
                if frames.is_empty() {
                    continue;
                }
                let pr = match input_of(sel.active).and_then(|i| alt.get_mut(&i)) { Some(a) => a, None => &mut proc };
                let mut s = st.recover();
                for f in frames {
                    sky.push(&f, now);
                    if let Some(o) = pr.process(&f, now, &mut s) {
                        emit(vec![o], &mut s, now);
                    }
                }
            }
            _ = until_ms(completer.as_ref().and_then(|c| c.deadline())) => {
                let now = now_ms();
                let Some(c) = completer.as_mut() else { continue };
                let frames = c.on_timeout(now);
                let pr = match input_of(sel.active).and_then(|i| alt.get_mut(&i)) { Some(a) => a, None => &mut proc };
                let mut s = st.recover();
                for f in frames {
                    sky.push(&f, now);
                    if let Some(o) = pr.process(&f, now, &mut s) {
                        emit(vec![o], &mut s, now);
                    }
                }
            }
            _ = tick.tick() => {
                let now = now_ms();
                let mut s = st.recover();
                if sel.on_tick(now) {
                    s.note_switch(now);
                    tracing::warn!("chaîne {} : bascule vers l'entrée {:?}", p.id, input_of(sel.active));
                }
                if s.active_input != input_of(sel.active) {
                    sky.reset_source();
                    s.autonomous_position = None;
                    if let Some(c) = completer.as_mut() {
                        c.reset_source();
                    }
                    let k = sel.active.unwrap_or(0);
                    proc.set_input(k);
                    for a in alt.values_mut() {
                        a.set_input(k);
                    }
                    s.active_input = input_of(sel.active);
                }
                let pr = match input_of(sel.active).and_then(|i| alt.get_mut(&i)) { Some(a) => a, None => &mut proc };
                let outs = pr.tick(now, &mut s);
                emit(outs, &mut s, now);
                if let (Some(c), Some(cs)) = (completer.as_ref(), s.complete.as_mut()) {
                    cs.added = c.added;
                    cs.missing = c.missing(now, &seen_other);
                }
                s.sky = sky.view(now);
                s.sky_position = sky.position_source();
                s.autonomous_position = sky.autonomous_view(now);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const MSM: u16 = 1077;
    const ARP: u16 = 1005;

    /// Une époque de deux MSM (GPS puis Galileo, le second la clôt) de l'entrée `i` à `now`.
    fn epoch(s: &mut Selector, i: usize, now: i64) -> Vec<Route> {
        vec![
            s.on_frame(i, MSM, false, now).0,
            s.on_frame(i, 1097, true, now).0,
        ]
    }

    #[test]
    fn bascule_sur_silence_puis_epoque_complete() {
        let mut s = Selector::new(2, 5_000);
        assert_eq!(epoch(&mut s, 0, 0), vec![Route::Emit, Route::Emit]);
        assert_eq!(s.active, Some(0));
        assert_eq!(epoch(&mut s, 1, 0), vec![Route::Standby, Route::Standby]);
        // A se tait ; B continue. Au-delà du délai, bascule sur B.
        for t in 1..=6 {
            epoch(&mut s, 1, t * 1000);
        }
        assert_eq!(s.active, Some(1));
        // Bascule en milieu d'époque de B : le reste de l'époque n'est pas émis…
        let mut s = Selector::new(2, 5_000);
        epoch(&mut s, 0, 0);
        epoch(&mut s, 1, 0);
        assert_eq!(s.on_frame(1, MSM, false, 4_000).0, Route::Standby);
        assert!(s.on_tick(5_200), "A muette depuis 5 s : bascule");
        assert_eq!(s.active, Some(1));
        assert_eq!(s.on_frame(1, 1097, true, 5_300).0, Route::Standby);
        // … l'époque suivante l'est en entier.
        assert_eq!(epoch(&mut s, 1, 6_000), vec![Route::Emit, Route::Emit]);
    }

    #[test]
    fn entree_qui_n_emet_plus_que_la_1005_est_muette() {
        let mut s = Selector::new(2, 5_000);
        epoch(&mut s, 0, 0);
        epoch(&mut s, 1, 0);
        for t in 1..=7 {
            s.on_frame(0, ARP, false, t * 1000); // câble d'antenne coupé : 1005 seule
            epoch(&mut s, 1, t * 1000);
        }
        assert_eq!(s.active, Some(1));
    }

    #[test]
    fn retour_avec_hysteresis_en_fin_d_epoque() {
        let mut s = Selector::new(2, 5_000);
        epoch(&mut s, 1, 0); // B seule au départ
        assert_eq!(s.active, Some(1));
        // A revient : B reste active tant que A n'a pas vécu 5 s d'affilée.
        for t in 1..=5 {
            assert_eq!(
                epoch(&mut s, 0, t * 1000),
                vec![Route::Standby, Route::Standby]
            );
            epoch(&mut s, 1, t * 1000);
            assert_eq!(s.active, Some(1), "à {t} s");
        }
        // A stable : le retour attend la fin d'époque de B.
        epoch(&mut s, 0, 6_000);
        assert_eq!(s.on_frame(1, MSM, false, 6_100), (Route::Emit, false));
        assert_eq!(s.active, Some(1));
        let (r, switched) = s.on_frame(1, 1097, true, 6_100);
        assert_eq!(r, Route::Emit, "la trame qui clôt l'époque de B part");
        assert!(switched);
        assert_eq!(s.active, Some(0));
        // A est émise à partir de sa prochaine époque complète.
        assert_eq!(s.on_frame(0, 1097, true, 6_500).0, Route::Standby);
        assert_eq!(epoch(&mut s, 0, 7_000), vec![Route::Emit, Route::Emit]);
    }

    #[test]
    fn fin_d_epoque_jamais_marquee_ne_bloque_pas() {
        let mut s = Selector::new(2, 1_000);
        s.on_frame(0, MSM, false, 0);
        s.on_frame(1, MSM, false, 0);
        // A muette, B ne marque jamais de fin d'époque : émise quand même après l'attente maximale.
        let mut t = 0;
        let mut emitted = false;
        while t < 10_000 && !emitted {
            t += 500;
            s.on_tick(t);
            emitted = s.on_frame(1, MSM, false, t).0 == Route::Emit;
        }
        assert_eq!(s.active, Some(1));
        assert!(emitted && t <= 1_000 + EPOCH_WAIT_MAX_MS + 1_000, "{t}");
    }

    #[test]
    fn fin_d_epoque_des_anciens_messages() {
        // 1004 : DF005 (synchronisation) au bit 54 ; 1012 : au bit 51.
        let mut p = vec![0u8; 16];
        p[0] = (1004u16 >> 4) as u8;
        p[1] = ((1004u16 & 0xF) << 4) as u8;
        assert!(closes_epoch(&p));
        p[54 / 8] |= 1 << (7 - 54 % 8);
        assert!(!closes_epoch(&p));
        let mut q = vec![0u8; 16];
        q[0] = (1012u16 >> 4) as u8;
        q[1] = ((1012u16 & 0xF) << 4) as u8;
        q[51 / 8] |= 1 << (7 - 51 % 8);
        assert!(!closes_epoch(&q));
        assert!(!closes_epoch(&[0x3E, 0xD0, 0x00])); // 1005 : jamais une fin d'époque
    }
}

#[cfg(test)]
mod supplement_tests {
    use super::*;
    use gnss_codec::bits::BitWriter;
    use gnss_codec::{encode_frame, Framer};

    fn frame(payload: &[u8]) -> gnss_codec::Frame {
        let mut f = Framer::new();
        f.push(&encode_frame(payload));
        f.next_frame().unwrap()
    }

    fn eph_1019(prn: u8, iode: u8) -> gnss_codec::Frame {
        let mut w = BitWriter::new();
        w.u(1019, 12);
        w.u(prn as u64, 6);
        w.u(2300, 10);
        w.u(0, 4);
        w.u(1, 2);
        w.u(0, 14);
        w.u(iode as u64, 8);
        w.u(0, 64);
        frame(&w.into_bytes())
    }

    /// MSM7 GPS minimal (en-tête seul, multiple_message = 0) : observation qui clôt l'époque.
    fn msm(station_id: u16) -> gnss_codec::Frame {
        let mut w = BitWriter::new();
        w.u(1077, 12);
        w.u(station_id as u64, 12);
        w.u(1000, 30);
        w.u(0, 1); // multiple message
        w.u(0, 3);
        w.u(0, 7);
        w.u(0, 2);
        w.u(0, 2);
        w.u(0, 1);
        w.u(0, 3);
        w.u(0, 64);
        w.u(0, 32);
        frame(&w.into_bytes())
    }

    #[test]
    fn complement_dedoublonne() {
        let mut e = EphSeen::default();
        assert!(e.admit_supplement(&eph_1019(1, 10), 0));
        assert!(
            !e.admit_supplement(&eph_1019(1, 10), 1_000),
            "répétée trop tôt"
        );
        assert!(
            e.admit_supplement(&eph_1019(1, 11), 2_000),
            "nouvelle publication"
        );
        assert!(e.admit_supplement(&eph_1019(1, 11), 2_000 + EPH_REPEAT_MS));
        e.note_receiver(&eph_1019(2, 5), 10_000);
        assert!(
            !e.admit_supplement(&eph_1019(2, 5), 11_000),
            "le récepteur vient de l'émettre"
        );
        assert!(!e.admit_supplement(&msm(1), 0), "pas une éphéméride");
    }

    /// Chaîne avec un récepteur (entrée 0) et un complément d'éphémérides (entrée 1) : les
    /// éphémérides du complément sortent seulement quand le récepteur émet, et une seule fois ;
    /// ses autres trames jamais ; le complément ne devient jamais l'entrée active.
    #[tokio::test]
    async fn complement_d_ephemerides_dans_la_sortie() {
        let p: Pipeline = toml::from_str(
            r#"
id = "base"
[[input]]
kind = "tcp"
address = "127.0.0.1:1"
[[input]]
kind = "tcp"
address = "127.0.0.1:2"
role = "ephemeris"
"#,
        )
        .unwrap();
        assert_eq!(p.inputs[1].role(), config::InputRole::Ephemeris);
        assert!(p.inputs[1].label().ends_with("(éphémérides)"));
        let st: PipelineHandle = Arc::new(Mutex::new(PipelineStatus {
            id: "base".into(),
            position_declared: false,
            active_input: None,
            inputs: p
                .inputs
                .iter()
                .map(|i| state::InputStatus::new(i.label()))
                .collect(),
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
        }));
        let (ftx, frx) = mpsc::channel(64);
        let (btx, mut brx) = broadcast::channel::<Bytes>(64);
        let task = tokio::spawn(route(p, frx, btx, st.clone()));
        let drain = |brx: &mut broadcast::Receiver<Bytes>| {
            let mut v = Vec::new();
            while let Ok(b) = brx.try_recv() {
                let mut f = Framer::new();
                f.push(&b);
                v.push(f.next_frame().unwrap().msg_type());
            }
            v
        };
        // Récepteur muet : le complément ne sort pas.
        ftx.send((1, 1, eph_1019(1, 10))).await.unwrap();
        tokio::time::sleep(Duration::from_millis(50)).await;
        assert!(drain(&mut brx).is_empty());
        assert_eq!(st.lock().unwrap().active_input, None);
        // Le récepteur émet : observation, puis l'éphéméride du complément une seule fois.
        ftx.send((0, 1, msm(7))).await.unwrap();
        ftx.send((1, 1, eph_1019(1, 10))).await.unwrap();
        ftx.send((1, 1, eph_1019(1, 10))).await.unwrap();
        ftx.send((1, 1, msm(99))).await.unwrap(); // pas une éphéméride : jamais
        tokio::time::sleep(Duration::from_millis(50)).await;
        assert_eq!(drain(&mut brx), vec![1077, 1019]);
        let s = st.lock().unwrap();
        assert_eq!(s.active_input, Some(0));
        assert_eq!(s.switches, 0);
        drop(s);
        task.abort();
    }
}
pub mod autonomous;
pub mod pairing;

#[path = "../../local_control.rs"]
pub mod local_control;
#[path = "../../storage_control.rs"]
pub mod storage_control;

#[path = "../../storage_lease.rs"]
pub mod storage_lease;

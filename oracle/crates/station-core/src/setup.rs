//! Assistant de mise en route (premier démarrage, sans `station.toml`).
//!
//! Trois étapes, comme le prévoit le plan de la station : brancher le récepteur (détection en
//! **lecture seule** : aucune commande n'est envoyée au récepteur ; puis, au choix du
//! propriétaire seulement, « Configurer mon récepteur » : aperçu des commandes et, pour u-blox, de
//! ce qui changerait (UBX-CFG-VALGET, lecture), envoi après confirmation explicite, accusé par
//! accusé, vérification de la sortie, retour arrière u-blox), fixer la position (saisie, ou
//! moyenne de la position que le récepteur annonce), se relier au caster (essai de connexion de
//! source). L'enregistrement écrit `station.toml` et le mot de passe dans `secrets/caster` (0600),
//! puis la station s'arrête pour redémarrer en service normal (Docker `restart: unless-stopped`,
//! systemd `Restart=always`).
//!
//! Protection : l'assistant n'existe que tant qu'aucune configuration n'est présente, et chaque appel
//! porte le code tiré au démarrage et affiché dans le journal de la station (`X-Setup-Code`) : dix
//! caractères parmi 32 (50 bits), hors de portée d'un essai systématique. Après cinq codes faux,
//! les codes faux sont refusés d'office pendant 30 s ; le bon code passe toujours, si bien qu'un
//! tiers sur le réseau ne peut pas bloquer le propriétaire. La position mesurée n'est rendue qu'à
//! l'assistant, jamais écrite dans un journal.

use crate::sync::Recover;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use anyhow::{bail, Context, Result};
use axum::extract::State;
use axum::http::{header, HeaderMap, StatusCode};
use axum::response::{Html, IntoResponse, Response};
use axum::routing::{get, post};
use axum::{Json, Router};
use gnss_codec::geo::{ecef_to_llh, llh_to_ecef, Ecef, Llh};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use tokio::io::{AsyncRead, AsyncReadExt};

use crate::config::{Config, Input, Output, Pipeline, Secret, StationInfo, StationRewrite};
use crate::Edition;

const UI_SETUP: &str = include_str!("ui/setup.html");
/// Vitesses essayées, de la plus courante à la plus rare (F9P, X20P, UM980, anciens récepteurs).
const BAUDS: &[u32] = &[115_200, 460_800, 230_400, 921_600, 38_400, 57_600, 9_600];

#[derive(Clone)]
struct App {
    edition: Edition,
    config_path: PathBuf,
    /// Ajout d'un récepteur à une configuration existante (`--add-receiver`).
    add: bool,
    /// Code attendu dans `X-Setup-Code` : code de mise en route, ou jeton de la maintenance du
    /// récepteur (station en service) ; vide : tout est refusé.
    code: Arc<Mutex<String>>,
    /// Maintenance : seul le port de la chaîne mise en pause peut être ouvert.
    only: Arc<Mutex<Option<SetupInput>>>,
    /// Adresse d'écoute de l'assistant : la station en service garde la même (`STATION_LISTEN`).
    listen: String,
    fails: Arc<Mutex<(u32, Option<Instant>)>>,
    survey: Arc<Mutex<Survey>>,
    survey_task: Arc<Mutex<Option<tokio::task::AbortHandle>>>,
    /// Une seule opération à la fois sur un récepteur (aperçu, envoi, retour arrière).
    rx_busy: Arc<tokio::sync::Mutex<()>>,
}

/// Lance l'assistant sur `listen` ; ne rend la main qu'en cas d'erreur.
pub async fn run(edition: Edition, config_path: &Path, listen: &str) -> Result<()> {
    serve(edition, config_path, listen, false).await
}

/// Assistant d'ajout d'un récepteur : la configuration existante est gardée et complétée d'une
/// chaîne (récepteur → caster) ; mot de passe dans `secrets/caster-<chaîne>`.
pub async fn run_add(edition: Edition, config_path: &Path, listen: &str) -> Result<()> {
    let cfg = Config::load(config_path)
        .with_context(|| format!("ajout d'un récepteur : {} illisible", config_path.display()))?;
    cfg.validate(edition)?;
    serve(edition, config_path, listen, true).await
}

async fn serve(edition: Edition, config_path: &Path, listen: &str, add: bool) -> Result<()> {
    let code = new_setup_code();
    let app = App {
        edition,
        config_path: config_path.to_path_buf(),
        add,
        code: Arc::new(Mutex::new(code.clone())),
        only: Default::default(),
        listen: listen.to_string(),
        fails: Default::default(),
        survey: Default::default(),
        survey_task: Default::default(),
        rx_busy: Default::default(),
    };
    let listener = tokio::net::TcpListener::bind(listen)
        .await
        .with_context(|| format!("écoute de l'assistant sur {listen}"))?;
    let _battement = crate::system::WatchdogKeepalive::start();
    tracing::info!(
        "{} : {} ({}) : assistant sur http://{listen} — code {code}",
        edition.name(),
        if add {
            "ajout d'un récepteur"
        } else {
            "aucune configuration"
        },
        config_path.display()
    );
    eprintln!("\n  Assistant de mise en route : ouvrez http://<adresse de cette machine>:{} et saisissez le code {code}\n",
        listen.rsplit(':').next().unwrap_or("8080"));
    axum::serve(listener, router(app)).await?;
    Ok(())
}

fn router(app: App) -> Router {
    Router::new()
        .route("/", get(ui))
        .route("/ui/{name}", get(crate::api::ui_script))
        .route(
            "/health",
            get(|| async { Json(json!({"ok": true, "setup": true})) }),
        )
        .route(
            "/api/status",
            get(|| async { Json(json!({"setup": true})) }),
        )
        .route("/api/setup/login", post(login))
        .route("/api/setup/ports", get(ports))
        .route("/api/setup/detect", post(detect))
        .route(
            "/api/setup/survey",
            post(survey_start).get(survey_get).delete(survey_stop),
        )
        .route("/api/setup/receiver/preview", post(rx_preview))
        .route("/api/setup/receiver/apply", post(rx_apply))
        .route("/api/setup/receiver/restore", post(rx_restore))
        .route("/api/setup/test-caster", post(test_caster))
        .route("/api/setup/save", post(save))
        .route("/api/position/parse", post(crate::api::position_parse))
        .with_state(app)
}

fn err(status: StatusCode, code: &str, msg: impl Into<String>) -> Response {
    (
        status,
        Json(
            json!({ "error": msg.into(), "code": code, "retryable": false,
                     "retry_after_s": null, "request_id": null }),
        ),
    )
        .into_response()
}

/// Alphabet du code : sans I, O, 0 ni 1, qu'on confond à la lecture.
const CODE_ALPHABET: &[u8] = b"ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

/// Code de mise en route : dix caractères (50 bits), affichés en deux groupes « ABCDE-FGHJK ».
pub(crate) fn new_setup_code() -> String {
    use rand::Rng;
    let mut rng = rand::thread_rng();
    let c: String = (0..10)
        .map(|_| CODE_ALPHABET[rng.gen_range(0..CODE_ALPHABET.len())] as char)
        .collect();
    format!("{}-{}", &c[..5], &c[5..])
}

/// Forme comparée : majuscules, sans tiret ni espace (« abcde fghjk » vaut « ABCDE-FGHJK »).
pub(crate) fn normalize_code(s: &str) -> String {
    s.chars()
        .filter(|c| !matches!(c, '-' | ' '))
        .map(|c| c.to_ascii_uppercase())
        .collect()
}

/// Même port : chemins série comparés après résolution des liens (`/dev/serial/by-id/…`), adresses
/// TCP telles quelles.
fn same_target(a: &SetupInput, b: &SetupInput) -> bool {
    match (a, b) {
        (SetupInput::Serial { device: x, .. }, SetupInput::Serial { device: y, .. }) => {
            let c = |d: &str| std::fs::canonicalize(d).unwrap_or_else(|_| PathBuf::from(d));
            x == y || c(x) == c(y)
        }
        (SetupInput::Tcp { address: x }, SetupInput::Tcp { address: y }) => x.trim() == y.trim(),
        _ => false,
    }
}

/// Maintenance : refuse un autre port que celui de la chaîne en pause (les autres chaînes de la
/// station tiennent les leurs ; le contrôle des autres programmes ne voit pas ce processus).
#[allow(clippy::result_large_err)]
fn allowed(app: &App, i: &SetupInput) -> std::result::Result<(), Response> {
    match &*app.only.recover() {
        Some(t) if !same_target(t, i) => Err(err(
            StatusCode::FORBIDDEN,
            "port_not_in_maintenance",
            "ce port n'est pas celui du récepteur en maintenance",
        )),
        _ => Ok(()),
    }
}

/// Assistant du récepteur pour la station en service (maintenance) : mêmes opérations que
/// l'assistant de mise en route (écoute, « Configurer mon récepteur », retour arrière, moyenne de
/// position), sous un jeton remis à l'ouverture de la maintenance, sur le seul port mis en pause.
#[derive(Clone)]
pub struct Maintenance(App);

impl Maintenance {
    pub fn new(edition: Edition, config_path: &Path) -> Self {
        Self(App {
            edition,
            config_path: config_path.to_path_buf(),
            add: false,
            code: Default::default(),
            only: Default::default(),
            listen: String::new(),
            fails: Default::default(),
            survey: Default::default(),
            survey_task: Default::default(),
            rx_busy: Default::default(),
        })
    }

    /// Ouvre (jeton, port) ou ferme (`None`) l'accès ; une moyenne en cours est arrêtée à la
    /// fermeture.
    pub fn set(&self, open: Option<(String, SetupInput)>) {
        match open {
            Some((token, target)) => {
                *self.0.code.recover() = token;
                *self.0.only.recover() = Some(target);
            }
            None => {
                self.0.code.recover().clear();
                *self.0.only.recover() = None;
                if let Some(t) = self.0.survey_task.recover().take() {
                    t.abort();
                }
                self.0.survey.recover().running = false;
            }
        }
    }

    /// Opération sur le récepteur en cours (aperçu, envoi, retour arrière) : la maintenance ne se
    /// ferme pas au milieu.
    pub fn busy(&self) -> bool {
        self.0.rx_busy.try_lock().is_err()
    }

    /// Routes du récepteur, à fusionner dans le routeur de la station en service.
    pub fn router(&self) -> Router {
        Router::new()
            .route("/api/setup/detect", post(detect))
            .route(
                "/api/setup/survey",
                post(survey_start).get(survey_get).delete(survey_stop),
            )
            .route("/api/setup/receiver/preview", post(rx_preview))
            .route("/api/setup/receiver/apply", post(rx_apply))
            .route("/api/setup/receiver/restore", post(rx_restore))
            .with_state(self.0.clone())
    }
}

/// Vérifie le code de mise en route (en-tête `X-Setup-Code`). L'erreur est la réponse à rendre.
#[allow(clippy::result_large_err)]
fn check(app: &App, h: &HeaderMap) -> std::result::Result<(), Response> {
    let given = normalize_code(
        h.get("x-setup-code")
            .and_then(|v| v.to_str().ok())
            .unwrap_or(""),
    );
    let want = normalize_code(&app.code.recover());
    if want.is_empty() {
        return Err(err(
            StatusCode::FORBIDDEN,
            "maintenance_closed",
            "maintenance du récepteur fermée : rouvrez-la avec votre code",
        ));
    }
    // Comparaison en temps constant ; le bon code passe même pendant une attente imposée.
    if given.len() == want.len()
        && given
            .bytes()
            .zip(want.bytes())
            .fold(0u8, |a, (x, y)| a | (x ^ y))
            == 0
    {
        return Ok(());
    }
    let mut f = app.fails.recover();
    if let Some(t) = f.1 {
        if t.elapsed() < Duration::from_secs(30) {
            return Err(err(
                StatusCode::TOO_MANY_REQUESTS,
                "setup_locked",
                "trop de codes faux : réessayez dans 30 s",
            ));
        }
        *f = (0, None);
    }
    f.0 += 1;
    if f.0 >= 5 {
        f.1 = Some(Instant::now());
    }
    Err(err(
        StatusCode::FORBIDDEN,
        "setup_code",
        "code de mise en route incorrect (il est affiché dans le journal de la station)",
    ))
}

async fn ui() -> impl IntoResponse {
    (
        [
            (header::CACHE_CONTROL, "no-store"),
            (header::X_CONTENT_TYPE_OPTIONS, "nosniff"),
        ],
        Html(UI_SETUP),
    )
}

async fn login(State(a): State<App>, h: HeaderMap) -> Response {
    match check(&a, &h) {
        Ok(()) => Json(json!({ "ok": true, "edition": a.edition.code(),
                               "edition_name": a.edition.name() }))
        .into_response(),
        Err(r) => r,
    }
}

// ---------------------------------------------------------------------------------------------
// Étape 1 : récepteur

/// Ports série candidats : noms stables (`/dev/serial/by-id`), puis USB, ACM, UART, Bluetooth.
pub fn serial_candidates() -> Vec<Value> {
    let mut out: Vec<Value> = Vec::new();
    let mut seen = std::collections::BTreeSet::new();
    if let Ok(rd) = std::fs::read_dir("/dev/serial/by-id") {
        for e in rd.flatten() {
            let p = e.path();
            let target = std::fs::canonicalize(&p).ok();
            if let Some(t) = &target {
                seen.insert(t.clone());
            }
            out.push(json!({ "path": p.display().to_string(),
                             "label": e.file_name().to_string_lossy(),
                             "device": target.map(|t| t.display().to_string()) }));
        }
    }
    if let Ok(rd) = std::fs::read_dir("/dev") {
        let mut names: Vec<String> = rd
            .flatten()
            .map(|e| e.file_name().to_string_lossy().to_string())
            .filter(|n| {
                ["ttyACM", "ttyUSB", "ttyAMA", "rfcomm", "ttyGNSS", "ttyGPS"]
                    .iter()
                    .any(|p| n.starts_with(p))
            })
            .collect();
        names.sort();
        for n in names {
            let p = PathBuf::from("/dev").join(&n);
            if !seen.contains(&p) {
                out.push(json!({ "path": p.display().to_string(), "label": n, "device": null }));
            }
        }
    }
    out
}

async fn ports(State(a): State<App>, h: HeaderMap) -> Response {
    if let Err(r) = check(&a, &h) {
        return r;
    }
    // Ajout d'un récepteur : les ports déjà pris par la configuration sont écartés.
    let used: Vec<String> = if a.add {
        Config::load(&a.config_path)
            .map(|c| {
                c.pipelines
                    .iter()
                    .flat_map(|p| p.inputs.iter())
                    .filter_map(|i| match i {
                        crate::config::Input::Serial { device, .. } => Some(device.clone()),
                        _ => None,
                    })
                    .collect()
            })
            .unwrap_or_default()
    } else {
        vec![]
    };
    let ports: Vec<Value> = serial_candidates()
        .into_iter()
        .filter(|p| {
            !["path", "device"]
                .iter()
                .filter_map(|k| p[*k].as_str())
                .any(|d| used.iter().any(|u| u == d))
        })
        .collect();
    Json(json!({ "ports": ports, "add": a.add })).into_response()
}

/// Entrée choisie dans l'assistant.
#[derive(Debug, Clone, Deserialize, Serialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
pub enum SetupInput {
    Serial {
        device: String,
        #[serde(default)]
        baud: Option<u32>,
    },
    Tcp {
        address: String,
    },
}

type Reader = Box<dyn AsyncRead + Unpin + Send>;

async fn open(i: &SetupInput, baud: u32) -> Result<Reader> {
    Ok(match i {
        SetupInput::Serial { device, .. } => {
            use tokio_serial::SerialPortBuilderExt;
            // Ouvert pour lire seulement : rien n'est jamais écrit sur ce port.
            Box::new(
                tokio_serial::new(device, baud)
                    .open_native_async()
                    .with_context(|| format!("ouverture de {device}"))?,
            )
        }
        SetupInput::Tcp { address } => Box::new(
            tokio::time::timeout(
                Duration::from_secs(8),
                tokio::net::TcpStream::connect(address),
            )
            .await
            .map_err(|_| anyhow::anyhow!("délai de connexion dépassé"))??,
        ),
    })
}

/// Ce que l'on reconnaît dans quelques secondes d'octets.
#[derive(Debug, Default, Clone, Serialize)]
pub struct Sniff {
    pub bytes: usize,
    pub rtcm_frames: usize,
    pub rtcm_types: Vec<u16>,
    pub nmea_sentences: usize,
    pub ubx_frames: usize,
    /// Mesures brutes u-blox (RXM-RAWX) : la station les convertit en RTCM 3.
    pub ubx_rawx: usize,
    /// Blocs SBF Septentrio valides, dont mesures (MeasEpoch) que la station convertit.
    pub sbf_blocks: usize,
    pub sbf_meas: usize,
    pub has_observations: bool,
    /// Position annoncée par le récepteur (1005/1006, sinon GGA), pour proposer une moyenne.
    pub position: Option<Llh>,
    pub position_from: Option<&'static str>,
}

impl Sniff {
    pub fn protocol(&self) -> &'static str {
        let r = self.rtcm_frames >= 2;
        let n = self.nmea_sentences >= 2;
        let u = self.ubx_frames >= 2;
        if !r && self.ubx_rawx >= 1 {
            return "ubx_brut";
        }
        if !r && self.sbf_meas >= 1 {
            return "sbf_brut";
        }
        if !r && self.sbf_blocks >= 2 {
            return "sbf";
        }
        match (r, n || u) {
            (true, false) => "rtcm",
            (true, true) => "mixte",
            (false, true) if u && !n => "ubx",
            (false, true) => "nmea",
            _ => "inconnu",
        }
    }
}

/// GGA → position ellipsoïdale (altitude + ondulation du géoïde, champ 11).
fn gga_llh(line: &str) -> Option<Llh> {
    let g = gnss_codec::nmea::parse_gga(line)?;
    if g.quality == 0 {
        return None;
    }
    let sep: f64 = line.split(',').nth(11).and_then(|v| v.parse().ok())?;
    Some(Llh {
        lat: g.lat,
        lon: g.lon,
        h: g.alt_m? + sep,
    })
}

/// Trames UBX valides (synchro, longueur, somme de Fletcher) : une paire `B5 62` tombe par hasard
/// dans un flux RTCM binaire et ne doit pas le faire passer pour « mixte ».
fn count_ubx(buf: &[u8]) -> usize {
    let (mut i, mut n) = (0usize, 0usize);
    while i + 8 <= buf.len() {
        if buf[i] != 0xB5 || buf[i + 1] != 0x62 {
            i += 1;
            continue;
        }
        // Classe connue (NAV, RXM, INF, ACK, CFG, UPD, MON, AID, TIM, ESF, MGA, LOG, SEC, HNR) et
        // longueur plausible : le hasard d'une somme juste sur 16 bits ne suffit plus.
        const CLASSES: [u8; 14] = [
            0x01, 0x02, 0x04, 0x05, 0x06, 0x09, 0x0A, 0x0B, 0x0D, 0x10, 0x13, 0x21, 0x27, 0x28,
        ];
        let len = u16::from_le_bytes([buf[i + 4], buf[i + 5]]) as usize;
        let end = i + 6 + len + 2;
        if !CLASSES.contains(&buf[i + 2]) || len > 8192 || end > buf.len() {
            i += 1;
            continue;
        }
        let (mut a, mut b) = (0u8, 0u8);
        for &x in &buf[i + 2..i + 6 + len] {
            a = a.wrapping_add(x);
            b = b.wrapping_add(a);
        }
        if a == buf[end - 2] && b == buf[end - 1] {
            n += 1;
            i = end;
        } else {
            i += 1;
        }
    }
    n
}

/// Analyse d'un tampon d'octets.
pub fn sniff(buf: &[u8]) -> Sniff {
    let mut s = Sniff {
        bytes: buf.len(),
        ..Default::default()
    };
    let mut fr = gnss_codec::Framer::new();
    fr.push(buf);
    let mut types = std::collections::BTreeSet::new();
    for f in fr.drain_frames() {
        s.rtcm_frames += 1;
        let t = f.msg_type();
        types.insert(t);
        if (1071..=1137).contains(&t) || (1001..=1004).contains(&t) || (1009..=1012).contains(&t) {
            s.has_observations = true;
        }
        if matches!(t, 1005 | 1006) {
            if let Some(p) = gnss_codec::station::decode_1005(f.payload()) {
                s.position = Some(ecef_to_llh(Ecef {
                    x: p.x,
                    y: p.y,
                    z: p.z,
                }));
                s.position_from = Some("1005");
            }
        }
    }
    s.rtcm_types = types.into_iter().collect();
    s.ubx_frames = count_ubx(buf);
    let mut d = gnss_engine::ubx::Deframer::default();
    d.push(buf);
    while let Some((class, id, p)) = d.next_frame() {
        if (class, id) == (gnss_engine::ubx::RXM, gnss_engine::ubx::RAWX) {
            s.ubx_rawx += 1;
        }
        // u-blox en sortie brute : position du récepteur (NAV-PVT), à défaut de 1005.
        if (class, id) == (gnss_engine::ubx::NAV, gnss_engine::ubx::PVT)
            && s.position_from != Some("1005")
        {
            if let Some((lat, lon, h)) = gnss_engine::ubx::parse_nav_pvt(&p) {
                s.position = Some(Llh { lat, lon, h });
                s.position_from = Some("ubx");
            }
        }
    }
    let mut d = gnss_engine::sbf::Deframer::default();
    d.push(buf);
    while let Some(b) = d.next_block() {
        s.sbf_blocks += 1;
        match gnss_engine::sbf::block_id(&b) {
            gnss_engine::sbf::MEAS_EPOCH => s.sbf_meas += 1,
            gnss_engine::sbf::PVT_GEODETIC if s.position_from != Some("1005") => {
                if let Some((lat, lon, h)) = gnss_engine::sbf::parse_pvt_geodetic(&b) {
                    s.position = Some(Llh { lat, lon, h });
                    s.position_from = Some("sbf");
                }
            }
            _ => {}
        }
    }
    if s.ubx_rawx > 0 || s.sbf_meas > 0 {
        s.has_observations = true;
    }
    for line in String::from_utf8_lossy(buf).split(['\r', '\n']) {
        let l = line.trim();
        if l.starts_with('$') && l.len() > 6 && l.contains('*') {
            s.nmea_sentences += 1;
            if !matches!(s.position_from, Some("1005" | "ubx")) && l.get(3..6) == Some("GGA") {
                if let Some(p) = gga_llh(l) {
                    s.position = Some(p);
                    s.position_from = Some("gga");
                }
            }
        }
    }
    s
}

async fn read_for(r: &mut Reader, d: Duration, max: usize) -> Vec<u8> {
    let mut out = Vec::new();
    let end = tokio::time::Instant::now() + d;
    let mut buf = [0u8; 4096];
    while out.len() < max {
        match tokio::time::timeout_at(end, r.read(&mut buf)).await {
            Ok(Ok(0)) | Err(_) | Ok(Err(_)) => break,
            Ok(Ok(n)) => out.extend_from_slice(&buf[..n]),
        }
    }
    out
}

async fn detect(State(a): State<App>, h: HeaderMap, Json(i): Json<SetupInput>) -> Response {
    if let Err(r) = check(&a, &h) {
        return r;
    }
    if let Err(x) = allowed(&a, &i) {
        return x;
    }
    let bauds: Vec<u32> = match &i {
        SetupInput::Serial { baud: Some(b), .. } => vec![*b],
        SetupInput::Serial { .. } => BAUDS.to_vec(),
        SetupInput::Tcp { .. } => vec![0],
    };
    let mut tried = Vec::new();
    let mut last_err = None;
    for b in bauds {
        let mut r = match open(&i, b).await {
            Ok(r) => r,
            Err(e) => {
                last_err = Some(format!("{e:#}"));
                break;
            }
        };
        let wait = if matches!(i, SetupInput::Tcp { .. }) {
            5
        } else {
            3
        };
        let mut buf = read_for(&mut r, Duration::from_secs(wait), 256 * 1024).await;
        // Flux reconnu mais pas encore de position : la 1005 n'arrive souvent que toutes les 10 s
        // (RTKBase, Centipède). On écoute encore 11 s pour proposer la position annoncée.
        let first = sniff(&buf);
        if first.protocol() != "inconnu" && first.position.is_none() {
            buf.extend(read_for(&mut r, Duration::from_secs(11), 256 * 1024).await);
        }
        drop(r);
        let s = sniff(&buf);
        let p = s.protocol();
        tried.push(json!({ "baud": b, "bytes": s.bytes, "protocol": p }));
        if p != "inconnu" {
            let pos = s
                .position
                .map(|l| json!({ "lat": l.lat, "lon": l.lon, "h": l.h }));
            return Json(json!({
                "found": true, "baud": (b > 0).then_some(b), "protocol": p,
                "rtcm_types": s.rtcm_types, "has_observations": s.has_observations,
                "nmea_sentences": s.nmea_sentences, "ubx_frames": s.ubx_frames, "ubx_rawx": s.ubx_rawx,
                "sbf_blocks": s.sbf_blocks, "sbf_meas": s.sbf_meas,
                "position": pos, "position_from": s.position_from, "tried": tried,
                "advice": advice(&s),
            }))
            .into_response();
        }
    }
    Json(json!({ "found": false, "tried": tried, "error": last_err,
                 "advice": "Vérifiez le câble, l'alimentation et la vitesse du port. Un récepteur neuf ou muet se règle avec « Configurer mon récepteur » (vitesse choisie d'abord pour un port série)." }))
    .into_response()
}

fn advice(s: &Sniff) -> &'static str {
    match s.protocol() {
        "rtcm" if s.has_observations => "Flux RTCM 3 avec observations : prêt pour une base.",
        "rtcm" => "Flux RTCM 3 sans observations (MSM) : configurez le récepteur pour émettre des MSM4 ou MSM7.",
        "mixte" => "RTCM 3 mêlé de NMEA ou UBX : la station ne garde que le RTCM ; mieux vaut un port réservé au RTCM.",
        "nmea" => "NMEA seulement : le récepteur doit être configuré en base RTCM 3 (MSM, 1005, éphémérides).",
        "ubx_brut" => "Données brutes u-blox (UBX RAWX, comme avec RTKBase) : la station les convertit elle-même en RTCM 3 (MSM7 et éphémérides si le récepteur sort aussi SFRBX) ; prêt pour une base.",
        "ubx" => "UBX sans mesures brutes : activez la sortie RXM-RAWX et RXM-SFRBX (données brutes, comme RTKBase) ou la sortie RTCM 3 du récepteur sur ce port.",
        "sbf_brut" => "Données brutes Septentrio (SBF MeasEpoch, comme avec RTKBase) : la station les convertit elle-même en RTCM 3 (MSM7, et éphémérides si le récepteur sort aussi les trames de navigation brutes GPSRawCA, GALRawINAV, GLORawCA, BDSRaw) ; prêt pour une base.",
        "sbf" => "SBF sans mesures : activez le bloc MeasEpoch et les trames de navigation brutes (réglage SBF de RTKBase) ou la sortie RTCM 3 du récepteur sur ce port.",
        _ => "",
    }
}

// ---------------------------------------------------------------------------------------------
// Étape 1 bis : configurer le récepteur (au choix du propriétaire)

/// Demande de configuration d'un récepteur depuis l'assistant.
#[derive(Debug, Clone, Deserialize)]
pub struct RxReq {
    pub input: SetupInput,
    /// `ublox_brut`, `ublox_x20p`, `unicore_um980`, `septentrio_mosaic`.
    pub model: String,
    /// Port du récepteur où arrive le câble : `usb`, `uart1`, `uart2`, `usb2`.
    pub port: String,
    #[serde(default = "rx_one")]
    pub rate_hz: u32,
    /// Graver la configuration (sinon couche RAM / configuration courante seulement).
    #[serde(default)]
    pub persist: bool,
    /// Envoi : confirmation explicite du propriétaire (case cochée dans l'assistant).
    #[serde(default)]
    pub confirm: bool,
    /// u-blox relié par un port série (UART1, UART2) : débit à donner à ce port, envoyé en
    /// dernier ; le port est alors rouvert à ce débit pour la vérification.
    #[serde(default)]
    pub uart_baud: Option<u32>,
    /// Septentrio, firmware ≥ 4.15 : utilisateur du récepteur, pour cet envoi ; `save` le range
    /// dans `secrets/septentrio-login` (0600) une fois la connexion acceptée.
    #[serde(default)]
    pub login: Option<RxLoginReq>,
}

#[derive(Clone, Deserialize)]
pub struct RxLoginReq {
    pub user: String,
    pub password: String,
    #[serde(default)]
    pub save: bool,
}

impl std::fmt::Debug for RxLoginReq {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "RxLoginReq({}, ********)", self.user)
    }
}

fn rx_one() -> u32 {
    1
}

/// Liaison en lecture et écriture avec le récepteur.
trait Duplex: tokio::io::AsyncRead + tokio::io::AsyncWrite + Unpin + Send {}
impl<T: tokio::io::AsyncRead + tokio::io::AsyncWrite + Unpin + Send> Duplex for T {}

/// Ouvre le récepteur pour lui écrire (configuration seulement, à la demande du propriétaire).
/// Refus si un autre programme tient le port série.
async fn open_rw(i: &SetupInput) -> Result<(Box<dyn Duplex>, String)> {
    Ok(match i {
        SetupInput::Serial { device, baud } => {
            let held = crate::apply::holders(Path::new(device));
            if !held.is_empty() {
                let who: Vec<String> = held.iter().map(|(p, n)| format!("{n} ({p})")).collect();
                bail!(
                    "{device} est ouvert par {} : arrêtez ce programme avant de configurer le récepteur",
                    who.join(", ")
                );
            }
            let b = baud.unwrap_or(115_200);
            (
                Box::new(
                    crate::apply::open_serial(device, b)
                        .with_context(|| format!("ouverture de {device}"))?,
                ),
                format!("{device} à {b} bauds"),
            )
        }
        SetupInput::Tcp { address } => (
            Box::new(
                tokio::time::timeout(
                    Duration::from_secs(8),
                    tokio::net::TcpStream::connect(address),
                )
                .await
                .map_err(|_| anyhow::anyhow!("délai de connexion dépassé"))??,
            ),
            format!("réseau {address}"),
        ),
    })
}

/// Profil demandé : modèle, réglage de base (MSM7, quatre constellations ; position : levé
/// automatique du récepteur pour le RTCM natif, la station rectifiant ensuite la 1005 avec la
/// position déclarée), commandes (connexion Septentrio en tête si un utilisateur est connu).
struct RxPlan {
    model: crate::receivers::ReceiverModel,
    setup: crate::receivers::BaseSetup,
    cmds: Vec<crate::apply::Command>,
    /// Changement de débit du port série u-blox : nouveau débit, trame VALSET.
    baud: Option<(u32, Vec<u8>)>,
}

fn rx_profile(a: &App, r: &RxReq) -> Result<RxPlan> {
    use crate::receivers::{BaseSetup, ReceiverModel, RxPort};
    let model = ReceiverModel::parse(&r.model)?;
    let setup = BaseSetup {
        port: RxPort::parse(&r.port)?,
        rate_hz: r.rate_hz,
        msm: 7,
        systems: vec!['G', 'R', 'E', 'C'],
        ecef: None,
        survey_s: 300,
        position_every_s: 10,
        ephemeris_every_s: 10,
        persist: r.persist,
    };
    let login = match (&r.login, model) {
        (Some(l), ReceiverModel::SeptentrioMosaic) => {
            Some(crate::rxlogin::RxLogin::new(&l.user, &l.password)?)
        }
        (_, ReceiverModel::SeptentrioMosaic) => crate::rxlogin::RxLogin::load(config_dir(a))?,
        _ => None,
    };
    let cmds = crate::apply::with_login(model, crate::apply::commands(model, &setup)?, login);
    let baud = match r.uart_baud {
        None => None,
        Some(nb) => {
            if !model.is_ublox() {
                bail!("changement de débit : récepteur u-blox seulement");
            }
            let current = match &r.input {
                SetupInput::Serial { baud, .. } => *baud,
                // Une passerelle réseau a son propre débit : rien à rouvrir ici.
                SetupInput::Tcp { .. } if !cfg!(test) => {
                    bail!("changement de débit : récepteur relié par un port série seulement")
                }
                SetupInput::Tcp { .. } => None,
            };
            if current == Some(nb) {
                None
            } else {
                Some((
                    nb,
                    crate::receivers::ublox_uart_baud(setup.port, nb, r.persist)?,
                ))
            }
        }
    };
    Ok(RxPlan {
        model,
        setup,
        cmds,
        baud,
    })
}

/// Même entrée, au débit donné (port série rouvert après un changement de débit).
fn at_baud(i: &SetupInput, nb: u32) -> SetupInput {
    match i {
        SetupInput::Serial { device, .. } => SetupInput::Serial {
            device: device.clone(),
            baud: Some(nb),
        },
        t => t.clone(),
    }
}

fn config_dir(a: &App) -> &Path {
    a.config_path
        .parent()
        .filter(|p| !p.as_os_str().is_empty())
        .unwrap_or(Path::new("."))
}

/// Remarques affichées avec l'aperçu.
fn rx_notes(model: crate::receivers::ReceiverModel, r: &RxReq) -> Vec<String> {
    use crate::receivers::ReceiverModel as M;
    let mut v: Vec<String> = Vec::new();
    v.push(match model {
        M::UbloxRaw => "Sortie brute comme RTKBase : mesures RXM-RAWX, navigation RXM-SFRBX et position NAV-PVT à chaque époque, état de l'antenne MON-RF toutes les 10 s, modèle stationnaire. La station en fait elle-même du RTCM 3 (MSM7, éphémérides) et ajoute la position déclarée (1005). Rien d'autre n'est touché (NMEA, RTCM, signaux, débit du port).".into(),
        M::UbloxX20p => "RTCM 3 natif : MSM7 des quatre constellations, 1005 et 1230, levé automatique de 5 minutes dans le récepteur (la station remplace ensuite sa 1005 par la position déclarée). Le récepteur ne sort pas d'éphémérides en RTCM.".into(),
        M::UnicoreUm980 => "RTCM 3 natif : MSM7, 1005, éphémérides et 1230, levé automatique de 5 minutes dans le récepteur (la station remplace ensuite sa 1005 par la position déclarée).".into(),
        M::SeptentrioMosaic => "RTCM 3 natif : MSM7, 1005, éphémérides et 1230, levé automatique dans le récepteur (la station remplace ensuite sa 1005 par la position déclarée).".into(),
    });
    v.push(if r.persist {
        "Configuration GRAVÉE à la fin : elle survit à une coupure d'alimentation.".into()
    } else {
        "Rien n'est gravé : couper l'alimentation du récepteur défait l'essai. Gravez une fois l'essai réussi.".into()
    });
    if model.is_ublox() {
        v.push("Les valeurs en vigueur sont relues (UBX-CFG-VALGET, lecture seule) et sauvegardées avant l'envoi : un bouton permet ensuite de revenir en arrière.".into());
    }
    if model == M::SeptentrioMosaic {
        v.push("Firmware 4.15 ou plus récent : le récepteur exige un utilisateur ; donnez-le si l'envoi est refusé (« Not authorized »).".into());
    }
    v.push("Clés et commandes encore « à confirmer » sur ce modèle : restez présent au premier envoi ; chaque commande attend l'accusé du récepteur, l'envoi s'arrête au premier refus.".into());
    v
}

/// Avertissements propres au branchement.
fn rx_warnings(model: crate::receivers::ReceiverModel, r: &RxReq) -> Vec<String> {
    let mut v = Vec::new();
    if let SetupInput::Serial { baud: Some(b), .. } = &r.input {
        let uart = !r.port.to_ascii_lowercase().starts_with("usb");
        let raised = r.uart_baud.is_some_and(|nb| nb >= 115_200);
        if model == crate::receivers::ReceiverModel::UbloxRaw && uart && *b < 115_200 && !raised {
            v.push(format!("Port série à {b} bauds : les données brutes de quatre constellations (3 à 4 ko/s à 1 Hz) n'y tiennent pas. Cochez « Passer le port du récepteur à 115 200 bauds », ou branchez le récepteur en USB."));
        }
    }
    if r.rate_hz > 1 {
        v.push(format!(
            "{} Hz : plus de données pour le caster et les rovers ; 1 Hz suffit à une base.",
            r.rate_hz
        ));
    }
    v
}

#[allow(clippy::result_large_err)]
async fn rx_lock(a: &App) -> std::result::Result<tokio::sync::MutexGuard<'_, ()>, Response> {
    a.rx_busy.try_lock().map_err(|_| {
        err(
            StatusCode::CONFLICT,
            "busy",
            "une opération est déjà en cours sur le récepteur",
        )
    })
}

/// Arrête une mesure de position en cours : elle tient le port du récepteur (ouvert en
/// exclusivité), libéré un instant après l'arrêt de la tâche.
async fn stop_survey(a: &App) {
    let task = a.survey_task.recover().take();
    if let Some(t) = task {
        t.abort();
        a.survey.recover().running = false;
        tokio::time::sleep(Duration::from_millis(300)).await;
    }
}

/// Trames VALSET d'une liste de commandes u-blox.
fn ubx_frames(cmds: &[crate::apply::Command]) -> Vec<Vec<u8>> {
    cmds.iter()
        .filter_map(|c| match c {
            crate::apply::Command::Ubx(f) => Some(f.clone()),
            _ => None,
        })
        .collect()
}

fn diff_json(d: &crate::ubxcfg::Diff) -> Value {
    json!({
        "changed": d.changed,
        "unknown": d.unknown.iter().map(|k| crate::ubxcfg::key_name(*k)).collect::<Vec<_>>(),
        "lines": d.lines.iter().map(|l| json!({
            "name": l.name, "current": l.current, "wanted": l.wanted, "changes": l.changes,
        })).collect::<Vec<_>>(),
    })
}

/// `POST /api/setup/receiver/preview` : commandes du profil ; pour u-blox, valeurs en vigueur
/// relues (VALGET) et ce qui changerait. Rien n'est écrit dans la configuration du récepteur.
async fn rx_preview(State(a): State<App>, h: HeaderMap, Json(r): Json<RxReq>) -> Response {
    if let Err(x) = check(&a, &h) {
        return x;
    }
    if let Err(x) = allowed(&a, &r.input) {
        return x;
    }
    let _g = match rx_lock(&a).await {
        Ok(g) => g,
        Err(x) => return x,
    };
    let plan = match rx_profile(&a, &r) {
        Ok(p) => p,
        Err(e) => return err(StatusCode::BAD_REQUEST, "bad_profile", format!("{e:#}")),
    };
    let (model, cmds) = (plan.model, &plan.cmds);
    let mut labels: Vec<String> = cmds.iter().map(|c| c.label()).collect();
    let mut frames = ubx_frames(cmds);
    if let Some((_, f)) = &plan.baud {
        labels.push(crate::apply::Command::Ubx(f.clone()).label());
        frames.push(f.clone());
    }
    let mut out = json!({
        "model": model.name(),
        "commands": labels,
        "baud_change": plan.baud.as_ref().map(|(b, _)| *b),
        "notes": rx_notes(model, &r),
        "warnings": rx_warnings(model, &r),
        "persist": r.persist,
        "restore": model.is_ublox(),
    });
    if model.is_ublox() {
        stop_survey(&a).await;
        let d = async {
            let (mut link, _) = open_rw(&r.input).await?;
            crate::ubxcfg::diff(&mut link, &frames, Duration::from_secs(3)).await
        }
        .await;
        match d {
            Ok(d) => out["diff"] = diff_json(&d),
            Err(e) => {
                out["diff_error"] = json!(format!(
                    "{e:#} : vitesse du port, ou récepteur qui n'est pas un u-blox ?"
                ))
            }
        }
    }
    Json(out).into_response()
}

/// `POST /api/setup/receiver/apply` : envoi du profil après confirmation, accusé par accusé,
/// puis lecture de la sortie (12 s). u-blox : valeurs en vigueur sauvegardées d'abord
/// (`ubx-config-avant-<date>.json` à côté de `station.toml`), refus si le récepteur ne répond
/// pas à la lecture.
async fn rx_apply(State(a): State<App>, h: HeaderMap, Json(r): Json<RxReq>) -> Response {
    if let Err(x) = check(&a, &h) {
        return x;
    }
    if let Err(x) = allowed(&a, &r.input) {
        return x;
    }
    if !r.confirm {
        return err(
            StatusCode::BAD_REQUEST,
            "not_confirmed",
            "confirmation du propriétaire attendue : rien n'a été envoyé",
        );
    }
    let _g = match rx_lock(&a).await {
        Ok(g) => g,
        Err(x) => return x,
    };
    let plan = match rx_profile(&a, &r) {
        Ok(p) => p,
        Err(e) => return err(StatusCode::BAD_REQUEST, "bad_profile", format!("{e:#}")),
    };
    let (model, setup, cmds) = (plan.model, &plan.setup, &plan.cmds);
    stop_survey(&a).await;
    let res: Result<Value> = async {
        let (mut link, target) = open_rw(&r.input).await?;
        let mut backup_name: Option<String> = None;
        if model.is_ublox() {
            let mut frames = ubx_frames(cmds);
            if let Some((_, f)) = &plan.baud {
                frames.push(f.clone());
            }
            let d = crate::ubxcfg::diff(&mut link, &frames, Duration::from_secs(3))
                .await
                .context("lecture de la configuration en vigueur (rien n'a été envoyé)")?;
            if d.changed == 0 && d.unknown.is_empty() && !r.persist {
                return Ok(json!({ "already": true, "completed": true, "diff": diff_json(&d) }));
            }
            let dir = config_dir(&a);
            std::fs::create_dir_all(dir)?;
            let path = crate::ubxcfg::Backup::from_diff(&d, &target)
                .save(dir)
                .context("sauvegarde des valeurs en vigueur (rien n'a été envoyé)")?;
            backup_name = path.file_name().map(|n| n.to_string_lossy().to_string());
        }
        let expected = crate::apply::expected_for(model, setup);
        let mut rep = crate::apply::apply(
            &mut link,
            model,
            cmds,
            &expected,
            &crate::apply::ApplyOptions {
                // Changement de débit à suivre : la sortie se lit après, au nouveau débit.
                verify_for: if plan.baud.is_some() {
                    Duration::ZERO
                } else {
                    crate::apply::ApplyOptions::default().verify_for
                },
                ..Default::default()
            },
        )
        .await?;
        let mut new_baud = None;
        if let (Some((nb, f)), true) = (&plan.baud, rep.completed) {
            // Le récepteur peut accuser à l'ancien débit, ou changer de débit avant : un silence
            // n'est pas un refus. Seul un refus explicite (ACK-NAK) arrête.
            let b = crate::apply::apply(
                &mut link,
                model,
                &[crate::apply::Command::Ubx(f.clone())],
                &[],
                &crate::apply::ApplyOptions {
                    ack_timeout: Duration::from_millis(600),
                    verify_for: Duration::ZERO,
                },
            )
            .await?;
            let refused = b
                .steps
                .iter()
                .any(|s| matches!(s.reply, crate::apply::Reply::Refused(_)));
            rep.steps.extend(b.steps.into_iter().map(|mut s| {
                s.index = cmds.len();
                if s.reply == crate::apply::Reply::Timeout {
                    s.reply = crate::apply::Reply::Ack;
                }
                s
            }));
            drop(link);
            if refused {
                rep.completed = false;
            } else {
                tokio::time::sleep(Duration::from_millis(300)).await;
                let (mut l2, _) = open_rw(&at_baud(&r.input, *nb)).await?;
                let v = crate::apply::apply(
                    &mut l2,
                    model,
                    &[],
                    &expected,
                    &crate::apply::ApplyOptions::default(),
                )
                .await?;
                rep.verification = v.verification;
                new_baud = Some(*nb);
            }
        }
        // Utilisateur Septentrio accepté : rangé si demandé (jamais affiché ni journalisé).
        let mut login_saved = false;
        if let (Some(l), Some(first)) = (&r.login, rep.steps.first()) {
            if l.save
                && first.reply == crate::apply::Reply::Ack
                && matches!(cmds.first(), Some(crate::apply::Command::Login(_)))
            {
                crate::rxlogin::RxLogin::new(&l.user, &l.password)?.save(config_dir(&a))?;
                login_saved = true;
            }
        }
        let unauthorized = rep.steps.iter().any(|s| {
            matches!(&s.reply, crate::apply::Reply::Refused(t) if t.to_ascii_lowercase().contains("not authorized"))
        });
        tracing::info!(
            "assistant : profil {} envoyé à {target} : {} commande(s) accusée(s) sur {}{}",
            model.name(),
            rep.steps.iter().filter(|s| s.reply == crate::apply::Reply::Ack).count(),
            cmds.len(),
            if r.persist { ", gravé" } else { "" }
        );
        Ok(json!({
            "completed": rep.completed,
            "steps": rep.steps,
            "not_sent": (cmds.len() + usize::from(plan.baud.is_some())).saturating_sub(rep.steps.len()),
            "verification": rep.verification,
            "new_baud": new_baud,
            "backup": backup_name,
            "persist": r.persist,
            "login_saved": login_saved,
            "unauthorized": unauthorized,
        }))
    }
    .await;
    match res {
        Ok(v) => Json(v).into_response(),
        Err(e) => err(StatusCode::BAD_GATEWAY, "receiver", format!("{e:#}")),
    }
}

#[derive(Deserialize)]
struct RestoreReq {
    input: SetupInput,
    /// Nom de la sauvegarde (`ubx-config-avant-….json`, dossier de `station.toml`).
    backup: String,
    #[serde(default)]
    persist: bool,
    #[serde(default)]
    confirm: bool,
}

/// `POST /api/setup/receiver/restore` : u-blox, renvoie les valeurs sauvegardées avant l'envoi
/// (VALSET), puis les relit (VALGET).
async fn rx_restore(State(a): State<App>, h: HeaderMap, Json(r): Json<RestoreReq>) -> Response {
    if let Err(x) = check(&a, &h) {
        return x;
    }
    if let Err(x) = allowed(&a, &r.input) {
        return x;
    }
    if !r.confirm {
        return err(
            StatusCode::BAD_REQUEST,
            "not_confirmed",
            "confirmation du propriétaire attendue : rien n'a été envoyé",
        );
    }
    let name = r.backup.as_str();
    if !(name.starts_with("ubx-config-avant-")
        && name.ends_with(".json")
        && !name.contains(['/', '\\'])
        && !name.contains(".."))
    {
        return err(StatusCode::BAD_REQUEST, "bad_backup", "sauvegarde inconnue");
    }
    let _g = match rx_lock(&a).await {
        Ok(g) => g,
        Err(x) => return x,
    };
    stop_survey(&a).await;
    let res: Result<Value> = async {
        let b = crate::ubxcfg::Backup::load(&config_dir(&a).join(name))?;
        // Le débit du port reste tel quel : le remettre couperait la liaison en cours.
        let bauds = [
            crate::receivers::UART1_BAUDRATE,
            crate::receivers::UART2_BAUDRATE,
        ];
        let items: Vec<(u32, i64)> = b
            .items()
            .into_iter()
            .filter(|(k, _)| !bauds.contains(k))
            .collect();
        let baud_kept = items.len() < b.values.len();
        if items.is_empty() {
            bail!("sauvegarde sans autre valeur que le débit du port");
        }
        let frames = crate::ubxcfg::valset_frames(&items, r.persist);
        let (mut link, _) = open_rw(&r.input).await?;
        let t = Duration::from_secs(3);
        let before = crate::ubxcfg::diff(&mut link, &frames, t).await?;
        if before.changed == 0 {
            return Ok(
                json!({ "already": true, "completed": true, "conform": true, "baud_kept": baud_kept }),
            );
        }
        let cmds: Vec<crate::apply::Command> = frames
            .iter()
            .cloned()
            .map(crate::apply::Command::Ubx)
            .collect();
        let rep = crate::apply::apply(
            &mut link,
            crate::receivers::ReceiverModel::UbloxX20p,
            &cmds,
            &[],
            &crate::apply::ApplyOptions {
                verify_for: Duration::ZERO,
                ..Default::default()
            },
        )
        .await?;
        let after = if rep.completed {
            Some(crate::ubxcfg::diff(&mut link, &frames, t).await?)
        } else {
            None
        };
        Ok(json!({
            "completed": rep.completed,
            "steps": rep.steps,
            "conform": after.as_ref().is_some_and(|d| d.changed == 0),
            "values": items.len(),
            "baud_kept": baud_kept,
        }))
    }
    .await;
    match res {
        Ok(v) => Json(v).into_response(),
        Err(e) => err(StatusCode::BAD_GATEWAY, "receiver", format!("{e:#}")),
    }
}

// ---------------------------------------------------------------------------------------------
// Étape 2 : position (moyenne de la position annoncée par le récepteur)

#[derive(Debug, Clone, Default, Serialize)]
pub struct Survey {
    pub running: bool,
    pub seconds: u64,
    pub elapsed_s: u64,
    pub samples: u64,
    pub from: Option<&'static str>,
    pub mean: Option<Llh>,
    /// Dispersion des échantillons (m) : est, nord, haut.
    pub std_enu_m: Option<[f64; 3]>,
    pub error: Option<String>,
}

/// Moyenne et covariance ECEF tenues au fil de l'eau (Welford) : une moyenne de 24 h à 10 Hz ne
/// garde aucun point et ne recalcule rien à chaque lecture.
#[derive(Debug, Clone, Default)]
pub struct Accum {
    n: u64,
    mean: [f64; 3],
    m2: [[f64; 3]; 3],
}

impl Accum {
    pub fn push(&mut self, p: [f64; 3]) {
        self.n += 1;
        let n = self.n as f64;
        let d = [
            p[0] - self.mean[0],
            p[1] - self.mean[1],
            p[2] - self.mean[2],
        ];
        for (m, dk) in self.mean.iter_mut().zip(d) {
            *m += dk / n;
        }
        let d2 = [
            p[0] - self.mean[0],
            p[1] - self.mean[1],
            p[2] - self.mean[2],
        ];
        for (i, row) in self.m2.iter_mut().enumerate() {
            for (j, v) in row.iter_mut().enumerate() {
                *v += d[i] * d2[j];
            }
        }
    }

    pub fn len(&self) -> u64 {
        self.n
    }

    pub fn is_empty(&self) -> bool {
        self.n == 0
    }

    /// Moyenne (géographique) et écarts types est, nord, haut autour d'elle.
    pub fn result(&self) -> Option<(Llh, [f64; 3])> {
        if self.n == 0 {
            return None;
        }
        let m = self.mean;
        let llh = ecef_to_llh(Ecef {
            x: m[0],
            y: m[1],
            z: m[2],
        });
        let (la, lo) = (llh.lat.to_radians(), llh.lon.to_radians());
        let (sl, cl, so, co) = (la.sin(), la.cos(), lo.sin(), lo.cos());
        let basis = [
            [-so, co, 0.0],
            [-sl * co, -sl * so, cl],
            [cl * co, cl * so, sl],
        ];
        let n = self.n as f64;
        let std = basis.map(|r| {
            let v: f64 = (0..3)
                .flat_map(|i| (0..3).map(move |j| (i, j)))
                .map(|(i, j)| r[i] * self.m2[i][j] * r[j])
                .sum();
            (v / n).max(0.0).sqrt()
        });
        Some((llh, std))
    }
}

/// Moyenne et dispersion ENU d'échantillons ECEF.
pub fn mean_std(pts: &[[f64; 3]]) -> Option<(Llh, [f64; 3])> {
    let mut a = Accum::default();
    for p in pts {
        a.push(*p);
    }
    a.result()
}

#[derive(Deserialize)]
struct SurveyReq {
    input: SetupInput,
    seconds: u64,
}

async fn survey_start(State(a): State<App>, h: HeaderMap, Json(q): Json<SurveyReq>) -> Response {
    if let Err(r) = check(&a, &h) {
        return r;
    }
    if let Err(x) = allowed(&a, &q.input) {
        return x;
    }
    let seconds = q.seconds.clamp(30, 86_400);
    if let Some(t) = a.survey_task.recover().take() {
        t.abort();
    }
    *a.survey.recover() = Survey {
        running: true,
        seconds,
        ..Default::default()
    };
    let sv = a.survey.clone();
    let t = tokio::spawn(async move {
        let baud = match &q.input {
            SetupInput::Serial { baud, .. } => baud.unwrap_or(115_200),
            SetupInput::Tcp { .. } => 0,
        };
        let mut r = match open(&q.input, baud).await {
            Ok(r) => r,
            Err(e) => {
                let mut s = sv.recover();
                s.running = false;
                s.error = Some(format!("{e:#}"));
                return;
            }
        };
        let t0 = Instant::now();
        let mut pts = Accum::default();
        let mut from = None;
        let mut fr = gnss_codec::Framer::new();
        let mut sbf = gnss_engine::sbf::Deframer::default();
        let mut ubx = gnss_engine::ubx::Deframer::default();
        let mut text = String::new();
        let mut buf = [0u8; 4096];
        while t0.elapsed() < Duration::from_secs(seconds) {
            let n = match tokio::time::timeout(Duration::from_secs(5), r.read(&mut buf)).await {
                Ok(Ok(n)) if n > 0 => n,
                Ok(Ok(_)) | Ok(Err(_)) => {
                    sv.recover().error = Some("le récepteur ne répond plus".into());
                    break;
                }
                Err(_) => 0,
            };
            fr.push(&buf[..n]);
            for f in fr.drain_frames() {
                if matches!(f.msg_type(), 1005 | 1006) {
                    if let Some(p) = gnss_codec::station::decode_1005(f.payload()) {
                        if from != Some("1005") {
                            pts = Accum::default();
                            from = Some("1005");
                        }
                        pts.push([p.x, p.y, p.z]);
                    }
                }
            }
            // Septentrio en SBF : position du récepteur (PVTGeodetic), préférée au GGA.
            if from != Some("1005") {
                sbf.push(&buf[..n]);
                while let Some(b) = sbf.next_block() {
                    if let Some((lat, lon, h)) = gnss_engine::sbf::parse_pvt_geodetic(&b) {
                        if from != Some("sbf") {
                            pts = Accum::default();
                            from = Some("sbf");
                        }
                        let e = llh_to_ecef(Llh { lat, lon, h });
                        pts.push([e.x, e.y, e.z]);
                    }
                }
            }
            // u-blox en sortie brute : position du récepteur (NAV-PVT), préférée au GGA.
            if !matches!(from, Some("1005" | "sbf")) {
                ubx.push(&buf[..n]);
                while let Some((class, id, p)) = ubx.next_frame() {
                    if (class, id) != (gnss_engine::ubx::NAV, gnss_engine::ubx::PVT) {
                        continue;
                    }
                    if let Some((lat, lon, h)) = gnss_engine::ubx::parse_nav_pvt(&p) {
                        if from != Some("ubx") {
                            pts = Accum::default();
                            from = Some("ubx");
                        }
                        let e = llh_to_ecef(Llh { lat, lon, h });
                        pts.push([e.x, e.y, e.z]);
                    }
                }
            }
            if !matches!(from, Some("1005" | "sbf" | "ubx")) {
                text.push_str(&String::from_utf8_lossy(&buf[..n]));
                while let Some(i) = text.find('\n') {
                    let line: String = text.drain(..=i).collect();
                    if let Some(l) = gga_llh(line.trim()) {
                        let e = llh_to_ecef(l);
                        pts.push([e.x, e.y, e.z]);
                        from = Some("gga");
                    }
                }
                if text.len() > 8192 {
                    text.clear();
                }
            }
            let mut s = sv.recover();
            s.elapsed_s = t0.elapsed().as_secs();
            s.samples = pts.len();
            s.from = from;
            if let Some((m, sd)) = pts.result() {
                s.mean = Some(m);
                s.std_enu_m = Some(sd);
            }
        }
        sv.recover().running = false;
    });
    *a.survey_task.recover() = Some(t.abort_handle());
    Json(json!({ "started": true, "seconds": seconds })).into_response()
}

async fn survey_get(State(a): State<App>, h: HeaderMap) -> Response {
    if let Err(r) = check(&a, &h) {
        return r;
    }
    let s = a.survey.recover().clone();
    Json(s).into_response()
}

async fn survey_stop(State(a): State<App>, h: HeaderMap) -> Response {
    if let Err(r) = check(&a, &h) {
        return r;
    }
    if let Some(t) = a.survey_task.recover().take() {
        t.abort();
    }
    a.survey.recover().running = false;
    Json(json!({ "stopped": true })).into_response()
}

// ---------------------------------------------------------------------------------------------
// Étape 3 : caster

#[derive(Debug, Clone, Deserialize)]
pub struct CasterReq {
    pub host: String,
    #[serde(default = "default_port")]
    pub port: u16,
    pub mountpoint: String,
    #[serde(default)]
    pub user: Option<String>,
    pub password: String,
    #[serde(default = "default_version")]
    pub version: u8,
    /// NTRIP sur TLS (certificat du caster vérifié par les autorités publiques).
    #[serde(default)]
    pub tls: bool,
}

fn default_port() -> u16 {
    2101
}
fn default_version() -> u8 {
    2
}

async fn test_caster(State(a): State<App>, h: HeaderMap, Json(c): Json<CasterReq>) -> Response {
    if let Err(r) = check(&a, &h) {
        return r;
    }
    let mut ep = ntrip::Endpoint::new(c.host.clone(), c.port).with_auth(
        crate::output::source_user(c.user.clone(), c.mountpoint.trim()),
        c.password.clone(),
    );
    ep.agent = Some(crate::input::agent());
    if c.tls {
        ep = ep.with_tls(None);
    }
    let v = if c.version == 1 {
        ntrip::Version::V1
    } else {
        ntrip::Version::V2
    };
    let r = tokio::time::timeout(
        Duration::from_secs(12),
        ntrip::Source::connect(&ep, &c.mountpoint, v),
    )
    .await;
    // La connexion d'essai est refermée aussitôt : rien n'est envoyé au caster.
    let (ok, code, msg) = match r {
        Ok(Ok(_src)) => (true, "ok", "Le caster accepte cette source.".to_string()),
        Ok(Err(ntrip::NtripError::Unauthorized)) => (
            false,
            "auth_refused",
            "Mot de passe ou utilisateur refusé par le caster.".into(),
        ),
        Ok(Err(ntrip::NtripError::MountpointNotFound)) => (
            false,
            "not_found",
            "Point de montage inconnu de ce caster (ou refus d'accès, selon le caster).".into(),
        ),
        Ok(Err(ntrip::NtripError::Conflict)) => (
            false,
            "conflict",
            "Ce point de montage est déjà alimenté par une autre source.".into(),
        ),
        Ok(Err(e)) => (false, "network", e.to_string()),
        Err(_) => (false, "timeout", "Le caster ne répond pas.".into()),
    };
    Json(json!({ "ok": ok, "code": code, "message": msg })).into_response()
}

// ---------------------------------------------------------------------------------------------
// Enregistrement

#[derive(Debug, Deserialize)]
pub struct SaveReq {
    #[serde(default)]
    pub name: String,
    #[serde(default)]
    pub update_signing_key: Option<String>,
    pub input: SetupInput,
    #[serde(default)]
    pub position: Option<Llh>,
    #[serde(default)]
    pub station_id: Option<u16>,
    #[serde(default)]
    pub antenna: Option<String>,
    /// Repère et origine de la position (rapport collé, point 11), facultatifs.
    #[serde(default)]
    pub frame: Option<String>,
    #[serde(default)]
    pub origin: Option<String>,
    pub caster: CasterReq,
}

/// Configuration produite par l'assistant (une chaîne `base`).
pub fn build_config(r: &SaveReq) -> Result<Config> {
    let update_signing_key = r
        .update_signing_key
        .as_deref()
        .map(str::trim)
        .filter(|key| !key.is_empty())
        .map(str::to_owned);
    if let Some(key) = &update_signing_key {
        anyhow::ensure!(
            crate::update::public_key_valid(key),
            "clé publique de publication Ed25519 invalide"
        );
    }
    let input = match &r.input {
        SetupInput::Serial { device, baud } => Input::Serial {
            device: device.clone(),
            baud: baud.unwrap_or(115_200),
            role: Default::default(),
        },
        SetupInput::Tcp { address } => Input::Tcp {
            address: address.clone(),
            role: Default::default(),
        },
    };
    if let Some(p) = &r.position {
        if !(-90.0..=90.0).contains(&p.lat)
            || !(-180.0..=180.0).contains(&p.lon)
            || !(-500.0..=9000.0).contains(&p.h)
        {
            bail!("position hors limites");
        }
    }
    let station =
        (r.position.is_some() || r.station_id.is_some() || r.antenna.is_some()).then(|| {
            StationRewrite {
                station_id: r.station_id.unwrap_or(0),
                llh: r.position.map(|p| {
                    [
                        (p.lat * 1e9).round() / 1e9,
                        (p.lon * 1e9).round() / 1e9,
                        (p.h * 1e4).round() / 1e4,
                    ]
                }),
                frame: r
                    .frame
                    .as_deref()
                    .map(|f| f.trim().chars().take(32).collect::<String>())
                    .filter(|f| !f.is_empty() && r.position.is_some()),
                origin: r
                    .origin
                    .as_deref()
                    .map(|f| f.trim().chars().take(160).collect::<String>())
                    .filter(|f| !f.is_empty() && r.position.is_some()),
                antenna: r.antenna.clone().filter(|a| !a.trim().is_empty()),
                inject_every_s: 10,
                ..Default::default()
            }
        });
    Ok(Config {
        mode: None,
        version: crate::config::CONFIG_VERSION,
        station: StationInfo {
            tagline: None,
            name: r.name.trim().chars().take(64).collect(),
            auto_receivers: None,
            update_signing_key,
        },
        api: Default::default(),
        pipelines: vec![Pipeline {
            id: "base".into(),
            enabled: true,
            inputs: vec![input],
            failover_after_s: 10,
            station,
            filter: Default::default(),
            complete: None,
            monitor: None,
            outputs: vec![Output::Ntrip {
                enabled: true,
                host: r.caster.host.trim().to_string(),
                port: r.caster.port,
                mountpoint: r.caster.mountpoint.trim().to_string(),
                version: if r.caster.version == 1 { 1 } else { 2 },
                user: r.caster.user.clone().filter(|u| !u.is_empty()),
                secret: Secret {
                    password_file: Some(PathBuf::from("secrets/caster")),
                    password_env: None,
                },
                name: None,
                drop_types: vec![],
                keep_types: vec![],
                antenna: Default::default(),
                tls: r.caster.tls,
                ca_file: None,
            }],
        }],
        hub: vec![],
        backup: None,
        notify: None,
        snmp: None,
    })
}

/// Écrit la configuration et le secret (0600), atomiquement.
pub fn write_files(dir: &Path, config_name: &Path, cfg: &Config, password: &str) -> Result<()> {
    write_files_named(dir, config_name, cfg, password, "caster")
}

/// Ajoute la chaîne de `new` (un récepteur) à la configuration existante ; rend la configuration
/// complète et l'identifiant de la nouvelle chaîne (`base2`, `base3`…).
pub fn add_receiver(config_path: &Path, new: Config, edition: Edition) -> Result<(Config, String)> {
    let mut cfg = Config::load(config_path)?;
    let mut p = new
        .pipelines
        .into_iter()
        .next()
        .context("aucune chaîne à ajouter")?;
    let n = (2..)
        .find(|n| !cfg.pipelines.iter().any(|q| q.id == format!("base{n}")))
        .expect("suite infinie : un nom libre existe");
    p.id = format!("base{n}");
    for o in &mut p.outputs {
        if let Output::Ntrip {
            secret, mountpoint, ..
        } = o
        {
            if cfg
                .pipelines
                .iter()
                .flat_map(|q| q.outputs.iter())
                .any(|x| matches!(x, Output::Ntrip { mountpoint: m, .. } if m == mountpoint))
            {
                bail!("le point de montage {mountpoint} est déjà utilisé par un autre récepteur");
            }
            secret.password_file = Some(PathBuf::from(format!("secrets/caster-{}", p.id)));
        }
    }
    let id = p.id.clone();
    cfg.pipelines.push(p);
    cfg.validate(edition)?;
    // Copie de l'ancienne configuration, au cas où.
    let _ = std::fs::copy(config_path, config_path.with_extension("toml.avant-ajout"));
    Ok((cfg, id))
}

/// Crée `path` en 0600 dès l'ouverture (jamais lisible par d'autres, même un instant).
fn write_private(path: &Path, data: &[u8]) -> Result<()> {
    use std::io::Write;
    let mut o = std::fs::OpenOptions::new();
    o.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        o.mode(0o600);
    }
    let mut f = o
        .open(path)
        .with_context(|| format!("création de {}", path.display()))?;
    f.write_all(data)?;
    f.sync_all()?;
    Ok(())
}

fn write_files_named(
    dir: &Path,
    config_name: &Path,
    cfg: &Config,
    password: &str,
    secret_name: &str,
) -> Result<()> {
    let secrets = dir.join("secrets");
    std::fs::create_dir_all(&secrets).context("création du dossier secrets")?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(&secrets, std::fs::Permissions::from_mode(0o700))
            .context("dossier secrets : passage en 0700 impossible")?;
    }
    let sp = secrets.join(secret_name);
    let tmp = secrets.join(format!(".{secret_name}.{}.tmp", std::process::id()));
    // Un reste (ou un lien symbolique) au nom temporaire est retiré : le fichier est ensuite créé
    // neuf (`create_new`, jamais à travers un lien), directement en 0600.
    let _ = std::fs::remove_file(&tmp);
    write_private(&tmp, password.as_bytes()).context("écriture du mot de passe")?;
    std::fs::rename(&tmp, &sp)?;
    let text = format!(
        "# Écrit par l'assistant de mise en route de Station de RTK Community le {}.\n# Le mot de passe du caster est dans secrets/caster (0600), jamais ici.\n\n{}",
        horodate::Horodate::now().format("%Y-%m-%d %H:%M UTC"),
        toml::to_string_pretty(cfg).context("mise en forme de la configuration")?
    );
    let tmp = dir.join(".station.toml.tmp");
    std::fs::write(&tmp, text).context("écriture de la configuration")?;
    std::fs::rename(&tmp, config_name).context("mise en place de la configuration")?;
    Ok(())
}

async fn save(State(a): State<App>, h: HeaderMap, Json(r): Json<SaveReq>) -> Response {
    if let Err(resp) = check(&a, &h) {
        return resp;
    }
    if r.caster.password.is_empty()
        || r.caster.mountpoint.trim().is_empty()
        || r.caster.host.trim().is_empty()
    {
        return err(
            StatusCode::UNPROCESSABLE_ENTITY,
            "invalid",
            "caster : adresse, point de montage et mot de passe requis",
        );
    }
    let cfg = match build_config(&r) {
        Ok(mut c) => {
            // Même adresse que l'assistant : l'interface ne change pas de port au redémarrage.
            c.api.listen = a.listen.clone();
            c
        }
        Err(e) => {
            return err(
                StatusCode::UNPROCESSABLE_ENTITY,
                "invalid",
                format!("{e:#}"),
            )
        }
    };
    if let Err(e) = cfg.validate(a.edition) {
        return err(
            StatusCode::UNPROCESSABLE_ENTITY,
            "invalid",
            format!("{e:#}"),
        );
    }
    let dir = a
        .config_path
        .parent()
        .map(Path::to_path_buf)
        .unwrap_or_else(|| PathBuf::from("."));
    let written = if a.add {
        match add_receiver(&a.config_path, cfg, a.edition) {
            Ok((full, id)) => write_files_named(
                &dir,
                &a.config_path,
                &full,
                &r.caster.password,
                &format!("caster-{id}"),
            ),
            Err(e) => {
                return err(
                    StatusCode::UNPROCESSABLE_ENTITY,
                    "invalid",
                    format!("{e:#}"),
                );
            }
        }
    } else if a.config_path.exists() {
        return err(
            StatusCode::CONFLICT,
            "exists",
            "une configuration existe déjà : l'assistant ne la remplace pas",
        );
    } else {
        write_files(&dir, &a.config_path, &cfg, &r.caster.password)
    };
    if let Err(e) = written {
        return err(
            StatusCode::INTERNAL_SERVER_ERROR,
            "write_failed",
            format!("{e:#} (le dossier de configuration doit être accessible en écriture pendant la mise en route)"),
        );
    }
    tracing::info!(
        "assistant : configuration enregistrée dans {} ; redémarrage",
        a.config_path.display()
    );
    // Arrêt différé : la réponse part d'abord ; le superviseur (Docker, systemd) relance la
    // station, qui démarre cette fois en service normal.
    tokio::spawn(async {
        tokio::time::sleep(Duration::from_millis(1500)).await;
        std::process::exit(0);
    });
    Json(json!({ "saved": true, "restart_in_s": 2 })).into_response()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn app(code: &str) -> App {
        App {
            edition: Edition::Station,
            config_path: PathBuf::from("/nonexistent/station.toml"),
            add: false,
            code: Arc::new(Mutex::new(code.into())),
            only: Default::default(),
            listen: "127.0.0.1:0".into(),
            fails: Default::default(),
            survey: Default::default(),
            survey_task: Default::default(),
            rx_busy: Default::default(),
        }
    }

    async fn body(r: Response) -> (StatusCode, Value) {
        let st = r.status();
        let b = axum::body::to_bytes(r.into_body(), usize::MAX)
            .await
            .unwrap();
        (st, serde_json::from_slice(&b).unwrap())
    }

    /// « Configurer mon récepteur » sur un F9P neuf (doublure u-blox en TCP) : aperçu avec les
    /// valeurs en vigueur, refus sans confirmation, envoi accusé et vérifié par les mesures
    /// RXM-RAWX, sauvegarde des valeurs d'avant, puis retour arrière relu conforme.
    #[tokio::test]
    async fn configurer_un_f9p_neuf_puis_revenir_en_arriere() {
        let d = tempfile::tempdir().unwrap();
        let mut a = app("ABCDE-FGHJK");
        a.config_path = d.path().join("station.toml");
        let h = with_code("ABCDE-FGHJK");
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let address = l.local_addr().unwrap().to_string();
        let sim = tokio::spawn(async move {
            // F9P neuf : 1 Hz, modèle portable, UBX permis en USB, aucune sortie brute.
            let mut sim = crate::ubxcfg::Simulator {
                values: [(0x3021_0001, 1000), (0x2011_0021, 0), (0x1078_0001, 1)].into(),
                unknown: Vec::new(),
            };
            // Aperçu, envoi, retour arrière : trois connexions.
            for _ in 0..3 {
                let (s, _) = l.accept().await.unwrap();
                let _ = sim.run(s).await;
            }
            sim.values
        });
        let req = |confirm: bool| RxReq {
            input: SetupInput::Tcp {
                address: address.clone(),
            },
            model: "ublox_brut".into(),
            port: "usb".into(),
            rate_hz: 1,
            persist: false,
            confirm,
            uart_baud: None,
            login: None,
        };
        let (st, v) = body(rx_preview(State(a.clone()), h.clone(), Json(req(false))).await).await;
        assert_eq!(st, StatusCode::OK, "{v}");
        assert_eq!(v["commands"].as_array().unwrap().len(), 1);
        assert_eq!(v["diff"]["changed"], 5, "{v}");
        assert!(v["restore"].as_bool().unwrap());
        // Sans confirmation : rien n'est envoyé (et la doublure n'est pas contactée).
        let (st, _) = body(rx_apply(State(a.clone()), h.clone(), Json(req(false))).await).await;
        assert_eq!(st, StatusCode::BAD_REQUEST);
        let (st, v) = body(rx_apply(State(a.clone()), h.clone(), Json(req(true))).await).await;
        assert_eq!(st, StatusCode::OK, "{v}");
        assert!(v["completed"].as_bool().unwrap(), "{v}");
        assert!(v["verification"]["ok"].as_bool().unwrap(), "{v}");
        assert!(v["verification"]["ubx_rawx"].as_u64().unwrap() > 0);
        let backup = v["backup"].as_str().unwrap().to_string();
        let saved = crate::ubxcfg::Backup::load(&d.path().join(&backup)).unwrap();
        assert!(saved
            .values
            .iter()
            .any(|x| x.key == 0x2091_02A7 && x.value == 0));
        // Nom de sauvegarde hors du dossier : refusé.
        let bad = RestoreReq {
            input: SetupInput::Tcp {
                address: address.clone(),
            },
            backup: "../ubx-config-avant-x.json".into(),
            persist: false,
            confirm: true,
        };
        let (st, _) = body(rx_restore(State(a.clone()), h.clone(), Json(bad)).await).await;
        assert_eq!(st, StatusCode::BAD_REQUEST);
        let back = RestoreReq {
            input: SetupInput::Tcp { address },
            backup,
            persist: false,
            confirm: true,
        };
        let (st, v) = body(rx_restore(State(a.clone()), h, Json(back)).await).await;
        assert_eq!(st, StatusCode::OK, "{v}");
        assert!(v["conform"].as_bool().unwrap(), "{v}");
        let values = sim.await.unwrap();
        assert_eq!(values.get(&0x2091_02A7), Some(&0), "RAWX USB revenu à 0");
        assert_eq!(
            values.get(&0x2011_0021),
            Some(&0),
            "modèle dynamique revenu"
        );
    }

    /// F9P d'usine sur l'UART1 à 38 400 bauds : le débit passe à 115 200 en dernier, le port est
    /// rouvert à ce débit pour la vérification ; le retour arrière laisse le débit tel quel.
    #[tokio::test]
    async fn f9p_sur_uart1_debit_monte_puis_verifie() {
        let d = tempfile::tempdir().unwrap();
        let mut a = app("ABCDE-FGHJK");
        a.config_path = d.path().join("station.toml");
        let h = with_code("ABCDE-FGHJK");
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let address = l.local_addr().unwrap().to_string();
        let sim = tokio::spawn(async move {
            let mut sim = crate::ubxcfg::Simulator {
                values: [(0x3021_0001, 1000), (0x4052_0001, 38_400), (0x1074_0001, 1)].into(),
                unknown: Vec::new(),
            };
            // Aperçu ; envoi puis réouverture au nouveau débit ; retour arrière.
            for _ in 0..4 {
                let (s, _) = l.accept().await.unwrap();
                let _ = sim.run(s).await;
            }
            sim.values
        });
        let req = |confirm: bool| RxReq {
            input: SetupInput::Tcp {
                address: address.clone(),
            },
            model: "ublox_brut".into(),
            port: "uart1".into(),
            rate_hz: 1,
            persist: false,
            confirm,
            uart_baud: Some(115_200),
            login: None,
        };
        let (st, v) = body(rx_preview(State(a.clone()), h.clone(), Json(req(false))).await).await;
        assert_eq!(st, StatusCode::OK, "{v}");
        assert_eq!(v["baud_change"], 115_200);
        assert_eq!(v["commands"].as_array().unwrap().len(), 2);
        assert_eq!(v["diff"]["changed"], 6, "{v}");
        assert!(v["diff"]["lines"]
            .as_array()
            .unwrap()
            .iter()
            .any(|l| l["name"] == "CFG-UART1-BAUDRATE (bauds)" && l["current"] == 38_400));
        let (st, v) = body(rx_apply(State(a.clone()), h.clone(), Json(req(true))).await).await;
        assert_eq!(st, StatusCode::OK, "{v}");
        assert!(v["completed"].as_bool().unwrap(), "{v}");
        assert_eq!(v["steps"].as_array().unwrap().len(), 2);
        assert_eq!(v["new_baud"], 115_200);
        assert!(v["verification"]["ok"].as_bool().unwrap(), "{v}");
        let back = RestoreReq {
            input: SetupInput::Tcp { address },
            backup: v["backup"].as_str().unwrap().into(),
            persist: false,
            confirm: true,
        };
        let (st, v) = body(rx_restore(State(a.clone()), h, Json(back)).await).await;
        assert_eq!(st, StatusCode::OK, "{v}");
        assert!(
            v["conform"].as_bool().unwrap() && v["baud_kept"].as_bool().unwrap(),
            "{v}"
        );
        let values = sim.await.unwrap();
        assert_eq!(values.get(&0x4052_0001), Some(&115_200), "débit gardé");
        assert_eq!(values.get(&0x2091_02A5), Some(&0), "RAWX UART1 revenu à 0");
    }

    fn with_code(c: &str) -> HeaderMap {
        let mut h = HeaderMap::new();
        h.insert("x-setup-code", c.parse().unwrap());
        h
    }

    /// Code de dix caractères sans signes ambigus ; saisie tolérante (casse, tiret, espace) ; après
    /// cinq codes faux, les faux sont refusés d'office mais le bon passe toujours.
    #[test]
    fn code_de_mise_en_route() {
        let c = new_setup_code();
        assert_eq!(c.len(), 11);
        assert_eq!(&c[5..6], "-");
        assert!(c
            .bytes()
            .filter(|b| *b != b'-')
            .all(|b| CODE_ALPHABET.contains(&b)));
        assert_ne!(new_setup_code(), c);

        let a = app("ABCDE-FGHJK");
        assert!(check(&a, &with_code("ABCDE-FGHJK")).is_ok());
        assert!(check(&a, &with_code("abcde fghjk")).is_ok());
        assert!(check(&a, &with_code("ABCDEFGHJK")).is_ok());
        for _ in 0..5 {
            let r = check(&a, &with_code("ZZZZZ-ZZZZZ")).unwrap_err();
            assert_eq!(r.status(), StatusCode::FORBIDDEN);
        }
        let r = check(&a, &with_code("ZZZZZ-ZZZZZ")).unwrap_err();
        assert_eq!(r.status(), StatusCode::TOO_MANY_REQUESTS);
        assert!(
            check(&a, &with_code("abcde-fghjk")).is_ok(),
            "le bon code n'est jamais bloqué"
        );
        assert!(check(&a, &HeaderMap::new()).is_err());
    }

    #[test]
    fn reconnaissance_des_flux() {
        let p = gnss_codec::station::StationPosition {
            msg_type: 1005,
            station_id: 1,
            itrf_year: 0,
            gps: true,
            glonass: false,
            galileo: true,
            x: 4_100_000.0,
            y: 310_000.0,
            z: 4_850_000.0,
            antenna_height: None,
            ..Default::default()
        };
        let mut b = gnss_codec::frame::encode_frame(&gnss_codec::station::encode_1005(&p));
        b.extend(gnss_codec::frame::encode_frame(
            &gnss_codec::station::encode_1005(&p),
        ));
        let s = sniff(&b);
        assert_eq!(s.protocol(), "rtcm");
        assert_eq!(s.position_from, Some("1005"));
        assert!(!s.has_observations);
        let body = "GNGGA,101112.00,4500.0000,N,00300.0000,E,1,12,0.8,300.0,M,50.0,M,,";
        let cs = body.bytes().fold(0u8, |a, b| a ^ b);
        let gga = format!("${body}*{cs:02X}");
        let mut t = format!("{gga}\r\n{gga}\r\n").into_bytes();
        let s = sniff(&t);
        assert_eq!(s.protocol(), "nmea");
        let l = s.position.unwrap();
        assert!(
            (l.h - 350.0).abs() < 1e-6 && (l.lat - 45.0).abs() < 1e-9,
            "{l:?}"
        );
        t.extend(b);
        assert_eq!(sniff(&t).protocol(), "mixte");
        assert_eq!(sniff(b"\x00\x01bruit").protocol(), "inconnu");
    }

    /// Septentrio réglé par RTKBase (SBF) : mesures reconnues, position tirée de PVTGeodetic.
    #[test]
    fn sbf_brut_reconnu() {
        use gnss_engine::obs::{EpochObs, ObsSignal, SatObs};
        use gnss_engine::sat::{Sat, Signal, Sys};
        let e = EpochObs {
            t: gnss_engine::time::Epoch::from_gps(2443, 259_200.0),
            station_id: 0,
            sats: vec![SatObs {
                sat: Sat::new(Sys::Gps, 7),
                glo_channel: None,
                signals: vec![ObsSignal {
                    sig: Signal::new(1, 'C'),
                    code: Some(21_000_000.0),
                    phase: None,
                    doppler: None,
                    cnr: Some(45.0),
                    lock_ms: None,
                    slip: false,
                    half_cycle: false,
                }],
            }],
        };
        let mut buf = gnss_engine::sbf::encode_meas_epoch(&e);
        let mut pvt = vec![0u8; 88];
        pvt[6] = 1;
        pvt[8..16].copy_from_slice(&45.0f64.to_radians().to_le_bytes());
        pvt[16..24].copy_from_slice(&3.0f64.to_radians().to_le_bytes());
        pvt[24..32].copy_from_slice(&400.0f64.to_le_bytes());
        buf.extend(gnss_engine::sbf::block(
            gnss_engine::sbf::PVT_GEODETIC,
            2,
            &pvt,
        ));
        let s = sniff(&buf);
        assert_eq!(s.protocol(), "sbf_brut");
        assert!(s.has_observations);
        assert_eq!(s.position_from, Some("sbf"));
        assert!((s.position.unwrap().lat - 45.0).abs() < 1e-9);
        assert!(advice(&s).contains("convertit"));
    }

    /// Des paires `B5 62` au hasard dans un flux RTCM ne font pas un flux « mixte » ; de vraies
    /// trames UBX, si. Un gros tampon (14 s de MSM7) garde sa 1005.
    #[test]
    fn ubx_compte_sur_trames_valides_et_gros_tampon() {
        let p = gnss_codec::station::StationPosition {
            msg_type: 1005,
            x: 4_100_000.0,
            y: 310_000.0,
            z: 4_850_000.0,
            ..Default::default()
        };
        let mut b = gnss_codec::frame::encode_frame(&gnss_codec::station::encode_1005(&p));
        for k in 0..400u32 {
            // MSM7 factice dont la charge contient des paires B5 62.
            let mut m = vec![0x43, 0x50, (k >> 8) as u8, k as u8];
            m.extend([0xB5, 0x62].repeat(200));
            b.extend(gnss_codec::frame::encode_frame(&m));
        }
        assert!(b.len() > 128 * 1024);
        let s = sniff(&b);
        assert_eq!(s.ubx_frames, 0);
        assert_eq!(s.protocol(), "rtcm");
        assert_eq!(
            s.position_from,
            Some("1005"),
            "1005 perdue dans un gros tampon"
        );
        assert_eq!(s.rtcm_frames, 401);
        // Deux vraies trames UBX (NAV-PVT vide) : mixte.
        let mut ubx = vec![0xB5, 0x62, 0x01, 0x07, 0x00, 0x00];
        let (mut ca, mut cb) = (0u8, 0u8);
        for &x in &ubx[2..] {
            ca = ca.wrapping_add(x);
            cb = cb.wrapping_add(ca);
        }
        ubx.extend([ca, cb]);
        let mut t = b.clone();
        t.extend(&ubx);
        t.extend(&ubx);
        assert_eq!(sniff(&t).protocol(), "mixte");
    }

    #[test]
    fn moyenne_et_dispersion() {
        let c = llh_to_ecef(Llh {
            lat: 45.0,
            lon: 3.0,
            h: 300.0,
        });
        let pts = [[c.x + 1.0, c.y, c.z], [c.x - 1.0, c.y, c.z]];
        let (m, sd) = mean_std(&pts).unwrap();
        assert!((m.lat - 45.0).abs() < 1e-7 && (m.h - 300.0).abs() < 1e-3);
        let tot = (sd[0] * sd[0] + sd[1] * sd[1] + sd[2] * sd[2]).sqrt();
        assert!((tot - 1.0).abs() < 1e-6, "{sd:?}");
    }

    #[test]
    fn assistant_release_key_is_explicit_and_roundtrips() {
        use base64::Engine;
        let key = format!(
            "ed25519:{}",
            base64::engine::general_purpose::STANDARD.encode([7u8; 32])
        );
        let mut value = json!({"input":{"kind":"tcp","address":"127.0.0.1:1"}, "caster":{"host":"127.0.0.1", "mountpoint":"FIXTURE", "password":"synthetic"}});
        let absent = build_config(&serde_json::from_value(value.clone()).unwrap()).unwrap();
        assert!(absent.station.update_signing_key.is_none());
        for invalid in ["bad", "ed25519:AAAA", "ed25519:-----BEGIN PRIVATE KEY-----"] {
            value["update_signing_key"] = json!(invalid);
            assert!(build_config(&serde_json::from_value(value.clone()).unwrap()).is_err());
        }
        value["update_signing_key"] = json!(format!(" {key} "));
        let cfg = build_config(&serde_json::from_value(value).unwrap()).unwrap();
        cfg.validate(Edition::Station).unwrap();
        assert_eq!(
            cfg.station.update_signing_key.as_deref(),
            Some(key.as_str())
        );
        assert!(cfg.hub.is_empty());
        let mut with_hub = cfg.clone();
        with_hub.hub.push(
            serde_json::from_value(json!({
                "url":"http://127.0.0.1:1", "token_file":"synthetic-token",
                "update_signing_key":"bad"
            }))
            .unwrap(),
        );
        assert!(with_hub.validate(Edition::Station).is_err());
        with_hub.hub[0].update_signing_key = Some(key.clone());
        with_hub.validate(Edition::Station).unwrap();
        let serialized = toml::to_string(&cfg).unwrap();
        let restored: Config = toml::from_str(&serialized).unwrap();
        assert_eq!(
            restored.station.update_signing_key,
            cfg.station.update_signing_key
        );
    }

    #[test]
    fn configuration_de_l_assistant() {
        let r: SaveReq = serde_json::from_value(json!({
            "name": "Base du club", "input": {"kind": "serial", "device": "/dev/ttyACM0"},
            "position": {"lat": 45.1234567891, "lon": 3.5, "h": 312.3456}, "station_id": 12,
            "caster": {"host": "192.0.2.8", "mountpoint": "CLUB", "password": "secret-a-ne-pas-ecrire"}
        }))
        .unwrap();
        let cfg = build_config(&r).unwrap();
        cfg.validate(Edition::Station).unwrap();
        let d = tempfile::tempdir().unwrap();
        let path = d.path().join("station.toml");
        write_files(d.path(), &path, &cfg, &r.caster.password).unwrap();
        let text = std::fs::read_to_string(&path).unwrap();
        assert!(!text.contains("secret-a-ne-pas-ecrire"), "{text}");
        let back = Config::load(&path).unwrap();
        back.validate(Edition::Station).unwrap();
        assert_eq!(back.pipelines[0].station.as_ref().unwrap().station_id, 12);
        assert_eq!(
            std::fs::read_to_string(d.path().join("secrets/caster")).unwrap(),
            "secret-a-ne-pas-ecrire"
        );
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let m = std::fs::metadata(d.path().join("secrets/caster"))
                .unwrap()
                .permissions()
                .mode();
            assert_eq!(m & 0o777, 0o600);
        }
    }
}

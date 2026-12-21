//! API locale et interfaces des deux éditions. Mêmes conventions JSON que le hub : erreurs
//! `{error, code, retryable, retry_after_s, request_id}`. Lectures ouvertes (sauf l'ancien réglage
//! `[api] user`) ; toute écriture exige d'être connecté (mot de passe de la station donné une fois,
//! session jusqu'à « Se déconnecter », module `uiauth` et `actionsession`).

use crate::sync::Recover;
use std::path::PathBuf;
use std::sync::Arc;

use axum::extract::State;
use axum::http::{header, StatusCode};
use axum::response::{Html, IntoResponse, Response};
use axum::routing::{get, post};
use axum::{Json, Router};
use serde_json::{json, Value};

use crate::config::{Config, Output};
use crate::correction::{self, ApplyRequest};
use crate::state::Shared;
use crate::Edition;

struct PairingFlow {
    session: crate::pairing::Session,
    /// Récepteurs de la démarche, dans l'ordre des noms de base proposés (le premier d'abord).
    pipelines: Vec<String>,
    replace: bool,
    expected_config: String,
    installed: bool,
    /// Décision du hub (validée par l'administrateur ou automatiquement), montrée à la fin.
    decision: Value,
}

#[derive(Clone)]
struct App {
    shared: Arc<Shared>,
    config: Arc<serde_json::Value>,
    /// Configuration complète (avec coordonnées) : jamais servie telle quelle.
    full: Arc<Config>,
    config_path: Arc<PathBuf>,
    base: Arc<PathBuf>,
    /// Sessions de connexion : navigateurs qui ont donné le mot de passe (`actionsession`).
    sessions: Arc<crate::actionsession::Sessions>,
    /// Maintenance du récepteur (une chaîne à la fois).
    maint: Arc<crate::maintenance::Maint>,
    /// Mot de passe de la station (`uiauth`).
    login: Arc<crate::uiauth::Login>,
    pairing: Arc<tokio::sync::Mutex<Option<PairingFlow>>>,
}

const UI_STATION: &str = include_str!("ui/station.html");
/// Master : la même page que Station (onglets, vue du ciel, hub), titrée « Station Master » ;
/// l'onglet Flux et les réglages donnent le détail technique des deux éditions.
static UI_MASTER: std::sync::LazyLock<String> = std::sync::LazyLock::new(|| {
    UI_STATION
        .replacen(
            "<title>Station de RTK Community</title>",
            "<title>Station de RTK Community Master</title>",
            1,
        )
        .replacen(
            ">Station de RTK Community<small",
            ">Station de RTK Community Master<small",
            1,
        )
});
const UI_COMMON: &str = include_str!("ui/common.js");
const UI_I18N_EN: &str = include_str!("ui/i18n-en.js");
const UI_SETTINGS: &str = include_str!("ui/settings.js");
const UI_HUBX: &str = include_str!("ui/hubx.js");
const UI_MONITOR: &str = include_str!("ui/monitor.js");
const UI_AGENTS: &str = include_str!("ui/agents.js");
const UI_TABS: &str = include_str!("ui/tabs.js");
const UI_RECEIVER: &str = include_str!("ui/receiver.js");
const UI_SYSTEM: &str = include_str!("ui/system.js");
const UI_DIAG: &str = include_str!("ui/diag.js");
const UI_RECORDS: &str = include_str!("ui/records.js");
const UI_FLUX: &str = include_str!("ui/flux.js");
const UI_WEBUI: &str = include_str!("ui/webui.js");
const UI_POSITION: &str = include_str!("ui/position.js");
/// Charte commune avec le hub (une seule source dans le dépôt : crates/charte/charte.css).
pub const UI_CHARTE: &str = include_str!("../../charte/charte.css");
/// Bibliothèques incluses (nom, version, licence), produites par `build.rs` depuis `Cargo.lock`.
const UI_BIBLIOTHEQUES: &str = include_str!(concat!(env!("OUT_DIR"), "/bibliotheques.json"));

/// Scripts communs des pages (thème, langue, dictionnaire anglais).
pub async fn ui_script(
    axum::extract::Path(name): axum::extract::Path<String>,
) -> axum::response::Response {
    let body = match name.as_str() {
        "common.js" => UI_COMMON,
        "i18n-en.js" => UI_I18N_EN,
        "settings.js" => UI_SETTINGS,
        "hubx.js" => UI_HUBX,
        "monitor.js" => UI_MONITOR,
        "agents.js" => UI_AGENTS,
        "tabs.js" => UI_TABS,
        "receiver.js" => UI_RECEIVER,
        "system.js" => UI_SYSTEM,
        "diag.js" => UI_DIAG,
        "records.js" => UI_RECORDS,
        "flux.js" => UI_FLUX,
        "webui.js" => UI_WEBUI,
        "position.js" => UI_POSITION,
        "bibliotheques.json" => UI_BIBLIOTHEQUES,
        "charte.css" => UI_CHARTE,
        _ => return (axum::http::StatusCode::NOT_FOUND, "").into_response(),
    };
    let kind = if name.ends_with(".json") {
        "application/json"
    } else if name.ends_with(".css") {
        "text/css; charset=utf-8"
    } else {
        "text/javascript; charset=utf-8"
    };
    (
        [
            (header::CONTENT_TYPE, kind),
            (header::CACHE_CONTROL, "max-age=300"),
            (header::X_CONTENT_TYPE_OPTIONS, "nosniff"),
        ],
        body,
    )
        .into_response()
}

pub fn router(shared: Arc<Shared>, cfg: Config, config_path: PathBuf) -> Router {
    let base = config_path
        .parent()
        .map(std::path::Path::to_path_buf)
        .unwrap_or_else(|| PathBuf::from("."));
    let maint = crate::maintenance::Maint::new(shared.edition, &config_path);
    tokio::spawn(maint.clone().watchdog());
    let maint_routes = maint.setup.router();
    let login = crate::uiauth::Login::from_config(&cfg.api, &base);
    if !login.configured() {
        tracing::info!("connexion : aucun mot de passe encore choisi ; la première visite de la page depuis le réseau local le fait créer");
    } else if login.read_protected() {
        tracing::info!("connexion : la lecture aussi demande le mot de passe ([api] user)");
    }
    // Sessions gardées d'un démarrage à l'autre ; toutes tombent si le mot de passe a changé.
    let sessions = Arc::new(crate::actionsession::Sessions::load(
        &base,
        crate::actionsession::fingerprint(login.line().as_deref()),
    ));
    let app = App {
        maint,
        sessions,
        pairing: Arc::new(tokio::sync::Mutex::new(None)),
        login: Arc::new(login),
        config: Arc::new(redacted(&cfg)),
        full: Arc::new(cfg),
        config_path: Arc::new(config_path),
        base: Arc::new(base),
        shared,
    };
    Router::new()
        .route("/", get(ui))
        .route("/ui/{name}", get(ui_script))
        .route("/health", get(health))
        .route("/api/status", get(status))
        .route("/api/config", get(config))
        .route("/api/correction/apply", post(apply_correction))
        .route("/api/advice/apply", post(apply_advice))
        .route("/api/hub/exchanges", get(hub_exchanges))
        .route("/api/monitor", get(monitor_now))
        .route("/api/monitor/history", get(monitor_history))
        .route("/api/settings", get(settings))
        .route("/api/devices", get(devices))
        .route("/api/settings/apply", post(apply_settings))
        // Ancienne page d'appairage : un seul endroit désormais, Réglages › Station › Hub.
        .route(
            "/pairing",
            get(|| async { axum::response::Redirect::permanent("/#reglages/station") }),
        )
        .route("/api/pairing/start", post(pairing_start))
        .route("/api/pairing/discover", get(pairing_discover))
        .route("/api/pairing/poll", post(pairing_poll))
        .route("/api/pairing/cancel", post(pairing_cancel))
        .route("/api/pairing/restart", post(pairing_restart))
        .route("/api/settings/ssr-check", get(ssr_check))
        .route("/api/settings/copy-diff", get(copy_diff))
        .route("/api/settings/ssr-state", post(ssr_state))
        .route("/api/journal/etats", get(journal_etats))
        .route("/api/notify/test", post(notify_test))
        .route("/api/agents", get(agents_report))
        .route("/api/flux/history", get(flux_history))
        .route("/api/flux/report", get(flux_report))
        .route("/api/pilier", get(pilier_status))
        .route("/api/records", get(records_list))
        .route("/api/records/file", get(records_file))
        .route("/api/records/check", get(records_check))
        .route("/api/records/delete", post(records_delete))
        .route("/api/system", get(system_info))
        .route("/api/system/storage", post(storage_action))
        .route("/api/system/logs", get(system_logs))
        .route("/api/system/logs.txt", get(system_logs_txt))
        .route("/api/diagnostics", get(diag_now))
        .route("/api/diagnostics/logs", get(diag_logs))
        .route("/api/diagnostics/logs.txt", get(diag_logs_txt))
        .route("/api/diagnostics/report.txt", get(diag_report))
        .route("/api/system/restart", post(system_restart))
        .route("/api/system/power", post(system_power))
        .route("/api/system/os", get(os_status).post(os_request))
        .route("/api/position", get(position_view))
        .route("/api/position/parse", post(position_parse))
        .route("/api/login", get(login_state).post(login_open))
        .route("/api/login/setup", post(login_setup))
        .route("/api/login/forgot", post(login_forgot))
        .route("/api/login/reset", post(login_reset))
        .route("/api/logout", post(logout))
        .route("/api/maintenance", get(maint_status))
        .route("/api/maintenance/open", post(maint_open))
        .route("/api/maintenance/extend", post(maint_extend))
        .route("/api/maintenance/close", post(maint_close))
        .route("/api/update", get(update_state))
        .route(
            "/api/update/upload",
            post(update_upload).layer(axum::extract::DefaultBodyLimit::max(
                crate::manualupd::MAX_BYTES + 1024,
            )),
        )
        .route("/api/receiver/webui", get(webui_status))
        .route("/api/receiver/webui/open", post(webui_open))
        .route("/api/receiver/webui/close", post(webui_close))
        .route(
            "/api/maintenance/firmware",
            post(maint_firmware).layer(axum::extract::DefaultBodyLimit::max(FIRMWARE_MAX_BYTES)),
        )
        .fallback(not_found)
        .with_state(app.clone())
        .merge(maint_routes)
        .layer(axum::middleware::from_fn_with_state(
            app.clone(),
            require_login,
        ))
        .layer(axum::middleware::from_fn_with_state(app, mark_session))
        .layer(axum::middleware::from_fn(mark_local))
        // Host attendu et Origin de la station pour toute écriture (audit extérieur F-02).
        .layer(axum::middleware::from_fn(crate::garde::layer))
}

/// Verrouillage progressif des connexions par adresse (audit extérieur F-05).
fn per_address() -> &'static crate::garde::PerAddress {
    static P: std::sync::OnceLock<crate::garde::PerAddress> = std::sync::OnceLock::new();
    P.get_or_init(Default::default)
}

/// Lien « mot de passe oublié » en cours.
fn oubli() -> &'static crate::garde::Oubli {
    static O: std::sync::OnceLock<crate::garde::Oubli> = std::sync::OnceLock::new();
    O.get_or_init(Default::default)
}

/// Échec de connexion depuis `ip` : compté ; au début d'un verrou, note dans Diagnostics et
/// alerte sur les canaux réglés.
fn login_failed(a: &App, ip: &str) {
    if let Some(secs) = per_address().fail(&format!("ip:{ip}"), std::time::Instant::now()) {
        crate::garde::note(
            &a.base,
            "Rafale d'échecs de connexion",
            &format!("adresse {ip} : connexion suspendue {secs} s, puis attente doublée à chaque échec"),
            "quelqu'un essaie des mots de passe sur la page de la station, ou un mot de passe oublié",
            "si ce n'est pas vous, cherchez l'appareil à cette adresse sur votre réseau ; si c'est vous, attendez, ou réinitialisez sur la machine : sudo rtkc-station --reset-password",
        );
    }
}

/// Connexion à l'interface (HTTP Basic) quand `[api] user` est réglé ; `/health` reste ouvert
/// (lanceur A/B, superviseur).
/// Pose `correction::LOCAL_PEER` : pair du réseau local et aucun en-tête de relais (une requête
/// relayée vient d'ailleurs, quelle que soit l'adresse du relais).
async fn mark_local(req: axum::extract::Request, next: axum::middleware::Next) -> Response {
    let relayed = ["x-forwarded-for", "forwarded", "x-real-ip"]
        .iter()
        .any(|h| req.headers().contains_key(*h));
    let local = !relayed
        && req
            .extensions()
            .get::<axum::extract::ConnectInfo<std::net::SocketAddr>>()
            .is_some_and(|c| correction::is_local_peer(c.0.ip()));
    correction::LOCAL_PEER.scope(local, next.run(req)).await
}

/// La requête vient-elle par HTTPS (derrière un relais qui l'annonce) ? Le cookie est alors `Secure`.
fn forwarded_https(h: &axum::http::HeaderMap) -> bool {
    h.get("x-forwarded-proto")
        .and_then(|v| v.to_str().ok())
        .is_some_and(|v| v.trim().eq_ignore_ascii_case("https"))
}

fn session_cookie(h: &axum::http::HeaderMap) -> Option<String> {
    crate::actionsession::cookie_token(h.get(header::COOKIE).and_then(|v| v.to_str().ok()))
}

/// Session de connexion (décision du propriétaire, 11/11/2026) : reconnaît le navigateur qui a
/// donné le mot de passe (cookie), ou un script qui le donne en HTTP Basic. Même règle depuis le
/// réseau local, par le tunnel du hub ou derrière un relais HTTPS.
async fn mark_session(
    State(app): State<App>,
    req: axum::extract::Request,
    next: axum::middleware::Next,
) -> Response {
    use crate::actionsession as sess;
    let mut session = session_cookie(req.headers()).and_then(|t| app.sessions.validate(&t));
    if session.is_none() {
        if let Some(h) = req
            .headers()
            .get(header::AUTHORIZATION)
            .and_then(|v| v.to_str().ok())
        {
            if app.login.check_basic(Some(h)) == crate::uiauth::Verdict::Ok {
                session = Some("basic".into());
            }
        }
    }
    sess::REQUEST
        .scope(sess::Request { session }, next.run(req))
        .await
}

impl App {
    /// Garde des écritures : `None` si connecté, sinon le refus 401 (`login_required`, ou `login_setup_required`
    /// tant qu'aucun mot de passe n'est choisi). La page ouvre alors la fenêtre de connexion.
    fn need_login(&self) -> Option<Response> {
        if crate::actionsession::active() {
            return None;
        }
        Some(if self.login.configured() {
            err(
                401,
                "login_required",
                "connectez-vous (mot de passe de la station) pour faire ce changement",
                false,
            )
        } else {
            err(
                401,
                "login_setup_required",
                "choisissez d'abord le mot de passe de la station (depuis le réseau local)",
                false,
            )
        })
    }
}

#[derive(serde::Deserialize)]
struct LoginRequest {
    #[serde(default)]
    password: String,
}

#[derive(serde::Deserialize, Default)]
struct SessionLogout {
    /// Appareil à déconnecter (liste des appareils connectés) ; absent : ce navigateur.
    #[serde(default)]
    id: Option<String>,
    /// Déconnecter tous les appareils.
    #[serde(default)]
    all: bool,
}

fn login_json(a: &App) -> serde_json::Value {
    let current = crate::actionsession::current();
    let local = correction::LOCAL_PEER.try_with(|l| *l).unwrap_or(false);
    json!({
        // Un mot de passe est choisi ; sinon la page propose de le créer (réseau local seulement).
        "configured": a.login.configured(),
        "setup_allowed": !a.login.configured() && local,
        "logged_in": current.is_some(),
        "read_protected": a.login.read_protected(),
        // « Mot de passe oublié ? » : courriel seulement si celui des alertes est réglé ; sinon
        // la page explique la voie locale (sudo rtkc-station --reset-password).
        "forgot_email": email_configured(a),
        // La liste des appareils n'est montrée qu'à qui est connecté.
        "sessions": if current.is_some() { a.sessions.list(current.as_deref()) } else { Vec::new() },
    })
}

/// Ouvre une session pour ce navigateur et remet le cookie.
fn open_session(a: &App, headers: &axum::http::HeaderMap, peer: &str) -> Response {
    let agent = headers
        .get(header::USER_AGENT)
        .and_then(|v| v.to_str().ok())
        .unwrap_or("");
    match a.sessions.create(peer, agent) {
        Ok((token, id)) => {
            tracing::info!("connexion : session ouverte pour {peer} (appareil {id})");
            let mut v = login_json(a);
            v["logged_in"] = true.into();
            v["sessions"] = a.sessions.list(Some(&id)).into();
            let mut resp = ([(header::CACHE_CONTROL, "no-store")], Json(v)).into_response();
            if let Ok(c) = header::HeaderValue::from_str(&crate::actionsession::set_cookie(
                &token,
                forwarded_https(headers),
            )) {
                resp.headers_mut().append(header::SET_COOKIE, c);
            }
            resp
        }
        Err(e) => err(
            500,
            "session_failed",
            format!("session non ouverte : {e:#}"),
            true,
        ),
    }
}

/// `GET /api/login` : mot de passe choisi ou non, ce navigateur est-il connecté, appareils
/// connectés. Renouvelle au passage la durée du cookie.
async fn login_state(State(a): State<App>, headers: axum::http::HeaderMap) -> Response {
    let mut resp = ([(header::CACHE_CONTROL, "no-store")], Json(login_json(&a))).into_response();
    if crate::actionsession::current().is_some_and(|c| c != "basic") {
        if let Some(v) = session_cookie(&headers).and_then(|t| {
            header::HeaderValue::from_str(&crate::actionsession::set_cookie(
                &t,
                forwarded_https(&headers),
            ))
            .ok()
        }) {
            resp.headers_mut().append(header::SET_COOKIE, v);
        }
    }
    resp
}

/// `POST /api/login` `{password}` : se connecter (une fois, jusqu'à « Se déconnecter »).
async fn login_open(
    State(a): State<App>,
    axum::extract::ConnectInfo(peer): axum::extract::ConnectInfo<std::net::SocketAddr>,
    headers: axum::http::HeaderMap,
    Json(r): Json<LoginRequest>,
) -> Response {
    if !a.login.configured() {
        return err(
            409,
            "login_setup_required",
            "aucun mot de passe n'est encore choisi : créez-le d'abord",
            false,
        );
    }
    let ip = peer.ip().to_string();
    if let Some(wait) = per_address().locked(&format!("ip:{ip}"), std::time::Instant::now()) {
        return err(
            429,
            "login_locked",
            format!("trop d'essais depuis cette adresse : réessayez dans {wait} s"),
            true,
        );
    }
    match a.login.check(&r.password) {
        crate::uiauth::Verdict::Ok => {
            per_address().success(&format!("ip:{ip}"));
            open_session(&a, &headers, &ip)
        }
        crate::uiauth::Verdict::Locked => err(
            429,
            "login_locked",
            "trop d'essais : réessayez dans une minute",
            true,
        ),
        crate::uiauth::Verdict::Refused => {
            login_failed(&a, &ip);
            err(403, "login_refused", "mot de passe incorrect", false)
        }
    }
}

/// `POST /api/login/setup` `{password}` : première visite, aucun mot de passe encore choisi. Depuis
/// le réseau local en accès direct seulement (pas par le tunnel du hub ni un relais) ; refusé dès
/// qu'un mot de passe existe.
async fn login_setup(
    State(a): State<App>,
    axum::extract::ConnectInfo(peer): axum::extract::ConnectInfo<std::net::SocketAddr>,
    headers: axum::http::HeaderMap,
    Json(r): Json<LoginRequest>,
) -> Response {
    if a.login.configured() {
        return err(
            409,
            "login_exists",
            "un mot de passe existe déjà : connectez-vous",
            false,
        );
    }
    if !correction::LOCAL_PEER.try_with(|l| *l).unwrap_or(false) {
        return err(
            403,
            "login_setup_local_only",
            "le mot de passe se crée depuis le réseau local de la station, en accès direct",
            false,
        );
    }
    match a.login.create(&r.password) {
        Ok(line) => {
            a.sessions
                .rekey(crate::actionsession::fingerprint(Some(&line)));
            tracing::info!("connexion : mot de passe de la station créé");
            open_session(&a, &headers, &peer.ip().to_string())
        }
        Err(e) => err(422, "login_setup_refused", format!("{e:#}"), false),
    }
}

fn email_configured(a: &App) -> bool {
    a.full
        .notify
        .as_ref()
        .is_some_and(|n| n.email_to.is_some() && n.email_smtp.is_some())
}

/// Réponse unique de la demande « mot de passe oublié ».
const FORGOT_MESSAGE: &str =
    "Si le courriel des alertes est réglé, un lien valable 30 minutes vient d'y être envoyé.";

/// `POST /api/login/forgot` : lien de réinitialisation, à usage unique, valable 30 min, envoyé
/// à l'adresse des alertes (`[notify] email_to`) seulement. Même réponse dans tous les cas ;
/// demandes limitées par adresse.
async fn login_forgot(
    State(a): State<App>,
    axum::extract::ConnectInfo(peer): axum::extract::ConnectInfo<std::net::SocketAddr>,
    headers: axum::http::HeaderMap,
) -> Response {
    let ip = peer.ip().to_string();
    let now = std::time::Instant::now();
    let key = format!("oubli:{ip}");
    if let Some(wait) = per_address().locked(&key, now) {
        return err(
            429,
            "quota_exceeded",
            format!("trop de demandes : réessayez dans {wait} s"),
            true,
        );
    }
    // Chaque demande compte (cinq libres, puis attente croissante) ; le compte global aussi.
    let started = per_address().fail(&key, now).is_some()
        | per_address().fail("oubli:station", now).is_some();
    let reply = (
        [(header::CACHE_CONTROL, "no-store")],
        Json(json!({ "ok": true, "message": FORGOT_MESSAGE })),
    )
        .into_response();
    if started
        || per_address().locked("oubli:station", now).is_some()
        || !email_configured(&a)
        || !a.login.configured()
    {
        return reply;
    }
    let Some(notify) = a.full.notify.clone() else {
        return reply;
    };
    // Lien vers cette station, seulement par un nom ou une adresse locale (jamais une adresse
    // publique choisie par le demandeur).
    let host = headers
        .get(header::HOST)
        .and_then(|v| v.to_str().ok())
        .unwrap_or("");
    let name = crate::garde::host_name(host);
    let local = name
        .parse::<std::net::IpAddr>()
        .map(correction::is_local_peer)
        .unwrap_or(true);
    if host.is_empty() || !local {
        return reply;
    }
    let scheme = if forwarded_https(&headers) {
        "https"
    } else {
        "http"
    };
    let token = oubli().issue(now);
    let body = format!(
        "Une réinitialisation du mot de passe de la station a été demandée depuis {ip}.\n\nPour choisir un nouveau mot de passe, ouvrez ce lien dans les 30 minutes (il ne sert qu'une fois) :\n{scheme}://{host}/#reinitialiser={token}\n\nTous les appareils connectés seront déconnectés. Si vous n'avez rien demandé, ignorez ce message : le mot de passe actuel reste valable."
    );
    let base = a.base.clone();
    tokio::spawn(async move {
        if let Err(e) = crate::notify::send_reset_mail(&notify, &base, &body).await {
            tracing::warn!("mot de passe oublié : courriel non envoyé ({e:#})");
        }
    });
    tracing::info!("connexion : lien de réinitialisation envoyé (demande de {ip})");
    reply
}

#[derive(serde::Deserialize)]
struct ResetRequest {
    token: String,
    password: String,
}

/// `POST /api/login/reset` `{token, password}` : lien valable → nouveau mot de passe, tous les
/// appareils déconnectés, celui-ci connecté.
async fn login_reset(
    State(a): State<App>,
    axum::extract::ConnectInfo(peer): axum::extract::ConnectInfo<std::net::SocketAddr>,
    headers: axum::http::HeaderMap,
    Json(r): Json<ResetRequest>,
) -> Response {
    let ip = peer.ip().to_string();
    let now = std::time::Instant::now();
    if let Some(wait) = per_address().locked(&format!("ip:{ip}"), now) {
        return err(
            429,
            "login_locked",
            format!("trop d'essais : réessayez dans {wait} s"),
            true,
        );
    }
    if r.password.chars().count() < 8 {
        return err(
            422,
            "login_setup_refused",
            "mot de passe de l'interface : 8 caractères au moins",
            false,
        );
    }
    if !oubli().consume(&r.token, now) {
        login_failed(&a, &ip);
        return err(
            400,
            "reset_invalid",
            "lien invalide, expiré ou déjà utilisé",
            false,
        );
    }
    match a.login.change(&r.password) {
        Ok(line) => {
            let n = a
                .sessions
                .rekey(crate::actionsession::fingerprint(Some(&line)));
            crate::garde::note(
                &a.base,
                "Mot de passe réinitialisé par courriel",
                &format!("depuis {ip} ; {n} appareil(s) déconnecté(s)"),
                "mot de passe oublié",
                "si personne ne l'a demandé, la boîte aux lettres des alertes est peut-être compromise : réinitialisez sur la machine (sudo rtkc-station --reset-password)",
            );
            open_session(&a, &headers, &ip)
        }
        Err(e) => err(422, "login_setup_refused", format!("{e:#}"), false),
    }
}

/// `POST /api/logout` : « Se déconnecter » (ce navigateur), ou déconnexion à distance d'un autre
/// appareil (`id`) ou de tous (`all`) par un utilisateur connecté.
async fn logout(
    State(a): State<App>,
    headers: axum::http::HeaderMap,
    body: axum::body::Bytes,
) -> Response {
    let r: SessionLogout = if body.is_empty() {
        SessionLogout::default()
    } else {
        match serde_json::from_slice(&body) {
            Ok(r) => r,
            Err(_) => return err(400, "invalid_request", "demande illisible", false),
        }
    };
    let current = crate::actionsession::current();
    let remote = r.all || r.id.as_ref().is_some_and(|id| current.as_ref() != Some(id));
    if remote {
        if let Some(resp) = a.need_login() {
            return resp;
        }
    }
    let mut gone = 0usize;
    let mut me = false;
    if r.all {
        gone = a.sessions.revoke_all();
        me = true;
    } else if let Some(id) = r.id.as_ref().filter(|_| remote) {
        gone = usize::from(a.sessions.revoke_id(id));
    } else if let Some(t) = session_cookie(&headers) {
        gone = usize::from(a.sessions.revoke_token(&t));
        me = true;
    }
    if gone > 0 {
        tracing::info!("connexion : {gone} appareil(s) déconnecté(s)");
    }
    let sessions = if me {
        Vec::new()
    } else {
        a.sessions.list(current.as_deref())
    };
    let mut resp = (
        [(header::CACHE_CONTROL, "no-store")],
        Json(json!({ "ok": true, "revoked": gone, "sessions": sessions })),
    )
        .into_response();
    if me {
        if let Ok(v) = header::HeaderValue::from_str(&crate::actionsession::clear_cookie(
            forwarded_https(&headers),
        )) {
            resp.headers_mut().append(header::SET_COOKIE, v);
        }
    }
    resp
}

/// Ancien réglage `[api] user` : la lecture aussi demande la connexion. La page, ses scripts, la
/// connexion elle-même et `/health` (lanceur A/B, superviseur) restent ouverts.
async fn require_login(
    State(app): State<App>,
    req: axum::extract::Request,
    next: axum::middleware::Next,
) -> Response {
    if app.login.read_protected() && !crate::actionsession::active() {
        let path = req.uri().path();
        let open = path == "/"
            || path == "/health"
            || path == "/pairing"
            || path.starts_with("/ui/")
            || path == "/api/login"
            || path == "/api/login/setup"
            || path == "/api/login/forgot"
            || path == "/api/login/reset"
            || path == "/api/logout";
        if !open {
            return app
                .need_login()
                .unwrap_or_else(|| err(401, "login_required", "connexion requise", false));
        }
    }
    next.run(req).await
}

fn err(status: u16, code: &str, msg: impl Into<String>, retryable: bool) -> Response {
    (
        StatusCode::from_u16(status).unwrap_or(StatusCode::INTERNAL_SERVER_ERROR),
        Json(
            json!({ "error": msg.into(), "code": code, "retryable": retryable,
                     "retry_after_s": null, "request_id": null }),
        ),
    )
        .into_response()
}

/// `POST /api/correction/apply` : applique l'écart suggéré par le hub à la coordonnée déclarée
/// (document 9), après vérification du code d'action, relecture de `position-check` et
/// déclaration au hub ; puis relance la station (code 76). Voir le module `correction`.
async fn apply_correction(State(a): State<App>, Json(r): Json<ApplyRequest>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    let Some(write_permit) = crate::settings::WritePermit::acquire() else {
        return err(
            409,
            "restart_pending",
            "un changement est déjà en cours : rechargez la page",
            true,
        );
    };
    let pid = r
        .pipeline
        .clone()
        .or_else(|| a.full.pipelines.first().map(|p| p.id.clone()))
        .unwrap_or_default();
    let Some(pipe) = a.full.pipelines.iter().find(|p| p.id == pid) else {
        return err(
            404,
            "pipeline_unknown",
            format!("chaîne {pid} inconnue"),
            false,
        );
    };
    let Some(rw) = pipe
        .station
        .as_ref()
        .filter(|s| s.position_ecef().is_some())
    else {
        return err(
            409,
            "no_declared_position",
            "cette chaîne ne déclare pas de coordonnée dans station.toml : c'est le récepteur qui émet la sienne, corrigez-la dans le récepteur",
            false,
        );
    };
    // Liaison avec le hub qui décrit cette chaîne (la nommée, sinon la première pour la première chaîne).
    let first = a.full.pipelines.first().map(|p| p.id.as_str());
    let Some(h) = a.full.hub.iter().find(|h| {
        h.pipeline.as_deref() == Some(pid.as_str())
            || (h.pipeline.is_none() && first == Some(pid.as_str()))
    }) else {
        return err(
            409,
            "no_hub",
            "cette chaîne n'est pas reliée à un Hub de RTK Community",
            false,
        );
    };
    let client = match crate::hub::Client::new(h, &a.base) {
        Ok(c) => c,
        Err(e) => return err(500, "hub_client", e.to_string(), false),
    };
    // Lecture fraîche du contrôle : l'écart appliqué est celui que le hub suggère maintenant.
    let pc = match client.get("/api/v1/station/position-check").await {
        Ok(v) => v,
        Err(e) => {
            return err(
                502,
                "hub_unreachable",
                format!("contrôle de position illisible : {e}"),
                e.retryable,
            )
        }
    };
    let now = crate::state::now_ms();
    if let Err(e) = correction::check_observation_age(&pc, now) {
        return err(409, "hub_observation_stale", e.to_string(), false);
    }
    let (ref_gen, src_gen) = match correction::check_against_hub(&pc, now, now, r.delta_enu_m) {
        Ok(g) => g,
        Err(m) => return err(409, "delta_mismatch", m, false),
    };
    let Some(src_gen) = src_gen.filter(|g| *g >= 0) else {
        return err(
            502,
            "hub_generation",
            "génération de source absente du contrôle de position",
            true,
        );
    };
    let Some(ref_gen) = ref_gen.filter(|g| *g >= 0) else {
        return err(
            502,
            "hub_generation",
            "génération de référence absente ou invalide",
            false,
        );
    };
    let new = match correction::shifted(rw, r.delta_enu_m) {
        Ok(n) => n,
        Err(e) => return err(409, "no_declared_position", e.to_string(), false),
    };
    let comment = r
        .comment
        .as_deref()
        .map(str::trim)
        .filter(|c| !c.is_empty())
        .map(|c| c.chars().take(512).collect::<String>())
        .unwrap_or_else(|| {
            format!(
                "correction du hub appliquée par Station de RTK Community ({})",
                correction::fmt_enu(r.delta_enu_m)
            )
        });
    let mountpoint = pc["mountpoint"].as_str().unwrap_or_default().to_string();
    // Seuls les champs du document 9 (le hub refuse tout champ inconnu).
    let mut body = json!({
        "mountpoint": mountpoint,
        "effective_at_utc": horodate::Horodate::now().to_rfc3339_millis(),
        "reason": "network_suggestion", "comment": comment,
    });
    body["expected_reference_generation"] = ref_gen.into();
    let instance = match pc["hub_instance_id"]
        .as_str()
        .filter(|v| !v.is_empty() && v.len() <= 128)
    {
        Some(v) => v.to_string(),
        None => {
            return err(
                502,
                "hub_identity",
                "identité de l’instance Hub absente",
                false,
            )
        }
    };
    let config_snapshot = match crate::config_file::Snapshot::open(&a.config_path) {
        Ok(v) => v,
        Err(_) => {
            return err(
                409,
                "config_read",
                "configuration illisible ou en cours de modification",
                false,
            )
        }
    };
    let config_bytes = config_snapshot.text.as_bytes();
    let disk_position = std::str::from_utf8(config_bytes)
        .ok()
        .and_then(|s| Config::parse(s).ok())
        .and_then(|c| c.pipelines.into_iter().find(|p| p.id == pid))
        .and_then(|p| p.station)
        .and_then(|s| s.position_ecef());
    if disk_position != rw.position_ecef() {
        return err(
            409,
            "config_changed",
            "position modifiée dans la configuration : rechargez Station avant toute correction",
            false,
        );
    }
    let mut journal = match crate::correction_intent::Journal::open(&a.base, &pid) {
        Ok(v) => v,
        Err(e) => return err(409, "correction_pending", e.to_string(), false),
    };
    let intent = crate::correction_intent::Intent {
        key: uuid::Uuid::new_v4().to_string(),
        pipeline: pid.clone(),
        hub: h.url.trim_end_matches('/').to_string(),
        instance,
        mountpoint: mountpoint.clone(),
        source_generation: src_gen,
        reference_generation: ref_gen,
        created_ms: now,
        config_sha256: crate::correction_intent::digest(config_bytes),
        delta_enu_m: r.delta_enu_m,
        body,
    };
    // Durable intent first. A repeated owner action only looks up an uncertain operation;
    // it never silently creates another declaration or replays a POST.
    let decl = match journal.declare(&client, intent, now).await {
        Ok(v) => v,
        Err(e) => return err(502, "correction_pending", e.to_string(), false),
    };
    if let Err(e) = correction::check_declaration(&decl, &mountpoint, ref_gen) {
        return err(502, "hub_ack_invalid", e.to_string(), false);
    }
    if let Err(e) = journal.acknowledge(decl.clone()) {
        return err(500, "correction_pending", e.to_string(), false);
    }
    if let Err(e) = correction::check_observation_age(&pc, crate::state::now_ms()) {
        return err(409, "hub_observation_stale", e.to_string(), false);
    }
    let backup = match correction::rewrite_snapshot(&config_snapshot, &pid, &new) {
        Ok(b) => b,
        Err(e) => {
            // The file may already have been renamed when a directory sync fails.
            // Keep the durable acknowledged intent and require reconciliation.
            tracing::error!("correction : {e:#}");
            return err(
                500,
                "config_write",
                format!("déclaration faite au hub, écriture locale non confirmée : {e:#}"),
                false,
            );
        }
    };
    // Once the file changed, keep all other local writes blocked even if the final
    // journal sync fails. On restart its nonterminal state still prevents another POST.
    write_permit.commit();
    if let Err(e) = journal.applied() {
        tracing::error!("correction appliquée, journal à réconcilier : {e}");
    }
    correction::journal(&a.base, &pid, r.delta_enu_m, &decl, &backup);
    tracing::warn!(
        "correction du hub appliquée à la chaîne {pid} ({}) : déclaration #{} acceptée, copie {} ; relance dans 2 s",
        correction::fmt_enu(r.delta_enu_m),
        decl["declaration_id"],
        backup.display()
    );
    tokio::spawn(async {
        tokio::time::sleep(std::time::Duration::from_secs(2)).await;
        crate::lifecycle::exit(
            correction::EXIT_RESTART,
            "correction de la position appliquée",
        );
    });
    (
        StatusCode::ACCEPTED,
        Json(json!(correction::Applied {
            applied: true,
            pipeline: pid,
            delta_enu_m: r.delta_enu_m,
            declaration_id: decl["declaration_id"].as_i64(),
            reference_generation: decl["reference_generation"].as_i64(),
            backup: backup
                .file_name()
                .and_then(|n| n.to_str())
                .unwrap_or_default()
                .to_string(),
            restart_in_s: 2,
        })),
    )
        .into_response()
}

/// Demande d'application d'un conseil du hub (document 10, `station_patch`).
#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct AdviceRequest {
    /// Chaîne ; omise : la première.
    #[serde(default)]
    pipeline: Option<String>,
    /// Code du constat (`glonass_bias_missing`…).
    finding: String,
    /// Réglage tel que vu par le propriétaire : il doit être celui que le hub propose maintenant.
    patch: crate::advice::Patch,
}

/// `POST /api/advice/apply` : applique le réglage proposé par un conseil du hub, après le code
/// du propriétaire ; relit le conseil, réécrit `station.toml` (copie), relance (code 76).
async fn apply_advice(State(a): State<App>, Json(r): Json<AdviceRequest>) -> Response {
    use crate::advice;
    if let Some(resp) = a.need_login() {
        return resp;
    }
    let Some(write_permit) = crate::settings::WritePermit::acquire() else {
        return err(
            409,
            "restart_pending",
            "un changement est déjà en cours : rechargez la page",
            true,
        );
    };
    if let Err(e) = r.patch.check() {
        return err(400, "patch_refused", e.to_string(), false);
    }
    let pid = r
        .pipeline
        .clone()
        .or_else(|| a.full.pipelines.first().map(|p| p.id.clone()))
        .unwrap_or_default();
    if !a.full.pipelines.iter().any(|p| p.id == pid) {
        return err(
            404,
            "pipeline_unknown",
            format!("chaîne {pid} inconnue"),
            false,
        );
    }
    let first = a.full.pipelines.first().map(|p| p.id.as_str());
    let Some(h) = a.full.hub.iter().find(|h| {
        h.pipeline.as_deref() == Some(pid.as_str())
            || (h.pipeline.is_none() && first == Some(pid.as_str()))
    }) else {
        return err(
            409,
            "no_hub",
            "cette chaîne n'est pas reliée à un Hub de RTK Community",
            false,
        );
    };
    let client = match crate::hub::Client::new(h, &a.base) {
        Ok(c) => c,
        Err(e) => return err(500, "hub_client", e.to_string(), false),
    };
    // Lecture fraîche : le réglage appliqué est celui que le hub propose maintenant.
    let adv = match client.get("/api/v1/station/stream-advice").await {
        Ok(v) => v,
        Err(e) => {
            return err(
                502,
                "hub_unreachable",
                format!("conseils illisibles : {e}"),
                e.retryable,
            )
        }
    };
    match advice::find_patch(&adv, &r.finding) {
        Some(p) if p == r.patch => {}
        Some(_) => {
            return err(
                409,
                "patch_mismatch",
                "le hub propose maintenant un autre réglage : rechargez la page",
                false,
            )
        }
        None => {
            return err(
                409,
                "advice_gone",
                "le hub ne fait plus ce constat (ou ne propose pas de réglage) : rien n'est changé",
                false,
            )
        }
    }
    let mountpoint = adv["mountpoint"].as_str().unwrap_or_default().to_string();
    let backup = match advice::rewrite_config(
        &a.config_path,
        a.shared.edition,
        &pid,
        &mountpoint,
        &r.patch,
    ) {
        Ok(b) => b,
        Err(e) => return err(409, "config_refused", format!("{e:#}"), false),
    };
    write_permit.commit();
    let what = r.patch.describe(&mountpoint);
    advice::journal(&a.base, &pid, &r.finding, &r.patch, &what, &backup);
    tracing::warn!(
        "conseil du hub appliqué à la chaîne {pid} ({}) : {what} ; copie {} ; relance dans 2 s",
        r.finding,
        backup.display()
    );
    tokio::spawn(async {
        tokio::time::sleep(std::time::Duration::from_secs(2)).await;
        crate::lifecycle::exit(correction::EXIT_RESTART, "conseil du hub appliqué");
    });
    (
        StatusCode::ACCEPTED,
        Json(json!({
            "applied": true, "pipeline": pid, "finding": r.finding, "what": what,
            "backup": backup.file_name().and_then(|n| n.to_str()).unwrap_or_default(),
            "restart_in_s": 2,
        })),
    )
        .into_response()
}

/// `GET /api/hub/exchanges` : les derniers échanges avec le hub (requêtes et réponses, corps
/// compris, jamais le jeton), le plus récent en dernier ; `?n=` (400 au plus).
async fn hub_exchanges(
    axum::extract::Query(q): axum::extract::Query<std::collections::HashMap<String, String>>,
) -> impl IntoResponse {
    let n = q
        .get("n")
        .and_then(|v| v.parse::<usize>().ok())
        .unwrap_or(100)
        .min(400);
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(json!({ "exchanges": crate::hub::exchanges(n) })),
    )
}

/// `GET /api/records` : enregistrements RINEX et RTCM par sortie, jour et fichier.
async fn records_list(State(a): State<App>) -> Response {
    let permit = match crate::records::list_permit() {
        Ok(p) => p,
        Err(_) => {
            return err(
                429,
                "list_busy",
                "une liste d'archives est déjà en cours",
                true,
            )
        }
    };
    match tokio::task::spawn_blocking(move || {
        let _permit = permit;
        crate::records::list(&a.full, &a.base)
    })
    .await
    {
        Ok(list) => ([(header::CACHE_CONTROL, "no-store")], Json(list)).into_response(),
        Err(_) => err(500, "list_failed", "liste des archives indisponible", true),
    }
}

/// `GET /api/records/file?pipeline=&index=&path=AAAAMMJJ/fichier` : téléchargement.
async fn records_file(
    State(a): State<App>,
    axum::extract::Query(q): axum::extract::Query<std::collections::HashMap<String, String>>,
) -> Response {
    let pipeline = q.get("pipeline").cloned().unwrap_or_default();
    let index = q
        .get("index")
        .and_then(|v| v.parse::<usize>().ok())
        .unwrap_or(usize::MAX);
    let rel = q.get("path").cloned().unwrap_or_default();
    if !rel.contains('/') {
        return err(400, "bad_path", "chemin AAAAMMJJ/fichier attendu", false);
    }
    let path = match crate::records::resolve(&a.full, &a.base, &pipeline, index, &rel) {
        Ok(p) => p,
        Err(e) => return err(404, "not_found", format!("{e:#}"), false),
    };
    match crate::records::open_download(&path).await {
        Ok(download) => {
            let size = download.size;
            let name = path
                .file_name()
                .map(|n| n.to_string_lossy().to_string())
                .unwrap_or_default();
            (
                [
                    (header::CONTENT_TYPE, "application/octet-stream".to_string()),
                    (header::CONTENT_LENGTH, size.to_string()),
                    (
                        header::CONTENT_DISPOSITION,
                        format!("attachment; filename=\"{name}\""),
                    ),
                    (header::CACHE_CONTROL, "no-store".to_string()),
                ],
                axum::body::Body::from_stream(tokio_util::io::ReaderStream::with_capacity(
                    download,
                    64 * 1024,
                )),
            )
                .into_response()
        }
        Err(e) if e.is::<tokio::sync::TryAcquireError>() => err(
            429,
            "download_busy",
            "quatre téléchargements déjà en cours : réessayez après leur fin",
            true,
        ),
        Err(e) => err(404, "not_found", e.to_string(), false),
    }
}

/// `GET /api/records/check?pipeline=&index=&path=AAAAMMJJ/fichier` : conformité d'un fichier
/// RINEX d'observations (`…_MO.rnx`, gzip ou non) au format de sa version, et rapport par
/// satellite (`gnss_engine::rinexqc`).
async fn records_check(
    State(a): State<App>,
    axum::extract::Query(q): axum::extract::Query<std::collections::HashMap<String, String>>,
) -> Response {
    let pipeline = q.get("pipeline").cloned().unwrap_or_default();
    let index = q
        .get("index")
        .and_then(|v| v.parse::<usize>().ok())
        .unwrap_or(usize::MAX);
    let rel = q.get("path").cloned().unwrap_or_default();
    if !rel.contains('/') {
        return err(400, "bad_path", "chemin AAAAMMJJ/fichier attendu", false);
    }
    if !rel.contains("_MO.") {
        return err(
            400,
            "not_observation",
            "contrôle prévu pour les fichiers d'observations (…_MO.rnx)",
            false,
        );
    }
    let path = match crate::records::resolve(&a.full, &a.base, &pipeline, index, &rel) {
        Ok(p) => p,
        Err(e) => return err(404, "not_found", format!("{e:#}"), false),
    };
    let permit = match crate::records::check_permit() {
        Ok(permit) => permit,
        Err(_) => {
            return err(
                429,
                "check_busy",
                "un contrôle RINEX est déjà en cours",
                true,
            )
        }
    };
    let r =
        tokio::task::spawn_blocking(move || -> anyhow::Result<gnss_engine::rinexqc::ObsReport> {
            let _permit = permit; // Conservé même si le demandeur HTTP abandonne sa requête.
            let text = crate::records::check_text(&path)?;
            Ok(gnss_engine::rinexqc::check_obs(&text))
        })
        .await;
    match r {
        Ok(Ok(rep)) => ([(header::CACHE_CONTROL, "no-store")], Json(rep)).into_response(),
        Ok(Err(e)) => err(422, "unreadable", format!("{e:#}"), false),
        Err(e) => err(500, "internal", e.to_string(), false),
    }
}

#[derive(serde::Deserialize)]
struct RecordsDelete {
    pipeline: String,
    index: usize,
    path: String,
}

/// `POST /api/records/delete` : supprime un fichier ou un jour (code du propriétaire).
async fn records_delete(State(a): State<App>, Json(r): Json<RecordsDelete>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    let path = match crate::records::resolve(&a.full, &a.base, &r.pipeline, r.index, &r.path) {
        Ok(p) => p,
        Err(e) => return err(404, "not_found", format!("{e:#}"), false),
    };
    match crate::records::delete_async(path).await {
        Ok(n) => {
            tracing::info!(
                "enregistrement supprimé depuis la page : chaîne {}, {} ({n} octets)",
                r.pipeline,
                r.path
            );
            Json(json!({ "deleted": r.path, "bytes": n })).into_response()
        }
        Err(e) if e.is::<tokio::sync::TryAcquireError>() => err(
            429,
            "delete_busy",
            "une suppression d'archives est déjà en cours",
            true,
        ),
        Err(e) => err(409, "delete_failed", format!("{e:#}"), false),
    }
}

/// `GET /api/system` : version, installation (A/B), superviseur, mise à jour par le hub.
#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct StorageAction {
    /// Ancien code d'action, encore envoyé par une page restée ouverte : ignoré.
    #[serde(default, rename = "code")]
    _code: serde::de::IgnoredAny,
    request: crate::storage_control::Command,
}
async fn storage_action(State(a): State<App>, Json(r): Json<StorageAction>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    if a.maint.busy() {
        return err(
            409,
            "maintenance_busy",
            "maintenance récepteur en cours",
            false,
        );
    }
    if r.request.body().is_err() {
        return err(
            400,
            "invalid_storage_request",
            "commande stockage invalide",
            false,
        );
    }
    match crate::storage_control::request(&r.request).await {
        Ok(v) => Json(v).into_response(),
        Err(_) => err(
            409,
            "storage_uncertain",
            "contrôleur indisponible ou résultat incertain ; consulter l’état sans répéter",
            false,
        ),
    }
}

async fn system_info(State(a): State<App>) -> impl IntoResponse {
    let state = crate::receiver_job::state_dir(&a.base);
    let mut v = crate::system::info(
        &state,
        &a.config_path,
        a.shared.edition,
        a.shared.started_ms,
    );
    v["hub_updates"] = json!(a
        .shared
        .hub
        .iter()
        .map(|h| {
            let s = h.handle.recover();
            json!({ "pipeline": h.pipeline, "state": s.state, "update": s.update,
                    "receiver_update": s.receiver_update })
        })
        .collect::<Vec<_>>());
    v["maintenance"] = a.maint.status();
    let storage_paths = crate::diag::storage_paths(&a.full, &a.base);
    v["storage"] = tokio::task::spawn_blocking(move || {
        crate::storage_inventory::collect(
            std::path::Path::new("/sys"),
            std::path::Path::new("/proc/self/mountinfo"),
            std::path::Path::new("/"),
            &storage_paths,
        )
    })
    .await
    .unwrap_or_else(|_| json!({"available":false,"disks":[]}));
    crate::storage_inventory::enrich_smart(&mut v["storage"], true).await;
    ([(header::CACHE_CONTROL, "no-store")], Json(v))
}

/// `GET /api/system/logs?n=500&level=info&q=texte` : journal de la station (codes masqués).
async fn system_logs(
    axum::extract::Query(q): axum::extract::Query<std::collections::HashMap<String, String>>,
) -> impl IntoResponse {
    let n = q
        .get("n")
        .and_then(|v| v.parse::<usize>().ok())
        .unwrap_or(300)
        .min(crate::system::LOG_MAX);
    let level = q.get("level").map(String::as_str).unwrap_or("info");
    let text = q.get("q").map(String::as_str).unwrap_or("");
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(json!({ "lines": crate::system::logs(n, level, text) })),
    )
}

async fn system_logs_txt() -> impl IntoResponse {
    (
        [
            (header::CONTENT_TYPE, "text/plain; charset=utf-8"),
            (header::CACHE_CONTROL, "no-store"),
            (
                header::CONTENT_DISPOSITION,
                "attachment; filename=\"rtkc-station.log\"",
            ),
        ],
        crate::system::logs_text(),
    )
}

/// `GET /api/diagnostics` : récepteurs, réseau, micro-ordinateur (bilan toutes les 30 s).
async fn diag_now() -> impl IntoResponse {
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(crate::diag::report()),
    )
}

type Query = axum::extract::Query<std::collections::HashMap<String, String>>;

/// Paramètres d'un journal : source parmi une liste fixe, nombre, niveau, texte cherché.
fn log_params(
    q: &std::collections::HashMap<String, String>,
) -> (&'static str, usize, &'static str, String, bool) {
    let source = match q.get("source").map(String::as_str) {
        Some("service") => "service",
        Some("kernel") => "kernel",
        _ => "station",
    };
    let n = q
        .get("n")
        .and_then(|v| v.parse::<usize>().ok())
        .unwrap_or(300);
    let level = match q.get("level").map(String::as_str) {
        Some("error") => "error",
        Some("warn") => "warn",
        Some("debug") => "debug",
        _ => "info",
    };
    let text: String = q
        .get("q")
        .map(|s| s.chars().take(100).collect())
        .unwrap_or_default();
    (
        source,
        n,
        level,
        text,
        q.get("all").is_some_and(|v| v == "1"),
    )
}

/// `GET /api/diagnostics/logs?source=station|service|kernel&n=300&level=info&q=texte&all=1`.
async fn diag_logs(axum::extract::Query(q): Query) -> impl IntoResponse {
    let (source, n, level, text, all) = log_params(&q);
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(crate::diag::logs(source, n, level, &text, all).await),
    )
}

async fn diag_logs_txt(axum::extract::Query(q): Query) -> impl IntoResponse {
    let (source, _, level, text, all) = log_params(&q);
    let v = crate::diag::logs(source, 5000, level, &text, all).await;
    let name = format!("attachment; filename=\"rtkc-{source}.log\"");
    (
        [
            (
                header::CONTENT_TYPE,
                "text/plain; charset=utf-8".to_string(),
            ),
            (header::CACHE_CONTROL, "no-store".to_string()),
            (header::CONTENT_DISPOSITION, name),
        ],
        crate::diag::lines_text(&v),
    )
}

/// `GET /api/diagnostics/report.txt` : rapport à envoyer au support (aucun secret).
async fn diag_report(State(a): State<App>) -> impl IntoResponse {
    let state = crate::receiver_job::state_dir(&a.base);
    let info = crate::system::info(
        &state,
        &a.config_path,
        a.shared.edition,
        a.shared.started_ms,
    );
    let name = format!(
        "attachment; filename=\"diagnostic-rtkc-{}.txt\"",
        horodate::Horodate::now().format("%Y%m%d-%H%M")
    );
    (
        [
            (
                header::CONTENT_TYPE,
                "text/plain; charset=utf-8".to_string(),
            ),
            (header::CACHE_CONTROL, "no-store".to_string()),
            (header::CONTENT_DISPOSITION, name),
        ],
        crate::diag::report_text(&a.full, info).await,
    )
}

#[derive(serde::Deserialize)]
struct ActionOnly {
    #[serde(default)]
    action: String,
}

/// `POST /api/system/restart` : relance de la station (code 76) après le code du propriétaire.
async fn system_restart(State(a): State<App>, Json(_): Json<ActionOnly>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    if a.maint.busy() {
        return err(
            409,
            "maintenance_busy",
            "une opération sur le récepteur est en cours",
            true,
        );
    }
    tracing::warn!("redémarrage de la station demandé depuis la page ; relance dans 2 s");
    crate::notify::publish(
        "restart",
        "restart",
        "info",
        "redémarrage de la station demandé depuis la page",
    );
    tokio::spawn(async {
        tokio::time::sleep(std::time::Duration::from_secs(2)).await;
        crate::lifecycle::exit(
            correction::EXIT_RESTART,
            "redémarrage demandé depuis la page",
        );
    });
    (StatusCode::ACCEPTED, Json(json!({ "restart_in_s": 2 }))).into_response()
}

/// `POST /api/system/power` (`action` : `reboot` ou `poweroff`) : demande déposée pour le service
/// système `rtkc-station-power`, après le code du propriétaire.
async fn system_power(State(a): State<App>, Json(r): Json<ActionOnly>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    if a.maint.busy() {
        return err(
            409,
            "maintenance_busy",
            "une opération sur le récepteur est en cours",
            true,
        );
    }
    let state = crate::receiver_job::state_dir(&a.base);
    match crate::system::request_power(&state, &r.action) {
        Ok(()) => {
            let what = if r.action == "reboot" {
                "redémarrage"
            } else {
                "extinction"
            };
            tracing::warn!("{what} de la machine demandé depuis la page");
            crate::notify::publish(
                "power",
                "power",
                "warning",
                format!("{what} de la machine demandé depuis la page"),
            );
            (StatusCode::ACCEPTED, Json(json!({ "requested": r.action }))).into_response()
        }
        Err(e) => err(409, "power_unavailable", format!("{e:#}"), false),
    }
}

/// `GET /api/system/os` : mise à jour du système d'exploitation — service système présent,
/// avancement (barre de la page), mises à jour en attente (simulation apt, gardée 10 min).
async fn os_status(State(a): State<App>) -> Response {
    let state = crate::receiver_job::state_dir(&a.base);
    let dir = crate::osupdate::status_dir(&state);
    let p = crate::osupdate::progress(&dir, horodate::Horodate::now().timestamp());
    let pending = if p.phase == "running" {
        None
    } else {
        Some(crate::osupdate::pending(p.finished_unix).await)
    };
    Json(json!({
        "available": crate::osupdate::helper_installed(),
        "progress": p,
        "pending": pending,
    }))
    .into_response()
}

/// `POST /api/system/os` `{code, action: "refresh" | "upgrade"}` : demande au service système.
async fn os_request(State(a): State<App>, Json(r): Json<ActionOnly>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    if a.maint.busy() {
        return err(
            409,
            "maintenance_busy",
            "une opération sur le récepteur est en cours",
            true,
        );
    }
    let state = crate::receiver_job::state_dir(&a.base);
    match crate::osupdate::request(&state, &r.action) {
        Ok(()) => {
            let what = if r.action == "upgrade" {
                "mise à jour du système d'exploitation"
            } else {
                "actualisation de la liste des paquets"
            };
            tracing::warn!("{what} demandée depuis la page");
            crate::notify::publish(
                "os",
                "os",
                "info",
                format!("{what} demandée depuis la page"),
            );
            (StatusCode::ACCEPTED, Json(json!({ "requested": r.action }))).into_response()
        }
        Err(e) => err(409, "os_unavailable", format!("{e:#}"), false),
    }
}

#[derive(serde::Deserialize)]
struct MaintOpen {
    pipeline: String,
    #[serde(default)]
    input: Option<usize>,
}

#[derive(serde::Deserialize)]
struct MaintToken {
    token: String,
}

async fn maint_status(State(a): State<App>) -> impl IntoResponse {
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(a.maint.status()),
    )
}

/// `POST /api/maintenance/open` : code du propriétaire ; l'entrée de la chaîne est mise en pause
/// (port libéré), un jeton est remis pour les opérations sur le récepteur (`X-Setup-Code`).
async fn maint_open(State(a): State<App>, Json(r): Json<MaintOpen>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    let active = a
        .shared
        .pipelines
        .iter()
        .find(|p| p.recover().id == r.pipeline)
        .and_then(|p| p.recover().active_input);
    match a.maint.open(&a.full, active, &r.pipeline, r.input) {
        Ok(v) => {
            // Le temps que la tâche abandonnée referme le port.
            tokio::time::sleep(std::time::Duration::from_millis(500)).await;
            ([(header::CACHE_CONTROL, "no-store")], Json(v)).into_response()
        }
        Err(e) => err(409, "maintenance_refused", format!("{e:#}"), false),
    }
}

async fn maint_extend(State(a): State<App>, Json(r): Json<MaintToken>) -> Response {
    if !a.maint.token_ok(&r.token) {
        return err(
            403,
            "maintenance_token",
            "maintenance fermée ou jeton périmé",
            false,
        );
    }
    Json(json!({ "expires_in_s": a.maint.extend() })).into_response()
}

async fn maint_close(State(a): State<App>, Json(r): Json<MaintToken>) -> Response {
    if !a.maint.token_ok(&r.token) {
        return err(
            403,
            "maintenance_token",
            "maintenance fermée ou jeton périmé",
            false,
        );
    }
    match a.maint.close("terminée depuis la page") {
        Ok(()) => Json(json!({ "closed": true })).into_response(),
        Err(e) => err(409, "maintenance_busy", format!("{e:#}"), true),
    }
}

/// Taille maximale d'un fichier de firmware envoyé depuis la page.
const FIRMWARE_MAX_BYTES: usize = 96 * 1024 * 1024;

/// Corps d'un envoi (firmware, mise à jour), lu **après** la garde : un inconnu du réseau ne fait
/// pas tenir à la station des dizaines de mégaoctets en mémoire avant d'être refusé.
async fn guarded_body(
    body: axum::body::Body,
    max: usize,
) -> Result<axum::body::Bytes, Box<Response>> {
    axum::body::to_bytes(body, max).await.map_err(|_| {
        Box::new(err(
            413,
            "body_refused",
            "envoi interrompu ou fichier trop volumineux",
            false,
        ))
    })
}

/// `POST /api/maintenance/firmware?name=<fichier>&version=<attendue>&confirm=true` (corps : le
/// fichier, `X-Setup-Code` : le jeton) : mise à jour du firmware du récepteur en maintenance, en
/// tâche de fond ; suivi par `GET /api/maintenance`. Comme pour l'envoi d'un profil, le jeton ne
/// suffit pas : sans `confirm=true` (case cochée par le propriétaire), rien n'est envoyé.
async fn maint_firmware(
    State(a): State<App>,
    headers: axum::http::HeaderMap,
    axum::extract::Query(q): axum::extract::Query<std::collections::HashMap<String, String>>,
    body: axum::body::Body,
) -> Response {
    let token = headers
        .get("x-setup-code")
        .and_then(|v| v.to_str().ok())
        .unwrap_or("");
    if !a.maint.token_ok(token) {
        return err(
            403,
            "maintenance_token",
            "maintenance fermée ou jeton périmé",
            false,
        );
    }
    if q.get("confirm").map(String::as_str) != Some("true") {
        return err(
            400,
            "not_confirmed",
            "confirmation du propriétaire attendue : rien n'a été envoyé",
            false,
        );
    }
    let body = match guarded_body(body, FIRMWARE_MAX_BYTES).await {
        Ok(b) => b,
        Err(r) => return *r,
    };
    let name = q.get("name").cloned().unwrap_or_default();
    let version = q.get("version").cloned().filter(|v| !v.trim().is_empty());
    match a.maint.flash(&name, body.to_vec(), version) {
        Ok(v) => (StatusCode::ACCEPTED, Json(v)).into_response(),
        Err(e) => err(422, "firmware_refused", format!("{e:#}"), false),
    }
}

/// `GET /api/update` : version en service, versions gérées (A/B), bascule en attente.
async fn update_state(State(a): State<App>) -> Response {
    let dir = crate::manualupd::base_dir(&a.base);
    static ADMISSION: tokio::sync::Semaphore = tokio::sync::Semaphore::const_new(1);
    let Ok(permit) = ADMISSION.try_acquire() else {
        return err(503, "update_state_busy", "lecture déjà en cours", true);
    };
    let edition = a.shared.edition;
    match tokio::task::spawn_blocking(move || {
        let _permit = permit;
        crate::manualupd::state(&dir, edition)
    })
    .await
    {
        Ok(value) => ([(header::CACHE_CONTROL, "no-store")], Json(value)).into_response(),
        Err(_) => err(500, "update_state_failed", "lecture impossible", false),
    }
}

/// `POST /api/update/upload?sha256=…` (en-tête `x-action-code`) : binaire ou archive `.tar.gz`
/// de la publication ; vérifié (SHA-256, architecture, édition, `--version`), installé en A/B,
/// puis la station s'arrête (code 75) et le lanceur démarre la nouvelle version.
async fn update_upload(
    State(a): State<App>,
    headers: axum::http::HeaderMap,
    axum::extract::Query(q): axum::extract::Query<std::collections::HashMap<String, String>>,
    body: axum::body::Body,
) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    if a.maint.busy() {
        return err(
            409,
            "maintenance_busy",
            "une opération sur le récepteur est en cours",
            true,
        );
    }
    let Some(write_permit) = crate::settings::WritePermit::acquire() else {
        return err(
            409,
            "restart_pending",
            "un changement est déjà en cours : rechargez la page",
            true,
        );
    };
    let dir = crate::manualupd::base_dir(&a.base);
    let sha = q.get("sha256").map(String::as_str);
    let release = headers
        .get("x-update-manifest")
        .and_then(|h| h.to_str().ok())
        .filter(|h| h.len() <= 8192)
        .and_then(|h| {
            use base64::Engine;
            base64::engine::general_purpose::STANDARD.decode(h).ok()
        })
        .and_then(|b| serde_json::from_slice::<serde_json::Value>(&b).ok());
    let Some(release) = release else {
        return err(
            422,
            "update_refused",
            "manifeste signé absent ou invalide",
            false,
        );
    };
    // Code, maintenance et manifeste vérifiés : le fichier n'est lu qu'à partir d'ici.
    let body = match guarded_body(body, crate::manualupd::MAX_BYTES + 1024).await {
        Ok(b) => b,
        Err(r) => return *r,
    };
    let key = a.config["station"]["update_signing_key"].as_str();
    match crate::manualupd::install(&dir, a.shared.edition, &body, sha, key, &release).await {
        Ok(v) => {
            write_permit.commit();
            tracing::warn!("mise à jour envoyée depuis la page : {v} ; relance dans 2 s");
            crate::notify::publish(
                "update",
                "update",
                "info",
                format!(
                    "mise à jour {} envoyée depuis la page ; redémarrage",
                    v["version"].as_str().unwrap_or("?")
                ),
            );
            tokio::spawn(async {
                tokio::time::sleep(std::time::Duration::from_secs(2)).await;
                crate::lifecycle::exit(
                    crate::update::EXIT_RESTART,
                    "mise à jour installée depuis la page",
                );
            });
            (
                StatusCode::ACCEPTED,
                Json(json!({ "installed": v, "restart_in_s": 2 })),
            )
                .into_response()
        }
        Err(e) => err(422, "update_refused", format!("{e:#}"), false),
    }
}

#[derive(serde::Deserialize)]
struct WebUiOpen {
    #[serde(default)]
    target: Option<String>,
    #[serde(default)]
    minutes: Option<u64>,
}

/// `GET /api/receiver/webui` : relais vers l'interface web du récepteur (ouvert ou non).
async fn webui_status() -> impl IntoResponse {
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(crate::webrelay::status()),
    )
}

/// `POST /api/receiver/webui/open` : ouvre le relais (port 8091) pour l'adresse qui le demande.
async fn webui_open(
    State(a): State<App>,
    axum::extract::ConnectInfo(peer): axum::extract::ConnectInfo<std::net::SocketAddr>,
    Json(r): Json<WebUiOpen>,
) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    let target = r
        .target
        .filter(|t| !t.trim().is_empty())
        .unwrap_or_else(|| crate::webrelay::MOSAIC_USB.to_string());
    match crate::webrelay::open(&target, peer.ip(), r.minutes.unwrap_or(30)).await {
        Ok(v) => (StatusCode::ACCEPTED, Json(v)).into_response(),
        Err(e) => err(422, "webui_refused", format!("{e:#}"), false),
    }
}

/// `POST /api/receiver/webui/close` : referme le relais.
async fn webui_close(State(a): State<App>, Json(_): Json<ActionOnly>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    crate::webrelay::close();
    (StatusCode::OK, Json(crate::webrelay::status())).into_response()
}

/// `GET /api/monitor` : machine, flux, alertes en cours et derniers changements d'alerte.
async fn monitor_now() -> impl IntoResponse {
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(crate::monitor::current()),
    )
}

/// `GET /api/monitor/history?minutes=60&points=360` : historique en colonnes (24 h au plus).
async fn monitor_history(
    axum::extract::Query(q): axum::extract::Query<std::collections::HashMap<String, String>>,
) -> impl IntoResponse {
    let minutes = q
        .get("minutes")
        .and_then(|v| v.parse::<u64>().ok())
        .unwrap_or(60)
        .clamp(1, 24 * 60);
    let points = q
        .get("points")
        .and_then(|v| v.parse::<usize>().ok())
        .unwrap_or(360)
        .clamp(10, 2000);
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(crate::monitor::history(minutes, points)),
    )
}

/// `GET /api/settings` : réglages tels que la page les montre (aucun secret, ni valeur ni chemin),
/// ports série détectés, journal des derniers changements.
/// `GET /api/devices` : périphériques série USB branchés (port USB physique, chaîne qui les lit)
/// et ports de la configuration absents. Lecture seule.
async fn devices(State(a): State<App>) -> impl IntoResponse {
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(crate::devices::list(&a.full)),
    )
}

async fn settings(State(a): State<App>) -> impl IntoResponse {
    let mut v = crate::settings::view(&a.full, a.shared.edition, &a.base);
    // Adresses de hub à proposer à l'appairage (hubs reliés, dernière essayée) : aucun secret.
    v["pairing_hint"] = crate::pairing::hint(&a.base, &a.full);
    // Mode base SSR déjà vu « En service » : un prérequis qui tombe ensuite s'affiche
    // « Interrompu » (gardé par la station, pas par le navigateur).
    v["ssr_state"] = std::fs::read(a.base.join(SSR_STATE))
        .ok()
        .and_then(|b| serde_json::from_slice::<Value>(&b).ok())
        .unwrap_or(Value::Null);
    ([(header::CACHE_CONTROL, "no-store")], Json(v))
}

const SSR_STATE: &str = "ssr-etat.json";

#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct SsrState {
    in_service: bool,
    /// État affiché (`good`, `info`, `warn`, `crit`) et sa raison : inscrits au journal des
    /// changements d'état s'ils changent, avec la cause probable et quoi faire.
    #[serde(default)]
    level: Option<String>,
    #[serde(default)]
    title: Option<String>,
    #[serde(default)]
    reason: Option<String>,
    #[serde(default)]
    cause: Option<String>,
    #[serde(default)]
    todo: Option<String>,
}

/// `POST /api/settings/ssr-state` `{in_service}` (connecté) : la page note que le mode base SSR a
/// été vérifié en service (ou n'est plus voulu) ; sert à dire « Interrompu » plutôt que « Prêt à
/// activer » si un prérequis tombe ensuite. Rien d'autre n'est changé.
async fn ssr_state(State(a): State<App>, Json(r): Json<SsrState>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    if let Some(level) = r
        .level
        .as_deref()
        .filter(|l| ["good", "info", "warn", "crit"].contains(l))
    {
        let t = |x: &Option<String>| {
            x.as_deref()
                .unwrap_or("")
                .chars()
                .take(300)
                .collect::<String>()
        };
        crate::etats::record(
            &a.base,
            "ssr",
            level,
            &t(&r.title),
            &t(&r.reason),
            &t(&r.cause),
            &t(&r.todo),
            Some("#reglages/avance"),
        );
    }
    let was = std::fs::read(a.base.join(SSR_STATE))
        .ok()
        .and_then(|b| serde_json::from_slice::<Value>(&b).ok())
        .and_then(|v| v["in_service"].as_bool())
        .unwrap_or(false);
    let v = json!({"in_service": r.in_service || was, "at_utc": horodate::Horodate::now().to_rfc3339()});
    match std::fs::write(a.base.join(SSR_STATE), v.to_string()) {
        Ok(()) => Json(v).into_response(),
        Err(e) => err(500, "write_failed", format!("état non gardé : {e}"), true),
    }
}

/// `GET /api/journal/etats` : changements d'état (liaison au hub, mode SSR), les plus récents en
/// dernier, avec cause probable et quoi faire. Rien de secret.
async fn journal_etats(State(a): State<App>) -> impl IntoResponse {
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(json!({ "entries": crate::etats::read(&a.base, 200) })),
    )
}

/// `GET /api/settings/copy-diff?name=station.toml.avant-…` : ce que « Remettre » changerait.
async fn copy_diff(
    State(a): State<App>,
    axum::extract::Query(q): axum::extract::Query<std::collections::HashMap<String, String>>,
) -> Response {
    let name = q.get("name").cloned().unwrap_or_default();
    match crate::settings::copy_diff(&a.config_path, &name) {
        Ok(d) => (
            [(header::CACHE_CONTROL, "no-store")],
            Json(json!({ "name": name, "lines": d.iter().map(|(k, l)| json!({"k": k.to_string(), "l": l})).collect::<Vec<_>>() })),
        )
            .into_response(),
        Err(e) => err(422, "copy_unreadable", format!("{e:#}"), false),
    }
}

/// `GET /api/settings/ssr-check?pipeline=b` : base SSR, ce que Ginan attend de la sortie hub de
/// la chaîne (flux complet, antenne réelle en 1033). Lecture seule : la liste dit quoi corriger.
async fn ssr_check(
    State(a): State<App>,
    axum::extract::Query(q): axum::extract::Query<std::collections::HashMap<String, String>>,
) -> impl IntoResponse {
    let pipeline = q.get("pipeline").cloned().unwrap_or_default();
    let findings = crate::settings::ssr_hub_checks(&a.full, &pipeline);
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(serde_json::json!({
            "pipeline": pipeline,
            "ok": findings.is_empty(),
            "findings": findings,
        })),
    )
}

#[derive(serde::Deserialize)]
struct SettingsRequest {
    change: crate::settings::Change,
}

/// `POST /api/settings/apply` : applique un changement de réglage (caster, récepteur, nom) après
/// le code du propriétaire ; `station.toml` réécrit en gardant les commentaires (copie faite),
/// secret en 0600, puis relance (code 76). Un seul changement par relance.
async fn apply_settings(
    State(a): State<App>,
    axum::extract::ConnectInfo(peer): axum::extract::ConnectInfo<std::net::SocketAddr>,
    headers: axum::http::HeaderMap,
    Json(r): Json<SettingsRequest>,
) -> Response {
    use crate::settings;
    if let Some(resp) = a.need_login() {
        return resp;
    }
    // Nouveau mot de passe : pris tout de suite, sans redémarrage ; tous les appareils sont
    // déconnectés, celui-ci reçoit une nouvelle session (il vient de donner le nouveau).
    // Mode base SSR : pas sur une machine sous le seuil (2 Go) ; ce qui tourne n'est pas touché.
    if let settings::Change::Model { model, .. } = &r.change {
        if model == "ssr" && !crate::capacity::evaluate(&crate::capacity::machine()).ssr_allowed {
            return err(
                422,
                "machine_too_small",
                format!(
                    "machine trop juste pour le mode base SSR : {} Mo de mémoire au moins (Orange Pi Zero 3 ou Raspberry Pi 4 conseillé)",
                    crate::capacity::MULTI_MIN_MB
                ),
                false,
            );
        }
    }
    if let settings::Change::UiPasswordSet { password, current } = &r.change {
        // Ancien mot de passe exigé : une session laissée ouverte ne suffit pas à le changer.
        let ip = peer.ip().to_string();
        if per_address()
            .locked(&format!("ip:{ip}"), std::time::Instant::now())
            .is_some()
        {
            return err(
                429,
                "login_locked",
                "trop d'essais : réessayez plus tard",
                true,
            );
        }
        if a.login.check(current) != crate::uiauth::Verdict::Ok {
            login_failed(&a, &ip);
            return err(
                403,
                "current_password_refused",
                "mot de passe actuel incorrect",
                false,
            );
        }
        oubli().cancel();
        return match a.login.change(password) {
            Ok(line) => {
                let n = a
                    .sessions
                    .rekey(crate::actionsession::fingerprint(Some(&line)));
                tracing::warn!("connexion : mot de passe changé, {n} appareil(s) déconnecté(s)");
                open_session(&a, &headers, &peer.ip().to_string())
            }
            Err(e) => err(422, "settings_refused", format!("{e:#}"), false),
        };
    }
    let Some(write_permit) = settings::WritePermit::acquire() else {
        return err(
            409,
            "restart_pending",
            "un changement vient d'être enregistré : la station redémarre, rechargez la page",
            true,
        );
    };
    let w = match settings::rewrite(&a.config_path, a.shared.edition, &r.change) {
        Ok(w) => w,
        Err(e) => {
            return err(422, "settings_refused", format!("{e:#}"), false);
        }
    };
    write_permit.commit();
    settings::journal(&a.base, &w.what, &w.backup);
    tracing::warn!(
        "réglage appliqué : {} ; copie {} ; relance dans 2 s",
        w.what,
        w.backup.display()
    );
    crate::notify::publish(
        "settings",
        "settings",
        "info",
        format!("réglage appliqué depuis la page : {} ; redémarrage", w.what),
    );
    tokio::spawn(async {
        tokio::time::sleep(std::time::Duration::from_secs(2)).await;
        crate::lifecycle::exit(correction::EXIT_RESTART, "changement de réglage");
    });
    (
        StatusCode::ACCEPTED,
        Json(json!({
            "applied": true, "what": w.what,
            "backup": w.backup.file_name().and_then(|n| n.to_str()).unwrap_or_default(),
            "restart_in_s": 2,
        })),
    )
        .into_response()
}

#[derive(serde::Deserialize)]
struct FluxQuery {
    #[serde(default = "flux_minutes")]
    minutes: u64,
    #[serde(default = "flux_points")]
    points: usize,
}
fn flux_minutes() -> u64 {
    60
}
fn flux_points() -> usize {
    360
}

/// `GET /api/pilier` : contrôle de position de l'antenne, chaîne par chaîne.
async fn pilier_status() -> impl IntoResponse {
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(crate::pilier::status()),
    )
}

/// `GET /api/flux/report?hours=24` : rapport de qualité (disponibilité, coupures, latence,
/// satellites, C/N0, débits), chaîne par chaîne.
async fn flux_report(
    axum::extract::Query(q): axum::extract::Query<std::collections::HashMap<String, String>>,
) -> Response {
    let hours = q
        .get("hours")
        .and_then(|v| v.parse::<u64>().ok())
        .unwrap_or(24);
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(crate::fluxhist::report(hours)),
    )
        .into_response()
}

/// `GET /api/flux/history?minutes=60&points=360` : messages par type, constellations, C/N0 par
/// bande, latence, débit, chaîne par chaîne.
async fn flux_history(axum::extract::Query(q): axum::extract::Query<FluxQuery>) -> Response {
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(crate::fluxhist::history(q.minutes, q.points.min(2000))),
    )
        .into_response()
}

/// `GET /api/agents` : agents internes, diagnostics, constats, contexte du réseau.
async fn agents_report() -> Response {
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json(crate::agents::report_json()),
    )
        .into_response()
}

/// `POST /api/notify/test` (code) : un envoi d'essai sur tous les canaux réglés ; le résultat se
/// lit ensuite dans `GET /api/settings` (`notify.last_sent`, `notify.last_error`).
async fn notify_test(State(a): State<App>, Json(_): Json<ActionOnly>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    if a.full.notify.is_none() {
        return err(
            409,
            "notify_unset",
            "aucune alerte envoyée n'est réglée (Réglages, « Alertes envoyées »)",
            false,
        );
    }
    crate::notify::publish(
        "test",
        "test",
        "info",
        "essai demandé depuis la page : les alertes arrivent bien ici",
    );
    (StatusCode::ACCEPTED, Json(json!({ "queued": true }))).into_response()
}

async fn ui(State(a): State<App>) -> impl IntoResponse {
    let page = match a.shared.edition {
        Edition::Station => UI_STATION,
        Edition::Master => UI_MASTER.as_str(),
    };
    (
        [
            (header::CACHE_CONTROL, "no-store"),
            (header::X_CONTENT_TYPE_OPTIONS, "nosniff"),
        ],
        Html(page),
    )
}

async fn health(State(a): State<App>) -> Response {
    let s = a.shared.snapshot();
    let ok = s["health"] != "error";
    let code = if ok {
        StatusCode::OK
    } else {
        StatusCode::SERVICE_UNAVAILABLE
    };
    (
        code,
        Json(serde_json::json!({"ok": ok, "health": s["health"], "reason": s["health_reason"]})),
    )
        .into_response()
}

async fn status(State(a): State<App>) -> impl IntoResponse {
    let mut s = a.shared.snapshot();
    if let Some(o) = s.as_object_mut() {
        let t = a.config["station"]["tagline"]
            .as_str()
            .map(str::trim)
            .filter(|t| !t.is_empty())
            .unwrap_or(crate::config::DEFAULT_TAGLINE);
        o.insert("tagline".into(), t.into());
        // Connexion : mot de passe choisi, ce navigateur connecté.
        o.insert("login_configured".into(), a.login.configured().into());
        o.insert("logged_in".into(), crate::actionsession::active().into());
    }
    // La machine suffit-elle ? (module `capacity`, point 13)
    let cap = crate::capacity::cached(&s);
    if let Some(o) = s.as_object_mut() {
        o.insert("capacity".into(), cap);
    }
    ([(header::CACHE_CONTROL, "no-store")], Json(s))
}

/// `GET /api/position` : position déclarée et ce qu'en dit le hub (module `position`) ; les
/// coordonnées précises seulement pour un utilisateur connecté.
async fn position_view(State(a): State<App>) -> impl IntoResponse {
    let v = crate::position::view(
        &a.full,
        &a.shared.snapshot(),
        crate::actionsession::active(),
    );
    ([(header::CACHE_CONTROL, "no-store")], Json(v))
}

#[derive(serde::Deserialize)]
pub struct ReportText {
    text: String,
}

/// `POST /api/position/parse` `{text}` : lit un rapport de calcul collé (IGN, OPUS, RTKLIB, ou
/// repli générique) et rend ce qui a été compris ; rien n'est écrit (module `position_report`).
pub async fn position_parse(Json(r): Json<ReportText>) -> Response {
    match crate::position_report::parse(&r.text) {
        Ok(p) => ([(header::CACHE_CONTROL, "no-store")], Json(p)).into_response(),
        Err(e) => err(422, "report_unreadable", format!("{e:#}"), false),
    }
}

async fn config(State(a): State<App>) -> impl IntoResponse {
    (
        [(header::CACHE_CONTROL, "no-store")],
        Json((*a.config).clone()),
    )
}

async fn not_found() -> Response {
    (
        StatusCode::NOT_FOUND,
        Json(serde_json::json!({
            "error": "route inconnue", "code": "not_found",
            "retryable": false, "retry_after_s": null, "request_id": null
        })),
    )
        .into_response()
}

/// Configuration servie par l'API : sans chemin ni nom de secret, sans coordonnée.
pub fn redacted(cfg: &Config) -> serde_json::Value {
    let mut c = cfg.clone();
    for p in &mut c.pipelines {
        if let Some(s) = p.station.as_mut() {
            if s.ecef.is_some() || s.llh.is_some() {
                s.ecef = None;
                s.llh = None;
            }
        }
        for o in &mut p.outputs {
            if let Output::Ntrip { secret, .. } = o {
                secret.password_file = secret.password_file.as_ref().map(|_| "(fichier)".into());
                secret.password_env = secret.password_env.as_ref().map(|_| "(variable)".into());
            }
        }
        for i in &mut p.inputs {
            if let crate::config::Input::Ntrip { secret, .. } = i {
                secret.password_file = secret.password_file.as_ref().map(|_| "(fichier)".into());
                secret.password_env = secret.password_env.as_ref().map(|_| "(variable)".into());
            }
        }
    }
    let mut v = serde_json::to_value(&c).unwrap_or_default();
    // Indique qu'une position est déclarée sans la donner.
    if let Some(ps) = v.get_mut("pipeline").and_then(|p| p.as_array_mut()) {
        for (i, p) in ps.iter_mut().enumerate() {
            let declared = cfg.pipelines[i]
                .station
                .as_ref()
                .is_some_and(|s| s.position_ecef().is_some());
            if let Some(s) = p.get_mut("station").and_then(|s| s.as_object_mut()) {
                s.insert("position_declared".into(), declared.into());
            }
        }
    }
    v
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Exécute un appel direct de gestionnaire comme un utilisateur connecté.
    async fn logged<F: std::future::Future>(f: F) -> F::Output {
        crate::actionsession::REQUEST
            .scope(
                crate::actionsession::Request {
                    session: Some("essai".into()),
                },
                f,
            )
            .await
    }

    /// Station d'essai servie sur une vraie prise locale (le pair 127.0.0.1 compte comme réseau
    /// local). `api` : lignes de la table `[api]` (anciens réglages compris).
    async fn serve_station(dir: &std::path::Path, api: &str) -> std::net::SocketAddr {
        let config_path = dir.join("station.toml");
        let cfg = Config::parse(&format!(
            r#"
[api]
{api}

[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:1"
"#
        ))
        .unwrap();
        let shared = Arc::new(Shared {
            edition: Edition::Station,
            name: "test".into(),
            started_ms: 0,
            pipelines: vec![],
            hub: vec![],
            corrections: vec![],
            advice_applied: vec![],
        });
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let addr = listener.local_addr().unwrap();
        let app = router(shared, cfg, config_path);
        tokio::spawn(async move {
            let _ = axum::serve(
                listener,
                app.into_make_service_with_connect_info::<std::net::SocketAddr>(),
            )
            .await;
        });
        addr
    }

    /// Requête HTTP minimale : état, en-têtes, corps.
    async fn call(
        addr: std::net::SocketAddr,
        method: &str,
        path: &str,
        headers: &[(&str, &str)],
        body: &str,
    ) -> (u16, String, String) {
        use tokio::io::{AsyncReadExt, AsyncWriteExt};
        let mut s = tokio::net::TcpStream::connect(addr).await.unwrap();
        let mut req = format!(
            "{method} {path} HTTP/1.1\r\nhost: station\r\nconnection: close\r\ncontent-type: application/json\r\ncontent-length: {}\r\n",
            body.len()
        );
        for (k, v) in headers {
            req.push_str(&format!("{k}: {v}\r\n"));
        }
        req.push_str("\r\n");
        req.push_str(body);
        s.write_all(req.as_bytes()).await.unwrap();
        let mut out = Vec::new();
        s.read_to_end(&mut out).await.unwrap();
        let text = String::from_utf8_lossy(&out).to_string();
        let (head, body) = text.split_once("\r\n\r\n").unwrap_or((&text, ""));
        let status = head
            .split_whitespace()
            .nth(1)
            .and_then(|c| c.parse().ok())
            .unwrap_or(0);
        (status, head.to_string(), body.to_string())
    }

    /// Jeton remis par `Set-Cookie`, sous la forme à renvoyer dans `Cookie`.
    fn cookie_of(head: &str) -> Option<String> {
        head.lines()
            .find(|l| {
                l.to_ascii_lowercase().starts_with("set-cookie:") && l.contains("rtkc_session=")
            })
            .and_then(|l| l.split_once(':'))
            .and_then(|(_, v)| v.split(';').next())
            .map(|v| v.trim().to_string())
    }

    /// Opération gardée sans effet ici : 401 sans connexion, 409 « aucune alerte réglée » connecté.
    async fn probe(
        addr: std::net::SocketAddr,
        cookie: Option<&str>,
        extra: &[(&str, &str)],
    ) -> u16 {
        let mut h: Vec<(&str, &str)> = extra.to_vec();
        if let Some(c) = cookie {
            h.push(("cookie", c));
        }
        call(addr, "POST", "/api/notify/test", &h, "{}").await.0
    }

    /// Requête brute depuis l'adresse locale `from` (127.0.0.x), avec l'en-tête Host donné :
    /// chaque essai de sécurité a sa propre adresse, les compteurs ne se mélangent pas.
    async fn call_from(
        from: &str,
        addr: std::net::SocketAddr,
        method: &str,
        path: &str,
        host: &str,
        headers: &[(&str, &str)],
        body: &str,
    ) -> (u16, String, String) {
        use tokio::io::{AsyncReadExt, AsyncWriteExt};
        let sock = tokio::net::TcpSocket::new_v4().unwrap();
        sock.bind(format!("{from}:0").parse().unwrap()).unwrap();
        let mut s = sock.connect(addr).await.unwrap();
        let mut req = format!(
            "{method} {path} HTTP/1.1\r\nhost: {host}\r\nconnection: close\r\ncontent-type: application/json\r\ncontent-length: {}\r\n",
            body.len()
        );
        for (k, v) in headers {
            req.push_str(&format!("{k}: {v}\r\n"));
        }
        req.push_str("\r\n");
        req.push_str(body);
        s.write_all(req.as_bytes()).await.unwrap();
        let mut out = Vec::new();
        s.read_to_end(&mut out).await.unwrap();
        let text = String::from_utf8_lossy(&out).to_string();
        let (head, body) = text.split_once("\r\n\r\n").unwrap_or((&text, ""));
        let status = head
            .split_whitespace()
            .nth(1)
            .and_then(|c| c.parse().ok())
            .unwrap_or(0);
        (status, head.to_string(), body.to_string())
    }

    /// Sécurité par défaut de la station : Host attendu, Origin de la station pour écrire,
    /// verrouillage progressif par adresse (note dans Diagnostics), mot de passe oublié par lien
    /// à usage unique (sessions révoquées), même réponse sans courriel réglé.
    #[tokio::test]
    async fn garde_host_origine_verrou_et_lien_oublie() {
        let dir = tempfile::tempdir().unwrap();
        let addr = serve_station(dir.path(), "").await;
        let ip = "127.0.0.7";
        let (st, head, _) = call_from(
            ip,
            addr,
            "POST",
            "/api/login/setup",
            "station",
            &[],
            r#"{"password":"mot de passe long"}"#,
        )
        .await;
        assert_eq!(st, 200);
        let cookie = cookie_of(&head).unwrap();
        // Réassociation DNS : un nom étranger est refusé, même en lecture.
        let (st, _, b) =
            call_from(ip, addr, "GET", "/api/status", "attaquant.example", &[], "").await;
        assert_eq!(st, 403, "{b}");
        assert!(b.contains("host_refused"));
        let (st, _, _) =
            call_from(ip, addr, "GET", "/api/status", "192.0.2.54:8080", &[], "").await;
        assert_eq!(st, 200);
        // Page d'un autre site : aucune écriture, même avec le bon mot de passe ou un cookie.
        for (h, body) in [
            (
                ("origin", "https://site.example"),
                r#"{"password":"mot de passe long"}"#,
            ),
            (
                ("sec-fetch-site", "cross-site"),
                r#"{"password":"mot de passe long"}"#,
            ),
        ] {
            let (st, _, b) = call_from(
                ip,
                addr,
                "POST",
                "/api/login",
                "station",
                &[h, ("cookie", &cookie)],
                body,
            )
            .await;
            assert_eq!(st, 403, "{b}");
            assert!(b.contains("origin_refused"), "{b}");
        }
        let (st, _, _) = call_from(
            ip,
            addr,
            "POST",
            "/api/login",
            "station",
            &[("origin", "http://station")],
            r#"{"password":"mot de passe long"}"#,
        )
        .await;
        assert_eq!(st, 200, "même origine");

        // Verrou par adresse : cinq échecs permis, le sixième ouvre l'attente, et alors même le
        // bon mot de passe attend ; une autre adresse n'est pas touchée.
        let bad = "127.0.0.8";
        for _ in 0..6 {
            let (st, _, _) = call_from(
                bad,
                addr,
                "POST",
                "/api/login",
                "station",
                &[],
                r#"{"password":"faux faux"}"#,
            )
            .await;
            assert_eq!(st, 403);
        }
        let (st, _, b) = call_from(
            bad,
            addr,
            "POST",
            "/api/login",
            "station",
            &[],
            r#"{"password":"mot de passe long"}"#,
        )
        .await;
        assert_eq!(st, 429, "{b}");
        let (st, _, _) = call_from(
            "127.0.0.9",
            addr,
            "POST",
            "/api/login",
            "station",
            &[],
            r#"{"password":"mot de passe long"}"#,
        )
        .await;
        assert_eq!(st, 200);
        let journal = std::fs::read_to_string(dir.path().join("journal-etats.jsonl")).unwrap();
        assert!(
            journal.contains("securite") && journal.contains("127.0.0.8"),
            "{journal}"
        );

        // Mot de passe oublié, sans courriel réglé : même réponse, aucun lien.
        let (st, _, b) =
            call_from("127.0.0.10", addr, "GET", "/api/login", "station", &[], "").await;
        assert_eq!(st, 200);
        assert!(b.contains(r#""forgot_email":false"#), "{b}");
        let (st, _, b) = call_from(
            "127.0.0.10",
            addr,
            "POST",
            "/api/login/forgot",
            "station",
            &[],
            "{}",
        )
        .await;
        assert_eq!(st, 200);
        assert!(b.contains("30 minutes"), "{b}");
        // Lien valable (émis comme le ferait le courriel) : une fois, puis plus jamais ; les
        // appareils connectés sont déconnectés.
        let token = oubli().issue(std::time::Instant::now());
        let body = format!(r#"{{"token":"{token}","password":"choisi par lien"}}"#);
        let (st, head, b) = call_from(
            "127.0.0.10",
            addr,
            "POST",
            "/api/login/reset",
            "station",
            &[],
            &body,
        )
        .await;
        assert_eq!(st, 200, "{b}");
        assert!(cookie_of(&head).is_some());
        assert_eq!(
            probe(addr, Some(&cookie), &[]).await,
            401,
            "ancienne session révoquée"
        );
        let (st, _, _) = call_from(
            "127.0.0.10",
            addr,
            "POST",
            "/api/login/reset",
            "station",
            &[],
            &body.replace("choisi par lien", "rejoué rejoué"),
        )
        .await;
        assert_eq!(st, 400, "lien rejoué");
        let (st, _, _) = call_from(
            "127.0.0.11",
            addr,
            "POST",
            "/api/login",
            "station",
            &[],
            r#"{"password":"choisi par lien"}"#,
        )
        .await;
        assert_eq!(st, 200);
        // Quota des demandes par adresse.
        let mut codes = Vec::new();
        for _ in 0..8 {
            codes.push(
                call_from(
                    "127.0.0.12",
                    addr,
                    "POST",
                    "/api/login/forgot",
                    "station",
                    &[],
                    "{}",
                )
                .await
                .0,
            );
        }
        assert!(codes.contains(&429), "{codes:?}");
    }

    #[tokio::test]
    async fn connexion_une_fois_puis_plus_rien_jusqu_a_la_deconnexion() {
        let dir = tempfile::tempdir().unwrap();
        let addr = serve_station(dir.path(), "").await;

        // Première visite : aucun mot de passe, la page propose de le créer ; écritures refusées.
        let (_, _, body) = call(addr, "GET", "/api/login", &[], "").await;
        assert!(
            body.contains(r#""configured":false"#) && body.contains(r#""setup_allowed":true"#),
            "{body}"
        );
        let (st, _, body) = call(addr, "POST", "/api/notify/test", &[], "{}").await;
        assert_eq!(st, 401);
        assert!(body.contains("login_setup_required"));
        // Création : jamais par un relais (tunnel du hub, extérieur), jamais trop court.
        let (st, _, body) = call(
            addr,
            "POST",
            "/api/login/setup",
            &[("x-forwarded-for", "203.0.113.7")],
            r#"{"password":"mot de passe long"}"#,
        )
        .await;
        assert_eq!(st, 403);
        assert!(body.contains("login_setup_local_only"));
        let (st, _, _) = call(
            addr,
            "POST",
            "/api/login/setup",
            &[],
            r#"{"password":"court"}"#,
        )
        .await;
        assert_eq!(st, 422);
        let (st, head, _) = call(
            addr,
            "POST",
            "/api/login/setup",
            &[],
            r#"{"password":"mot de passe long"}"#,
        )
        .await;
        assert_eq!(st, 200);
        let cookie = cookie_of(&head).expect("session ouverte à la création");
        let line = head
            .lines()
            .map(str::to_ascii_lowercase)
            .find(|l| l.starts_with("set-cookie:"))
            .unwrap();
        assert!(line.contains("httponly") && line.contains("samesite=strict"));
        assert!(line.contains("max-age=34560000"), "pas d'expiration courte");
        assert!(!line.contains("secure"), "HTTP simple : pas de Secure");
        // Une seule création.
        let (st, _, _) = call(
            addr,
            "POST",
            "/api/login/setup",
            &[],
            r#"{"password":"autre mot de passe"}"#,
        )
        .await;
        assert_eq!(st, 409);
        // Le mot de passe est haché, le fichier des sessions privé et sans le jeton.
        let hash = std::fs::read_to_string(dir.path().join(crate::uiauth::SECRET_FILE)).unwrap();
        assert!(hash.starts_with("pbkdf2-sha256$") && !hash.contains("mot de passe long"));
        let file = dir.path().join(crate::actionsession::FILE);
        let stored = std::fs::read_to_string(&file).unwrap();
        assert!(!stored.contains(cookie.trim_start_matches("rtkc_session=")));
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = std::fs::metadata(&file).unwrap().permissions().mode();
            assert_eq!(mode & 0o777, 0o600);
        }

        // Écritures : connexion exigée ; avec la session, plus rien n'est demandé.
        assert_eq!(probe(addr, None, &[]).await, 401);
        assert_eq!(probe(addr, Some(&cookie), &[]).await, 409);
        // Même connexion par le tunnel du hub ou un relais.
        assert_eq!(
            probe(addr, Some(&cookie), &[("x-forwarded-for", "10.88.0.2")]).await,
            409
        );
        // Scripts : HTTP Basic avec le mot de passe (le nom est ignoré).
        let basic = format!(
            "Basic {}",
            base64::Engine::encode(
                &base64::engine::general_purpose::STANDARD,
                "x:mot de passe long"
            )
        );
        assert_eq!(probe(addr, None, &[("authorization", &basic)]).await, 409);
        let (_, _, body) = call(addr, "GET", "/api/status", &[("cookie", &cookie)], "").await;
        assert!(
            body.contains(r#""logged_in":true"#) && body.contains(r#""login_configured":true"#)
        );
        let (_, _, body) = call(addr, "GET", "/api/status", &[], "").await;
        assert!(
            body.contains(r#""logged_in":false"#),
            "lecture ouverte, non connecté"
        );

        // Mauvais mot de passe : refus, aucun cookie ; HTTPS annoncé par le relais : cookie Secure.
        let (st, head, _) = call(addr, "POST", "/api/login", &[], r#"{"password":"faux"}"#).await;
        assert_eq!(st, 403);
        assert!(cookie_of(&head).is_none());
        let (st, head, _) = call(
            addr,
            "POST",
            "/api/login",
            &[("user-agent", "Telephone"), ("x-forwarded-proto", "https")],
            r#"{"password":"mot de passe long"}"#,
        )
        .await;
        assert_eq!(st, 200);
        assert!(head.to_ascii_lowercase().contains("; secure"));
        let phone = cookie_of(&head).expect("second appareil");

        // Appareils connectés : liste, déconnexion à distance seulement par un utilisateur connecté.
        let (_, _, body) = call(addr, "GET", "/api/login", &[("cookie", &cookie)], "").await;
        let v: serde_json::Value = serde_json::from_str(&body).unwrap();
        let list = v["sessions"].as_array().unwrap();
        assert_eq!(list.len(), 2);
        let other = list
            .iter()
            .find(|e| e["agent"] == "Telephone")
            .and_then(|e| e["id"].as_str())
            .unwrap()
            .to_string();
        let (_, _, body) = call(addr, "GET", "/api/login", &[], "").await;
        assert!(
            body.contains(r#""sessions":[]"#),
            "liste cachée sans connexion"
        );
        let (st, _, _) = call(
            addr,
            "POST",
            "/api/logout",
            &[],
            &format!(r#"{{"id":"{other}"}}"#),
        )
        .await;
        assert_eq!(st, 401);
        let (st, _, _) = call(
            addr,
            "POST",
            "/api/logout",
            &[("cookie", &cookie)],
            &format!(r#"{{"id":"{other}"}}"#),
        )
        .await;
        assert_eq!(st, 200);
        assert_eq!(probe(addr, Some(&phone), &[]).await, 401);
        assert_eq!(probe(addr, Some(&cookie), &[]).await, 409);

        // Changement de mot de passe (Réglages) : tous les appareils tombent, celui-ci est
        // reconnecté avec le nouveau ; l'ancien mot de passe ne vaut plus.
        let (_, head, _) = call(
            addr,
            "POST",
            "/api/login",
            &[],
            r#"{"password":"mot de passe long"}"#,
        )
        .await;
        let third = cookie_of(&head).unwrap();
        // L'ancien mot de passe est exigé (une session ouverte ne suffit pas).
        for body in [
            r#"{"change":{"op":"ui_password_set","password":"nouveau mot de passe"}}"#,
            r#"{"change":{"op":"ui_password_set","password":"nouveau mot de passe","current":"faux"}}"#,
        ] {
            let (st, _, _) = call(
                addr,
                "POST",
                "/api/settings/apply",
                &[("cookie", &cookie)],
                body,
            )
            .await;
            assert_eq!(st, 403, "{body}");
        }
        assert_eq!(probe(addr, Some(&third), &[]).await, 409, "rien n'a changé");
        let (st, head, _) = call(
            addr,
            "POST",
            "/api/settings/apply",
            &[("cookie", &cookie)],
            r#"{"change":{"op":"ui_password_set","password":"nouveau mot de passe","current":"mot de passe long"}}"#,
        )
        .await;
        assert_eq!(st, 200);
        let renewed = cookie_of(&head).expect("nouvelle session");
        assert_eq!(probe(addr, Some(&cookie), &[]).await, 401);
        assert_eq!(probe(addr, Some(&third), &[]).await, 401);
        assert_eq!(probe(addr, Some(&renewed), &[]).await, 409);
        let (st, _, _) = call(
            addr,
            "POST",
            "/api/login",
            &[],
            r#"{"password":"mot de passe long"}"#,
        )
        .await;
        assert_eq!(st, 403);

        // « Se déconnecter » : le cookie est effacé et l'ancien jeton refusé.
        let (st, head, _) = call(addr, "POST", "/api/logout", &[("cookie", &renewed)], "").await;
        assert_eq!(st, 200);
        assert!(head.contains("rtkc_session=;") && head.contains("Max-Age=0"));
        assert_eq!(probe(addr, Some(&renewed), &[]).await, 401);
    }

    #[tokio::test]
    async fn session_gardee_au_redemarrage_anciens_reglages_acceptes() {
        let dir = tempfile::tempdir().unwrap();
        // Ancien station.toml : réglages du code d'action acceptés et sans effet.
        let old = "admin_without_code = false\nlocal_without_code = true";
        let addr = serve_station(dir.path(), old).await;
        assert_eq!(
            probe(addr, None, &[]).await,
            401,
            "local_without_code ignoré"
        );
        let (_, head, _) = call(
            addr,
            "POST",
            "/api/login/setup",
            &[],
            r#"{"password":"mot de passe long"}"#,
        )
        .await;
        let cookie = cookie_of(&head).expect("session ouverte");
        // La station redémarre : la session tient.
        let again = serve_station(dir.path(), old).await;
        assert_eq!(probe(again, Some(&cookie), &[]).await, 409);
        // Le mot de passe est changé sur la machine : toutes les sessions sont tombées.
        crate::config_file::replace_secret(
            &dir.path().join(crate::uiauth::SECRET_FILE),
            format!(
                "{}\n",
                crate::uiauth::hash_password("autre mot de passe").unwrap()
            )
            .as_bytes(),
        )
        .unwrap();
        let changed = serve_station(dir.path(), old).await;
        assert_eq!(probe(changed, Some(&cookie), &[]).await, 401);
    }

    #[tokio::test]
    async fn lecture_protegee_par_l_ancien_reglage_user() {
        let dir = tempfile::tempdir().unwrap();
        crate::config_file::create_secret(
            &dir.path().join(crate::uiauth::SECRET_FILE),
            format!(
                "{}\n",
                crate::uiauth::hash_password("mot de passe long").unwrap()
            )
            .as_bytes(),
        )
        .unwrap();
        let addr = serve_station(
            dir.path(),
            "user = \"admin\"\npassword_file = \"secrets/ui-password\"",
        )
        .await;
        let (st, _, body) = call(addr, "GET", "/api/status", &[], "").await;
        assert_eq!(st, 401);
        assert!(body.contains("login_required"));
        assert!(!body.contains("www-authenticate"));
        // La page et la connexion restent ouvertes (la page affiche la fenêtre de connexion).
        assert_eq!(call(addr, "GET", "/", &[], "").await.0, 200);
        assert_ne!(call(addr, "GET", "/health", &[], "").await.0, 401);
        let (_, _, body) = call(addr, "GET", "/api/login", &[], "").await;
        assert!(body.contains(r#""read_protected":true"#));
        let (_, head, _) = call(
            addr,
            "POST",
            "/api/login",
            &[],
            r#"{"password":"mot de passe long"}"#,
        )
        .await;
        let cookie = cookie_of(&head).unwrap();
        assert_eq!(
            call(addr, "GET", "/api/status", &[("cookie", &cookie)], "")
                .await
                .0,
            200
        );
    }

    #[tokio::test]
    async fn storage_action_requires_owner_guard_before_controller() {
        let dir = tempfile::tempdir().unwrap();
        let config_path = dir.path().join("station.toml");
        let cfg = Config::parse(
            r#"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:1"
"#,
        )
        .unwrap();
        let app = App {
            shared: Arc::new(Shared {
                edition: Edition::Station,
                name: "test".into(),
                started_ms: 0,
                pipelines: vec![],
                hub: vec![],
                corrections: vec![],
                advice_applied: vec![],
            }),
            config: Arc::new(redacted(&cfg)),
            full: Arc::new(cfg),
            config_path: Arc::new(config_path.clone()),
            base: Arc::new(dir.path().to_path_buf()),
            login: Arc::new(crate::uiauth::Login::new(
                PathBuf::from("absent"),
                Some(String::new()),
                false,
            )),
            maint: crate::maintenance::Maint::new(Edition::Station, &config_path),
            sessions: Arc::new(crate::actionsession::Sessions::in_memory(String::new())),
            pairing: Arc::new(tokio::sync::Mutex::new(None)),
        };
        let request = serde_json::from_value(
            json!({"command":"apply","plan_token":"a".repeat(64),"confirmed":true}),
        )
        .unwrap();
        // Sans connexion : refus avant le contrôleur ; connecté : le contrôleur (absent) refuse.
        let anonymous = storage_action(
            State(app.clone()),
            Json(StorageAction {
                _code: Default::default(),
                request: serde_json::from_value(json!({"command":"status"})).unwrap(),
            }),
        )
        .await;
        assert_eq!(anonymous.status(), StatusCode::UNAUTHORIZED);
        let result = logged(storage_action(
            State(app),
            Json(StorageAction {
                _code: Default::default(),
                request,
            }),
        ))
        .await;
        assert!(!result.status().is_success());
    }

    /// Corps d'essai : note s'il a été lu.
    struct Watched(Arc<std::sync::atomic::AtomicBool>);
    impl tokio::io::AsyncRead for Watched {
        fn poll_read(
            self: std::pin::Pin<&mut Self>,
            _: &mut std::task::Context<'_>,
            buf: &mut tokio::io::ReadBuf<'_>,
        ) -> std::task::Poll<std::io::Result<()>> {
            self.0.store(true, std::sync::atomic::Ordering::SeqCst);
            buf.put_slice(b"firmware");
            std::task::Poll::Ready(Ok(()))
        }
    }
    fn watched_body() -> (axum::body::Body, Arc<std::sync::atomic::AtomicBool>) {
        let read = Arc::new(std::sync::atomic::AtomicBool::new(false));
        let body =
            axum::body::Body::from_stream(tokio_util::io::ReaderStream::new(Watched(read.clone())));
        (body, read)
    }

    /// Envois (firmware du récepteur, mise à jour de la station) : le corps n'est pas lu avant
    /// la garde, et le firmware ne part pas sans la confirmation explicite du propriétaire.
    #[tokio::test]
    async fn envois_gardes_avant_lecture_et_firmware_confirme() {
        use std::sync::atomic::Ordering;
        let dir = tempfile::tempdir().unwrap();
        let config_path = dir.path().join("station.toml");
        // Chaîne suspendue : la maintenance s'ouvre sans entrée en service à mettre en pause.
        let cfg = Config::parse(
            r#"
[[pipeline]]
id = "base"
enabled = false
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:1"
"#,
        )
        .unwrap();
        let app = App {
            shared: Arc::new(Shared {
                edition: Edition::Station,
                name: "test".into(),
                started_ms: 0,
                pipelines: vec![],
                hub: vec![],
                corrections: vec![],
                advice_applied: vec![],
            }),
            config: Arc::new(redacted(&cfg)),
            full: Arc::new(cfg),
            config_path: Arc::new(config_path.clone()),
            base: Arc::new(dir.path().to_path_buf()),
            login: Arc::new(crate::uiauth::Login::new(
                PathBuf::from("absent"),
                Some(String::new()),
                false,
            )),
            maint: crate::maintenance::Maint::new(Edition::Station, &config_path),
            sessions: Arc::new(crate::actionsession::Sessions::in_memory(String::new())),
            pairing: Arc::new(tokio::sync::Mutex::new(None)),
        };
        let opened = app.maint.open(&app.full, None, "base", None).unwrap();
        let token = opened["token"].as_str().unwrap().to_string();
        let query = |confirm: bool| {
            let mut q = std::collections::HashMap::new();
            q.insert("name".to_string(), "essai.suf".to_string());
            if confirm {
                q.insert("confirm".to_string(), "true".to_string());
            }
            axum::extract::Query(q)
        };
        let headers = |name: &'static str, value: &str| {
            let mut h = axum::http::HeaderMap::new();
            h.insert(name, value.parse().unwrap());
            h
        };

        // Mauvais jeton, même « confirmé » : refus, corps jamais lu.
        let (body, read) = watched_body();
        let r = maint_firmware(
            State(app.clone()),
            headers("x-setup-code", "AAAAA-AAAAA"),
            query(true),
            body,
        )
        .await;
        assert_eq!(r.status(), StatusCode::FORBIDDEN);
        assert!(!read.load(Ordering::SeqCst), "corps lu avant le jeton");

        // Bon jeton sans confirmation : rien n'est lu, rien n'est envoyé au récepteur.
        let (body, read) = watched_body();
        let r = maint_firmware(
            State(app.clone()),
            headers("x-setup-code", &token),
            query(false),
            body,
        )
        .await;
        assert_eq!(r.status(), StatusCode::BAD_REQUEST);
        assert!(!read.load(Ordering::SeqCst), "corps lu sans confirmation");
        assert!(
            app.maint.status()["flash"].is_null(),
            "aucun envoi commencé"
        );
        assert!(!app.maint.busy());

        // Mise à jour de la station sans être connecté : refus, corps jamais lu.
        let (body, read) = watched_body();
        let r = update_upload(
            State(app.clone()),
            axum::http::HeaderMap::new(),
            axum::extract::Query(Default::default()),
            body,
        )
        .await;
        assert_eq!(r.status(), StatusCode::UNAUTHORIZED);
        assert!(!read.load(Ordering::SeqCst), "corps lu avant la connexion");
    }

    #[tokio::test]
    async fn mutations_conseil_correction_partagent_la_garde() {
        let dir = tempfile::tempdir().unwrap();
        let config_path = dir.path().join("station.toml");
        let cfg = Config::parse(
            r#"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:1"
"#,
        )
        .unwrap();
        let app = App {
            shared: Arc::new(Shared {
                edition: Edition::Station,
                name: "test".into(),
                started_ms: 0,
                pipelines: vec![],
                hub: vec![],
                corrections: vec![],
                advice_applied: vec![],
            }),
            config: Arc::new(redacted(&cfg)),
            full: Arc::new(cfg),
            config_path: Arc::new(config_path.clone()),
            base: Arc::new(dir.path().to_path_buf()),
            login: Arc::new(crate::uiauth::Login::new(
                PathBuf::from("absent"),
                Some(String::new()),
                false,
            )),
            maint: crate::maintenance::Maint::new(Edition::Station, &config_path),
            sessions: Arc::new(crate::actionsession::Sessions::in_memory(String::new())),
            pairing: Arc::new(tokio::sync::Mutex::new(None)),
        };
        let correction = || ApplyRequest {
            pipeline: Some("missing".into()),
            delta_enu_m: [0.1, 0., 0.],
            comment: None,
        };
        let advice = || AdviceRequest {
            pipeline: Some("missing".into()),
            finding: "test".into(),
            patch: crate::advice::Patch::DropTypes { types: vec![1074] },
        };
        // Sans connexion : refus avant tout.
        assert_eq!(
            apply_correction(State(app.clone()), Json(correction()))
                .await
                .status(),
            StatusCode::UNAUTHORIZED
        );
        let permit = crate::settings::WritePermit::acquire().unwrap();
        assert_eq!(
            logged(apply_correction(State(app.clone()), Json(correction())))
                .await
                .status(),
            StatusCode::CONFLICT
        );
        assert_eq!(
            logged(apply_advice(State(app.clone()), Json(advice())))
                .await
                .status(),
            StatusCode::CONFLICT
        );
        drop(permit);
        // Invalid requests return without writing and release the shared permit.
        assert_eq!(
            logged(apply_correction(State(app.clone()), Json(correction())))
                .await
                .status(),
            StatusCode::NOT_FOUND
        );
        assert_eq!(
            logged(apply_advice(State(app), Json(advice())))
                .await
                .status(),
            StatusCode::NOT_FOUND
        );
        assert!(crate::settings::WritePermit::acquire().is_some());
        assert!(!config_path.exists());
        incomplete_ack_keeps_local_configuration().await;
    }

    async fn incomplete_ack_keeps_local_configuration() {
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let address = listener.local_addr().unwrap();
        let router = axum::Router::new()
            .route(
                "/api/v1/station/position-check",
                axum::routing::get(|| async {
                    Json(
                        json!({"hub_instance_id":"local-test-instance","mountpoint":"TEST","suggested_delta_enu_m":[0.1,0,0],
                    "time_scale":"UTC","observed_at_utc":horodate::Horodate::now().to_rfc3339(),"stale_after_s":600,
                    "reference":{"reference_generation":3,"source_generation":4}}),
                    )
                }),
            )
            .route(
                "/api/v1/station/reference-change",
                axum::routing::post(|| async {
                    // Deliberately malformed success: must not authorize a coordinate write.
                    Json(json!({"accepted":false}))
                }),
            );
        let server = tokio::spawn(async move {
            axum::serve(listener, router).await.unwrap();
        });
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("station.toml");
        let text = format!(
            r#"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:1"
[pipeline.station]
ecef = [4100000.0, 300000.0, 4800000.0]
[[hub]]
url = "http://{address}"
token_file = "test-token"
pipeline = "base"
"#
        );
        std::fs::write(&path, &text).unwrap();
        std::fs::write(dir.path().join("test-token"), "st1.local.synthetic").unwrap();
        let cfg = Config::parse(&text).unwrap();
        let app = App {
            shared: Arc::new(Shared {
                edition: Edition::Station,
                name: "test".into(),
                started_ms: 0,
                pipelines: vec![],
                hub: vec![],
                corrections: vec![],
                advice_applied: vec![],
            }),
            config: Arc::new(redacted(&cfg)),
            full: Arc::new(cfg),
            config_path: Arc::new(path.clone()),
            base: Arc::new(dir.path().to_path_buf()),
            login: Arc::new(crate::uiauth::Login::new(
                PathBuf::from("absent"),
                Some(String::new()),
                false,
            )),
            maint: crate::maintenance::Maint::new(Edition::Station, &path),
            sessions: Arc::new(crate::actionsession::Sessions::in_memory(String::new())),
            pairing: Arc::new(tokio::sync::Mutex::new(None)),
        };
        let response = logged(apply_correction(
            State(app),
            Json(ApplyRequest {
                pipeline: Some("base".into()),
                delta_enu_m: [0.1, 0., 0.],
                comment: None,
            }),
        ))
        .await;
        assert_eq!(response.status(), StatusCode::BAD_GATEWAY);
        let body = axum::body::to_bytes(response.into_body(), 4096)
            .await
            .unwrap();
        assert!(std::str::from_utf8(&body)
            .unwrap()
            .contains("hub_ack_invalid"));
        assert_eq!(std::fs::read_to_string(&path).unwrap(), text);
        assert!(!dir.path().join(correction::JOURNAL_FILE).exists());
        assert!(crate::settings::WritePermit::acquire().is_some());
        server.abort();
    }

    #[test]
    fn configuration_servie_sans_secret_ni_coordonnee() {
        let c = Config::parse(
            r#"
[[pipeline]]
id = "b"
[[pipeline.input]]
kind = "ntrip"
host = "h"
mountpoint = "SRC"
password_env = "SECRET_ENTREE"
[pipeline.station]
ecef = [4100000.123, 310000.456, 4800000.789]
[[pipeline.output]]
kind = "ntrip"
host = "h"
mountpoint = "M"
password_file = "/etc/station/secret-mot-de-passe"
"#,
        )
        .unwrap();
        let s = redacted(&c).to_string();
        assert!(!s.contains("4100000"), "{s}");
        assert!(!s.contains("secret-mot-de-passe"), "{s}");
        assert!(!s.contains("SECRET_ENTREE"), "{s}");
        assert!(s.contains("\"position_declared\":true"), "{s}");
    }

    /// Appairage qui n'aboutit pas : la page reçoit la raison (hub injoignable, adresse refusée),
    /// pas seulement « appairage refusé » ; sans connexion, tout s'arrête avant le hub.
    #[tokio::test]
    async fn appairage_echoue_la_raison_est_dite() {
        let dir = tempfile::tempdir().unwrap();
        let config_path = dir.path().join("station.toml");
        let text = "[[pipeline]]\nid = \"base\"\nenabled = false\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:1\"\n";
        std::fs::write(&config_path, text).unwrap();
        let cfg = Config::parse(text).unwrap();
        let app = App {
            shared: Arc::new(Shared {
                edition: Edition::Station,
                name: "test".into(),
                started_ms: 0,
                pipelines: vec![],
                hub: vec![],
                corrections: vec![],
                advice_applied: vec![],
            }),
            config: Arc::new(redacted(&cfg)),
            full: Arc::new(cfg),
            config_path: Arc::new(config_path.clone()),
            base: Arc::new(dir.path().to_path_buf()),
            login: Arc::new(crate::uiauth::Login::new(
                PathBuf::from("absent"),
                Some(String::new()),
                false,
            )),
            maint: crate::maintenance::Maint::new(Edition::Station, &config_path),
            sessions: Arc::new(crate::actionsession::Sessions::in_memory(String::new())),
            pairing: Arc::new(tokio::sync::Mutex::new(None)),
        };
        // Port fermé : rien n'y écoute (le temps de l'essai, l'écouteur est rendu aussitôt).
        let closed = std::net::TcpListener::bind("127.0.0.1:0")
            .unwrap()
            .local_addr()
            .unwrap();
        let start = |url: String, connected: bool| {
            let app = app.clone();
            async move {
                let call = pairing_start(
                    State(app),
                    Json(PairingStart {
                        url,
                        pipeline: "base".into(),
                        pipelines: vec![],
                        _code: Default::default(),
                        replace: false,
                    }),
                );
                let r = if connected {
                    logged(call).await
                } else {
                    call.await
                };
                let status = r.status().as_u16();
                let body = axum::body::to_bytes(r.into_body(), 1 << 16).await.unwrap();
                let v: serde_json::Value = serde_json::from_slice(&body).unwrap();
                (status, v)
            }
        };
        // Rien n'écoute : la station le dit en clair, sans rien ouvrir, quelle que soit la forme.
        for url in [
            format!("https://{closed}"),
            format!("{closed}"),
            format!("http://{closed}/#/bases"),
        ] {
            let (status, v) = start(url, true).await;
            assert_eq!((status, v["code"].as_str()), (502, Some("hub_not_found")));
            assert!(
                v["error"]
                    .as_str()
                    .unwrap()
                    .contains("aucun Hub de RTK Community ne répond"),
                "{v}"
            );
        }
        assert!(app.pairing.lock().await.is_none());
        let (status, v) = start("https://moi:secret@192.0.2.1".into(), true).await;
        assert_eq!(
            (status, v["code"].as_str()),
            (422, Some("hub_address_invalid"))
        );
        assert!(!v["error"].as_str().unwrap().contains("secret"), "{v}");
        // Adresse inconnue : la page la demande, aucune demande n'est ouverte.
        let (status, v) = start(String::new(), true).await;
        assert_eq!(
            (status, v["code"].as_str()),
            (422, Some("hub_address_missing"))
        );
        assert!(app.pairing.lock().await.is_none());
        // Sans connexion : refus local, aucune demande n'est ouverte.
        let (status, v) = start(format!("https://{closed}"), false).await;
        assert!(matches!(status, 401 | 403), "{status} {v}");
        assert!(app.pairing.lock().await.is_none());
    }
}

#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct PairingStart {
    url: String,
    /// Un seul récepteur (pages d'avant) ; `pipelines` en relie plusieurs d'une seule démarche.
    #[serde(default)]
    pipeline: String,
    #[serde(default)]
    pipelines: Vec<String>,
    /// Ancien code d'action, encore envoyé par une page restée ouverte : ignoré.
    #[serde(default, rename = "code")]
    _code: serde::de::IgnoredAny,
    #[serde(default)]
    replace: bool,
}
#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct PairingAction {
    /// Ancien code d'action, encore envoyé par une page restée ouverte : ignoré.
    #[serde(default, rename = "code")]
    _code: serde::de::IgnoredAny,
}

async fn pairing_start(State(a): State<App>, Json(mut r): Json<PairingStart>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    // Adresse du hub d'abord : manquante, la page la redemande ; tapée librement (IP, nom,
    // adresse du back-office), la station en déduit l'adresse d'appairage et vérifie que c'est un
    // hub avant d'aller plus loin (rien n'est ouvert sinon).
    if r.url.trim().is_empty() {
        return err(
            422,
            "hub_address_missing",
            "adresse du hub manquante : l'indiquer, par exemple 192.0.2.8 ou hub.exemple.fr",
            false,
        );
    }
    let hub_name = match crate::pairing::resolve(&r.url).await {
        Ok(f) => {
            r.url = f.url;
            f.name
        }
        Err(why) => {
            let invalid = why.contains("illisible") || why.contains("identifiant");
            return err(
                if invalid { 422 } else { 502 },
                if invalid {
                    "hub_address_invalid"
                } else {
                    "hub_not_found"
                },
                why,
                !invalid,
            );
        }
    };
    let Ok(mut slot) = a.pairing.try_lock() else {
        return err(409, "pairing_busy", "appairage en cours", true);
    };
    if slot.is_some() {
        return err(
            409,
            "pairing_exists",
            "annulez la demande précédente",
            false,
        );
    }
    let cfg = match Config::load(&a.config_path) {
        Ok(c) => c,
        Err(_) => return err(422, "config_invalid", "configuration illisible", false),
    };
    // Récepteurs de la démarche : `pipelines` (plusieurs, 4 au plus, sans doublon) ou `pipeline`.
    let mut ids: Vec<String> = Vec::new();
    for id in r.pipelines.iter().chain(std::iter::once(&r.pipeline)) {
        let id = id.trim();
        if !id.is_empty() && !ids.iter().any(|x| x == id) {
            ids.push(id.to_owned());
        }
    }
    // Seulement les récepteurs branchés : un récepteur débranché ne devient pas une base du hub.
    let snap = a.shared.snapshot();
    let unplugged = |id: &str| {
        snap["pipelines"]
            .as_array()
            .into_iter()
            .flatten()
            .find(|p| p["id"].as_str() == Some(id))
            .and_then(|p| p["inputs"].as_array())
            .is_some_and(|ins| {
                ins.iter().any(|i| i["state"] == "absent")
                    && ins
                        .iter()
                        .all(|i| i["state"] == "absent" || i["state"] == "disabled")
            })
    };
    ids.retain(|id| !unplugged(id));
    if ids.is_empty() || ids.len() > 16 {
        return err(
            422,
            "pipeline_invalid",
            "cocher au moins un récepteur branché",
            false,
        );
    }
    if ids
        .iter()
        .any(|id| !cfg.pipelines.iter().any(|p| p.id == *id))
    {
        return err(422, "pipeline_invalid", "chaîne inconnue", false);
    }
    let first = cfg.pipelines.first().map(|p| p.id.as_str()).unwrap_or("");
    if !r.replace
        && cfg.hub.iter().any(|h| {
            ids.iter()
                .any(|id| h.pipeline.as_deref().unwrap_or(first) == id)
        })
    {
        return err(
            409,
            "replace_confirmation_required",
            "confirmez le remplacement de la liaison",
            false,
        );
    }
    let fingerprint = match crate::pairing::config_fingerprint(&cfg) {
        Ok(x) => x,
        Err(_) => return err(422, "config_invalid", "configuration invalide", false),
    };
    let extra = crate::pairing::request_extra(&cfg, &ids);
    // Adresse bien écrite : gardée pour la proposer la prochaine fois, même si le hub ne répond pas.
    crate::pairing::remember(&a.base, &r.url);
    let session = match crate::pairing::Session::start_with(&r.url, &a.shared.name, &extra).await {
        Ok(x) => x,
        Err(e) if e.downcast_ref::<crate::pairing::HubBusy>().is_some() => {
            return err(429, "hub_busy", e.to_string(), true);
        }
        Err(e) => {
            // La raison (hub injoignable, certificat étranger à l'AC reçue, code différent,
            // refus HTTP) ne contient aucun secret : au journal en entier, à la page en bref.
            tracing::warn!("appairage non ouvert ({}) : {e:#}", r.url);
            let (code, plain, retry) = crate::pairing::explain(&e);
            // Détail technique à part (la page le montre replié) ; il ne contient aucun secret.
            return (
                StatusCode::BAD_GATEWAY,
                Json(json!({"error": plain, "code": code, "retryable": retry,
                            "detail": format!("{e}"), "retry_after_s": null, "request_id": null})),
            )
                .into_response();
        }
    };
    let code = session.code.clone();
    *slot = Some(PairingFlow {
        session,
        pipelines: ids.clone(),
        replace: r.replace,
        expected_config: fingerprint,
        installed: false,
        decision: Value::Null,
    });
    Json(json!({"state":"pending","code":code,"url":r.url,"hub":hub_name,"pipelines":ids}))
        .into_response()
}

/// `GET /api/pairing/discover` (connecté) : hubs trouvés sur le réseau local de la station
/// (annonce publique `/.well-known/rtkc-hub`), plus les adresses déjà connues.
async fn pairing_discover(State(a): State<App>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    let found = crate::pairing::discover().await;
    let mut v = crate::pairing::hint(&a.base, &a.full);
    v["found"] = json!(found);
    ([(header::CACHE_CONTROL, "no-store")], Json(v)).into_response()
}

async fn pairing_poll(State(a): State<App>, Json(_): Json<PairingAction>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    let Ok(mut slot) = a.pairing.try_lock() else {
        return err(409, "pairing_busy", "appairage en cours", true);
    };
    let Some(flow) = slot.as_mut() else {
        return err(404, "no_pairing", "aucune demande", false);
    };
    if !flow.installed && flow.session.is_expired() {
        return Json(json!({"state":"expired"})).into_response();
    }
    if !flow.installed {
        let (state, binding, meta) = match flow.session.poll_meta().await {
            Ok(x) => x,
            Err(e) => {
                tracing::warn!("suivi de l'appairage : {e:#}");
                return err(
                    502,
                    "pairing_poll_failed",
                    format!("suivi indisponible ou demande expirée : {e}"),
                    true,
                );
            }
        };
        let Some(b) = binding else {
            return Json(json!({"state":state,"code":flow.session.code,"decision":meta}))
                .into_response();
        };
        flow.decision = meta;
        let Some(permit) = crate::settings::WritePermit::acquire() else {
            return err(409, "write_busy", "écriture en cours", true);
        };
        let Some(change) = crate::pairing::paired_change(
            &a.full,
            a.shared.edition,
            &flow.pipelines,
            flow.replace,
            &flow.expected_config,
            b,
        ) else {
            return err(
                422,
                "pairing_install_refused",
                "liaison non enregistrée : le hub a rendu des récepteurs inattendus",
                false,
            );
        };
        let written = match crate::settings::rewrite(&a.config_path, a.shared.edition, &change) {
            Ok(w) => w,
            Err(e) => {
                tracing::warn!("liaison appairée non enregistrée : {e:#}");
                return err(
                    422,
                    "pairing_install_refused",
                    "liaison non enregistrée : vérifier la configuration",
                    false,
                );
            }
        };
        permit.commit();
        flow.installed = true;
        crate::settings::journal(&a.base, &written.what, &written.backup);
    }
    if flow.session.confirm().await.is_err() {
        return (
            StatusCode::ACCEPTED,
            Json(json!({"state":"confirmation_pending","saved":true})),
        )
            .into_response();
    }
    let decision = flow.decision.clone();
    *slot = None;
    tokio::spawn(async {
        tokio::time::sleep(std::time::Duration::from_secs(2)).await;
        crate::lifecycle::exit(correction::EXIT_RESTART, "liaison au hub enregistrée");
    });
    Json(json!({"state":"done","saved":true,"restart_in_s":2,"decision":decision})).into_response()
}

async fn pairing_cancel(State(a): State<App>, Json(_): Json<PairingAction>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    let Ok(mut slot) = a.pairing.try_lock() else {
        return err(409, "pairing_busy", "appairage en cours", true);
    };
    if slot.as_ref().is_some_and(|f| f.installed) {
        return err(
            409,
            "already_saved",
            "liaison enregistrée : confirmation en attente",
            true,
        );
    }
    // Le hub est prévenu d'abord (la carte disparaît chez l'opérateur, la place est rendue) ;
    // s'il ne répond pas, l'annulation locale a lieu quand même : la demande expirera seule.
    if let Some(flow) = slot.take() {
        if let Err(e) = flow.session.cancel().await {
            tracing::warn!("annulation de l'appairage non transmise au hub : {e:#}");
        }
    }
    Json(json!({"state":"cancelled"})).into_response()
}

/// Explicit local-owner recovery if the configuration was committed but Hub ACK is unavailable.
async fn pairing_restart(State(a): State<App>, Json(_): Json<PairingAction>) -> Response {
    if let Some(resp) = a.need_login() {
        return resp;
    }
    let Ok(slot) = a.pairing.try_lock() else {
        return err(409, "pairing_busy", "appairage en cours", true);
    };
    if !slot.as_ref().is_some_and(|f| f.installed) {
        return err(409, "not_saved", "aucune liaison enregistrée", false);
    }
    tracing::warn!("appairage enregistré : redémarrage demandé sans accusé de confirmation du hub");
    tokio::spawn(async {
        tokio::time::sleep(std::time::Duration::from_secs(2)).await;
        crate::lifecycle::exit(correction::EXIT_RESTART, "liaison au hub enregistrée");
    });
    Json(json!({"state":"saved_confirmation_unknown","restart_in_s":2})).into_response()
}

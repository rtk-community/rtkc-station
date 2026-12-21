//! Client de l'API des stations v1 du Hub de RTK Community (`docs/contrat-api/`), commun aux deux éditions.
//!
//! Même contrat que celui proposé au fork RTKBase, sans en reprendre le code : HTTPS vérifié avec
//! l'AC du hub seule (aucune AC publique), adresse numérique, jeton dans un fichier (0600 conseillé)
//! et seulement dans l'en-tête `Authorization`, cadences et reculs du document 7, erreurs JSON du
//! document 5. Lectures : `meta`, `status`, `generations`, `position-check`, `stream-advice`,
//! `metadata`. Écriture facultative : télémétrie (document 8), idempotente (`Idempotency-Key` =
//! `sample_id`, `If-Match` = génération de source) ; un échantillon refusé n'est pas renvoyé sous
//! une autre clé, le suivant part à l'heure prévue.

use crate::sync::Recover;
use std::collections::{BTreeMap, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use anyhow::{bail, Context, Result};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};

use crate::state::{now_ms, Shared};

#[derive(Debug, Clone, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct HubConfig {
    /// `https://<adresse IP ou nom DNS>:8443` ; `http://` seulement sur une IP de boucle locale.
    pub url: String,
    /// AC du hub (`GET /api/v1/station-ca` côté opérateur), PEM. Obligatoire en HTTPS.
    #[serde(default)]
    pub ca_file: Option<PathBuf>,
    /// Fichier du jeton `st1.…` (jamais dans ce fichier de configuration).
    pub token_file: PathBuf,
    /// Chaîne dont la télémétrie décrit le récepteur (défaut : la première).
    #[serde(default)]
    pub pipeline: Option<String>,
    /// Envoi de la télémétrie (portée `telemetry:write`), désactivé par défaut.
    #[serde(default)]
    pub telemetry: bool,
    /// Lecture des événements du hub (document 11), activée par défaut.
    #[serde(default = "yes")]
    pub events: bool,
    /// Rapports d'erreur de la station envoyés au hub (document 15), activés par défaut.
    #[serde(default = "yes")]
    pub reports: bool,
    /// Déclare au hub l'antenne réelle et le récepteur de la chaîne (document 12, portée
    /// `metadata:write`), activé par défaut : le hub corrige ainsi PPP et lignes de base même
    /// quand le flux porte ADVNULLANTENNA pour d'autres casters.
    #[serde(default = "yes")]
    pub metadata: bool,
    /// Mises à jour de la Station planifiées par le hub (contrat 17), activées par défaut : la
    /// station lit le plan, vérifie et bascule dans sa fenêtre ; jamais sans plan.
    #[serde(default = "yes")]
    pub update: bool,
    /// Chaîne en service depuis au moins ce délai avant d'appliquer une mise à jour.
    #[serde(default = "default_update_min_uptime")]
    pub update_min_uptime_s: u64,
    /// Clé de signature du hub (`ed25519:<base64>`) donnée par l'opérateur ; obligatoire pour les mises à jour ; aucune confiance au premier usage de `/meta`.
    #[serde(default)]
    pub update_signing_key: Option<String>,
    /// Verified rotation history, committed atomically with the pinned key.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub update_key_history: Option<String>,
    /// Mise à jour du firmware du récepteur sur ordre du hub (contrat 18), **désactivée par
    /// défaut** : le propriétaire l'active ici, l'opérateur donne au jeton la portée
    /// `receiver:update`. Septentrio (.suf) et Unicore (.pkg).
    #[serde(default)]
    pub receiver_updates: bool,
    /// Port du récepteur pour ces mises à jour : chemin série, ou `tcp:hôte:port` ; défaut :
    /// l'entrée série de la chaîne décrite.
    #[serde(default)]
    pub receiver_target: Option<String>,
    /// Débit du port série (défaut : celui de l'entrée série, sinon 115200).
    #[serde(default)]
    pub receiver_baud: Option<u32>,
}

fn default_update_min_uptime() -> u64 {
    300
}

/// Métadonnées à déclarer (document 12) pour une chaîne : antenne réelle (type IGS, radôme,
/// hauteur d'ARP) et récepteur. `None` si la chaîne ne déclare pas d'antenne réelle.
pub fn metadata_doc(p: &crate::config::Pipeline) -> Option<Value> {
    let s = p.station.as_ref()?;
    let a = s.antenna.as_deref()?.trim();
    let words: Vec<&str> = a.split_whitespace().collect();
    if words.is_empty() || words[0].eq_ignore_ascii_case("ADVNULLANTENNA") {
        return None;
    }
    let (igs_type, radome) = if words.len() > 1 && words[words.len() - 1].len() <= 4 {
        (
            words[..words.len() - 1].join(" "),
            words[words.len() - 1].to_string(),
        )
    } else {
        (words.join(" "), "NONE".to_string())
    };
    Some(serde_json::json!({
        "antenna": {
            "igs_type": igs_type,
            "radome": radome,
            "serial": s.antenna_serial,
            "arp_height_m": s.antenna_height_m,
            "height_reference": "ARP",
        },
        "receiver": { "model": s.receiver, "firmware": s.firmware, "serial": null },
    }))
}

/// Récepteur « B » du mode base SSR : même groupe d'antenne qu'un autre récepteur, RINEX
/// quotidien, antenne réelle déclarée (sinon `metadata_doc` ne déclare rien).
pub fn ssr_mode(cfg: &crate::config::Config, p: &crate::config::Pipeline) -> bool {
    let Some(g) = p.station.as_ref().and_then(|s| s.antenna_group.as_deref()) else {
        return false;
    };
    let shared = cfg.pipelines.iter().any(|q| {
        q.id != p.id && q.station.as_ref().and_then(|s| s.antenna_group.as_deref()) == Some(g)
    });
    let rinex = p
        .outputs
        .iter()
        .any(|o| matches!(o, crate::config::Output::Rinex { .. }));
    shared && rinex
}

/// `ssr_mode` n'est envoyé qu'à un hub qui l'annonce (`meta.station_features`) : un hub d'avant
/// refuserait tout le document.
fn gate_metadata(doc: &Value, st: &HubHandle) -> Value {
    let announced = st
        .recover()
        .resources
        .get("meta")
        .and_then(|r| r.body["station_features"].as_array().cloned())
        .is_some_and(|a| a.iter().any(|v| v == "ssr_mode"));
    let mut d = doc.clone();
    if !announced {
        if let Some(o) = d.as_object_mut() {
            o.remove("ssr_mode");
        }
    }
    d
}

fn yes() -> bool {
    true
}

/// Événements du hub gardés pour l'interface.
const EVENTS_KEPT: usize = 30;
/// Fichier du curseur d'événements, à côté de la configuration.
const CURSOR_FILE: &str = "hub-events.json";

/// Une ressource lue : corps, date de lecture, durée de validité annoncée.
#[derive(Debug, Clone, Serialize)]
pub struct Resource {
    pub fetched_ms: i64,
    pub stale_after_s: Option<u64>,
    pub body: Value,
}

#[derive(Debug, Clone, Serialize, Default)]
pub struct HubStatus {
    /// `disabled`, `starting`, `ok`, `retry`, `refused` (401/403 : boucle arrêtée), `error`
    /// (erreur non rejouable, ou certificat du hub refusé : essais poursuivis, mais signalé).
    pub state: &'static str,
    pub url: String,
    pub hub_instance_id: Option<String>,
    pub resources: BTreeMap<&'static str, Resource>,
    pub last_error: Option<String>,
    pub last_error_code: Option<String>,
    pub next_try_ms: Option<i64>,
    pub requests: u64,
    pub telemetry_sent: u64,
    pub telemetry_refused: u64,
    /// Derniers événements reçus (document 11), le plus récent en dernier.
    pub events: Vec<Value>,
    /// Curseur des événements (dernier `seq` traité) et état de la lecture.
    pub event_cursor: i64,
    pub events_state: &'static str,
    /// Resynchronisation demandée (410, 409, nouvelle instance) : tout relire au plus tôt.
    pub resync: bool,
    pub reports_sent: u64,
    pub reports_dropped: u64,
    /// Déclaration de l'antenne réelle (document 12) : `disabled`, `none` (rien à déclarer),
    /// `pending`, `sent`, `refused` (portée absente), `error`.
    pub metadata_state: &'static str,
    pub metadata_revision: Option<i64>,
    /// Mise à jour de la Station (contrat 17) : `idle`, `planned`, `waiting`, `downloading`,
    /// `applied`, `confirming`, `confirmed`, `failed`, `skipped`, `rolled_back`, `window_passed`.
    pub update: Value,
    /// Mise à jour du récepteur (contrat 18) : `disabled`, `idle`, `planned`, `waiting`,
    /// `downloading`, `running`, `installed`, `failed`, `refused`, `window_passed`, `unavailable`.
    pub receiver_update: Value,
}

pub type HubHandle = Arc<Mutex<HubStatus>>;

/// Cadences du document 7 (accord du 1/11), en secondes.
const CADENCES: &[(&str, &str, u64)] = &[
    ("status", "/api/v1/station/status", 10),
    ("generations", "/api/v1/station/generations", 60),
    ("position_check", "/api/v1/station/position-check", 300),
    ("stream_advice", "/api/v1/station/stream-advice", 600),
    ("metadata", "/api/v1/station/metadata", 600),
    ("update", "/api/v1/station/update", 600),
    ("receiver_update", "/api/v1/station/receiver-update", 600),
    // Contexte du réseau pour les agents (6/11) : lu seulement si le hub l'annonce dans
    // `status.features`.
    ("fleet_context", "/api/v1/station/fleet-context", 120),
];

/// Le hub annonce une fonction dans `status.features` (`agents`, `fleet_context`) : un hub plus
/// ancien refuserait un champ de télémétrie inconnu, la station ne l'envoie donc qu'annoncé.
pub fn hub_has(st: &HubHandle, feature: &str) -> bool {
    st.recover()
        .resources
        .get("status")
        .and_then(|r| r.body["features"].as_array().cloned())
        .is_some_and(|a| a.iter().any(|v| v.as_str() == Some(feature)))
}
const MIN_GAP: Duration = Duration::from_millis(2_100);
const TELEMETRY_EVERY_S: u64 = 60;

/// Erreur rendue par le hub (document 5) ou par le transport.
#[derive(Debug)]
pub struct CallError {
    pub http: Option<u16>,
    pub code: String,
    pub message: String,
    pub retryable: bool,
    pub retry_after_s: Option<u64>,
    /// Corps JSON de l'erreur (champs propres au code, p. ex. `oldest_available_seq`).
    pub body: Value,
}

impl std::fmt::Display for CallError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self.http {
            Some(h) => write!(f, "{h} {} : {}", self.code, self.message),
            None => write!(f, "{} : {}", self.code, self.message),
        }
    }
}

pub struct Client {
    http: reqwest::Client,
    base: String,
    token: String,
}

/// Journal des échanges avec le hub (« je veux tout voir », 5/11) : chaque requête et réponse,
/// la plus récente en dernier, 400 au plus en mémoire ; jamais le jeton. Rendu par
/// `GET /api/hub/exchanges`.
pub static EXCHANGES: Mutex<VecDeque<Value>> = Mutex::new(VecDeque::new());
const EXCHANGES_MAX: usize = 400;
/// Corps JSON de diagnostic borné ; corps non JSON ou trop grands non conservés.
const EXCHANGE_BODY_MAX: usize = 4096;

fn redact_exchange(value: &mut Value, token: &str) {
    match value {
        Value::Object(fields) => {
            for (original_key, mut value) in std::mem::take(fields) {
                let safe_key = if token.is_empty() {
                    original_key.clone()
                } else {
                    original_key.replace(token, "***")
                };
                let key: String = original_key
                    .chars()
                    .filter(|c| c.is_ascii_alphanumeric())
                    .flat_map(char::to_lowercase)
                    .collect();
                if matches!(
                    key.as_str(),
                    "token"
                        | "accesstoken"
                        | "refreshtoken"
                        | "password"
                        | "passwd"
                        | "secret"
                        | "clientsecret"
                        | "apikey"
                        | "authorization"
                        | "cookie"
                        | "setcookie"
                        | "credentials"
                ) || ["token", "password", "secret"]
                    .iter()
                    .any(|suffix| key.ends_with(suffix))
                {
                    value = Value::String("***".into());
                } else {
                    redact_exchange(&mut value, token);
                }
                fields.insert(safe_key, value);
            }
        }
        Value::Array(items) => {
            for item in items {
                redact_exchange(item, token);
            }
        }
        Value::String(text) => {
            if !token.is_empty() {
                *text = text.replace(token, "***");
            }
            if let Ok(mut url) = reqwest::Url::parse(text) {
                if !url.username().is_empty() || url.password().is_some() {
                    let _ = url.set_username("***");
                    let _ = url.set_password(None);
                    *text = url.to_string();
                }
            }
        }
        _ => (),
    }
}

fn exchange_body(body_text: &str, token: &str) -> Value {
    let mut body = if body_text.len() <= EXCHANGE_BODY_MAX {
        serde_json::from_str(body_text)
            .unwrap_or_else(|_| Value::String("corps non JSON non conservé".into()))
    } else {
        Value::String(format!("corps non conservé ({} octets)", body_text.len()))
    };
    redact_exchange(&mut body, token);
    body
}

fn exchange_metadata(value: &str, max_bytes: usize) -> &str {
    if value.len() <= max_bytes {
        value
    } else {
        "champ omis : trop long"
    }
}

#[allow(clippy::too_many_arguments)]
fn note_exchange(
    base: &str,
    token: &str,
    method: &str,
    path: &str,
    sent: usize,
    started: std::time::Instant,
    status: Option<u16>,
    code: Option<&str>,
    body_text: &str,
) {
    let body = exchange_body(body_text, token);
    let mut line = json!({
        "at_utc": horodate::Horodate::now().to_rfc3339_millis(),
        "hub": exchange_metadata(base, 256),
        "method": exchange_metadata(method, 16),
        "path": exchange_metadata(path, 2048),
        "status": status,
        "code": code.map(|code| exchange_metadata(code, 256)),
        "ms": started.elapsed().as_millis() as u64,
        "sent": sent,
        "received": body_text.len(),
        "body": body,
    });
    redact_exchange(&mut line, token);
    let mut q = EXCHANGES.recover();
    if q.len() >= EXCHANGES_MAX {
        q.pop_front();
    }
    q.push_back(line);
}

/// Les derniers échanges (au plus `n`), le plus récent en dernier.
pub fn exchanges(n: usize) -> Vec<Value> {
    let q = EXCHANGES.recover();
    q.iter().rev().take(n).rev().cloned().collect()
}

/// HTTPS with pinned CA supports a common DNS name across Hub sites; HTTP remains IP-loopback only.
pub fn check_url(url: &str) -> Result<(bool, String)> {
    // Use the same URL parser as reqwest. Splitting at brackets/colons can mistake
    // the user-info in http://[::1]@example.invalid for a loopback destination.
    if url
        .chars()
        .any(|c| c.is_whitespace() || c.is_control() || c == '\\')
    {
        bail!("adresse du hub : caractères interdits");
    }
    let parsed = reqwest::Url::parse(url).context("adresse du hub invalide")?;
    let tls = match parsed.scheme() {
        "https" => true,
        "http" => false,
        _ => bail!("adresse du hub : https:// attendu"),
    };
    if !parsed.username().is_empty()
        || parsed.password().is_some()
        || parsed.query().is_some()
        || parsed.fragment().is_some()
        || parsed.path() != "/"
    {
        bail!("adresse du hub : origine seule, sans identifiants, chemin, paramètres ni fragment");
    }
    let host = parsed
        .host_str()
        .unwrap_or("")
        .trim_start_matches('[')
        .trim_end_matches(']');
    let ip = host.parse::<std::net::IpAddr>().ok();
    if ip.is_none()
        && (!tls
            || host.len() > 253
            || !host.contains('.')
            || !host.split('.').all(|label| {
                !label.is_empty()
                    && label.len() <= 63
                    && label.as_bytes()[0].is_ascii_alphanumeric()
                    && label.as_bytes()[label.len() - 1].is_ascii_alphanumeric()
                    && label
                        .bytes()
                        .all(|b| b.is_ascii_alphanumeric() || b == b'-')
            }))
    {
        bail!("adresse du hub : IP ou nom DNS complet en HTTPS requis");
    }
    if parsed.port() == Some(0) {
        bail!("adresse du hub : port nul interdit");
    }
    if !tls && !ip.is_some_and(|ip| ip.is_loopback()) {
        bail!("adresse du hub : HTTP n'est accepté que sur la boucle locale ; utiliser https:// et l'AC du hub");
    }
    Ok((tls, parsed.as_str().trim_end_matches('/').to_string()))
}

/// Certificat du hub refusé pendant la poignée de main TLS (autorité différente de celle
/// enregistrée à l'appairage, adresse absente du certificat, certificat expiré) : rend la raison en
/// clair. `None` : autre panne de transport (hub injoignable, tunnel coupé, délai dépassé).
///
/// L'erreur de rustls arrive enveloppée dans une ou deux `io::Error` (tokio-rustls, hyper-rustls),
/// dont `source()` saute le contenu : il se lit par `get_ref()`.
pub(crate) fn certificate_refusal(e: &(dyn std::error::Error + 'static)) -> Option<String> {
    use rustls::CertificateError as C;
    let mut next: Option<&(dyn std::error::Error + 'static)> = Some(e);
    for _ in 0..16 {
        let cur = next?;
        if let Some(rustls::Error::InvalidCertificate(why)) = cur.downcast_ref::<rustls::Error>() {
            let reason = match why {
                C::UnknownIssuer | C::BadSignature => {
                    "il n'est pas signé par l'autorité de certification enregistrée pour ce hub"
                }
                C::NotValidForName | C::NotValidForNameContext { .. } => {
                    "il ne porte pas l'adresse utilisée pour joindre le hub"
                }
                C::Expired | C::ExpiredContext { .. } => "il est expiré",
                C::NotValidYet | C::NotValidYetContext { .. } => {
                    "il n'est pas encore valable (horloge de la station ?)"
                }
                _ => "il est invalide",
            };
            return Some(format!(
                "certificat du hub refusé : {reason}. Aucune donnée ni jeton n'a été envoyé ; \
                 si le hub a changé d'autorité, refaire l'appairage"
            ));
        }
        next = match cur
            .downcast_ref::<std::io::Error>()
            .and_then(|io| io.get_ref())
        {
            Some(inner) => Some(inner),
            None => cur.source(),
        };
    }
    None
}

/// Erreur de transport d'une requête au hub : `certificate` (certificat refusé) ou `network`.
/// Sans l'URL : reqwest l'inclut, et elle ne doit pas finir dans l'interface.
fn transport_error(e: reqwest::Error) -> (&'static str, String) {
    match certificate_refusal(&e) {
        Some(reason) => ("certificate", reason),
        None => ("network", e.without_url().to_string()),
    }
}

/// Local memory budget for a JSON API reply, including chunked responses.
const MAX_JSON_RESPONSE_BYTES: usize = 4 * 1024 * 1024;

async fn bounded_response(
    mut response: reqwest::Response,
    limit: usize,
) -> std::result::Result<Vec<u8>, &'static str> {
    if response.content_length().is_some_and(|n| n > limit as u64) {
        return Err("response_too_large");
    }
    let mut bytes = Vec::new();
    while let Some(chunk) = response.chunk().await.map_err(|_| "response_incomplete")? {
        if chunk.len() > limit.saturating_sub(bytes.len()) {
            return Err("response_too_large");
        }
        bytes.extend_from_slice(&chunk);
    }
    Ok(bytes)
}

impl Client {
    /// Hub-provided resource paths may never change the destination of the Bearer token.
    pub(crate) fn resource_url(&self, path: &str) -> std::result::Result<reqwest::Url, String> {
        if !path.starts_with('/')
            || path.starts_with("//")
            || path
                .chars()
                .any(|c| c.is_control() || c.is_whitespace() || c == '\\')
        {
            return Err("chemin de ressource Hub invalide".into());
        }
        let base = reqwest::Url::parse(&self.base).map_err(|_| "origine Hub invalide")?;
        let url = base
            .join(path)
            .map_err(|_| "chemin de ressource Hub invalide")?;
        if url.origin() != base.origin()
            || url.fragment().is_some()
            || !url.username().is_empty()
            || url.password().is_some()
        {
            return Err("ressource hors de l'origine Hub autorisée".into());
        }
        Ok(url)
    }

    pub fn new(cfg: &HubConfig, base_dir: &Path) -> Result<Self> {
        let (tls, base) = check_url(&cfg.url)?;
        let resolve = |p: &PathBuf| {
            if p.is_absolute() {
                p.clone()
            } else {
                base_dir.join(p)
            }
        };
        // `Secret::load` résout lui-même le chemin par rapport au dossier de la configuration.
        let token = crate::config::Secret {
            password_file: Some(cfg.token_file.clone()),
            password_env: None,
        }
        .load(base_dir)?
        .unwrap_or_default();
        if !token.starts_with("st1.") || token.split('.').count() != 3 {
            bail!("jeton du hub : forme st1.<identifiant>.<secret> attendue");
        }
        let mut b = reqwest::Client::builder()
            .user_agent(concat!("RtkcStation/", env!("CARGO_PKG_VERSION")))
            .connect_timeout(Duration::from_secs(10))
            .no_proxy()
            // Une connexion neuve par requête, comme la Station C23 (`st_http_request`). Une
            // connexion gardée ouverte vers un hub coupé puis relancé (tunnel tombé, redémarrage)
            // était réutilisée et rendait « connection reset » ; rejouer la requête aurait pu
            // l'envoyer deux fois. Sans connexion gardée, rien n'est à rejouer.
            .pool_max_idle_per_host(0)
            .redirect(reqwest::redirect::Policy::none())
            .https_only(tls)
            .use_rustls_tls()
            .tls_built_in_root_certs(false);
        if tls {
            let ca = cfg
                .ca_file
                .as_ref()
                .ok_or_else(|| anyhow::anyhow!("hub en HTTPS : ca_file (AC du hub) obligatoire"))?;
            let pem = std::fs::read(resolve(ca)).context("lecture de l'AC du hub")?;
            let certificates =
                reqwest::Certificate::from_pem_bundle(&pem).context("AC du hub illisible")?;
            if certificates.is_empty() {
                bail!("AC du hub : aucun certificat PEM");
            }
            for cert in certificates {
                b = b.add_root_certificate(cert);
            }
        }
        Ok(Self {
            http: b.build()?,
            base,
            token,
        })
    }

    async fn call(
        &self,
        method: reqwest::Method,
        path: &str,
        body: Option<&Value>,
        headers: &[(&str, String)],
        timeout: Duration,
    ) -> std::result::Result<(u16, Value), CallError> {
        let method_name = method.to_string();
        let url = self.resource_url(path).map_err(|message| CallError {
            http: None,
            code: "invalid_resource_url".into(),
            message,
            retryable: false,
            retry_after_s: None,
            body: Value::Null,
        })?;
        let mut rq = self
            .http
            .request(method, url)
            .bearer_auth(&self.token)
            .header("Accept", "application/json")
            .timeout(timeout);
        for (k, v) in headers {
            rq = rq.header(*k, v);
        }
        let mut sent = 0;
        if let Some(b) = body {
            sent = b.to_string().len();
            rq = rq.json(b);
        }
        let started = std::time::Instant::now();
        let r = match rq.send().await {
            Ok(r) => r,
            Err(e) => {
                let (code, msg) = transport_error(e);
                note_exchange(
                    &self.base,
                    &self.token,
                    &method_name,
                    path,
                    sent,
                    started,
                    None,
                    Some(code),
                    &msg,
                );
                return Err(CallError {
                    http: None,
                    code: code.into(),
                    message: msg,
                    retryable: true,
                    retry_after_s: None,
                    body: Value::Null,
                });
            }
        };
        let status = r.status().as_u16();
        let retry_hdr = r
            .headers()
            .get("retry-after")
            .and_then(|v| v.to_str().ok())
            .and_then(|v| v.parse::<u64>().ok());
        let bytes = bounded_response(r, MAX_JSON_RESPONSE_BYTES)
            .await
            .map_err(|code| {
                note_exchange(
                    &self.base,
                    &self.token,
                    &method_name,
                    path,
                    sent,
                    started,
                    Some(status),
                    Some(code),
                    "réponse du hub refusée",
                );
                CallError {
                    http: Some(status),
                    code: code.into(),
                    message: "réponse du hub trop grande ou incomplète".into(),
                    retryable: code == "response_incomplete",
                    retry_after_s: retry_hdr,
                    body: Value::Null,
                }
            })?;
        let parsed = if status == 204 && bytes.is_empty() {
            Ok(Value::Null)
        } else {
            serde_json::from_slice::<Value>(&bytes)
        };
        if parsed.is_err() && (200..300).contains(&status) {
            note_exchange(
                &self.base,
                &self.token,
                &method_name,
                path,
                sent,
                started,
                Some(status),
                Some("invalid_json"),
                "réponse JSON invalide",
            );
            return Err(CallError {
                http: Some(status),
                code: "invalid_json".into(),
                message: "réponse JSON du hub invalide".into(),
                retryable: false,
                retry_after_s: None,
                body: Value::Null,
            });
        }
        let text = String::from_utf8_lossy(&bytes);
        let v = parsed.unwrap_or(Value::Null);
        note_exchange(
            &self.base,
            &self.token,
            &method_name,
            path,
            sent,
            started,
            Some(status),
            v["code"].as_str(),
            &text,
        );
        if (200..300).contains(&status) {
            return Ok((status, v));
        }
        // Ne jamais transmettre un écho du jeton aux journaux, à l'état ou aux
        // ressources indisponibles. Les réponses 2xx restent intactes.
        let mut v = v;
        redact_exchange(&mut v, &self.token);
        Err(CallError {
            http: Some(status),
            code: v["code"].as_str().unwrap_or("http_error").to_string(),
            message: v["error"]
                .as_str()
                .map(str::to_string)
                .unwrap_or_else(|| format!("réponse {status} sans corps JSON")),
            retryable: v["retryable"]
                .as_bool()
                .unwrap_or(status >= 500 || status == 429),
            retry_after_s: v["retry_after_s"].as_u64().or(retry_hdr),
            body: v,
        })
    }

    pub async fn get(&self, path: &str) -> std::result::Result<Value, CallError> {
        self.call(
            reqwest::Method::GET,
            path,
            None,
            &[],
            Duration::from_secs(15),
        )
        .await
        .map(|(_, v)| v)
    }

    /// `POST` JSON sans idempotence (rapports de mise à jour, contrat 17).
    pub async fn post_json(
        &self,
        path: &str,
        body: &Value,
    ) -> std::result::Result<Value, CallError> {
        self.call(
            reqwest::Method::POST,
            path,
            Some(body),
            &[],
            Duration::from_secs(20),
        )
        .await
        .map(|(_, v)| v)
    }

    /// `POST` JSON idempotent (document 6) : clé durable fournie par l’appelant, `If-Match` sur la génération
    /// de source. Déclaration de changement de référence (document 9).
    pub async fn post_idempotent(
        &self,
        path: &str,
        body: &Value,
        source_generation: i64,
        key: uuid::Uuid,
    ) -> std::result::Result<Value, CallError> {
        self.call(
            reqwest::Method::POST,
            path,
            Some(body),
            &[
                ("Idempotency-Key", key.to_string()),
                ("If-Match", format!("\"{source_generation}\"")),
            ],
            Duration::from_secs(20),
        )
        .await
        .map(|(_, v)| v)
    }

    /// Téléchargement d'un binaire (contrat 17), repris à partir de `from` octets (`Range`).
    pub async fn get_bytes(
        &self,
        path: &str,
        from: u64,
        expected: u64,
    ) -> std::result::Result<(u16, Vec<u8>), String> {
        if expected == 0 || expected > crate::update::MAX_BINARY_BYTES || from >= expected {
            return Err("taille ou position de téléchargement invalide".into());
        }
        let url = self.resource_url(path)?;
        let mut rq = self
            .http
            .get(url)
            .bearer_auth(&self.token)
            .timeout(Duration::from_secs(600));
        if from > 0 {
            rq = rq.header("Range", format!("bytes={from}-"));
        }
        let started = std::time::Instant::now();
        let r = match rq.send().await {
            Ok(r) => r,
            Err(e) => {
                let (code, msg) = transport_error(e);
                note_exchange(
                    &self.base,
                    &self.token,
                    "GET",
                    path,
                    0,
                    started,
                    None,
                    Some(code),
                    &msg,
                );
                return Err(msg);
            }
        };
        let status = r.status().as_u16();
        if !matches!(status, 200 | 206) {
            note_exchange(
                &self.base,
                &self.token,
                "GET",
                path,
                0,
                started,
                Some(status),
                None,
                "",
            );
            return Err(format!("réponse {status}"));
        }
        let range_length = if status == 206 {
            Some(binary_range_length(
                r.headers()
                    .get("Content-Range")
                    .and_then(|v| v.to_str().ok()),
                from,
                expected,
            )?)
        } else {
            None
        };
        let limit = range_length.unwrap_or(expected) as usize;
        let b = bounded_response(r, limit).await.map_err(str::to_string)?;
        if range_length.is_some_and(|length| b.len() as u64 != length) {
            return Err("corps différent de Content-Range".into());
        }
        note_exchange(
            &self.base,
            &self.token,
            "GET",
            path,
            0,
            started,
            Some(status),
            None,
            &format!("(binaire, {} octets depuis l'octet {from})", b.len()),
        );
        Ok((status, b))
    }
}

fn binary_range_length(
    value: Option<&str>,
    from: u64,
    expected: u64,
) -> std::result::Result<u64, String> {
    let parse = || -> Option<u64> {
        let (range, total) = value?.strip_prefix("bytes ")?.split_once('/')?;
        let (start, end) = range.split_once('-')?;
        let (start, end, total) = (
            start.parse::<u64>().ok()?,
            end.parse::<u64>().ok()?,
            total.parse::<u64>().ok()?,
        );
        (start == from && start <= end && end < total && total == expected).then(|| end - start + 1)
    };
    parse().ok_or_else(|| "Content-Range incohérent avec le téléchargement".into())
}

/// Ressources facultatives : une station hors du tunnel WireGuard du hub (`vpn_required`, contrat
/// 17) ou dont le jeton n'a pas la portée (`scope_missing`) les voit refusées en 403 ; ce refus ne
/// doit pas arrêter la liaison (lectures, événements, télémétrie). Rend le corps à garder.
pub fn optional_unavailable(name: &str, e: &CallError) -> Option<Value> {
    if name == "fleet_context" && matches!(e.http, Some(403) | Some(404)) {
        return Some(json!({ "unavailable": e.code, "message": e.message }));
    }
    if !matches!(name, "update" | "receiver_update") || e.http != Some(403) {
        return None;
    }
    if !matches!(e.code.as_str(), "vpn_required" | "scope_missing") {
        return None;
    }
    Some(json!({ "unavailable": e.code, "message": e.message }))
}

/// Délai d'attente après une erreur (document 7, côté client de l'API).
pub fn retry_delay(e: &CallError, attempts: u32, jitter: f64) -> Option<Duration> {
    if matches!(e.http, Some(401) | Some(403)) {
        // Jeton refusé, révoqué ou hors portée : on arrête et on signale ; essai toutes les 10 min.
        return Some(Duration::from_secs(600));
    }
    if !e.retryable {
        return None;
    }
    let exp = (2.0 * 2f64.powi(attempts.min(16) as i32)).min(300.0) * jitter.clamp(0.5, 1.0);
    let min = e.retry_after_s.unwrap_or(0) as f64;
    Some(Duration::from_secs_f64(exp.max(min).max(2.0)))
}

/// État de la liaison après une erreur suivie d'un nouvel essai : `refused` (jeton refusé),
/// `error` (certificat du hub refusé : ce n'est pas une panne passagère, le propriétaire doit le
/// voir), `ok` si le hub a répondu et accepté le jeton mais n'a pas encore analysé le flux de
/// cette base (`409 no_observation` : la liaison marche, la lecture reviendra), sinon `retry`
/// (hub injoignable, tunnel coupé : reprise automatique).
pub fn link_state(e: &CallError) -> &'static str {
    if matches!(e.http, Some(401) | Some(403)) {
        "refused"
    } else if e.code == "certificate" {
        "error"
    } else if e.http == Some(409) && e.code == "no_observation" {
        "ok"
    } else {
        "retry"
    }
}

/// Fait vivre la liaison avec le hub. Ne rend jamais la main.
#[allow(clippy::too_many_arguments)]
pub async fn run(
    cfg: HubConfig,
    base_dir: PathBuf,
    shared: Arc<Shared>,
    st: HubHandle,
    edition: crate::Edition,
    reports: Option<tokio::sync::mpsc::Receiver<crate::reports::Report>>,
    metadata: Option<Value>,
    updater: bool,
    config_path: PathBuf,
    config_fingerprint: String,
) {
    st.recover().metadata_state = match (&metadata, cfg.metadata) {
        (_, false) => "disabled",
        (None, true) => "none",
        (Some(_), true) => "pending",
    };
    let metadata = metadata.filter(|_| cfg.metadata);
    let mut metadata_sent: Option<String> = None;
    let client = match Client::new(&cfg, &base_dir) {
        Ok(c) => Arc::new(c),
        Err(e) => {
            let mut s = st.recover();
            s.state = "error";
            s.last_error = Some(format!("{e:#}"));
            return;
        }
    };
    let pipeline_idx = cfg
        .pipeline
        .as_ref()
        .and_then(|id| shared.pipelines.iter().position(|p| &p.recover().id == id))
        .unwrap_or(0);
    if cfg.events {
        // Un curseur par liaison : `hub-events.json` (première ou seule), sinon suffixé du récepteur.
        let first = shared.pipelines.first().map(|f| f.recover().id.clone());
        let cursor = match &cfg.pipeline {
            Some(p) if Some(p) != first.as_ref() => base_dir.join(format!("hub-events-{p}.json")),
            _ => base_dir.join(CURSOR_FILE),
        };
        tokio::spawn(events_loop(client.clone(), cursor, st.clone()));
    } else {
        st.recover().events_state = "disabled";
    }
    if updater && cfg.update {
        // Les versions vont dans STATION_BASE_DIR (/var/lib/rtkc-station sous systemd),
        // sinon à côté de la configuration.
        let upd_dir = std::env::var_os("STATION_BASE_DIR")
            .map(PathBuf::from)
            .unwrap_or_else(|| base_dir.clone());
        tokio::spawn(crate::update::run(
            client.clone(),
            upd_dir,
            shared.clone(),
            st.clone(),
            edition,
            cfg.update_min_uptime_s,
            cfg.update_signing_key.clone(),
        ));
    } else {
        st.recover().update = json!({ "state": "disabled" });
    }
    match (cfg.receiver_updates, cfg.receiver_target.clone()) {
        (true, Some(target)) => {
            let pipeline = shared
                .pipelines
                .get(pipeline_idx)
                .map(|p| p.recover().id.clone())
                .unwrap_or_default();
            tokio::spawn(crate::receiver_job::run(
                client.clone(),
                crate::receiver_job::state_dir(&base_dir),
                st.clone(),
                pipeline,
                cfg.url.clone(),
                target,
                cfg.receiver_baud.unwrap_or(115_200),
                cfg.update_signing_key.clone(),
            ));
        }
        (true, None) => {
            st.recover().receiver_update = json!({ "state": "disabled",
                "reason": "aucun port du récepteur : entrée série ou receiver_target" });
        }
        (false, _) => {
            st.recover().receiver_update = json!({ "state": "disabled" });
        }
    }
    if let Some(rx) = reports {
        let software = match edition {
            crate::Edition::Station => "rtkc-station",
            crate::Edition::Master => "rtkc-station-master",
        };
        tokio::spawn(reports_loop(client.clone(), rx, st.clone(), software));
    }
    let mut next_due: BTreeMap<&'static str, i64> = BTreeMap::new();
    let mut next_telemetry = now_ms() + 15_000;
    let mut attempts = 0u32;
    let mut have_meta = false;
    loop {
        tokio::time::sleep(MIN_GAP).await;
        let now = now_ms();
        // Resynchronisation (document 11) : toutes les ressources sont relues au plus tôt.
        {
            let mut s = st.recover();
            if s.resync {
                s.resync = false;
                next_due.clear();
                have_meta = false;
            }
        }
        if let Some(t) = st.recover().next_try_ms {
            if now < t {
                continue;
            }
        }
        // Une seule requête par tour : la plus en retard.
        let job: Option<(&'static str, &'static str)> = if !have_meta {
            Some(("meta", "/api/v1/meta"))
        } else {
            CADENCES
                .iter()
                .filter(|(n, _, _)| *n != "receiver_update" || cfg.receiver_updates)
                .filter(|(n, _, _)| *n != "fleet_context" || hub_has(&st, "fleet_context"))
                .filter(|(n, _, _)| next_due.get(n).copied().unwrap_or(0) <= now)
                .min_by_key(|(n, _, _)| next_due.get(n).copied().unwrap_or(0))
                .map(|(n, p, _)| (*n, *p))
        };
        let result = if let Some((name, path)) = job {
            let r = match client.get(path).await {
                // Ressource facultative refusée pour cette station (hors tunnel, portée absente) :
                // notée comme indisponible, sans toucher à l'état de la liaison.
                Err(e) if optional_unavailable(name, &e).is_some() => {
                    Ok(optional_unavailable(name, &e).unwrap_or_default())
                }
                r => r,
            };
            if let Ok(v) = &r {
                if name == "meta" && cfg.update_signing_key.is_some() {
                    if let Some(chain) = v.get("update_key_rotations") {
                        match crate::key_rotation_state::advance(
                            &cfg,
                            chain,
                            horodate::Horodate::now(),
                        ) {
                            Ok(Some(_)) => {
                                if let Some(permit) = crate::settings::WritePermit::acquire() {
                                    let state = crate::receiver_job::state_dir(&base_dir);
                                    // Pending work must finish under its original trust configuration.
                                    let pending = [
                                        state.join("bin/pending.json"),
                                        state.join("bin/rollback.json"),
                                        state.join("receiver/job.json"),
                                    ];
                                    let clear = pending.iter().all(|p| matches!(std::fs::symlink_metadata(p), Err(e) if e.kind() == std::io::ErrorKind::NotFound));
                                    if clear {
                                        let change = crate::settings::Change::HubRotate {
                                            pipeline: cfg.pipeline.clone(),
                                            expected_config: config_fingerprint.clone(),
                                            chain: chain.clone(),
                                        };
                                        match crate::settings::rewrite(
                                            &config_path,
                                            edition,
                                            &change,
                                        ) {
                                            Ok(_) => {
                                                permit.commit();
                                                tracing::info!("rotation de clé vérifiée et enregistrée ; redémarrage requis");
                                                crate::lifecycle::exit(76, "demande du hub");
                                            }
                                            Err(e) => {
                                                tracing::warn!("rotation de clé refusée : {e}")
                                            }
                                        }
                                    }
                                }
                            }
                            Ok(None) => {}
                            Err(e) => tracing::warn!("chaîne de rotation refusée : {e}"),
                        }
                    }
                }
                let cadence = CADENCES
                    .iter()
                    .find(|(n, _, _)| *n == name)
                    .map(|c| c.2)
                    .unwrap_or(3600);
                next_due.insert(name, now + cadence as i64 * 1000);
                have_meta = true;
                let mut s = st.recover();
                if let Some(id) = v["hub_instance_id"].as_str() {
                    s.hub_instance_id = Some(id.to_string());
                }
                s.resources.insert(
                    name,
                    Resource {
                        fetched_ms: now,
                        stale_after_s: v["stale_after_s"].as_u64(),
                        body: v.clone(),
                    },
                );
            }
            r.map(|_| ())
        } else if let Some(doc) = metadata
            .as_ref()
            .map(|d| gate_metadata(d, &st))
            .filter(|d| {
                metadata_sent.as_deref() != Some(&d.to_string())
                    && st.recover().metadata_state != "refused"
                    && source_generation(&st).is_some()
            })
        {
            let doc = &doc;
            let r = send_metadata(&client, doc, &st).await;
            if r.is_ok() {
                metadata_sent = Some(doc.to_string());
            }
            r
        } else if cfg.telemetry && now >= next_telemetry {
            next_telemetry = now + TELEMETRY_EVERY_S as i64 * 1000;
            send_telemetry(&client, &shared, pipeline_idx, &st).await
        } else {
            continue;
        };
        let mut s = st.recover();
        s.requests += 1;
        match result {
            Ok(()) => {
                attempts = 0;
                s.state = "ok";
                s.last_error = None;
                s.last_error_code = None;
                s.next_try_ms = None;
            }
            Err(e) => {
                tracing::warn!("hub : {e}");
                s.last_error = Some(e.to_string());
                s.last_error_code = Some(e.code.clone());
                match retry_delay(&e, attempts, crate::backoff::jitter()) {
                    Some(d) => {
                        attempts += 1;
                        s.state = link_state(&e);
                        let retry_at = now + d.as_millis() as i64;
                        s.next_try_ms = Some(retry_at);
                        // Conserver le recul global, mais dater aussi la ressource refusée :
                        // sinon status (409 sans QC) reste à échéance zéro et affame
                        // generations et les autres lectures après chaque attente.
                        if let Some((name, _)) = job {
                            next_due.insert(name, retry_at);
                        }
                    }
                    None => {
                        // Non rejouable : on ne répète pas cette requête avant sa prochaine échéance.
                        s.state = "error";
                        if let Some((name, _)) = job {
                            next_due.insert(name, now + 600_000);
                        }
                    }
                }
            }
        }
    }
}

#[derive(Serialize, Deserialize, Default)]
struct Cursor {
    hub_instance_id: Option<String>,
    after: i64,
}

fn load_cursor(path: &Path) -> Cursor {
    load_cursor_checked(path).unwrap_or_default()
}

fn load_cursor_checked(path: &Path) -> Option<Cursor> {
    use std::io::Read;
    const MAX_CURSOR_BYTES: u64 = 1024;
    let mut options = std::fs::OpenOptions::new();
    options.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        // A FIFO must not block startup; a link must not select another file.
        options.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let file = options.open(path).ok()?;
    if !file.metadata().ok()?.is_file() {
        return None;
    }
    let mut bytes = Vec::new();
    file.take(MAX_CURSOR_BYTES + 1)
        .read_to_end(&mut bytes)
        .ok()?;
    if bytes.len() as u64 > MAX_CURSOR_BYTES {
        return None;
    }
    let cursor: Cursor = serde_json::from_slice(&bytes).ok()?;
    if cursor.after < 0
        || !matches!(cursor.hub_instance_id.as_deref(), Some(s) if !s.is_empty() && s.len() <= 128)
    {
        return None;
    }
    Some(cursor)
}

fn save_cursor(path: &Path, c: &Cursor) -> Result<()> {
    use std::io::Write;
    let bytes = serde_json::to_vec(c)?;
    let tmp = path.with_extension(format!("{}.tmp", uuid::Uuid::new_v4()));
    let mut options = std::fs::OpenOptions::new();
    options.write(true).create_new(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        options.mode(0o600);
    }
    let mut file = options.open(&tmp)?;
    let result = (|| -> Result<()> {
        file.write_all(&bytes)?;
        file.sync_all()?;
        std::fs::rename(&tmp, path)?;
        #[cfg(unix)]
        std::fs::File::open(path.parent().context("cursor parent missing")?)?.sync_all()?;
        Ok(())
    })();
    if result.is_err() {
        let _ = std::fs::remove_file(&tmp);
    }
    result
}

async fn persist_cursor(path: &Path, cur: &mut Cursor, next: Cursor, st: &HubHandle) -> bool {
    if save_cursor(path, &next).is_err() {
        tracing::warn!("hub : curseur non enregistré, progression suspendue");
        {
            let mut state = st.recover();
            state.events_state = "error";
            state.resync = true;
        }
        tokio::time::sleep(Duration::from_secs(5)).await;
        return false;
    }
    *cur = next;
    true
}

fn resync_cursor(v: &Value) -> Option<Cursor> {
    let oldest = v["oldest_available_seq"].as_i64()?;
    let last = v["last_seq"].as_i64()?;
    let instance = v["hub_instance_id"].as_str()?;
    if oldest < 1
        || last < 0
        || oldest > last.saturating_add(1)
        || instance.is_empty()
        || instance.len() > 128
    {
        return None;
    }
    Some(Cursor {
        hub_instance_id: Some(instance.to_owned()),
        after: oldest - 1,
    })
}

/// Contract 11: a page may advance only over a contiguous list actually received.
fn validate_event_page(v: &Value, after: i64) -> std::result::Result<i64, &'static str> {
    if after < 0
        || !v["hub_instance_id"]
            .as_str()
            .is_some_and(|s| !s.is_empty() && s.len() <= 128)
    {
        return Err("instance ou curseur absent/invalide");
    }
    let oldest = v["oldest_available_seq"]
        .as_i64()
        .ok_or("borne ancienne absente")?;
    let last = v["last_seq"].as_i64().ok_or("borne récente absente")?;
    let next = v["next_after"].as_i64().ok_or("curseur suivant absent")?;
    if oldest < 1 || last < after || oldest > last.saturating_add(1) || after < oldest - 1 {
        return Err("bornes de rétention incohérentes");
    }
    let events = v["events"].as_array().ok_or("liste d'événements absente")?;
    if events.len() > 256 {
        return Err("page d'événements trop grande");
    }
    let mut expected = after;
    for event in events {
        expected = expected.checked_add(1).ok_or("séquence hors limites")?;
        if event["seq"].as_i64() != Some(expected) || !event["type"].is_string() {
            return Err("séquence d'événements discontinue");
        }
    }
    if next != expected || next > last || (events.is_empty() && next != last) {
        return Err("curseur sans événements correspondants");
    }
    Ok(next)
}

/// Lecture longue des événements (document 11). Curseur gardé avec l'instance du hub à laquelle il
/// se rapporte ; `410 events_expired`, `409 cursor_ahead` ou nouvelle instance : resynchronisation
/// explicite (ressources relues, curseur repris du plus ancien événement disponible).
async fn events_loop(client: Arc<Client>, cursor: PathBuf, st: HubHandle) {
    let path = cursor;
    let mut cur = load_cursor(&path);
    if cur.hub_instance_id.is_none() {
        cur.after = 0;
    }
    let mut attempts = 0u32;
    st.recover().event_cursor = cur.after;
    loop {
        let r = client
            .call(
                reqwest::Method::GET,
                &format!("/api/v1/station/events?after={}&wait_s=30", cur.after),
                None,
                &[],
                Duration::from_secs(45),
            )
            .await;
        match r {
            Ok((_, v)) => {
                attempts = 0;
                let next = match validate_event_page(&v, cur.after) {
                    Ok(next) => next,
                    Err(reason) => {
                        tracing::warn!(
                            "hub : page d'événements refusée ({reason}), curseur conservé"
                        );
                        {
                            let mut state = st.recover();
                            state.events_state = "error";
                            state.resync = true;
                        }
                        tokio::time::sleep(Duration::from_secs(5)).await;
                        continue;
                    }
                };
                let inst = v["hub_instance_id"]
                    .as_str()
                    .filter(|s| !s.is_empty() && s.len() <= 128)
                    .map(str::to_string);
                if cur.hub_instance_id.is_some() && inst.is_some() && cur.hub_instance_id != inst {
                    // Autre instance du hub : le curseur ne vaut plus rien.
                    tracing::warn!("hub : nouvelle instance, événements relus depuis le début");
                    let candidate = Cursor {
                        hub_instance_id: inst,
                        after: 0,
                    };
                    if !persist_cursor(&path, &mut cur, candidate, &st).await {
                        continue;
                    }
                    let mut s = st.recover();
                    s.resync = true;
                    s.events.clear();
                    s.event_cursor = 0;
                    continue;
                }
                let events = v["events"].as_array().cloned().unwrap_or_default();
                if next != cur.after || cur.hub_instance_id != inst || !events.is_empty() {
                    let candidate = Cursor {
                        hub_instance_id: inst,
                        after: next,
                    };
                    if !persist_cursor(&path, &mut cur, candidate, &st).await {
                        continue;
                    }
                }
                let mut s = st.recover();
                s.events_state = "ok";
                s.event_cursor = cur.after;
                for e in events {
                    // Un changement qui touche ce que la station affiche : relecture au plus tôt.
                    if matches!(
                        e["type"].as_str(),
                        Some(
                            "state_changed"
                                | "reference_changed"
                                | "position_verdict"
                                | "advice_changed"
                                | "update_planned"
                                | "receiver_update_planned"
                        )
                    ) {
                        s.resync = true;
                    }
                    s.events.push(e);
                }
                let n = s.events.len();
                if n > EVENTS_KEPT {
                    s.events.drain(..n - EVENTS_KEPT);
                }
            }
            Err(e) if e.code == "events_expired" || e.code == "cursor_ahead" => {
                let Some(resynced) = resync_cursor(&e.body) else {
                    tracing::warn!("hub : bornes de resynchronisation invalides, curseur conservé");
                    {
                        let mut state = st.recover();
                        state.events_state = "error";
                        state.resync = true;
                    }
                    tokio::time::sleep(Duration::from_secs(5)).await;
                    continue;
                };
                tracing::warn!(
                    "hub : événements {} ({}) : resynchronisation",
                    e.code,
                    e.message
                );
                if !persist_cursor(&path, &mut cur, resynced, &st).await {
                    continue;
                }
                let mut s = st.recover();
                s.resync = true;
                s.events_state = "resync";
                s.event_cursor = cur.after;
            }
            Err(e) => {
                let d = retry_delay(&e, attempts, crate::backoff::jitter())
                    .unwrap_or(Duration::from_secs(600));
                attempts += 1;
                {
                    let mut s = st.recover();
                    s.events_state = if matches!(e.http, Some(401) | Some(403)) {
                        "refused"
                    } else {
                        "retry"
                    };
                }
                tokio::time::sleep(d).await;
            }
        }
    }
}

/// Envoi des rapports d'erreur (document 15) : une fois par empreinte et par heure, 30 au plus.
async fn reports_loop(
    client: Arc<Client>,
    mut rx: tokio::sync::mpsc::Receiver<crate::reports::Report>,
    st: HubHandle,
    software: &'static str,
) {
    let mut filter = crate::reports::HourFilter::default();
    while let Some(r) = rx.recv().await {
        let fp = crate::reports::fingerprint(&r.code, &r.message);
        if !filter.admit(now_ms(), &fp) {
            st.recover().reports_dropped += 1;
            continue;
        }
        let body = crate::reports::body(&r, software);
        let res = client
            .call(
                reqwest::Method::POST,
                "/api/v1/reports",
                Some(&body),
                &[],
                Duration::from_secs(15),
            )
            .await;
        let mut s = st.recover();
        match res {
            Ok(_) => s.reports_sent += 1,
            // Hub injoignable ou refus : le rapport est abandonné (jamais rejoué en boucle).
            Err(_) => s.reports_dropped += 1,
        }
    }
}

mod telemetry;
pub use telemetry::telemetry_body;
use telemetry::{send_metadata, send_telemetry, source_generation};

#[cfg(test)]
mod tests_optional;

#[cfg(test)]
mod tests;

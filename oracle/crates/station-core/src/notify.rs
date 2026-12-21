//! Alertes envoyées (`[notify]`, audit concurrence du 5/11) : ce que Trimble fait par courriel et
//! Septentrio par SNMP, la station le fait vers le téléphone du propriétaire, sans serveur de
//! courriel : **ntfy** (sujet, jeton facultatif), **webhook** JSON (Home Assistant, n8n, Zabbix…)
//! **Telegram** (robot) et **courriel** (SMTP de votre fournisseur ou relais local, ajouté le 6/11).
//! Envoyé : levée, changement de niveau et résolution des alertes de
//! surveillance (`monitor`), redémarrage ou extinction demandés depuis la page, démarrage de la
//! station (niveau `info`), et l'essai depuis la page (toujours envoyé).
//!
//! Les jetons sont dans `secrets/` (0600), jamais dans `station.toml` ni dans une URL ; une URL
//! avec identifiants (`https://u:p@…`) est refusée. Les envois passent par une file : la
//! surveillance ne bloque jamais sur le réseau. Un silence (`quiet_s`, 5 min) évite la rafale
//! quand une alerte bat (levée, résolue, levée…) ; l'essai n'y est pas soumis. Journal
//! `notifications.jsonl` (sans secret) ; le dernier envoi et la dernière erreur sont montrés dans
//! la page.

use crate::sync::Recover;
use std::collections::{HashMap, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::{LazyLock, Mutex};
use std::time::{Duration, Instant};

use anyhow::{bail, Context, Result};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};

pub const JOURNAL_FILE: &str = "notifications.jsonl";
const QUEUE_MAX: usize = 100;
const TIMEOUT: Duration = Duration::from_secs(20);
/// Audit ST-12 : durée totale d'un envoi de courriel (connexion, échange, fermeture). Le délai de
/// `lettre` ne borne pas l'échange : un serveur muet, ou qui répond au compte-gouttes sans jamais
/// finir, bloquait l'envoi et toute la file des alertes derrière lui.
#[cfg(not(test))]
const MAIL_TOTAL: Duration = Duration::from_secs(60);
#[cfg(test)]
const MAIL_TOTAL: Duration = Duration::from_secs(2);

#[derive(Debug, Clone, Deserialize, Serialize, PartialEq)]
#[serde(deny_unknown_fields)]
pub struct NotifyConfig {
    /// URL du sujet ntfy (`https://ntfy.sh/ma-station`, ou un serveur ntfy du réseau local).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub ntfy: Option<String>,
    /// Jeton d'accès ntfy (`tk_…`), facultatif : fichier dans `secrets/`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub ntfy_token_file: Option<PathBuf>,
    /// Webhook : POST JSON `{station, event, key, level, message, at_utc}`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub webhook: Option<String>,
    /// Jeton `Authorization: Bearer` du webhook, facultatif : fichier dans `secrets/`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub webhook_token_file: Option<PathBuf>,
    /// Telegram : identifiant de la conversation (nombre, négatif pour un groupe).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub telegram_chat_id: Option<String>,
    /// Jeton du robot Telegram (`123456:ABC…`) : fichier dans `secrets/`, obligatoire avec
    /// `telegram_chat_id`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub telegram_token_file: Option<PathBuf>,
    /// Courriel : destinataire(s), séparés par des virgules (trois au plus).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub email_to: Option<String>,
    /// Serveur SMTP : `smtps://hôte:465` (TLS), `smtp://hôte:587` (STARTTLS exigé) ; en clair
    /// seulement vers la machine elle-même (`smtp://127.0.0.1:25`, relais local). Sans identifiant
    /// dans l'URL.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub email_smtp: Option<String>,
    /// Compte SMTP (souvent l'adresse elle-même), facultatif.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub email_user: Option<String>,
    /// Mot de passe SMTP (mot de passe d'application) : fichier dans `secrets/`.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub email_password_file: Option<PathBuf>,
    /// Expéditeur ; défaut : le compte SMTP s'il est une adresse.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub email_from: Option<String>,
    /// Niveau minimal envoyé : `info`, `warning` (défaut) ou `critical`.
    #[serde(default = "warning")]
    pub min_level: String,
    /// Silence minimal entre deux envois pour une même alerte (s), 0 à 86 400 ; défaut 300.
    #[serde(default = "default_quiet")]
    pub quiet_s: u64,
    /// Envoyer aussi la résolution des alertes (défaut : oui).
    #[serde(default = "yes")]
    pub resolved: bool,
}

impl Default for NotifyConfig {
    fn default() -> Self {
        Self {
            ntfy: None,
            ntfy_token_file: None,
            webhook: None,
            webhook_token_file: None,
            telegram_chat_id: None,
            telegram_token_file: None,
            email_to: None,
            email_smtp: None,
            email_user: None,
            email_password_file: None,
            email_from: None,
            min_level: warning(),
            quiet_s: default_quiet(),
            resolved: true,
        }
    }
}

fn warning() -> String {
    "warning".into()
}
fn default_quiet() -> u64 {
    300
}
fn yes() -> bool {
    true
}

/// URL d'un canal : `http(s)://hôte[:port]/…`, sans identifiant, sans espace.
pub fn check_url(what: &str, u: &str) -> Result<()> {
    let rest = u
        .strip_prefix("https://")
        .or_else(|| u.strip_prefix("http://"))
        .with_context(|| format!("[notify] {what} : URL http(s) attendue"))?;
    let authority = rest.split('/').next().unwrap_or("");
    if authority.is_empty() || authority.contains('@') || u.contains(char::is_whitespace) {
        bail!("[notify] {what} : URL sans identifiant ni espace (le jeton va dans un fichier de secrets/)");
    }
    Ok(())
}

/// Chiffrement de la liaison SMTP.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SmtpTls {
    /// `smtps://` : TLS dès la connexion (465).
    Implicit,
    /// `smtp://` vers un serveur distant : STARTTLS exigé (587).
    StartTls,
    /// `smtp://` vers la machine elle-même : relais local, en clair.
    Local,
}

/// `smtps://hôte[:port]` ou `smtp://hôte[:port]` → (chiffrement, hôte, port).
pub fn parse_smtp(u: &str) -> Result<(SmtpTls, String, u16)> {
    let (tls, rest, default_port) = if let Some(r) = u.strip_prefix("smtps://") {
        (SmtpTls::Implicit, r, 465)
    } else if let Some(r) = u.strip_prefix("smtp://") {
        (SmtpTls::StartTls, r, 587)
    } else {
        bail!("[notify] email_smtp : smtps://hôte:465 ou smtp://hôte:587 attendu");
    };
    let authority = rest.trim_end_matches('/');
    if authority.is_empty()
        || authority.contains(['@', '/', ' '])
        || u.contains(char::is_whitespace)
    {
        bail!("[notify] email_smtp : serveur sans identifiant ni chemin (le mot de passe va dans un fichier de secrets/)");
    }
    let (host, port) = match authority.rsplit_once(':') {
        Some((h, p)) => (
            h.to_string(),
            p.parse::<u16>()
                .ok()
                .filter(|p| *p > 0)
                .context("[notify] email_smtp : port invalide")?,
        ),
        None => (authority.to_string(), default_port),
    };
    let local = matches!(host.as_str(), "127.0.0.1" | "localhost" | "[::1]");
    let tls = if tls == SmtpTls::StartTls && local {
        SmtpTls::Local
    } else {
        tls
    };
    Ok((tls, host.trim_matches(['[', ']']).to_string(), port))
}

fn looks_like_address(a: &str) -> bool {
    let a = a.trim();
    a.len() <= 254
        && !a.contains(char::is_whitespace)
        && a.split_once('@')
            .is_some_and(|(u, d)| !u.is_empty() && d.contains('.') && !d.starts_with('.'))
}

impl NotifyConfig {
    pub fn channels(&self) -> usize {
        usize::from(self.ntfy.is_some())
            + usize::from(self.webhook.is_some())
            + usize::from(self.telegram_chat_id.is_some())
            + usize::from(self.email_to.is_some())
    }

    /// Expéditeur des courriels : `email_from`, sinon le compte SMTP s'il est une adresse.
    pub fn email_sender(&self) -> Option<&str> {
        self.email_from
            .as_deref()
            .or(self.email_user.as_deref().filter(|u| looks_like_address(u)))
    }

    pub fn validate(&self) -> Result<()> {
        if self.channels() == 0 {
            bail!("[notify] : ntfy, webhook, telegram_chat_id ou email_to, au moins un canal");
        }
        if let Some(to) = &self.email_to {
            let list: Vec<&str> = to.split(',').map(str::trim).collect();
            if list.is_empty() || list.len() > 3 || !list.iter().all(|a| looks_like_address(a)) {
                bail!("[notify] email_to : une à trois adresses, séparées par des virgules");
            }
            let smtp = self
                .email_smtp
                .as_deref()
                .context("[notify] email_smtp : serveur SMTP requis avec email_to")?;
            let (tls, _, _) = parse_smtp(smtp)?;
            if self.email_sender().is_none() {
                bail!("[notify] email_from : adresse d'expéditeur requise (ou un compte SMTP qui en est une)");
            }
            if let Some(f) = &self.email_from {
                if !looks_like_address(f) {
                    bail!("[notify] email_from : adresse invalide");
                }
            }
            if self.email_password_file.is_some() && self.email_user.is_none() {
                bail!("[notify] email_user : compte SMTP requis avec un mot de passe");
            }
            if tls == SmtpTls::Local && self.email_password_file.is_some() {
                bail!("[notify] email_smtp : pas de mot de passe envoyé en clair, même vers un relais local");
            }
        }
        if let Some(u) = &self.ntfy {
            check_url("ntfy", u)?;
            if u.trim_end_matches('/').matches('/').count() < 3 {
                bail!("[notify] ntfy : URL du sujet attendue (https://ntfy.sh/mon-sujet)");
            }
        }
        if let Some(u) = &self.webhook {
            check_url("webhook", u)?;
        }
        if let Some(id) = &self.telegram_chat_id {
            if id.is_empty()
                || !id
                    .trim_start_matches('-')
                    .chars()
                    .all(|c| c.is_ascii_digit())
            {
                bail!("[notify] telegram_chat_id : nombre attendu (négatif pour un groupe)");
            }
            if self.telegram_token_file.is_none() {
                bail!(
                    "[notify] telegram_token_file : jeton du robot requis (fichier dans secrets/)"
                );
            }
        }
        if !matches!(self.min_level.as_str(), "info" | "warning" | "critical") {
            bail!("[notify] min_level : info, warning ou critical");
        }
        if self.quiet_s > 86_400 {
            bail!("[notify] quiet_s : 0 à 86 400 s");
        }
        Ok(())
    }
}

/// Un envoi en attente.
#[derive(Debug, Clone, Serialize)]
pub struct Note {
    /// `raised`, `changed`, `resolved`, `restart`, `power`, `start`, `test`.
    pub event: String,
    /// Clé de l'alerte (`temp`, `input:base`…), ou le nom de l'événement.
    pub key: String,
    /// `info`, `warning`, `critical` (une résolution garde le niveau de l'alerte).
    pub level: String,
    pub message: String,
    pub at_utc: String,
}

struct Queue {
    items: VecDeque<Note>,
    /// Alertes depuis le dernier envoi pour la même clé (silence).
    last: HashMap<String, Instant>,
    /// Pour la page : derniers envois (sans secret) et dernière erreur.
    sent: u64,
    failed: u64,
    last_sent: Option<Value>,
    last_error: Option<String>,
    journal_error: Option<String>,
    enabled: bool,
}

static Q: LazyLock<Mutex<Queue>> = LazyLock::new(|| {
    Mutex::new(Queue {
        items: VecDeque::new(),
        last: HashMap::new(),
        sent: 0,
        failed: 0,
        last_sent: None,
        last_error: None,
        journal_error: None,
        enabled: false,
    })
});
static WAKE: LazyLock<tokio::sync::Notify> = LazyLock::new(tokio::sync::Notify::new);

fn now_utc() -> String {
    horodate::Horodate::now().to_rfc3339_secs()
}

/// Dépose un envoi (sans bloquer) ; sans `[notify]`, rien n'est gardé.
pub fn publish(event: &str, key: &str, level: &str, message: impl Into<String>) {
    let mut q = Q.recover();
    if !q.enabled {
        return;
    }
    if q.items.len() >= QUEUE_MAX {
        q.items.pop_front();
    }
    q.items.push_back(Note {
        event: event.into(),
        key: key.into(),
        level: level.into(),
        message: message.into(),
        at_utc: now_utc(),
    });
    WAKE.notify_one();
}

/// Un événement d'alerte de la surveillance (`raised`, `changed`, `resolved`).
pub fn alert_event(e: &Value) {
    let (Some(ev), Some(key), Some(level), Some(msg)) = (
        e["event"].as_str(),
        e["key"].as_str(),
        e["level"].as_str(),
        e["message"].as_str(),
    ) else {
        return;
    };
    publish(ev, key, level, msg);
}

/// État pour la page : canaux (sans jeton), compteurs, dernier envoi, dernière erreur.
pub fn status(cfg: Option<&NotifyConfig>) -> Value {
    let q = Q.recover();
    json!({
        "enabled": q.enabled,
        "channels": cfg.map(|c| json!({
            "ntfy": c.ntfy, "ntfy_token": c.ntfy_token_file.is_some(),
            "webhook": c.webhook, "webhook_token": c.webhook_token_file.is_some(),
            "telegram_chat_id": c.telegram_chat_id, "telegram_token": c.telegram_token_file.is_some(),
            "email_to": c.email_to, "email_smtp": c.email_smtp, "email_user": c.email_user,
            "email_password": c.email_password_file.is_some(), "email_from": c.email_from,
            "min_level": c.min_level, "quiet_s": c.quiet_s, "resolved": c.resolved,
        })),
        "pending": q.items.len(),
        "sent": q.sent,
        "failed": q.failed,
        "last_sent": q.last_sent,
        "last_error": q.last_error,
        "journal_error": q.journal_error,
    })
}

fn rank(level: &str) -> u8 {
    match level {
        "critical" => 3,
        "warning" => 2,
        "info" => 1,
        _ => 0,
    }
}

/// Décide si un envoi part, selon le niveau minimal, les résolutions et le silence par clé.
/// `test` part toujours. Met à jour le silence.
fn admit(cfg: &NotifyConfig, q: &mut Queue, n: &Note, now: Instant) -> bool {
    if n.event == "test" {
        return true;
    }
    if rank(&n.level) < rank(&cfg.min_level) {
        return false;
    }
    if n.event == "resolved" && !cfg.resolved {
        return false;
    }
    let key = format!("{}:{}", n.key, n.event == "resolved");
    if cfg.quiet_s > 0 {
        if let Some(t) = q.last.get(&key) {
            if now.duration_since(*t) < Duration::from_secs(cfg.quiet_s) {
                return false;
            }
        }
    }
    q.last.insert(key, now);
    true
}

fn read_token(base: &Path, f: Option<&PathBuf>) -> Result<Option<String>> {
    let Some(f) = f else { return Ok(None) };
    let p = if f.is_absolute() {
        f.clone()
    } else {
        base.join(f)
    };
    let s = crate::config_file::read_secret(&p, 4096)
        .context("lecture du secret de notification refusée")?;
    Ok(Some(s.trim().to_string()))
}

/// Titre et corps lisibles.
fn texts(station: &str, n: &Note) -> (String, String) {
    let tag = match (n.event.as_str(), n.level.as_str()) {
        ("resolved", _) => "résolu",
        ("test", _) => "essai",
        (_, "critical") => "CRITIQUE",
        (_, "warning") => "attention",
        _ => "info",
    };
    (
        format!("Station de RTK Community {station}"),
        format!("[{tag}] {}", n.message),
    )
}

fn client() -> Result<reqwest::Client> {
    reqwest::Client::builder()
        .user_agent(concat!("RtkcStation/", env!("CARGO_PKG_VERSION")))
        .connect_timeout(Duration::from_secs(10))
        .timeout(TIMEOUT)
        .redirect(reqwest::redirect::Policy::none())
        .use_rustls_tls()
        .build()
        .context("client HTTP des alertes")
}

async fn check(r: reqwest::Response, what: &str) -> Result<()> {
    let st = r.status();
    if st.is_success() {
        return Ok(());
    }
    let body: String = r
        .text()
        .await
        .unwrap_or_default()
        .chars()
        .take(160)
        .collect();
    bail!("{what} : HTTP {} {}", st.as_u16(), body.trim());
}

/// Envoie une note sur tous les canaux ; rend les erreurs par canal (les autres sont partis).
pub async fn send(
    http: &reqwest::Client,
    cfg: &NotifyConfig,
    base: &Path,
    station: &str,
    n: &Note,
) -> Vec<String> {
    let (title, body) = texts(station, n);
    let mut errs = Vec::new();
    if let Some(u) = &cfg.ntfy {
        let r: Result<()> = async {
            let mut req = http
                .post(u)
                .header("Title", title.as_str())
                .header(
                    "Priority",
                    match (n.event.as_str(), n.level.as_str()) {
                        ("resolved", _) | ("test", _) | (_, "info") => "default",
                        (_, "critical") => "high",
                        _ => "default",
                    },
                )
                .header(
                    "Tags",
                    match (n.event.as_str(), n.level.as_str()) {
                        ("resolved", _) => "white_check_mark",
                        ("test", _) => "bell",
                        (_, "critical") => "rotating_light",
                        (_, "warning") => "warning",
                        _ => "information_source",
                    },
                )
                .body(body.clone());
            if let Some(t) = read_token(base, cfg.ntfy_token_file.as_ref())? {
                req = req.bearer_auth(t);
            }
            check(req.send().await.context("ntfy")?, "ntfy").await
        }
        .await;
        if let Err(e) = r {
            errs.push(format!("{e:#}"));
        }
    }
    if let Some(u) = &cfg.webhook {
        let r: Result<()> = async {
            let mut req = http.post(u).json(&json!({
                "station": station, "event": n.event, "key": n.key, "level": n.level,
                "message": n.message, "at_utc": n.at_utc, "title": title,
            }));
            if let Some(t) = read_token(base, cfg.webhook_token_file.as_ref())? {
                req = req.bearer_auth(t);
            }
            check(req.send().await.context("webhook")?, "webhook").await
        }
        .await;
        if let Err(e) = r {
            errs.push(format!("{e:#}"));
        }
    }
    if let Some(to) = &cfg.email_to {
        if let Err(e) = send_mail(cfg, base, to, &title, &body, n).await {
            errs.push(format!("{e:#}"));
        }
    }
    if let Some(chat) = &cfg.telegram_chat_id {
        let r: Result<()> = async {
            let token = read_token(base, cfg.telegram_token_file.as_ref())?
                .context("telegram : jeton du robot absent")?;
            let url = format!("https://api.telegram.org/bot{token}/sendMessage");
            let req = http.post(&url).json(&json!({
                "chat_id": chat, "text": format!("{title}\n{body}"),
                "disable_web_page_preview": true,
            }));
            match req.send().await {
                // L'URL contient le jeton : l'erreur de connexion est reformulée sans elle.
                Err(e) => bail!("telegram : {}", e.without_url()),
                Ok(r) => check(r, "telegram").await,
            }
        }
        .await;
        if let Err(e) = r {
            errs.push(format!("{e:#}"));
        }
    }
    errs
}

/// Courriel « mot de passe oublié » : à l'adresse des alertes seulement (jamais ntfy, webhook ni
/// Telegram : le lien ne doit pas partir ailleurs).
pub async fn send_reset_mail(cfg: &NotifyConfig, base: &Path, body: &str) -> Result<()> {
    let to = cfg
        .email_to
        .as_deref()
        .context("courriel : destinataire absent")?;
    let n = Note {
        event: "reset".into(),
        key: "securite".into(),
        level: "warning".into(),
        message: body.to_string(),
        at_utc: now_utc(),
    };
    send_mail(cfg, base, to, "Station : mot de passe oublié", body, &n).await
}

/// Courriel par SMTP (`lettre`, TLS rustls). Objet : niveau, station et début du message.
async fn send_mail(
    cfg: &NotifyConfig,
    base: &Path,
    to: &str,
    title: &str,
    body: &str,
    n: &Note,
) -> Result<()> {
    use lettre::message::header::ContentType;
    use lettre::transport::smtp::authentication::Credentials;
    use lettre::{AsyncSmtpTransport, AsyncTransport, Message, Tokio1Executor};
    let smtp = cfg
        .email_smtp
        .as_deref()
        .context("courriel : serveur SMTP absent")?;
    let (tls, host, port) = parse_smtp(smtp)?;
    let mut b = match tls {
        SmtpTls::Implicit => AsyncSmtpTransport::<Tokio1Executor>::relay(&host),
        SmtpTls::StartTls => AsyncSmtpTransport::<Tokio1Executor>::starttls_relay(&host),
        SmtpTls::Local => Ok(AsyncSmtpTransport::<Tokio1Executor>::builder_dangerous(
            host.as_str(),
        )),
    }
    .context("courriel : serveur SMTP")?
    .port(port)
    .timeout(Some(TIMEOUT));
    if let Some(user) = &cfg.email_user {
        let pass = read_token(base, cfg.email_password_file.as_ref())?.unwrap_or_default();
        b = b.credentials(Credentials::new(user.clone(), pass));
    }
    let from = cfg.email_sender().context("courriel : expéditeur absent")?;
    let first: String = body.chars().take(90).collect();
    let mut m = Message::builder()
        .from(from.parse().context("courriel : expéditeur invalide")?)
        .subject(format!("{title} — {first}"));
    for a in to.split(',').map(str::trim).filter(|a| !a.is_empty()) {
        m = m.to(a.parse().context("courriel : destinataire invalide")?);
    }
    let msg = m
        .header(ContentType::TEXT_PLAIN)
        .body(format!(
            "{body}\n\n{title}\nÉvénement : {} ({}), clé {}\nHeure : {} UTC\n\nEnvoyé par Station de RTK Community (Réglages › Alertes envoyées).\n",
            n.event, n.level, n.key, n.at_utc
        ))
        .context("courriel : message")?;
    tokio::time::timeout(MAIL_TOTAL, b.build().send(msg))
        .await
        .map_err(|_| anyhow::anyhow!("courriel : délai dépassé ({} s)", MAIL_TOTAL.as_secs()))?
        .map_err(|e| anyhow::anyhow!("courriel : {e}"))?;
    Ok(())
}

const JOURNAL_MAX: u64 = 8 * 1024 * 1024;
const JOURNAL_LINE_MAX: usize = 16 * 1024;
static JOURNAL_LOCK: Mutex<()> = Mutex::new(());

fn journal(base: &Path, n: &Note, errs: &[String]) -> anyhow::Result<()> {
    // Borne avant sérialisation ; aucun effacement automatique du journal plein.
    if n.message.len()
        + n.event.len()
        + n.key.len()
        + n.level.len()
        + errs.iter().map(String::len).sum::<usize>()
        > JOURNAL_LINE_MAX
    {
        bail!("journal des notifications : entrée trop longue");
    }
    let mut line = serde_json::to_vec(&json!({
        "at_utc": now_utc(), "event": n.event, "key": n.key, "level": n.level,
        "message": n.message, "ok": errs.is_empty(), "errors": errs,
    }))?;
    line.push(b'\n');
    if line.len() > JOURNAL_LINE_MAX {
        bail!("journal des notifications : entrée trop longue");
    }
    use std::io::Write;
    let _guard = JOURNAL_LOCK.recover();
    let mut f = crate::archive_dir::append(&base.join(JOURNAL_FILE))
        .context("journal des notifications : ouverture refusée")?;
    if f.metadata()?.len().saturating_add(line.len() as u64) > JOURNAL_MAX {
        bail!("journal des notifications : plein (8 Mio)");
    }
    f.write_all(&line)
        .context("journal des notifications : écriture impossible")?;
    Ok(())
}

fn record(n: &Note, errs: &[String]) {
    let mut q = Q.recover();
    if errs.is_empty() {
        q.sent += 1;
        q.last_error = None;
        tracing::info!("[alertes] envoyé : {} {}", n.event, n.key);
    } else {
        q.failed += 1;
        let e = errs.join(" ; ");
        tracing::warn!("[alertes] échec {} {} : {e}", n.event, n.key);
        q.last_error = Some(e);
    }
    q.last_sent = Some(json!({
        "at_utc": n.at_utc, "event": n.event, "key": n.key, "level": n.level,
        "message": n.message, "ok": errs.is_empty(),
    }));
}

/// Tâche d'envoi : vide la file, applique niveau, silence et canaux, journalise.
pub async fn run(cfg: NotifyConfig, base: PathBuf, station: String) {
    {
        let mut q = Q.recover();
        q.enabled = true;
    }
    let http = match client() {
        Ok(h) => h,
        Err(e) => {
            tracing::error!("alertes envoyées : {e:#} ; aucune alerte ne partira");
            return;
        }
    };
    publish(
        "start",
        "start",
        "info",
        format!("station démarrée (version {})", env!("CARGO_PKG_VERSION")),
    );
    loop {
        let next = {
            let mut q = Q.recover();
            let mut picked = None;
            while let Some(n) = q.items.pop_front() {
                if admit(&cfg, &mut q, &n, Instant::now()) {
                    picked = Some(n);
                    break;
                }
            }
            picked
        };
        let Some(n) = next else {
            WAKE.notified().await;
            continue;
        };
        let errs = send(&http, &cfg, &base, &station, &n).await;
        let journal_error = journal(&base, &n, &errs).err().map(|e| e.to_string());
        Q.recover().journal_error = journal_error;
        record(&n, &errs);
        // Un envoi par seconde au plus (Telegram et ntfy limitent).
        tokio::time::sleep(Duration::from_secs(1)).await;
    }
}

#[cfg(test)]
mod tests {
    #[cfg(target_os = "linux")]
    #[test]
    fn secrets_bornes_sans_liens_ni_tubes() {
        let d = tempfile::tempdir().unwrap();
        let path = d.path().join("token");
        std::fs::write(&path, b"fixture\n").unwrap();
        assert_eq!(
            super::read_token(d.path(), Some(&path)).unwrap().as_deref(),
            Some("fixture")
        );
        std::fs::write(&path, vec![b'x'; 4097]).unwrap();
        assert!(super::read_token(d.path(), Some(&path)).is_err());
        std::fs::remove_file(&path).unwrap();
        let witness = d.path().join("witness");
        std::fs::write(&witness, b"synthetic-private").unwrap();
        std::os::unix::fs::symlink(&witness, &path).unwrap();
        assert!(super::read_token(d.path(), Some(&path)).is_err());
        std::fs::remove_file(&path).unwrap();
        assert!(std::process::Command::new("mkfifo")
            .arg(&path)
            .status()
            .unwrap()
            .success());
        assert!(super::read_token(d.path(), Some(&path)).is_err());
        std::fs::remove_file(&path).unwrap();
        let link = d.path().join("linked");
        std::os::unix::fs::symlink(d.path(), &link).unwrap();
        assert!(super::read_token(d.path(), Some(&link.join("witness"))).is_err());
        assert_eq!(std::fs::read(&witness).unwrap(), b"synthetic-private");
    }

    #[test]
    fn journal_borne_preserve_le_contenu() {
        let d = tempfile::tempdir().unwrap();
        let n = note("test", "test", "info");
        journal(d.path(), &n, &[]).unwrap();
        let path = d.path().join(JOURNAL_FILE);
        let original = std::fs::read(&path).unwrap();
        let mut huge = n.clone();
        huge.message = "x".repeat(JOURNAL_LINE_MAX);
        assert!(journal(d.path(), &huge, &[]).is_err());
        assert_eq!(std::fs::read(&path).unwrap(), original);
        std::fs::OpenOptions::new()
            .write(true)
            .open(&path)
            .unwrap()
            .set_len(JOURNAL_MAX)
            .unwrap();
        assert!(journal(d.path(), &n, &[]).is_err());
        assert_eq!(std::fs::metadata(&path).unwrap().len(), JOURNAL_MAX);
        assert_eq!(&std::fs::read(&path).unwrap()[..original.len()], original);
    }

    #[cfg(target_os = "linux")]
    #[test]
    fn journal_refuse_liens_et_fifo() {
        let d = tempfile::tempdir().unwrap();
        let target = d.path().join("witness");
        std::fs::write(&target, b"preserved").unwrap();
        let path = d.path().join(JOURNAL_FILE);
        let n = note("test", "test", "info");
        std::os::unix::fs::symlink(&target, &path).unwrap();
        assert!(journal(d.path(), &n, &[]).is_err());
        std::fs::remove_file(&path).unwrap();
        assert!(std::process::Command::new("mkfifo")
            .arg(&path)
            .status()
            .unwrap()
            .success());
        assert!(journal(d.path(), &n, &[]).is_err());
        let alias = d.path().join("alias");
        std::os::unix::fs::symlink(d.path(), &alias).unwrap();
        assert!(journal(&alias, &n, &[]).is_err());
        assert_eq!(std::fs::read(target).unwrap(), b"preserved");
    }

    use super::*;

    fn cfg() -> NotifyConfig {
        NotifyConfig {
            ntfy: Some("https://ntfy.sh/essai".into()),
            min_level: "warning".into(),
            quiet_s: 300,
            resolved: true,
            ..Default::default()
        }
    }

    fn note(event: &str, key: &str, level: &str) -> Note {
        Note {
            event: event.into(),
            key: key.into(),
            level: level.into(),
            message: "m".into(),
            at_utc: now_utc(),
        }
    }

    #[test]
    fn validation() {
        assert!(NotifyConfig::default().validate().is_err());
        assert!(cfg().validate().is_ok());
        let mut c = cfg();
        c.ntfy = Some("https://ntfy.sh".into());
        assert!(c.validate().is_err(), "sujet manquant");
        c.ntfy = Some("https://u:p@ntfy.sh/essai".into());
        assert!(c.validate().is_err(), "identifiants dans l'URL");
        c.ntfy = Some("http://ntfy.local/essai".into());
        assert!(c.validate().is_ok(), "serveur local en http");
        let mut t = NotifyConfig {
            telegram_chat_id: Some("-100123".into()),
            ..Default::default()
        };
        assert!(t.validate().is_err(), "jeton requis");
        t.telegram_token_file = Some("secrets/notify-telegram".into());
        assert!(t.validate().is_ok());
        t.telegram_chat_id = Some("abc".into());
        assert!(t.validate().is_err());
        let mut w = NotifyConfig {
            webhook: Some("https://ha.local/api/webhook/x".into()),
            min_level: "debug".into(),
            ..Default::default()
        };
        assert!(w.validate().is_err());
        w.min_level = "critical".into();
        assert!(w.validate().is_ok());
    }

    /// Courriel : destinataires, serveur (TLS, STARTTLS, relais local en clair sans mot de passe),
    /// expéditeur.
    #[test]
    fn validation_du_courriel() {
        let mut m = NotifyConfig {
            email_to: Some("moi@exemple.fr".into()),
            ..Default::default()
        };
        assert!(m.validate().is_err(), "serveur requis");
        m.email_smtp = Some("smtps://smtp.exemple.fr".into());
        assert!(m.validate().is_err(), "expéditeur requis");
        m.email_user = Some("base@exemple.fr".into());
        assert!(m.validate().is_ok(), "le compte sert d'expéditeur");
        assert_eq!(m.email_sender(), Some("base@exemple.fr"));
        m.email_password_file = Some("secrets/notify-smtp".into());
        assert!(m.validate().is_ok());
        m.email_smtp = Some("smtp://base:secret@smtp.exemple.fr:587".into());
        assert!(m.validate().is_err(), "identifiants dans l'URL");
        m.email_smtp = Some("smtp://127.0.0.1:25".into());
        assert!(m.validate().is_err(), "mot de passe en clair");
        m.email_password_file = None;
        m.email_user = None;
        m.email_from = Some("station@exemple.fr".into());
        assert!(m.validate().is_ok(), "relais local sans mot de passe");
        m.email_to = Some("a@x.fr, b@y.fr, c@z.fr, d@w.fr".into());
        assert!(m.validate().is_err(), "trois destinataires au plus");
        m.email_to = Some("pas une adresse".into());
        assert!(m.validate().is_err());
        assert_eq!(
            parse_smtp("smtps://smtp.exemple.fr").unwrap(),
            (SmtpTls::Implicit, "smtp.exemple.fr".into(), 465)
        );
        assert_eq!(
            parse_smtp("smtp://smtp.exemple.fr").unwrap(),
            (SmtpTls::StartTls, "smtp.exemple.fr".into(), 587)
        );
        assert_eq!(
            parse_smtp("smtp://localhost:2525").unwrap(),
            (SmtpTls::Local, "localhost".into(), 2525)
        );
        assert!(parse_smtp("http://smtp.exemple.fr").is_err());
        assert!(parse_smtp("smtp://smtp.exemple.fr:0").is_err());
    }

    /// Audit ST-12 : un serveur SMTP qui accepte la connexion puis se tait, ou qui répond une ligne
    /// toutes les 500 ms sans jamais finir, ne bloque pas l'envoi : l'erreur arrive après
    /// `MAIL_TOTAL` (2 s en essai, 60 s en service).
    #[tokio::test]
    async fn courriel_vers_un_serveur_smtp_lent() {
        use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
        for goutte in [false, true] {
            let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
            let port = l.local_addr().unwrap().port();
            tokio::spawn(async move {
                let (c, _) = l.accept().await.unwrap();
                let (r, mut w) = c.into_split();
                if goutte {
                    let _ = w.write_all(b"220 essai ESMTP\r\n").await;
                    let mut line = String::new();
                    let _ = BufReader::new(r).read_line(&mut line).await;
                    for _ in 0..60 {
                        if w.write_all(b"250-encore\r\n").await.is_err() {
                            return;
                        }
                        tokio::time::sleep(Duration::from_millis(500)).await;
                    }
                } else {
                    tokio::time::sleep(Duration::from_secs(30)).await;
                    drop((r, w));
                }
            });
            let c = NotifyConfig {
                email_to: Some("proprio@exemple.fr".into()),
                email_smtp: Some(format!("smtp://127.0.0.1:{port}")),
                email_from: Some("base@exemple.fr".into()),
                ..Default::default()
            };
            let d = tempfile::tempdir().unwrap();
            let n = note("raised", "rx:b:antenna", "critical");
            let errs = tokio::time::timeout(
                Duration::from_secs(10),
                send(&client().unwrap(), &c, d.path(), "Base", &n),
            )
            .await
            .unwrap_or_else(|_| panic!("envoi bloqué par le serveur lent (goutte : {goutte})"));
            assert_eq!(
                errs,
                vec!["courriel : délai dépassé (2 s)".to_string()],
                "goutte : {goutte}"
            );
        }
    }

    /// Courriel envoyé à un faux serveur SMTP local : conversation, authentification, en-têtes et
    /// corps ; le mot de passe est lu dans le fichier de secrets.
    #[tokio::test]
    async fn courriel_sur_un_serveur_smtp_local() {
        use tokio::io::{AsyncBufReadExt, AsyncWriteExt, BufReader};
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let port = l.local_addr().unwrap().port();
        let seen = std::sync::Arc::new(Mutex::new(Vec::<String>::new()));
        let s2 = seen.clone();
        tokio::spawn(async move {
            let (c, _) = l.accept().await.unwrap();
            let (r, mut w) = c.into_split();
            let mut r = BufReader::new(r);
            w.write_all(b"220 essai ESMTP\r\n").await.unwrap();
            let mut data = false;
            loop {
                let mut line = String::new();
                if r.read_line(&mut line).await.unwrap_or(0) == 0 {
                    break;
                }
                s2.lock().unwrap().push(line.clone());
                let up = line.to_ascii_uppercase();
                let reply: &[u8] = if data {
                    if line == ".\r\n" {
                        data = false;
                        b"250 2.0.0 recu\r\n"
                    } else {
                        continue;
                    }
                } else if up.starts_with("EHLO") {
                    b"250-essai\r\n250-AUTH PLAIN LOGIN\r\n250 8BITMIME\r\n"
                } else if up.starts_with("AUTH") {
                    b"235 2.7.0 ok\r\n"
                } else if up.starts_with("MAIL") || up.starts_with("RCPT") {
                    b"250 ok\r\n"
                } else if up.starts_with("DATA") {
                    data = true;
                    b"354 suite\r\n"
                } else if up.starts_with("QUIT") {
                    let _ = w.write_all(b"221 au revoir\r\n").await;
                    break;
                } else {
                    b"250 ok\r\n"
                };
                w.write_all(reply).await.unwrap();
            }
        });
        let d = tempfile::tempdir().unwrap();
        std::fs::create_dir_all(d.path().join("secrets")).unwrap();
        std::fs::write(d.path().join("secrets/notify-smtp"), "mot-de-passe-app\n").unwrap();
        let c = NotifyConfig {
            email_to: Some("proprio@exemple.fr, aide@exemple.fr".into()),
            email_smtp: Some(format!("smtp://127.0.0.1:{port}")),
            email_user: Some("base@exemple.fr".into()),
            ..Default::default()
        };
        // Relais local : pas de mot de passe en clair dans la configuration validée ; l'envoi lui-même
        // est essayé ici avec un mot de passe pour vérifier l'authentification.
        let mut c_auth = c.clone();
        c_auth.email_password_file = Some("secrets/notify-smtp".into());
        let errs = send(
            &client().unwrap(),
            &c_auth,
            d.path(),
            "Base",
            &note("raised", "rx:b:antenna", "critical"),
        )
        .await;
        assert!(errs.is_empty(), "{errs:?}");
        let t = seen.lock().unwrap().concat();
        assert!(t.contains("MAIL FROM:<base@exemple.fr>"), "{t}");
        assert!(
            t.contains("RCPT TO:<proprio@exemple.fr>") && t.contains("RCPT TO:<aide@exemple.fr>"),
            "{t}"
        );
        // AUTH PLAIN : « \0compte\0mot de passe » en base 64, lu dans secrets/.
        let plain = "\0base@exemple.fr\0mot-de-passe-app".to_string();
        let b64 = {
            const A: &[u8; 64] =
                b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            let b = plain.as_bytes();
            let mut o = String::new();
            for ch in b.chunks(3) {
                let n = (ch[0] as u32) << 16
                    | (*ch.get(1).unwrap_or(&0) as u32) << 8
                    | *ch.get(2).unwrap_or(&0) as u32;
                for k in 0..4 {
                    o.push(if k <= ch.len() {
                        A[((n >> (18 - 6 * k)) & 63) as usize] as char
                    } else {
                        '='
                    });
                }
            }
            o
        };
        assert!(t.contains(&b64), "authentification attendue : {t}");
        assert!(t.contains("Subject:") && t.contains("RTK Community"), "{t}");
        assert!(t.contains("[CRITIQUE] m"), "corps : {t}");
        assert!(
            !t.contains("mot-de-passe-app"),
            "mot de passe en clair dans la conversation"
        );
    }

    #[test]
    fn niveau_silence_et_essai() {
        let c = cfg();
        let mut q = Queue {
            items: VecDeque::new(),
            last: HashMap::new(),
            sent: 0,
            failed: 0,
            last_sent: None,
            last_error: None,
            journal_error: None,
            enabled: true,
        };
        let t0 = Instant::now();
        assert!(
            !admit(&c, &mut q, &note("start", "start", "info"), t0),
            "info sous le seuil"
        );
        assert!(admit(&c, &mut q, &note("raised", "temp", "warning"), t0));
        assert!(
            !admit(
                &c,
                &mut q,
                &note("raised", "temp", "warning"),
                t0 + Duration::from_secs(10)
            ),
            "silence"
        );
        assert!(
            admit(
                &c,
                &mut q,
                &note("resolved", "temp", "warning"),
                t0 + Duration::from_secs(10)
            ),
            "résolution : autre clé"
        );
        assert!(admit(
            &c,
            &mut q,
            &note("raised", "temp", "critical"),
            t0 + Duration::from_secs(301)
        ));
        assert!(
            admit(&c, &mut q, &note("test", "test", "info"), t0),
            "l'essai part toujours"
        );
        let mut c2 = cfg();
        c2.resolved = false;
        assert!(!admit(
            &c2,
            &mut q,
            &note("resolved", "disk", "warning"),
            t0
        ));
    }

    #[test]
    fn textes_et_etat() {
        let (t, b) = texts("Base", &note("raised", "temp", "critical"));
        assert_eq!(t, "Station de RTK Community Base");
        assert!(b.starts_with("[CRITIQUE] "));
        let (_, b) = texts("Base", &note("resolved", "temp", "critical"));
        assert!(b.starts_with("[résolu] "));
        let st = status(Some(&cfg()));
        assert_eq!(st["channels"]["ntfy"], "https://ntfy.sh/essai");
        assert_eq!(st["channels"]["ntfy_token"], false);
    }

    /// Les trois canaux contre un serveur HTTP local : corps et en-têtes reçus, jeton lu dans le
    /// fichier, jamais dans l'URL du journal ; un refus du serveur devient une erreur sans jeton.
    #[tokio::test]
    async fn envoi_sur_un_serveur_local() {
        use tokio::io::{AsyncReadExt, AsyncWriteExt};
        let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let port = l.local_addr().unwrap().port();
        let seen = std::sync::Arc::new(Mutex::new(Vec::<String>::new()));
        let s2 = seen.clone();
        tokio::spawn(async move {
            loop {
                let (mut c, _) = l.accept().await.unwrap();
                let s3 = s2.clone();
                tokio::spawn(async move {
                    let mut buf = vec![0u8; 8192];
                    let mut got = Vec::new();
                    loop {
                        let n = c.read(&mut buf).await.unwrap_or(0);
                        if n == 0 {
                            break;
                        }
                        got.extend_from_slice(&buf[..n]);
                        let text = String::from_utf8_lossy(&got).to_string();
                        if let Some(i) = text.find("\r\n\r\n") {
                            let len: usize = text
                                .lines()
                                .find_map(|l| l.strip_prefix("content-length: "))
                                .and_then(|v| v.trim().parse().ok())
                                .unwrap_or(0);
                            if got.len() >= i + 4 + len {
                                break;
                            }
                        }
                    }
                    let text = String::from_utf8_lossy(&got).to_string();
                    let status = if text.contains("/refuse") {
                        "500 Oops"
                    } else {
                        "200 OK"
                    };
                    s3.lock().unwrap().push(text);
                    let _ = c
                        .write_all(
                            format!("HTTP/1.1 {status}\r\ncontent-length: 2\r\nconnection: close\r\n\r\nok")
                                .as_bytes(),
                        )
                        .await;
                });
            }
        });
        let dir = tempfile::tempdir().unwrap();
        std::fs::create_dir_all(dir.path().join("secrets")).unwrap();
        std::fs::write(dir.path().join("secrets/notify-ntfy"), "tk_secret\n").unwrap();
        std::fs::write(dir.path().join("secrets/notify-webhook"), "wh_secret\n").unwrap();
        let c = NotifyConfig {
            ntfy: Some(format!("http://127.0.0.1:{port}/sujet")),
            ntfy_token_file: Some("secrets/notify-ntfy".into()),
            webhook: Some(format!("http://127.0.0.1:{port}/hook")),
            webhook_token_file: Some("secrets/notify-webhook".into()),
            ..Default::default()
        };
        let http = client().unwrap();
        let errs = send(
            &http,
            &c,
            dir.path(),
            "Base",
            &note("raised", "temp", "critical"),
        )
        .await;
        assert!(errs.is_empty(), "{errs:?}");
        let got = seen.lock().unwrap().clone();
        assert_eq!(got.len(), 2);
        let ntfy = got.iter().find(|t| t.contains("POST /sujet")).unwrap();
        assert!(ntfy.contains("authorization: Bearer tk_secret"), "{ntfy}");
        assert!(ntfy.contains("priority: high"));
        assert!(ntfy.contains("title: Station de RTK Community Base"));
        assert!(ntfy.ends_with("[CRITIQUE] m"), "{ntfy}");
        let hook = got.iter().find(|t| t.contains("POST /hook")).unwrap();
        assert!(hook.contains("authorization: Bearer wh_secret"));
        assert!(hook.contains("\"event\":\"raised\""));
        assert!(hook.contains("\"station\":\"Base\""));
        // Refus du serveur : erreur par canal, l'autre canal est parti.
        let c2 = NotifyConfig {
            ntfy: Some(format!("http://127.0.0.1:{port}/refuse")),
            webhook: Some(format!("http://127.0.0.1:{port}/hook")),
            ..Default::default()
        };
        let errs = send(
            &http,
            &c2,
            dir.path(),
            "Base",
            &note("test", "test", "info"),
        )
        .await;
        assert_eq!(errs.len(), 1);
        assert!(errs[0].contains("ntfy : HTTP 500"), "{errs:?}");
        journal(dir.path(), &note("test", "test", "info"), &errs).unwrap();
        let j = std::fs::read_to_string(dir.path().join(JOURNAL_FILE)).unwrap();
        assert!(j.contains("\"ok\":false") && !j.contains("secret"));
    }
}

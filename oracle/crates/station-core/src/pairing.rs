//! Contract20 client. Ephemeral keys and tokens never appear in Debug or status responses.
//! Client contrat20 : le premier certificat est vérifié contre l'AC reçue avant révélation.
use anyhow::{bail, Context, Result};
use base64::Engine;
use ring::signature::KeyPair;
use rustls::client::danger::ServerCertVerifier;
use rustls::pki_types::pem::PemObject;
use serde_json::{json, Value};
use std::sync::Arc;
use std::time::{Duration, Instant};

const B64: base64::engine::GeneralPurpose = base64::engine::general_purpose::STANDARD;
const MAX_BODY: usize = 32 * 1024;
fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}
fn digest(bytes: &[u8]) -> String {
    hex(ring::digest::digest(&ring::digest::SHA256, bytes).as_ref())
}

pub struct Session {
    client: reqwest::Client,
    key: ring::signature::Ed25519KeyPair,
    origin: String,
    path: String,
    ca: String,
    deadline: Instant,
    pub code: String,
}

/// Accepted configuration is private data, never a UI response.
pub struct Binding {
    pub url: String,
    pub mountpoint: String,
    pub token: String,
    pub ca_pem: String,
    pub update_signing_key: String,
    /// Chaque récepteur relié (11/11) ; un hub d'avant n'en rend qu'un, sans récepteur nommé.
    pub bases: Vec<BaseLink>,
    /// Port du caster du hub (sorties de publication), 2101 par défaut.
    pub caster_port: u16,
}

/// Un récepteur relié : sa base sur le hub, son jeton, et les identifiants de source générés par
/// le hub pour publier sur son caster (absents chez un hub d'avant).
pub struct BaseLink {
    pub pipeline: Option<String>,
    pub mountpoint: String,
    pub token: String,
    pub source: Option<(String, String)>,
}

/// Adresse du hub telle que la tape (ou la colle) un utilisateur, ramenée à son origine
/// `https://hôte[:port]`. Sans `scheme://`, `https://` est ajouté ; une barre finale seule est
/// admise. Refus en mots simples (ce qu'il faut corriger), jamais d'identifiants ni de chemin.
pub fn normalize_address(input: &str) -> std::result::Result<String, String> {
    let t = input.trim();
    if t.is_empty() {
        return Err(
            "adresse du hub manquante : l'indiquer, par exemple https://192.0.2.8:8443".into(),
        );
    }
    let full = if t.contains("://") {
        t.to_owned()
    } else {
        format!("https://{t}")
    };
    let Ok(u) = reqwest::Url::parse(&full) else {
        return Err(format!(
            "adresse « {t} » illisible : l'écrire comme https://192.0.2.8:8443 (adresse IP ou nom, puis le port)"
        ));
    };
    let base = |u: &reqwest::Url| {
        format!(
            "https://{}{}",
            u.host_str().unwrap_or(""),
            u.port().map(|p| format!(":{p}")).unwrap_or_default()
        )
    };
    if u.host_str().is_none_or(str::is_empty) {
        return Err(format!("adresse « {t} » sans nom ni adresse IP de hub"));
    }
    if u.scheme() != "https" {
        return Err(format!(
            "le hub se joint en https:// et non en {}:// : essayer {}",
            u.scheme(),
            base(&u)
        ));
    }
    if !u.username().is_empty() || u.password().is_some() {
        return Err(format!(
            "pas d'identifiant ni de mot de passe dans l'adresse : essayer {}",
            base(&u)
        ));
    }
    if u.query().is_some() || u.fragment().is_some() || u.path() != "/" {
        return Err(format!(
            "l'adresse s'arrête après le port, sans chemin : essayer {}",
            base(&u)
        ));
    }
    Ok(base(&u))
}

fn origin(input: &str) -> Result<reqwest::Url> {
    let norm = normalize_address(input).map_err(anyhow::Error::msg)?;
    reqwest::Url::parse(&norm).context("adresse du hub invalide")
}

/// Hub trouvé : nom affiché, adresse (IP ou nom) où il a répondu, adresse HTTPS d'appairage.
#[derive(Debug, Clone, PartialEq, serde::Serialize)]
pub struct Found {
    pub name: String,
    pub host: String,
    pub url: String,
}

/// Port HTTPS des stations quand le hub ne l'annonce pas.
pub const DEFAULT_PAIRING_PORT: u16 = 8443;

fn probe_client(timeout_ms: u64) -> Option<reqwest::Client> {
    // Simple lecture d'une annonce publique : le certificat n'est pas vérifié ici (il l'est à
    // l'appairage, avec le code comparé par un humain) ; aucune donnée n'est envoyée.
    reqwest::Client::builder()
        .timeout(Duration::from_millis(timeout_ms))
        .connect_timeout(Duration::from_millis(timeout_ms.min(800)))
        .redirect(reqwest::redirect::Policy::none())
        .no_proxy()
        .danger_accept_invalid_certs(true)
        .build()
        .ok()
}

/// Lit l'annonce `/.well-known/rtkc-hub` d'une origine ; `None` si ce n'est pas un hub.
async fn announce(c: &reqwest::Client, origin: &str) -> Option<Value> {
    let r = c
        .get(format!("{origin}/.well-known/rtkc-hub"))
        .send()
        .await
        .ok()?;
    if !r.status().is_success() {
        return None;
    }
    let b = r.bytes().await.ok()?;
    if b.len() > 8192 {
        return None;
    }
    let v: Value = serde_json::from_slice(&b).ok()?;
    (v["service"] == "rtkc-hub").then_some(v)
}

/// Un hub d'avant l'annonce répond quand même sur l'AC des stations.
async fn answers_as_hub(c: &reqwest::Client, origin: &str) -> bool {
    if announce(c, origin).await.is_some() {
        return true;
    }
    c.get(format!("{origin}/api/v1/station-ca"))
        .send()
        .await
        .is_ok_and(|r| r.status().is_success())
}

fn host_of(u: &reqwest::Url) -> Option<String> {
    let h = u.host_str()?;
    Some(if h.contains(':') && !h.starts_with('[') {
        format!("[{h}]")
    } else {
        h.to_owned()
    })
}

/// Ce que l'utilisateur a tapé ou collé (`192.0.2.8`, `http://192.0.2.8`, `hub.exemple.fr`,
/// l'adresse du back-office copiée du navigateur, `https://hub:8443`…) → adresse HTTPS
/// d'appairage vérifiée : le hub est interrogé (annonce publique, sinon port 8443) avant tout.
/// L'utilisateur n'a jamais à connaître le port. Refus en mots simples.
pub async fn resolve(input: &str) -> std::result::Result<Found, String> {
    let t = input.trim();
    if t.is_empty() {
        return Err(
            "adresse du hub manquante : l'indiquer, par exemple 192.0.2.8 ou hub.exemple.fr".into(),
        );
    }
    let full = if t.contains("://") {
        t.to_owned()
    } else {
        format!("http://{t}")
    };
    let Some(u) = reqwest::Url::parse(&full)
        .ok()
        .filter(|u| u.host_str().is_some_and(|h| !h.is_empty()))
    else {
        return Err(format!("adresse « {t} » illisible : indiquer l'adresse IP ou le nom du hub, par exemple 192.0.2.8"));
    };
    if !u.username().is_empty() || u.password().is_some() {
        return Err("pas d'identifiant ni de mot de passe dans l'adresse du hub".into());
    }
    if !matches!(u.scheme(), "http" | "https") {
        return Err(format!(
            "adresse « {t} » illisible : indiquer l'adresse IP ou le nom du hub"
        ));
    }
    let host = host_of(&u).unwrap_or_default();
    let explicit = u.port();
    let Some(c) = probe_client(3000) else {
        return Err("vérification impossible pour l'instant : réessayer".into());
    };
    // Où lire l'annonce : l'adresse donnée telle quelle, puis le back-office (port 80) et le
    // port des stations.
    let mut origins: Vec<String> = Vec::new();
    let with = |scheme: &str, port: Option<u16>| match port {
        Some(p) => format!("{scheme}://{host}:{p}"),
        None => format!("{scheme}://{host}"),
    };
    origins.push(with(u.scheme(), explicit));
    for o in [
        with("http", None),
        with("https", Some(DEFAULT_PAIRING_PORT)),
        with("https", None),
    ] {
        if !origins.contains(&o) {
            origins.push(o);
        }
    }
    for o in &origins {
        let Some(v) = announce(&c, o).await else {
            continue;
        };
        let name = v["name"]
            .as_str()
            .unwrap_or("Hub de RTK Community")
            .chars()
            .take(120)
            .collect::<String>();
        let port = v["pairing_port"]
            .as_u64()
            .and_then(|p| u16::try_from(p).ok())
            .unwrap_or(DEFAULT_PAIRING_PORT);
        // L'adresse annoncée d'abord (celle du certificat du hub), puis l'hôte tapé avec le port annoncé.
        let mut tries: Vec<String> = Vec::new();
        if let Some(a) = v["pairing_url"]
            .as_str()
            .and_then(|a| normalize_address(a).ok())
        {
            tries.push(a);
        }
        if let Ok(a) = normalize_address(&format!("https://{host}:{port}")) {
            if !tries.contains(&a) {
                tries.push(a);
            }
        }
        for a in tries {
            if answers_as_hub(&c, &a).await {
                return Ok(Found {
                    name,
                    host: host.clone(),
                    url: a,
                });
            }
        }
    }
    // Hub d'avant l'annonce : l'adresse HTTPS donnée, sinon le port des stations.
    for a in [
        (u.scheme() == "https").then(|| with("https", explicit)),
        Some(with("https", Some(DEFAULT_PAIRING_PORT))),
    ]
    .into_iter()
    .flatten()
    {
        if let Ok(a) = normalize_address(&a) {
            if answers_as_hub(&c, &a).await {
                return Ok(Found {
                    name: "Hub de RTK Community".into(),
                    host: host.clone(),
                    url: a,
                });
            }
        }
    }
    Err(format!(
        "aucun Hub de RTK Community ne répond à « {t} » : vérifier l'adresse (IP ou nom du hub), que le hub est allumé et que la station peut le joindre (même réseau ou tunnel)"
    ))
}

/// Adresses IPv4 privées de la station (interface principale), pour chercher le hub autour.
fn local_ipv4() -> Option<std::net::Ipv4Addr> {
    // Aucun paquet n'est envoyé : `connect` sur UDP ne fait que choisir l'interface de sortie.
    let s = std::net::UdpSocket::bind("0.0.0.0:0").ok()?;
    s.connect("192.0.2.1:9").ok()?;
    match s.local_addr().ok()?.ip() {
        std::net::IpAddr::V4(a) if a.is_private() => Some(a),
        _ => None,
    }
}

/// Cherche les hubs du réseau local : chaque voisin du /24 de la station est interrogé sur son
/// annonce publique (port 80, puis HTTPS des stations), au plus 64 à la fois, ~1 s chacun.
pub async fn discover() -> Vec<Found> {
    let Some(me) = local_ipv4() else {
        return vec![];
    };
    let [a, b, c, _] = me.octets();
    let hosts: Vec<String> = (1..=254u8)
        .map(|d| std::net::Ipv4Addr::new(a, b, c, d))
        .filter(|x| *x != me)
        .map(|x| x.to_string())
        .collect();
    discover_in(&hosts, &[("http", 80), ("https", DEFAULT_PAIRING_PORT)]).await
}

/// Interroge ces hôtes sur ces (schéma, port).
pub async fn discover_in(hosts: &[String], ports: &[(&'static str, u16)]) -> Vec<Found> {
    let Some(c) = probe_client(1000) else {
        return vec![];
    };
    let sem = Arc::new(tokio::sync::Semaphore::new(64));
    let mut set = tokio::task::JoinSet::new();
    for h in hosts {
        for p in ports {
            let (c, h, p, sem) = (c.clone(), h.clone(), *p, sem.clone());
            set.spawn(async move {
                let _permit = sem.acquire().await.ok()?;
                let origin = match p {
                    ("http", 80) | ("https", 443) => format!("{}://{h}", p.0),
                    (s, p) => format!("{s}://{h}:{p}"),
                };
                let v = announce(&c, &origin).await?;
                let port = v["pairing_port"]
                    .as_u64()
                    .and_then(|p| u16::try_from(p).ok())
                    .unwrap_or(DEFAULT_PAIRING_PORT);
                let url = v["pairing_url"]
                    .as_str()
                    .and_then(|a| normalize_address(a).ok())
                    .filter(|a| a.contains(&format!("//{h}")))
                    .or_else(|| normalize_address(&format!("https://{h}:{port}")).ok())?;
                Some(Found {
                    name: v["name"]
                        .as_str()
                        .unwrap_or("Hub de RTK Community")
                        .chars()
                        .take(120)
                        .collect(),
                    host: h,
                    url,
                })
            });
        }
    }
    let mut out: Vec<Found> = Vec::new();
    while let Some(r) = set.join_next().await {
        if let Ok(Some(f)) = r {
            if !out.iter().any(|x| x.host == f.host) {
                out.push(f);
            }
        }
    }
    out.sort_by(|x, y| x.host.cmp(&y.host));
    out
}

/// Dernière adresse de hub essayée (pas un secret), pour la proposer à la prochaine demande.
const LAST_HUB: &str = "hub-derniere-adresse.txt";

pub fn remember(base: &std::path::Path, url: &str) {
    if let Err(e) = std::fs::write(base.join(LAST_HUB), format!("{url}\n")) {
        tracing::debug!("adresse du hub non gardée : {e}");
    }
}

/// Adresses à proposer dans le champ « Adresse du hub » : hubs déjà reliés, puis la dernière
/// essayée (si elle est encore valable).
pub fn hint(base: &std::path::Path, cfg: &crate::config::Config) -> Value {
    let mut known: Vec<String> = Vec::new();
    for h in &cfg.hub {
        if let Ok(u) = normalize_address(&h.url) {
            if !known.contains(&u) {
                known.push(u);
            }
        }
    }
    let last = std::fs::read_to_string(base.join(LAST_HUB))
        .ok()
        .and_then(|s| normalize_address(s.lines().next().unwrap_or("")).ok());
    json!({"known": known, "last": last})
}

/// Ce qu'une demande d'appairage ratée veut dire, en mots simples, avec ce qu'il faut vérifier.
/// Rend `(code, message, réessayable)` ; le détail technique reste au journal.
pub fn explain(e: &anyhow::Error) -> (&'static str, String, bool) {
    let all = format!("{e:#}");
    if all.contains("hub injoignable") {
        return ("hub_unreachable", "Le hub ne répond pas à cette adresse. Vérifier l'adresse et le port (souvent 8443), que le hub est allumé et que la station est sur le même réseau ou le même tunnel que lui.".into(), true);
    }
    if all.contains("certificat") || all.contains("AC ") || all.contains("empreinte") {
        return ("hub_certificate", "Le hub a répondu, mais son certificat ne correspond pas à l'adresse saisie. Utiliser l'adresse exacte indiquée par le hub (le nom ou l'adresse IP de son certificat).".into(), true);
    }
    if all.contains("code du hub ne correspond pas") {
        return ("hub_code_mismatch", "Le code renvoyé par le hub n'est pas celui de cette station : demande abandonnée par sécurité. Réessayer ; si cela se répète, un appareil s'intercale peut-être entre la station et le hub.".into(), true);
    }
    if let Some(h) = all.split("HTTP ").nth(1).and_then(|x| x.get(..3)) {
        return match h {
            "404" | "405" => ("hub_not_found", "Un serveur répond à cette adresse, mais ce n'est pas un Hub de RTK Community (ou sa version est trop ancienne). Vérifier le port : le hub écoute en général sur 8443.".into(), false),
            "429" => ("hub_busy", "Le hub reçoit trop de demandes pour l'instant : réessayer dans une minute.".into(), true),
            "403" => ("hub_refused", "Le hub n'accepte pas de demande d'appairage pour l'instant : demander à son administrateur d'ouvrir l'appairage des stations.".into(), true),
            _ => ("hub_refused", format!("Le hub a refusé la demande (erreur {h}). Réessayer dans un moment ; si cela se répète, prévenir l'administrateur du hub."), true),
        };
    }
    if all.contains("illisible") || all.contains("incomplète") || all.contains("trop grande") {
        return ("hub_not_found", "Un serveur répond à cette adresse, mais pas comme un Hub de RTK Community. Vérifier l'adresse et le port.".into(), false);
    }
    ("pairing_failed", "La demande n'a pas pu être ouverte. Réessayer dans un moment ; le détail est dans le journal de la station.".into(), true)
}

pub(crate) fn client(ca: Option<&str>) -> Result<reqwest::Client> {
    let mut b = reqwest::Client::builder()
        .timeout(Duration::from_secs(10))
        .redirect(reqwest::redirect::Policy::none())
        .no_proxy()
        // Une connexion neuve par requête (voir `hub::Client::new`) : un hub coupé puis relancé
        // pendant l'appairage ne laisse aucune connexion morte à réutiliser.
        .pool_max_idle_per_host(0)
        .tls_info(true);
    if let Some(ca) = ca {
        b = b
            .tls_built_in_root_certs(false)
            .add_root_certificate(reqwest::Certificate::from_pem(ca.as_bytes())?);
    } else {
        // This client is used only once to commit the nonce. Its peer certificate is verified
        // below before any nonce reveal or token request. It is never retained in Session.
        b = b.danger_accept_invalid_certs(true);
    }
    Ok(b.build()?)
}

/// Le hub a répondu `429 too_many_requests` : trop de demandes d'appairage en attente (3 par
/// adresse, 10 en tout, contrat 20). Distinguée pour que la page dise quoi faire.
#[derive(Debug)]
pub struct HubBusy;

impl std::fmt::Display for HubBusy {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(
            "trop de demandes en attente sur le hub : attendre quelques minutes ou les faire refuser par l'opérateur",
        )
    }
}

impl std::error::Error for HubBusy {}

pub(crate) async fn body(mut r: reqwest::Response) -> Result<Value> {
    if r.status() == reqwest::StatusCode::TOO_MANY_REQUESTS {
        return Err(HubBusy.into());
    }
    if !r.status().is_success() {
        bail!("appairage refusé (HTTP {})", r.status().as_u16());
    }
    let mut bytes = Vec::new();
    while let Some(chunk) = r.chunk().await? {
        if bytes.len() + chunk.len() > MAX_BODY {
            bail!("réponse d'appairage trop grande");
        }
        bytes.extend_from_slice(&chunk);
    }
    serde_json::from_slice(&bytes).context("réponse d'appairage illisible")
}

fn text<'a>(v: &'a Value, key: &str) -> Result<&'a str> {
    v.get(key)
        .and_then(Value::as_str)
        .context("réponse d'appairage incomplète")
}

impl Session {
    pub fn is_expired(&self) -> bool {
        Instant::now() >= self.deadline
    }
    pub async fn start(address: &str, name: &str) -> Result<Self> {
        Self::start_with(address, name, &Value::Null).await
    }

    /// Demande d'appairage avec ce qui aide le hub à la valider (contrat 20, 11/11/2026) :
    /// position approchée (`lat`, `lon` arrondis au centième), récepteurs (4 au plus) et nom de
    /// base proposé (`mountpoints`, le premier). Champs facultatifs : un hub qui ne les connaît
    /// pas les ignore.
    pub async fn start_with(address: &str, name: &str, extra: &Value) -> Result<Self> {
        let url = origin(address)?;
        let origin = url.as_str().trim_end_matches('/').to_owned();
        let rng = ring::rand::SystemRandom::new();
        let document = ring::signature::Ed25519KeyPair::generate_pkcs8(&rng)
            .map_err(|_| anyhow::anyhow!("aléa indisponible"))?;
        let key = ring::signature::Ed25519KeyPair::from_pkcs8(document.as_ref())
            .map_err(|_| anyhow::anyhow!("clé indisponible"))?;
        let public = format!("ed25519:{}", B64.encode(key.public_key().as_ref()));
        let nonce: [u8; 16] = rand::random();
        let started = Instant::now();
        let response = client(None)?.post(format!("{origin}/api/v1/pairing"))
            .json(&{
                let mut body = json!({"station_pub":public, "commit":digest(&nonce), "name":name.chars().take(64).collect::<String>()});
                if let (Some(b), Some(x)) = (body.as_object_mut(), extra.as_object()) {
                    for (k, v) in x {
                        if matches!(
                            k.as_str(),
                            "lat" | "lon" | "receivers" | "mountpoints" | "pipelines"
                        ) {
                            b.insert(k.clone(), v.clone());
                        }
                    }
                }
                body
            })
            .send().await.context("hub injoignable")?;
        let leaf = response
            .extensions()
            .get::<reqwest::tls::TlsInfo>()
            .and_then(|t| t.peer_certificate())
            .context("certificat du serveur absent")?
            .to_vec();
        let opened = body(response).await?;
        let ca = text(&opened, "ca_pem")?.to_owned();
        let ca_der = rustls::pki_types::CertificateDer::from_pem_slice(ca.as_bytes())
            .context("AC invalide")?;
        let fp = digest(ca_der.as_ref());
        let advertised = text(&opened, "ca_fingerprint_sha256")?
            .replace(':', "")
            .to_ascii_lowercase();
        if fp != advertised {
            bail!("empreinte de l'AC incohérente");
        }
        let mut roots = rustls::RootCertStore::empty();
        roots.add(ca_der).context("AC refusée")?;
        #[expect(
            deprecated,
            reason = "ring reste le moteur de la référence ; en changer demanderait aws-lc-rs et modifierait la négociation TLS"
        )]
        let fournisseur = rustls::crypto::ring::default_provider();
        let verifier = rustls::client::WebPkiServerVerifier::builder_with_provider(
            Arc::new(roots),
            Arc::new(fournisseur),
        )
        .build()?;
        let server_name = rustls::pki_types::ServerName::try_from(
            url.host_str()
                .ok_or_else(|| anyhow::anyhow!("adresse du hub sans nom d'hôte"))?
                .to_owned(),
        )?;
        verifier
            .verify_server_cert(
                &rustls::pki_types::CertificateDer::from(leaf),
                &[],
                &server_name,
                &[],
                rustls::pki_types::UnixTime::now(),
            )
            .map_err(|_| {
                anyhow::anyhow!("le certificat du hub ne correspond pas à son AC ou à son adresse")
            })?;
        let id = text(&opened, "id")?;
        if !id.starts_with("pr1.")
            || id.len() > 64
            || !id
                .bytes()
                .all(|c| c.is_ascii_alphanumeric() || c == b'.' || c == b'_' || c == b'-')
        {
            bail!("identifiant de demande invalide");
        }
        let code = rtkc_pairing::code(
            &fp,
            &public,
            &B64.encode(nonce),
            text(&opened, "hub_nonce")?,
        )
        .map_err(anyhow::Error::msg)?;
        let session = Self {
            client: client(Some(&ca))?,
            key,
            origin,
            path: format!("/api/v1/pairing/{id}"),
            ca,
            deadline: started + Duration::from_secs(600),
            code,
        };
        let reveal = session
            .request(
                "POST",
                "/reveal",
                Some(json!({"station_nonce":B64.encode(nonce)})),
            )
            .await?;
        // `accepted` dès la révélation : validation automatique par le hub (contrat 20.5 bis).
        if text(&reveal, "code")? != session.code
            || !matches!(text(&reveal, "state")?, "pending" | "accepted")
        {
            bail!("le code du hub ne correspond pas à cette Station");
        }
        Ok(session)
    }

    async fn request(&self, method: &str, suffix: &str, value: Option<Value>) -> Result<Value> {
        if Instant::now() >= self.deadline {
            bail!("demande expirée");
        }
        let path = format!("{}{suffix}", self.path);
        let bytes = value
            .map(|v| serde_json::to_vec(&v))
            .transpose()?
            .unwrap_or_default();
        let t = horodate::Horodate::now().timestamp();
        let message = format!("rtkc-pairing-v1 {method} {path} {t} {}", digest(&bytes));
        let response = self
            .client
            .request(method.parse()?, format!("{}{path}", self.origin))
            .header("X-Pairing-Time", t.to_string())
            .header(
                "X-Pairing-Signature",
                B64.encode(self.key.sign(message.as_bytes()).as_ref()),
            )
            .header("Content-Type", "application/json")
            .body(bytes)
            .send()
            .await
            .map_err(|e| match crate::hub::certificate_refusal(&e) {
                // L'AC reçue à l'ouverture est épinglée : un autre certificat en cours de route
                // n'est pas une panne de réseau.
                Some(reason) => anyhow::anyhow!(reason),
                None => anyhow::Error::new(e.without_url()).context("hub injoignable"),
            })?;
        let result = body(response).await?;
        if Instant::now() >= self.deadline {
            bail!("demande expirée");
        }
        Ok(result)
    }

    /// Ce que le hub dit de sa décision (contrat 20) : `decided_by` (`admin`, `auto` ou rien),
    /// `reason`, `decided_at`, `message` ; texte borné, jamais de secret.
    pub fn decision(v: &Value) -> Value {
        let s = |k: &str| {
            v.get(k)
                .and_then(Value::as_str)
                .map(|x| x.chars().take(300).collect::<String>())
        };
        json!({
            "decided_by": s("decided_by").filter(|d| d == "admin" || d == "auto"),
            "reason": s("reason"),
            "decided_at": s("decided_at"),
            "message": s("message"),
        })
    }

    pub async fn poll(&self) -> Result<(String, Option<Binding>)> {
        self.poll_meta().await.map(|(s, b, _)| (s, b))
    }

    /// Comme `poll`, avec la décision du hub (`decision`).
    pub async fn poll_meta(&self) -> Result<(String, Option<Binding>, Value)> {
        let v = self.request("GET", "", None).await?;
        let state = text(&v, "state")?.to_owned();
        if ![
            "pending",
            "accepted",
            "refused",
            "expired",
            "done",
            "cancelled",
        ]
        .contains(&state.as_str())
        {
            bail!("état d'appairage inconnu");
        }
        let meta = Self::decision(&v);
        if state != "accepted" {
            return Ok((state, None, meta));
        }
        if text(&v, "code")? != self.code {
            bail!("code d'appairage modifié");
        }
        let h = v.get("hub").context("liaison absente")?;
        if text(h, "ca_pem")? != self.ca {
            bail!("AC modifiée");
        }
        let key = text(h, "update_signing_key")?;
        if rtkc_pairing::parse_pub(key).is_none() {
            bail!("clé de publication invalide");
        }
        let token = text(h, "token")?;
        check_token(token)?;
        let mp = text(h, "mountpoint")?;
        check_mountpoint(mp)?;
        let mut bases = Vec::new();
        for b in h
            .get("bases")
            .and_then(Value::as_array)
            .map(Vec::as_slice)
            .unwrap_or_default()
            .iter()
            .take(16)
        {
            let m = text(b, "mountpoint")?;
            check_mountpoint(m)?;
            let t = text(b, "token")?;
            check_token(t)?;
            let source = match (
                b.get("source_user").and_then(Value::as_str),
                b.get("source_password").and_then(Value::as_str),
            ) {
                (Some(u), Some(p))
                    if !u.is_empty()
                        && u.len() <= 100
                        && !p.is_empty()
                        && p.len() <= 200
                        && !u.contains(char::is_whitespace)
                        && !p.contains(char::is_whitespace) =>
                {
                    Some((u.to_owned(), p.to_owned()))
                }
                _ => None,
            };
            bases.push(BaseLink {
                pipeline: b.get("pipeline").and_then(Value::as_str).map(str::to_owned),
                mountpoint: m.into(),
                token: t.into(),
                source,
            });
        }
        if bases.is_empty() {
            bases.push(BaseLink {
                pipeline: None,
                mountpoint: mp.into(),
                token: token.into(),
                source: None,
            });
        }
        let caster_port = h
            .get("caster_port")
            .and_then(Value::as_u64)
            .and_then(|p| u16::try_from(p).ok())
            .filter(|p| *p > 0)
            .unwrap_or(2101);
        Ok((
            state,
            Some(Binding {
                url: self.origin.clone(),
                mountpoint: mp.into(),
                token: token.into(),
                ca_pem: self.ca.clone(),
                update_signing_key: key.into(),
                bases,
                caster_port,
            }),
            meta,
        ))
    }

    /// Annule la demande sur le hub (`POST …/withdraw`, contrat 20) : la carte disparaît chez
    /// l'opérateur et la place est rendue tout de suite. Une demande déjà close sur le hub
    /// (refusée, expirée, annulée) n'est pas une erreur. Délai court : un hub injoignable ne doit
    /// pas faire attendre l'annulation locale.
    pub async fn cancel(&self) -> Result<String> {
        let v = tokio::time::timeout(
            Duration::from_secs(5),
            self.request("POST", "/withdraw", Some(json!({}))),
        )
        .await
        .map_err(|_| anyhow::anyhow!("hub injoignable : délai dépassé"))??;
        let state = text(&v, "state")?;
        if !["cancelled", "refused", "expired"].contains(&state) {
            bail!("annulation non acquittée");
        }
        Ok(state.to_owned())
    }

    pub async fn confirm(&self) -> Result<()> {
        let v = self.request("POST", "/confirm", Some(json!({}))).await?;
        if text(&v, "state")? != "done" {
            bail!("confirmation non acquittée");
        }
        Ok(())
    }
}

fn check_token(t: &str) -> Result<()> {
    if !t.starts_with("st1.") || t.len() > 4096 || t.contains(char::is_whitespace) {
        bail!("jeton invalide");
    }
    Ok(())
}

fn check_mountpoint(mp: &str) -> Result<()> {
    if mp.is_empty()
        || mp.len() > 100
        || !mp
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || b"_-".contains(&c))
    {
        bail!("point de montage invalide");
    }
    Ok(())
}

/// Nom de base proposé pour un récepteur : le point de montage de son premier caster (le nom
/// qu'il porte déjà, ex. EXA), sinon son identifiant en majuscules, réduit aux caractères admis.
pub fn proposed_mountpoint(p: &crate::config::Pipeline) -> String {
    let from_caster = p.outputs.iter().find_map(|o| match o {
        crate::config::Output::Ntrip { mountpoint, .. } => Some(mountpoint.clone()),
        _ => None,
    });
    let raw = from_caster.unwrap_or_else(|| p.id.to_ascii_uppercase());
    let m: String = raw
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() || c == '_' || c == '-' {
                c
            } else {
                '-'
            }
        })
        .take(100)
        .collect();
    if m.is_empty() {
        "BASE".into()
    } else {
        m
    }
}

/// Ce que le hub a remis, en changement de réglages : une liaison par récepteur de la démarche
/// (le hub les nomme ; un hub d'avant n'en rend qu'une, pour le premier) et, quand le hub a
/// généré des identifiants de source, la sortie vers son caster (nom d'hôte de l'adresse
/// d'appairage, port annoncé), si l'édition a encore la place pour un caster.
pub fn paired_change(
    cfg: &crate::config::Config,
    edition: crate::Edition,
    pipelines: &[String],
    replace: bool,
    expected_config: &str,
    b: Binding,
) -> Option<crate::settings::Change> {
    use crate::config::Output;
    let mut links: Vec<(String, BaseLink)> = Vec::new();
    for (i, l) in b.bases.into_iter().enumerate() {
        let id = match &l.pipeline {
            Some(p) if pipelines.contains(p) => p.clone(),
            Some(_) => return None,
            None if i == 0 => pipelines[0].clone(),
            None => return None,
        };
        if links.iter().any(|(x, _)| *x == id) {
            return None;
        }
        links.push((id, l));
    }
    let host = reqwest::Url::parse(&b.url)
        .ok()
        .and_then(|u| u.host_str().map(|h| h.trim_matches(['[', ']']).to_owned()))?;
    let simple = cfg.mode(edition) == crate::mode::Mode::Simple;
    let casters = links
        .iter()
        .filter_map(|(id, l)| {
            let (user, password) = l.source.clone()?;
            let p = cfg.pipelines.iter().find(|p| p.id == *id)?;
            let same = |o: &Output| matches!(o, Output::Ntrip { host: h, port, mountpoint, .. } if *h == host && *port == b.caster_port && *mountpoint == l.mountpoint);
            let n = p.outputs.iter().filter(|o| matches!(o, Output::Ntrip { .. })).count();
            if simple && !p.outputs.iter().any(same) && n >= crate::config::MAX_STATION_OUTPUTS {
                tracing::warn!("{id} : sortie vers le caster du hub non ajoutée (trois casters déjà)");
                return None;
            }
            Some(crate::settings::HubCaster {
                pipeline: id.clone(),
                host: host.clone(),
                port: b.caster_port,
                mountpoint: l.mountpoint.clone(),
                user,
                password,
            })
        })
        .collect();
    let mut it = links.into_iter();
    let (first, l0) = it.next()?;
    Some(crate::settings::Change::HubPaired {
        pipeline: first,
        url: b.url,
        token: l0.token,
        ca_pem: b.ca_pem,
        signing_key: b.update_signing_key,
        replace,
        expected_config: expected_config.to_owned(),
        more: it.map(|(id, l)| (id, l.token)).collect(),
        casters,
    })
}

/// Ce qui aide le hub à valider la demande (contrat 20) : position approchée au centième, modèles
/// des récepteurs (texte, 4 au plus), un nom de base proposé par récepteur de la démarche (nom de
/// son caster actuel, ex. EXA ; distincts) et, s'il y en a plusieurs, leurs identifiants.
pub fn request_extra(cfg: &crate::config::Config, ids: &[String]) -> Value {
    let p = cfg.pipelines.iter().find(|p| Some(&p.id) == ids.first());
    let llh = p
        .and_then(|p| p.station.as_ref())
        .and_then(|s| s.position_ecef())
        .map(|e| {
            gnss_codec::geo::ecef_to_llh(gnss_codec::geo::Ecef {
                x: e[0],
                y: e[1],
                z: e[2],
            })
        });
    // Le hub attend des textes (`receivers: ["UM980", …]`) : un objet ferait refuser la demande.
    // Seulement les récepteurs de la démarche (cochés et branchés), tous.
    let receivers: Vec<String> = ids
        .iter()
        .filter_map(|id| cfg.pipelines.iter().find(|p| p.id == *id))
        .map(|q| {
            q.station
                .as_ref()
                .and_then(|s| s.receiver.clone())
                .unwrap_or_else(|| q.id.clone())
        })
        .collect();
    let mut mounts: Vec<String> = Vec::new();
    for id in ids {
        let mut m = cfg
            .pipelines
            .iter()
            .find(|p| p.id == *id)
            .map(proposed_mountpoint)
            .unwrap_or_default();
        if mounts.contains(&m) {
            m = format!("{m}-{}", mounts.len() + 1);
        }
        mounts.push(m);
    }
    let mut v = json!({
        "lat": llh.map(|l| (l.lat * 100.0).round() / 100.0),
        "lon": llh.map(|l| (l.lon * 100.0).round() / 100.0),
        "receivers": receivers,
        "mountpoints": mounts,
    });
    if ids.len() > 1 {
        v["pipelines"] = json!(ids);
    }
    v
}

/// Optimistic configuration identity, checked again under the configuration write lock.
pub fn config_fingerprint(config: &crate::config::Config) -> Result<String> {
    Ok(digest(&serde_json::to_vec(config)?))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn decision_du_hub_lue_bornee_et_facultative() {
        let d = Session::decision(
            &json!({"state":"pending","decided_by":"auto","message":"validée automatiquement","reason":null,"decided_at":"2026-11-11T10:00:00Z"}),
        );
        assert_eq!(d["decided_by"], "auto");
        assert_eq!(d["message"], "validée automatiquement");
        // Valeur inconnue ignorée ; hub ancien sans ces champs : tout est nul.
        assert!(Session::decision(&json!({"decided_by":"robot"}))["decided_by"].is_null());
        let old = Session::decision(&json!({"state":"pending"}));
        assert!(old["message"].is_null() && old["decided_by"].is_null());
        let long = "x".repeat(1000);
        assert_eq!(
            Session::decision(&json!({"reason": long}))["reason"]
                .as_str()
                .unwrap()
                .len(),
            300
        );
    }

    #[test]
    fn binding_requires_fresh_config_and_explicit_replacement() {
        let d = tempfile::tempdir().unwrap();
        let path = d.path().join("station.toml");
        std::fs::write(&path,"[[pipeline]]\nid=\"base\"\nenabled=false\n[[pipeline.input]]\nkind=\"tcp\"\naddress=\"127.0.0.1:1\"\n").unwrap();
        let cfg = crate::config::Config::load(&path).unwrap();
        let make = |replace, expected| crate::settings::Change::HubPaired {
            pipeline: "base".into(),
            url: "https://127.0.0.1:8443".into(),
            token: "st1.fixture.secret".into(),
            ca_pem: "-----BEGIN CERTIFICATE-----\nfixture\n-----END CERTIFICATE-----".into(),
            signing_key: format!("ed25519:{}", B64.encode([1; 32])),
            replace,
            expected_config: expected,
            more: vec![],
            casters: vec![],
        };
        crate::settings::rewrite(
            &path,
            crate::Edition::Station,
            &make(false, config_fingerprint(&cfg).unwrap()),
        )
        .unwrap();
        let first = std::fs::read(&path).unwrap();
        let cfg = crate::config::Config::load(&path).unwrap();
        let secret_path = d.path().join(&cfg.hub[0].token_file);
        let secret = std::fs::read(&secret_path).unwrap();
        assert!(!cfg.hub[0].receiver_updates);
        assert!(
            !cfg.hub[0].update,
            "pas de mise à jour à distance sans accord"
        );
        assert!(crate::settings::rewrite(
            &path,
            crate::Edition::Station,
            &make(false, config_fingerprint(&cfg).unwrap())
        )
        .is_err());
        assert!(crate::settings::rewrite(
            &path,
            crate::Edition::Station,
            &make(true, "stale".into())
        )
        .is_err());
        assert_eq!(std::fs::read(&path).unwrap(), first);
        assert_eq!(std::fs::read(&secret_path).unwrap(), secret);
        crate::settings::rewrite(
            &path,
            crate::Edition::Station,
            &make(true, config_fingerprint(&cfg).unwrap()),
        )
        .unwrap();
        let new = crate::config::Config::load(&path).unwrap();
        assert_ne!(new.hub[0].token_file, cfg.hub[0].token_file);
        // Accord du propriétaire : un interrupteur, pour toute la liaison.
        crate::settings::rewrite(
            &path,
            crate::Edition::Station,
            &crate::settings::Change::HubStationUpdates { enabled: true },
        )
        .unwrap();
        assert!(crate::config::Config::load(&path).unwrap().hub[0].update);
        assert_eq!(std::fs::read(&secret_path).unwrap(), secret);
        assert!(
            serde_json::from_value::<crate::settings::Change>(json!({"op":"hub_paired"})).is_err()
        );
    }

    #[test]
    fn addresses_reject_credentials_paths_and_plaintext() {
        for u in [
            "http://127.0.0.1:8443",
            "https://user:pass@127.0.0.1",
            "https://127.0.0.1/path",
            "https://127.0.0.1?token=x",
            "https://127.0.0.1#x",
        ] {
            assert!(origin(u).is_err());
        }
        assert!(origin("https://127.0.0.1:8443").is_ok());
    }

    #[test]
    fn adresse_saisie_ramenee_a_son_origine_ou_refusee_en_mots_simples() {
        for (input, want) in [
            ("https://192.0.2.8:8443", "https://192.0.2.8:8443"),
            ("  https://192.0.2.8:8443/ ", "https://192.0.2.8:8443"),
            ("192.0.2.8:8443", "https://192.0.2.8:8443"),
            ("hub.local:8443", "https://hub.local:8443"),
            ("HTTPS://Hub.Example:8443", "https://hub.example:8443"),
            ("https://[2001:db8::1]:8443", "https://[2001:db8::1]:8443"),
        ] {
            assert_eq!(normalize_address(input).as_deref(), Ok(want), "{input}");
        }
        let e = normalize_address("").unwrap_err();
        assert!(
            e.contains("manquante") && e.contains("https://192.0.2.8:8443"),
            "{e}"
        );
        let e = normalize_address("http://192.0.2.8:8443").unwrap_err();
        assert!(e.contains("essayer https://192.0.2.8:8443"), "{e}");
        let e = normalize_address("https://192.0.2.8:8443/admin/#/bases").unwrap_err();
        assert!(
            e.contains("sans chemin") && e.contains("https://192.0.2.8:8443"),
            "{e}"
        );
        let e = normalize_address("https://moi:secret@192.0.2.8:8443").unwrap_err();
        assert!(e.contains("mot de passe") && !e.contains("secret"), "{e}");
        assert!(normalize_address("https://").is_err());
    }

    #[test]
    fn echecs_expliques_avec_quoi_verifier() {
        let e = anyhow::anyhow!("connexion refusée").context("hub injoignable");
        assert_eq!(explain(&e).0, "hub_unreachable");
        assert!(explain(&e).1.contains("8443"));
        let e = anyhow::anyhow!("le certificat du hub ne correspond pas à son AC ou à son adresse");
        assert_eq!(explain(&e).0, "hub_certificate");
        assert_eq!(
            explain(&anyhow::anyhow!("appairage refusé (HTTP 404)")).0,
            "hub_not_found"
        );
        assert_eq!(
            explain(&anyhow::anyhow!("appairage refusé (HTTP 403)")).0,
            "hub_refused"
        );
        assert_eq!(
            explain(&anyhow::anyhow!("appairage refusé (HTTP 503)")).0,
            "hub_refused"
        );
        assert_eq!(
            explain(&anyhow::anyhow!("réponse d'appairage illisible")).0,
            "hub_not_found"
        );
        assert_eq!(explain(&anyhow::anyhow!("autre")).0, "pairing_failed");
    }

    #[test]
    fn derniere_adresse_gardee_et_hubs_connus_proposes() {
        let dir = tempfile::tempdir().unwrap();
        let cfg = crate::config::Config::parse(
            "[station]\nname = \"x\"\n[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5015\"\n",
        )
        .unwrap();
        assert_eq!(hint(dir.path(), &cfg), json!({"known": [], "last": null}));
        remember(dir.path(), "https://192.0.2.8:8443");
        assert_eq!(hint(dir.path(), &cfg)["last"], "https://192.0.2.8:8443");
    }
}

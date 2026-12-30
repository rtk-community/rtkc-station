//! Client, source et lecture de sourcetable NTRIP v1/v2, asynchrones (tokio).
//!
//! - [`Client`] : s'abonne à un mountpoint, peut renvoyer des phrases GGA (base NEAR/VRS).
//! - [`Source`] : pousse un flux vers un caster (POST v2 ou SOURCE v1).
//! - [`fetch_sourcetable`] : lit et analyse la sourcetable d'un caster.
//!
//! Transport : TCP, ou TLS ([`Endpoint::tls`]) avec vérification du certificat du caster par les
//! autorités publiques (Mozilla, `webpki-roots`), auxquelles peut s'ajouter une autorité privée
//! fournie en PEM ([`Endpoint::ca_pem`]). Aucune option ne désactive la vérification.
// Hors essais, pas d'`unwrap()` : une donnée inattendue devient une erreur, pas une panique.
#![cfg_attr(
    not(test),
    deny(
        clippy::unwrap_used,
        clippy::indexing_slicing,
        clippy::arithmetic_side_effects,
        clippy::panic,
        clippy::unreachable,
        clippy::string_slice
    )
)]

use base64::Engine;
use std::sync::Arc;
use std::time::Duration;
use thiserror::Error;
use tokio::io::{
    AsyncBufReadExt, AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt, BufReader, ReadHalf,
    WriteHalf,
};
use tokio::net::TcpStream;

/// Connexion au caster, en clair ou chiffrée.
pub trait Conn: AsyncRead + AsyncWrite + Unpin + Send {}
impl<T: AsyncRead + AsyncWrite + Unpin + Send> Conn for T {}
type Stream = Box<dyn Conn>;
type OwnedReadHalf = ReadHalf<Stream>;
type OwnedWriteHalf = WriteHalf<Stream>;

pub const USER_AGENT: &str = concat!("NTRIP RtkcHub/", env!("CARGO_PKG_VERSION"));
/// User-agent des connexions internes du hub (QC, relais, inspection) : exclues des statistiques d'usage.
pub const INTERNAL_USER_AGENT: &str = concat!("NTRIP RtkcHub-internal/", env!("CARGO_PKG_VERSION"));

#[derive(Debug, Error)]
pub enum NtripError {
    #[error("connexion impossible à {0} : {1}")]
    Connect(String, std::io::Error),
    #[error("délai dépassé ({0})")]
    Timeout(&'static str),
    #[error("authentification refusée (401)")]
    Unauthorized,
    #[error("mountpoint inconnu ou inactif : le caster a renvoyé sa sourcetable")]
    MountpointNotFound,
    #[error("point de montage déjà alimenté (409)")]
    Conflict,
    #[error("réponse inattendue du caster : {0}")]
    BadResponse(String),
    #[error("TLS : {0}")]
    Tls(String),
    #[error("requête refusée : {0} contient un caractère interdit (fin de ligne, contrôle)")]
    BadRequest(&'static str),
    #[error(transparent)]
    Io(#[from] std::io::Error),
}

pub type Result<T> = std::result::Result<T, NtripError>;

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Version {
    V1,
    #[default]
    V2,
}

/// Adresse d'un caster et identifiants.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Endpoint {
    pub host: String,
    pub port: u16,
    pub user: Option<String>,
    pub password: Option<String>,
    /// User-agent envoyé (défaut : [`USER_AGENT`]).
    pub agent: Option<String>,
    /// NTRIP sur TLS (certificat du caster vérifié).
    pub tls: bool,
    /// Autorité de certification privée (PEM), ajoutée aux autorités publiques.
    pub ca_pem: Option<Vec<u8>>,
}

impl Endpoint {
    pub fn new(host: impl Into<String>, port: u16) -> Self {
        Self {
            host: host.into(),
            port,
            user: None,
            password: None,
            agent: None,
            tls: false,
            ca_pem: None,
        }
    }

    /// Active TLS (autorités publiques, plus `ca_pem` si fourni).
    pub fn with_tls(mut self, ca_pem: Option<Vec<u8>>) -> Self {
        self.tls = true;
        self.ca_pem = ca_pem;
        self
    }

    pub fn with_auth(mut self, user: impl Into<String>, password: impl Into<String>) -> Self {
        self.user = Some(user.into());
        self.password = Some(password.into());
        self
    }

    /// Marque la connexion comme interne au hub (exclue des statistiques d'usage).
    pub fn internal(mut self) -> Self {
        self.agent = Some(INTERNAL_USER_AGENT.to_string());
        self
    }

    fn agent(&self) -> &str {
        self.agent.as_deref().unwrap_or(USER_AGENT)
    }

    fn basic_auth(&self) -> Option<String> {
        let pw = self.password.as_deref()?;
        let user = self.user.as_deref().unwrap_or("");
        Some(base64::engine::general_purpose::STANDARD.encode(format!("{user}:{pw}")))
    }

    fn addr(&self) -> String {
        format!("{}:{}", self.host, self.port)
    }
}

/// Refuse les caractères de contrôle (CR, LF…) dans un élément recopié dans la requête : un
/// point de montage, un identifiant ou une GGA venus d'ailleurs (sourcetable amont, saisie,
/// rover) ne doivent pas pouvoir ajouter une ligne d'en-tête ou une seconde requête.
fn check_field(what: &'static str, v: &str) -> Result<()> {
    if v.bytes().any(|b| b < 0x20 || b == 0x7f) {
        return Err(NtripError::BadRequest(what));
    }
    Ok(())
}

/// Contrôle de tout ce qu'une requête recopie de l'adresse du caster.
fn check_request(ep: &Endpoint, mountpoint: &str) -> Result<()> {
    check_field("le point de montage", mountpoint)?;
    check_field("le nom du caster", &ep.host)?;
    check_field("l'agent", ep.agent())?;
    check_field("l'identifiant", ep.user.as_deref().unwrap_or(""))?;
    check_field("le mot de passe", ep.password.as_deref().unwrap_or(""))
}

const CONNECT_TIMEOUT: Duration = Duration::from_secs(10);
const HEADER_TIMEOUT: Duration = Duration::from_secs(15);

async fn connect(ep: &Endpoint) -> Result<Stream> {
    let s = tokio::time::timeout(CONNECT_TIMEOUT, TcpStream::connect(ep.addr()))
        .await
        .map_err(|_| NtripError::Timeout("connexion"))?
        .map_err(|e| NtripError::Connect(ep.addr(), e))?;
    let _ = s.set_nodelay(true);
    if !ep.tls {
        return Ok(Box::new(s));
    }
    let cfg = tls_config(ep.ca_pem.as_deref())?;
    let name = rustls::pki_types::ServerName::try_from(ep.host.clone())
        .map_err(|_| NtripError::Tls(format!("nom de caster invalide : {}", ep.host)))?;
    let tls = tokio::time::timeout(
        CONNECT_TIMEOUT,
        tokio_rustls::TlsConnector::from(cfg).connect(name, s),
    )
    .await
    .map_err(|_| NtripError::Timeout("négociation TLS"))?
    .map_err(|e| NtripError::Tls(e.to_string()))?;
    Ok(Box::new(tls))
}

/// Configuration TLS du client : autorités publiques, plus l'autorité privée donnée s'il y en a une.
fn tls_config(ca_pem: Option<&[u8]>) -> Result<Arc<rustls::ClientConfig>> {
    let mut roots = rustls::RootCertStore::empty();
    roots.extend(webpki_roots::TLS_SERVER_ROOTS.iter().cloned());
    let public = roots.len();
    if let Some(pem) = ca_pem {
        {
            let mut rd = std::io::BufReader::new(pem);
            for c in rustls_pemfile::certs(&mut rd) {
                let c = c.map_err(|e| NtripError::Tls(format!("AC illisible : {e}")))?;
                roots
                    .add(c)
                    .map_err(|e| NtripError::Tls(format!("AC refusée : {e}")))?;
            }
            if roots.len() == public {
                return Err(NtripError::Tls("aucun certificat dans l'AC fournie".into()));
            }
        }
    }
    #[expect(
        deprecated,
        reason = "ring reste le moteur de la référence ; en changer demanderait aws-lc-rs et modifierait la négociation TLS"
    )]
    let fournisseur = rustls::crypto::ring::default_provider();
    let cfg = rustls::ClientConfig::builder_with_provider(Arc::new(fournisseur))
        .with_safe_default_protocol_versions()
        .map_err(|e| NtripError::Tls(e.to_string()))?
        .with_root_certificates(roots)
        .with_no_client_auth();
    Ok(Arc::new(cfg))
}

/// Réponse d'en-tête analysée.
#[derive(Debug)]
struct Head {
    status: u16,
    chunked: bool,
    content_length: Option<usize>,
    sourcetable: bool,
    /// `ICY 200` dont la ligne vide facultative n'était pas encore reçue : à retirer du début du
    /// flux si elle arrive ensuite (un flux RTCM ne commence jamais par CR LF).
    icy_separator_pending: bool,
}

/// Longueur maximale d'une ligne d'en-tête ou d'une taille de bloc : un caster défaillant (ou un
/// intermédiaire hostile en clair) qui n'envoie jamais de fin de ligne ne doit pas faire grossir la
/// mémoire sans limite.
const MAX_LINE: u64 = 8 * 1024;
/// Taille maximale d'une sourcetable (les plus grandes tables publiques font quelques Mo).
const MAX_SOURCETABLE: usize = 8 << 20;

/// Lit une ligne d'au plus `max` octets. `None` : fin de flux avant tout octet.
async fn read_line_limited<R: tokio::io::AsyncBufRead + Unpin>(
    r: &mut R,
    max: u64,
) -> Result<Option<String>> {
    let mut buf = Vec::new();
    let n = (&mut *r).take(max).read_until(b'\n', &mut buf).await?;
    if n == 0 {
        return Ok(None);
    }
    if !buf.ends_with(b"\n") && n as u64 >= max {
        return Err(NtripError::BadResponse(format!(
            "ligne de plus de {max} octets"
        )));
    }
    Ok(Some(
        String::from_utf8_lossy(&buf)
            .trim_end_matches(['\r', '\n'])
            .to_string(),
    ))
}

/// Comme [`read_line_limited`], mais ce qui est déjà lu d'une ligne incomplète reste dans
/// `partial` : la future peut être abandonnée à tout moment (`select!`, délai) sans perdre
/// d'octets. Entre `fill_buf` et `consume` il n'y a aucun point d'attente.
async fn read_line_resumable<R: tokio::io::AsyncBufRead + Unpin>(
    r: &mut R,
    partial: &mut Vec<u8>,
    max: usize,
) -> Result<Option<String>> {
    loop {
        let avail = r.fill_buf().await?;
        if avail.is_empty() && partial.is_empty() {
            return Ok(None);
        }
        let (take, complete) = match avail.iter().position(|&b| b == b'\n') {
            Some(i) => (i.saturating_add(1), true),
            // Fin de flux au milieu d'une ligne : rendue telle quelle.
            None => (avail.len(), avail.is_empty()),
        };
        if take > max.saturating_sub(partial.len()) || partial.len() > max {
            partial.clear();
            return Err(NtripError::BadResponse(format!(
                "ligne de plus de {max} octets"
            )));
        }
        partial.extend_from_slice(
            avail
                .get(..take)
                .ok_or_else(|| NtripError::BadResponse("longueur de ligne invalide".into()))?,
        );
        r.consume(take);
        if complete {
            let line = String::from_utf8_lossy(partial)
                .trim_end_matches(['\r', '\n'])
                .to_string();
            partial.clear();
            return Ok(Some(line));
        }
    }
}

async fn read_line(r: &mut BufReader<OwnedReadHalf>) -> Result<String> {
    read_line_limited(r, MAX_LINE)
        .await?
        .ok_or_else(|| NtripError::BadResponse("connexion fermée par le caster".into()))
}

async fn read_head(r: &mut BufReader<OwnedReadHalf>) -> Result<Head> {
    tokio::time::timeout(HEADER_TIMEOUT, async {
        let first = read_line(r).await?;
        let mut head = Head {
            status: 0,
            chunked: false,
            content_length: None,
            sourcetable: false,
            icy_separator_pending: false,
        };
        if first.starts_with("ICY 200") {
            head.status = 200;
            // Certains casters ajoutent une ligne vide, d'autres non (NTRIP 1 : « ICY 200 OK » puis
            // plus rien vers une source). On ne l'avale que si elle est déjà reçue : l'attendre
            // bloquerait une source jusqu'au délai d'en-tête.
            if r.buffer().starts_with(b"\r\n") {
                r.consume(2);
            } else {
                head.icy_separator_pending = true;
            }
            return Ok(head);
        }
        if first.starts_with("SOURCETABLE 200") {
            head.status = 200;
            head.sourcetable = true;
        } else if let Some(rest) = first.strip_prefix("HTTP/1.") {
            head.status = rest.get(2..5).and_then(|s| s.parse().ok()).unwrap_or(0);
        } else if first.starts_with("ERROR - Bad Password") || first.contains("401") {
            return Err(NtripError::Unauthorized);
        } else if first.starts_with("ERROR - Mount Point Taken") {
            // NTRIP 1 : point de montage déjà alimenté (ou refusé à cette source).
            return Err(NtripError::Conflict);
        } else {
            return Err(NtripError::BadResponse(first));
        }
        loop {
            let line = read_line(r).await?;
            if line.is_empty() {
                break;
            }
            if let Some((k, v)) = line.split_once(':') {
                let (k, v) = (k.trim().to_ascii_lowercase(), v.trim());
                match k.as_str() {
                    "transfer-encoding" => head.chunked = v.eq_ignore_ascii_case("chunked"),
                    "content-length" => head.content_length = v.parse().ok(),
                    "content-type" if v.contains("sourcetable") => head.sourcetable = true,
                    _ => {}
                }
            }
        }
        Ok(head)
    })
    .await
    .map_err(|_| NtripError::Timeout("en-têtes"))?
}

fn status_error(status: u16, body_hint: &str) -> NtripError {
    match status {
        401 => NtripError::Unauthorized,
        404 => NtripError::MountpointNotFound,
        409 => NtripError::Conflict,
        s => NtripError::BadResponse(format!("statut HTTP {s} {body_hint}")),
    }
}

/// Lecture d'un corps « chunked » (NTRIP v2 / HTTP 1.1).
#[derive(Debug, Default)]
struct Chunked {
    remaining: usize,
    done: bool,
    /// Début d'une ligne de taille de bloc déjà reçu (lecture abandonnée puis reprise).
    line: Vec<u8>,
}

/// Abonnement à un mountpoint.
pub struct Client {
    reader: BufReader<OwnedReadHalf>,
    writer: OwnedWriteHalf,
    chunked: Option<Chunked>,
    /// Octets de la ligne vide d'un `ICY 200` encore attendus en tête du flux (2 : CR LF, 1 : LF).
    icy_separator: u8,
    pub mountpoint: String,
}

impl Client {
    /// Se connecte et s'abonne à `mountpoint`. `gga` est envoyé juste après l'en-tête (NEAR/VRS).
    pub async fn connect(
        ep: &Endpoint,
        mountpoint: &str,
        version: Version,
        gga: Option<&str>,
    ) -> Result<Self> {
        check_request(ep, mountpoint)?;
        if let Some(g) = gga {
            check_field("la GGA", g.trim_end())?;
        }
        let stream = connect(ep).await?;
        let (rd, mut wr) = tokio::io::split(stream);
        let mut req = format!(
            "GET /{mountpoint} HTTP/1.1\r\nHost: {}\r\nUser-Agent: {}\r\n",
            ep.host,
            ep.agent()
        );
        if version == Version::V2 {
            req.push_str("Ntrip-Version: Ntrip/2.0\r\nConnection: close\r\n");
        }
        if let Some(a) = ep.basic_auth() {
            req.push_str(&format!("Authorization: Basic {a}\r\n"));
        }
        if let Some(g) = gga {
            if version == Version::V2 {
                req.push_str(&format!("Ntrip-GGA: {}\r\n", g.trim_end()));
            }
        }
        req.push_str("\r\n");
        wr.write_all(req.as_bytes()).await?;
        if let (Some(g), Version::V1) = (gga, version) {
            wr.write_all(g.as_bytes()).await?;
        }
        let mut reader = BufReader::with_capacity(16 * 1024, rd);
        let head = read_head(&mut reader).await?;
        if head.sourcetable {
            return Err(NtripError::MountpointNotFound);
        }
        if head.status != 200 {
            return Err(status_error(head.status, mountpoint));
        }
        let mut c = Client {
            reader,
            writer: wr,
            chunked: head.chunked.then(Chunked::default),
            icy_separator: if head.icy_separator_pending { 2 } else { 0 },
            mountpoint: mountpoint.into(),
        };
        // Le caster d'origine relit le GGA sur la connexion : on le renvoie aussi en v2.
        if let (Some(g), Version::V2) = (gga, version) {
            c.send_gga(g).await?;
        }
        Ok(c)
    }

    /// Envoie une phrase NMEA au caster (mise à jour de position pour NEAR/VRS).
    pub async fn send_gga(&mut self, gga: &str) -> Result<()> {
        check_field("la GGA", gga.trim_end())?;
        let mut s = gga.trim_end().to_string();
        s.push_str("\r\n");
        self.writer.write_all(s.as_bytes()).await?;
        Ok(())
    }

    /// Lit des octets du flux de corrections. 0 = fin de flux.
    pub async fn read(&mut self, buf: &mut [u8]) -> Result<usize> {
        // Ligne vide d'un `ICY 200` arrivée après l'en-tête (écriture séparée du caster) : retirée
        // pour que le consommateur ne reçoive que le flux (revue du 7/11).
        while self.icy_separator > 0 {
            let avail = self.reader.fill_buf().await?;
            let Some(&b) = avail.first() else {
                return Ok(0);
            };
            let want = if self.icy_separator == 2 {
                b'\r'
            } else {
                b'\n'
            };
            if b == want {
                self.reader.consume(1);
                self.icy_separator = self.icy_separator.saturating_sub(1);
            } else {
                self.icy_separator = 0;
            }
        }
        let Some(ch) = self.chunked.as_mut() else {
            return Ok(self.reader.read(buf).await?);
        };
        loop {
            if ch.done {
                return Ok(0);
            }
            if ch.remaining == 0 {
                // Lecture reprenable : `read` est souvent appelé dans un `select!` ou sous un délai,
                // et une ligne de taille coupée entre deux segments TCP perdait son début à
                // l'abandon (« 1a4 » lu comme « 4 » : flux décalé, RTCM pris pour des tailles).
                let Some(line) = read_line_resumable(&mut self.reader, &mut ch.line, 1024).await?
                else {
                    return Ok(0);
                };
                let line = line.trim();
                if line.is_empty() {
                    continue; // CRLF de fin du bloc précédent
                }
                let size_hex = line.split(';').next().unwrap_or("");
                ch.remaining = usize::from_str_radix(size_hex, 16).map_err(|_| {
                    NtripError::BadResponse(format!("taille de bloc invalide : {line}"))
                })?;
                if ch.remaining == 0 {
                    ch.done = true;
                    return Ok(0);
                }
            }
            let n = buf.len().min(ch.remaining);
            let got = self
                .reader
                .read(buf.get_mut(..n).ok_or_else(|| {
                    NtripError::BadResponse("longueur de lecture invalide".into())
                })?)
                .await?;
            if got == 0 {
                return Ok(0);
            }
            ch.remaining = ch
                .remaining
                .checked_sub(got)
                .ok_or_else(|| NtripError::BadResponse("bloc NTRIP incohérent".into()))?;
            return Ok(got);
        }
    }
}

/// Flux poussé vers un caster sous un mountpoint.
pub struct Source {
    writer: OwnedWriteHalf,
    _reader: BufReader<OwnedReadHalf>,
    /// NTRIP 2 : corps en `Transfer-Encoding: chunked` (RFC 9112 : sans cadrage, un corps de
    /// requête est de longueur nulle, et un caster strict ou un frontal HTTP coupe le flux).
    chunked: bool,
    pub mountpoint: String,
}

impl Source {
    /// Ouvre la connexion de source. En v2 : `POST /mount` + Basic, corps par blocs ; en v1 :
    /// `SOURCE <mot de passe> /mount`.
    pub async fn connect(ep: &Endpoint, mountpoint: &str, version: Version) -> Result<Self> {
        check_request(ep, mountpoint)?;
        let stream = connect(ep).await?;
        let (rd, mut wr) = tokio::io::split(stream);
        let req = match version {
            Version::V2 => {
                let auth = ep.basic_auth().ok_or(NtripError::Unauthorized)?;
                format!(
                    "POST /{mountpoint} HTTP/1.1\r\nHost: {}\r\nNtrip-Version: Ntrip/2.0\r\nUser-Agent: {}\r\nAuthorization: Basic {auth}\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n\r\n",
                    ep.host,
                    ep.agent()
                )
            }
            Version::V1 => format!(
                "SOURCE {} /{mountpoint}\r\nSource-Agent: {}\r\n\r\n",
                ep.password.as_deref().unwrap_or(""),
                ep.agent()
            ),
        };
        wr.write_all(req.as_bytes()).await?;
        let mut reader = BufReader::new(rd);
        let head = read_head(&mut reader).await?;
        if head.status != 200 {
            return Err(status_error(head.status, mountpoint));
        }
        Ok(Source {
            writer: wr,
            _reader: reader,
            chunked: version == Version::V2,
            mountpoint: mountpoint.into(),
        })
    }

    pub async fn send(&mut self, data: &[u8]) -> Result<()> {
        if !self.chunked {
            self.writer.write_all(data).await?;
            return Ok(());
        }
        // Un bloc vide terminerait le corps : rien à envoyer.
        if data.is_empty() {
            return Ok(());
        }
        let mut out = Vec::with_capacity(data.len().saturating_add(12));
        out.extend_from_slice(format!("{:x}\r\n", data.len()).as_bytes());
        out.extend_from_slice(data);
        out.extend_from_slice(b"\r\n");
        self.writer.write_all(&out).await?;
        Ok(())
    }
}

/// Une ligne STR de sourcetable.
#[derive(Debug, Clone, PartialEq, serde::Serialize, serde::Deserialize)]
pub struct StrLine {
    pub mountpoint: String,
    pub identifier: String,
    pub format: String,
    pub format_details: String,
    pub carrier: String,
    pub nav_system: String,
    pub network: String,
    pub country: String,
    pub lat: f64,
    pub lon: f64,
    /// Le client doit envoyer du NMEA (base virtuelle).
    pub nmea: bool,
    pub solution: String,
    pub generator: String,
    pub authentication: String,
    pub fee: String,
    pub bitrate: Option<u32>,
    pub misc: String,
    /// Ligne brute.
    pub raw: String,
}

pub fn parse_str_line(line: &str) -> Option<StrLine> {
    let f: Vec<&str> = line.trim().split(';').collect();
    if f.first() != Some(&"STR") || f.len() < 12 {
        return None;
    }
    let g = |i: usize| f.get(i).map(|s| s.to_string()).unwrap_or_default();
    Some(StrLine {
        mountpoint: g(1),
        identifier: g(2),
        format: g(3),
        format_details: g(4),
        carrier: g(5),
        nav_system: g(6),
        network: g(7),
        country: g(8),
        lat: f.get(9).and_then(|s| s.parse().ok()).unwrap_or(0.0),
        lon: f.get(10).and_then(|s| s.parse().ok()).unwrap_or(0.0),
        nmea: f.get(11) == Some(&"1"),
        solution: g(12),
        generator: g(13),
        authentication: g(15),
        fee: g(16),
        bitrate: f.get(17).and_then(|s| s.parse().ok()),
        misc: g(18),
        raw: line.trim().to_string(),
    })
}

/// Récupère et analyse la sourcetable d'un caster (lignes STR).
pub async fn fetch_sourcetable(ep: &Endpoint, version: Version) -> Result<Vec<StrLine>> {
    check_request(ep, "")?;
    let stream = connect(ep).await?;
    let (rd, mut wr) = tokio::io::split(stream);
    let mut req = format!(
        "GET / HTTP/1.1\r\nHost: {}\r\nUser-Agent: {}\r\n",
        ep.host,
        ep.agent()
    );
    if version == Version::V2 {
        req.push_str("Ntrip-Version: Ntrip/2.0\r\n");
    }
    if let Some(a) = ep.basic_auth() {
        req.push_str(&format!("Authorization: Basic {a}\r\n"));
    }
    req.push_str("Connection: close\r\n\r\n");
    wr.write_all(req.as_bytes()).await?;
    let mut reader = BufReader::new(rd);
    let head = read_head(&mut reader).await?;
    if head.status != 200 {
        return Err(status_error(head.status, "/"));
    }
    let body = tokio::time::timeout(
        Duration::from_secs(60),
        read_sourcetable_body(&mut reader, &head),
    )
    .await
    .map_err(|_| NtripError::Timeout("sourcetable"))??;
    Ok(body.lines().filter_map(parse_str_line).collect())
}

/// `ENDSOURCETABLE` en début de ligne dans `b`.
fn has_end_marker(b: &[u8]) -> bool {
    const END: &[u8] = b"ENDSOURCETABLE";
    b.windows(END.len()).enumerate().any(|(i, w)| {
        w == END && (i == 0 || i.checked_sub(1).and_then(|prev| b.get(prev)) == Some(&b'\n'))
    })
}

/// Corps de la sourcetable : par blocs (HTTP/1.1), de longueur annoncée, ou jusqu'à
/// `ENDSOURCETABLE` (NTRIP 1), toujours borné à [`MAX_SOURCETABLE`].
async fn read_sourcetable_body(r: &mut BufReader<OwnedReadHalf>, head: &Head) -> Result<String> {
    let too_big =
        || NtripError::BadResponse(format!("sourcetable de plus de {MAX_SOURCETABLE} octets"));
    let mut body: Vec<u8> = Vec::new();
    if head.chunked {
        loop {
            let Some(line) = read_line_limited(r, 1024).await? else {
                break;
            };
            let line = line.trim();
            if line.is_empty() {
                continue; // CRLF de fin du bloc précédent
            }
            let size = usize::from_str_radix(line.split(';').next().unwrap_or("").trim(), 16)
                .map_err(|_| {
                    NtripError::BadResponse(format!("taille de bloc invalide : {line}"))
                })?;
            if size == 0 {
                break;
            }
            let start = body.len();
            let end = start
                .checked_add(size)
                .filter(|end| *end <= MAX_SOURCETABLE)
                .ok_or_else(too_big)?;
            body.resize(end, 0);
            r.read_exact(body.get_mut(start..end).ok_or_else(too_big)?)
                .await?;
            if body
                .get(start.saturating_sub(16)..)
                .is_some_and(has_end_marker)
            {
                break;
            }
        }
    } else if let Some(n) = head.content_length {
        if n > MAX_SOURCETABLE {
            return Err(too_big());
        }
        // Une longueur annoncée trop grande ne doit pas faire échouer la lecture : fin de flux admise.
        (&mut *r).take(n as u64).read_to_end(&mut body).await?;
    } else {
        while let Some(line) = read_line_limited(r, MAX_LINE).await? {
            if body
                .len()
                .checked_add(line.len())
                .and_then(|size| size.checked_add(1))
                .is_none_or(|size| size > MAX_SOURCETABLE)
            {
                return Err(too_big());
            }
            body.extend_from_slice(line.as_bytes());
            body.push(b'\n');
            if line.starts_with("ENDSOURCETABLE") {
                break;
            }
        }
    }
    Ok(String::from_utf8_lossy(&body).into_owned())
}

#[cfg(test)]
mod tests {
    use super::*;
    use tokio::net::TcpListener;

    #[tokio::test]
    async fn source_table_truncated_chunk_is_rejected() {
        let port =
            fake_caster(b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nabc").await;
        let endpoint = Endpoint::new("127.0.0.1", port);
        assert!(fetch_sourcetable(&endpoint, Version::V2).await.is_err());
    }

    #[test]
    fn ligne_str() {
        let s = parse_str_line("STR;NEAR;NEAR;RTCM3;1005,1077;2;GPS+GLO;NONE;FRA;48.000;2.000;1;0;PB-Virtual,0;NONE;N;N;;").unwrap();
        assert_eq!(s.mountpoint, "NEAR");
        assert!(s.nmea);
        assert_eq!(s.lat, 48.0);
        assert!(parse_str_line("CAS;caster;2101").is_none());
    }

    /// Faux caster minimal pour tester le client (v2 chunked et v1 ICY).
    async fn fake_caster(response: &'static [u8]) -> u16 {
        let l = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let port = l.local_addr().unwrap().port();
        tokio::spawn(async move {
            let (mut s, _) = l.accept().await.unwrap();
            let mut buf = [0u8; 2048];
            let _ = s.read(&mut buf).await.unwrap();
            s.write_all(response).await.unwrap();
            tokio::time::sleep(Duration::from_millis(100)).await;
        });
        port
    }

    #[tokio::test]
    async fn client_v2_chunked() {
        let port = fake_caster(b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n").await;
        let ep = Endpoint::new("127.0.0.1", port).with_auth("u", "p");
        let mut c = Client::connect(&ep, "TEST", Version::V2, None)
            .await
            .unwrap();
        let mut out = Vec::new();
        let mut buf = [0u8; 16];
        loop {
            let n = c.read(&mut buf).await.unwrap();
            if n == 0 {
                break;
            }
            out.extend_from_slice(&buf[..n]);
        }
        assert_eq!(out, b"abcde");
    }

    /// Ligne de taille de bloc coupée entre deux segments TCP pendant que le consommateur
    /// abandonne ses lectures (délai court, comme un `select!` avec une minuterie) : aucun octet
    /// perdu. Avant, « 10 » lu en deux fois devenait « 0 » : fin de flux annoncée, 16 octets perdus.
    #[tokio::test]
    async fn bloc_dont_la_taille_arrive_en_deux_fois_sous_lectures_abandonnees() {
        let l = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let port = l.local_addr().unwrap().port();
        tokio::spawn(async move {
            let (mut s, _) = l.accept().await.unwrap();
            let mut buf = [0u8; 2048];
            let _ = s.read(&mut buf).await.unwrap();
            s.write_all(b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n1")
                .await
                .unwrap();
            s.flush().await.unwrap();
            tokio::time::sleep(Duration::from_millis(150)).await;
            s.write_all(b"0\r\n0123456789abcdef\r\n3\r").await.unwrap();
            s.flush().await.unwrap();
            tokio::time::sleep(Duration::from_millis(150)).await;
            s.write_all(b"\nxyz\r\n0\r\n\r\n").await.unwrap();
            tokio::time::sleep(Duration::from_millis(100)).await;
        });
        let mut c = Client::connect(&Endpoint::new("127.0.0.1", port), "TEST", Version::V2, None)
            .await
            .unwrap();
        let mut out = Vec::new();
        let mut buf = [0u8; 64];
        for _ in 0..400 {
            match tokio::time::timeout(Duration::from_millis(10), c.read(&mut buf)).await {
                Ok(Ok(0)) => break,
                Ok(Ok(n)) => out.extend_from_slice(&buf[..n]),
                Ok(Err(e)) => panic!("{e}"),
                Err(_) => {} // lecture abandonnée : on recommence
            }
        }
        assert_eq!(out, b"0123456789abcdefxyz");
    }

    /// Fin de ligne dans le point de montage, l'identifiant, le mot de passe, l'agent ou la
    /// GGA : refusé avant toute connexion (aucune ligne d'en-tête ajoutée à la requête).
    #[tokio::test]
    async fn injection_d_en_tete_refusee() {
        // Port fermé : si la requête n'était pas refusée d'abord, l'erreur serait `Connect`.
        let ep = Endpoint::new("127.0.0.1", 1);
        let bad = |r: Result<()>| assert!(matches!(r, Err(NtripError::BadRequest(_))), "{r:?}");
        for m in ["A\r\nX-Injecte: 1", "A\nB", "A\0"] {
            bad(Client::connect(&ep, m, Version::V2, None).await.map(|_| ()));
            bad(
                Source::connect(&ep.clone().with_auth("u", "p"), m, Version::V2)
                    .await
                    .map(|_| ()),
            );
        }
        let gga = "$GPGGA,1*00\r\nAuthorization: Basic eDp5";
        bad(Client::connect(&ep, "A", Version::V2, Some(gga))
            .await
            .map(|_| ()));
        let pw = ep.clone().with_auth("u", "p\r\nSOURCE x /AUTRE");
        bad(Source::connect(&pw, "A", Version::V1).await.map(|_| ()));
        let mut agent = ep.clone();
        agent.agent = Some("a\r\nHost: ailleurs".into());
        bad(fetch_sourcetable(&agent, Version::V2).await.map(|_| ()));
        // Une GGA ordinaire, terminée par CR LF, reste admise (l'échec est alors la connexion).
        let r = Client::connect(&ep, "A", Version::V2, Some("$GPGGA,1*00\r\n")).await;
        assert!(matches!(
            r,
            Err(NtripError::Connect(..) | NtripError::Timeout(_))
        ));
    }

    #[tokio::test]
    async fn client_v1_icy_et_sourcetable() {
        let port = fake_caster(b"ICY 200 OK\r\n\r\nXYZ").await;
        let ep = Endpoint::new("127.0.0.1", port);
        let mut c = Client::connect(&ep, "TEST", Version::V1, None)
            .await
            .unwrap();
        let mut buf = [0u8; 16];
        let n = c.read(&mut buf).await.unwrap();
        assert_eq!(&buf[..n], b"XYZ");

        let port = fake_caster(b"SOURCETABLE 200 OK\r\nContent-Type: text/plain\r\n\r\nSTR;A;A;RTCM3;;2;GPS;N;FRA;1;2;0;0;g;N;N;N;;\r\nENDSOURCETABLE\r\n").await;
        let err = Client::connect(&Endpoint::new("127.0.0.1", port), "X", Version::V1, None)
            .await
            .err()
            .unwrap();
        assert!(matches!(err, NtripError::MountpointNotFound));
    }

    /// Faux caster qui garde la connexion ouverte : rend l'en-tête de la requête et les octets
    /// poussés ensuite (jusqu'à la fermeture par le client ou `hold`).
    async fn holding_caster(
        response: &'static [u8],
        hold: Duration,
    ) -> (u16, tokio::task::JoinHandle<(String, Vec<u8>)>) {
        let l = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let port = l.local_addr().unwrap().port();
        let h = tokio::spawn(async move {
            let (mut s, _) = l.accept().await.unwrap();
            let mut all = Vec::new();
            let mut buf = [0u8; 4096];
            while !all.windows(4).any(|w| w == b"\r\n\r\n") {
                let n = s.read(&mut buf).await.unwrap_or(0);
                if n == 0 {
                    break;
                }
                all.extend_from_slice(&buf[..n]);
            }
            let end = all
                .windows(4)
                .position(|w| w == b"\r\n\r\n")
                .map(|p| p + 4)
                .unwrap_or(all.len());
            let head = String::from_utf8_lossy(&all[..end]).to_string();
            let mut body = all[end..].to_vec();
            s.write_all(response).await.unwrap();
            let deadline = tokio::time::Instant::now() + hold;
            loop {
                match tokio::time::timeout_at(deadline, s.read(&mut buf)).await {
                    Ok(Ok(n)) if n > 0 => body.extend_from_slice(&buf[..n]),
                    _ => break,
                }
            }
            (head, body)
        });
        (port, h)
    }

    /// NTRIP 1 : le caster répond « ICY 200 OK » sans ligne vide puis se tait (BKG, document de
    /// la norme). La source doit être établie aussitôt, pas au bout du délai d'en-tête.
    #[tokio::test]
    async fn source_v1_icy_sans_ligne_vide() {
        let (port, h) = holding_caster(b"ICY 200 OK\r\n", Duration::from_secs(5)).await;
        let ep = Endpoint::new("127.0.0.1", port).with_auth("", "secret");
        let t0 = std::time::Instant::now();
        let mut s = tokio::time::timeout(
            Duration::from_secs(3),
            Source::connect(&ep, "STA", Version::V1),
        )
        .await
        .expect("source établie sans attendre le délai d'en-tête")
        .unwrap();
        assert!(t0.elapsed() < Duration::from_secs(2));
        s.send(b"\xD3\x00\x00abc").await.unwrap();
        drop(s);
        let (head, body) = h.await.unwrap();
        assert!(head.starts_with("SOURCE secret /STA\r\n"), "{head}");
        assert_eq!(body, b"\xD3\x00\x00abc");
    }

    /// NTRIP 2 : corps de la source par blocs (`Transfer-Encoding: chunked`), jamais de bloc vide.
    #[tokio::test]
    async fn source_v2_par_blocs() {
        let (port, h) = holding_caster(b"HTTP/1.1 200 OK\r\n\r\n", Duration::from_secs(5)).await;
        let ep = Endpoint::new("127.0.0.1", port).with_auth("sta", "mdp");
        let mut s = Source::connect(&ep, "STA", Version::V2).await.unwrap();
        s.send(b"").await.unwrap();
        s.send(&[0xAB; 300]).await.unwrap();
        drop(s);
        let (head, body) = h.await.unwrap();
        assert!(head.contains("Transfer-Encoding: chunked\r\n"), "{head}");
        let mut want = b"12c\r\n".to_vec();
        want.extend_from_slice(&[0xAB; 300]);
        want.extend_from_slice(b"\r\n");
        assert_eq!(body, want);
    }

    #[tokio::test]
    async fn source_v1_point_de_montage_pris() {
        let (port, _h) = holding_caster(
            b"ERROR - Mount Point Taken or Invalid\r\n",
            Duration::from_secs(1),
        )
        .await;
        let ep = Endpoint::new("127.0.0.1", port).with_auth("", "secret");
        let err = Source::connect(&ep, "STA", Version::V1)
            .await
            .err()
            .unwrap();
        assert!(matches!(err, NtripError::Conflict), "{err}");
    }

    /// Un caster qui n'envoie jamais de fin de ligne est coupé sans attendre ni grossir la mémoire.
    #[tokio::test]
    async fn ligne_sans_fin_refusee() {
        static LONG: [u8; 20_000] = [b'A'; 20_000];
        let (port, _h) = holding_caster(&LONG, Duration::from_secs(5)).await;
        let err = Client::connect(&Endpoint::new("127.0.0.1", port), "X", Version::V2, None)
            .await
            .err()
            .unwrap();
        assert!(
            matches!(err, NtripError::BadResponse(ref m) if m.contains("octets")),
            "{err}"
        );
    }

    /// Sourcetable servie par blocs (HTTP/1.1) : les lignes STR à cheval sur deux blocs sont
    /// recollées, et les tailles de bloc ne se mêlent pas au texte.
    #[tokio::test]
    async fn sourcetable_par_blocs() {
        let table = "STR;A;A;RTCM3;;2;GPS;N;FRA;43.5;4.8;0;0;g;N;N;N;;\r\nSTR;B;B;RTCM3;;2;GPS;N;FRA;44;5;0;0;g;N;N;N;;\r\nENDSOURCETABLE\r\n";
        // Coupures au milieu des lignes STR.
        let mut resp = String::from(
            "HTTP/1.1 200 OK\r\nContent-Type: gnss/sourcetable\r\nTransfer-Encoding: chunked\r\n\r\n",
        );
        let mut rest = table;
        for n in [30, 41, 17] {
            let (a, b) = rest.split_at(n);
            resp.push_str(&format!("{:x}\r\n{a}\r\n", a.len()));
            rest = b;
        }
        resp.push_str(&format!("{:x}\r\n{rest}\r\n0\r\n\r\n", rest.len()));
        let port = fake_caster(Box::leak(resp.into_bytes().into_boxed_slice())).await;
        let t = fetch_sourcetable(&Endpoint::new("127.0.0.1", port), Version::V2)
            .await
            .unwrap();
        assert_eq!(t.len(), 2, "{t:?}");
        assert_eq!(t[0].lat, 43.5);
        assert_eq!(t[1].mountpoint, "B");
        assert_eq!(t[1].lat, 44.0);
    }

    /// Taille de bloc énorme après un premier bloc : erreur de protocole, jamais de panique ni
    /// de tampon vidé (revue du 7/11, C4).
    #[tokio::test]
    async fn sourcetable_bloc_de_taille_enorme() {
        let resp = format!(
            "HTTP/1.1 200 OK\r\nContent-Type: gnss/sourcetable\r\nTransfer-Encoding: chunked\r\n\r\n1\r\nx\r\n{:x}\r\n",
            usize::MAX
        );
        let port = fake_caster(Box::leak(resp.into_bytes().into_boxed_slice())).await;
        let err = fetch_sourcetable(&Endpoint::new("127.0.0.1", port), Version::V2)
            .await
            .unwrap_err();
        assert!(matches!(err, NtripError::BadResponse(_)), "{err:?}");
    }

    /// `ICY 200 OK` puis, dans une écriture séparée, la ligne vide et une trame : le
    /// consommateur ne reçoit que la trame ; sans ligne vide, la trame arrive intacte.
    #[tokio::test]
    async fn icy_ligne_vide_en_retard() {
        for (sep, label) in [(&b"\r\n"[..], "avec"), (&b""[..], "sans")] {
            let l = TcpListener::bind("127.0.0.1:0").await.unwrap();
            let port = l.local_addr().unwrap().port();
            let sep = sep.to_vec();
            tokio::spawn(async move {
                let (mut s, _) = l.accept().await.unwrap();
                let mut buf = [0u8; 2048];
                let _ = s.read(&mut buf).await.unwrap();
                s.write_all(b"ICY 200 OK\r\n").await.unwrap();
                s.flush().await.unwrap();
                tokio::time::sleep(Duration::from_millis(80)).await;
                let mut rest = sep.clone();
                rest.extend_from_slice(&[0xd3, 0x00, 0x02, 0x41, 0x42]);
                s.write_all(&rest).await.unwrap();
                tokio::time::sleep(Duration::from_millis(100)).await;
            });
            let mut c =
                Client::connect(&Endpoint::new("127.0.0.1", port), "TEST", Version::V1, None)
                    .await
                    .unwrap();
            let mut out = Vec::new();
            let mut buf = [0u8; 16];
            while out.len() < 5 {
                let n = c.read(&mut buf).await.unwrap();
                if n == 0 {
                    break;
                }
                out.extend_from_slice(&buf[..n]);
            }
            assert_eq!(out, [0xd3, 0x00, 0x02, 0x41, 0x42], "{label} ligne vide");
        }
    }

    /// NTRIP 1 : `SOURCETABLE 200 OK` avec `Content-Length`.
    #[tokio::test]
    async fn sourcetable_v1_longueur_annoncee() {
        let table = "STR;A;A;RTCM3;;2;GPS;N;FRA;43.5;4.8;0;0;g;N;N;N;;\r\nENDSOURCETABLE\r\n";
        let resp = format!(
            "SOURCETABLE 200 OK\r\nContent-Type: text/plain\r\nContent-Length: {}\r\n\r\n{table}",
            table.len()
        );
        let port = fake_caster(Box::leak(resp.into_bytes().into_boxed_slice())).await;
        let t = fetch_sourcetable(&Endpoint::new("127.0.0.1", port), Version::V1)
            .await
            .unwrap();
        assert_eq!(t.len(), 1);
        assert_eq!(t[0].lon, 4.8);
    }

    #[tokio::test]
    async fn lecture_sourcetable() {
        let port = fake_caster(b"HTTP/1.1 200 OK\r\nContent-Type: gnss/sourcetable\r\n\r\nCAS;x;2101\r\nSTR;A;A;RTCM3;;2;GPS;N;FRA;43.5;4.8;0;0;g;N;N;N;;\r\nSTR;B;B;RTCM3;;2;GPS;N;FRA;44;5;0;0;g;N;N;N;;\r\nENDSOURCETABLE\r\n").await;
        let t = fetch_sourcetable(&Endpoint::new("127.0.0.1", port), Version::V2)
            .await
            .unwrap();
        assert_eq!(t.len(), 2);
        assert_eq!(t[0].lat, 43.5);
    }
}

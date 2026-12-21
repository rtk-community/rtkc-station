//! Caster NTRIP local (comme le « local caster » de RTKBase) : les rovers du site se connectent
//! directement à la station, sans Internet.
//!
//! - `GET /` : table des sources (une ligne `STR` pour le point de montage) ; NTRIP v1
//!   (`SOURCETABLE 200 OK`) ou v2 (`HTTP/1.1 200`, `gnss/sourcetable`).
//! - `GET /<point>` : le flux de la chaîne ; v1 `ICY 200 OK` puis RTCM brut, v2 `HTTP/1.1 200`
//!   en transfert découpé (« chunked », comme le prévoit NTRIP 2.0).
//! - Utilisateur et mot de passe facultatifs (Basic) ; nombre de clients borné ; ce que le rover
//!   envoie (GGA) est lu et ignoré : une seule base.
//! - Position dans la table des sources arrondie au dixième de degré : la position précise de la
//!   station n'est pas publiée.

use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Arc;
use std::time::Duration;

use base64::Engine;
use bytes::Bytes;
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::sync::broadcast;
use tokio::sync::broadcast::error::RecvError;

use crate::output::with;
use crate::state::PipelineHandle;

pub struct Settings {
    pub listen: String,
    pub mountpoint: String,
    pub auth: Option<(String, String)>,
    pub max_clients: usize,
    pub name: String,
    /// Latitude et longitude arrondies (0,1°) pour la table des sources.
    pub approx: Option<(f64, f64)>,
}

/// Requête lue : chemin, NTRIP 2.0 demandé, en-tête d'autorisation.
#[derive(Debug, PartialEq)]
pub struct Request {
    pub path: String,
    pub v2: bool,
    pub authorization: Option<String>,
}

/// Lit l'en-tête de requête (8 Ko au plus).
pub fn parse_request(head: &str) -> Option<Request> {
    let mut lines = head.split("\r\n");
    let first = lines.next()?;
    let mut parts = first.split_whitespace();
    if parts.next()? != "GET" {
        return None;
    }
    let path = parts.next()?.to_string();
    let mut v2 = false;
    let mut authorization = None;
    for l in lines {
        let Some((k, v)) = l.split_once(':') else {
            continue;
        };
        let k = k.trim().to_ascii_lowercase();
        let v = v.trim();
        if k == "ntrip-version" && v.eq_ignore_ascii_case("Ntrip/2.0") {
            v2 = true;
        }
        if k == "authorization" {
            authorization = Some(v.to_string());
        }
    }
    Some(Request {
        path,
        v2,
        authorization,
    })
}

/// Contrôle de l'en-tête `Authorization: Basic …` (comparaison en temps constant).
pub fn authorized(auth: &Option<(String, String)>, header: Option<&str>) -> bool {
    let Some((u, p)) = auth else {
        return true;
    };
    let Some(h) = header else {
        return false;
    };
    let Some(b64) = h
        .strip_prefix("Basic ")
        .or_else(|| h.strip_prefix("basic "))
    else {
        return false;
    };
    let Ok(raw) = base64::engine::general_purpose::STANDARD.decode(b64.trim()) else {
        return false;
    };
    let want = format!("{u}:{p}");
    raw.len() == want.len()
        && raw
            .iter()
            .zip(want.as_bytes())
            .fold(0u8, |a, (x, y)| a | (x ^ y))
            == 0
}

/// Table des sources (une ligne STR).
pub fn sourcetable(s: &Settings) -> String {
    let (lat, lon) = s.approx.unwrap_or((0.0, 0.0));
    let clean = |t: &str| t.replace([';', '\r', '\n'], " ");
    format!(
        "STR;{m};{name};RTCM 3.3;;2;GNSS;RTK Community;FRA;{lat:.1};{lon:.1};0;0;Station de RTK Community;none;{auth};N;0;\r\nENDSOURCETABLE\r\n",
        m = clean(&s.mountpoint),
        name = clean(&s.name),
        auth = if s.auth.is_some() { "B" } else { "N" },
    )
}

fn agent() -> String {
    format!("RTK Community-Station/{}", env!("CARGO_PKG_VERSION"))
}

/// Réponse « table des sources » (v1 ou v2).
pub fn sourcetable_response(s: &Settings, v2: bool) -> String {
    let body = sourcetable(s);
    if v2 {
        format!(
            "HTTP/1.1 200 OK\r\nNtrip-Version: Ntrip/2.0\r\nServer: {}\r\nContent-Type: gnss/sourcetable\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
            agent(),
            body.len()
        )
    } else {
        format!(
            "SOURCETABLE 200 OK\r\nServer: {}\r\nContent-Type: text/plain\r\nContent-Length: {}\r\n\r\n{body}",
            agent(),
            body.len()
        )
    }
}

fn simple(v2: bool, code: &str, extra: &str) -> String {
    format!(
        "{} {code}\r\n{}Server: {}\r\nConnection: close\r\nContent-Length: 0\r\n{extra}\r\n",
        if v2 { "HTTP/1.1" } else { "HTTP/1.0" },
        if v2 {
            "Ntrip-Version: Ntrip/2.0\r\n"
        } else {
            ""
        },
        agent()
    )
}

/// Prend une place de client si le plafond n'est pas atteint (test et prise en une seule
/// opération) ; rend le nombre de clients, place comprise.
fn admit(clients: &AtomicUsize, max: usize) -> Option<usize> {
    // Boucle de comparaison et d'échange : disponible sur toutes les versions de Rust.
    let mut n = clients.load(Ordering::SeqCst);
    loop {
        if n >= max {
            return None;
        }
        match clients.compare_exchange_weak(n, n + 1, Ordering::SeqCst, Ordering::SeqCst) {
            Ok(_) => return Some(n + 1),
            Err(vu) => n = vu,
        }
    }
}

#[derive(Default)]
struct AuthAttempts(std::collections::HashMap<std::net::IpAddr, (std::time::Instant, u8)>);

impl AuthAttempts {
    fn allow(&mut self, ip: std::net::IpAddr, now: std::time::Instant) -> bool {
        self.0.retain(|_, (start, _)| {
            now.saturating_duration_since(*start) < Duration::from_secs(60)
        });
        if self.0.len() >= 1024 && !self.0.contains_key(&ip) {
            return false;
        }
        let (_, count) = self.0.entry(ip).or_insert((now, 0));
        if *count >= 10 {
            return false;
        }
        *count = count.saturating_add(1);
        true
    }
}

/// Tâche de sortie : écoute, une tâche par client.
pub async fn run(idx: usize, cfg: Settings, tx: broadcast::Sender<Bytes>, st: PipelineHandle) {
    let l = match tokio::net::TcpListener::bind(&cfg.listen).await {
        Ok(l) => l,
        Err(e) => {
            with(&st, idx, |o| {
                o.state = "error";
                o.last_error = Some(format!("écoute sur {} : {e}", cfg.listen));
            });
            return;
        }
    };
    with(&st, idx, |o| o.state = "listening");
    let cfg = Arc::new(cfg);
    let clients = Arc::new(AtomicUsize::new(0));
    let pending = Arc::new(tokio::sync::Semaphore::new(32));
    let attempts = Arc::new(std::sync::Mutex::new(AuthAttempts::default()));
    loop {
        let (sock, peer) = match l.accept().await {
            Ok(c) => c,
            Err(e) => {
                tracing::warn!("caster local {} : accept : {e}", cfg.listen);
                tokio::time::sleep(Duration::from_millis(500)).await;
                continue;
            }
        };
        let Ok(permit) = pending.clone().try_acquire_owned() else {
            continue;
        };
        let attempts = attempts.clone();
        let (cfg, clients, tx, st) = (cfg.clone(), clients.clone(), tx.clone(), st.clone());
        tokio::spawn(async move {
            serve(idx, (sock, peer), cfg, clients, tx, st, (permit, attempts)).await;
        });
    }
}

type Admission = (
    tokio::sync::OwnedSemaphorePermit,
    Arc<std::sync::Mutex<AuthAttempts>>,
);

async fn serve(
    idx: usize,
    connection: (tokio::net::TcpStream, std::net::SocketAddr),
    cfg: Arc<Settings>,
    clients: Arc<AtomicUsize>,
    tx: broadcast::Sender<Bytes>,
    st: PipelineHandle,
    admission: Admission,
) {
    let (mut sock, peer) = connection;
    let (permit, attempts) = admission;
    // En-tête de la requête : 8 Ko et 10 s au plus.
    let mut head = Vec::new();
    let mut buf = [0u8; 1024];
    let deadline = tokio::time::Instant::now() + Duration::from_secs(10);
    while !head.windows(4).any(|w| w == b"\r\n\r\n") {
        match tokio::time::timeout_at(deadline, sock.read(&mut buf)).await {
            Ok(Ok(n)) if n > 0 => head.extend_from_slice(&buf[..n]),
            _ => return,
        }
        if head.len() > 8192 {
            return;
        }
    }
    let Some(req) = parse_request(&String::from_utf8_lossy(&head)) else {
        let _ = sock
            .write_all(simple(false, "400 Bad Request", "").as_bytes())
            .await;
        return;
    };
    let want = format!("/{}", cfg.mountpoint);
    if req.path != want {
        // Table des sources : « / », ou un point inconnu en NTRIP v1 (usage des casters v1).
        let r = if req.path == "/" || !req.v2 {
            sourcetable_response(&cfg, req.v2)
        } else {
            simple(true, "404 Not Found", "")
        };
        let _ = sock.write_all(r.as_bytes()).await;
        return;
    }
    let allowed = cfg.auth.is_none()
        || attempts.lock().is_ok_and(|mut attempts| {
            attempts.allow(peer.ip().to_canonical(), std::time::Instant::now())
        });
    if !allowed {
        let _ = sock
            .write_all(simple(req.v2, "429 Too Many Requests", "Retry-After: 60\r\n").as_bytes())
            .await;
        return;
    }
    if !authorized(&cfg.auth, req.authorization.as_deref()) {
        let realm = format!("WWW-Authenticate: Basic realm=\"{want}\"\r\n");
        let _ = sock
            .write_all(simple(req.v2, "401 Unauthorized", &realm).as_bytes())
            .await;
        return;
    }
    // Place prise avant d'écrire la réponse : deux rovers arrivés ensemble ne passent pas tous
    // les deux sur la dernière place.
    let Some(n) = admit(&clients, cfg.max_clients) else {
        let _ = sock
            .write_all(simple(req.v2, "503 Service Unavailable", "").as_bytes())
            .await;
        return;
    };
    drop(permit);
    let ok = if req.v2 {
        format!("HTTP/1.1 200 OK\r\nNtrip-Version: Ntrip/2.0\r\nServer: {}\r\nContent-Type: gnss/data\r\nTransfer-Encoding: chunked\r\nCache-Control: no-store, no-cache, private\r\nConnection: close\r\n\r\n", agent())
    } else {
        "ICY 200 OK\r\n\r\n".to_string()
    };
    // Réponse bornée dans le temps : un client qui ne lit pas ne garde pas la place.
    if !matches!(
        tokio::time::timeout(Duration::from_secs(10), sock.write_all(ok.as_bytes())).await,
        Ok(Ok(()))
    ) {
        clients.fetch_sub(1, Ordering::SeqCst);
        return;
    }
    with(&st, idx, |o| {
        o.clients = n;
        o.sessions += 1;
    });
    tracing::info!(
        "caster local {} : rover {peer} sur {} (NTRIP {})",
        cfg.listen,
        cfg.mountpoint,
        if req.v2 { "2" } else { "1" }
    );
    let mut rx = tx.subscribe();
    let (mut rd, mut wr) = sock.into_split();
    let mut sink = [0u8; 512];
    loop {
        tokio::select! {
            r = rx.recv() => {
                let b = match r {
                    Ok(b) => b,
                    Err(RecvError::Lagged(n)) => {
                        with(&st, idx, |o| o.lagged_frames += n);
                        continue;
                    }
                    Err(RecvError::Closed) => break,
                };
                let frame: Vec<u8> = if req.v2 {
                    let mut c = format!("{:X}\r\n", b.len()).into_bytes();
                    c.extend_from_slice(&b);
                    c.extend_from_slice(b"\r\n");
                    c
                } else {
                    b.to_vec()
                };
                match tokio::time::timeout(Duration::from_secs(10), wr.write_all(&frame)).await {
                    Ok(Ok(())) => with(&st, idx, |o| {
                        o.bytes_sent += b.len() as u64;
                        o.frames_sent += 1;
                    }),
                    _ => break,
                }
            }
            // Ce que le rover envoie (GGA) est ignoré ; la fermeture termine la session.
            r = rd.read(&mut sink) => {
                if !matches!(r, Ok(n) if n > 0) {
                    break;
                }
            }
        }
    }
    let n = clients.fetch_sub(1, Ordering::SeqCst) - 1;
    with(&st, idx, |o| o.clients = n);
    tracing::info!("caster local {} : rover {peer} parti", cfg.listen);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn admission_is_bounded_per_address_and_recovers() {
        let mut attempts = AuthAttempts::default();
        let now = std::time::Instant::now();
        let ip = std::net::Ipv4Addr::LOCALHOST.into();
        for _ in 0..10 {
            assert!(attempts.allow(ip, now));
        }
        assert!(!attempts.allow(ip, now));
        assert!(attempts.allow(ip, now + Duration::from_secs(60)));
    }

    #[test]
    fn admission_table_rejects_new_addresses_at_capacity_and_expires() {
        let mut attempts = AuthAttempts::default();
        let now = std::time::Instant::now();
        for suffix in 0..1024 {
            let ip = std::net::Ipv6Addr::new(0x2001, 0xdb8, 0, 0, 0, 0, 0, suffix);
            assert!(attempts.allow(ip.into(), now));
        }
        let extra = std::net::Ipv4Addr::LOCALHOST.into();
        assert!(!attempts.allow(extra, now));
        assert!(attempts.allow(extra, now + Duration::from_secs(60)));
    }

    #[test]
    fn plafond_de_clients_tenu_sous_concurrence() {
        let clients = Arc::new(AtomicUsize::new(0));
        let threads: Vec<_> = (0..16)
            .map(|_| {
                let c = clients.clone();
                std::thread::spawn(move || (0..200).filter(|_| admit(&c, 3).is_some()).count())
            })
            .collect();
        let admitted: usize = threads.into_iter().map(|t| t.join().unwrap()).sum();
        assert_eq!(admitted, 3, "jamais plus de places que le plafond");
        assert_eq!(clients.load(Ordering::SeqCst), 3);
        assert_eq!(admit(&clients, 3), None);
        clients.fetch_sub(1, Ordering::SeqCst);
        assert_eq!(admit(&clients, 3), Some(3));
    }

    fn settings(auth: bool) -> Settings {
        Settings {
            listen: "127.0.0.1:0".into(),
            mountpoint: "LOCAL".into(),
            auth: auth.then(|| ("rover".to_string(), "secret".to_string())),
            max_clients: 1,
            name: "Base; du club".into(),
            approx: Some((47.123, 1.987)),
        }
    }

    #[test]
    fn requetes_table_et_autorisation() {
        let r = parse_request("GET /LOCAL HTTP/1.1\r\nHost: x\r\nNtrip-Version: Ntrip/2.0\r\nAuthorization: Basic cm92ZXI6c2VjcmV0\r\n\r\n").unwrap();
        assert_eq!(r.path, "/LOCAL");
        assert!(r.v2);
        assert!(authorized(&settings(true).auth, r.authorization.as_deref()));
        assert!(!authorized(
            &settings(true).auth,
            Some("Basic cm92ZXI6bm9u")
        ));
        assert!(!authorized(&settings(true).auth, None));
        assert!(authorized(&settings(false).auth, None));
        let r1 = parse_request("GET / HTTP/1.0\r\nUser-Agent: NTRIP x\r\n\r\n").unwrap();
        assert!(!r1.v2);
        assert!(parse_request("POST / HTTP/1.1\r\n\r\n").is_none());
        let t = sourcetable(&settings(true));
        assert_eq!(t, "STR;LOCAL;Base  du club;RTCM 3.3;;2;GNSS;RTK Community;FRA;47.1;2.0;0;0;Station de RTK Community;none;B;N;0;\r\nENDSOURCETABLE\r\n");
        assert!(sourcetable_response(&settings(false), false).starts_with("SOURCETABLE 200 OK\r\n"));
        assert!(
            sourcetable_response(&settings(false), true).contains("Content-Type: gnss/sourcetable")
        );
    }

    /// Bout en bout sur la boucle locale : table, refus sans mot de passe, flux v1 brut et v2
    /// découpé, deuxième rover refusé (un au plus), départ d'un rover.
    #[tokio::test]
    async fn caster_local_v1_v2() {
        use tokio::io::{AsyncBufReadExt, BufReader};
        let l = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = l.local_addr().unwrap();
        drop(l);
        let mut cfg = settings(true);
        cfg.listen = addr.to_string();
        let (tx, _) = broadcast::channel::<Bytes>(64);
        let st: PipelineHandle = Arc::new(std::sync::Mutex::new(crate::state::PipelineStatus {
            id: "t".into(),
            position_declared: false,
            active_input: None,
            inputs: vec![],
            outputs: vec![crate::state::OutputStatus::new("caster local".into())],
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
        }));
        tokio::spawn(run(0, cfg, tx.clone(), st.clone()));
        tokio::time::sleep(Duration::from_millis(100)).await;
        let get = |req: &'static str| async move {
            let mut s = tokio::net::TcpStream::connect(addr).await.unwrap();
            s.write_all(req.as_bytes()).await.unwrap();
            s
        };
        // Table des sources.
        let mut s = get("GET / HTTP/1.0\r\n\r\n").await;
        let mut out = String::new();
        s.read_to_string(&mut out).await.unwrap();
        assert!(
            out.starts_with("SOURCETABLE 200 OK") && out.contains("STR;LOCAL;"),
            "{out}"
        );
        // Sans mot de passe : 401.
        let mut s = get("GET /LOCAL HTTP/1.1\r\nNtrip-Version: Ntrip/2.0\r\n\r\n").await;
        let mut out = String::new();
        s.read_to_string(&mut out).await.unwrap();
        assert!(out.starts_with("HTTP/1.1 401"), "{out}");
        // NTRIP v2 : flux découpé.
        let s = get("GET /LOCAL HTTP/1.1\r\nNtrip-Version: Ntrip/2.0\r\nAuthorization: Basic cm92ZXI6c2VjcmV0\r\n\r\n").await;
        let mut r = BufReader::new(s);
        let mut line = String::new();
        r.read_line(&mut line).await.unwrap();
        assert_eq!(line, "HTTP/1.1 200 OK\r\n");
        loop {
            line.clear();
            r.read_line(&mut line).await.unwrap();
            if line == "\r\n" {
                break;
            }
        }
        tokio::time::sleep(Duration::from_millis(50)).await;
        // Un seul rover : le deuxième est refusé.
        let mut s2 =
            get("GET /LOCAL HTTP/1.0\r\nAuthorization: Basic cm92ZXI6c2VjcmV0\r\n\r\n").await;
        let mut out = String::new();
        s2.read_to_string(&mut out).await.unwrap();
        assert!(out.starts_with("HTTP/1.0 503"), "{out}");
        tx.send(Bytes::from_static(&[0xD3, 0x00, 0x01, 0xAA, 1, 2, 3]))
            .unwrap();
        line.clear();
        r.read_line(&mut line).await.unwrap();
        assert_eq!(line, "7\r\n");
        let mut chunk = [0u8; 9];
        r.read_exact(&mut chunk).await.unwrap();
        assert_eq!(&chunk, &[0xD3, 0x00, 0x01, 0xAA, 1, 2, 3, b'\r', b'\n']);
        assert_eq!(st.lock().unwrap().outputs[0].clients, 1);
        drop(r);
        tokio::time::sleep(Duration::from_millis(100)).await;
        tx.send(Bytes::from_static(&[0xD3])).ok();
        tokio::time::sleep(Duration::from_millis(100)).await;
        assert_eq!(st.lock().unwrap().outputs[0].clients, 0);
        // NTRIP v1 : ICY puis RTCM brut.
        let s = get("GET /LOCAL HTTP/1.0\r\nAuthorization: Basic cm92ZXI6c2VjcmV0\r\n\r\n").await;
        let mut r = BufReader::new(s);
        line.clear();
        r.read_line(&mut line).await.unwrap();
        assert_eq!(line, "ICY 200 OK\r\n");
        line.clear();
        r.read_line(&mut line).await.unwrap();
        tokio::time::sleep(Duration::from_millis(50)).await;
        tx.send(Bytes::from_static(&[1, 2, 3])).unwrap();
        let mut raw = [0u8; 3];
        r.read_exact(&mut raw).await.unwrap();
        assert_eq!(raw, [1, 2, 3]);
    }
}

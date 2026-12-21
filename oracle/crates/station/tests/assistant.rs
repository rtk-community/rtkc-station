//! Essai de bout en bout du premier démarrage, avec le vrai programme `rtkc-station` :
//! assistant de mise en route (code du journal, détection du récepteur en lecture seule, moyenne
//! de la position, essai du caster, enregistrement), arrêt de l'assistant, puis redémarrage en
//! service normal qui pousse le flux du récepteur au caster. Récepteur et caster sont simulés sur
//! `127.0.0.1` ; rien n'est écrit au récepteur.

use std::io::{BufRead, BufReader};
use std::net::TcpListener as StdListener;
use std::process::{Child, Command, Stdio};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use gnss_codec::geo::{ecef_to_llh, llh_to_ecef, Ecef, Llh};
use gnss_codec::station::{encode_1005, StationPosition};
use serde_json::{json, Value};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::{TcpListener, TcpStream};

type Rec = Arc<Mutex<Vec<Vec<u8>>>>;

const PASSWORD: &str = "essai-mot-de-passe-de-la-source";

/// Position annoncée par le faux récepteur (point public : Observatoire de Paris).
fn truth() -> Ecef {
    llh_to_ecef(Llh {
        lat: 48.836_25,
        lon: 2.336_75,
        h: 122.0,
    })
}

/// Trames d'une époque : 1005 (position annoncée) et une MSM7 GPS (1077) minimale.
fn frames() -> Vec<u8> {
    let t = truth();
    let p = StationPosition {
        msg_type: 1005,
        station_id: 7,
        itrf_year: 0,
        gps: true,
        glonass: false,
        galileo: true,
        x: t.x,
        y: t.y,
        z: t.z,
        antenna_height: None,
        ..Default::default()
    };
    let mut v = gnss_codec::encode_frame(&encode_1005(&p));
    v.extend(gnss_codec::encode_frame(&[
        0x43, 0x50, 0x05, 0x06, 0x07, 0x08,
    ]));
    v
}

/// Faux récepteur : RTCM toutes les 200 ms à chaque client ; enregistre ce qu'on lui écrit.
async fn fake_receiver() -> (String, Arc<Mutex<Vec<u8>>>) {
    let l = TcpListener::bind("127.0.0.1:0").await.unwrap();
    let addr = l.local_addr().unwrap().to_string();
    let written = Arc::new(Mutex::new(Vec::new()));
    let w = written.clone();
    tokio::spawn(async move {
        loop {
            let Ok((s, _)) = l.accept().await else { return };
            let (mut rd, mut wr) = s.into_split();
            let w = w.clone();
            tokio::spawn(async move {
                let mut buf = [0u8; 1024];
                while let Ok(n) = rd.read(&mut buf).await {
                    if n == 0 {
                        break;
                    }
                    w.lock().unwrap().extend_from_slice(&buf[..n]);
                }
            });
            tokio::spawn(async move {
                loop {
                    if wr.write_all(&frames()).await.is_err() {
                        return;
                    }
                    tokio::time::sleep(Duration::from_millis(200)).await;
                }
            });
        }
    });
    (addr, written)
}

/// Faux caster : accepte toute source (NTRIP 1 ou 2), enregistre chaque connexion.
async fn fake_caster() -> (u16, Rec) {
    let l = TcpListener::bind("127.0.0.1:0").await.unwrap();
    let port = l.local_addr().unwrap().port();
    let rec: Rec = Arc::default();
    let r = rec.clone();
    tokio::spawn(async move {
        loop {
            let Ok((mut s, _)) = l.accept().await else {
                return;
            };
            let r = r.clone();
            tokio::spawn(async move {
                let idx = {
                    let mut g = r.lock().unwrap();
                    g.push(Vec::new());
                    g.len() - 1
                };
                let mut buf = [0u8; 4096];
                let mut answered = false;
                loop {
                    let n = match s.read(&mut buf).await {
                        Ok(0) | Err(_) => return,
                        Ok(n) => n,
                    };
                    let head_done = {
                        let mut g = r.lock().unwrap();
                        g[idx].extend_from_slice(&buf[..n]);
                        g[idx].windows(4).any(|w| w == b"\r\n\r\n")
                    };
                    if head_done && !answered {
                        answered = true;
                        let v2 = r.lock().unwrap()[idx].starts_with(b"POST ");
                        let reply: &[u8] = if v2 {
                            b"HTTP/1.1 200 OK\r\n\r\n"
                        } else {
                            b"ICY 200 OK\r\n\r\n"
                        };
                        if s.write_all(reply).await.is_err() {
                            return;
                        }
                    }
                }
            });
        }
    });
    (port, rec)
}

/// Requête HTTP/1.1 minimale ; rend (statut, corps JSON).
async fn http(
    port: u16,
    method: &str,
    path: &str,
    code: &str,
    body: Option<Value>,
) -> (u16, Value) {
    let mut s = TcpStream::connect(("127.0.0.1", port)).await.unwrap();
    let body = body.map(|b| b.to_string()).unwrap_or_default();
    let req = format!(
        "{method} {path} HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Setup-Code: {code}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
        body.len()
    );
    s.write_all(req.as_bytes()).await.unwrap();
    let mut out = Vec::new();
    tokio::time::timeout(Duration::from_secs(40), s.read_to_end(&mut out))
        .await
        .expect("réponse de la station")
        .unwrap();
    let text = String::from_utf8_lossy(&out).to_string();
    let status: u16 = text
        .split_whitespace()
        .nth(1)
        .unwrap_or("0")
        .parse()
        .unwrap_or(0);
    let json = text
        .split_once("\r\n\r\n")
        .and_then(|(_, b)| serde_json::from_str(b.trim()).ok())
        .unwrap_or(Value::Null);
    (status, json)
}

fn free_port() -> u16 {
    StdListener::bind("127.0.0.1:0")
        .unwrap()
        .local_addr()
        .unwrap()
        .port()
}

struct Station(Child);

impl Drop for Station {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

fn spawn_station(config: &std::path::Path, listen: &str) -> Station {
    Station(
        Command::new(env!("CARGO_BIN_EXE_rtkc-station"))
            .arg("--config")
            .arg(config)
            .env("STATION_LISTEN", listen)
            .env("RUST_LOG", "info")
            .stdout(Stdio::null())
            .stderr(Stdio::piped())
            .spawn()
            .expect("lancement de rtkc-station"),
    )
}

/// Lit le journal jusqu'au code de mise en route (« ABCDE-FGHJK » après « le code »).
fn setup_code(st: &mut Station) -> String {
    let err = st.0.stderr.take().unwrap();
    let (tx, rx) = std::sync::mpsc::channel();
    std::thread::spawn(move || {
        for line in BufReader::new(err).lines().map_while(Result::ok) {
            if let Some(i) = line.find("le code ") {
                let code: String = line[i + 8..]
                    .chars()
                    .take_while(|c| c.is_ascii_uppercase() || c.is_ascii_digit() || *c == '-')
                    .collect();
                if code.len() == 11 {
                    let _ = tx.send(code);
                }
            }
        }
    });
    rx.recv_timeout(Duration::from_secs(30))
        .expect("code de mise en route dans le journal")
}

#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn premier_demarrage_assistant_puis_service() {
    let (rx_addr, written_to_receiver) = fake_receiver().await;
    let (caster_port, caster) = fake_caster().await;
    let dir = tempfile::tempdir().unwrap();
    let config = dir.path().join("station.toml");
    let port = free_port();
    let listen = format!("127.0.0.1:{port}");

    // 1. Premier démarrage : sans configuration, l'assistant seulement, protégé par un code.
    let mut st = spawn_station(&config, &listen);
    let code = setup_code(&mut st);
    let mut up = false;
    for _ in 0..100 {
        if TcpStream::connect(("127.0.0.1", port)).await.is_ok() {
            up = true;
            break;
        }
        tokio::time::sleep(Duration::from_millis(100)).await;
    }
    assert!(up, "assistant injoignable");
    let (s, b) = http(port, "POST", "/api/setup/login", "000000", None).await;
    assert_eq!(
        (s, b["code"].as_str()),
        (403, Some("setup_code")),
        "code faux : {b}"
    );
    let (s, b) = http(port, "POST", "/api/setup/login", &code, None).await;
    assert_eq!(s, 200, "{b}");

    // 2. Récepteur : flux reconnu en lecture seule, position annoncée (1005) proposée.
    let input = json!({"kind": "tcp", "address": rx_addr});
    let (s, d) = http(
        port,
        "POST",
        "/api/setup/detect",
        &code,
        Some(input.clone()),
    )
    .await;
    assert_eq!(s, 200, "{d}");
    assert_eq!(d["found"], true, "{d}");
    assert_eq!(d["protocol"], "rtcm", "{d}");
    assert_eq!(d["has_observations"], true, "{d}");
    assert_eq!(d["position_from"], "1005", "{d}");
    let t = ecef_to_llh(truth());
    assert!(
        (d["position"]["lat"].as_f64().unwrap() - t.lat).abs() < 1e-9,
        "{d}"
    );

    // 3. Position : moyenne de la position annoncée, arrêtée au bout de quelques secondes.
    let (s, _) = http(
        port,
        "POST",
        "/api/setup/survey",
        &code,
        Some(json!({"input": input, "seconds": 30})),
    )
    .await;
    assert_eq!(s, 200);
    let mut survey = Value::Null;
    for _ in 0..60 {
        tokio::time::sleep(Duration::from_millis(250)).await;
        survey = http(port, "GET", "/api/setup/survey", &code, None).await.1;
        if survey["samples"].as_u64().unwrap_or(0) >= 10 {
            break;
        }
    }
    assert!(survey["samples"].as_u64().unwrap_or(0) >= 10, "{survey}");
    assert_eq!(survey["from"], "1005", "{survey}");
    let (s, _) = http(port, "DELETE", "/api/setup/survey", &code, None).await;
    assert_eq!(s, 200);
    let mean = survey["mean"].clone();
    assert!(
        (mean["lat"].as_f64().unwrap() - t.lat).abs() < 1e-9,
        "{survey}"
    );

    // 4. Caster : essai de la source (connexion refermée aussitôt, rien d'envoyé).
    let caster_req = json!({"host": "127.0.0.1", "port": caster_port, "mountpoint": "ESSAI01",
                            "password": PASSWORD, "version": 1});
    let (s, c) = http(
        port,
        "POST",
        "/api/setup/test-caster",
        &code,
        Some(caster_req.clone()),
    )
    .await;
    assert_eq!(s, 200);
    assert_eq!(c["ok"], true, "{c}");

    // 5. Enregistrement : configuration et secret écrits, l'assistant s'arrête (code 0).
    let save = json!({
        "name": "Base d'essai", "input": input,
        "position": {"lat": mean["lat"], "lon": mean["lon"], "h": mean["h"]},
        "station_id": 7, "caster": caster_req,
    });
    let (s, r) = http(port, "POST", "/api/setup/save", &code, Some(save)).await;
    assert_eq!(s, 200, "{r}");
    assert_eq!(r["saved"], true);
    let t0 = Instant::now();
    let status = loop {
        if let Some(st) = st.0.try_wait().unwrap() {
            break st;
        }
        assert!(
            t0.elapsed() < Duration::from_secs(10),
            "l'assistant ne s'est pas arrêté"
        );
        tokio::time::sleep(Duration::from_millis(100)).await;
    };
    assert!(status.success(), "{status:?}");
    let toml = std::fs::read_to_string(&config).unwrap();
    assert!(!toml.contains(PASSWORD), "mot de passe dans station.toml");
    assert!(
        toml.contains("ESSAI01") && toml.contains(&rx_addr),
        "{toml}"
    );
    assert!(
        toml.contains(&listen),
        "l'interface garde l'adresse de l'assistant : {toml}"
    );
    let secret = dir.path().join("secrets").join("caster");
    assert_eq!(std::fs::read_to_string(&secret).unwrap().trim(), PASSWORD);
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let mode = std::fs::metadata(&secret).unwrap().permissions().mode() & 0o777;
        assert_eq!(mode, 0o600, "secret en {mode:o}");
    }

    // 6. Redémarrage en service normal : le flux du récepteur part au caster sous ESSAI01.
    let sources_before = caster.lock().unwrap().len();
    let _st = spawn_station(&config, &listen);
    let mut pushed = Vec::new();
    for _ in 0..150 {
        tokio::time::sleep(Duration::from_millis(100)).await;
        let g = caster.lock().unwrap();
        if let Some(c) = g[sources_before..]
            .iter()
            .find(|c| c.starts_with(b"SOURCE "))
        {
            pushed = c.clone();
            if pushed.len() > 400 {
                break;
            }
        }
    }
    let head_end = pushed
        .windows(4)
        .position(|w| w == b"\r\n\r\n")
        .expect("source en service")
        + 4;
    let head = String::from_utf8_lossy(&pushed[..head_end]).to_string();
    assert!(
        head.starts_with(&format!("SOURCE {PASSWORD} /ESSAI01\r\n")),
        "{head}"
    );
    let mut fr = gnss_codec::Framer::new();
    fr.push(&pushed[head_end..]);
    let types: Vec<u16> = fr.drain_frames().iter().map(|f| f.msg_type()).collect();
    assert!(types.contains(&1077), "flux poussé : {types:?}");
    assert!(types.contains(&1005), "flux poussé : {types:?}");
    // L'interface de la station répond sur la même adresse.
    let (s, _) = http(port, "GET", "/health", "", None).await;
    assert_eq!(s, 200);
    // Lecture seule : rien n'a jamais été écrit au récepteur.
    assert!(written_to_receiver.lock().unwrap().is_empty());
}

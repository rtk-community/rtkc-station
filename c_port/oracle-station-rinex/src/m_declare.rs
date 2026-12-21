//! `correction_intent::Journal::declare` contre un faux hub sur 127.0.0.1 : journal préparé
//! (aucun, en attente, acquitté, appliqué), intention proposée (reprise ou nouvelle), réponses
//! scriptées du faux hub (acquittement, conflit, corps non JSON, JSON invalide, coupure avant
//! ou pendant la réponse, réponse trop grande, consultation liée ou non à l'intention, périmée).
//! Comparés : résultat (valeur JSON ou texte d'erreur), requêtes reçues par le faux hub (méthode,
//! chemin, en-têtes utiles, corps ; identifiant de consultation masqué), journal sur disque.
//! Le faux hub remplace `{LOOKUP}` (paramètre `lookup_id` de la requête) et `{NOW}` (heure).

use crate::tok::{Corpus, Rng, W};
use std::io::{BufRead, BufReader, Read, Write};
use std::net::TcpListener;
use std::os::unix::fs::PermissionsExt;
use std::sync::{Arc, Mutex};

use serde_json::{json, Value};
use station_core::correction_intent as ci;

/// Requête reçue, mise en forme comparable.
fn recu(stream: &mut std::net::TcpStream) -> Option<(String, String)> {
    let mut r = BufReader::new(stream.try_clone().ok()?);
    let mut line = String::new();
    r.read_line(&mut line).ok()?;
    let mut parts = line.trim_end().splitn(3, ' ');
    let method = parts.next()?.to_string();
    let target = parts.next()?.to_string();
    let mut heads = Vec::new();
    let mut len = 0usize;
    loop {
        let mut h = String::new();
        r.read_line(&mut h).ok()?;
        let h = h.trim_end_matches(['\r', '\n']).to_string();
        if h.is_empty() {
            break;
        }
        let (k, v) = h.split_once(':')?;
        let k = k.trim().to_ascii_lowercase();
        let v = v.trim().to_string();
        if k == "content-length" {
            len = v.parse().unwrap_or(0);
        }
        if ["accept", "authorization", "content-length", "content-type", "idempotency-key", "if-match", "user-agent"].contains(&k.as_str()) {
            heads.push(format!("{k}: {v}"));
        }
    }
    heads.sort();
    let mut body = vec![0u8; len];
    r.read_exact(&mut body).ok()?;
    let lookup = target.split("lookup_id=").nth(1).map(|s| s.split('&').next().unwrap_or("").to_string()).unwrap_or_default();
    let masked = if lookup.is_empty() { target.clone() } else { target.replace(&lookup, "{LOOKUP}") };
    let text = format!("{method} {masked}\n{}\n\n{}", heads.join("\n"), String::from_utf8_lossy(&body));
    Some((text, lookup))
}

/// Réponse scriptée : texte brut avec `{LOOKUP}`, `{NOW}`, `{LEN}` (longueur du corps après
/// remplacement) ; `CLOSE` : fermeture sans réponse.
fn repondre(stream: &mut std::net::TcpStream, script: &str, lookup: &str) {
    if script == "CLOSE" {
        return;
    }
    let now = chrono::Utc::now().to_rfc3339_opts(chrono::SecondsFormat::Millis, true);
    let (head, body) = script.split_once("\r\n\r\n").unwrap_or((script, ""));
    let body = body.replace("{LOOKUP}", lookup).replace("{NOW}", &now);
    let head = head.replace("{LEN}", &body.len().to_string());
    let _ = stream.write_all(format!("{head}\r\n\r\n{body}").as_bytes());
    let _ = stream.flush();
}

pub struct FauxHub {
    pub port: u16,
    pub recus: Arc<Mutex<Vec<String>>>,
}

pub fn faux_hub(scripts: Vec<String>) -> FauxHub {
    let l = TcpListener::bind("127.0.0.1:0").unwrap();
    let port = l.local_addr().unwrap().port();
    let recus = Arc::new(Mutex::new(Vec::new()));
    let r2 = recus.clone();
    std::thread::spawn(move || {
        let mut k = 0;
        for s in l.incoming() {
            let Ok(mut s) = s else { break };
            let Some((text, lookup)) = recu(&mut s) else { continue };
            r2.lock().unwrap().push(text);
            let script = scripts.get(k).cloned().unwrap_or_else(|| "CLOSE".into());
            k += 1;
            repondre(&mut s, &script, &lookup);
            let _ = s.shutdown(std::net::Shutdown::Both);
            if k >= scripts.len() {
                break;
            }
        }
    });
    FauxHub { port, recus }
}

fn ok_json(status: &str, body: &str) -> String {
    format!("HTTP/1.1 {status}\r\nContent-Type: application/json\r\nContent-Length: {{LEN}}\r\nConnection: close\r\n\r\n{body}")
}

fn intent(g: &mut Rng, t0: i64) -> ci::Intent {
    let mp = "MP".to_string();
    let rg = *g.pick(&[3i64, 3, 5]);
    let key = (*g.pick(&[
        "550e8400-e29b-41d4-a716-446655440000",
        "550e8400-e29b-41d4-a716-446655440000",
        "6ba7b810-9dad-41d1-80b4-00c04fd430c8",
        "550E8400E29B41D4A716446655440000",
        "{550e8400-e29b-41d4-a716-446655440000}",
        "urn:uuid:550e8400-e29b-41d4-a716-446655440000",
        "pas-une-clé",
    ]))
    .to_string();
    ci::Intent {
        key,
        pipeline: "base".into(),
        hub: "http://127.0.0.1:8080".into(),
        instance: "inst-1".into(),
        mountpoint: mp.clone(),
        source_generation: *g.pick(&[1i64, 4]),
        reference_generation: rg,
        created_ms: t0 - *g.pick(&[1_000i64, 1_000, 90_000_000]),
        config_sha256: "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef".into(),
        delta_enu_m: [0.01, -0.02, 0.0],
        body: json!({"mountpoint": mp, "expected_reference_generation": rg, "reason": "network_suggestion", "note": "é « x »"}),
    }
}

fn put_intent(i: &mut W, it: &ci::Intent) {
    i.x(it.key.as_bytes()).x(it.pipeline.as_bytes()).x(it.hub.as_bytes()).x(it.instance.as_bytes()).x(it.mountpoint.as_bytes());
    i.t(it.source_generation).t(it.reference_generation).t(it.created_ms).x(it.config_sha256.as_bytes());
    i.f(it.delta_enu_m[0]).f(it.delta_enu_m[1]).f(it.delta_enu_m[2]).x(it.body.to_string().as_bytes());
}

fn ack(it: &ci::Intent) -> Value {
    json!({"accepted": true, "applied": false, "kind": "reference_change", "mountpoint": it.mountpoint, "declaration_id": 7, "reference_generation": it.reference_generation})
}

fn journal_state(o: &mut W, dir: &std::path::Path) {
    let d = dir.join("correction-intents");
    let mut v: Vec<String> = std::fs::read_dir(&d).map(|r| r.flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect()).unwrap_or_default();
    v.sort();
    o.t(v.len());
    for n in &v {
        let m = std::fs::symlink_metadata(d.join(n)).map(|m| m.permissions().mode() & 0o7777).unwrap_or(0);
        o.x(n.as_bytes()).t(m).x(&std::fs::read(d.join(n)).unwrap_or_default());
    }
}

fn err_txt(e: &anyhow::Error) -> String {
    if e.downcast_ref::<uuid::Error>().is_some() || format!("{e:#}").contains("invalid character") || format!("{e:#}").contains("invalid length") || format!("{e:#}").contains("invalid group") {
        "E-uuid".into()
    } else if e.chain().count() == 1 && e.downcast_ref::<std::io::Error>().is_some() {
        "E-io".into()
    } else {
        format!("{e:#}")
    }
}

pub fn declare<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xDEC1_0005);
    let rt = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build().unwrap();
    let dir = std::path::PathBuf::from(format!("/tmp/essai-0/srx-oracle-declare-{}", std::process::id()));
    for _ in 0..300 {
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let t0 = chrono::Utc::now().timestamp_millis();
        let mut i = W::new();
        // Journal préparé.
        let prep = g.below(5);
        let recorded = intent(&mut g, t0);
        let recorded = if prep > 0 && !recorded.key.starts_with('5') && !recorded.key.starts_with('6') {
            ci::Intent { key: "550e8400-e29b-41d4-a716-446655440000".into(), ..recorded }
        } else {
            recorded
        };
        let recorded = if prep > 0 { ci::Intent { created_ms: t0 - 1_000, ..recorded } } else { recorded };
        i.t(prep);
        if prep > 0 {
            put_intent(&mut i, &recorded);
        }
        {
            let mut j = ci::Journal::open(&dir, "base").unwrap();
            if prep > 0 {
                j.begin(recorded.clone()).unwrap();
            }
            if prep >= 3 {
                j.acknowledge(ack(&recorded)).unwrap();
            }
            if prep == 4 {
                j.applied().unwrap();
            }
        }
        // Intention proposée : la même (reprise) ou une nouvelle.
        let proposed = if prep > 0 && prep < 4 && g.chance(3, 4) {
            let mut p = recorded.clone();
            if g.chance(1, 6) {
                p.instance = "inst-2".into();
            }
            p
        } else {
            let mut p = intent(&mut g, t0);
            if prep == 4 {
                p.reference_generation = recorded.reference_generation + 1;
                p.body["expected_reference_generation"] = json!(p.reference_generation);
            }
            p
        };
        put_intent(&mut i, &proposed);
        // Réponses du faux hub.
        let digest = ci::digest(&serde_json::to_vec(&recorded.body).unwrap());
        let lookup_ok = json!({
            "key": recorded.key, "kind": "reference_change", "state": "committed", "lookup_id": "{LOOKUP}",
            "hub_instance_id": recorded.instance, "source_generation": recorded.source_generation,
            "reference_generation": recorded.reference_generation, "body_sha256": digest, "status_code": 202,
            "result": ack(&recorded), "time_scale": "UTC", "observed_at_utc": "{NOW}", "stale_after_s": 30,
        });
        let script = match g.below(13) {
            0 | 1 | 2 => ok_json("202 Accepted", &ack(&proposed).to_string()),
            3 => ok_json("409 Conflict", r#"{"code":"generation_mismatch","error":"génération","retryable":false}"#),
            4 => "HTTP/1.1 500 Internal Server Error\r\nContent-Length: {LEN}\r\nConnection: close\r\n\r\npanne".to_string(),
            5 => ok_json("200 OK", "{pas du json"),
            6 => "CLOSE".to_string(),
            7 => "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 400\r\nConnection: close\r\n\r\n{\"a\":".to_string(),
            8 => "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 5000000\r\nConnection: close\r\n\r\n".to_string(),
            9 => "HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n".to_string(),
            10 => ok_json("200 OK", &lookup_ok.to_string()),
            11 => {
                let mut v = lookup_ok.clone();
                v["key"] = json!("autre");
                ok_json("200 OK", &v.to_string())
            }
            _ => {
                let mut v = lookup_ok.clone();
                v["observed_at_utc"] = json!("2020-01-01T00:00:00Z");
                ok_json("200 OK", &v.to_string())
            }
        };
        let script = if prep > 0 && prep < 4 && g.chance(2, 3) { ok_json("200 OK", &lookup_ok.to_string()) } else { script };
        i.x(script.as_bytes());
        let hub = faux_hub(vec![script.clone()]);
        std::fs::write(dir.join("jeton"), "st1.abc.secret").unwrap();
        let cfg: station_core::hub::HubConfig = serde_json::from_value(json!({"url": format!("http://127.0.0.1:{}", hub.port), "token_file": dir.join("jeton")})).unwrap();
        let client = station_core::hub::Client::new(&cfg, &dir).unwrap();
        let mut o = W::new();
        {
            let mut j = ci::Journal::open(&dir, "base").unwrap();
            let r = rt.block_on(j.declare(&client, proposed.clone(), chrono::Utc::now().timestamp_millis()));
            match r {
                Ok(mut v) => {
                    // Heure du faux hub (réponse de consultation rendue à un POST) masquée.
                    if v.get("observed_at_utc").is_some() {
                        v["observed_at_utc"] = json!("#");
                    }
                    o.t("ok").x(v.to_string().as_bytes());
                }
                Err(e) => {
                    o.t("E").x(err_txt(&e).as_bytes());
                }
            };
        }
        // Le faux hub a fini (une seule requête attendue au plus) ; sinon personne ne s'est connecté.
        if !script.is_empty() {
            let _ = std::net::TcpStream::connect(("127.0.0.1", hub.port));
        }
        std::thread::sleep(std::time::Duration::from_millis(20));
        let recus = hub.recus.lock().unwrap().clone();
        let recus: Vec<String> = recus.into_iter().filter(|r| !r.is_empty()).collect();
        o.t(recus.len());
        for r in &recus {
            o.x(r.as_bytes());
        }
        let _ = std::fs::remove_file(dir.join("jeton"));
        journal_state(&mut o, &dir);
        c.case("srx_declare", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&dir);
}

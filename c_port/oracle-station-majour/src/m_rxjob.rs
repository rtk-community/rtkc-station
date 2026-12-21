//! Parité de `receiver_job.rs` (compilé tel quel, voir rj.rs) : `file_name_ok`, `check_order`,
//! `Job` (serde_json::from_value puis to_vec_pretty), `JobResult` (from_slice), `authorize_restart`,
//! `managed_firmware`, puis sur un vrai dossier : `job_lock`, `queue_job`, `read_firmware`,
//! `ResultDirectory` (`create`, `admit_order`, `pending`, `archive`) et `run_pending` (cibles sans
//! récepteur : port série absent ou fichier ordinaire ; le récepteur scripté est au banc).
//!
//! Le dossier de la scène diffère entre l'oracle et le C : `@D` dans les entrées est remplacé de
//! chaque côté par son dossier. Les dates `at_utc` écrites à l'instant (résultats) sont remplacées
//! par `@` avant le relevé.

use std::io::Write;
use std::path::Path;

use ring::signature::Ed25519KeyPair;
use serde_json::{json, Value};

use crate::disque;
use crate::m_update::{cle, json_aleatoire, signe};
use crate::receiver_job::{acces, check_order, run_pending, Job, JobResult};
use crate::tok::{Corpus, Rng, W};

const NOMS: &[&str] = &[
    "fw.suf", "a", "A9._-+", "-x", "x..y", ".x", "é.suf", "x/y", "UM980_R4.pkg", "ab..", "a.b.c", "", " a", "a ", "a\0",
    "mosaic-x5_4.14.4.suf", "9", "a+b", "a--b", "a__", "Z.",
];

fn sha(b: &[u8]) -> String {
    ring::digest::digest(&ring::digest::SHA256, b).as_ref().iter().map(|x| format!("{x:02x}")).collect()
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn nom(g: &mut Rng) -> String {
    match g.below(12) {
        0 => "a".repeat(127 + g.below(3) as usize),
        1 => {
            let n = g.below(8) as usize;
            String::from_utf8_lossy(&g.bytes(n)).into_owned()
        }
        _ => g.pick(NOMS).to_string(),
    }
}

/// Manifeste et ordre signés, puis altérés.
fn ordre(g: &mut Rng, k: &Ed25519KeyPair, autre: &Ed25519KeyPair, bytes: &[u8]) -> Value {
    let brand = *g.pick(&["septentrio", "unicore", "septentrio", "unicore", "ublox", "Septentrio", ""]);
    let mut m = json!({
        "kind": "receiver_firmware", "brand": brand,
        "product": g.pick(&["mosaic-X5", "UM980", "", "é"]).to_string(),
        "version": g.pick(&["4.14.4", "R4.10Build11833", "Build5", "", "x"]).to_string(),
        "file_name": nom(g), "size": bytes.len() as u64, "sha256": sha(bytes),
    });
    match g.below(14) {
        0 => m["kind"] = json!("station"),
        1 => {
            m.as_object_mut().unwrap().remove(*g.pick(&["kind", "brand", "size", "sha256", "file_name", "product"]));
        }
        2 => m["size"] = json!(*g.pick(&[0u64, 128 << 20, (128 << 20) + 1, u64::MAX])),
        3 => m["size"] = json!(*g.pick(&[json!(5.0), json!(-1), json!("5"), json!(null)])),
        4 => m["sha256"] = json!(sha(bytes).to_uppercase()),
        5 => m["sha256"] = json!(*g.pick(&["", "00", "zz", &"g".repeat(64)])),
        6 => m["brand"] = json!(7),
        7 => m["extra"] = json_aleatoire(g, 1),
        8 => m["kind"] = json!(null),
        _ => {}
    }
    let signer = if g.chance(1, 12) { autre } else { k };
    let mut sig = signe(signer, &m);
    if g.chance(1, 20) {
        sig = (*g.pick(&["", "ed25519:", "x", "ed25519:AAAA"])).to_string();
    }
    let mut f = m.clone();
    f.as_object_mut().unwrap().remove("kind");
    f["manifest"] = m.clone();
    f["signature"] = json!(sig);
    f["url"] = json!("/api/v1/station/receiver-update/7/file");
    match g.below(12) {
        0 => f[*g.pick(&["brand", "product", "version", "file_name", "size", "sha256"])] = json_aleatoire(g, 2),
        1 => {
            f.as_object_mut().unwrap().remove(*g.pick(&["brand", "size", "signature", "manifest"]));
        }
        2 => f["signature"] = json!(5),
        3 => f["size"] = json!(bytes.len() as f64),
        _ => {}
    }
    let mut body = json!({"receiver_update_id": 7, "firmware": f});
    match g.below(25) {
        0 => body = json!(null),
        1 => body = json!([1, 2]),
        2 => body["firmware"] = json!("x"),
        _ => {}
    }
    body
}

fn res_unit(o: &mut W, r: anyhow::Result<()>) {
    match r {
        Ok(()) => o.b(true),
        Err(e) => o.b(false).x(format!("{e:#}").as_bytes()).x(format!("{e}").as_bytes()),
    };
}

fn job_base(k: &Ed25519KeyPair, g: &mut Rng, bytes: &[u8], brand: &str, product: &str, id: i64) -> Value {
    let name = if g.chance(1, 10) { nom(g) } else { "fw.suf".to_string() };
    let m = json!({"kind": "receiver_firmware", "brand": brand, "product": product, "version": "4.14.4",
                   "file_name": name, "size": bytes.len() as u64, "sha256": sha(bytes)});
    let sig = signe(k, &m);
    json!({
        "receiver_update_id": id, "pipeline": "base", "brand": brand, "product": product, "version": "4.14.4",
        "file": format!("@D/{id}-{name}"), "file_name": name, "sha256": sha(bytes), "size": bytes.len() as u64,
        "target": "/dev/ttyACM0", "baud": 115200,
        "not_after_utc": "2026-11-21T12:00:00Z", "created_at_utc": "2026-11-21T10:00:00Z",
        "proof": {"hub_url": "http://127.0.0.1:9", "not_before_utc": "2026-11-21T09:00:00Z", "manifest": m,
                  "signature": sig},
    })
}

const DATES: &[&str] = &[
    "2026-11-21T10:00:00Z", "2026-11-21T10:00:00.5Z", "2026-11-21T10:00:00.123456789Z", "2026-11-21T11:00:00+01:00",
    "2026-11-21 10:00:00Z", "2016-12-31T23:59:60Z", "2016-12-31T23:59:60.25Z", "0000-01-01T00:00:00+01:00",
    "9999-12-31T23:59:59-01:00", "2026-11-21", "", "x", "2026-13-01T00:00:00Z", "2026-11-21T10:00:00z",
    "2026-11-21T10:00:00.000100Z", "2026-11-21T10:00:00Z ",
];

fn mutation(g: &mut Rng, v: &mut Value) {
    let champs = [
        "receiver_update_id", "pipeline", "brand", "product", "version", "file", "file_name", "sha256", "size", "target",
        "baud", "not_after_utc", "created_at_utc", "proof",
    ];
    for _ in 0..g.below(3) {
        let c = *g.pick(&champs);
        match g.below(10) {
            0 => {
                v.as_object_mut().unwrap().remove(c);
            }
            1 | 2 => v[c] = json_aleatoire(g, 2),
            3 => v[c] = json!(*g.pick(&[json!(-1), json!(0), json!(u64::MAX), json!(4294967296u64), json!(4294967295u64),
                                       json!(1.5), json!(1e300), json!(9223372036854775807u64), json!(9223372036854775808u64),
                                       json!(-9223372036854775807i64), json!(2.0), json!(1e-7)])),
            4 => v[c] = json!(*g.pick(DATES)),
            5 => {
                v["proof"] = match g.below(6) {
                    0 => json!(null),
                    1 => json!(["http://127.0.0.1:9", "2026-11-21T09:00:00Z", {}, "s"]),
                    2 => json!(["http://127.0.0.1:9", "2026-11-21T09:00:00Z", {}]),
                    3 => json!(["http://127.0.0.1:9", "2026-11-21T09:00:00Z", {}, "s", 5]),
                    4 => json!({"hub_url": "u", "manifest": null}),
                    _ => json_aleatoire(g, 1),
                }
            }
            6 => {
                if let Some(p) = v.get_mut("proof").and_then(Value::as_object_mut) {
                    let k = *g.pick(&["hub_url", "not_before_utc", "manifest", "signature"]);
                    if g.chance(1, 2) {
                        p.remove(k);
                    } else {
                        p.insert(k.into(), json_aleatoire(g, 2));
                    }
                }
            }
            7 => v["zzz"] = json_aleatoire(g, 1),
            _ => v[c] = json!(*g.pick(&["", "x", "\0a", "é", "\"\\"])),
        }
    }
}

pub fn pures<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5eed_12b0);
    for _ in 0..2000 {
        let n = nom(&mut g);
        let mut i = W::new();
        i.x(n.as_bytes());
        let mut o = W::new();
        o.b(acces::file_name_ok(&n));
        c.case("smj_rx_name", &i, &o);
    }
    let (k, _, pk) = cle(&mut g);
    let (autre, _, pk2) = cle(&mut g);
    for _ in 0..4000 {
        let n = g.below(40) as usize;
        let bytes = g.bytes(n + 1);
        let body = ordre(&mut g, &k, &autre, &bytes);
        // Relu depuis son texte, comme le C (les flottants ne font pas toujours l'aller-retour).
        let body: Value = serde_json::from_str(&serde_json::to_string(&body).unwrap()).unwrap();
        let key = match g.below(14) {
            0 => String::new(),
            1 => pk2.clone(),
            2 => "ed25519:".into(),
            _ => pk.clone(),
        };
        let mut i = W::new();
        i.x(serde_json::to_string(&body).unwrap().as_bytes()).x(key.as_bytes());
        let mut o = W::new();
        match check_order(&body, &key) {
            Ok((b, p, v, f, s, h)) => o.b(true).x(b.as_bytes()).x(p.as_bytes()).x(v.as_bytes()).x(f.as_bytes()).t(s).x(h.as_bytes()),
            Err(e) => o.b(false).x(e.as_bytes()),
        };
        c.case("smj_rx_order", &i, &o);
    }
    // Job : from_value puis to_vec_pretty.
    for _ in 0..4000 {
        let bytes = { let n = 1 + g.below(20) as usize; g.bytes(n) };
        let mut v = { let id = 1 + g.below(9) as i64; job_base(&k, &mut g, &bytes, "septentrio", "mosaic-X5", id) };
        if g.chance(1, 3) {
            for c2 in ["not_after_utc", "created_at_utc"] {
                v[c2] = json!(*g.pick(DATES));
            }
        }
        if g.chance(4, 5) {
            mutation(&mut g, &mut v);
        }
        let text = serde_json::to_string(&v).unwrap();
        let v: Value = serde_json::from_str(&text).unwrap();
        let mut i = W::new();
        i.x(text.as_bytes());
        let mut o = W::new();
        match serde_json::from_value::<Job>(v) {
            Ok(j) => o.b(true).x(&serde_json::to_vec_pretty(&j).unwrap()),
            Err(e) => o.b(false).x(e.to_string().as_bytes()),
        };
        c.case("smj_rx_job", &i, &o);
    }
    // JobResult : from_slice.
    for _ in 0..4000 {
        let text = { let id = 1 + g.below(9) as i64; resultat(&mut g, "base", id) };
        let mut i = W::new();
        i.x(&text);
        let mut o = W::new();
        match serde_json::from_slice::<JobResult>(&text) {
            Ok(r) => o.b(true).x(&serde_json::to_vec_pretty(&r).unwrap()),
            Err(_) => o.b(false),
        };
        c.case("smj_rx_result", &i, &o);
    }
    // authorize_restart.
    for _ in 0..3000 {
        let bytes = { let n = 1 + g.below(20) as usize; g.bytes(n) };
        let brand = *g.pick(&["septentrio", "unicore"]);
        let mut v = { let id = 1 + g.below(9) as i64; job_base(&k, &mut g, &bytes, brand, "UM980", id) };
        let (toml, now) = config(&mut g, &pk, &pk2, &mut v);
        if g.chance(1, 4) {
            mutation(&mut g, &mut v);
        }
        let Ok(job) = serde_json::from_value::<Job>(v.clone()) else { continue };
        let cfg = match station_core::config::Config::parse(&toml) {
            Ok(c) => c,
            Err(_) => continue,
        };
        let mut i = W::new();
        i.x(serde_json::to_string(&v).unwrap().as_bytes()).x(toml.as_bytes()).x(now.as_bytes());
        let mut o = W::new();
        res_unit(&mut o, acces::authorize_restart(&job, &cfg, now.parse().unwrap()));
        c.case("smj_rx_auth", &i, &o);
    }
    // managed_firmware (dossier logique quelconque, `@D` non remplacé ici).
    for _ in 0..2000 {
        let bytes = g.bytes(3);
        let id = *g.pick(&[1i64, 7, 0, -3, 123456789012]);
        let mut v = job_base(&k, &mut g, &bytes, "septentrio", "x", id);
        let dir = *g.pick(&["/a/b", "/a/b/", "a", "", "./a", "/", "a//b", "/a/./b", "/a/../b"]);
        let name = v["file_name"].as_str().unwrap().to_string();
        let file = match g.below(10) {
            0 => format!("{dir}//{id}-{name}"),
            1 => format!("{dir}/./{id}-{name}/"),
            2 => format!("{dir}/../{id}-{name}"),
            3 => format!("{dir}/{}-{name}", id + 1),
            4 => format!("./{dir}/{id}-{name}"),
            5 => format!("{id}-{name}"),
            _ => Path::new(dir).join(format!("{id}-{name}")).to_str().unwrap().to_string(),
        };
        v["file"] = json!(file);
        let job: Job = serde_json::from_value(v.clone()).unwrap();
        let mut i = W::new();
        i.x(serde_json::to_string(&v).unwrap().as_bytes()).x(dir.as_bytes());
        let mut o = W::new();
        match acces::managed_firmware(&job, Path::new(dir)) {
            Ok(p) => o.b(true).x(p.to_str().unwrap().as_bytes()),
            Err(e) => o.b(false).x(format!("{e:#}").as_bytes()),
        };
        c.case("smj_rx_managed", &i, &o);
    }
}

/// Texte d'un `JobResult` plus ou moins valable.
fn resultat(g: &mut Rng, pipeline: &str, id: i64) -> Vec<u8> {
    let at = *g.pick(DATES);
    let before = if g.chance(1, 2) { json!(null) } else { json!("4.14.0") };
    let pretty = g.chance(1, 2);
    let r = json!({"receiver_update_id": id, "pipeline": pipeline, "state": "installed", "before_version": before,
                   "after_version": "4.14.4", "reason": "ok", "at_utc": at});
    let base = if pretty { serde_json::to_vec_pretty(&r).unwrap() } else { serde_json::to_vec(&r).unwrap() };
    match g.below(22) {
        0 => format!(r#"[{id},"{pipeline}","failed",null,"x","r","{at}"]"#).into_bytes(),
        1 => format!(r#"[{id},"{pipeline}","failed",null,"x","r"]"#).into_bytes(),
        2 => format!(r#"[{id},"{pipeline}","failed",null,"x","r","{at}",1]"#).into_bytes(),
        3 => format!(r#"{{"receiver_update_id":{id},"receiver_update_id":{id},"pipeline":"{pipeline}","state":"s","reason":"r","at_utc":"{at}"}}"#).into_bytes(),
        4 => format!(r#"{{"x":1,"x":2,"receiver_update_id":{id},"pipeline":"{pipeline}","state":"s","reason":"r","at_utc":"{at}"}}"#).into_bytes(),
        5 => {
            let mut b = format!(r#"{{"z":"#).into_bytes();
            b.extend_from_slice(*g.pick(&[&b"\"\xff\xfe\""[..], b"\"\\ud800\"", b"[[[[1]]]]", b"\"\\uZZZZ\"", b"01", b"-", b"1.",
                                          b"[1,]", b"{\"a\" 1}", b"tru", b"\"\x01\"", b"1e5", b"-0.0e-0"]));
            b.extend_from_slice(format!(r#","receiver_update_id":{id},"pipeline":"{pipeline}","state":"s","reason":"r","at_utc":"{at}"}}"#).as_bytes());
            b
        }
        6 => {
            let mut b = base.clone();
            b.extend_from_slice(*g.pick(&[&b" \n"[..], b"x", b"{}", b"\t"]));
            b
        }
        7 => base[..base.len() - 1 - g.below(base.len() as u64 - 1) as usize].to_vec(),
        8 => format!(r#"{{"receiver_update_id":{id}.0,"pipeline":"{pipeline}","state":"s","reason":"r","at_utc":"{at}"}}"#).into_bytes(),
        9 => format!(r#"{{"pipeline":"{pipeline}","state":"s","reason":"r","at_utc":"{at}"}}"#).into_bytes(),
        10 => format!(r#"{{"receiver_update_id":{id},"pipeline":"{pipeline}","state":"s","reason":"r","at_utc":"{at}","before_version":5}}"#).into_bytes(),
        11 => format!(r#"{{"receiver_update_id":{id},"pipeline":"p\u00e9","state":"\ud83d\ude00","reason":"\u0000","at_utc":"{at}"}}"#).into_bytes(),
        12 => b"[]".to_vec(),
        13 => b"null".to_vec(),
        14 => format!(r#"{{"receiver_update_id":{id},"pipeline":"{pipeline}","state":"s","reason":"r","at_utc":"{at}",}}"#).into_bytes(),
        15 => format!(r#"{{"r\u0065ceiver_update_id":{id},"pipeline":"{pipeline}","state":"s","reason":"r","at_utc":"{at}"}}"#).into_bytes(),
        _ => base,
    }
}

/// Configuration (TOML) et instant, et retouches de la tâche pour viser ou manquer chaque contrôle.
fn config(g: &mut Rng, pk: &str, pk2: &str, v: &mut Value) -> (String, String) {
    let hub_pipeline = match g.below(4) {
        0 => "pipeline = \"base\"\n",
        1 => "pipeline = \"rover\"\n",
        _ => "",
    };
    let target = match g.below(5) {
        0 => "receiver_target = \"tcp:127.0.0.1:5000\"\n",
        1 => "receiver_target = \"/dev/ttyACM0\"\n",
        _ => "",
    };
    let baud = match g.below(5) {
        0 => "receiver_baud = 9600\n",
        1 => "receiver_baud = 115200\n",
        _ => "",
    };
    let key = match g.below(8) {
        0 => String::new(),
        1 => "update_signing_key = \"\"\n".into(),
        2 => format!("update_signing_key = \"{pk2}\"\n"),
        _ => format!("update_signing_key = \"{pk}\"\n"),
    };
    let rupd = if g.chance(1, 10) { "false" } else { "true" };
    let url = if g.chance(1, 10) { "http://127.0.0.1:8" } else { "http://127.0.0.1:9" };
    let input = match g.below(4) {
        0 => "kind = \"tcp\"\naddress = \"127.0.0.1:5000\"\n",
        1 => "kind = \"serial\"\ndevice = \"/dev/ttyACM0\"\nbaud = 9600\n",
        _ => "kind = \"serial\"\ndevice = \"/dev/ttyACM0\"\nbaud = 115200\n",
    };
    let first = if g.chance(1, 6) { "rover" } else { "base" };
    let second = if first == "base" { "rover" } else { "base" };
    let toml = format!(
        "[[pipeline]]\nid = \"{first}\"\n[[pipeline.input]]\n{input}\n[[pipeline]]\nid = \"{second}\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5001\"\n\n[[hub]]\nurl = \"{url}\"\ntoken_file = \"t\"\nreceiver_updates = {rupd}\n{hub_pipeline}{target}{baud}{key}"
    );
    match g.below(8) {
        0 => v["target"] = json!("tcp:127.0.0.1:5000"),
        1 => v["baud"] = json!(9600),
        2 => v["pipeline"] = json!(*g.pick(&["rover", "autre"])),
        3 => v["receiver_update_id"] = json!(*g.pick(&[0, -1])),
        4 => v["created_at_utc"] = json!(*g.pick(&["2026-11-21T08:00:00Z", "2026-11-21T13:00:00Z", "2026-11-22T00:00:00Z"])),
        _ => {}
    }
    let now = *g.pick(&["2026-11-21T10:30:00Z", "2026-11-21T10:00:00Z", "2026-11-21T08:59:59Z", "2026-11-21T09:00:00Z",
                        "2026-11-21T09:59:59.999999999Z", "2026-11-22T10:00:00Z"]);
    (toml, now.to_string())
}

/// Dates `at_utc` des résultats écrits à l'instant : remplacées par `@`.
fn masque_resultats(dir: &Path) {
    let Ok(rd) = std::fs::read_dir(dir) else { return };
    for e in rd.flatten() {
        let n = e.file_name().to_string_lossy().into_owned();
        if !n.starts_with("result-") || !e.file_type().map(|t| t.is_file()).unwrap_or(false) {
            continue;
        }
        let p = e.path();
        let s = std::fs::read(&p).unwrap();
        std::fs::write(&p, masque_at(&s)).unwrap();
    }
}

pub fn masque_at(s: &[u8]) -> Vec<u8> {
    let k = b"\"at_utc\": \"";
    let mut out = Vec::new();
    let mut i = 0;
    while i < s.len() {
        if s[i..].starts_with(k) {
            out.extend_from_slice(k);
            i += k.len();
            while i < s.len() && s[i] != b'"' {
                i += 1;
            }
            out.push(b'@');
        } else {
            out.push(s[i]);
            i += 1;
        }
    }
    out
}

fn sub(s: &str, d: &Path) -> String {
    s.replace("@D", d.to_str().unwrap())
}

pub fn disque<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xd15c_0a77);
    let (k, _, pk) = cle(&mut g);
    // job_lock et queue_job.
    for n in 0..1200 {
        let root = disque::racine(n);
        let bytes = { let n = 1 + g.below(30) as usize; g.bytes(n) };
        let id = 1 + g.below(4) as i64;
        let mut v = job_base(&k, &mut g, &bytes, "septentrio", "mosaic-X5", id);
        let name = v["file_name"].as_str().unwrap_or("").to_string();
        let mut sc = vec![];
        let rdir = match g.below(12) {
            0 => "",
            1 => "f receiver 644 00",
            2 => "l receiver autre",
            _ => "d receiver 755",
        };
        if g.chance(1, 12) {
            sc.push("d autre 755".to_string());
        }
        if !rdir.is_empty() {
            sc.push(rdir.to_string());
        }
        if rdir.starts_with('d') {
            for _ in 0..g.below(3) {
                sc.push(match g.below(9) {
                    0 => "f receiver/job.json 600 7b7d".into(),
                    1 => "l receiver/job.running.json nulle-part".into(),
                    2 => "f receiver/.job.lock 644 ".into(),
                    3 => "d receiver/.job.lock 700".into(),
                    4 => "l receiver/.job.lock ../x".into(),
                    5 if acces::file_name_ok(&name) => format!("f receiver/{id}-{name} 600 00"),
                    6 => "f receiver/.job.lock 600 ".into(),
                    7 => "f x 600 \nh receiver/.job.lock x".into(),
                    _ => "d receiver/job.running.json 700".into(),
                });
            }
        }
        // Un seul ordre par chemin (le premier).
        let mut vus = std::collections::HashSet::new();
        let sc: String = sc
            .join("\n")
            .lines()
            .filter(|l| !l.is_empty() && vus.insert(l.split(' ').nth(1).unwrap_or("").to_string()))
            .collect::<Vec<_>>()
            .join("\n");
        disque::scene(&root, &sc);
        let dir = root.join("receiver");
        let mut payload = bytes.clone();
        match g.below(10) {
            0 => payload.push(0),
            1 => v["sha256"] = json!(sha(&bytes).to_uppercase()),
            2 => v["file"] = json!("@D/../x"),
            3 => v["receiver_update_id"] = json!(0),
            _ => {}
        }
        if v["file"] == json!(format!("@D/{id}-{name}")) || g.chance(1, 2) {
            v["file"] = json!(sub(v["file"].as_str().unwrap_or(""), &dir));
        }
        let held = g.chance(1, 10);
        let text = serde_json::to_string(&v).unwrap().replace(dir.to_str().unwrap(), "@D");
        let job: Job = serde_json::from_value(serde_json::from_str(&sub(&text, &dir)).unwrap()).unwrap();
        let mut i = W::new();
        i.x(sc.as_bytes()).x(text.as_bytes()).x(&payload).b(held);
        let mut o = W::new();
        let garde = if held { acces::job_lock(&dir).ok() } else { None };
        o.b(garde.is_some());
        res_unit(&mut o, acces::queue_job(&dir, &job, &payload));
        drop(garde);
        o.x(disque::masque(&disque::releve(&root)).replace(&hex(root.to_str().unwrap().as_bytes()), "@R").as_bytes());
        c.case("smj_rx_queue", &i, &o);
        let _ = std::fs::remove_dir_all(&root);
    }
    // read_firmware.
    for n in 0..800 {
        let root = disque::racine(n);
        let size = g.below(6);
        let sc = match g.below(7) {
            0 => format!("f fw 600 {}", hex(&g.bytes(size as usize))),
            1 => "l fw cible\nf cible 600 0102".into(),
            2 => "d fw 700".into(),
            3 => "p fw".into(),
            4 => format!("s fw {}", (128u64 << 20) + g.below(2)),
            5 => String::new(),
            _ => format!("f fw 600 {}", hex(&{ let n = 1 + g.below(4) as usize; g.bytes(n) })),
        };
        disque::scene(&root, &sc);
        let expected = *g.pick(&[0, 1, 2, 3, 4, 5, 128 << 20, (128 << 20) + 1]);
        let mut i = W::new();
        i.x(sc.as_bytes()).t(expected);
        let mut o = W::new();
        match acces::read_firmware(&root.join("fw"), expected) {
            Ok(b) => o.b(true).t(b.len()).x(sha(&b).as_bytes()),
            Err(e) => o.b(false).x(format!("{e:#}").as_bytes()),
        };
        c.case("smj_rx_readfw", &i, &o);
        let _ = std::fs::remove_dir_all(&root);
    }
    // ResultDirectory.
    for n in 0..1500 {
        let root = disque::racine(n);
        let mut sc: Vec<String> = Vec::new();
        let mode = g.below(14);
        match mode {
            0 => {}
            1 => sc.push("f receiver 644 00".into()),
            2 => sc.push("d cible 755\nl receiver cible".into()),
            _ => sc.push("d receiver 755".into()),
        }
        if mode >= 3 {
            let h = g.below(8);
            match h {
                0 => sc.push("d receiver/history 755".into()),
                1 => sc.push("f receiver/history 644 00".into()),
                2 => sc.push("l receiver/history ../ailleurs".into()),
                3 => sc.push("d ailleurs 755\nl receiver/history ../ailleurs".into()),
                _ => {}
            }
            for _ in 0..g.below(7) {
                let id = *g.pick(&[1i64, 2, 3, 7, 0, 12]);
                let nm = match g.below(10) {
                    0 => "result-0.json".to_string(),
                    1 => format!("result-+{id}.json"),
                    2 => format!("result-0{id}.json"),
                    3 => "result-x.json".into(),
                    4 => format!("autre-{id}.json"),
                    _ => format!("result-{id}.json"),
                };
                if sc.iter().any(|l| l.split(' ').nth(1) == Some(&format!("receiver/{nm}"))) {
                    continue;
                }
                let p = format!("receiver/{nm}");
                let pl = if g.chance(1, 6) { "rover" } else { "base" };
                let rid = if g.chance(1, 8) { id + 1 } else { id };
                match g.below(14) {
                    0 => sc.push(format!("d {p} 700")),
                    1 => sc.push(format!("l {p} ../dehors.json")),
                    2 => sc.push(format!("p {p}")),
                    3 => sc.push(format!("s {p} {}", 65536 + g.below(2))),
                    4 if h == 0 => {
                        sc.push(format!("f {p} 600 {}", hex(&resultat(&mut g, pl, rid))));
                        sc.push(format!("h receiver/history/{nm} {p}"));
                    }
                    5 => {
                        sc.push(format!("f {p} 600 {}", hex(&resultat(&mut g, pl, rid))));
                        sc.push(format!("h receiver/copie-{nm} {p}"));
                    }
                    6 if h == 0 => {
                        sc.push(format!("f {p} 600 {}", hex(&resultat(&mut g, pl, rid))));
                        sc.push(format!("f receiver/history/{nm} 600 00"));
                    }
                    _ => sc.push(format!("f {p} 600 {}", hex(&resultat(&mut g, pl, rid)))),
                }
            }
        }
        let sc = sc.join("\n");
        disque::scene(&root, &sc);
        let el = *g.pick(&[4096usize, 1, 2, 3, 5]);
        let rl = *g.pick(&[128usize, 0, 1, 2]);
        let ids: Vec<i64> = (0..3).map(|_| *g.pick(&[1i64, 2, 3, 7, 0, -1, 12])).collect();
        let body = if g.chance(1, 8) { json!({"state": "running"}) } else { json!({"state": "planned"}) };
        let mut i = W::new();
        i.x(sc.as_bytes()).t(el).t(rl).x(serde_json::to_string(&body).unwrap().as_bytes());
        for id in &ids {
            i.t(id);
        }
        let mut o = W::new();
        match acces::results_create(&root.join("receiver")) {
            Err(e) => {
                o.b(false).x(format!("{e:#}").as_bytes());
            }
            Ok(d) => {
                o.b(true);
                for id in &ids {
                    match d.admit_order(*id, &body) {
                        Ok(()) => o.b(true),
                        Err(e) => o.b(false).x(format!("{e}").as_bytes()),
                    };
                }
                match d.pending("base", el, rl) {
                    Err(e) => {
                        o.b(false).x(format!("{e:#}").as_bytes());
                    }
                    Ok(v) => {
                        o.b(true).t(v.len());
                        for (s, r) in &v {
                            o.x(s.name().as_bytes()).x(&serde_json::to_vec_pretty(r).unwrap());
                            match d.archive(s) {
                                Ok(()) => o.b(true),
                                Err(e) => o.b(false).x(format!("{e}").as_bytes()),
                            };
                        }
                    }
                }
            }
        }
        o.x(disque::masque(&disque::releve(&root)).as_bytes());
        c.case("smj_rx_results", &i, &o);
        let _ = std::fs::remove_dir_all(&root);
    }
    // run_pending, sans récepteur.
    let rt = tokio::runtime::Builder::new_current_thread().enable_all().build().unwrap();
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_secs() as i64;
    let date = |d: i64| {
        let t = horodate::Horodate::from_timestamp(now + d, 0).unwrap();
        t.to_rfc3339_secs()
    };
    for n in 0..1200 {
        let root = disque::racine(n);
        let bytes = { let n = 1 + g.below(30) as usize; g.bytes(n) };
        let id = 1 + g.below(4) as i64;
        let brand = *g.pick(&["septentrio", "unicore", "septentrio"]);
        let mut v = job_base(&k, &mut g, &bytes, brand, "UM980", id);
        let tgt = *g.pick(&["/nonexistent/ttyX", "@R/tty", "@R/receiver"]);
        v["target"] = json!(tgt);
        v["created_at_utc"] = json!(date(-3600));
        v["not_after_utc"] = json!(date(*g.pick(&[3600, -600, -1800, 3600])));
        v["proof"]["not_before_utc"] = json!(date(-7200));
        if g.chance(1, 5) {
            mutation(&mut g, &mut v);
        }
        let name = v["file_name"].as_str().unwrap_or("x").to_string();
        let mut sc = vec!["f tty 644 00".to_string()];
        let rmode = g.below(12);
        match rmode {
            0 => {}
            1 => sc.push("f receiver 644 00".into()),
            2 => sc.push("d cible 755\nl receiver cible".into()),
            _ => sc.push("d receiver 755".into()),
        }
        if rmode >= 3 {
            let jt = serde_json::to_vec_pretty(&v).unwrap();
            match g.below(10) {
                0 => sc.push(format!("f receiver/job.running.json 600 {}", hex(&jt))),
                1 => sc.push("f receiver/job.running.json 600 7b7d".into()),
                2 => sc.push(format!("f receiver/job.json 600 {}", hex(b"{\"receiver_update_id\":\"x\"}"))),
                3 => sc.push("p receiver/job.json".into()),
                4 => {}
                5 => sc.push("f receiver/.job.lock 644 ".into()),
                _ => sc.push(format!("f receiver/job.json 600 {}", hex(&jt))),
            }
            match if acces::file_name_ok(&name) { g.below(6) } else { 0 } {
                0 => {}
                1 => sc.push(format!("f receiver/{id}-{name} 600 {}", hex(&g.bytes(bytes.len())))),
                2 => sc.push(format!("l receiver/{id}-{name} ../tty")),
                _ => sc.push(format!("f receiver/{id}-{name} 600 {}", hex(&bytes))),
            }
        }
        let sc: String = sc.join("\n");
        let toml = format!(
            "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5000\"\n\n[[hub]]\nurl = \"http://127.0.0.1:9\"\ntoken_file = \"t\"\nreceiver_updates = true\nreceiver_target = \"{tgt}\"\nreceiver_baud = 115200\nupdate_signing_key = \"{pk}\"\n"
        );
        let text = serde_json::to_string(&v).unwrap();
        // Le job référence `@R` (racine) et `@D` (dossier des tâches) : remplacés de chaque côté.
        let reel = |s: &str| s.replace("@D", root.join("receiver").to_str().unwrap()).replace("@R", root.to_str().unwrap());
        let sc_reel = {
            let jt_reel: Vec<String> = sc
                .lines()
                .map(|l| {
                    let p: Vec<&str> = l.splitn(4, ' ').collect();
                    if p[0] == "f" && p[1].ends_with(".json") && p.len() == 4 {
                        let b = (0..p[3].len() / 2).map(|i| u8::from_str_radix(&p[3][2 * i..2 * i + 2], 16).unwrap()).collect::<Vec<u8>>();
                        format!("f {} {} {}", p[1], p[2], hex(reel(&String::from_utf8_lossy(&b)).as_bytes()))
                    } else {
                        l.to_string()
                    }
                })
                .collect();
            jt_reel.join("\n")
        };
        disque::scene(&root, &sc_reel);
        let cfg = station_core::config::Config::parse(&reel(&toml)).unwrap();
        let mut i = W::new();
        i.x(sc.as_bytes()).x(toml.as_bytes()).x(text.as_bytes());
        let mut o = W::new();
        let r = rt.block_on(run_pending(&root, &root, &cfg));
        match r {
            Some(r) => {
                let t = serde_json::to_vec_pretty(&r).unwrap();
                let s = String::from_utf8(masque_at(&t)).unwrap().replace(root.to_str().unwrap(), "@R");
                o.b(true).x(s.as_bytes())
            }
            None => o.b(false),
        };
        masque_resultats(&root.join("receiver"));
        let rel = disque::masque(&disque::releve(&root));
        o.x(rel.replace(&hex(root.to_str().unwrap().as_bytes()), "@R").as_bytes());
        c.case("smj_rx_pending", &i, &o);
        let _ = std::fs::remove_dir_all(&root);
    }
}

//! Rotation des clés de publication : `Horodate::from_str` (horodate), `key_rotation::audit`
//! (chaînes signées Ed25519 par ring, altérées), `key_rotation_state::validate` et `advance`,
//! `key_rotation_journal` (initialize, open, prepare, commit sur vrai dossier). Les erreurs de
//! serde_json sont comparées par classe (« E-json »), les erreurs système aussi (« E-io »).

use crate::m_reecriture::base;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;

use base64::Engine;
use horodate::Horodate;
use ring::signature::{Ed25519KeyPair, KeyPair};
use serde_json::{json, Value};
use station_core::{hub::HubConfig, key_rotation, key_rotation_journal as kj, key_rotation_state as ks};

pub fn err_class(e: &anyhow::Error) -> String {
    if e.downcast_ref::<serde_json::Error>().is_some() {
        "E-json".into()
    } else if e.downcast_ref::<std::io::Error>().is_some() {
        "E-io".into()
    } else {
        e.to_string()
    }
}

fn enc(b: &[u8]) -> String {
    format!("ed25519:{}", base64::engine::general_purpose::STANDARD.encode(b))
}

fn key(n: u8) -> Ed25519KeyPair {
    Ed25519KeyPair::from_seed_unchecked(&[n; 32]).unwrap()
}

fn public(k: &Ed25519KeyPair) -> String {
    enc(k.public_key().as_ref())
}

const STAMPS: [&str; 6] = ["2026-11-07T12:00:00Z", "2026-11-08T00:00:00Z", "2020-01-01T00:00:00Z", "2026-11-07 12:00:00+01:00", "2030-01-01T00:00:00Z", "2026-11-07T23:59:60Z"];

fn step(g: &mut Rng, a: &Ed25519KeyPair, b: &Ed25519KeyPair, seq: u64, stamp: &str) -> Value {
    let mut statement = json!({"kind":"rtkc-update-key-rotation","hub_instance_id": *g.pick(&["fixture", "restored"]),"seq":seq,"old_key":public(a),"new_key":public(b),"rotated_at_utc":stamp});
    let text = station_core::update::canonical(&statement);
    let mut e = json!({"statement":statement.clone(),"signature_old":enc(a.sign(text.as_bytes()).as_ref()),"signature_new":enc(b.sign(text.as_bytes()).as_ref())});
    match g.below(30) {
        0 => {
            statement["seq"] = json!(seq + 100);
            e["statement"] = statement;
        }
        1 => {
            e["signature_old"] = e["signature_new"].clone();
        }
        2 => {
            e["extra"] = json!(1);
        }
        3 => {
            e["statement"]["note"] = json!("x");
        }
        4 => {
            e["statement"]["kind"] = json!("autre");
        }
        5 => {
            e["statement"]["hub_instance_id"] = json!("");
        }
        6 => {
            let s = e["signature_new"].as_str().unwrap().to_string();
            e["signature_new"] = json!(format!("{}A=", &s[..94]));
        }
        _ => {}
    }
    e
}

/// Chaîne de `n` rotations à partir de la graine `s0` (graines croissantes, dates tirées).
fn chain(g: &mut Rng, s0: u8, n: usize, seq0: u64) -> (Value, Vec<Ed25519KeyPair>) {
    let mut keys = vec![key(s0)];
    let mut v = Vec::new();
    let mut seq = seq0;
    let mut stamp = 0usize;
    for i in 0..n {
        let next = if g.chance(1, 25) { s0 } else { s0 + 1 + i as u8 };
        keys.push(key(next));
        seq += if g.chance(1, 20) { 0 } else { 1 + g.below(3) };
        if g.chance(1, 6) {
            stamp = g.below(STAMPS.len() as u64) as usize;
        }
        let e = step(g, &keys[i], &keys[i + 1], seq, STAMPS[stamp]);
        v.push(e);
    }
    (Value::Array(v), keys)
}

fn date(g: &mut Rng) -> String {
    let mut s = match g.below(4) {
        0 => crate::m_correction::date(g),
        _ => format!(
            "{}{:04}{}-{}{:02}-{:02}{}{:02}:{:02}{}:{:02}{}{}",
            g.pick(&["", "", " ", "+", "-", "+0"]),
            g.pick(&[2026i64, 1970, 0, 9999, 262142, 262143, 99999]),
            g.pick(&["", "", " "]),
            g.pick(&["", "", " "]),
            g.range_i(0, 14),
            g.range_i(0, 33),
            g.pick(&["T", "t", " ", "  ", "_"]),
            g.range_i(0, 25),
            g.range_i(0, 61),
            g.pick(&["", "", " "]),
            g.range_i(0, 62),
            if g.chance(1, 3) { format!(".{}", g.below(10_000_000_000)) } else { String::new() },
            g.pick(&["Z", "z", " UTC", "utc", "+01:00", "-23:59", "+24:00", "+99:59", "+0100", "+01 00", "−02:00", "+1", "+01:", "+01:6", "+01:60", "", "Z ", " Z", "+00:00x", "UTCx", "\u{a0}Z"]),
        ),
    };
    if g.chance(1, 10) {
        let n = g.below(s.len() as u64 + 1) as usize;
        s = String::from_utf8_lossy(&s.as_bytes()[..n]).into_owned();
    }
    s
}

fn put_utc(o: &mut W, t: Horodate) {
    o.t(t.timestamp()).t(t.timestamp_subsec_nanos());
}

fn hub(url: &str, k: Option<&str>, hist: Option<&str>) -> HubConfig {
    let mut v = json!({"url": url, "token_file": "secrets/t"});
    if let Some(k) = k {
        v["update_signing_key"] = json!(k);
    }
    if let Some(h) = hist {
        v["update_key_history"] = json!(h);
    }
    serde_json::from_value(v).unwrap()
}

pub fn keyrot<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x0E25);
    // horodate (analyse RFC 3339 de la production)
    for _ in 0..20000 {
        let s = date(&mut g);
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        match s.parse::<Horodate>() {
            Ok(t) => {
                o.t("ok");
                put_utc(&mut o, t);
            }
            Err(e) => {
                o.t("E").x(e.to_string().as_bytes());
            }
        }
        c.case("st_chrono_utc", &i, &o);
    }
    let now: Horodate = "2026-11-08T01:00:00Z".parse().unwrap();
    // audit
    for _ in 0..3000 {
        let s0 = 1 + g.below(50) as u8;
        let n = g.below(5) as usize;
        let seq0 = *g.pick(&[0u64, 0, 3]);
        let (ch, keys) = chain(&mut g, s0, n, seq0);
        let pinned = match g.below(10) {
            0 => public(&key(200)),
            1 => "ed25519:abc".into(),
            _ => public(&keys[0]),
        };
        let mut i = W::new();
        i.x(pinned.as_bytes()).t(seq0).x(ch.to_string().as_bytes());
        put_utc(&mut i, now);
        let mut o = W::new();
        match key_rotation::audit(&pinned, seq0, &ch, now) {
            Ok(r) => {
                o.t("ok").x(r.key.as_bytes()).t(r.seq).t(r.steps);
            }
            Err(e) => {
                o.t("E").x(e.to_string().as_bytes());
            }
        }
        c.case("st_key_audit", &i, &o);
    }
    // key_rotation_state : validate, advance
    for _ in 0..3000 {
        let s0 = 1 + g.below(50) as u8;
        let n = g.below(4) as usize;
        let (ch, keys) = chain(&mut g, s0, n, 0);
        let url = *g.pick(&["https://hub.example.org", "https://hub.example.org/", "http://127.0.0.1:18080", "ftp://x"]);
        let endpoint = station_core::hub::check_url(url).map(|(_, e)| e).unwrap_or_default();
        let last = keys.last().map(public).unwrap();
        let seq = ch.as_array().unwrap().iter().filter_map(|e| e["statement"]["seq"].as_u64()).last().unwrap_or(0);
        let rec = json!({"schema": 1, "endpoint": endpoint, "anchor": public(&keys[0]), "chain": ch, "seq": seq});
        let hist = match g.below(9) {
            0 => None,
            1 => Some("{\"schema\":1}".to_string()),
            2 => Some(format!("{{\"schema\":1,\"schema\":1,{}", &rec.to_string()[1..])),
            3 => {
                let mut r = rec.clone();
                r["endpoint"] = json!("https://autre.example.org");
                Some(r.to_string())
            }
            4 => {
                let mut r = rec.clone();
                r["seq"] = json!(seq + 1);
                Some(r.to_string())
            }
            5 => Some(format!("[1,{:?},{:?},{},{}]", endpoint, public(&keys[0]), ch, seq)),
            _ => Some(rec.to_string()),
        };
        let signing = match g.below(8) {
            0 => None,
            1 => Some(public(&keys[0])),
            _ => Some(last.clone()),
        };
        let h = hub(url, signing.as_deref(), hist.as_deref());
        let mut i = W::new();
        i.x(url.as_bytes());
        match &signing {
            Some(k) => i.x(k.as_bytes()),
            None => i.none(),
        };
        match &hist {
            Some(k) => i.x(k.as_bytes()),
            None => i.none(),
        };
        put_utc(&mut i, now);
        let mut o = W::new();
        match ks::validate(&h, now) {
            Ok(()) => o.t("ok"),
            Err(e) => o.t("E").x(err_class(&e).as_bytes()),
        };
        // advance : chaîne distante (préfixe éventuel, suite plus longue).
        let extra = g.below(3) as usize;
        let (more, _) = chain(&mut g, s0, n + extra, 0);
        let remote = match g.below(5) {
            0 => json!([]),
            1 => json!("x"),
            _ => more,
        };
        i.x(remote.to_string().as_bytes());
        match ks::advance(&h, &remote, now) {
            Ok(None) => o.t("none"),
            Ok(Some((k, t))) => o.t("some").x(k.as_bytes()).x(t.as_bytes()),
            Err(e) => o.t("E").x(err_class(&e).as_bytes()),
        };
        c.case("st_keyrot_state", &i, &o);
    }
    // key_rotation_journal
    let dir = base("kj");
    for _ in 0..1500 {
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("trust").join("journal.json");
        let s0 = 1 + g.below(50) as u8;
        let len = 1 + g.below(4) as usize;
        let (full, keys) = chain(&mut g, s0, len, 0);
        let url = *g.pick(&["http://127.0.0.1:9999", "https://hub.example.org", "https://Hub.Example.org/", "ftp://x"]);
        let anchor = if g.chance(1, 10) { "ed25519:x".to_string() } else { public(&keys[0]) };
        let mut i = W::new();
        i.x(url.as_bytes()).x(anchor.as_bytes()).x(full.to_string().as_bytes());
        put_utc(&mut i, now);
        let mut o = W::new();
        let binding = match kj::Binding::new(url, &anchor) {
            Ok(b) => b,
            Err(e) => {
                o.t("Eb").x(err_class(&e).as_bytes());
                c.case("st_kjournal", &i, &o);
                continue;
            }
        };
        let raw = g.chance(1, 6);
        i.b(raw);
        let b2 = if raw { kj::Binding { endpoint: url.into(), anchor: anchor.clone() } } else { binding.clone() };
        let cp = match kj::Journal::initialize(&path, b2, now) {
            Ok(cp) => {
                o.t("ok").t(cp.seq).x(cp.digest.as_bytes());
                cp
            }
            Err(e) => {
                o.t("E").x(err_class(&e).as_bytes());
                c.case("st_kjournal", &i, &o);
                continue;
            }
        };
        let alter = g.below(8);
        i.t(alter);
        let jp = path.clone();
        match alter {
            0 => std::fs::write(&jp, b"{\"schema\":1").unwrap(),
            1 => {
                use std::os::unix::fs::PermissionsExt;
                std::fs::set_permissions(&jp, std::fs::Permissions::from_mode(0o644)).unwrap();
            }
            _ => {}
        }
        let k = g.below(full.as_array().unwrap().len() as u64 + 1) as usize;
        let part = Value::Array(full.as_array().unwrap()[..k].to_vec());
        i.t(k);
        for round in 0..2 {
            let expected = cp.clone();
            match kj::Journal::open(&path, &binding, &expected, now) {
                Ok(j) => {
                    o.t("open");
                    let target = if round == 0 { &part } else { &full };
                    match j.prepare(target, now) {
                        Ok(p) => {
                            o.t("prep").t(p.checkpoint().seq).x(p.checkpoint().digest.as_bytes());
                            match j.commit(p) {
                                Ok(c2) => {
                                    o.t("commit").t(c2.seq).x(c2.digest.as_bytes());
                                }
                                Err(e) => {
                                    o.t("E").x(err_class(&e).as_bytes());
                                }
                            }
                        }
                        Err(e) => {
                            o.t("E").x(err_class(&e).as_bytes());
                        }
                    }
                }
                Err(e) => {
                    o.t("E").x(err_class(&e).as_bytes());
                }
            }
        }
        o.x(&std::fs::read(&path).unwrap_or_default());
        c.case("st_kjournal", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&dir);
}

/// Texte d'erreur comparé, une erreur serde_json (historique de clés) réduite à « E-json ».
/// Une erreur enveloppée d'un contexte garde le texte du contexte.
pub fn json_class(e: &anyhow::Error) -> String {
    if e.chain().count() == 1 && e.downcast_ref::<serde_json::Error>().is_some() {
        "E-json".into()
    } else {
        e.to_string()
    }
}

/// Sections [[hub]] pour la validation de la configuration (adresse, AC, chaîne, jeton, clé
/// de signature et historique signé, valides ou altérés).
pub fn hub_sections(g: &mut Rng) -> String {
    let mut t = String::new();
    let n = 1 + g.below(2) + g.below(2) * g.below(2);
    for _ in 0..n {
        t.push_str("[[hub]]\n");
        let url = *g.pick(&["https://hub.example.org", "https://hub.example.org", "http://127.0.0.1:18080", "http://hub.example.org", "https://Hub.Example.org//", "ftp://x", "https://u@hub.example.org", "https://münchen.de"]);
        t.push_str(&format!("url = {:?}\n", url));
        if g.chance(3, 4) {
            t.push_str("ca_file = \"secrets/ca.pem\"\n");
        }
        if g.chance(4, 5) {
            t.push_str(&format!("token_file = \"{}\"\n", g.pick(&["secrets/hub", "secrets/hub", "secrets/h2"])));
        }
        if g.chance(2, 3) {
            t.push_str(&format!("pipeline = \"{}\"\n", g.pick(&["base", "base", "a", "zz"])));
        }
        let s0 = 1 + g.below(50) as u8;
        let len = g.below(4) as usize;
        let (ch, keys) = chain(g, s0, len, 0);
        let endpoint = station_core::hub::check_url(url).map(|(_, e)| e).unwrap_or_default();
        let seq = ch.as_array().unwrap().iter().filter_map(|e| e["statement"]["seq"].as_u64()).last().unwrap_or(0);
        match g.below(6) {
            0 => {}
            1 => t.push_str("update_signing_key = \"ed25519:abc\"\n"),
            _ => t.push_str(&format!("update_signing_key = {:?}\n", public(keys.last().unwrap()))),
        }
        match g.below(5) {
            0 | 1 => {}
            2 => t.push_str("update_key_history = '{\"schema\":1}'\n"),
            _ => {
                let rec = json!({"schema": 1, "endpoint": endpoint, "anchor": public(&keys[0]), "chain": ch, "seq": seq});
                t.push_str(&format!("update_key_history = {:?}\n", rec.to_string()));
            }
        }
        if g.chance(1, 4) {
            t.push_str(&format!("update = {}\n", g.chance(1, 2)));
        }
    }
    t
}

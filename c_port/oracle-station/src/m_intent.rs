//! correction_intent.rs : journal d'intention sur un vrai dossier (création, verrou, relecture
//! d'enveloppes valides ou altérées, begin, acknowledge, applied, réouverture) ; `check_resume`,
//! `lookup_path`, `check_lookup` et `digest`. Erreurs système comparées par classe (« E-io »).

use crate::m_reecriture::base;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;
use std::os::unix::fs::PermissionsExt;

use serde_json::{json, Value};
use station_core::correction_intent as ci;

fn err_txt(e: &anyhow::Error) -> String {
    if e.downcast_ref::<std::io::Error>().is_some() {
        "E-io".into()
    } else {
        e.to_string()
    }
}

const SHA: &str = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

pub fn intent(g: &mut Rng) -> ci::Intent {
    let mp = (*g.pick(&["MP", "MP", "AUTRE", ""])).to_string();
    let rg = *g.pick(&[2i64, 3, 5, 0, -1]);
    let mut body = json!({"mountpoint": mp, "expected_reference_generation": rg, "delta_enu_m": [0.01, -0.02, 0.0]});
    if g.chance(1, 8) {
        body["mountpoint"] = json!("X");
    }
    if g.chance(1, 8) {
        body["expected_reference_generation"] = json!(rg + 1);
    }
    ci::Intent {
        key: (*g.pick(&[
            "550e8400-e29b-41d4-a716-446655440000", "550e8400-e29b-41d4-a716-446655440000", "550E8400E29B41D4A716446655440000",
            "{550e8400-e29b-41d4-a716-446655440000}", "URN:uuid:550e8400-e29b-41d4-a716-446655440000", "550e8400-e29b-41d4-a716-44665544000",
            "pas-une-clé", "550e8400_e29b-41d4-a716-446655440000",
        ]))
        .to_string(),
        pipeline: (*g.pick(&["base", "base", "a", ""])).to_string(),
        hub: (*g.pick(&["https://hub.example.org", "https://hub.example.org", "http://127.0.0.1:8080", "http://hub.example.org", "ftp://x"])).to_string(),
        instance: (*g.pick(&["inst-1", "inst-1", "inst-2", ""])).to_string(),
        mountpoint: mp,
        source_generation: *g.pick(&[1i64, 1, 4, -3]),
        reference_generation: rg,
        created_ms: *g.pick(&[1_700_000_000_000i64, 1_700_000_000_000, 0, -1]),
        config_sha256: (*g.pick(&[SHA, SHA, "abc", "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeg"])).to_string(),
        delta_enu_m: *g.pick(&[[0.01, -0.02, 0.0], [0.01, -0.02, 0.0], [3.0, 4.0, 0.0], [3.0, 4.0, 0.1], [f64::NAN, 0.0, 0.0], [1e-9, 2.5, -1.25]]),
        body,
    }
}

fn ack(g: &mut Rng, it: &ci::Intent) -> Value {
    let mut v = json!({"accepted": true, "applied": false, "kind": "reference_change", "mountpoint": it.mountpoint, "declaration_id": 5, "reference_generation": it.reference_generation});
    if g.chance(1, 5) {
        v["accepted"] = json!(false);
    }
    if g.chance(1, 6) {
        v["mountpoint"] = json!("AUTRE");
    }
    v
}

fn put_intent(i: &mut W, it: &ci::Intent) {
    i.x(it.key.as_bytes()).x(it.pipeline.as_bytes()).x(it.hub.as_bytes()).x(it.instance.as_bytes()).x(it.mountpoint.as_bytes());
    i.t(it.source_generation).t(it.reference_generation).t(it.created_ms).x(it.config_sha256.as_bytes());
    i.f(it.delta_enu_m[0]).f(it.delta_enu_m[1]).f(it.delta_enu_m[2]).x(it.body.to_string().as_bytes());
}

fn state(o: &mut W, dir: &std::path::Path) {
    let d = dir.join("correction-intents");
    match std::fs::symlink_metadata(&d) {
        Ok(m) => {
            o.t("dir").t(m.permissions().mode() & 0o7777);
            let mut v: Vec<String> = std::fs::read_dir(&d).map(|r| r.flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect()).unwrap_or_default();
            v.sort();
            o.t(v.len());
            for n in &v {
                let m = std::fs::symlink_metadata(d.join(n)).map(|m| m.permissions().mode() & 0o7777).unwrap_or(0);
                o.x(n.as_bytes()).t(m).x(&std::fs::read(d.join(n)).unwrap_or_default());
            }
        }
        Err(_) => {
            o.t("nodir");
        }
    }
}

pub fn intents<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x1D7E);
    let dir = base("intent");
    let name = ci::digest(b"base");
    for _ in 0..3000 {
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let mut i = W::new();
        let mut o = W::new();
        // Préparation du dossier.
        let prep = g.below(12);
        i.t(prep);
        let d = dir.join("correction-intents");
        if prep >= 1 {
            std::fs::create_dir(&d).unwrap();
            std::fs::set_permissions(&d, std::fs::Permissions::from_mode(if prep == 1 { 0o755 } else { 0o700 })).unwrap();
        }
        if prep >= 3 {
            let it = intent(&mut g);
            put_intent(&mut i, &it);
            let rec = ci::Record { intent: it, phase: g.pick(&[ci::Phase::Pending, ci::Phase::Acknowledged, ci::Phase::Applied]).clone(), acknowledgement: if g.chance(1, 2) { Some(json!({"x": 1})) } else { None } };
            let rj = serde_json::to_vec(&rec).unwrap();
            let rv: Value = serde_json::from_slice(&rj).unwrap();
            let sha = ci::digest(&rj);
            let text = match prep {
                3 => format!("{{\"version\":1,\"record\":{},\"sha256\":\"{}\"}}", String::from_utf8_lossy(&rj), sha),
                4 => format!("{{\"version\":1,\"record\":{},\"sha256\":\"{}\"}}", String::from_utf8_lossy(&rj), "0".repeat(64)),
                5 => format!("{{\"version\":2,\"record\":{},\"sha256\":\"{}\"}}", String::from_utf8_lossy(&rj), sha),
                6 => format!("[1,{},\"{}\"]", rv, sha),
                7 => format!("{{\"version\":1,\"record\":{},\"sha256\":\"{}\",\"x\":1}}", String::from_utf8_lossy(&rj), sha),
                8 => format!("{{\"version\":1, \"record\":{} , \"sha256\":\"{}\"}}", serde_json::to_string_pretty(&rv).unwrap(), sha),
                9 => "{\"version\":1".to_string(),
                10 => format!("{{\"version\":1,\"record\":{},\"sha256\":\"{}\",\"pad\":\"{}\"}}", String::from_utf8_lossy(&rj), sha, "x".repeat(17000)),
                _ => format!("{{\"version\":1,\"version\":1,\"record\":{},\"sha256\":\"{}\"}}", String::from_utf8_lossy(&rj), sha),
            };
            i.x(text.as_bytes());
            let p = d.join(format!("{name}.json"));
            std::fs::write(&p, &text).unwrap();
            let mode = if g.chance(1, 10) { 0o644 } else { 0o600 };
            i.t(mode);
            std::fs::set_permissions(&p, std::fs::Permissions::from_mode(mode)).unwrap();
            let lk = if g.chance(1, 2) { "1" } else { "" };
            i.x(lk.as_bytes());
            std::fs::write(d.join(format!("{name}.lock")), lk).unwrap();
            std::fs::set_permissions(d.join(format!("{name}.lock")), std::fs::Permissions::from_mode(0o600)).unwrap();
        } else if prep == 2 && g.chance(1, 2) {
            i.b(true);
            std::fs::write(d.join(format!("{name}.lock")), "1").unwrap();
            std::fs::set_permissions(d.join(format!("{name}.lock")), std::fs::Permissions::from_mode(0o600)).unwrap();
        } else if prep == 2 {
            i.b(false);
        }
        // Opérations.
        let nop = g.range_i(1, 6);
        i.t(nop);
        let mut j: Option<ci::Journal> = None;
        for _ in 0..nop {
            let op = g.below(6);
            i.t(op);
            match op {
                0 | 5 => {
                    j = None;
                    let pipe = if op == 5 { "a" } else { "base" };
                    i.x(pipe.as_bytes());
                    match ci::Journal::open(&dir, pipe) {
                        Ok(x) => {
                            o.t("ok").b(x.record.is_some());
                            j = Some(x);
                        }
                        Err(e) => {
                            o.t("E").x(err_txt(&e).as_bytes());
                        }
                    }
                }
                1 => {
                    let it = intent(&mut g);
                    put_intent(&mut i, &it);
                    match j.as_mut() {
                        None => {
                            o.t("nj");
                        }
                        Some(x) => match x.begin(it) {
                            Ok(()) => {
                                o.t("ok");
                            }
                            Err(e) => {
                                o.t("E").x(err_txt(&e).as_bytes());
                            }
                        },
                    }
                }
                2 => {
                    let it = j.as_ref().and_then(|x| x.record.as_ref()).map(|r| r.intent.clone()).unwrap_or_else(|| intent(&mut g));
                    let a = ack(&mut g, &it);
                    i.x(a.to_string().as_bytes());
                    match j.as_mut() {
                        None => {
                            o.t("nj");
                        }
                        Some(x) => match x.acknowledge(a) {
                            Ok(()) => {
                                o.t("ok");
                            }
                            Err(e) => {
                                o.t("E").x(err_txt(&e).as_bytes());
                            }
                        },
                    }
                }
                3 => match j.as_mut() {
                    None => {
                        o.t("nj");
                    }
                    Some(x) => match x.applied() {
                        Ok(()) => {
                            o.t("ok");
                        }
                        Err(e) => {
                            o.t("E").x(err_txt(&e).as_bytes());
                        }
                    },
                },
                _ => {
                    // Deuxième ouverture pendant que la première tient le verrou.
                    match ci::Journal::open(&dir, "base") {
                        Ok(x) => {
                            o.t("ok2").b(x.record.is_some());
                        }
                        Err(e) => {
                            o.t("E2").x(err_txt(&e).as_bytes());
                        }
                    }
                }
            }
        }
        drop(j);
        state(&mut o, &dir);
        c.case("st_intent_journal", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&dir);
    // Fonctions pures.
    for _ in 0..6000 {
        let a = intent(&mut g);
        let mut b = if g.chance(1, 2) { a.clone() } else { intent(&mut g) };
        if g.chance(1, 4) {
            b.delta_enu_m[g.below(3) as usize] += 1e-12;
        }
        let now = a.created_ms + *g.pick(&[0i64, 1000, -1, 86_100_000, 86_099_999, i64::MAX]);
        let lookup = *g.pick(&["l-1", "l-2"]);
        let mut i = W::new();
        put_intent(&mut i, &a);
        put_intent(&mut i, &b);
        i.t(now).x(lookup.as_bytes());
        let mut o = W::new();
        match a.check_resume(&b, now) {
            Ok(()) => o.t("ok"),
            Err(e) => o.t("E").x(e.to_string().as_bytes()),
        };
        o.x(a.lookup_path(lookup).as_bytes());
        let obs = 1_700_000_000_000i64 + g.range_i(-1000, 40_000);
        let mut reply = json!({
            "time_scale": "UTC", "stale_after_s": 300,
            "observed_at_utc": horodate::Horodate::from_timestamp_millis(obs).unwrap().to_rfc3339_millis(),
            "key": a.key, "kind": "reference_change", "state": "committed", "lookup_id": lookup,
            "hub_instance_id": a.instance, "source_generation": a.source_generation, "reference_generation": a.reference_generation,
            "body_sha256": ci::digest(&serde_json::to_vec(&a.body).unwrap()), "status_code": 202,
            "result": ack(&mut g, &a),
        });
        if g.chance(1, 4) {
            let k = *g.pick(&["key", "kind", "state", "lookup_id", "hub_instance_id", "source_generation", "status_code", "body_sha256", "time_scale"]);
            reply[k] = g.pick(&[json!("x"), json!(203), json!(null), json!(1)]).clone();
        }
        let rnow = 1_700_000_000_000i64 + g.range_i(0, 40_000);
        i.x(reply.to_string().as_bytes()).t(rnow);
        match a.check_lookup(&reply, lookup, rnow) {
            Ok(v) => o.t("ok").x(v.to_string().as_bytes()),
            Err(e) => o.t("E").x(e.to_string().as_bytes()),
        };
        c.case("st_intent_pure", &i, &o);
    }
    for k in 0..500 {
        let b = g.bytes(k % 70);
        let mut i = W::new();
        i.x(&b);
        let mut o = W::new();
        o.x(ci::digest(&b).as_bytes());
        c.case("st_digest", &i, &o);
    }
}

//! Parité de `update.rs` : `identity`, `canonical`, `public_key_valid`, `verify`,
//! `check_announce` (dont la comparaison SemVer), `check_binary`, appelés tels quels ; `apply`
//! et `start_state` sur un vrai dossier (scène décrite dans l'entrée, refaite par le programme
//! d'essai C ; voir `disque.rs`).

use std::io::Write;

use base64::Engine;
use ring::signature::{Ed25519KeyPair, KeyPair};
use serde_json::{json, Value};
use station_core::update::{
    apply, canonical, check_announce, check_binary, identity, public_key_valid, start_state, verify,
};

use crate::disque;
use crate::tok::{Corpus, Rng, W};

const B64: base64::engine::GeneralPurpose = base64::engine::general_purpose::STANDARD;

pub fn cle(g: &mut Rng) -> (Ed25519KeyPair, Vec<u8>, String) {
    let seed = g.bytes(32);
    let k = Ed25519KeyPair::from_seed_unchecked(&seed).unwrap();
    let pk = format!("ed25519:{}", B64.encode(k.public_key().as_ref()));
    (k, seed, pk)
}

pub fn signe(k: &Ed25519KeyPair, m: &Value) -> String {
    format!("ed25519:{}", B64.encode(k.sign(canonical(m).as_bytes()).as_ref()))
}

fn sha(b: &[u8]) -> String {
    ring::digest::digest(&ring::digest::SHA256, b).as_ref().iter().map(|x| format!("{x:02x}")).collect()
}

const VERSIONS: &[&str] = &[
    "0.1.0", "0.1.1", "0.2.0", "1.0.0", "9.9.9", "0.1.0-rc.1", "0.1.0+b", "0.1.0-alpha", "0.1.1-0", "0.1.1-a.b.c",
    "0.1.1-1.2", "0.1.1-01", "00.1.0", "0.01.0", "0.1", "0.1.0.0", "", " 0.2.0", "0.2.0 ", "v0.2.0", "0.2.0-", "0.2.0+",
    "0.2.0-a..b", "0.2.0+a..b", "0.2.0+001", "0.2.0-001", "0.2.0-x-y-z", "0.2.0-é", "18446744073709551615.0.0",
    "18446744073709551616.0.0", "0.2.0-rc.10", "0.2.0-rc.2", "0.2.0-rc.a", "0.2.0-RC.1", "1.2.3-0a", "1.2.3-a.1.b",
    "0.1.0-rc.1+b", "2.0.0-0.0", "2.0.0-0", "2.0.0-a-", "0.0.0", "0.1.0-alpha.beta", "1.0.0-alpha.1",
];

pub fn json_aleatoire(g: &mut Rng, prof: u32) -> Value {
    match g.below(if prof > 3 { 6 } else { 9 }) {
        0 => Value::Null,
        1 => json!(g.chance(1, 2)),
        2 => json!(g.next() >> g.below(64)),
        3 => json!(-((g.next() >> (1 + g.below(63))) as i64) - 1),
        4 => json!(g.f64_any()),
        5 => json!(*g.pick(&["", "a", "é\"\\\n\u{1}", "Σ", "\u{7f}", "x y", "\u{2028}"])),
        6 => Value::Array((0..g.below(4)).map(|_| json_aleatoire(g, prof + 1)).collect()),
        _ => {
            let mut m = serde_json::Map::new();
            for _ in 0..g.below(5) {
                let k = g.pick(&["b", "a", "B", "aa", "", "é", "Z", "size", "_", "10", "9"]).to_string();
                m.insert(k, json_aleatoire(g, prof + 1));
            }
            Value::Object(m)
        }
    }
}

fn annonce(k: &Ed25519KeyPair, bytes: &[u8], version: &str, arch: &str) -> Value {
    let m = json!({ "edition": "station", "arch": arch, "version": version, "size": bytes.len(),
        "sha256": sha(bytes), "published_at_utc": "2026-11-04T12:00:00Z", "hub_instance_id": "h" });
    let sig = signe(k, &m);
    json!({ "update_id": 1, "release": { "version": version, "edition": "station", "arch": arch, "size": bytes.len(),
        "sha256": sha(bytes), "url": "/api/v1/station/update/1/binary", "manifest": m, "signature": sig },
        "not_before_utc": "2026-11-04T12:00:00Z", "not_after_utc": "2026-11-04T14:00:00Z", "confirm_within_s": 300 })
}

fn res(o: &mut W, r: Result<(), String>) {
    match r {
        Ok(()) => o.b(true),
        Err(e) => o.b(false).x(e.as_bytes()),
    };
}

fn valeur(g: &mut Rng) -> Value {
    g.pick(&[
        json!(null), json!(-1), json!(0), json!(1), json!(7), json!(999_999_999u64), json!(1_000_000_000u64), json!(1.5),
        json!("1"), json!(true), json!([]), json!({}), json!(u64::MAX), json!(i64::MIN), json!(134_217_728u64),
        json!(134_217_729u64), json!("x"), json!("0123456789012345678901234567890123456789012345678901234567890123"),
    ])
    .clone()
}

pub fn pures<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x0b5e_7a11);
    // identity
    for master in [false, true] {
        let (e, a) = identity(if master { station_core::Edition::Master } else { station_core::Edition::Station });
        let mut i = W::new();
        i.b(master);
        let mut o = W::new();
        o.x(e.as_bytes()).x(a.as_bytes());
        c.case("smj_upd_identity", &i, &o);
    }
    // canonical
    for _ in 0..3000 {
        let t = serde_json::to_string(&json_aleatoire(&mut g, 0)).unwrap();
        let v: Value = serde_json::from_str(&t).unwrap();
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        o.x(canonical(&v).as_bytes());
        c.case("smj_upd_canonical", &i, &o);
    }
    // public_key_valid
    let (_, _, pk0) = cle(&mut g);
    for _ in 0..3000 {
        let s = match g.below(8) {
            0 => pk0.clone(),
            1 => pk0[..g.below(pk0.len() as u64) as usize].to_string(),
            2 => format!("ed25519:{}", B64.encode(nb(&mut g, 40))),
            3 => format!("ed25519:{}", String::from_utf8_lossy(&nb(&mut g, 48))),
            4 => pk0.replace("ed25519:", "ED25519:"),
            5 => {
                let mut b = pk0.clone().into_bytes();
                let k = 8 + g.below(44) as usize;
                b[k] = *g.pick(&[b'A', b'=', b'/', b'+', b'_', b'-', b' ', b'z']);
                String::from_utf8(b).unwrap()
            }
            6 => format!("{pk0}="),
            _ => format!("ed25519:{}", B64.encode(g.bytes(32)).replace('=', "")),
        };
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        o.b(public_key_valid(&s));
        c.case("smj_upd_keyvalid", &i, &o);
    }
    // verify
    for _ in 0..3000 {
        let (k, _, pk) = cle(&mut g);
        let m: Value = serde_json::from_str(&serde_json::to_string(&json_aleatoire(&mut g, 1)).unwrap()).unwrap();
        let mut sig = signe(&k, &m);
        let mut pub_ = pk.clone();
        let mut m2 = m.clone();
        match g.below(8) {
            0 => {
                let (_, _, autre) = cle(&mut g);
                pub_ = autre;
            }
            1 => {
                let mut b = B64.decode(&sig[8..]).unwrap();
                let k = g.below(64) as usize;
                b[k] ^= 1 << g.below(8);
                sig = format!("ed25519:{}", B64.encode(b));
            }
            2 => m2 = json_aleatoire(&mut g, 1),
            3 => sig = sig.replace("ed25519:", ""),
            4 => sig = format!("ed25519:{}", B64.encode(nb(&mut g, 70))),
            5 => pub_ = format!("ed25519:{}", B64.encode(nb(&mut g, 40))),
            _ => {}
        }
        let t = serde_json::to_string(&m2).unwrap();
        let m2: Value = serde_json::from_str(&t).unwrap();
        let mut i = W::new();
        i.x(pub_.as_bytes()).x(t.as_bytes()).x(sig.as_bytes());
        let mut o = W::new();
        o.b(verify(&pub_, &m2, &sig));
        c.case("smj_upd_verify", &i, &o);
    }
    // check_announce : SemVer, puis altérations
    let (k, _, pk) = cle(&mut g);
    for _ in 0..4000 {
        let cand = *g.pick(VERSIONS);
        let inst = *g.pick(VERSIONS);
        let arch = *g.pick(&["x86_64-gnu", "aarch64-musl", "armv7-gnu"]);
        let bytes = nb1(&mut g, 40);
        let mut a = annonce(&k, &bytes, cand, arch);
        let mut cle_ = pk.clone();
        let (mut ed, mut ar) = ("station", arch);
        match g.below(14) {
            0..=4 => {}
            5 => a[*g.pick(&["update_id", "confirm_within_s"])] = valeur(&mut g),
            6 => {
                let f = *g.pick(&["version", "edition", "arch", "size", "sha256"]);
                a["release"][f] = valeur(&mut g);
            }
            7 => {
                let f = *g.pick(&["version", "edition", "arch", "size", "sha256", "hub_instance_id"]);
                let v = valeur(&mut g);
                a["release"]["manifest"][f] = v.clone();
                if g.chance(1, 2) && f != "hub_instance_id" {
                    a["release"][f] = v;
                }
                if g.chance(1, 2) {
                    let m = a["release"]["manifest"].clone();
                    a["release"]["signature"] = json!(signe(&k, &m));
                }
            }
            8 => {
                let (_, _, autre) = cle(&mut g);
                cle_ = if g.chance(1, 3) { String::new() } else { autre };
            }
            9 => ed = "master",
            10 => ar = "x86_64-musl",
            11 => {
                a["release"]["manifest"] = valeur(&mut g);
            }
            12 => {
                a.as_object_mut().unwrap().remove("confirm_within_s");
            }
            _ => a["release"]["signature"] = valeur(&mut g),
        }
        let body = if g.chance(1, 40) { valeur(&mut g) } else { a };
        let body: Value = serde_json::from_str(&serde_json::to_string(&body).unwrap()).unwrap();
        let mut i = W::new();
        i.x(serde_json::to_string(&body).unwrap().as_bytes()).x(cle_.as_bytes()).x(ed.as_bytes()).x(ar.as_bytes()).x(inst.as_bytes());
        let mut o = W::new();
        res(&mut o, check_announce(&body, &cle_, ed, ar, inst));
        c.case("smj_upd_announce", &i, &o);
    }
    // check_binary
    for _ in 0..3000 {
        let mut b = nb(&mut g, 30);
        if g.chance(2, 3) {
            let mut e = b"\x7fELF".to_vec();
            e.extend(b);
            b = e;
        }
        let mut m = json!({ "size": b.len(), "sha256": sha(&b) });
        match g.below(6) {
            0 => m["size"] = valeur(&mut g),
            1 => m["sha256"] = valeur(&mut g),
            2 => m = valeur(&mut g),
            3 => {
                let n = b.len();
                if n > 0 {
                    let k = g.below(n as u64) as usize;
                    b[k] ^= 1;
                }
            }
            _ => {}
        }
        let mut i = W::new();
        i.x(&b).x(serde_json::to_string(&m).unwrap().as_bytes());
        let mut o = W::new();
        res(&mut o, check_binary(&b, &m));
        c.case("smj_upd_binary", &i, &o);
    }
}

const NOMS: &[&str] = &[
    "2.0.0", "3.0.0", "1.0.0-rc.1", "2.0.0+b", "a", "", ".", "..", "../x", "a/b", "a\\b", "current", "previous", "system",
    "history", "a\n", "-a", "+a", "a b", "é", "Z9.-+", "pending.json",
];

fn pending(g: &mut Rng) -> Value {
    match g.below(6) {
        0 => json!({}),
        1 => json!({"update_id": 3, "version": "2.0.0", "sha256": "ab", "attempts": 0, "confirm_within_s": 300}),
        2 => json!([]),
        3 => json!({"x": "a".repeat(70_000)}),
        4 => json!({"origin": "manual", "applied_at_utc": "2026-11-04T12:00:00Z", "z": [1, 2.5, null, {"é": true}]}),
        _ => json!({"note": "\u{1}\"\\"}),
    }
}

/// Scène tirée au sort : dossier de base, `bin`, versions, liens, marqueurs.
fn script(g: &mut Rng) -> String {
    let mut s = Vec::new();
    s.push("d outside 755".to_string());
    s.push("f outside/rtkc-station 644 7072657365727665".to_string());
    match g.below(12) {
        0 => s.push("l base outside".into()),
        1 => return s.join("\n"),
        2 => {
            s.push("d base 755".into());
            s.push("l base/bin ../outside".into());
            return s.join("\n");
        }
        3 => {
            s.push("d base 755".into());
            s.push("f base/bin 644 00".into());
            return s.join("\n");
        }
        _ => {
            s.push("d base 755".into());
            if g.chance(1, 5) {
                return s.join("\n");
            }
            s.push("d base/bin 755".into());
        }
    }
    let n = g.below(6);
    for _ in 0..n {
        match g.below(16) {
            0 => s.push("f base/bin/pending.json 600 7b7d".into()),
            1 => s.push("d base/bin/pending.json 755".into()),
            2 => s.push("l base/bin/pending.json ../../outside/rtkc-station".into()),
            3 => s.push(format!("l base/bin/current {}", g.pick(&["2.0.0", "system", "../outside", "absent", "a b", "1.0.0"]))),
            4 => {
                let v = *g.pick(&["2.0.0", "1.0.0", "system"]);
                s.push(format!("d base/bin/{v} 755"));
                match g.below(4) {
                    0 => s.push(format!("f base/bin/{v}/rtkc-station 755 7f454c46")),
                    1 => s.push(format!("l base/bin/{v}/rtkc-station ../../../outside/rtkc-station")),
                    2 => s.push(format!("d base/bin/{v}/rtkc-station 755")),
                    _ => {}
                }
            }
            5 => s.push("l base/bin/2.0.0 ../../outside".into()),
            6 => s.push("l base/bin/system ../../outside".into()),
            7 => s.push("f base/bin/system 644 00".into()),
            8 => s.push(format!("l base/bin/previous {}", g.pick(&["1.0.0", "x"]))),
            9 => s.push("f base/bin/.update.lock 644 ".into()),
            10 => s.push("f base/bin/.update.lock 600 ".into()),
            11 => s.push("l base/bin/.update.lock ../../outside/rtkc-station".into()),
            12 => s.push("d base/bin/1.0.0 755\nf base/bin/1.0.0/rtkc-station 755 7f454c4631".into()),
            13 => s.push("d base/bin/3.0.0 755".into()),
            14 => s.push("f base/bin/rollback.json 600 7b22726561736f6e223a2278227d".into()),
            _ => s.push("d base/bin/history 755".into()),
        }
    }
    // Opérations en double (même chemin) : on garde la première.
    let mut vus = std::collections::HashSet::new();
    let mut out = Vec::new();
    for l in s.join("\n").lines() {
        let p = l.split(' ').nth(1).unwrap().to_string();
        let parent_ok = p.rsplit_once('/').is_none_or(|(d, _)| out.iter().any(|x: &String| x.starts_with("d ") && x.split(' ').nth(1) == Some(d)));
        if vus.insert(p) && parent_ok {
            out.push(l.to_string());
        }
    }
    out.join("\n")
}

pub fn disque<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xa9b1_7e55);
    for n in 0..1500 {
        let root = disque::racine(n);
        let sc = script(&mut g);
        disque::scene(&root, &sc);
        let version = *g.pick(NOMS);
        let version = if g.chance(1, 40) { { let n = 128 + g.below(2) as usize; "a".repeat(n) } } else { version.to_string() };
        let bytes = nb(&mut g, 20);
        let p = pending(&mut g);
        let mut i = W::new();
        i.x(sc.as_bytes()).x(version.as_bytes()).x(&bytes).x(serde_json::to_string(&p).unwrap().as_bytes());
        let mut o = W::new();
        match apply(&root.join("base"), &version, &bytes, &p) {
            Ok(()) => o.b(true),
            Err(e) => o.b(false).x(format!("{e:#}").as_bytes()),
        };
        o.x(disque::releve(&root).as_bytes());
        c.case("smj_upd_apply", &i, &o);
        let _ = std::fs::remove_dir_all(&root);
    }
    // start_state : marqueurs (dont le SHA-256 de l'exécutable en cours, noté `@sha`).
    let ours: String = sha(&disque::exe());
    for n in 0..600 {
        let root = disque::racine(n);
        let mut sc = vec!["d base 755".to_string(), "d base/bin 755".to_string()];
        for nom in ["pending", "rollback"] {
            let t = match g.below(9) {
                0 => continue,
                1 => format!("f base/bin/{nom}.json 600 {}", hex(b"{\"sha256\":\"@sha\",\"update_id\":4}")),
                2 => format!("f base/bin/{nom}.json 600 {}", hex(b"{\"sha256\":\"00\"}")),
                3 => format!("f base/bin/{nom}.json 600 {}", hex(b"[]")),
                4 => format!("l base/bin/{nom}.json ../../outside/x.json"),
                5 => format!("p base/bin/{nom}.json"),
                6 => format!("d base/bin/{nom}.json 755"),
                7 => format!("f base/bin/{nom}.json 600 {}", hex(&{
                    let mut b = b"{\"sha256\":\"@sha\"}".to_vec();
                    let n = 65536 + g.below(2) as usize;
                    b.resize(n, b' ');
                    b
                })),
                _ => format!("f base/bin/{nom}.json 600 {}", hex(b"{\"reason\":\"x\",\"update_id\":-2, \"sha256\": \"@sha\" }")),
            };
            sc.push(t);
        }
        sc.push("d outside 755".into());
        sc.push(format!("f outside/x.json 644 {}", hex(b"{\"sha256\":\"@sha\"}")));
        let sc = sc.join("\n");
        let reel = sc.replace(&hex(b"@sha"), &hex(ours.as_bytes()));
        disque::scene(&root, &reel);
        let s = start_state(&root.join("base"));
        let mut i = W::new();
        i.x(sc.as_bytes());
        let mut o = W::new();
        let j = |v: &Option<Value>| v.as_ref().map(|v| serde_json::to_string(v).unwrap().replace(&ours, "@sha")).unwrap_or_default();
        o.b(s.pending.is_some()).x(j(&s.pending).as_bytes()).b(s.rollback.is_some()).x(j(&s.rollback).as_bytes());
        c.case("smj_upd_start", &i, &o);
        let _ = std::fs::remove_dir_all(&root);
    }
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn nb(g: &mut Rng, max: u64) -> Vec<u8> {
    let n = g.below(max) as usize;
    g.bytes(n)
}

fn nb1(g: &mut Rng, max: u64) -> Vec<u8> {
    let n = 1 + g.below(max) as usize;
    g.bytes(n)
}

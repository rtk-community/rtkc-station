//! Extracteur `Json<T>` d'axum (serde_json, serde_path_to_error) sur les corps des routes du
//! point 6 : `ActionOnly` (`/api/system/restart`, `/api/system/power`) et `StorageAction`
//! (`/api/system/storage` : structure imbriquée `storage_control::Command`, `deny_unknown_fields`
//! aux deux niveaux, `IgnoredAny`, `Option<bool>`). Structures recopiées d'api.rs (privées),
//! `Command` est celle de storage_control.rs. Corps valides et altérés.

use crate::tok::{Corpus, Rng, W};
use std::io::Write;

/// Copie de `api::ActionOnly`.
#[derive(serde::Deserialize)]
struct ActionOnly {
    #[serde(default)]
    action: String,
}

/// Copie de `api::StorageAction`.
#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct StorageAction {
    #[serde(default, rename = "code")]
    _code: serde::de::IgnoredAny,
    request: station_core::storage_control::Command,
}

const CLES: [&str; 12] = ["command", "dataset", "target", "plan_token", "confirmed", "request", "code", "action", "x", "", "?", "command\u{e9}"];

fn chaine(g: &mut Rng) -> String {
    let pool = ["status", "preview", "apply", "archives", "ssd-1", "a", "", "é", "\\u0041", "\\\"", "\\ud83d", "a\\nb"];
    (*g.pick(&pool)).to_string()
}

fn valeur(g: &mut Rng, prof: u32) -> String {
    match g.below(if prof > 2 { 7 } else { 10 }) {
        0 => "null".into(),
        1 => (*g.pick(&["true", "false", "tru", "nul", "fals"])).into(),
        2 | 3 => format!("\"{}\"", chaine(g)),
        4 => (*g.pick(&["0", "-1", "1.5", "1e3", "18446744073709551616", "-", "01", "1e"])).into(),
        5 => format!("\"{}\"", "a".repeat(64)),
        6 => format!("{}", g.below(100)),
        7 => format!("[{}]", (0..g.below(6)).map(|_| valeur(g, prof + 1)).collect::<Vec<_>>().join(",")),
        _ => objet(g, prof + 1),
    }
}

fn objet(g: &mut Rng, prof: u32) -> String {
    let n = g.below(5);
    let mut parts = Vec::new();
    for _ in 0..n {
        let k = *g.pick(&CLES);
        let sp = *g.pick(&["", " ", "\n", "\t"]);
        parts.push(format!("{sp}\"{k}\"{sp}:{sp}{}", valeur(g, prof)));
    }
    format!("{{{}}}", parts.join(","))
}

fn corps(g: &mut Rng) -> Vec<u8> {
    let cmd = match g.below(4) {
        0 => "{\"command\":\"status\"}".to_string(),
        1 => "{\"command\":\"preview\",\"dataset\":\"archives\",\"target\":\"ssd-1\"}".to_string(),
        2 => format!("{{\"command\":\"apply\",\"plan_token\":\"{}\",\"confirmed\":true}}", "a".repeat(64)),
        _ => objet(g, 1),
    };
    let mut s = match g.below(10) {
        0 => valeur(g, 0),
        1 => format!("[{}]", (0..g.below(3)).map(|_| valeur(g, 1)).collect::<Vec<_>>().join(",")),
        2 => format!("{{\"request\":[{}]}}", (0..g.below(6)).map(|_| valeur(g, 2)).collect::<Vec<_>>().join(",")),
        3 => objet(g, 0),
        _ => {
            let mut parts = vec![format!("\"request\":{cmd}")];
            if g.chance(1, 3) {
                parts.insert(0, format!("\"code\":{}", valeur(g, 1)));
            }
            if g.chance(1, 6) {
                parts.push(format!("\"{}\":{}", g.pick(&CLES), valeur(g, 1)));
            }
            format!("{{{}}}", parts.join(","))
        }
    };
    if g.chance(1, 5) {
        s = format!("{}{s}{}", g.pick(&["", " ", "\n"]), g.pick(&["", " ", "x", ",", "]"]));
    }
    let mut b = s.into_bytes();
    match g.below(7) {
        0 if !b.is_empty() => {
            let k = g.below(b.len() as u64) as usize;
            b.truncate(k);
        }
        1 if !b.is_empty() => {
            let i = g.below(b.len() as u64) as usize;
            b[i] = *g.pick(&[b'"', b',', b'}', b']', b'\\', 0xff, b'0', b':', b'\n', 0x01, b'{', b'[']);
        }
        2 => {
            let i = g.below(b.len() as u64 + 1) as usize;
            let ins: &[u8] = g.pick(&[&b","[..], b"\xc3", b"\":1", b"}", b" ", b"{"]);
            b.splice(i..i, ins.iter().copied());
        }
        _ => {}
    }
    b
}

fn rejet<O: Write>(c: &mut Corpus<O>, nom: &str, b: &[u8], r: Result<W, axum::extract::rejection::JsonRejection>) {
    let mut i = W::new();
    i.x(b);
    let mut o = W::new();
    match r {
        Ok(w) => {
            o.t(0).raw(w.as_str());
        }
        Err(e) => {
            o.t(e.status().as_u16()).x(e.body_text().as_bytes());
        }
    }
    c.case(nom, &i, &o);
}

fn opt(w: &mut W, v: &Option<String>) {
    match v {
        Some(s) => w.x(s.as_bytes()),
        None => w.none(),
    };
}

pub fn serde<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5e_7d1a);
    for k in 0..12_000 {
        let b = corps(&mut g);
        if k % 4 == 0 {
            let r = axum::Json::<ActionOnly>::from_bytes(&b).map(|v| {
                let mut w = W::new();
                w.x(v.0.action.as_bytes());
                w
            });
            rejet(c, "sd_serde_action", &b, r);
        } else {
            let r = axum::Json::<StorageAction>::from_bytes(&b).map(|v| {
                let q = &v.0.request;
                let mut w = W::new();
                w.x(q.command.as_bytes());
                opt(&mut w, &q.dataset);
                opt(&mut w, &q.target);
                opt(&mut w, &q.plan_token);
                w.ob(q.confirmed);
                w
            });
            rejet(c, "sd_serde_storage", &b, r);
        }
    }
}

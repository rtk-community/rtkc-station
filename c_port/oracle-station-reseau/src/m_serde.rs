//! Extracteur `Json<T>` d'axum (serde_json, serde_path_to_error) sur les structures des routes
//! de l'API (recopiées d'api.rs : mêmes champs, mêmes attributs serde) : statut et corps du
//! refus, ou valeurs lues. Corps JSON valides et altérés.

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use axum::response::IntoResponse;
use std::io::Write;

/// Copie de `api::LoginRequest`.
#[derive(serde::Deserialize)]
struct LoginRequest {
    #[serde(default)]
    password: String,
}

/// Copie de `api::ReportText`.
#[derive(serde::Deserialize)]
struct ReportText {
    text: String,
}

/// Copie de `api::RecordsDelete`.
#[derive(serde::Deserialize)]
struct RecordsDelete {
    pipeline: String,
    index: usize,
    path: String,
}

/// Copie de `api::SsrState` (deny_unknown_fields).
#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
#[allow(dead_code)]
struct SsrState {
    in_service: bool,
    #[serde(default)]
    level: Option<String>,
    #[serde(default)]
    title: Option<String>,
    #[serde(default)]
    reason: Option<String>,
    #[serde(default)]
    cause: Option<String>,
    #[serde(default)]
    todo: Option<String>,
}

/// Copie de `api::SessionLogout` (lue par `serde_json::from_slice`, sans axum).
#[derive(serde::Deserialize, Default)]
struct SessionLogout {
    #[serde(default)]
    id: Option<String>,
    #[serde(default)]
    all: bool,
}

const CLES: [&str; 13] = ["password", "text", "pipeline", "index", "path", "id", "all", "x", "", "pass\u{e9}", "in_service", "level", "todo"];

fn valeur(g: &mut Rng, prof: u32) -> String {
    match g.below(if prof > 2 { 8 } else { 10 }) {
        0 => "null".into(),
        1 => (*g.pick(&["true", "false", "tru", "nul", "fals", "truex"])).into(),
        2 => serde_json::to_string(&gen::chaine(g, 8)).unwrap(),
        3 => (*g.pick(&["0", "-0", "1", "-1", "18446744073709551615", "18446744073709551616", "-9223372036854775808",
            "-9223372036854775809", "1.5", "1e3", "1E-2", "-0.0", "1e400", "-1e400", "1e-400", "01", "1.", "-", "1e",
            "1e+", ".5", "2.5e", "123456789012345678901234567890", "1e2147483648", "0e99999999999", "-1e-99999999999"]))
        .into(),
        4 => (*g.pick(&["\"\\u00e9\"", "\"\\ud83d\\ude00\"", "\"\\ud83d\"", "\"\\ude00\"", "\"\\x\"", "\"a\nb\"",
            "\"\\u12\"", "\"\u{e9}\"", "\"\\/\\b\\f\\n\\r\\t\"", "\"\\ud83dx\"", "\"\\ud83d\\u0041\""]))
        .into(),
        5 => format!("{}", g.next() as i64),
        6 => format!("{}", g.below(100)),
        7 => format!("{:?}", g.f64_in(1e6)),
        8 => format!("[{}]", (0..g.below(3)).map(|_| valeur(g, prof + 1)).collect::<Vec<_>>().join(",")),
        _ => format!(
            "{{{}}}",
            (0..g.below(3)).map(|_| format!("\"{}\":{}", g.pick(&CLES), valeur(g, prof + 1))).collect::<Vec<_>>().join(",")
        ),
    }
}

fn corps(g: &mut Rng) -> Vec<u8> {
    let mut s = match g.below(10) {
        0 => valeur(g, 0),
        1 => format!("[{}]", (0..g.below(4)).map(|_| valeur(g, 1)).collect::<Vec<_>>().join(",")),
        _ => {
            let n = g.below(5);
            let mut parts = Vec::new();
            for _ in 0..n {
                let k = if g.chance(1, 8) { serde_json::to_string(&gen::chaine(g, 4)).unwrap() } else { format!("\"{}\"", g.pick(&CLES)) };
                let sp = *g.pick(&["", " ", "\n", "\t", "\r\n "]);
                parts.push(format!("{sp}{k}{sp}:{sp}{}", valeur(g, 1)));
            }
            format!("{{{}}}", parts.join(","))
        }
    };
    if g.chance(1, 4) {
        s = format!("{}{s}{}", g.pick(&["", " ", "\n\n"]), g.pick(&["", " ", "\n", "x", " {}", ",", "]"]));
    }
    let mut b = s.into_bytes();
    match g.below(8) {
        0 if !b.is_empty() => {
            let n = b.len() as u64;
            let k = g.below(n) as usize;
            b.truncate(k);
        }
        1 if !b.is_empty() => {
            let n = b.len() as u64;
            let i = g.below(n) as usize;
            b[i] = *g.pick(&[b'"', b',', b'}', b']', b'\\', 0xff, b'0', b':', b'\n', 0x01, b'{', b'[']);
        }
        2 => {
            let n = b.len() as u64 + 1;
            let i = g.below(n) as usize;
            let ins: &[u8] = g.pick(&[&b","[..], b"\xc3", b"\xe9", b"\":1", b"}", b" ", b"\n"]);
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
            let status = e.status().as_u16();
            let texte = e.body_text();
            let resp = e.into_response();
            debug_assert_eq!(resp.status().as_u16(), status);
            o.t(status).x(texte.as_bytes());
        }
    }
    c.case(nom, &i, &o);
}

pub fn serde<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5E_7DE);
    for k in 0..30_000 {
        let b = corps(&mut g);
        match k % 5 {
            0 => {
                let r = axum::Json::<LoginRequest>::from_bytes(&b).map(|v| {
                    let mut w = W::new();
                    w.x(v.0.password.as_bytes());
                    w
                });
                rejet(c, "st_serde_login", &b, r);
            }
            1 => {
                let r = axum::Json::<ReportText>::from_bytes(&b).map(|v| {
                    let mut w = W::new();
                    w.x(v.0.text.as_bytes());
                    w
                });
                rejet(c, "st_serde_report", &b, r);
            }
            2 => {
                let r = axum::Json::<RecordsDelete>::from_bytes(&b).map(|v| {
                    let mut w = W::new();
                    w.x(v.0.pipeline.as_bytes()).t(v.0.index).x(v.0.path.as_bytes());
                    w
                });
                rejet(c, "st_serde_delete", &b, r);
            }
            3 => {
                let r = axum::Json::<SsrState>::from_bytes(&b).map(|v| {
                    let mut w = W::new();
                    w.b(v.0.in_service);
                    w
                });
                rejet(c, "st_serde_ssr", &b, r);
            }
            _ => {
                let mut i = W::new();
                i.x(&b);
                let mut o = W::new();
                match serde_json::from_slice::<SessionLogout>(&b) {
                    Ok(v) => {
                        o.t(0);
                        match v.id {
                            Some(s) => o.x(s.as_bytes()),
                            None => o.none(),
                        };
                        o.b(v.all);
                    }
                    Err(_) => {
                        o.t(1);
                    }
                }
                c.case("st_serde_logout", &i, &o);
            }
        }
    }
}

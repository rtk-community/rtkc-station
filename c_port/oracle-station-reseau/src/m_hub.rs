//! hub.rs, partie pure. Appelées telles quelles : `retry_delay`, `link_state`,
//! `optional_unavailable`, `metadata_doc`, `ssr_mode`. Recopiées (privées) : `resource_url`,
//! `redact_exchange`, `exchange_body`, `validate_event_page`, `resync_cursor`,
//! `load_cursor_checked` (et la structure `Cursor`), `binary_range_length`, `gate_metadata`,
//! `source_generation` (corps des ressources donnés).

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use station_core::config::Config;
use station_core::hub::{link_state, metadata_doc, optional_unavailable, retry_delay, ssr_mode, CallError};
use std::io::Write;

fn resource_url(base: &str, path: &str) -> Result<url::Url, String> {
    if !path.starts_with('/')
        || path.starts_with("//")
        || path.chars().any(|c| c.is_control() || c.is_whitespace() || c == '\\')
    {
        return Err("chemin de ressource Hub invalide".into());
    }
    let base = url::Url::parse(base).map_err(|_| "origine Hub invalide")?;
    let url = base.join(path).map_err(|_| "chemin de ressource Hub invalide")?;
    if url.origin() != base.origin() || url.fragment().is_some() || !url.username().is_empty() || url.password().is_some() {
        return Err("ressource hors de l'origine Hub autorisée".into());
    }
    Ok(url)
}

fn redact_exchange(value: &mut Value, token: &str) {
    match value {
        Value::Object(fields) => {
            for (original_key, mut value) in std::mem::take(fields) {
                let safe_key = if token.is_empty() { original_key.clone() } else { original_key.replace(token, "***") };
                let key: String = original_key
                    .chars()
                    .filter(|c| c.is_ascii_alphanumeric())
                    .flat_map(char::to_lowercase)
                    .collect();
                if matches!(
                    key.as_str(),
                    "token" | "accesstoken" | "refreshtoken" | "password" | "passwd" | "secret" | "clientsecret"
                        | "apikey" | "authorization" | "cookie" | "setcookie" | "credentials"
                ) || ["token", "password", "secret"].iter().any(|suffix| key.ends_with(suffix))
                {
                    value = Value::String("***".into());
                } else {
                    redact_exchange(&mut value, token);
                }
                fields.insert(safe_key, value);
            }
        }
        Value::Array(items) => {
            for item in items {
                redact_exchange(item, token);
            }
        }
        Value::String(text) => {
            if !token.is_empty() {
                *text = text.replace(token, "***");
            }
            if let Ok(mut url) = url::Url::parse(text) {
                if !url.username().is_empty() || url.password().is_some() {
                    let _ = url.set_username("***");
                    let _ = url.set_password(None);
                    *text = url.to_string();
                }
            }
        }
        _ => (),
    }
}

fn exchange_body(body_text: &str, token: &str) -> Value {
    let mut body = if body_text.len() <= 4096 {
        serde_json::from_str(body_text).unwrap_or_else(|_| Value::String("corps non JSON non conservé".into()))
    } else {
        Value::String(format!("corps non conservé ({} octets)", body_text.len()))
    };
    redact_exchange(&mut body, token);
    body
}

#[derive(Serialize, Deserialize, Default)]
struct Cursor {
    hub_instance_id: Option<String>,
    after: i64,
}

fn load_cursor_bytes(bytes: &[u8]) -> Option<Cursor> {
    if bytes.len() as u64 > 1024 {
        return None;
    }
    let cursor: Cursor = serde_json::from_slice(bytes).ok()?;
    if cursor.after < 0 || !matches!(cursor.hub_instance_id.as_deref(), Some(s) if !s.is_empty() && s.len() <= 128) {
        return None;
    }
    Some(cursor)
}

fn resync_cursor(v: &Value) -> Option<Cursor> {
    let oldest = v["oldest_available_seq"].as_i64()?;
    let last = v["last_seq"].as_i64()?;
    let instance = v["hub_instance_id"].as_str()?;
    if oldest < 1 || last < 0 || oldest > last.saturating_add(1) || instance.is_empty() || instance.len() > 128 {
        return None;
    }
    Some(Cursor { hub_instance_id: Some(instance.to_owned()), after: oldest - 1 })
}

fn validate_event_page(v: &Value, after: i64) -> Result<i64, &'static str> {
    if after < 0 || !v["hub_instance_id"].as_str().is_some_and(|s| !s.is_empty() && s.len() <= 128) {
        return Err("instance ou curseur absent/invalide");
    }
    let oldest = v["oldest_available_seq"].as_i64().ok_or("borne ancienne absente")?;
    let last = v["last_seq"].as_i64().ok_or("borne récente absente")?;
    let next = v["next_after"].as_i64().ok_or("curseur suivant absent")?;
    if oldest < 1 || last < after || oldest > last.saturating_add(1) || after < oldest - 1 {
        return Err("bornes de rétention incohérentes");
    }
    let events = v["events"].as_array().ok_or("liste d'événements absente")?;
    if events.len() > 256 {
        return Err("page d'événements trop grande");
    }
    let mut expected = after;
    for event in events {
        expected = expected.checked_add(1).ok_or("séquence hors limites")?;
        if event["seq"].as_i64() != Some(expected) || !event["type"].is_string() {
            return Err("séquence d'événements discontinue");
        }
    }
    if next != expected || next > last || (events.is_empty() && next != last) {
        return Err("curseur sans événements correspondants");
    }
    Ok(next)
}

fn binary_range_length(value: Option<&str>, from: u64, expected: u64) -> Result<u64, String> {
    let parse = || -> Option<u64> {
        let (range, total) = value?.strip_prefix("bytes ")?.split_once('/')?;
        let (start, end) = range.split_once('-')?;
        let (start, end, total) = (start.parse::<u64>().ok()?, end.parse::<u64>().ok()?, total.parse::<u64>().ok()?);
        (start == from && start <= end && end < total && total == expected).then(|| end - start + 1)
    };
    parse().ok_or_else(|| "Content-Range incohérent avec le téléchargement".into())
}

fn gate_metadata(doc: &Value, meta: Option<&Value>) -> Value {
    let announced = meta
        .and_then(|m| m["station_features"].as_array().cloned())
        .is_some_and(|a| a.iter().any(|v| v == "ssr_mode"));
    let mut d = doc.clone();
    if !announced {
        if let Some(o) = d.as_object_mut() {
            o.remove("ssr_mode");
        }
    }
    d
}

fn source_generation(gen: Option<&Value>, status: Option<&Value>) -> Option<i64> {
    let g = gen.and_then(|b| b["source_generation"].as_i64().or_else(|| b["source"]["generation"].as_i64()));
    g.or_else(|| status.and_then(|b| b["source"]["source_generation"].as_i64()))
}

const BASES: [&str; 6] = [
    "http://127.0.0.1:8443", "https://10.0.0.1:8443", "https://hub.exemple.fr", "https://[::1]:9", "pas une url",
    "http://127.0.0.1",
];
const CHEMINS: [&str; 20] = [
    "/api/v1/meta", "/api/v1/station/events?after=3&wait_s=30", "//autre.hote/x", "relatif", "/a/../b", "/a/./b/%2e%2e/c",
    "/x#frag", "/é", "/a b", "/a\\b", "/\u{7f}", "/\u{85}", "/?q=1", "/a/%zz", "/a@b", "/:80", "/..", "/\u{3000}",
    "/bin/station-1.2.3", "",
];

fn valeur_redact(g: &mut Rng, prof: u32, tok: &str) -> Value {
    match if prof > 3 { g.below(4) } else { g.below(7) } {
        0 => json!(g.below(100)),
        1 => json!(*g.pick(&[
            "https://u:p@hub.exemple/x", "http://user@127.0.0.1:8/", "ftp://:pw@h/", "pas une url", "mailto:x@y",
            "https://hub/x?token=abc", "file://u@h/x", "st1.abc.def", "", "https://***@h/",
        ])),
        2 => json!(format!("préfixe {tok} suffixe {tok}")),
        3 => Value::Null,
        4 => Value::Array((0..g.below(4)).map(|_| valeur_redact(g, prof + 1, tok)).collect()),
        _ => {
            let mut m = serde_json::Map::new();
            for _ in 0..g.below(5) {
                let k = (*g.pick(&[
                    "token", "Access-Token", "refresh_token", "password", "passwd", "secret", "client_secret", "apiKey",
                    "Authorization", "cookie", "Set-Cookie", "credentials", "my_token", "OldPassword", "topsecret",
                    "nom", "url", "é-token", "tokens", "pass word", "x",
                ]))
                .to_string();
                let k = if g.chance(1, 4) { format!("{k}{tok}") } else { k };
                m.insert(k, valeur_redact(g, prof + 1, tok));
            }
            Value::Object(m)
        }
    }
}

fn err_of(g: &mut Rng) -> CallError {
    let http = if g.chance(1, 4) { None } else { Some(*g.pick(&[200u16, 400, 401, 403, 404, 409, 429, 500, 503])) };
    CallError {
        http,
        code: (*g.pick(&["network", "certificate", "no_observation", "vpn_required", "scope_missing", "x", "http_error"]))
            .to_string(),
        message: gen::chaine(g, 6),
        retryable: g.chance(1, 2),
        retry_after_s: if g.chance(1, 3) { Some(*g.pick(&[0u64, 1, 3, 60, 1000, u64::MAX / 2])) } else { None },
        body: Value::Null,
    }
}

fn w_err(i: &mut W, e: &CallError) {
    match e.http {
        Some(h) => i.t(h),
        None => i.none(),
    };
    i.x(e.code.as_bytes()).x(e.message.as_bytes()).b(e.retryable);
    match e.retry_after_s {
        Some(r) => i.t(r),
        None => i.none(),
    };
}

fn page(g: &mut Rng) -> (Value, i64) {
    let after = *g.pick(&[0i64, 1, 5, -1, i64::MAX - 1, 10]);
    let n = g.below(5) as i64;
    let oldest = *g.pick(&[1i64, 0, after + 1, after.saturating_sub(3).max(1), 2]);
    let mut events: Vec<Value> = (0..n)
        .map(|k| json!({"seq": after.saturating_add(k + 1), "type": "state_changed"}))
        .collect();
    if g.chance(1, 6) && !events.is_empty() {
        let k = g.below(events.len() as u64) as usize;
        events[k] = g.pick(&[json!({"seq": 99, "type": "x"}), json!({"seq": after + 1}), json!({"seq": 1.0, "type": "t"})]).clone();
    }
    let last = after.saturating_add(n) + *g.pick(&[0i64, 0, 1, -1, 5]);
    let next = after.saturating_add(n) + *g.pick(&[0i64, 0, 0, 1, -1]);
    let mut v = json!({
        "hub_instance_id": *g.pick(&["hub-1", "", "h".repeat(129).as_str(), "x"]),
        "oldest_available_seq": oldest, "last_seq": last, "next_after": next, "events": events,
    });
    if g.chance(1, 8) {
        let k = *g.pick(&["oldest_available_seq", "last_seq", "next_after", "events", "hub_instance_id"]);
        v.as_object_mut().unwrap().remove(k);
    }
    if g.chance(1, 10) {
        v["events"] = json!("pas une liste");
    }
    (v, after)
}

const TOML_BASE: &str = r#"[station]
name = "x"

[[pipeline]]
id = "a"
enabled = false

[pipeline.station]
station_id = 1
ANT

[[pipeline.input]]
kind = "file"
path = "/dev/null"
OUT
[[pipeline]]
id = "b"
enabled = false

[pipeline.station]
station_id = 2
GROUPB

[[pipeline.input]]
kind = "file"
path = "/dev/null"
"#;

pub fn hub<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x0_4B0B);
    for _ in 0..4000 {
        let base = if g.chance(1, 8) { gen::chaine(&mut g, 10) } else { (*g.pick(&BASES)).to_string() };
        let path = if g.chance(1, 5) { format!("/{}", gen::chaine(&mut g, 8)) } else { (*g.pick(&CHEMINS)).to_string() };
        let mut i = W::new();
        i.x(base.as_bytes()).x(path.as_bytes());
        let mut o = W::new();
        match resource_url(&base, &path) {
            Ok(u) => o.t(1).x(u.as_str().as_bytes()),
            Err(e) => o.t(0).x(e.as_bytes()),
        };
        c.case("st_hub_url", &i, &o);
    }
    for _ in 0..4000 {
        let tok = (*g.pick(&["st1.abc.secret", "", "ab", "é"])).to_string();
        let v = valeur_redact(&mut g, 0, &tok);
        let text = if g.chance(1, 6) {
            gen::chaine(&mut g, 20)
        } else if g.chance(1, 20) {
            format!("\"{}\"", "x".repeat(4100))
        } else {
            v.to_string()
        };
        let mut i = W::new();
        i.x(tok.as_bytes()).x(text.as_bytes());
        let mut o = W::new();
        o.x(exchange_body(&text, &tok).to_string().as_bytes());
        c.case("st_hub_redact", &i, &o);
    }
    for _ in 0..4000 {
        let e = err_of(&mut g);
        let attempts = *g.pick(&[0u32, 1, 2, 5, 7, 8, 16, 17, 100]);
        let jitter = *g.pick(&[0.5, 0.75, 1.0, 0.0, 2.0, 0.6180339887, 0.99999]);
        let jitter = if g.chance(1, 3) { 0.5 + (g.below(1_000_000) as f64) / 2_000_000.0 } else { jitter };
        let name = *g.pick(&["update", "receiver_update", "fleet_context", "status"]);
        let mut i = W::new();
        w_err(&mut i, &e);
        i.t(attempts).f(jitter).x(name.as_bytes());
        let mut o = W::new();
        match retry_delay(&e, attempts, jitter) {
            Some(d) => o.t(1).t(d.as_millis()),
            None => o.t(0),
        };
        o.x(link_state(&e).as_bytes()).x(e.to_string().as_bytes());
        match optional_unavailable(name, &e) {
            Some(v) => o.x(v.to_string().as_bytes()),
            None => o.none(),
        };
        c.case("st_hub_retry", &i, &o);
    }
    for _ in 0..5000 {
        let (v, after) = page(&mut g);
        let mut i = W::new();
        i.x(v.to_string().as_bytes()).t(after);
        let mut o = W::new();
        match validate_event_page(&v, after) {
            Ok(n) => o.t(1).t(n),
            Err(e) => o.t(0).x(e.as_bytes()),
        };
        match resync_cursor(&v) {
            Some(cur) => o.t(1).x(serde_json::to_vec(&cur).unwrap().as_slice()),
            None => o.t(0),
        };
        c.case("st_hub_events", &i, &o);
    }
    for _ in 0..3000 {
        let text = match g.below(6) {
            0 => json!({"hub_instance_id": "hub-1", "after": g.below(100)}).to_string(),
            1 => (*g.pick(&[
                r#"{"after":3}"#, r#"{"hub_instance_id":null,"after":3}"#, r#"["h",4]"#, r#"["h",4,5]"#, r#"[null,4]"#,
                r#"{"hub_instance_id":"h","after":-1}"#, r#"{"hub_instance_id":"h","after":1.0}"#,
                r#"{"hub_instance_id":"h","after":3,"x":1}"#, r#"{"hub_instance_id":"h","hub_instance_id":"i","after":3}"#,
                r#"{"hub_instance_id":"","after":3}"#, " {\"hub_instance_id\":\"h\",\"after\":3} \n", "", "{}",
                r#"{"hub_instance_id":"h","after":9223372036854775808}"#,
            ]))
            .to_string(),
            2 => json!({"hub_instance_id": "h".repeat(g.below(140) as usize), "after": 1}).to_string(),
            3 => format!("{{\"hub_instance_id\":\"{}\",\"after\":1}}", "x".repeat(1000 + g.below(40) as usize)),
            _ => gen::chaine(&mut g, 20),
        };
        let mut i = W::new();
        i.x(text.as_bytes());
        let mut o = W::new();
        match load_cursor_bytes(text.as_bytes()) {
            Some(cur) => o.t(1).x(serde_json::to_vec(&cur).unwrap().as_slice()),
            None => o.t(0),
        };
        c.case("st_hub_cursor", &i, &o);
    }
    for _ in 0..3000 {
        let v = if g.chance(1, 5) {
            gen::chaine(&mut g, 12)
        } else {
            let s = *g.pick(&["0", "5", "+5", "10", "18446744073709551615", "x", "", "4"]);
            let e = *g.pick(&["9", "4", "10", "+9", "99", "x", ""]);
            let t = *g.pick(&["10", "100", "+10", "5", ""]);
            format!("{}{s}-{e}/{t}", g.pick(&["bytes ", "bytes  ", "Bytes ", ""]))
        };
        let from = *g.pick(&[0u64, 5, 4]);
        let expected = *g.pick(&[10u64, 100, 0]);
        let mut i = W::new();
        i.x(v.as_bytes()).t(from).t(expected);
        let mut o = W::new();
        match binary_range_length(Some(&v), from, expected) {
            Ok(n) => o.t(1).t(n),
            Err(_) => o.t(0),
        };
        c.case("st_hub_range", &i, &o);
    }
    for _ in 0..3000 {
        let ant = match g.below(5) {
            0 => String::new(),
            1 => format!("antenna = {}", json!(*g.pick(&[
                "TRM59800.00     NONE", "ADVNULLANTENNA", "advnullantenna x", "  LEIAR20  LEIM ", "TRM115000.00", "A B C DE",
                "SEPCHOKE_B3E6   SPKE", "", "  ", "X\u{3000}Y", "UNE ANTENNE TRÈS LONGUE",
            ]))),
            _ => format!(
                "antenna = {}\n{}{}{}{}",
                json!(*g.pick(&["TRM59800.00 NONE", "LEIAR25.R4 LEIT", "NOV750.R4"])),
                if g.chance(1, 2) { "antenna_serial = \"1234\"\n" } else { "" },
                if g.chance(1, 2) { format!("antenna_height_m = {}\n", g.pick(&["1.5", "0.0", "2", "0.1234"])) } else { String::new() },
                if g.chance(1, 2) { "receiver = \"SEPT MOSAIC-X5\"\n" } else { "" },
                if g.chance(1, 2) { "firmware = \"4.14.0\"\n" } else { "" },
            ),
        };
        let group = if g.chance(1, 2) { "antenna_group = \"g\"\n" } else { "" };
        let ant = format!("{ant}\n{group}");
        let out = if g.chance(1, 2) { "\n[[pipeline.output]]\nkind = \"rinex\"\ndir = \"r\"\n" } else { "" };
        let groupb = if g.chance(1, 2) { "antenna_group = \"g\"" } else { "" };
        let t = TOML_BASE.replace("ANT", &ant).replace("OUT", out).replace("GROUPB", groupb);
        let meta = match g.below(3) {
            0 => None,
            1 => Some(json!({"station_features": ["ssr_mode"]})),
            _ => Some(json!({"station_features": ["x"]})),
        };
        let mut i = W::new();
        i.x(t.as_bytes());
        match &meta {
            Some(m) => i.x(m.to_string().as_bytes()),
            None => i.none(),
        };
        let mut o = W::new();
        match Config::parse(&t) {
            Err(_) => {
                o.t(0);
            }
            Ok(cfg) => {
                o.t(1);
                let p = &cfg.pipelines[0];
                match metadata_doc(p) {
                    Some(mut d) => {
                        if ssr_mode(&cfg, p) {
                            d["ssr_mode"] = json!(true);
                        }
                        o.x(d.to_string().as_bytes()).x(gate_metadata(&d, meta.as_ref()).to_string().as_bytes());
                    }
                    None => {
                        o.none();
                    }
                }
                o.b(ssr_mode(&cfg, p));
            }
        }
        c.case("st_hub_meta", &i, &o);
    }
    for _ in 0..2000 {
        let pick = |g: &mut Rng| -> Option<Value> {
            match g.below(6) {
                0 => None,
                1 => Some(json!({"source_generation": g.below(10)})),
                2 => Some(json!({"source": {"generation": g.below(10)}})),
                3 => Some(json!({"source": {"source_generation": -3}})),
                4 => Some(json!({"source_generation": 1.5, "source": {"generation": 7}})),
                _ => Some(json!({"x": 1})),
            }
        };
        let (a, b) = (pick(&mut g), pick(&mut g));
        let mut i = W::new();
        for v in [&a, &b] {
            match v {
                Some(v) => i.x(v.to_string().as_bytes()),
                None => i.none(),
            };
        }
        let mut o = W::new();
        match source_generation(a.as_ref(), b.as_ref()) {
            Some(n) => o.t(1).t(n),
            None => o.t(0),
        };
        c.case("st_hub_gen", &i, &o);
    }
}

//! settings.rs, settings/apply.rs, settings/view.rs : changements lus du JSON (serde) et écrits
//! dans un vrai dossier (`rewrite` : fichier, copie gardée, secrets 0600 comparés), journal,
//! copies et différences, contrôles « base SSR », vue (parties système données en entrée).

use crate::m_reecriture::{base, etat};
use crate::m_tedit;
use crate::m_toml;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;

use serde_json::{json, Value};
use station_core::config::Config;
use station_core::settings as se;
use station_core::Edition;

fn hors_tranche(_c: &Config) -> bool {
    false
}

/// Suffixe aléatoire « -<32 hex> » (UUID de renouvellement) remplacé par « -U ».
pub fn norm_uuid(s: &str) -> String {
    let b = s.as_bytes();
    let mut out = String::new();
    let mut i = 0;
    while i < b.len() {
        if b[i] == b'-' && i + 33 <= b.len() && b[i + 1..i + 33].iter().all(|c| c.is_ascii_digit() || (b'a'..=b'f').contains(c)) {
            out.push_str("-U");
            i += 33;
        } else {
            let ch = s[i..].chars().next().unwrap();
            out.push(ch);
            i += ch.len_utf8();
        }
    }
    out
}

const IDS: [&str; 7] = ["base", "base", "a", "b", "zz", "", " base "];

fn s(g: &mut Rng, v: &[&str]) -> Value {
    json!(*g.pick(v))
}

fn ostr(g: &mut Rng, v: &[&str]) -> Option<Value> {
    match g.below(4) {
        0 => None,
        1 => Some(Value::Null),
        _ => Some(s(g, v)),
    }
}

fn num(g: &mut Rng, v: &[i64]) -> Value {
    match g.below(12) {
        0 => json!(-1),
        1 => json!(1.5),
        2 => json!("1"),
        _ => json!(*g.pick(v)),
    }
}

fn f(g: &mut Rng, v: &[f64]) -> Value {
    match g.below(10) {
        0 => json!(g.f64_any()),
        1 => json!(7),
        _ => json!(*g.pick(v) + (g.f64_in(1.0) * 1e3).round() / 1e5),
    }
}

/// Un changement tiré (forme objet, parfois en séquence ou altérée).
fn change(g: &mut Rng) -> Value {
    let ops = [
        "caster_set", "caster_remove", "receiver_add", "receiver_remove", "station_name", "position_set", "local_set",
        "output_enable", "pipeline_enable", "input_baud", "recording_set", "notify_remove", "ui_password_set",
        "ui_read_protect", "antenna_set", "output_move", "secours_set", "complete_set", "experimental_add",
        "monitor_set", "neighbor_add", "antenna_group_set", "model", "hub_remove", "hub_station_updates",
        "config_restore", "hub_paired", "hub_rotate", "rm_rf", "hub_set", "notify_set",
    ];
    let op = *g.pick(&ops);
    let mut m = serde_json::Map::new();
    let put = |m: &mut serde_json::Map<String, Value>, k: &str, v: Option<Value>| {
        if let Some(v) = v {
            m.insert(k.into(), v);
        }
    };
    let pipe = |g: &mut Rng| Some(s(g, &IDS));
    let types = |g: &mut Rng| -> Option<Value> {
        if g.chance(1, 2) {
            return None;
        }
        let n = g.below(4);
        Some(json!((0..n).map(|_| *g.pick(&[1004i64, 1012, 1230, 1077, 0, 4096, 4095])).collect::<Vec<_>>()))
    };
    match op {
        "caster_set" => {
            put(&mut m, "pipeline", pipe(g));
            put(&mut m, "index", match g.below(3) { 0 => None, 1 => Some(Value::Null), _ => Some(num(g, &[0, 1, 2, 5])) });
            put(&mut m, "host", Some(s(g, &["caster.example.org", " caster2.example.org ", "a b", "h:2101", "", "x/y", "caster.example.org", "caster3.example.org", "caster3.example.org", "caster2.example.org"])));
            put(&mut m, "port", if g.chance(1, 3) { None } else { Some(num(g, &[2101, 2102, 0, 65535])) });
            put(&mut m, "mountpoint", Some(s(g, &["MABASE", "AUTRE", "NEUF", "a b", "", " M2 "])));
            put(&mut m, "version", if g.chance(1, 2) { None } else { Some(num(g, &[1, 2, 3])) });
            put(&mut m, "user", ostr(g, &["u", " ", "MABASE"]));
            put(&mut m, "password", ostr(g, &["pw", "", "mot de passe é"]));
            put(&mut m, "name", ostr(g, &["Centipède", " ", "hub"]));
            put(&mut m, "tls", if g.chance(1, 2) { None } else { Some(json!(g.chance(1, 2))) });
            put(&mut m, "drop_types", types(g));
            put(&mut m, "keep_types", types(g));
            put(&mut m, "antenna", ostr(g, &["declared", "null", " null ", "", "autre"]));
        }
        "caster_remove" | "output_enable" | "output_move" => {
            put(&mut m, "pipeline", pipe(g));
            put(&mut m, "index", if g.chance(1, 8) { None } else { Some(num(g, &[0, 1, 2, 7])) });
            if op == "output_enable" {
                put(&mut m, "enabled", Some(json!(g.chance(1, 2))));
            }
            if op == "output_move" {
                put(&mut m, "to", pipe(g));
            }
        }
        "receiver_add" => {
            put(&mut m, "id", ostr(g, &["base9", "", "a", "base", "x y", "abcdefghijabcdefghijabcdefghijabc"]));
            let input = match g.below(6) {
                0 => json!({"kind": "serial", "device": *g.pick(&["/dev/ttyACM0", "/dev/ttyUSB1", " "]), "baud": *g.pick(&[json!(null), json!(9600), json!(-1)])}),
                1 => json!({"kind": "serial", "device": "/dev/ttyS3", "extra": 1}),
                2 => json!(["tcp", *g.pick(&["127.0.0.1:5015", "h:+80", "h:99999", "h", "[::1]:1"])]),
                3 => json!({"kind": "udp", "address": "x"}),
                _ => json!({"kind": "tcp", "address": *g.pick(&["127.0.0.1:5016", "h:", "h:80", " h:81 "])}),
            };
            put(&mut m, "input", Some(input));
            put(&mut m, "station_id", if g.chance(1, 2) { None } else { Some(num(g, &[7, 4095, 4096])) });
            put(&mut m, "antenna", ostr(g, &["TRM59800.00 NONE", " "]));
        }
        "receiver_remove" | "pipeline_enable" => {
            put(&mut m, "id", pipe(g));
            if op == "pipeline_enable" {
                put(&mut m, "enabled", Some(json!(g.chance(1, 2))));
            }
        }
        "station_name" => {
            put(&mut m, "name", Some(s(g, &["Ma station", "  é  ", "", "abcdefghijabcdefghijabcdefghijabcdefghijabcdefghijabcdefghijabcdéfgh"])));
            put(&mut m, "tagline", ostr(g, &["Sous-titre", " ", "x"]));
        }
        "position_set" => {
            put(&mut m, "pipeline", pipe(g));
            if g.chance(1, 2) {
                put(&mut m, "ecef", Some(match g.below(5) {
                    0 => json!([1, 2, 3]),
                    1 => json!([4200000.123456, 170000.98765, 4780000.5]),
                    _ => json!([f(g, &[4.2e6]), f(g, &[1.7e5]), f(g, &[4.78e6])]),
                }));
            } else {
                put(&mut m, "lat", if g.chance(1, 6) { None } else { Some(f(g, &[48.8, 91.0, -90.0])) });
                put(&mut m, "lon", if g.chance(1, 6) { None } else { Some(f(g, &[2.35, 180.0, -181.0])) });
                put(&mut m, "h", if g.chance(1, 6) { None } else { Some(f(g, &[100.0, -600.0, 9000.0])) });
            }
            put(&mut m, "antenna_height_m", if g.chance(1, 2) { None } else { Some(f(g, &[1.5])) });
            put(&mut m, "frame", ostr(g, &["RGF93", "", "abcdefghijabcdefghijabcdefghijabc"]));
            put(&mut m, "origin", ostr(g, &["IGN", " ", "é"]));
        }
        "local_set" => {
            put(&mut m, "pipeline", pipe(g));
            put(&mut m, "index", match g.below(3) { 0 => None, _ => Some(num(g, &[0, 1, 3])) });
            put(&mut m, "kind", Some(s(g, &["ntrip_caster", "tcp_server", "serial", "autre", "tcp_server", "ntrip_caster"])));
            put(&mut m, "listen", if g.chance(3, 4) { Some(s(g, &["0.0.0.0:2101", "0.0.0.0:5016"])) } else { ostr(g, &["0.0.0.0:2101", " "]) });
            put(&mut m, "mountpoint", ostr(g, &["LOCAL", ""]));
            put(&mut m, "user", ostr(g, &["u", ""]));
            put(&mut m, "password", ostr(g, &["p", ""]));
            put(&mut m, "max_clients", if g.chance(1, 2) { None } else { Some(num(g, &[4, 0])) });
            put(&mut m, "device", ostr(g, &["/dev/ttyAMA0", ""]));
            put(&mut m, "baud", if g.chance(1, 2) { None } else { Some(num(g, &[115200, 9600])) });
        }
        "input_baud" => {
            put(&mut m, "pipeline", pipe(g));
            put(&mut m, "index", if g.chance(1, 2) { None } else { Some(num(g, &[0, 1])) });
            put(&mut m, "baud", Some(num(g, &[115200, 9600, 1234, 921600, 38400])));
        }
        "recording_set" => {
            put(&mut m, "pipeline", pipe(g));
            put(&mut m, "index", match g.below(3) { 0 => None, _ => Some(num(g, &[0, 1, 3])) });
            put(&mut m, "kind", if g.chance(1, 3) { None } else { Some(s(g, &["rinex", "rtcm", "x"])) });
            put(&mut m, "version", if g.chance(1, 3) { None } else { Some(s(g, &["3.04", "4.02", "2.11"])) });
            put(&mut m, "period", if g.chance(1, 3) { None } else { Some(s(g, &["hourly", "daily", "x"])) });
            put(&mut m, "interval_s", if g.chance(1, 2) { None } else { Some(f(g, &[1.0, 30.0])) });
            put(&mut m, "keep_days", if g.chance(1, 2) { None } else { Some(num(g, &[30, 7])) });
            put(&mut m, "gzip", if g.chance(1, 2) { None } else { Some(json!(g.chance(1, 2))) });
            put(&mut m, "hatanaka", if g.chance(1, 2) { None } else { Some(json!(g.chance(1, 2))) });
            put(&mut m, "marker", ostr(g, &["MARK", ""]));
            put(&mut m, "dir", ostr(g, &["rec/a", "../x", " "]));
            put(&mut m, "push", ostr(g, &["depot:chemin", "x", ""]));
        }
        "ui_password_set" => {
            put(&mut m, "password", Some(s(g, &["secret"])));
            put(&mut m, "current", ostr(g, &["x"]).filter(|v| !v.is_null()));
        }
        "ui_read_protect" | "hub_station_updates" => {
            put(&mut m, "enabled", Some(json!(g.chance(1, 2))));
        }
        "antenna_set" => {
            put(&mut m, "pipeline", pipe(g));
            put(&mut m, "antenna", ostr(g, &["trm59800.00 none", "", "é", "abcdefghijabcdefghijabcdefghijabc"]));
            put(&mut m, "antenna_serial", ostr(g, &["1234", " "]));
            put(&mut m, "antenna_height_m", if g.chance(1, 2) { None } else { Some(f(g, &[1.5, 101.0, -1.0])) });
            put(&mut m, "antenna_group", ostr(g, &["g1", "a b", ""]));
            put(&mut m, "pco_l1_neu_mm", if g.chance(1, 2) { None } else { Some(json!([f(g, &[1.0]), f(g, &[301.0]), f(g, &[0.5])])) });
        }
        "secours_set" | "complete_set" => {
            put(&mut m, "pipeline", pipe(g));
            let n = g.below(3);
            put(&mut m, "from", Some(json!((0..n).map(|_| *g.pick(&["a", " b ", "base"])).collect::<Vec<_>>())));
        }
        "experimental_add" => {
            put(&mut m, "id", Some(s(g, &["exp", "base", " e2 ", "x y"])));
            put(&mut m, "source", pipe(g));
        }
        "monitor_set" => {
            put(&mut m, "pipeline", pipe(g));
            put(&mut m, "reference", ostr(g, &["a", " "]));
        }
        "neighbor_add" => {
            put(&mut m, "id", Some(s(g, &["voisine", "base", " v2 "])));
            put(&mut m, "host", Some(s(g, &["caster.example.org", "a:b"])));
            put(&mut m, "port", if g.chance(1, 2) { None } else { Some(num(g, &[2101])) });
            put(&mut m, "mountpoint", Some(s(g, &["VOIS", ""])));
            put(&mut m, "user", ostr(g, &["u"]));
            put(&mut m, "password", ostr(g, &["p", ""]));
            put(&mut m, "tls", if g.chance(1, 2) { None } else { Some(json!(g.chance(1, 2))) });
        }
        "antenna_group_set" => {
            let n = g.below(3);
            put(&mut m, "pipelines", Some(json!((0..n).map(|_| *g.pick(&["base", "a", "zz"])).collect::<Vec<_>>())));
            put(&mut m, "group", ostr(g, &["g", " ", "x y"]));
        }
        "model" => {
            put(&mut m, "model", Some(s(g, &["secours", "complement", "temps_reel", "rinex", "ssr", "autre"])));
            put(&mut m, "a", pipe(g));
            put(&mut m, "b", Some(s(g, &["a", "b", "base"])));
            put(&mut m, "group", ostr(g, &["g", " "]));
            put(&mut m, "id", ostr(g, &["e", " "]));
            put(&mut m, "priority", ostr(g, &["centipede", "ssr", "x", " "]));
        }
        "hub_remove" => put(&mut m, "pipeline", pipe(g)),
        "hub_set" => {
            put(&mut m, "pipeline", pipe(g));
            put(&mut m, "url", Some(s(g, &["https://hub.example.org", "https://hub.example.org/", " https://Hub.Example.org// ", "http://127.0.0.1:8080", "http://hub.example.org", "https://hub", "ftp://x.y", "https://u@h.example.org", "https://münchen.de"])));
            put(&mut m, "token", ostr(g, &["st1.abc", " st1.def ", "xyz", "st1.a b", ""]));
            put(&mut m, "ca_pem", ostr(g, &["-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----", "pas un certificat", " "]));
            put(&mut m, "telemetry", if g.chance(1, 2) { None } else { Some(json!(g.chance(1, 2))) });
            put(&mut m, "receiver_updates", if g.chance(1, 2) { None } else { Some(json!(g.chance(1, 2))) });
        }
        "notify_set" => {
            put(&mut m, "ntfy", ostr(g, &["https://ntfy.sh/ma-station", "https://ntfy.sh", "ftp://x", "https://u@ntfy.sh/a", ""]));
            put(&mut m, "ntfy_token", ostr(g, &["tk", " "]));
            put(&mut m, "webhook", ostr(g, &["https://example.org/hook", "http://10.0.0.2/x", "x"]));
            put(&mut m, "webhook_token", ostr(g, &["wt"]));
            put(&mut m, "telegram_chat_id", ostr(g, &["-12345", "12a", "-", ""]));
            put(&mut m, "telegram_token", ostr(g, &["tt"]));
            put(&mut m, "email_to", ostr(g, &["a@b.fr", "a@b.fr, c@d.org", "pas-une-adresse", "a@.fr", "a@b.fr,c@d.fr,e@f.fr,g@h.fr"]));
            put(&mut m, "email_smtp", ostr(g, &["smtps://smtp.example.org:465", "smtp://127.0.0.1:25", "smtp://localhost", "http://x", "smtp://u@h", "smtp://h:0", "smtp://h:+25"]));
            put(&mut m, "email_user", ostr(g, &["moi@example.org", "moi"]));
            put(&mut m, "email_password", ostr(g, &["pw"]));
            put(&mut m, "email_from", ostr(g, &["station@example.org", "x"]));
            put(&mut m, "min_level", if g.chance(1, 2) { None } else { Some(s(g, &["info", "critical", "debug", " warning "])) });
            put(&mut m, "quiet_s", if g.chance(1, 2) { None } else { Some(num(g, &[0, 86400, 86401])) });
            put(&mut m, "resolved", if g.chance(1, 2) { None } else { Some(json!(g.chance(1, 2))) });
        }
        "config_restore" => put(&mut m, "name", Some(s(g, &["station.toml.avant-reglage-x", "station.toml.tmp", "../x", "station.toml.copie"]))),
        _ => {}
    }
    if g.chance(1, 20) {
        m.insert("inconnu".into(), json!(1));
    }
    m.insert("op".into(), json!(op));
    if g.chance(1, 15) {
        // Forme en séquence : [op, champs dans l'ordre].
        let mut v = vec![json!(op)];
        for (k, x) in m.iter() {
            if k != "op" {
                v.push(x.clone());
            }
        }
        return Value::Array(v);
    }
    Value::Object(m)
}

/// Changements bien formés (pour atteindre l'écriture plus souvent).
fn change_valide(g: &mut Rng) -> Value {
    let p = *g.pick(&["base", "a"]);
    match g.below(6) {
        0 => json!({"op": "caster_set", "pipeline": p, "host": *g.pick(&["caster9.example.org", "caster.example.org"]),
                    "mountpoint": *g.pick(&["NEUF", "MABASE"]), "password": "pw", "user": "u",
                    "index": if g.chance(1, 2) { json!(null) } else { json!(g.below(2)) },
                    "drop_types": [1230], "antenna": *g.pick(&["null", "declared"])}),
        1 => json!({"op": "recording_set", "pipeline": p, "period": *g.pick(&["daily", "hourly"]),
                    "kind": *g.pick(&["rinex", "rtcm"]), "marker": "MARK", "hatanaka": g.chance(1, 2), "gzip": g.chance(1, 2),
                    "index": if g.chance(2, 3) { json!(null) } else { json!(g.below(3)) }}),
        2 => json!({"op": "output_move", "pipeline": p, "index": g.below(2), "to": if p == "base" { "a" } else { "base" }}),
        3 => json!({"op": "local_set", "pipeline": p, "kind": *g.pick(&["tcp_server", "ntrip_caster", "serial"]),
                    "listen": "0.0.0.0:2102", "mountpoint": "LOC", "device": "/dev/ttyAMA0",
                    "user": if g.chance(1, 2) { json!("u") } else { json!(null) }, "password": "p", "max_clients": 3,
                    "index": if g.chance(2, 3) { json!(null) } else { json!(g.below(3)) }}),
        4 => json!({"op": "input_baud", "pipeline": p, "index": g.below(2), "baud": 230400}),
        _ => json!({"op": "output_enable", "pipeline": p, "index": g.below(2), "enabled": g.chance(1, 2)}),
    }
}

fn doc_de_base(g: &mut Rng, fx: &[String], k: usize) -> String {
    match k % 10 {
        0 if !fx.is_empty() => fx[k / 10 % fx.len()].clone(),
        1 => {
            let d = m_tedit::doc_station(g);
            m_toml::alterer(g, &d)
        }
        _ => m_tedit::doc_station_opt(g, true),
    }
}

pub fn settings<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5E77);
    let fx = m_toml::fixtures();
    let dir = base("set");
    let ds = dir.to_string_lossy().into_owned();
    let mut n = 0;
    let mut k = 0usize;
    while n < 12000 {
        k += 1;
        let text = doc_de_base(&mut g, &fx, k);
        let cj = if g.chance(1, 3) { change_valide(&mut g) } else { change(&mut g) };
        let master = g.chance(1, 2);
        let ed = if master { Edition::Master } else { Edition::Station };
        let copie = if g.chance(1, 4) { Some(doc_de_base(&mut g, &fx, k + 1)) } else { None };
        let ch: Result<se::Change, _> = serde_json::from_value(cj.clone());
        // Écarts provisoires : voir l'en-tête.
        if let (Ok(ch), Ok(cur)) = (&ch, Config::parse(&text)) {
            if let Ok(mut doc) = text.parse::<toml_edit::DocumentMut>() {
                let r = match ch {
                    se::Change::ConfigRestore { name } => match (&copie, name.as_str()) {
                        (Some(t), "station.toml.copie") => t.parse::<toml_edit::DocumentMut>().ok().map(|_| t.clone()),
                        _ => None,
                    },
                    _ => se::apply(&mut doc, ch, &cur).ok().map(|_| doc.to_string()),
                };
                if let Some(t) = r {
                    if Config::parse(&t).map(|c| hors_tranche(&c)).unwrap_or(false) {
                        continue;
                    }
                }
            }
        }
        n += 1;
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("station.toml");
        std::fs::write(&path, &text).unwrap();
        if let Some(t) = &copie {
            std::fs::write(dir.join("station.toml.copie"), t).unwrap();
        }
        let mut i = W::new();
        i.x(text.as_bytes()).b(master).x(cj.to_string().as_bytes());
        match &copie {
            Some(t) => {
                i.x(t.as_bytes());
            }
            None => {
                i.none();
            }
        }
        let mut o = W::new();
        match ch {
            Err(_) => {
                o.t("parse-E");
            }
            Ok(ch) => match se::rewrite(&path, ed, &ch) {
                Ok(w) => {
                    o.t("ok").x(w.what.as_bytes());
                    etat(&mut o, &dir, Some(&w.backup), "reglage");
                    o.x(norm_uuid(&std::fs::read_to_string(dir.join("station.toml")).unwrap_or_default()).as_bytes());
                }
                Err(e) => {
                    o.t("E").x(crate::m_keyrot::json_class(&e).replace(&ds, "D").as_bytes());
                    etat(&mut o, &dir, None, "reglage");
                }
            },
        }
        c.case("st_settings_rewrite", &i, &o);
    }
    // apply en mémoire (sections [hub] comprises, pas de validation)
    for k in 0..6000 {
        let mut text = doc_de_base(&mut g, &fx, k);
        if g.chance(1, 3) {
            text.push_str(g.pick(&[
                "[hub]\nurl = \"https://hub.example.org\"\ntoken_file = \"secrets/hub\"\n",
                "[[hub]]\nurl = \"https://hub.example.org\"\npipeline = \"base\"\ntoken_file = \"t1\"\n[[hub]]\nurl = \"https://h2.example.org\"\npipeline = \"a\"\n",
                "[notify]\nntfy = \"https://ntfy.sh/x\"\nntfy_token_file = \"secrets/notify-ntfy\"\n",
                "hub = { url = \"https://x.example.org\" }\n",
            ]));
        }
        let cj = if g.chance(1, 3) { change_valide(&mut g) } else { change(&mut g) };
        let Ok(ch) = serde_json::from_value::<se::Change>(cj.clone()) else { continue };
        let Ok(cur) = Config::parse(&text) else { continue };
        let Ok(mut doc) = text.parse::<toml_edit::DocumentMut>() else { continue };
        let mut i = W::new();
        i.x(text.as_bytes()).x(cj.to_string().as_bytes());
        let mut o = W::new();
        match se::apply(&mut doc, &ch, &cur) {
            Ok(a) => {
                o.t("ok").x(a.what.as_bytes()).t(a.secrets.len());
                for (p, v) in &a.secrets {
                    o.x(norm_uuid(&p.to_string_lossy()).as_bytes()).x(v.as_bytes());
                }
                o.x(norm_uuid(&doc.to_string()).as_bytes());
            }
            Err(e) => {
                o.t("E").x(e.to_string().as_bytes());
            }
        }
        c.case("st_settings_apply", &i, &o);
    }
    // ssr_hub_checks
    for k in 0..3000 {
        let text = doc_de_base(&mut g, &fx, k);
        let Ok(cfg) = Config::parse(&text) else { continue };
        let b = *g.pick(&["base", "a", "b", "zz"]);
        let mut i = W::new();
        i.x(text.as_bytes()).x(b.as_bytes());
        let mut o = W::new();
        let w = se::ssr_hub_checks(&cfg, b);
        o.t(w.len());
        for x in &w {
            o.x(x.as_bytes());
        }
        c.case("st_settings_ssr", &i, &o);
    }
    // copy_diff, copies, journal, view
    for k in 0..2000 {
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let text = doc_de_base(&mut g, &fx, k);
        let path = dir.join("station.toml");
        std::fs::write(&path, &text).unwrap();
        let mut i = W::new();
        i.x(text.as_bytes());
        let nc = g.below(4);
        i.t(nc);
        for j in 0..nc {
            let name = *g.pick(&["station.toml.avant-reglage-1", "station.toml.copie", "station.toml.tmp", "autre", "station.toml.a b"]);
            let t = if g.chance(1, 2) { m_toml::alterer(&mut g, &text) } else { doc_de_base(&mut g, &fx, k + j as usize) };
            let secs = 1_700_000_000 + g.below(1000) as i64;
            i.x(name.as_bytes()).x(t.as_bytes()).t(secs);
            std::fs::write(dir.join(name), &t).unwrap();
            let f = std::fs::File::options().write(true).open(dir.join(name)).unwrap();
            f.set_modified(std::time::UNIX_EPOCH + std::time::Duration::from_secs(secs as u64)).unwrap();
        }
        let nj = g.below(3);
        i.t(nj);
        for _ in 0..nj {
            let what = *g.pick(&["chaîne a ajoutée", "x\"y"]);
            let backup = *g.pick(&["/d/station.toml.avant-reglage-1", "..", "b"]);
            i.x(what.as_bytes()).x(backup.as_bytes());
            se::journal(&dir, what, std::path::Path::new(backup));
        }
        let name = *g.pick(&["station.toml.avant-reglage-1", "station.toml.copie", "station.toml.tmp", "autre", "station.toml.absente"]);
        i.x(name.as_bytes());
        let mut o = W::new();
        match se::copy_diff(&path, name) {
            Ok(v) => {
                o.t("ok").t(v.len());
                for (s, l) in v {
                    o.t(s).x(l.as_bytes());
                }
            }
            Err(e) => {
                if e.downcast_ref::<std::io::Error>().is_some() {
                    o.t("E").x(b"E-io");
                } else {
                    o.t("E").x(e.to_string().as_bytes());
                }
            }
        }
        if let Ok(cfg) = Config::parse(&text) {
            let master = g.chance(1, 2);
            let ed = if master { Edition::Master } else { Edition::Station };
            let ports = json!([{"path": "/dev/ttyACM0", "device": "/dev/ttyACM0"}, {"path": "/dev/serial/by-id/x", "device": "/dev/ttyUSB9"}, {"device": 5}]);
            let det = json!({"a": 1});
            let dev = json!([1, "x"]);
            let nst = json!({"configured": false});
            i.b(true).b(master).x(ports.to_string().as_bytes()).x(det.to_string().as_bytes()).x(dev.to_string().as_bytes()).x(nst.to_string().as_bytes());
            let mut v = se::view(&cfg, ed, &dir);
            v["ports"] = json!(v["ports"].as_array().map(|a| a.iter().map(|_| json!(null)).collect::<Vec<_>>()));
            let mut want = v.clone();
            // Parties système (tranche 2) remplacées par les entrées données au C.
            want["detected"] = det;
            want["devices"] = dev;
            want["notify"] = nst;
            let used: Vec<String> = cfg.pipelines.iter().flat_map(|p| p.inputs.iter()).filter_map(|i| match i {
                station_core::config::Input::Serial { device, .. } => Some(device.clone()),
                _ => None,
            }).collect();
            want["ports"] = json!(ports.as_array().unwrap().iter().map(|p| {
                let mut p = p.clone();
                let taken = ["path", "device"].iter().filter_map(|k| p[*k].as_str()).any(|d| used.iter().any(|u| u == d));
                p["used"] = json!(taken);
                p
            }).collect::<Vec<_>>());
            o.x(crate::m_correction::normalise_at(&want.to_string()).as_bytes());
        } else {
            i.b(false);
        }
        c.case("st_settings_files", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&dir);
}

//! Appairage, partie sans réseau : protocole (`rtkc_pairing::code`, `parse_pub`,
//! `verify_request`), message signé d'une requête de session (recopié de `Session::request` et
//! `enrollment::request`, signature par ring), `Session::decision`, lecture de la réponse du hub
//! (recopiée de `Session::poll_meta`, `check_token`, `check_mountpoint`), `explain`,
//! `proposed_mountpoint`, `request_extra`, `paired_change`, `config_fingerprint`, invitation et
//! reçu de l'inscription automatique (recopiés de `enrollment::run` : `identifier`, contrôles du
//! reçu `claimed`).

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use base64::Engine;
use ring::signature::{Ed25519KeyPair, KeyPair};
use serde_json::{json, Value};
use station_core::config::Config;
use station_core::pairing::{self, BaseLink, Binding};
use std::io::Write;

const B64: base64::engine::GeneralPurpose = base64::engine::general_purpose::STANDARD;

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}
fn digest(b: &[u8]) -> String {
    hex(ring::digest::digest(&ring::digest::SHA256, b).as_ref())
}

fn b64_piece(g: &mut Rng, n: usize) -> String {
    let b = g.bytes(n);
    let mut s = B64.encode(&b);
    match g.below(12) {
        0 => s.push('='),
        1 => {
            s.pop();
        }
        2 if !s.is_empty() => {
            s.replace_range(0..1, "-");
        }
        3 => s = s.trim_end_matches('=').to_string(),
        4 if s.len() > 2 => {
            // bits de fin non nuls
            let i = s.trim_end_matches('=').len() - 1;
            let c = s.as_bytes()[i];
            let r = if c == b'A' { 'B' } else { 'A' };
            s.replace_range(i..i + 1, &r.to_string());
        }
        _ => {}
    }
    s
}

fn fp_of(g: &mut Rng) -> String {
    let b = g.bytes(32);
    match g.below(8) {
        0 => b.iter().map(|x| format!("{x:02X}")).collect::<Vec<_>>().join(":"),
        1 => b.iter().map(|x| format!("{x:02x}")).collect::<Vec<_>>().join(":"),
        2 => hex(&b).to_uppercase(),
        3 => gen::chaine(g, 70),
        4 => {
            let mut s = hex(&b);
            let i = g.below(64) as usize;
            s.replace_range(i..i + 1, g.pick(&["g", ":", " ", "é"]));
            s
        }
        5 => b.iter().map(|x| format!("{x:02x}")).collect::<Vec<_>>().join(g.pick(&[":", "-", "::"])),
        6 => format!("{}:", hex(&b[..31])),
        _ => hex(&b),
    }
}

fn pub_of(g: &mut Rng) -> String {
    match g.below(6) {
        0 => gen::chaine(g, 20),
        1 => { let n = *g.pick(&[31usize, 32, 33, 0]); format!("ed25519:{}", b64_piece(g, n)) }
        2 => format!("ED25519:{}", B64.encode(g.bytes(32))),
        _ => format!("ed25519:{}", b64_piece(g, 32)),
    }
}

fn nonce_of(g: &mut Rng) -> String {
    match g.below(6) {
        0 => gen::chaine(g, 26),
        1 => { let n = *g.pick(&[15usize, 17, 0, 32]); b64_piece(g, n) }
        _ => b64_piece(g, 16),
    }
}

/// `rtkc_pairing::code`, `parse_pub`, `verify_request` et le message signé des requêtes.
pub fn code<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xA99A_1);
    for _ in 0..6000 {
        let fp = fp_of(&mut g);
        let pk = pub_of(&mut g);
        let sn = nonce_of(&mut g);
        let hn = if g.chance(1, 8) { sn.clone() } else { nonce_of(&mut g) };
        let mut i = W::new();
        i.x(fp.as_bytes()).x(pk.as_bytes()).x(sn.as_bytes()).x(hn.as_bytes());
        let mut o = W::new();
        match rtkc_pairing::code(&fp, &pk, &sn, &hn) {
            Ok(v) => o.t(1).x(v.as_bytes()),
            Err(e) => o.t(0).x(e.as_bytes()),
        };
        c.case("sa_code", &i, &o);
    }
    for _ in 0..2000 {
        let s = pub_of(&mut g);
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        match rtkc_pairing::parse_pub(&s) {
            Some(b) => o.t(1).x(&b),
            None => o.t(0),
        };
        c.case("sa_pub", &i, &o);
    }
    const METHODS: [&str; 4] = ["POST", "GET", "post", "PUT"];
    const PATHS: [&str; 5] = [
        "/api/v1/pairing/pr1.test/confirm",
        "/api/v1/pairing/pr1.x",
        "/api/v1/pairing/pr1.x/reveal",
        "/api/v1/station-enrollment/inv-1/confirm",
        "",
    ];
    for _ in 0..3000 {
        let seed: [u8; 32] = g.bytes(32).try_into().unwrap_or([0; 32]);
        let method = *g.pick(&METHODS);
        let path = if g.chance(1, 6) { gen::chaine(&mut g, 12) } else { (*g.pick(&PATHS)).to_string() };
        let t = match g.below(5) {
            0 => g.next() as i64,
            1 => *g.pick(&[i64::MIN, i64::MAX, 0, -1]),
            _ => 1_800_000_000 + g.range_i(-1000, 1000),
        };
        let body = if g.chance(1, 3) { gen::chaine(&mut g, 40).into_bytes() } else { (*g.pick(&["{}", "", "{\"station_nonce\":\"AAAA\"}"])).as_bytes().to_vec() };
        let key = Ed25519KeyPair::from_seed_unchecked(&seed).expect("graine");
        let msg = format!("rtkc-pairing-v1 {method} {path} {t} {}", digest(&body));
        let sig = B64.encode(key.sign(msg.as_bytes()).as_ref());
        let public = format!("ed25519:{}", B64.encode(key.public_key().as_ref()));
        let mut i = W::new();
        i.x(&seed).x(method.as_bytes()).x(path.as_bytes()).t(t).x(&body);
        let mut o = W::new();
        o.x(public.as_bytes()).x(sig.as_bytes()).x(msg.as_bytes());
        c.case("sa_sign", &i, &o);
        // vérification par le hub (`verify_request`), en-têtes parfois altérés
        let mut h = axum::http::HeaderMap::new();
        let mut tv: Option<Vec<u8>> = Some(t.to_string().into_bytes());
        let mut sv: Option<Vec<u8>> = Some(sig.clone().into_bytes());
        match g.below(10) {
            0 => tv = None,
            1 => sv = None,
            2 => tv = Some(format!(" {t}\t").into_bytes()),
            3 => tv = Some(format!("+{t}").into_bytes()),
            4 => sv = Some(format!(" {sig} ").into_bytes()),
            5 => sv = Some(b64_piece(&mut g, 64).into_bytes()),
            6 => tv = Some(gen::chaine(&mut g, 6).into_bytes().into_iter().filter(|b| *b >= 0x20 && *b != 0x7f).collect()),
            7 => sv = Some(vec![b'A', 0xc3, 0xa9]),
            _ => {}
        }
        if let Some(v) = &tv {
            if let Ok(x) = axum::http::HeaderValue::from_bytes(v) {
                h.insert("x-pairing-time", x);
            }
        }
        if let Some(v) = &sv {
            if let Ok(x) = axum::http::HeaderValue::from_bytes(v) {
                h.insert("x-pairing-signature", x);
            }
        }
        let vk = match g.below(8) {
            0 => g.bytes(32),
            1 => g.bytes(31),
            _ => key.public_key().as_ref().to_vec(),
        };
        let vmethod = if g.chance(1, 10) { "GET" } else { method };
        let vbody = if g.chance(1, 10) { b"{ }".to_vec() } else { body.clone() };
        let now = match g.below(4) {
            0 => g.next() as i64,
            1 => t.wrapping_add(*g.pick(&[-121i64, -120, 120, 121, 0])),
            _ => t.wrapping_add(g.range_i(-200, 200)),
        };
        let mut i = W::new();
        i.x(&vk).x(vmethod.as_bytes()).x(path.as_bytes()).x(&vbody);
        for v in [&tv, &sv] {
            match v {
                Some(b) if axum::http::HeaderValue::from_bytes(b).is_ok() => i.x(b),
                _ => i.none(),
            };
        }
        i.t(now);
        let mut o = W::new();
        match rtkc_pairing::verify_request(&vk, vmethod, &path, &vbody, &h, now) {
            Ok(()) => o.t(1),
            Err(e) => o.t(0).x(e.as_bytes()),
        };
        c.case("sa_verify", &i, &o);
    }
}

fn check_token(t: &str) -> Result<(), &'static str> {
    if !t.starts_with("st1.") || t.len() > 4096 || t.contains(char::is_whitespace) {
        return Err("jeton invalide");
    }
    Ok(())
}
fn check_mountpoint(mp: &str) -> Result<(), &'static str> {
    if mp.is_empty() || mp.len() > 100 || !mp.bytes().all(|c| c.is_ascii_alphanumeric() || b"_-".contains(&c)) {
        return Err("point de montage invalide");
    }
    Ok(())
}
fn text<'a>(v: &'a Value, key: &str) -> Result<&'a str, &'static str> {
    v.get(key).and_then(Value::as_str).ok_or("réponse d'appairage incomplète")
}

/// Recopie de `Session::poll_meta` après la requête (réponse du hub déjà lue).
fn poll(v: &Value, code: &str, ca: &str, origin: &str) -> Result<(String, Option<Binding>, Value), &'static str> {
    let state = text(v, "state")?.to_owned();
    if !["pending", "accepted", "refused", "expired", "done", "cancelled"].contains(&state.as_str()) {
        return Err("état d'appairage inconnu");
    }
    let meta = pairing::Session::decision(v);
    if state != "accepted" {
        return Ok((state, None, meta));
    }
    if text(v, "code")? != code {
        return Err("code d'appairage modifié");
    }
    let h = v.get("hub").ok_or("liaison absente")?;
    if text(h, "ca_pem")? != ca {
        return Err("AC modifiée");
    }
    let key = text(h, "update_signing_key")?;
    if rtkc_pairing::parse_pub(key).is_none() {
        return Err("clé de publication invalide");
    }
    let token = text(h, "token")?;
    check_token(token)?;
    let mp = text(h, "mountpoint")?;
    check_mountpoint(mp)?;
    let mut bases = Vec::new();
    for b in h.get("bases").and_then(Value::as_array).map(Vec::as_slice).unwrap_or_default().iter().take(16) {
        let m = text(b, "mountpoint")?;
        check_mountpoint(m)?;
        let t = text(b, "token")?;
        check_token(t)?;
        let source = match (b.get("source_user").and_then(Value::as_str), b.get("source_password").and_then(Value::as_str)) {
            (Some(u), Some(p))
                if !u.is_empty()
                    && u.len() <= 100
                    && !p.is_empty()
                    && p.len() <= 200
                    && !u.contains(char::is_whitespace)
                    && !p.contains(char::is_whitespace) =>
            {
                Some((u.to_owned(), p.to_owned()))
            }
            _ => None,
        };
        bases.push(BaseLink { pipeline: b.get("pipeline").and_then(Value::as_str).map(str::to_owned), mountpoint: m.into(), token: t.into(), source });
    }
    if bases.is_empty() {
        bases.push(BaseLink { pipeline: None, mountpoint: mp.into(), token: token.into(), source: None });
    }
    let caster_port = h.get("caster_port").and_then(Value::as_u64).and_then(|p| u16::try_from(p).ok()).filter(|p| *p > 0).unwrap_or(2101);
    Ok((
        state,
        Some(Binding {
            url: origin.to_owned(),
            mountpoint: mp.into(),
            token: token.into(),
            ca_pem: ca.to_owned(),
            update_signing_key: key.into(),
            bases,
            caster_port,
        }),
        meta,
    ))
}

fn w_binding(o: &mut W, b: &Binding) {
    o.x(b.url.as_bytes()).x(b.mountpoint.as_bytes()).x(b.token.as_bytes()).x(b.ca_pem.as_bytes()).x(b.update_signing_key.as_bytes()).t(b.caster_port).t(b.bases.len());
    for l in &b.bases {
        match &l.pipeline {
            Some(p) => o.x(p.as_bytes()),
            None => o.none(),
        };
        o.x(l.mountpoint.as_bytes()).x(l.token.as_bytes());
        match &l.source {
            Some((u, p)) => o.x(u.as_bytes()).x(p.as_bytes()),
            None => o.none(),
        };
    }
}

fn token_of(g: &mut Rng) -> String {
    match g.below(8) {
        0 => gen::chaine(g, 10),
        1 => format!("st1.{} x", gen::chaine(g, 4)),
        2 => format!("st1.{}", "a".repeat(*g.pick(&[4092usize, 4093]))),
        3 => format!("st1.a\u{3000}b"),
        _ => format!("st1.{}.{}", g.below(1000), hex(&g.bytes(8))),
    }
}
fn mount_of(g: &mut Rng) -> String {
    match g.below(8) {
        0 => gen::chaine(g, 8),
        1 => "M".repeat(*g.pick(&[100usize, 101])),
        2 => String::new(),
        _ => (*g.pick(&["EXA", "BASE_1", "a-b", "X0", "TEST"])).to_string(),
    }
}
fn texte(g: &mut Rng) -> Value {
    match g.below(6) {
        0 => gen::valeur(g, 3),
        1 => json!("é".repeat(g.below(320) as usize)),
        2 => json!(*g.pick(&["admin", "auto", "Admin", ""])),
        _ => json!(gen::chaine(g, 12)),
    }
}

fn hub_reply(g: &mut Rng, code: &str, ca: &str) -> Value {
    let mut v = json!({});
    let st = *g.pick(&["pending", "accepted", "accepted", "accepted", "refused", "done", "expired", "cancelled", "autre"]);
    if !g.chance(1, 30) {
        v["state"] = if g.chance(1, 40) { json!(1) } else { json!(st) };
    }
    for k in ["decided_by", "reason", "decided_at", "message"] {
        if g.chance(1, 2) {
            v[k] = texte(g);
        }
    }
    if g.chance(29, 30) {
        v["code"] = json!(if g.chance(1, 15) { "ABCD-EFGH" } else { code });
    }
    if g.chance(29, 30) {
        let mut h = json!({});
        let key = if g.chance(1, 12) { pub_of(g) } else { format!("ed25519:{}", B64.encode(g.bytes(32))) };
        let fields: [(&str, Value); 4] = [
            ("ca_pem", json!(if g.chance(1, 15) { "autre" } else { ca })),
            ("update_signing_key", json!(key)),
            ("token", json!(token_of(g))),
            ("mountpoint", json!(mount_of(g))),
        ];
        for (k, x) in fields {
            if g.chance(39, 40) {
                h[k] = x;
            }
        }
        if g.chance(2, 3) {
            let n = g.below(5) as usize + if g.chance(1, 20) { 15 } else { 0 };
            let mut a = Vec::new();
            for _ in 0..n {
                let mut b = json!({"mountpoint": mount_of(g), "token": token_of(g)});
                if g.chance(1, 20) {
                    b.as_object_mut().map(|m| m.remove(*g.pick(&["mountpoint", "token"])));
                }
                if g.chance(2, 3) {
                    b["pipeline"] = json!(*g.pick(&["a", "b", "c", "zz"]));
                }
                if g.chance(2, 3) {
                    b["source_user"] = json!(*g.pick(&["u", "", "u v", "utilisateur"]));
                    b["source_password"] = json!(match g.below(5) {
                        0 => String::new(),
                        1 => "p\tq".to_string(),
                        2 => "p".repeat(201),
                        _ => "secret".to_string(),
                    });
                }
                a.push(b);
            }
            h["bases"] = if g.chance(1, 20) { json!({"x": 1}) } else { Value::Array(a) };
        }
        if g.chance(2, 3) {
            h["caster_port"] = match g.below(6) {
                0 => json!(0),
                1 => json!(65536),
                2 => json!(-1),
                3 => json!(2101.0),
                _ => json!(g.below(65536)),
            };
        }
        v["hub"] = h;
    }
    v
}

const ORIGINS: [&str; 6] = [
    "https://192.0.2.8:8443",
    "https://hub.exemple.fr",
    "https://[fe80::1]:8443",
    "https://127.0.0.1:9443",
    "https://[::1]",
    "https://xn--bcher-kva.example:8443",
];

/// `decision`, lecture de la réponse du hub, `explain`.
pub fn session<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5E55_10);
    for _ in 0..3000 {
        let v = if g.chance(1, 2) { gen::valeur(&mut g, 0) } else { hub_reply(&mut g, "ABCD-1234", "ca") };
        let mut i = W::new();
        i.x(v.to_string().as_bytes());
        let mut o = W::new();
        o.x(pairing::Session::decision(&v).to_string().as_bytes());
        c.case("sa_decision", &i, &o);
    }
    for _ in 0..6000 {
        let code = if g.chance(1, 2) { "G704-5RRN" } else { "ABCD-1234" };
        let ca = "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n";
        let v = hub_reply(&mut g, code, ca);
        let origin = *g.pick(&ORIGINS);
        let mut i = W::new();
        i.x(v.to_string().as_bytes()).x(code.as_bytes()).x(ca.as_bytes()).x(origin.as_bytes());
        let mut o = W::new();
        match poll(&v, code, ca, origin) {
            Err(e) => {
                o.t(0).x(e.as_bytes());
            }
            Ok((s, b, m)) => {
                o.t(1).x(s.as_bytes()).x(m.to_string().as_bytes());
                match b {
                    Some(b) => w_binding(&mut o, &b),
                    None => {
                        o.none();
                    }
                }
            }
        }
        c.case("sa_poll", &i, &o);
    }
    const BOUTS: [&str; 22] = [
        "hub injoignable", "certificat du serveur absent", "AC invalide", "empreinte de l'AC incohérente",
        "le code du hub ne correspond pas à cette Station", "appairage refusé (HTTP 404)", "appairage refusé (HTTP 405)",
        "appairage refusé (HTTP 429)", "appairage refusé (HTTP 403)", "appairage refusé (HTTP 500)",
        "réponse d'appairage illisible", "réponse d'appairage incomplète", "réponse d'appairage trop grande",
        "error sending request", "demande expirée", "HTTP 4", "HTTP 12é", "AC ", "identifiant de demande invalide",
        "invalid nonce", "connection refused", "le certificat du hub ne correspond pas à son AC ou à son adresse",
    ];
    for _ in 0..4000 {
        let n = 1 + g.below(3);
        let mut parts: Vec<String> = Vec::new();
        for _ in 0..n {
            parts.push(if g.chance(1, 4) { gen::chaine(&mut g, 10) } else { (*g.pick(&BOUTS)).to_string() });
        }
        let mut e = anyhow::anyhow!(parts[0].clone());
        for p in &parts[1..] {
            e = e.context(p.clone());
        }
        let mut i = W::new();
        i.x(format!("{e:#}").as_bytes());
        let (code, msg, retry) = pairing::explain(&e);
        let mut o = W::new();
        o.x(code.as_bytes()).x(msg.as_bytes()).b(retry);
        c.case("sa_explain", &i, &o);
    }
}

const TOML_HEAD: &str = "[station]\nname = \"x\"\n";

fn pipeline_toml(g: &mut Rng, id: &str) -> String {
    let mut s = format!("\n[[pipeline]]\nid = \"{id}\"\nenabled = false\n");
    if g.chance(3, 4) {
        s.push_str(&format!("\n[pipeline.station]\nstation_id = {}\n", g.below(4096)));
        match g.below(4) {
            0 => {}
            1 => s.push_str(&format!("llh = [{}, {}, {}]\n", g.range_i(-89, 89) as f64 + 0.123456789, g.range_i(-179, 179) as f64 + 0.987654321, 100.5)),
            _ => s.push_str(&format!(
                "ecef = [{}, {}, {}]\n",
                4_200_000.0 + g.range_i(-100000, 100000) as f64 * 1.37,
                170_000.0 + g.range_i(-100000, 100000) as f64 * 0.91,
                4_780_000.0 + g.range_i(-100000, 100000) as f64 * 1.11
            )),
        }
        if g.chance(1, 2) {
            s.push_str(&format!("receiver = {}\n", json!(*g.pick(&["SEPT MOSAIC-X5", "UM980", "", "é"]))));
        }
    }
    s.push_str("\n[[pipeline.input]]\nkind = \"file\"\npath = \"/dev/null\"\n");
    for _ in 0..g.below(5) {
        let host = *g.pick(&["192.0.2.8", "hub.exemple.fr", "fe80::1", "caster.example"]);
        let port = *g.pick(&[2101u16, 2102, 8443]);
        let mp = *g.pick(&["EXA", "BASE_1", "a b", "é", "mp/x", "TEST"]);
        s.push_str(&format!("\n[[pipeline.output]]\nkind = \"ntrip\"\nhost = {}\nport = {port}\nmountpoint = {}\n", json!(host), json!(mp)));
        if g.chance(1, 3) {
            s.push_str("user = \"u\"\npassword_file = \"secrets/p\"\n");
        }
    }
    if g.chance(1, 3) {
        s.push_str("\n[[pipeline.output]]\nkind = \"rinex\"\ndir = \"r\"\n");
    }
    s
}

fn config_text(g: &mut Rng) -> (String, Vec<String>) {
    let mut t = TOML_HEAD.to_string();
    match g.below(4) {
        0 => t = format!("mode = \"pro\"\n{t}"),
        1 => t = format!("mode = \"simple\"\n{t}"),
        _ => {}
    }
    let pool = ["a", "b", "c", "rx-1", "Base_2"];
    let n = 1 + g.below(3) as usize;
    let mut ids: Vec<String> = Vec::new();
    while ids.len() < n {
        let id = (*g.pick(&pool)).to_string();
        if !ids.contains(&id) {
            ids.push(id);
        }
    }
    for id in &ids {
        t.push_str(&pipeline_toml(g, id));
    }
    for _ in 0..g.below(3) {
        let p = if g.chance(1, 3) { String::new() } else { format!("pipeline = \"{}\"\n", g.pick(&ids)) };
        t.push_str(&format!("\n[[hub]]\nurl = \"https://hub.exemple.fr:8443\"\ntoken_file = \"secrets/t\"\nca_file = \"secrets/ca.pem\"\n{p}"));
    }
    (t, ids)
}

/// `proposed_mountpoint`, `request_extra`, `paired_change`, `config_fingerprint`.
pub fn config<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xC0F_16);
    for _ in 0..4000 {
        let (t, ids) = config_text(&mut g);
        let cfg = match Config::parse(&t) {
            Ok(c) => c,
            Err(_) => {
                let mut i = W::new();
                i.x(t.as_bytes());
                let mut o = W::new();
                o.t(0);
                c.case("sa_fingerprint", &i, &o);
                continue;
            }
        };
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        o.t(1).x(pairing::config_fingerprint(&cfg).expect("empreinte").as_bytes());
        for p in &cfg.pipelines {
            o.x(pairing::proposed_mountpoint(p).as_bytes());
        }
        c.case("sa_fingerprint", &i, &o);
        // request_extra : récepteurs choisis (parfois inconnus, en double)
        let mut sel: Vec<String> = Vec::new();
        for _ in 0..g.below(5) {
            sel.push(if g.chance(1, 8) { "zz".into() } else { g.pick(&ids).clone() });
        }
        let mut i = W::new();
        i.x(t.as_bytes()).t(sel.len());
        for s in &sel {
            i.x(s.as_bytes());
        }
        let mut o = W::new();
        o.x(pairing::request_extra(&cfg, &sel).to_string().as_bytes());
        c.case("sa_extra", &i, &o);
        // paired_change
        let mut flow: Vec<String> = Vec::new();
        for _ in 0..1 + g.below(3) {
            let id = g.pick(&ids).clone();
            if !flow.contains(&id) {
                flow.push(id);
            }
        }
        let master = g.chance(1, 2);
        let replace = g.chance(1, 2);
        let expected = hex(&g.bytes(4));
        let url = if g.chance(1, 10) { gen::chaine(&mut g, 10) } else { (*g.pick(&ORIGINS)).to_string() };
        let mut bases = Vec::new();
        for k in 0..g.below(4) {
            let pipeline = match g.below(5) {
                0 => None,
                1 => Some("zz".to_string()),
                _ => Some(if g.chance(1, 2) { flow[(k as usize) % flow.len()].clone() } else { g.pick(&flow).clone() }),
            };
            let source = if g.chance(2, 3) { Some(("u".to_string(), "p".to_string())) } else { None };
            bases.push(BaseLink { pipeline, mountpoint: (*g.pick(&["EXA", "TEST", "BASE_1"])).into(), token: format!("st1.{k}.s"), source });
        }
        let caster_port = *g.pick(&[2101u16, 2102, 8443]);
        let mut i = W::new();
        i.x(t.as_bytes()).b(master).b(replace).x(expected.as_bytes()).x(url.as_bytes()).t(caster_port).t(flow.len());
        for f in &flow {
            i.x(f.as_bytes());
        }
        i.t(bases.len());
        for l in &bases {
            match &l.pipeline {
                Some(p) => i.x(p.as_bytes()),
                None => i.none(),
            };
            i.x(l.mountpoint.as_bytes()).x(l.token.as_bytes()).b(l.source.is_some());
        }
        let b = Binding {
            url: url.clone(),
            mountpoint: "M".into(),
            token: "st1.0.s".into(),
            ca_pem: "CA".into(),
            update_signing_key: "ed25519:K".into(),
            bases,
            caster_port,
        };
        let edition = if master { station_core::Edition::Master } else { station_core::Edition::Station };
        let mut o = W::new();
        match pairing::paired_change(&cfg, edition, &flow, replace, &expected, b) {
            None => {
                o.t(0);
            }
            Some(station_core::settings::Change::HubPaired { pipeline, url, token, ca_pem, signing_key, replace, expected_config, more, casters }) => {
                o.t(1).x(pipeline.as_bytes()).x(url.as_bytes()).x(token.as_bytes()).x(ca_pem.as_bytes()).x(signing_key.as_bytes()).b(replace).x(expected_config.as_bytes()).t(more.len());
                for (a, b) in &more {
                    o.x(a.as_bytes()).x(b.as_bytes());
                }
                o.t(casters.len());
                for k in &casters {
                    o.x(k.pipeline.as_bytes()).x(k.host.as_bytes()).t(k.port).x(k.mountpoint.as_bytes()).x(k.user.as_bytes()).x(k.password.as_bytes());
                }
            }
            Some(_) => {
                o.t(2);
            }
        }
        c.case("sa_paired", &i, &o);
    }
}

fn identifier(s: &str) -> bool {
    !s.is_empty() && s.len() <= 80 && s.bytes().all(|b| b.is_ascii_alphanumeric() || b"-_".contains(&b))
}

const INV_FIELDS: [&str; 7] = ["id", "station_id", "pipeline", "mountpoint", "url", "ca_pem", "secret"];

/// Invitation (`serde(deny_unknown_fields)`, identité, secret, empreinte canonique) et reçu
/// `claimed` de l'inscription automatique.
pub fn enroll<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xE4_011);
    for _ in 0..5000 {
        let mut m = serde_json::Map::new();
        for f in INV_FIELDS {
            if g.chance(29, 30) {
                let v = match (f, g.below(6)) {
                    (_, 0) => gen::valeur(&mut g, 2),
                    ("secret", _) => { let n = *g.pick(&[32usize, 32, 31]); json!(b64_piece(&mut g, n)) }
                    ("url", _) => json!(*g.pick(&["https://hub.exemple.fr:8443", "http://127.0.0.1:9", "https://h/x", "https://[::1]:8443/"])),
                    ("id" | "station_id" | "pipeline", 1) => json!(gen::chaine(&mut g, 6)),
                    ("id" | "station_id" | "pipeline", 2) => json!("x".repeat(*g.pick(&[80usize, 81]))),
                    _ => json!(*g.pick(&["inv-1", "st_2", "a", "EXA"])),
                };
                m.insert(f.to_string(), v);
            }
        }
        if g.chance(1, 15) {
            m.insert(gen::chaine(&mut g, 4), json!(1));
        }
        let text = if g.chance(1, 10) { String::from_utf8_lossy(&gen::texte_json(&mut g)).into_owned() } else if g.chance(1, 2) { serde_json::to_string_pretty(&Value::Object(m)).unwrap_or_default() } else { Value::Object(m).to_string() };
        let mut i = W::new();
        i.x(text.as_bytes());
        let mut o = W::new();
        match serde_json::from_str::<station_core::enrollment::Invitation>(&text) {
            Err(_) => {
                o.t(0);
            }
            Ok(inv) => {
                let id_ok = identifier(&inv.id) && identifier(&inv.station_id) && identifier(&inv.pipeline);
                let secret_ok = B64.decode(&inv.secret).map(|b| b.len() == 32).ok();
                let hash = digest(station_core::update::canonical(&serde_json::to_value(&inv).expect("valeur")).as_bytes());
                o.t(1).b(id_ok).ob(secret_ok).x(hash.as_bytes());
            }
        }
        c.case("sa_invitation", &i, &o);
    }
    for _ in 0..4000 {
        let (iid, sid, mp, ca) = ("inv-1", "st-1", "EXA", "-----BEGIN CERTIFICATE-----\nX\n-----END CERTIFICATE-----\n");
        let mut r = json!({});
        for (k, v) in [("state", json!("claimed")), ("station_id", json!(sid)), ("invitation_id", json!(iid))] {
            if g.chance(14, 15) {
                r[k] = if g.chance(1, 20) { json!("autre") } else { v };
            }
        }
        if g.chance(14, 15) {
            let mut h = json!({});
            if g.chance(14, 15) {
                h["mountpoint"] = json!(if g.chance(1, 15) { "X" } else { mp });
            }
            if g.chance(14, 15) {
                h["ca_pem"] = json!(if g.chance(1, 15) { "Y" } else { ca });
            }
            if g.chance(14, 15) {
                h["update_signing_key"] = match g.below(5) {
                    0 => json!(pub_of(&mut g)),
                    1 => json!(B64.encode(g.bytes(32))),
                    2 => json!(B64.encode(g.bytes(39))),
                    _ => json!(format!("ed25519:{}", B64.encode(g.bytes(32)))),
                };
            }
            if g.chance(14, 15) {
                h["token"] = json!(token_of(&mut g));
            }
            if g.chance(1, 4) {
                h["extra"] = gen::valeur(&mut g, 2);
            }
            r["hub"] = h;
        }
        if g.chance(1, 10) {
            r = gen::valeur(&mut g, 0);
        }
        // le reçu est relu de son texte, comme la réponse du hub (nombres de serde_json)
        let r: Value = serde_json::from_str(&r.to_string()).expect("relu");
        let mut i = W::new();
        i.x(r.to_string().as_bytes()).x(iid.as_bytes()).x(sid.as_bytes()).x(mp.as_bytes()).x(ca.as_bytes());
        // recopie des contrôles de `enrollment::run` sur le reçu
        let res = (|| -> Result<Value, &'static str> {
            if !(r["state"] == "claimed" && r["station_id"] == sid && r["invitation_id"] == iid) {
                return Err("identité de reçu invalide");
            }
            let b = r["hub"].clone();
            if !(b["mountpoint"] == mp && b["ca_pem"] == ca) {
                return Err("autorité ou point de montage modifié");
            }
            if !b["update_signing_key"].as_str().is_some_and(station_core::update::public_key_valid) {
                return Err("clé de publication invalide");
            }
            if !b["token"].as_str().is_some_and(|t| t.starts_with("st1.") && t.len() <= 4096 && !t.contains(char::is_whitespace)) {
                return Err("jeton invalide");
            }
            Ok(b)
        })();
        let mut o = W::new();
        match res {
            Ok(b) => o.t(1).x(b.to_string().as_bytes()),
            Err(e) => o.t(0).x(e.as_bytes()),
        };
        c.case("sa_claim", &i, &o);
    }
}

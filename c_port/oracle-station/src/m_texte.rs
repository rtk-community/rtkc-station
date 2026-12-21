//! diag/redact.rs (+ system::redact), reports.rs (partie pure).

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;

use serde_json::Value;

/// Copie à l'identique de `diag::redact::secret_name` (privée).
const SECRET_NAMES: [&str; 12] =
    ["password", "passwd", "pwd", "pass", "token", "secret", "api_key", "apikey", "auth", "community", "cookie", "credential"];
fn secret_name(name: &str) -> bool {
    let n = name.to_ascii_lowercase();
    let n = n.trim_matches(|c: char| c == '"' || c == '\'');
    SECRET_NAMES.iter().any(|s| {
        n == *s
            || n.ends_with(&format!("_{s}"))
            || n.ends_with(&format!("-{s}"))
            || n.starts_with(&format!("{s}_"))
            || (s.len() > 4 && n.contains(s))
    })
}

const MOTS: [&str; 60] = [
    "password=", "Password=", "passwd:", "pwd=", "pass=", "token:", "TOKEN=", "\"token\":\"", "'secret': '",
    "smtp_password: \"", "api_key=", "apikey:", "auth=", "auth_required=", "community=", "cookie:",
    "credential=", "x-token=", "token_file=", "authority=", "Authorization: ", "authorization:",
    "Basic ", "basic", "Bearer ", "bearer", "YmFzZTpzZWNyZXQ=", "abc123", "abcdefghijkl", "•••",
    "ntrip://base:Tr3sS3cret@caster.example:2101/MP", "https://u:p@hub", "http://exemple.fr/a@b",
    "ntrip://user@host", "://", "@", ":", "=", "\"", "'", ",", ";", "&", "}", ")", " ", "  ", "\t", "\n",
    "ABCDE-FGHJK", "NBV83-8TTQN", "BAS1A-B0001", "XABCDE-FGHJK", "abcde-fghjk", "é", "\u{3000}",
    "st1.abc", "rv1.x", "$GPGGA,123", "$GPGéA",
];

pub fn phrase(g: &mut Rng) -> String {
    let n = g.below(14);
    let mut s = String::new();
    for _ in 0..n {
        if g.chance(1, 4) {
            s.push_str(&gen::chaine(g, 6));
        } else {
            s.push_str(g.pick(&MOTS));
        }
    }
    s
}

fn cles(g: &mut Rng) -> String {
    match g.below(4) {
        0 => gen::chaine(g, 6),
        1 => (*g.pick(&SECRET_NAMES)).to_string(),
        _ => (*g.pick(&[
            "hub", "url", "token_file", "enabled", "notify", "smtp_password", "webhook_url", "pipeline", "outputs",
            "host", "password_file", "user", "snmp", "community", "auth_required", "\"pass\"", "my-token", "Secret",
            "tokens", "passage", "authorization",
        ]))
        .to_string(),
    }
}

fn config(g: &mut Rng, prof: u32) -> Value {
    match if prof > 3 { g.below(4) } else { g.below(7) } {
        0 => Value::String(phrase(g)),
        1 => gen::valeur(g, 3),
        2 => Value::Bool(g.chance(1, 2)),
        3 => Value::Null,
        4 | 5 => {
            let mut m = serde_json::Map::new();
            for _ in 0..g.below(6) {
                m.insert(cles(g), config(g, prof + 1));
            }
            Value::Object(m)
        }
        _ => Value::Array((0..g.below(4)).map(|_| config(g, prof + 1)).collect()),
    }
}

pub fn redact<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5EC_4E7);
    let essais = [
        "connexion ntrip://base:Tr3sS3cret@caster.example:2101/MP",
        "password=abc123 suite",
        "smtp_password: \"x y z\" fin",
        r#"{"token":"eyJhbGciOi","user":"moi"}"#,
        "Authorization: Basic YmFzZTpzZWNyZXQ=",
        "Bearer abcdefghijkl",
        "code ABCDE-FGHJK",
        "caster caster.example:2101 relié, 12 satellites, key=temp",
        "http://exemple.fr/a@b",
        "é password=é suite",
        "code d'action : NBV83-8TTQN — fichier secrets/action-code",
        "assistant — code ABCDE-FGHJK",
        "BAS1A-B0001",
        "XABCDE-FGHJK",
        "abcde-fghjk é",
        "é ABCDE-FGHJK.",
    ];
    for k in 0..30000 {
        let s = if k < essais.len() { essais[k].to_string() } else { phrase(&mut g) };
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        o.x(station_core::system::redact(&s).as_bytes());
        o.x(station_core::diag::redact::text(&s).as_bytes());
        c.case("st_redact_text", &i, &o);
    }
    for _ in 0..6000 {
        let s = if g.chance(1, 2) { cles(&mut g) } else { phrase(&mut g) };
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        o.b(secret_name(&s));
        c.case("st_redact_secret_name", &i, &o);
    }
    let essai = serde_json::json!({
        "hub": {"url": "https://u:p@hub.example", "token_file": "/etc/x", "enabled": true},
        "notify": {"smtp_password": "abc", "webhook_url": "https://hooks/x?token=zz"},
        "pipeline": [{"outputs": [{"host": "caster.example", "password_file": "(fichier)", "user": "base"}]}],
        "snmp": {"community": "public"},
        "auth_required": true
    });
    for k in 0..6000 {
        let v0 = if k == 0 { essai.clone() } else { config(&mut g, 0) };
        // Relue depuis le texte donné au C (la lecture des flottants de serde_json n'est pas
        // exacte : la valeur d'origine peut différer d'un ulp).
        let t = serde_json::to_string(&v0).unwrap();
        let mut v: Value = serde_json::from_str(&t).unwrap();
        let mut i = W::new();
        i.x(t.as_bytes());
        station_core::diag::redact::json(&mut v);
        let mut o = W::new();
        o.x(serde_json::to_string(&v).unwrap().as_bytes());
        c.case("st_redact_json", &i, &o);
    }
}

pub fn reports<O: Write>(c: &mut Corpus<O>) {
    use station_core::reports::{body, fingerprint, scrub, HourFilter, Report};
    let mut g = Rng(0x4E9_0475);
    let essais = [
        "connexion refusée token=st1.abcdef sur https://hub",
        "password=xyz user=moi",
        "Authorization: Bearer abc.def",
        "erreur ntrip://u:p@caster:2101/MP",
        "url (https://user:pw@host/path) fin",
        "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47",
        "$GPGGé,1",
        "token: abc",
        "token:",
        "password= x",
        "Basic Basic abc",
    ];
    for k in 0..30000 {
        let s = if k < essais.len() {
            essais[k].to_string()
        } else if k % 50 == 0 {
            let mut t = String::new();
            for _ in 0..g.range_i(300, 900) {
                t.push_str(g.pick(&["é ", "ab ", "😀", "x"]));
            }
            t
        } else {
            phrase(&mut g)
        };
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        o.x(scrub(&s).as_bytes());
        c.case("st_reports_scrub", &i, &o);
    }
    for _ in 0..6000 {
        let code = gen::chaine(&mut g, 6);
        let msg = match g.below(3) {
            0 => phrase(&mut g),
            1 => format!("{} 12 a 3.5 0x1f {}", gen::chaine(&mut g, 3), g.next()),
            _ => gen::chaine(&mut g, 10),
        };
        let mut i = W::new();
        i.x(code.as_bytes()).x(msg.as_bytes());
        let mut o = W::new();
        o.x(fingerprint(&code, &msg).as_bytes());
        c.case("st_reports_fingerprint", &i, &o);
    }
    for _ in 0..3000 {
        let mut f = HourFilter::default();
        let n = g.range_i(1, 80);
        let mut i = W::new();
        let mut o = W::new();
        i.t(n);
        let mut t: i64 = *g.pick(&[0, -1, 3_599_999, 1_700_000_000_000, -3_600_001, i64::MIN, i64::MAX - 10]);
        for _ in 0..n {
            t = t.saturating_add(*g.pick(&[0, 1, 60_000, 1_800_000, 3_600_000, -3_600_000]));
            let m = g.range_i(1, 50) as u64;
            let fp = format!("c|{}", g.below(m));
            i.t(t).x(fp.as_bytes());
            o.b(f.admit(t, &fp));
        }
        c.case("st_reports_hour_filter", &i, &o);
    }
    for _ in 0..2000 {
        let r = Report {
            level: *g.pick(&["error", "warning"]),
            code: gen::chaine(&mut g, 8),
            message: phrase(&mut g),
        };
        let sw = (*g.pick(&["station", "station-master", "é"])).to_string();
        let mut v = body(&r, &sw);
        // Identifiant et instant tirés : remplacés par ceux donnés au C.
        let id = format!("{:032x}", g.next());
        let when = format!("2026-11-{:02}T00:00:00.000Z", g.range_i(1, 30));
        v["report_id"] = Value::String(id.clone());
        v["occurred_at_utc"] = Value::String(when.clone());
        let mut i = W::new();
        i.x(r.level.as_bytes()).x(r.code.as_bytes()).x(r.message.as_bytes()).x(sw.as_bytes()).x(id.as_bytes()).x(when.as_bytes());
        let mut o = W::new();
        o.x(serde_json::to_string(&v).unwrap().as_bytes());
        c.case("st_reports_body", &i, &o);
    }
}

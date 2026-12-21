//! notify.rs, partie pure : `parse_smtp`, `check_url`, `NotifyConfig::validate`, `channels`,
//! `email_sender` ; et, recopiées à l'identique (privées en Rust), `rank`/`admit` (niveau,
//! résolutions, silence par clé, instants en ms), `texts` (titre et corps) et la ligne du journal
//! (`journal` sans l'écriture : bornes et JSON, date injectée).

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use serde_json::json;
use std::collections::HashMap;
use std::io::Write;
use std::path::PathBuf;
use station_core::notify::{check_url, parse_smtp, Note, NotifyConfig, SmtpTls};

fn rank(level: &str) -> u8 {
    match level {
        "critical" => 3,
        "warning" => 2,
        "info" => 1,
        _ => 0,
    }
}

/// Copie de `notify::admit` (instants en ms).
fn admit(cfg: &NotifyConfig, last: &mut HashMap<String, u64>, n: &Note, now: u64) -> bool {
    if n.event == "test" {
        return true;
    }
    if rank(&n.level) < rank(&cfg.min_level) {
        return false;
    }
    if n.event == "resolved" && !cfg.resolved {
        return false;
    }
    let key = format!("{}:{}", n.key, n.event == "resolved");
    if cfg.quiet_s > 0 {
        if let Some(t) = last.get(&key) {
            if now.saturating_sub(*t) < cfg.quiet_s * 1000 {
                return false;
            }
        }
    }
    last.insert(key, now);
    true
}

/// Copie de `notify::texts`.
fn texts(station: &str, n: &Note) -> (String, String) {
    let tag = match (n.event.as_str(), n.level.as_str()) {
        ("resolved", _) => "résolu",
        ("test", _) => "essai",
        (_, "critical") => "CRITIQUE",
        (_, "warning") => "attention",
        _ => "info",
    };
    (format!("Station de RTK Community {station}"), format!("[{tag}] {}", n.message))
}

const JOURNAL_LINE_MAX: usize = 16 * 1024;

/// Copie de la partie pure de `notify::journal` : ligne écrite, ou l'erreur.
fn journal_line(at: &str, n: &Note, errs: &[String]) -> Result<Vec<u8>, String> {
    if n.message.len() + n.event.len() + n.key.len() + n.level.len() + errs.iter().map(String::len).sum::<usize>()
        > JOURNAL_LINE_MAX
    {
        return Err("journal des notifications : entrée trop longue".into());
    }
    let mut line = serde_json::to_vec(&json!({
        "at_utc": at, "event": n.event, "key": n.key, "level": n.level,
        "message": n.message, "ok": errs.is_empty(), "errors": errs,
    }))
    .unwrap();
    line.push(b'\n');
    if line.len() > JOURNAL_LINE_MAX {
        return Err("journal des notifications : entrée trop longue".into());
    }
    Ok(line)
}

fn opt(g: &mut Rng, v: &[&str]) -> Option<String> {
    g.chance(1, 2).then(|| if g.chance(1, 5) { gen::chaine(g, 10) } else { (*g.pick(v)).to_string() })
}

const SMTP: [&str; 22] = [
    "smtps://smtp.example.org:465", "smtp://smtp.example.org:587", "smtp://127.0.0.1:25", "smtp://localhost",
    "smtp://[::1]:25", "smtps://[2001:db8::1]:465", "smtp://user@host:587", "smtp://host/x", "smtp://host:0",
    "smtp://host:65536", "smtp://host:abc", "smtp://", "smtps:///", "http://host", "smtp://host:587/",
    "smtp://host :587", "smtp://h\u{a0}x", "SMTP://host", "smtp://host:+25", "smtp://a:b:25", "smtp://host:",
    "smtp://[::1]",
];
const URLS: [&str; 16] = [
    "https://ntfy.sh/ma-station", "https://ntfy.sh", "https://ntfy.sh/", "http://192.168.1.10/alertes/x",
    "https://u:p@ntfy.sh/a", "ftp://x/y", "https:///x", "https://ntfy.sh/a b", "https://hook.example/x",
    "http://", "https://h/\u{3000}", "HTTPS://ntfy.sh/x", "https://a/b/c/", "https://a//", "http://h:80/t/u", "https://@/x",
];
const ADRESSES: [&str; 12] = [
    "moi@example.org", "a@b.c", "x@.fr", "@d.fr", "a@bfr", " moi@example.org ", "a b@c.d", "a@b.c,d@e.f",
    "a@b.c, d@e.f, g@h.i", "a@b.c,d@e.f,g@h.i,j@k.l", "", ",",
];

pub fn notify<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x0_70_7F);
    for _ in 0..4000 {
        let u = if g.chance(1, 4) { gen::chaine(&mut g, 12) } else { (*g.pick(&SMTP)).to_string() };
        let mut i = W::new();
        i.x(u.as_bytes());
        let mut o = W::new();
        match parse_smtp(&u) {
            Ok((t, h, p)) => o.t(1).t(match t {
                SmtpTls::Implicit => 0,
                SmtpTls::StartTls => 1,
                SmtpTls::Local => 2,
            })
            .x(h.as_bytes())
            .t(p),
            Err(e) => o.t(0).x(format!("{e:#}").as_bytes()),
        };
        c.case("st_ntf_smtp", &i, &o);
    }
    for _ in 0..3000 {
        let u = if g.chance(1, 4) { gen::chaine(&mut g, 12) } else { (*g.pick(&URLS)).to_string() };
        let what = *g.pick(&["ntfy", "webhook", "é"]);
        let mut i = W::new();
        i.x(what.as_bytes()).x(u.as_bytes());
        let mut o = W::new();
        match check_url(what, &u) {
            Ok(()) => o.t(1),
            Err(e) => o.t(0).x(format!("{e:#}").as_bytes()),
        };
        c.case("st_ntf_url", &i, &o);
    }
    for _ in 0..8000 {
        let cfg = NotifyConfig {
            ntfy: opt(&mut g, &URLS),
            ntfy_token_file: g.chance(1, 4).then(|| PathBuf::from("secrets/ntfy")),
            webhook: opt(&mut g, &URLS),
            webhook_token_file: g.chance(1, 4).then(|| PathBuf::from("secrets/hook")),
            telegram_chat_id: opt(&mut g, &["123456", "-100200300", "", "12a", "-", "--5", "٣"]),
            telegram_token_file: g.chance(1, 2).then(|| PathBuf::from("secrets/tg")),
            email_to: opt(&mut g, &ADRESSES),
            email_smtp: opt(&mut g, &SMTP),
            email_user: opt(&mut g, &["moi@example.org", "compte", "a@b"]),
            email_password_file: g.chance(1, 3).then(|| PathBuf::from("secrets/smtp")),
            email_from: opt(&mut g, &ADRESSES),
            min_level: (*g.pick(&["info", "warning", "critical", "debug", "Warning"])).to_string(),
            quiet_s: *g.pick(&[0, 300, 86_400, 86_401, u64::MAX]),
            resolved: g.chance(1, 2),
        };
        let mut i = W::new();
        for s in [&cfg.ntfy, &cfg.webhook, &cfg.telegram_chat_id, &cfg.email_to, &cfg.email_smtp, &cfg.email_user, &cfg.email_from] {
            match s {
                Some(s) => i.x(s.as_bytes()),
                None => i.none(),
            };
        }
        i.b(cfg.ntfy_token_file.is_some()).b(cfg.webhook_token_file.is_some()).b(cfg.telegram_token_file.is_some());
        i.b(cfg.email_password_file.is_some()).x(cfg.min_level.as_bytes()).t(cfg.quiet_s).b(cfg.resolved);
        let mut o = W::new();
        o.t(cfg.channels());
        match cfg.email_sender() {
            Some(s) => o.x(s.as_bytes()),
            None => o.none(),
        };
        match cfg.validate() {
            Ok(()) => o.t(1),
            Err(e) => o.t(0).x(format!("{e:#}").as_bytes()),
        };
        c.case("st_ntf_validate", &i, &o);
    }
    // Admission (niveau, résolutions, silence) et textes.
    for _ in 0..3000 {
        let cfg = NotifyConfig {
            min_level: (*g.pick(&["info", "warning", "critical", "x"])).to_string(),
            quiet_s: *g.pick(&[0, 1, 5, 300]),
            resolved: g.chance(1, 2),
            ..Default::default()
        };
        let station = (*g.pick(&["Base", "é «x»", ""])).to_string();
        let mut i = W::new();
        i.x(cfg.min_level.as_bytes()).t(cfg.quiet_s).b(cfg.resolved).x(station.as_bytes());
        let n = g.below(20) + 1;
        i.t(n);
        let mut o = W::new();
        let mut last = HashMap::new();
        let mut t = 0u64;
        for _ in 0..n {
            t += *g.pick(&[0, 100, 999, 1000, 4999, 5000, 300_000, 299_999]);
            let note = Note {
                event: (*g.pick(&["raised", "changed", "resolved", "test", "start", "restart"])).to_string(),
                key: (*g.pick(&["temp", "disk", "input:base", "x"])).to_string(),
                level: (*g.pick(&["info", "warning", "critical", "", "debug"])).to_string(),
                message: gen::chaine(&mut g, 12),
                at_utc: "2026-11-21T08:00:00Z".into(),
            };
            i.t(t).x(note.event.as_bytes()).x(note.key.as_bytes()).x(note.level.as_bytes()).x(note.message.as_bytes());
            o.b(admit(&cfg, &mut last, &note, t));
            let (a, b) = texts(&station, &note);
            o.x(a.as_bytes()).x(b.as_bytes());
            let errs: Vec<String> = (0..g.below(3)).map(|_| gen::chaine(&mut g, 8)).collect();
            let big = g.chance(1, 20);
            let mut note2 = note.clone();
            if big {
                note2.message = "x".repeat(16 * 1024 - g.below(120) as usize);
            }
            i.b(big).t(errs.len());
            if big {
                i.t(note2.message.len());
            }
            for e in &errs {
                i.x(e.as_bytes());
            }
            match journal_line(&note2.at_utc, &note2, &errs) {
                Ok(l) => o.x(&l),
                Err(e) => o.none().x(e.as_bytes()),
            };
        }
        c.case("st_ntf_admit", &i, &o);
    }
}

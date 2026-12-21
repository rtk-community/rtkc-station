//! etats.rs (journal des états, sur un vrai dossier temporaire) et lifecycle.rs (`Run` et
//! `classify` privés, recopiés à l'identique ; `fmt_ms` public).

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;

use serde::{Deserialize, Serialize};

const SUJETS: [&str; 4] = ["hub", "ssr", "securite", "é"];
const NIVEAUX: [&str; 5] = ["good", "info", "warn", "crit", ""];

fn dossier(k: usize) -> std::path::PathBuf {
    let d = std::path::PathBuf::from(format!("/tmp/essai-0/station-oracle-etats-{}-{k}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).unwrap();
    d
}

pub fn etats<O: Write>(c: &mut Corpus<O>) {
    use station_core::etats::{hub_meaning, read, record, record_brief, record_event, record_since};
    let mut g = Rng(0xE7A7);
    for k in 0..600 {
        let base = dossier(k);
        let file = base.join("journal-etats.jsonl");
        let mut i = W::new();
        let mut o = W::new();
        // Contenu initial : rien, lignes JSON, lignes illisibles, hors UTF-8, plus de 500 lignes.
        let init: Option<Vec<u8>> = match g.below(6) {
            0 => None,
            1 => Some(b"\xff\xfe pas utf8\n".to_vec()),
            2 => Some((0..g.range_i(490, 520)).map(|n| format!("{{\"subject\":\"hub\",\"level\":\"warn\",\"n\":{n}}}\n")).collect::<String>().into_bytes()),
            3 => Some(format!("{{\"subject\":\"{}\",\"level\":\"{}\"}}\nnimporte\n\r\n{{}}\n{{\"subject\":\"hub\",\"level\":3}}", g.pick(&SUJETS), g.pick(&NIVEAUX)).into_bytes()),
            _ => Some(format!("{{\"subject\":\"hub\",\"level\":\"crit\"}}\n{{\"subject\":\"ssr\",\"level\":\"good\"}}\r\n").into_bytes()),
        };
        match &init {
            Some(b) => {
                std::fs::write(&file, b).unwrap();
                i.x(b);
            }
            None => {
                i.none();
            }
        }
        let n = g.range_i(1, 30);
        i.t(n);
        for _ in 0..n {
            let s = *g.pick(&SUJETS);
            let lv = *g.pick(&NIVEAUX);
            let title = gen::chaine(&mut g, 6);
            let reason = if g.chance(1, 8) { "é".repeat(g.range_i(390, 410) as usize) } else { gen::chaine(&mut g, 10) };
            let cause = gen::chaine(&mut g, 6);
            let todo = gen::chaine(&mut g, 6);
            let link: Option<String> = if g.chance(1, 2) { Some(gen::chaine(&mut g, 4)) } else { None };
            // Instants autour de maintenant, et aux bornes de l'horodatage (clé absente ou nulle).
            const BORNES: [i64; 8] = [i64::MIN, i64::MAX, -8_334_601_228_800_001, -8_334_601_228_800_000, 8_210_266_876_799_999, 8_210_266_876_800_000, -1, 0];
            let mut instant = |g: &mut Rng| if g.chance(1, 5) { *g.pick(&BORNES) } else { 1_796_175_102_000 + g.range_i(-10_000_000, 10_000_000) };
            match g.below(8) {
                2 => {
                    let since: Option<i64> = if g.chance(1, 4) { None } else { Some(instant(&mut g)) };
                    let r = record_since(&base, s, lv, &title, &reason, &cause, &todo, link.as_deref(), since);
                    let (ms, at) = if r {
                        let last: serde_json::Value = serde_json::from_str(std::fs::read_to_string(&file).unwrap().lines().last().unwrap()).unwrap();
                        let id = last["id"].as_str().unwrap().to_string();
                        (id.rsplit('-').next().unwrap().parse::<i64>().unwrap(), last["at_utc"].as_str().unwrap().to_string())
                    } else {
                        (0, String::new())
                    };
                    i.t(3).x(s.as_bytes()).x(lv.as_bytes()).x(title.as_bytes()).x(reason.as_bytes()).x(cause.as_bytes()).x(todo.as_bytes());
                    match &link {
                        Some(l) => i.x(l.as_bytes()),
                        None => i.none(),
                    };
                    i.t(ms).x(at.as_bytes());
                    match since {
                        Some(v) => i.t(v),
                        None => i.none(),
                    };
                    o.b(r);
                }
                3 => {
                    let (since, now) = (instant(&mut g), instant(&mut g));
                    let r = record_brief(&base, s, &title, &reason, &cause, since, now);
                    i.t(4).x(s.as_bytes()).x(lv.as_bytes()).x(title.as_bytes()).x(reason.as_bytes()).x(cause.as_bytes()).x(todo.as_bytes());
                    i.t(since).t(now);
                    o.b(r);
                }
                0 => {
                    let m = g.below(600) as usize;
                    i.t(2).t(m);
                    o.x(serde_json::to_string(&read(&base, m)).unwrap().as_bytes());
                }
                1 => {
                    record_event(&base, s, lv, &title, &reason, &cause, &todo);
                    let last: serde_json::Value = std::fs::read_to_string(&file).ok().and_then(|t| t.lines().last().and_then(|l| serde_json::from_str(l).ok())).unwrap_or_default();
                    let id = last["id"].as_str().unwrap_or("x-0").to_string();
                    let ms: i64 = id.rsplit('-').next().unwrap().parse().unwrap_or(0);
                    i.t(1).x(s.as_bytes()).x(lv.as_bytes()).x(title.as_bytes()).x(reason.as_bytes()).x(cause.as_bytes()).x(todo.as_bytes());
                    i.t(ms).x(last["at_utc"].as_str().unwrap_or("").as_bytes());
                }
                _ => {
                    let r = record(&base, s, lv, &title, &reason, &cause, &todo, link.as_deref());
                    let (ms, at) = if r {
                        let last: serde_json::Value = serde_json::from_str(std::fs::read_to_string(&file).unwrap().lines().last().unwrap()).unwrap();
                        let id = last["id"].as_str().unwrap().to_string();
                        (id.rsplit('-').next().unwrap().parse::<i64>().unwrap(), last["at_utc"].as_str().unwrap().to_string())
                    } else {
                        (0, String::new())
                    };
                    i.t(0).x(s.as_bytes()).x(lv.as_bytes()).x(title.as_bytes()).x(reason.as_bytes()).x(cause.as_bytes()).x(todo.as_bytes());
                    match &link {
                        Some(l) => i.x(l.as_bytes()),
                        None => i.none(),
                    };
                    i.t(ms).x(at.as_bytes());
                    o.b(r);
                }
            }
        }
        o.x(&std::fs::read(&file).unwrap_or_default());
        c.case("st_etats", &i, &o);
        let _ = std::fs::remove_dir_all(&base);
    }
    for _ in 0..3000 {
        let states: Vec<&str> = (0..g.below(4)).map(|_| *g.pick(&["ok", "refused", "error", "retry", "connecting", ""])).collect();
        let err: Option<String> = match g.below(4) {
            0 => None,
            1 => Some((*g.pick(&["Certificat invalide", "réseau INJOIGNABLE", "Network down", "operation TIMED OUT", "RÉSEAU coupé", "ΣΑΣ", "network : error sending request", "503 unavailable : service momentanément indisponible"])).to_string()),
            _ => Some(gen::chaine(&mut g, 8)),
        };
        let network: Option<bool> = *g.pick(&[None, Some(true), Some(false)]);
        let mut i = W::new();
        i.t(states.len());
        for s in &states {
            i.x(s.as_bytes());
        }
        match &err {
            Some(e) => i.x(e.as_bytes()),
            None => i.none(),
        };
        match network {
            Some(v) => i.b(v),
            None => i.none(),
        };
        let mut o = W::new();
        match hub_meaning(&states, err.as_deref(), network) {
            Some((l, t, c2, td, lk)) => {
                o.t(l).x(t.as_bytes()).x(c2.as_bytes()).x(td.as_bytes()).x(lk.as_bytes());
            }
            None => {
                o.none();
            }
        }
        c.case("st_hub_meaning", &i, &o);
    }
}

/// Copie à l'identique de `lifecycle::Run` (privé).
#[derive(Debug, Clone, Default, Serialize, Deserialize, PartialEq)]
struct Run {
    version: String,
    started_ms: i64,
    #[serde(default)]
    exit_ms: Option<i64>,
    #[serde(default)]
    exit_cause: Option<String>,
}

/// Copie de `lifecycle::LastRestart` (public, mais `classify` est privée).
#[derive(Debug, Clone, Serialize, PartialEq)]
struct LastRestart {
    kind: &'static str,
    cause: String,
    previous_exit_ms: Option<i64>,
    previous_version: Option<String>,
}

/// Copie à l'identique de `lifecycle::classify` (privée).
fn classify(prev: Option<&Run>, version: &str, boot_ms: Option<i64>) -> LastRestart {
    let Some(p) = prev else {
        return LastRestart { kind: "first_start", cause: "premier démarrage enregistré".into(), previous_exit_ms: None, previous_version: None };
    };
    let machine = boot_ms.is_some_and(|b| b > p.started_ms);
    let (kind, cause) = if p.version != version {
        ("update", format!("mise à jour ({} → {version})", p.version))
    } else if let Some(c) = &p.exit_cause {
        ("requested", c.clone())
    } else if machine {
        ("machine_reboot", "la machine a redémarré (coupure de courant, redémarrage demandé ou chien de garde)".into())
    } else {
        ("unexpected", "arrêt sans message du programme : arrêt du service, plantage ou chien de garde".into())
    };
    LastRestart { kind, cause, previous_exit_ms: p.exit_ms, previous_version: Some(p.version.clone()) }
}

/// Copie de `machine_boot_ms` sur un texte donné.
fn boot_ms(s: &str) -> Option<i64> {
    s.lines().find_map(|l| l.strip_prefix("btime ")).and_then(|v| v.trim().parse::<i64>().ok()).map(|s| s.wrapping_mul(1000))
}

pub fn lifecycle<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x11FE);
    for k in 0..6000 {
        let t: String = match g.below(6) {
            0 => {
                let r = Run {
                    version: (*g.pick(&["0.1.0", "0.0.9", "é"])).into(),
                    started_ms: g.next() as i64 >> g.below(64),
                    exit_ms: if g.chance(1, 2) { Some(g.next() as i64) } else { None },
                    exit_cause: if g.chance(1, 2) { Some(gen::chaine(&mut g, 8)) } else { None },
                };
                if g.chance(1, 2) { serde_json::to_string_pretty(&r).unwrap() } else { serde_json::to_string(&r).unwrap() }
            }
            1 => (*g.pick(&[
                r#"{"version":"0.1.0","started_ms":5}"#,
                r#"{"version":"0.1.0","started_ms":5,"version":"x"}"#,
                r#"{"version":"0.1.0","started_ms":5,"autre":1,"autre":2}"#,
                r#"{"version":"0.1.0","started_ms":5.0}"#,
                r#"{"version":"0.1.0","started_ms":9223372036854775808}"#,
                r#"{"version":"0.1.0","started_ms":-9223372036854775808,"exit_ms":null,"exit_cause":null}"#,
                r#"{"version":1,"started_ms":5}"#,
                r#"{"started_ms":5}"#,
                r#"["0.1.0",5]"#,
                r#"["0.1.0",5,7,"c"]"#,
                r#"["0.1.0",5,7,"c",1]"#,
                r#"["0.1.0"]"#,
                r#"[]"#,
                r#"{"version":"0.1.0","started_ms":5,"exit_ms":"x"}"#,
                r#"{"version":"0.1.0","started_ms":5,"exit_cause":3}"#,
                "null",
                "",
            ]))
            .to_string(),
            _ => String::from_utf8_lossy(&crate::gen::texte_json(&mut g)).into_owned(),
        };
        let prev: Option<Run> = serde_json::from_slice(t.as_bytes()).ok();
        let version = *g.pick(&["0.1.0", "0.1.1"]);
        let boot = match g.below(3) {
            0 => None,
            _ => Some(prev.as_ref().map(|p| p.started_ms).unwrap_or(0).saturating_add(g.range_i(-5, 5))),
        };
        let mut i = W::new();
        i.x(t.as_bytes()).x(version.as_bytes()).ou(boot.map(|b| b as u64));
        let mut o = W::new();
        match &prev {
            Some(p) => o.x(&serde_json::to_vec_pretty(p).unwrap()),
            None => o.none(),
        };
        let l = classify(prev.as_ref(), version, boot);
        o.x(serde_json::to_string(&serde_json::json!(l)).unwrap().as_bytes());
        let _ = k;
        c.case("st_lifecycle", &i, &o);
    }
    for _ in 0..3000 {
        let ms: i64 = match g.below(5) {
            0 => *g.pick(&[0, -1, 1, i64::MIN, i64::MAX, 253402300799999, 253402300800000, -62135596800000, -62135596800001, 8210266876799999, 8210266876800000, -8334601228800000, -8334601228800001]),
            1 => g.next() as i64,
            _ => g.range_i(0, 4_102_444_800_000),
        };
        let mut i = W::new();
        i.t(ms);
        let mut o = W::new();
        o.x(station_core::lifecycle::fmt_ms(ms).as_bytes());
        c.case("st_fmt_ms", &i, &o);
    }
    for _ in 0..1000 {
        let t = match g.below(4) {
            0 => format!("cpu 1 2 3\nbtime {}\nprocesses 5\n", g.next() as i64 >> g.below(64)),
            1 => format!("btime  {} \r\n", g.range_i(-5, 5)),
            2 => format!("btime\nbtime x\nbtime 7\n"),
            _ => gen::chaine(&mut g, 10),
        };
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        o.ou(boot_ms(&t).map(|b| b as u64));
        c.case("st_boot_ms", &i, &o);
    }
}

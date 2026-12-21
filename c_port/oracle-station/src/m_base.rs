//! JSON (serde_json::Value), backoff.rs, capacity.rs.

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;
use std::time::Duration;

use serde_json::Value;
use station_core::backoff::{Backoff, Cause};
use station_core::capacity::{evaluate, Inputs};

fn sortie_json(o: &mut W, r: Result<Value, serde_json::Error>) {
    match r {
        Ok(v) => {
            o.x(serde_json::to_string(&v).unwrap().as_bytes());
            o.x(serde_json::to_string_pretty(&v).unwrap().as_bytes());
        }
        Err(_) => {
            o.t("E");
        }
    }
}

pub fn json<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x150_0001);
    for _ in 0..20000 {
        let t = gen::texte_json(&mut g);
        let mut i = W::new();
        i.x(&t);
        let mut o = W::new();
        sortie_json(&mut o, serde_json::from_slice::<Value>(&t));
        c.case("sj_parse", &i, &o);
    }
    for _ in 0..20000 {
        let t = gen::texte_nombre(&mut g);
        // Nombre seul, puis dans un tableau (fin de nombre suivie d'un séparateur).
        for txt in [t.clone(), format!("[{t},1]"), format!(" {t} ")] {
            let mut i = W::new();
            i.x(txt.as_bytes());
            let mut o = W::new();
            sortie_json(&mut o, serde_json::from_slice::<Value>(txt.as_bytes()));
            c.case("sj_parse", &i, &o);
        }
    }
    // Profondeur : 126 à 130 tableaux ou objets imbriqués.
    for d in 120..=130usize {
        for obj in [false, true] {
            let mut t = String::new();
            for _ in 0..d {
                t.push_str(if obj { "{\"a\":" } else { "[" });
            }
            t.push('1');
            for _ in 0..d {
                t.push(if obj { '}' } else { ']' });
            }
            let mut i = W::new();
            i.x(t.as_bytes());
            let mut o = W::new();
            sortie_json(&mut o, serde_json::from_slice::<Value>(t.as_bytes()));
            c.case("sj_parse", &i, &o);
        }
    }
    // Échappements \u, substituts isolés, contrôles.
    let esc = [
        r#""é""#, r#""😀""#, r#""\ud83d""#, r#""\ude00""#, r#""\ud83dA""#,
        r#""\ud83dx""#, r#""\u12""#, r#""\uZZZZ""#, r#""\x""#, "\"a\u{1}b\"", r#""\/\b\f\n\r\t""#,
        r#"{"b":1,"a":2,"b":3}"#, r#"{"":0}"#, "\"\u{7f}\"", r#"[1,]"#, r#"{"a":1,}"#, r#"[1 2]"#,
        "nul", "tru", "falsee", "", " ", "[]", "{}", "[[]]", "-", "--1", "\u{feff}1",
    ];
    for t in esc {
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        sortie_json(&mut o, serde_json::from_slice::<Value>(t.as_bytes()));
        c.case("sj_parse", &i, &o);
    }
}

fn cause(k: u64) -> Cause {
    match k {
        0 => Cause::Disconnect,
        1 => Cause::Conflict,
        2 => Cause::Unauthorized,
        _ => Cause::NotFound,
    }
}

pub fn backoff<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xB0FF);
    // Essais du crate (backoff.rs, mod tests), puis suites tirées.
    for k in 0..6000 {
        let mut b = Backoff::new();
        let n = if k < 100 { 30 } else { g.range_i(1, 40) as usize };
        let mut i = W::new();
        let mut o = W::new();
        i.t(n);
        for _ in 0..n {
            if g.chance(1, 6) {
                let d = match g.below(4) {
                    0 => Duration::from_secs(60),
                    1 => Duration::new(59, 999_999_999),
                    2 => Duration::from_secs(g.below(200)),
                    _ => Duration::new(g.below(100), g.below(1_000_000_000) as u32),
                };
                i.t(1).t(d.as_secs()).t(d.subsec_nanos());
                b.session_ended(d);
                o.t(b.attempts());
            } else {
                let cs = g.below(4);
                let cs = if k % 3 == 0 { 1 } else { cs };
                let j = match g.below(5) {
                    0 => *g.pick(&[0.5, 1.0, 0.75, 0.0, 2.0, f64::NAN, f64::INFINITY, -1.0, 0.5000000000000001]),
                    1 => g.f64_any(),
                    _ => 0.5 + (g.next() >> 11) as f64 / (1u64 << 53) as f64 * 0.5,
                };
                i.t(0).t(cs).f(j);
                let d = b.next(cause(cs), j);
                o.t(d.wait.as_secs()).t(d.wait.subsec_nanos()).b(d.conflict_hint).t(b.attempts());
            }
        }
        c.case("st_backoff", &i, &o);
    }
}

/// Copie à l'identique de `capacity::meminfo` (privée).
fn meminfo(key: &str, text: &str) -> Option<u64> {
    text.lines()
        .find_map(|l| l.strip_prefix(key))
        .and_then(|v| v.trim().trim_end_matches("kB").trim().parse::<u64>().ok())
        .map(|kb| kb / 1024)
}

/// Copie de `capacity::current` sans la lecture de la machine (`machine()` lit /proc) : la
/// machine est donnée.
fn current_with(mut m: Inputs, snapshot: &Value, ssr: bool) -> station_core::capacity::Verdict {
    let pipes = snapshot["pipelines"].as_array().cloned().unwrap_or_default();
    let active: Vec<&Value> = pipes
        .iter()
        .filter(|p| {
            p["inputs"].as_array().is_some_and(|i| i.iter().any(|i| !matches!(i["state"].as_str(), Some("absent" | "disabled"))))
        })
        .collect();
    m.receivers = active.len();
    m.ssr = ssr;
    m.max_latency_ms = active.iter().filter_map(|p| p["obs"]["latency_ms"].as_i64()).max();
    m.lagged_frames = active
        .iter()
        .flat_map(|p| p["outputs"].as_array().cloned().unwrap_or_default())
        .filter_map(|o| o["lagged_frames"].as_u64())
        .sum();
    evaluate(&m)
}

fn opt_u(g: &mut Rng, i: &mut W, v: Option<u64>) {
    let _ = g;
    i.ou(v);
}

fn inputs(g: &mut Rng) -> Inputs {
    let mem = |g: &mut Rng| -> Option<u64> {
        match g.below(8) {
            0 => None,
            1 => Some(*g.pick(&[0, 1, 255, 256, 511, 512, 2047, 2048, u64::MAX, 4096])),
            _ => Some(g.below(8192)),
        }
    };
    let total = mem(g);
    Inputs {
        model: if g.chance(1, 2) { Some(gen::chaine(g, 12)) } else { None },
        arch: (*g.pick(&["aarch64", "arm", "x86_64", ""])).to_string(),
        cores: *g.pick(&[0usize, 1, 2, 4, 8, usize::MAX]),
        mem_total_mb: total,
        mem_available_mb: match g.below(4) {
            0 => None,
            1 => total.map(|t| t / 2),
            2 => total.map(|t| t / 11),
            _ => mem(g),
        },
        load1: match g.below(4) {
            0 => None,
            1 => Some(g.f64_any()),
            _ => Some(g.f64_in(20.0).abs()),
        },
        receivers: g.below(5) as usize,
        ssr: g.chance(1, 3),
        max_latency_ms: match g.below(3) {
            0 => None,
            1 => Some(*g.pick(&[2000i64, 2001, 3500, -5, i64::MAX, i64::MIN, 0])),
            _ => Some(g.range_i(-100, 10000)),
        },
        lagged_frames: if g.chance(1, 2) { 0 } else { g.next() >> g.below(64) },
    }
}

fn inputs_in(i: &mut W, m: &Inputs) {
    match &m.model {
        Some(s) => {
            i.x(s.as_bytes());
        }
        None => {
            i.none();
        }
    }
    i.x(m.arch.as_bytes()).t(m.cores).ou(m.mem_total_mb).ou(m.mem_available_mb);
    match m.load1 {
        Some(v) => i.f(v),
        None => i.none(),
    };
    i.t(m.receivers).b(m.ssr);
    match m.max_latency_ms {
        Some(v) => i.t(v),
        None => i.none(),
    };
    i.t(m.lagged_frames);
}

fn snapshot(g: &mut Rng) -> Value {
    if g.chance(1, 10) {
        return gen::valeur(g, 0);
    }
    let pipes: Vec<Value> = (0..g.below(5))
        .map(|_| {
            let inputs: Vec<Value> = (0..g.below(3))
                .map(|_| match g.below(6) {
                    0 => serde_json::json!({}),
                    1 => serde_json::json!({"state": 3}),
                    _ => serde_json::json!({"state": *g.pick(&["absent", "disabled", "ok", "stale", ""])}),
                })
                .collect();
            let outputs: Vec<Value> = (0..g.below(3))
                .map(|_| match g.below(4) {
                    0 => serde_json::json!({"lagged_frames": -1}),
                    1 => serde_json::json!({"lagged_frames": 1.5}),
                    _ => serde_json::json!({"lagged_frames": g.below(1000)}),
                })
                .collect();
            let mut p = serde_json::json!({"inputs": inputs, "outputs": outputs});
            match g.below(4) {
                0 => {}
                1 => p["obs"] = serde_json::json!({"latency_ms": g.range_i(-10, 9000)}),
                2 => p["obs"] = serde_json::json!({"latency_ms": u64::MAX}),
                _ => p["obs"] = serde_json::json!({"latency_ms": 2500.5}),
            }
            if g.chance(1, 10) {
                p["inputs"] = serde_json::json!("x");
            }
            p
        })
        .collect();
    serde_json::json!({ "pipelines": pipes })
}

pub fn capacity<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xCA9A);
    for _ in 0..12000 {
        let m = inputs(&mut g);
        let mut i = W::new();
        inputs_in(&mut i, &m);
        let mut o = W::new();
        o.x(serde_json::to_string(&evaluate(&m)).unwrap().as_bytes());
        c.case("st_capacity_evaluate", &i, &o);
    }
    for _ in 0..4000 {
        let m = inputs(&mut g);
        let s = snapshot(&mut g);
        let ssr = g.chance(1, 4);
        let mut i = W::new();
        inputs_in(&mut i, &m);
        i.x(serde_json::to_string(&s).unwrap().as_bytes()).b(ssr);
        let mut o = W::new();
        o.x(serde_json::to_string(&current_with(m, &s, ssr)).unwrap().as_bytes());
        c.case("st_capacity_current", &i, &o);
    }
    let keys = ["MemTotal:", "MemAvailable:", "Mem", ""];
    for _ in 0..4000 {
        let key = *g.pick(&keys);
        let mut t = String::new();
        for _ in 0..g.below(5) {
            let k = *g.pick(&["MemTotal:", "MemAvailable:", "MemFree:", "Swap:", "MemTotal"]);
            let v = match g.below(6) {
                0 => "  509732 kB".to_string(),
                1 => format!(" {}", g.next()),
                2 => format!("\t{} kB ", g.below(1 << 40)),
                3 => " kB".to_string(),
                4 => format!(" {}kBkB", g.below(99999)),
                _ => format!(" {}", gen::chaine(&mut g, 4)),
            };
            t.push_str(k);
            t.push_str(&v);
            t.push_str(g.pick(&["\n", "\r\n", ""]));
        }
        let mut i = W::new();
        i.x(key.as_bytes()).x(t.as_bytes());
        let mut o = W::new();
        opt_u(&mut g, &mut o, meminfo(key, &t));
        c.case("st_capacity_meminfo", &i, &o);
    }
}

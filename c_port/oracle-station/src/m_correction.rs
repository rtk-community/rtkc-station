//! correction.rs, partie sans réécriture TOML : `is_local_peer`, `check_observation_age` (et
//! `horodate::Horodate::parse_from_rfc3339_with_offset` qu’elle appelle), `check_against_hub`, `fmt_enu`,
//! `check_declaration`, `shifted`, `journal` et `read_journal` (vrai dossier ; date du journal
//! remplacée par « S »).

use crate::tok::{Corpus, Rng, W};
use std::io::Write;

use serde_json::{json, Value};
use station_core::config::Config;
use station_core::correction as co;

fn ip(g: &mut Rng) -> std::net::IpAddr {
    if g.chance(1, 2) {
        let p: [u8; 2] = *g.pick(&[[127, 0], [10, 88], [10, 1], [172, 16], [172, 31], [172, 32], [192, 168], [169, 254], [8, 8], [0, 0], [255, 255], [100, 64]]);
        let o = [p[0], if g.chance(1, 4) { g.below(256) as u8 } else { p[1] }, g.below(256) as u8, g.below(256) as u8];
        std::net::IpAddr::V4(o.into())
    } else {
        let mut b = [0u8; 16];
        match g.below(6) {
            0 => {
                b[10] = 0xff;
                b[11] = 0xff;
                let p: [u8; 2] = *g.pick(&[[127, 0], [10, 88], [10, 1], [192, 168], [8, 8]]);
                b[12] = p[0];
                b[13] = p[1];
                b[15] = 1;
            }
            1 => b[15] = 1,
            2 => {
                let p: [u8; 2] = *g.pick(&[[0xfc, 0], [0xfd, 0x12], [0xfe, 0x80], [0xfe, 0xbf], [0xfe, 0xc0], [0x20, 0x01]]);
                b[0] = p[0];
                b[1] = p[1];
                b[15] = g.below(256) as u8;
            }
            3 => b[15] = g.below(3) as u8,
            _ => {
                for x in b.iter_mut() {
                    *x = g.below(256) as u8;
                }
            }
        }
        std::net::IpAddr::V6(b.into())
    }
}

pub fn date(g: &mut Rng) -> String {
    let base = format!(
        "{:04}-{:02}-{:02}{}{:02}:{:02}:{:02}",
        g.pick(&[2026u32, 1970, 2000, 1900, 2024, 9999, 0, 1]),
        g.range_i(0, 13),
        g.range_i(0, 32),
        g.pick(&["T", "t", " ", "_"]),
        g.range_i(0, 25),
        g.range_i(0, 61),
        g.range_i(0, 61)
    );
    let mut s = base;
    if g.chance(1, 3) {
        s.push('.');
        let n = g.below(14);
        for _ in 0..n {
            s.push((b'0' + g.below(10) as u8) as char);
        }
    }
    s.push_str(g.pick(&["Z", "z", "+00:00", "-00:00", "+01:00", "−00:00", "+0000", "+00", "", "+23:59", "+24:00", "-23:60", "+99:00", "Z ", "+00:00x", "+0a:00", "UTC"]));
    if g.chance(1, 8) {
        let mut b = s.into_bytes();
        let k = g.below(b.len() as u64) as usize;
        b[k] = *g.pick(&[b'x', b'0', b'-', b':', b'9', b' ']);
        s = String::from_utf8_lossy(&b).into_owned();
    }
    if g.chance(1, 10) {
        let n = g.below(s.len() as u64 + 1) as usize;
        s = String::from_utf8_lossy(&s.as_bytes()[..n]).into_owned();
    }
    s
}

fn f64_div(g: &mut Rng) -> f64 {
    match g.below(10) {
        0 => *g.pick(&[f64::NAN, f64::INFINITY, f64::NEG_INFINITY, -0.0, 0.0, 1e300, -1e300, 0.0005, -0.0005, 0.0625]),
        1..=4 => (g.range_i(-6000, 6000) as f64) / 1000.0,
        _ => g.f64_in(3.0),
    }
}

fn err_txt(o: &mut W, e: &str) {
    o.t("E").x(e.as_bytes());
}

pub fn correction<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xC0EC);
    for _ in 0..4000 {
        let a = ip(&mut g);
        let mut i = W::new();
        match a {
            std::net::IpAddr::V4(v) => i.x(&v.octets()),
            std::net::IpAddr::V6(v) => i.x(&v.octets()),
        };
        let mut o = W::new();
        o.b(co::is_local_peer(a));
        c.case("st_local_peer", &i, &o);
    }
    for _ in 0..20000 {
        let s = date(&mut g);
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        match horodate::Horodate::parse_from_rfc3339_with_offset(&s) {
            Ok((d, decalage)) => o.t(d.timestamp_millis()).t(decalage),
            Err(_) => o.t("E"),
        };
        c.case("st_rfc3339", &i, &o);
    }
    for _ in 0..8000 {
        let s = date(&mut g);
        let obs = horodate::Horodate::parse_from_rfc3339(&s).map(|d| d.timestamp_millis()).unwrap_or(1_700_000_000_000);
        let mut pc = json!({});
        if !g.chance(1, 10) {
            pc["time_scale"] = json!(*g.pick(&["UTC", "UTC", "UTC", "GPS", "utc"]));
        }
        if !g.chance(1, 10) {
            pc["observed_at_utc"] = if g.chance(1, 20) { json!(12) } else { json!(s) };
        }
        if !g.chance(1, 10) {
            pc["stale_after_s"] = g.pick(&[json!(0), json!(1), json!(300), json!(600), json!(601), json!(u64::MAX), json!(-1), json!(1.5), json!("300")]).clone();
        }
        let now = match g.below(5) {
            0 => obs.wrapping_add(g.range_i(-5000, 700_000)),
            1 => obs + g.range_i(0, 600_001),
            2 => *g.pick(&[i64::MIN, i64::MAX, 0]),
            _ => obs + g.range_i(-1000, 301_000),
        };
        let text = pc.to_string();
        let mut i = W::new();
        i.x(text.as_bytes()).t(now);
        let mut o = W::new();
        match co::check_observation_age(&pc, now) {
            Ok(()) => o.t("ok"),
            Err(e) => o.t("E").x(e.to_string().as_bytes()),
        };
        c.case("st_observation_age", &i, &o);
    }
    for _ in 0..12000 {
        let delta = [f64_div(&mut g), f64_div(&mut g), f64_div(&mut g)];
        let mut pc = json!({});
        match g.below(8) {
            0 => {}
            1 => pc["suggested_delta_enu_m"] = json!([1, 2]),
            2 => pc["suggested_delta_enu_m"] = json!([1, "x", 3]),
            3 => pc["suggested_delta_enu_m"] = json!("x"),
            _ => {
                let near = g.chance(2, 3);
                let mut v = Vec::new();
                for k in 0..3 {
                    let d = if near && delta[k].is_finite() {
                        delta[k] + (g.range_i(-20, 20) as f64) * 0.0001
                    } else {
                        f64_div(&mut g)
                    };
                    v.push(if d.is_finite() { json!(d) } else { json!(0) });
                }
                pc["suggested_delta_enu_m"] = Value::Array(v);
            }
        }
        if g.chance(2, 3) {
            let mut r = json!({});
            for k in ["reference_generation", "generation", "source_generation"] {
                if g.chance(1, 2) {
                    r[k] = g.pick(&[json!(3), json!(-7), json!(u64::MAX), json!(2.5), json!("4")]).clone();
                }
            }
            pc["reference"] = r;
        }
        let fetched = 1_700_000_000_000i64 + g.range_i(-10, 10);
        let now = match g.below(4) {
            0 => fetched + g.range_i(-5, 700_000),
            1 => *g.pick(&[i64::MIN, i64::MAX]),
            _ => fetched + g.range_i(0, 600_001),
        };
        let text = pc.to_string();
        // nombres relus du texte, comme le C (serde_json n'arrondit pas toujours au plus près)
        let pc: Value = serde_json::from_str(&text).unwrap();
        let mut i = W::new();
        i.x(text.as_bytes()).t(fetched).t(now).f(delta[0]).f(delta[1]).f(delta[2]);
        let mut o = W::new();
        match co::check_against_hub(&pc, fetched, now, delta) {
            Ok((r, s)) => {
                o.t("ok");
                match r {
                    Some(v) => o.t(v),
                    None => o.none(),
                };
                match s {
                    Some(v) => o.t(v),
                    None => o.none(),
                };
            }
            Err(e) => err_txt(&mut o, &e),
        }
        c.case("st_against_hub", &i, &o);
    }
    for _ in 0..4000 {
        let d = [f64_div(&mut g), g.f64_any(), f64_div(&mut g)];
        let mut i = W::new();
        i.f(d[0]).f(d[1]).f(d[2]);
        let mut o = W::new();
        o.x(co::fmt_enu(d).as_bytes());
        c.case("st_fmt_enu", &i, &o);
    }
    for _ in 0..6000 {
        let mut v = json!({"accepted": true, "applied": false, "kind": "reference_change", "mountpoint": "MP", "declaration_id": 5, "reference_generation": 2});
        for _ in 0..g.below(3) {
            let k = *g.pick(&["accepted", "applied", "kind", "mountpoint", "declaration_id", "reference_generation"]);
            v[k] = g.pick(&[json!(true), json!(false), json!(0), json!(-1), json!(2), json!("MP"), json!("x"), json!(null), json!(2.0), json!(u64::MAX)]).clone();
        }
        let mp = *g.pick(&["MP", "MP", "", "AUTRE"]);
        let rg = *g.pick(&[2i64, 2, -1, 0, 5]);
        let text = v.to_string();
        let mut i = W::new();
        i.x(text.as_bytes()).x(mp.as_bytes()).t(rg);
        let mut o = W::new();
        match co::check_declaration(&v, mp, rg) {
            Ok(()) => o.t("ok"),
            Err(e) => o.t("E").x(e.to_string().as_bytes()),
        };
        c.case("st_check_declaration", &i, &o);
    }
    for _ in 0..6000 {
        let mut st = String::from("[[pipeline]]\nid = \"a\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"x\"\n[pipeline.station]\n");
        let k = g.below(4);
        let r = |g: &mut Rng, m: f64| if g.chance(1, 20) { g.f64_any() } else { g.f64_in(m) };
        if k == 0 || k == 2 {
            st.push_str(&format!("ecef = [{:?}, {:?}, {:?}]\n", 4.6e6 + r(&mut g, 1e5), 1.2e5 + r(&mut g, 1e5), 4.37e6 + r(&mut g, 1e5)));
        }
        if k == 1 || k == 2 {
            st.push_str(&format!("llh = [{:?}, {:?}, {:?}]\n", r(&mut g, 90.0), r(&mut g, 180.0), r(&mut g, 3000.0)));
        }
        let Ok(cfg) = Config::parse(&st) else { continue };
        let rw = cfg.pipelines[0].station.clone().unwrap();
        let d = [f64_div(&mut g), f64_div(&mut g), f64_div(&mut g)];
        let mut i = W::new();
        i.x(st.as_bytes()).f(d[0]).f(d[1]).f(d[2]);
        let mut o = W::new();
        match co::shifted(&rw, d) {
            Ok(n) => {
                let (e, v) = match (rw.ecef, n.ecef, n.llh) {
                    (Some(_), Some(v), _) => (true, v),
                    (None, _, Some(v)) => (false, v),
                    _ => unreachable!(),
                };
                o.b(e).fc(v[0]).fc(v[1]).fc(v[2]);
            }
            Err(e) => {
                o.t("E").x(e.to_string().as_bytes());
            }
        }
        c.case("st_shifted", &i, &o);
    }
    let base = std::path::PathBuf::from(format!("/tmp/essai-0/station-oracle-corr-{}", std::process::id()));
    for _ in 0..1500 {
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&base).unwrap();
        let mut i = W::new();
        let pre = match g.below(5) {
            0 => None,
            1 => Some(b"\xff\n{\"a\":1}\n".to_vec()),
            2 => Some(b"{\"a\":1}\r\n\n[1,2]\nnon\n{\"b\":2}".to_vec()),
            _ => {
                let mut v = Vec::new();
                for k in 0..g.below(12) {
                    v.extend_from_slice(format!("{{\"k\":{k}}}\n").as_bytes());
                }
                Some(v)
            }
        };
        match &pre {
            Some(p) => {
                i.x(p);
                std::fs::write(base.join(co::JOURNAL_FILE), p).unwrap();
            }
            None => {
                i.none();
            }
        }
        let nj = g.below(3);
        i.t(nj);
        for _ in 0..nj {
            let pipe = *g.pick(&["base", "é"]);
            let d = [f64_div(&mut g), f64_div(&mut g), f64_div(&mut g)];
            let decl = g.pick(&[json!({"declaration_id": 4, "reference_generation": 9}), json!({}), json!(null), json!({"declaration_id": "x"})]).clone();
            let backup = *g.pick(&["/a/station.toml.avant-correction-1", "b", "/", "..", "a/.", "a/b/", "", "."]);
            let dt = decl.to_string();
            i.x(pipe.as_bytes()).f(d[0]).f(d[1]).f(d[2]).x(dt.as_bytes()).x(backup.as_bytes());
            co::journal(&base, pipe, d, &decl, std::path::Path::new(backup));
        }
        let n = g.below(8) as usize;
        i.t(n);
        let v = co::read_journal(&base, n);
        let mut o = W::new();
        o.x(normalise_at(&serde_json::to_string(&v).unwrap()).as_bytes());
        c.case("st_correction_journal", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&base);
}

/// `"at_utc":"…"` → `"at_utc":"S"`.
pub fn normalise_at(s: &str) -> String {
    let mut out = String::new();
    let mut rest = s;
    while let Some(p) = rest.find("\"at_utc\":\"") {
        let q = p + 10;
        out.push_str(&rest[..q]);
        let e = rest[q..].find('"').map(|e| q + e).unwrap_or(rest.len());
        out.push('S');
        rest = &rest[e..];
    }
    out.push_str(rest);
    out
}

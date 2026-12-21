//! garde.rs, partie pure : host_name, host_allowed, origin_allowed (en-têtes ASCII, comme les
//! voit `to_str`), PerAddress, Oubli, token_hash. `declared_hosts` et `is_write` (privées)
//! recopiées à l'identique.

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;
use std::time::{Duration, Instant};

use station_core::garde::{host_allowed, host_name, origin_allowed, token_hash, Oubli, PerAddress, RESET_TTL};

/// Copie de `garde::declared_hosts` avec la variable donnée.
fn declared_hosts(env: &str) -> Vec<String> {
    env.split(',').map(|s| s.trim().trim_end_matches('.').to_ascii_lowercase()).filter(|s| !s.is_empty()).collect()
}

/// Copie de `garde::is_write` (méthode, en-tête upgrade).
fn is_write(method: &str, upgrade: Option<&str>) -> bool {
    !matches!(method, "GET" | "HEAD" | "OPTIONS") || upgrade.is_some_and(|v| v.as_bytes().eq_ignore_ascii_case(b"websocket"))
}

const HOTES: [&str; 22] = [
    "127.0.0.54:8080", "station", "base-gnss.local", "[fe80::1]:8080", "127.0.0.2:8080", "attaquant.example",
    "station.maison.lan", "STATION.MAISON.LAN.", " Station:80 ", "::1", "fe80::1", "[::1]", "1.2.3.4.", "01.2.3.4", "a.local:1",
    "", ":", "[", "[]:80", "1.2.3", "é.local", "x.LOCAL.",
];

pub fn garde<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x6A4DE);
    for _ in 0..8000 {
        let h = match g.below(3) {
            0 => (*g.pick(&HOTES)).to_string(),
            1 => format!("{}{}", g.pick(&HOTES), g.pick(&["", ":8080", ".", ".local"])),
            _ => gen::chaine(&mut g, 8),
        };
        let env = (*g.pick(&["", "station.maison.lan", " A.b. ,x.example,,", "attaquant.example"])).to_string();
        let d = declared_hosts(&env);
        let mut i = W::new();
        i.x(h.as_bytes()).x(env.as_bytes());
        let mut o = W::new();
        o.x(host_name(&h).as_bytes()).b(host_allowed(&h, &d)).t(d.len());
        for x in &d {
            o.x(x.as_bytes());
        }
        c.case("st_garde_host", &i, &o);
    }
    for _ in 0..8000 {
        let mut m = axum::http::HeaderMap::new();
        let origin = *g.pick(&[None, Some("http://127.0.0.54:8080"), Some("https://site.example"), Some("null"), Some("HTTP://Station:80"), Some("https://station:443/x"), Some("http://station"), Some(" http://a:1 "), Some("ftp://a"), Some("http://")]);
        let host = *g.pick(&[None, Some("127.0.0.54:8080"), Some("station"), Some("Station:80"), Some("station:443"), Some(" a:1"), Some("")]);
        let sfs = *g.pick(&[None, Some("same-origin"), Some("none"), Some("cross-site"), Some("same-site")]);
        let mut i = W::new();
        for (k, v) in [("origin", origin), ("host", host), ("sec-fetch-site", sfs)] {
            match v {
                Some(v) => {
                    m.insert(k, v.parse().unwrap());
                    i.x(v.as_bytes());
                }
                None => {
                    i.none();
                }
            }
        }
        let meth = *g.pick(&["GET", "HEAD", "OPTIONS", "POST", "PUT", "DELETE"]);
        let up = *g.pick(&[None, Some("websocket"), Some("WebSocket"), Some("h2c")]);
        i.x(meth.as_bytes());
        match up {
            Some(u) => i.x(u.as_bytes()),
            None => i.none(),
        };
        let mut o = W::new();
        o.b(origin_allowed(&m)).b(is_write(meth, up));
        c.case("st_garde_origin", &i, &o);
    }
    for _ in 0..3000 {
        let p = PerAddress::default();
        let t0 = Instant::now();
        let n = g.range_i(1, 40);
        let mut i = W::new();
        let mut o = W::new();
        i.t(n);
        let mut t = 0u64;
        for _ in 0..n {
            t += *g.pick(&[0u64, 1, 500, 1000, 29_999, 30_000, 3_600_000, 3_600_001]);
            let key = *g.pick(&["ip:a", "ip:b", "ip:c"]);
            let now = t0 + Duration::from_millis(t);
            let op = g.below(4);
            i.t(op).x(key.as_bytes()).t(t);
            match op {
                0 => {
                    o.ou(p.locked(key, now));
                }
                3 => p.success(key),
                _ => {
                    o.ou(p.fail(key, now));
                }
            }
        }
        c.case("st_garde_per_address", &i, &o);
    }
    for _ in 0..3000 {
        let ob = Oubli::default();
        let t0 = Instant::now();
        let n = g.range_i(1, 12);
        let mut i = W::new();
        let mut o = W::new();
        i.t(n);
        let mut last = String::new();
        let mut t = 0u64;
        for _ in 0..n {
            t += *g.pick(&[0u64, 1000, RESET_TTL.as_millis() as u64, 1_799_999]);
            let now = t0 + Duration::from_millis(t);
            match g.below(4) {
                0 => {
                    last = ob.issue(now);
                    i.t(0).t(t).x(last.as_bytes());
                }
                1 => {
                    ob.cancel();
                    i.t(1).t(t);
                }
                _ => {
                    let tok = match g.below(3) {
                        0 => last.clone(),
                        1 => format!(" {last}\n"),
                        _ => gen::chaine(&mut g, 5),
                    };
                    i.t(2).t(t).x(tok.as_bytes());
                    o.b(ob.consume(&tok, now));
                }
            }
        }
        c.case("st_garde_oubli", &i, &o);
    }
    for _ in 0..2000 {
        let s = gen::chaine(&mut g, 12);
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        o.x(token_hash(&s).as_bytes());
        c.case("st_token_hash", &i, &o);
    }
}

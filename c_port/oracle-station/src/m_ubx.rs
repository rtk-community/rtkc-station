//! ubxcfg.rs : trames, noms de clés, valset_items, valset_frames, find_valget_reply, diff avec la
//! doublure `Simulator` sur un tuyau tokio (clés inconnues, NAK, relecture clé par clé), rendu,
//! JSON, Backup (from_diff, JSON indenté, load).

use crate::tok::{Corpus, Rng, W};
use std::collections::BTreeMap;
use std::io::Write;

use station_core::ubxcfg::{self, Backup, Simulator};

const CLES: [u32; 26] = [
    0x3021_0001, 0x2003_0001, 0x2003_0002, 0x4003_0003, 0x4003_0004, 0x4003_0005, 0x2003_0006, 0x4003_0010, 0x4003_0011, 0x2011_0021,
    0x1074_0001, 0x1076_0001, 0x4052_0001, 0x4053_0001, 0x2091_02A5, 0x2091_02A4, 0x2091_02A8, 0x2091_02BE, 0x2091_02BD, 0x2091_02C1,
    0x2091_0304, 0x5000_0001, 0x0000_0001, 0x7000_0001, 0x2091_0007, 0x2091_035A,
];

fn cle(g: &mut Rng) -> u32 {
    match g.below(4) {
        0 => g.next() as u32,
        _ => CLES[g.below(CLES.len() as u64) as usize].wrapping_add(g.range_i(-1, 4) as u32),
    }
}

fn val(g: &mut Rng) -> i64 {
    match g.below(3) {
        0 => g.next() as i64,
        1 => g.range_i(-200, 200),
        _ => g.below(3) as i64,
    }
}

pub fn ubx<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x0BC5);
    for _ in 0..4000 {
        let k = cle(&mut g);
        let mut i = W::new();
        i.t(k);
        let mut o = W::new();
        o.t(ubxcfg::key_size(k)).x(ubxcfg::key_name(k).as_bytes());
        c.case("st_ubx_key", &i, &o);
    }
    for _ in 0..4000 {
        let items: Vec<(u32, i64)> = (0..g.below(80)).map(|_| (cle(&mut g), val(&mut g))).filter(|(k, _)| ubxcfg::key_size(*k) > 0).collect();
        let persist = g.chance(1, 2);
        let frames = ubxcfg::valset_frames(&items, persist);
        let mut i = W::new();
        i.t(items.len());
        for (k, v) in &items {
            i.t(*k).t(*v);
        }
        i.b(persist);
        let mut o = W::new();
        o.t(frames.len());
        for f in &frames {
            o.x(f);
        }
        c.case("st_ubx_valset_frames", &i, &o);
        // valset_items sur ces trames, intactes ou altérées
        for f in frames {
            let mut f = f.clone();
            match g.below(5) {
                0 if !f.is_empty() => {
                    let k = g.below(f.len() as u64) as usize;
                    f[k] ^= 1 << g.below(8);
                }
                1 => f.truncate(g.below(f.len() as u64 + 1) as usize),
                _ => {}
            }
            let mut i = W::new();
            i.x(&f);
            let mut o = W::new();
            match ubxcfg::valset_items(&f) {
                Ok(v) => {
                    o.t(v.len());
                    for (k, x) in v {
                        o.t(k).t(x);
                    }
                }
                Err(e) => {
                    o.t("E").x(e.to_string().as_bytes());
                }
            }
            c.case("st_ubx_valset_items", &i, &o);
        }
    }
    let rt = tokio::runtime::Builder::new_current_thread().enable_all().build().unwrap();
    for _ in 0..1500 {
        let wanted: Vec<(u32, i64)> = (0..g.range_i(1, 140)).map(|_| (CLES[g.below(CLES.len() as u64) as usize], val(&mut g))).filter(|(k, _)| ubxcfg::key_size(*k) > 0).collect();
        let mut values = BTreeMap::new();
        for (k, v) in &wanted {
            if g.chance(1, 2) {
                values.insert(*k, if g.chance(1, 2) { *v } else { val(&mut g) });
            }
        }
        let unknown: Vec<u32> = wanted.iter().filter(|_| g.chance(1, 12)).map(|(k, _)| *k).collect();
        let frames = ubxcfg::valset_frames(&wanted, false);
        let mut i = W::new();
        i.t(values.len());
        for (k, v) in &values {
            i.t(*k).t(*v);
        }
        i.t(unknown.len());
        for k in &unknown {
            i.t(*k);
        }
        i.t(frames.len());
        for f in &frames {
            i.x(f);
        }
        let mut sim = Simulator { values, unknown };
        let res = rt.block_on(async {
            let (a, b) = tokio::io::duplex(1 << 20);
            let t = tokio::spawn(async move {
                let _ = sim.run(b).await;
            });
            let mut a = a;
            let r = ubxcfg::diff(&mut a, &frames, std::time::Duration::from_millis(500)).await;
            drop(a);
            let _ = t.await;
            r
        });
        let mut o = W::new();
        match res {
            Ok(d) => {
                o.x(serde_json::to_string(&d).unwrap().as_bytes()).x(ubxcfg::render(&d).as_bytes());
                let mut b = Backup::from_diff(&d, "/dev/ttyACM0");
                b.at_utc = "2026-11-21T00:00:00Z".into();
                o.x(&serde_json::to_vec_pretty(&b).unwrap());
            }
            Err(e) => {
                o.t("E").x(e.to_string().as_bytes());
            }
        }
        c.case("st_ubx_diff", &i, &o);
    }
    let dir = std::path::PathBuf::from(format!("/tmp/essai-0/station-oracle-ubx-{}", std::process::id()));
    let _ = std::fs::create_dir_all(&dir);
    for k in 0..2000 {
        let t = match g.below(6) {
            0 => r#"{"kind":"ublox_config_backup","at_utc":"x","device":"d","values":[{"key":807469057,"name":"n","value":1}]}"#.to_string(),
            1 => r#"{"kind":"autre","at_utc":"x","device":"d","values":[{"key":1,"name":"n","value":1}]}"#.to_string(),
            2 => r#"{"kind":"ublox_config_backup","at_utc":"x","device":"d","values":[]}"#.to_string(),
            3 => format!(r#"["ublox_config_backup","x","d",[[{},"n",{}]]]"#, cle(&mut g), val(&mut g)),
            4 => format!(r#"{{"kind":"ublox_config_backup","at_utc":"x","device":"d","values":[{{"key":{},"name":"n","value":{}}}],"plus":1}}"#, g.pick(&["1", "-1", "4294967296", "1.0", "805306369"]), g.pick(&["1", "-9223372036854775808", "9223372036854775808", "\"1\""])),
            _ => String::from_utf8_lossy(&crate::gen::texte_json(&mut g)).into_owned(),
        };
        let p = dir.join(format!("b{k}.json"));
        std::fs::write(&p, &t).unwrap();
        let mut i = W::new();
        i.x(t.as_bytes()).x(p.display().to_string().as_bytes());
        let mut o = W::new();
        match Backup::load(&p) {
            Ok(b) => {
                o.x(&serde_json::to_vec_pretty(&b).unwrap());
            }
            Err(e) => {
                let s = e.to_string();
                if s.contains(" : ") {
                    o.t("E").x(s.as_bytes());
                } else {
                    o.t("S");
                }
            }
        }
        c.case("st_ubx_backup_load", &i, &o);
        let _ = std::fs::remove_file(&p);
    }
    let _ = std::fs::remove_dir_all(&dir);
    for _ in 0..3000 {
        let mut rx: Vec<u8> = Vec::new();
        for _ in 0..g.below(4) {
            match g.below(4) {
                0 => rx.extend(ubxcfg::ubx_frame(0x05, 0x00, &[0x06, *g.pick(&[0x8Bu8, 0x8A])])),
                1 => {
                    let mut p = vec![*g.pick(&[1u8, 0]), 0, 0, 0];
                    for _ in 0..g.below(4) {
                        let k = cle(&mut g);
                        p.extend(k.to_le_bytes());
                        let w = ubxcfg::key_size(k).max(g.below(3) as usize);
                        p.extend(&val(&mut g).to_le_bytes()[..w]);
                    }
                    rx.extend(ubxcfg::ubx_frame(0x06, 0x8B, &p));
                }
                2 => {
                    let m = g.below(12) as usize;
                    rx.extend(g.bytes(m))
                }
                _ => rx.extend([0xB5, 0x62]),
            }
        }
        let mut i = W::new();
        i.x(&rx);
        let mut o = W::new();
        match ubxcfg::find_valget_reply(&rx) {
            None => {
                o.none();
            }
            Some(ubxcfg::Seen::Nak) => {
                o.t("NAK");
            }
            Some(ubxcfg::Seen::Values(v)) => {
                o.t(v.len());
                for (k, x) in v {
                    o.t(k).t(x);
                }
            }
        }
        c.case("st_ubx_find_valget", &i, &o);
    }
}

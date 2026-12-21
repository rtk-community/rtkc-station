//! rinex.rs (parties synchrones, copiées dans `copie_rinex.rs`) : noms de fichiers, marqueur,
//! jours, reprise (`recovery_start`, `recovery_inventory_after`), fenêtre d'amorçage
//! (`EpochFrames`), tampons RTCM simulés (SimWorld, MSM7 et éphémérides) écrits par `open_spool`
//! puis publiés (`write_period_spool`, `recover_one` : RINEX 3.04/3.05/4.02, Hatanaka, gzip),
//! `write_period`, journal des envois. Ligne `PGM / RUN BY / DATE` et `CRINEX PROG / DATE` :
//! date (colonnes 41 à 60) masquée ; fichiers gzip comparés décompressés.

use crate::copie_rinex as rx;
use crate::m_reecriture::base;
use crate::tok::{Corpus, Rng, W};
use std::io::{Read, Write};
use std::path::Path;

use gnss_engine::eph::Ephemeris;
use gnss_engine::sim::{SimConfig, SimWorld};
use gnss_engine::time::Epoch;
use station_core::config::{RinexPeriod, StationRewrite};

/// Date des lignes de programme masquée (horloge du système).
pub fn masque(t: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(t.len());
    for (k, l) in t.split(|&b| b == b'\n').enumerate() {
        if k > 0 {
            out.push(b'\n');
        }
        let mut l = l.to_vec();
        if l.len() >= 60 && (l.ends_with(b"PGM / RUN BY / DATE") || l.ends_with(b"CRINEX PROG / DATE")) {
            for b in &mut l[40..60] {
                *b = b'#';
            }
        }
        out.extend_from_slice(&l);
    }
    out
}

/// Arborescence (triée) sous `dir` : noms relatifs, taille ou contenu (gzip décompressé).
fn arbre(o: &mut W, dir: &Path) {
    let mut v = Vec::new();
    fn walk(d: &Path, rel: &str, v: &mut Vec<(String, std::path::PathBuf)>) {
        let Ok(rd) = std::fs::read_dir(d) else { return };
        for e in rd.flatten() {
            let n = e.file_name().to_string_lossy().into_owned();
            let r = if rel.is_empty() { n.clone() } else { format!("{rel}/{n}") };
            let p = e.path();
            if p.symlink_metadata().map(|m| m.is_dir()).unwrap_or(false) {
                v.push((format!("{r}/"), p.clone()));
                walk(&p, &r, v);
            } else {
                v.push((r, p));
            }
        }
    }
    walk(dir, "", &mut v);
    v.sort();
    o.t(v.len());
    for (r, p) in &v {
        o.x(r.as_bytes());
        if r.ends_with('/') {
            continue;
        }
        let b = std::fs::read(p).unwrap_or_default();
        if r.ends_with(".gz") {
            let mut d = flate2::read::MultiGzDecoder::new(&b[..]);
            let mut s = Vec::new();
            if d.read_to_end(&mut s).is_ok() {
                o.t("gz").x(&masque(&s));
            } else {
                o.t("gzbad");
            }
        } else if r.ends_with(".rtcm") {
            o.t(b.len());
        } else {
            o.x(&masque(&b));
        }
    }
}

/// Erreur système (`std::io::Error` seule) comparée par classe (« E-io ») ; sinon le texte `{:#}`.
fn err_txt(e: &anyhow::Error) -> String {
    if e.chain().count() == 1 && e.downcast_ref::<std::io::Error>().is_some() {
        "E-io".into()
    } else {
        format!("{e:#}")
    }
}

fn settings(g: &mut Rng, dir: &Path) -> rx::Settings {
    let station = if g.chance(2, 3) {
        let mut s = StationRewrite::default();
        if g.chance(1, 2) {
            s.receiver = Some((*g.pick(&["SEPT MOSAIC-X5", "UNICORE UM980", ""])).into());
        }
        if g.chance(1, 2) {
            s.antenna = Some((*g.pick(&["TRM59800.00     NONE", "ADVNULLANTENNA", "HXCCGX601A      NONE"])).into());
        }
        if g.chance(1, 3) {
            s.antenna_serial = Some("12345".into());
        }
        if g.chance(1, 2) {
            s.antenna_height_m = Some(*g.pick(&[0.0, 0.1234, 1.5]));
        }
        if g.chance(1, 2) {
            s.ecef = Some([4_201_000.123, 177_000.456, 4_779_000.789]);
        }
        Some(s)
    } else {
        None
    };
    rx::Settings {
        dir: dir.to_path_buf(),
        version: *g.pick(&[3.04, 3.05, 4.02, 3.0, 2.11]),
        period: if g.chance(3, 4) { RinexPeriod::Hourly } else { RinexPeriod::Daily },
        interval_s: *g.pick(&[1.0, 1.0, 5.0, 30.0, 0.0, 0.5, 2.5]),
        keep_days: 30,
        gzip: g.chance(1, 3),
        hatanaka: g.chance(1, 3),
        push: if g.chance(1, 3) { Some("depot:rinex".into()) } else { None },
        marker: rx::marker_from(*g.pick(&["base", "maba", "x", "Ab-9_z", "été"])),
        station,
    }
}

fn put_settings(i: &mut W, c: &rx::Settings) {
    i.f(c.version).t(matches!(c.period, RinexPeriod::Daily) as u8).f(c.interval_s).b(c.gzip).b(c.hatanaka);
    match &c.push {
        Some(p) => i.x(p.as_bytes()),
        None => i.none(),
    };
    i.x(c.marker.as_bytes());
    match &c.station {
        None => {
            i.none();
        }
        Some(s) => {
            i.t("st");
            for v in [&s.receiver, &s.antenna, &s.antenna_serial] {
                match v {
                    Some(x) => i.x(x.as_bytes()),
                    None => i.none(),
                };
            }
            i.of(s.antenna_height_m);
            match s.ecef {
                Some(e) => i.f(e[0]).f(e[1]).f(e[2]),
                None => i.none(),
            };
        }
    }
}

/// Flux RTCM simulé : (trames, nombre d'époques). `mix` : identifiant MSM changé en cours.
fn flux(g: &mut Rng, seed: u64, start: Epoch, n: usize, pas: f64, mix: bool) -> Vec<Vec<u8>> {
    let cfg = SimConfig { seed, start, ..Default::default() };
    let mut world = SimWorld::new(cfg);
    let mut out = Vec::new();
    let mut id = 7u16;
    for e in 0..n {
        let t = start + e as f64 * pas;
        if e % 20 == 0 {
            for sat in world.nav.sats() {
                for eph in world.nav.all(sat) {
                    if let Ephemeris::Kepler(kp) = eph {
                        if let Some(p) = gnss_engine::eph::to_rtcm(kp) {
                            out.push(gnss_codec::frame::encode_frame(&p));
                        }
                    }
                }
            }
        }
        if mix && e == n / 2 {
            id = 9;
        }
        for p in gnss_engine::obs::encode_msm7(&world.next_epoch(t), id) {
            let mut f = gnss_codec::frame::encode_frame(&p);
            if g.chance(1, 200) {
                f.truncate(f.len() / 2);
            }
            out.push(f);
        }
        if g.chance(1, 100) {
            let nb = 1 + g.below(40) as usize;
            out.push(g.bytes(nb));
        }
    }
    out
}

fn put_frames(i: &mut W, frames: &[Vec<u8>]) {
    i.t(frames.len());
    for f in frames {
        i.x(f);
    }
}

pub fn rinex<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x41E3);
    // Noms, jours, chemins attendus, reprise.
    let starts = [
        0i64, 1_793_959_200, 1_793_962_799, 1_793_966_400, -1, -86_400, 253_402_300_799, 253_402_300_800,
        8_210_266_876_799, 8_210_266_876_800, -8_334_601_228_800, -8_334_601_228_801, i64::MAX, i64::MIN, 1_000_000_000_000,
    ];
    for _ in 0..6000 {
        let dir = Path::new("D");
        let mut cfg = settings(&mut g, dir);
        let nb = g.below(7) as usize;
        cfg.marker = rx::marker_from(&String::from_utf8_lossy(&g.bytes(nb)));
        let start = if g.chance(1, 2) { *g.pick(&starts) } else { g.range_i(-100_000_000_000, 300_000_000_000) };
        let nav = g.chance(1, 2);
        let mut i = W::new();
        put_settings(&mut i, &cfg);
        i.t(start).b(nav);
        let mut o = W::new();
        let (a, b) = rx::file_names(&cfg.marker, start, cfg.period, cfg.interval_s);
        o.x(a.as_bytes()).x(b.as_bytes()).x(rx::obs_file_name(&cfg, start).as_bytes()).x(rx::day_of(start).as_bytes());
        o.x(rx::spool_path(&cfg, start).to_string_lossy().as_bytes());
        let (d, f) = rx::published_period_files(&cfg, start, nav);
        o.x(d.as_bytes()).t(f.len());
        for p in &f {
            o.x(p.to_string_lossy().as_bytes());
        }
        // recovery_start
        let day = if g.chance(1, 2) { rx::day_of(start) } else { (*g.pick(&["20261105", "19700101", "x"])).to_string() };
        let name = match g.below(6) {
            0 => format!(".spool-{start}.rtcm"),
            1 => format!(".spool-0{start}.rtcm"),
            2 => format!(".spool-{}.rtcm", start.wrapping_add(3600)),
            3 => (*g.pick(&[".spool-.rtcm", ".spool-99999999999999999999.rtcm", ".spool-+5.rtcm", "spool-0.rtcm", ".spool-3600.rtc"])).to_string(),
            _ => format!(".spool-{}.rtcm", start.wrapping_sub(start.rem_euclid(3600))),
        };
        let now = *g.pick(&[i64::MAX, start, start.wrapping_add(1), 1_800_000_000]);
        i.x(name.as_bytes()).x(day.as_bytes()).t(now);
        o.ou(rx::recovery_start(&name, &day, now, cfg.period).map(|v| v as u64));
        // period_start
        let u = g.f64_in(4e9);
        i.f(u);
        o.t(rx::period_start(Epoch::from_unix_utc(u), cfg.period));
        c.case("st_rinex_names", &i, &o);
    }
    // EpochFrames
    for _ in 0..3000 {
        let mb = g.below(200) as usize;
        let mf = g.below(6) as usize;
        let mut ef = rx::EpochFrames::new(mb, mf);
        let mut i = W::new();
        let mut o = W::new();
        i.t(mb).t(mf);
        let n = g.below(30);
        i.t(n);
        for _ in 0..n {
            if g.chance(1, 4) {
                i.t("r");
                match ef.rotate() {
                    Some(v) => {
                        o.t(v.len());
                        for f in v {
                            o.x(&f);
                        }
                    }
                    None => {
                        o.none();
                    }
                }
            } else {
                let nb = g.below(80) as usize;
                let f = g.bytes(nb);
                i.t("p").x(&f);
                o.b(ef.push(bytes::Bytes::from(f)));
            }
        }
        o.t(ef.bytes).b(ef.valid).t(ef.frames.len());
        c.case("st_rinex_frames", &i, &o);
    }
    // Tampons : open_spool, write_period_spool, recover_one.
    let dir = base("rinex");
    for k in 0..360 {
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let cfg = settings(&mut g, &dir);
        let m: f64 = *g.pick(&[0.0, 30.0, 59.0, 59.5]);
        let st = Epoch::from_utc(2026, 10, 31, 10, m as u32, (m.fract() * 60.0) + g.below(2) as f64 * 0.5);
        let pas = *g.pick(&[1.0, 5.0, 30.0, 0.5]);
        let n = 4 + g.below(36) as usize;
        let mix = g.chance(1, 10);
        let frames = flux(&mut g, 300 + k, st, n, pas, mix);
        let start = rx::period_start(st, cfg.period) + if g.chance(1, 12) { 3600 } else { 0 };
        let mut i = W::new();
        put_settings(&mut i, &cfg);
        i.t(start);
        put_frames(&mut i, &frames);
        let mut o = W::new();
        let mode = g.below(4);
        i.t(mode);
        let bf: Vec<bytes::Bytes> = frames.iter().take(3).map(|f| bytes::Bytes::from(f.clone())).collect();
        match rx::open_spool(&cfg, start, &bf) {
            Ok(mut w) => {
                for f in &frames[bf.len().min(frames.len())..] {
                    w.write_all(f).unwrap();
                }
                let healthy = mode != 3;
                match rx::finish_spool(w, healthy) {
                    Ok(_) => {
                        o.t("spool");
                    }
                    Err(e) => {
                        o.t("Es").x(e.to_string().as_bytes());
                    }
                }
            }
            Err(e) => {
                let _ = e;
                o.t("Eo").x(b"E-io");
            }
        }
        let sp = rx::spool_path(&cfg, start);
        if mode == 0 {
            match rx::write_period_spool(&cfg, &sp, start, &gnss_engine::eph::NavStore::new()) {
                Ok(b) => {
                    o.t("ok");
                    if cfg.gzip {
                        o.b(b > 0);
                    } else {
                        o.t(b);
                    }
                }
                Err(e) => {
                    o.t("E").x(err_txt(&e).as_bytes());
                }
            }
        } else {
            // Reprise : inventaire, puis publication des candidats.
            let now = start + *g.pick(&[3600i64, 86_400, 0]);
            i.t(now);
            match rx::recovery_inventory_after(&cfg, now, 16_384, 32, -1) {
                Ok((v, partial)) => {
                    o.t("inv").t(v.len()).b(partial);
                    for cand in v {
                        o.t(cand.start).x(cand.name.to_string_lossy().as_bytes());
                        match rx::recover_one(&cfg, cand) {
                            Ok(p) => {
                                o.t("ok").b(p.navigation).b(p.retained.is_some());
                                if cfg.gzip {
                                    o.b(p.bytes > 0);
                                } else {
                                    o.t(p.bytes);
                                }
                            }
                            Err(e) => {
                                o.t("E").x(err_txt(&e).as_bytes());
                            }
                        }
                    }
                }
                Err(e) => {
                    o.t("Einv").x(err_txt(&e).as_bytes());
                }
            }
        }
        arbre(&mut o, &dir);
        c.case("st_rinex_spool", &i, &o);
    }
    // write_period (époques en mémoire).
    for k in 0..200 {
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let cfg = settings(&mut g, &dir);
        let st = Epoch::from_utc(2026, 10, 31, 10, 0, 0.0);
        let n = 2 + g.below(20) as usize;
        let pas = *g.pick(&[1.0, 30.0]);
        let mix = g.chance(1, 8);
        let frames = flux(&mut g, 900 + k, st, n, pas, mix);
        let mut feeder = gnss_engine::stream::Feeder::replay();
        let now = Epoch::from_unix_utc(1_793_964_000.0);
        let mut epochs = Vec::new();
        for f in &frames {
            epochs.extend(feeder.push(f, now));
        }
        while let Some(e) = feeder.flush() {
            epochs.push(e);
        }
        let start = rx::period_start(st, cfg.period);
        let mut i = W::new();
        put_settings(&mut i, &cfg);
        i.t(start);
        put_frames(&mut i, &frames);
        let mut o = W::new();
        o.t(epochs.len());
        match rx::write_period(&cfg, &feeder, start, &epochs) {
            Ok(b) => {
                o.t("ok");
                if cfg.gzip {
                    o.b(b > 0);
                } else {
                    o.t(b);
                }
            }
            Err(e) => {
                o.t("E").x(err_txt(&e).as_bytes());
            }
        }
        arbre(&mut o, &dir);
        c.case("st_rinex_period", &i, &o);
    }
    // Inventaire de reprise sur noms tirés, budgets.
    for _ in 0..600 {
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let cfg = settings(&mut g, &dir);
        let mut i = W::new();
        i.t(matches!(cfg.period, RinexPeriod::Daily) as u8);
        let nd = g.below(4).max(1);
        i.t(nd);
        for _ in 0..nd {
            let day = *g.pick(&["20261106", "20261106", "20261106", "20261107", "2026110", "x2026110", "19700101"]);
            let nf = 1 + g.below(5);
            i.x(day.as_bytes()).t(nf);
            let d = dir.join(day);
            let _ = std::fs::create_dir_all(&d);
            for _ in 0..nf {
                let s = *g.pick(&[1_793_959_200i64, 1_793_962_800, 1_793_966_400, 1_793_923_200, 1_793_959_201, 0, 3600]);
                let name = match g.below(5) {
                    0 => format!(".spool-0{s}.rtcm"),
                    1 => "autre.rnx".to_string(),
                    _ => format!(".spool-{s}.rtcm"),
                };
                let dirent = g.chance(1, 10);
                i.x(name.as_bytes()).b(dirent);
                if dirent {
                    let _ = std::fs::create_dir(d.join(&name));
                } else {
                    let _ = std::fs::write(d.join(&name), b"x");
                }
            }
        }
        let now = *g.pick(&[1_793_966_400i64, 1_793_962_800, i64::MAX]);
        let entries = *g.pick(&[16_384usize, 16_384, 16_384, 5, 3, 1, 0]);
        let cands = *g.pick(&[32usize, 32, 32, 2, 1, 0]);
        let after = *g.pick(&[-1i64, 1_793_959_200]);
        i.t(now).t(entries).t(cands).t(after);
        let mut o = W::new();
        match rx::recovery_inventory_after(&cfg, now, entries, cands, after) {
            Ok((v, partial)) => {
                o.t(v.len()).b(partial);
                for c in v {
                    o.t(c.start).x(c.name.to_string_lossy().as_bytes());
                }
            }
            Err(e) => {
                o.t("E").x(err_txt(&e).as_bytes());
            }
        }
        c.case("st_rinex_inventory", &i, &o);
    }
    // Journal des envois.
    for _ in 0..400 {
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let mut i = W::new();
        let pre = *g.pick(&[0u64, 0, 100, 8 * 1024 * 1024 - 50, 8 * 1024 * 1024 - 5000, 8 * 1024 * 1024 + 1]);
        let lien = g.chance(1, 15);
        i.t(pre).b(lien);
        if lien {
            std::os::unix::fs::symlink("/dev/null", dir.join(rx::PUSH_JOURNAL)).unwrap();
        } else if pre > 0 {
            let f = std::fs::File::create(dir.join(rx::PUSH_JOURNAL)).unwrap();
            f.set_len(pre).unwrap();
        }
        let n = 1 + g.below(4);
        i.t(n);
        let mut o = W::new();
        for _ in 0..n {
            let size = *g.pick(&[10usize, 100, 16_000, 16_300, 20_000]);
            let line = serde_json::json!({
                "at_utc": "2026-11-21T09:30:00Z", "file": "MABA00FRA_R_20263051000_01H_01S_MO.rnx.gz",
                "to": "depot:rinex/20261031/x", "ok": g.chance(1, 2),
                "error": if g.chance(1, 2) { serde_json::Value::Null } else { serde_json::json!("é".repeat(size / 2)) },
            });
            i.x(line.to_string().as_bytes());
            match rx::append_push_journal(&dir, &line) {
                Ok(()) => {
                    o.t("ok");
                }
                Err(e) => {
                    o.t("E").x(e.to_string().as_bytes());
                }
            }
        }
        let p = dir.join(rx::PUSH_JOURNAL);
        let m = std::fs::symlink_metadata(&p).map(|m| m.len()).unwrap_or(0);
        o.t(m);
        if !lien && m < 1_000_000 {
            o.x(&std::fs::read(&p).unwrap_or_default());
        }
        c.case("st_rinex_journal", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&dir);
}

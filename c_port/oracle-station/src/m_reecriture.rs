//! Réécritures de `station.toml` par toml_edit : `correction::rewrite_config` (et
//! `rewrite_snapshot` qu'elle appelle), sur un vrai dossier. La copie gardée est relue et son nom
//! vérifié (`station.toml.avant-correction-…`), puis remplacé par « B ».

use crate::m_tedit;
use crate::m_toml;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;

use station_core::config::StationRewrite;
use station_core::advice as adv;
use station_core::correction as co;

pub fn base(nom: &str) -> std::path::PathBuf {
    std::path::PathBuf::from(format!("/tmp/essai-0/station-b3-oracle-{nom}-{}", std::process::id()))
}

/// Contenu du dossier après l'opération : station.toml, puis la copie (nom vérifié).
pub fn etat(o: &mut W, dir: &std::path::Path, backup: Option<&std::path::Path>, kind: &str) {
    o.x(&std::fs::read(dir.join("station.toml")).unwrap_or_default());
    let mut autres: Vec<String> = std::fs::read_dir(dir)
        .unwrap()
        .flatten()
        .map(|e| e.file_name().to_string_lossy().into_owned())
        .filter(|n| n != "station.toml")
        .collect();
    autres.sort();
    o.t(autres.len());
    for n in &autres {
        let pre = format!("station.toml.avant-{kind}-");
        o.b(n.starts_with(&pre) && n.len() == pre.len() + 16 + 1 + 36);
        o.x(&std::fs::read(dir.join(n)).unwrap_or_default());
    }
    if let Some(b) = backup {
        o.b(b.parent() == Some(dir) && b.file_name().map(|f| autres.iter().any(|a| a.as_str() == f.to_string_lossy())).unwrap_or(false));
    }
    // Secrets écrits (dossier 0700, fichiers 0600).
    use std::os::unix::fs::PermissionsExt;
    let sd = dir.join("secrets");
    if let Ok(m) = std::fs::metadata(&sd) {
        o.t("sec").t(m.permissions().mode() & 0o777);
        let mut v: Vec<String> = std::fs::read_dir(&sd).unwrap().flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect();
        v.sort();
        o.t(v.len());
        for n in &v {
            let m = std::fs::metadata(sd.join(n)).map(|m| m.permissions().mode() & 0o777).unwrap_or(0);
            o.x(n.as_bytes()).t(m).x(&std::fs::read(sd.join(n)).unwrap_or_default());
        }
    }
}

fn coord(g: &mut Rng, ecef: bool) -> [f64; 3] {
    let r = |g: &mut Rng, m: f64| -> f64 {
        match g.below(30) {
            0 => g.f64_any(),
            1 => *g.pick(&[f64::NAN, f64::INFINITY, 0.0, -0.0, 1e300]),
            2 => (g.f64_in(m) * 1e4).round() / 1e4,
            _ => g.f64_in(m),
        }
    };
    if ecef {
        [4.2e6 + r(g, 1e5), 1.7e5 + r(g, 1e5), 4.78e6 + r(g, 1e5)]
    } else {
        [r(g, 90.0), r(g, 180.0), r(g, 3000.0)]
    }
}

pub fn correction<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xC0EC);
    let fx = m_toml::fixtures();
    let dir = base("rw");
    for k in 0..4000 {
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let text = match k % 9 {
            0 if !fx.is_empty() => fx[k / 9 % fx.len()].clone(),
            1 => {
                let d = m_tedit::doc_station(&mut g);
                m_toml::alterer(&mut g, &d)
            }
            2 => m_tedit::doc_station(&mut g),
            _ => m_tedit::doc_station_opt(&mut g, true),
        };
        let path = dir.join("station.toml");
        std::fs::write(&path, &text).unwrap();
        let pipe = *g.pick(&["base", "base", "a", "b", "zz", "é"]);
        let mode = g.below(8);
        let (he, hl) = match mode {
            0 => (false, false),
            1 => (true, true),
            2 | 3 | 4 => (true, false),
            _ => (false, true),
        };
        let e = coord(&mut g, true);
        let l = coord(&mut g, false);
        let mut i = W::new();
        i.x(text.as_bytes()).x(pipe.as_bytes()).b(he).f(e[0]).f(e[1]).f(e[2]).b(hl).f(l[0]).f(l[1]).f(l[2]);
        let new = StationRewrite { ecef: he.then_some(e), llh: hl.then_some(l), ..Default::default() };
        let mut o = W::new();
        match co::rewrite_config(&path, pipe, &new) {
            Ok(b) => {
                o.t("ok");
                etat(&mut o, &dir, Some(&b), "correction");
            }
            Err(e) => {
                o.t("E").x(crate::m_keyrot::json_class(&e).as_bytes());
                etat(&mut o, &dir, None, "correction");
            }
        }
        c.case("st_correction_rewrite", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&dir);
}

fn patch_out(o: &mut W, p: &Option<adv::Patch>, mp: &str) {
    match p {
        None => {
            o.t("none");
        }
        Some(p) => {
            match p {
                adv::Patch::DropTypes { types } => {
                    o.t("drop").t(types.len());
                    for t in types {
                        o.t(t);
                    }
                }
                adv::Patch::GlonassBiases { value } => {
                    o.t("glo").x(value.as_bytes());
                }
            }
            match p.check() {
                Ok(()) => o.t("ok"),
                Err(e) => o.t("E").x(e.to_string().as_bytes()),
            };
            o.x(p.describe(mp).as_bytes());
        }
    }
}

fn station_patch(g: &mut Rng) -> serde_json::Value {
    use serde_json::json;
    let types = |g: &mut Rng| -> serde_json::Value {
        let n = g.below(5);
        let v: Vec<serde_json::Value> = (0..n)
            .map(|_| g.pick(&[json!(1004), json!(1012), json!(1230), json!(1005), json!(1033), json!(1300), json!(1001), json!(1299), json!(65535), json!(65536), json!(-1), json!(1004.0), json!("1004")]).clone())
            .collect();
        json!(v)
    };
    match g.below(12) {
        0 => json!({"op": "glonass_biases", "value": *g.pick(&["aligned", "biais", ""])}),
        1 => json!({"op": "glonass_biases", "value": 1}),
        2 => json!({"op": "drop_types"}),
        3 => json!({"op": "drop_types", "types": types(g), "extra": 1}),
        4 => json!({"op": *g.pick(&["rm_rf", "Drop_types", "", "glonass"]), "path": "/"}),
        5 => json!(["drop_types", types(g)]),
        6 => json!(["glonass_biases", "aligned"]),
        7 => g.pick(&[json!(["drop_types"]), json!(["drop_types", [1004], 1]), json!([0, [1004]]), json!({"op": 0, "types": [1004]}), json!(null), json!("drop_types"), json!({"types": [1004]}), json!({})]).clone(),
        _ => json!({"op": "drop_types", "types": types(g)}),
    }
}

pub fn advice<O: Write>(c: &mut Corpus<O>) {
    use serde_json::json;
    let mut g = Rng(0xAD71);
    for _ in 0..6000 {
        let n = g.below(5);
        let codes = ["glonass_bias_missing", "legacy_obs_duplicate", "x", "antenna_generic"];
        let mut f = Vec::new();
        for _ in 0..n {
            let mut e = json!({"code": *g.pick(&codes)});
            if g.chance(4, 5) {
                e["station_patch"] = station_patch(&mut g);
            }
            if g.chance(1, 15) {
                e["code"] = json!(5);
            }
            f.push(e);
        }
        let v = match g.below(15) {
            0 => json!({"findings": "x"}),
            1 => json!([]),
            _ => json!({"findings": f}),
        };
        let code = *g.pick(&codes);
        let mp = *g.pick(&["MABASE", "é", ""]);
        let mut i = W::new();
        i.x(v.to_string().as_bytes()).x(code.as_bytes()).x(mp.as_bytes());
        let mut o = W::new();
        patch_out(&mut o, &adv::find_patch(&v, code), mp);
        c.case("st_advice_find", &i, &o);
    }
    let fx = m_toml::fixtures();
    let dir = base("adv");
    let ds = dir.to_string_lossy().into_owned();
    let mut k = 0usize;
    let mut n = 0;
    while n < 4000 {
        k += 1;
        let text = match k % 9 {
            0 if !fx.is_empty() => fx[k / 9 % fx.len()].clone(),
            1 => {
                let d = m_tedit::doc_station(&mut g);
                m_toml::alterer(&mut g, &d)
            }
            2 => m_tedit::doc_station(&mut g),
            _ => m_tedit::doc_station_opt(&mut g, true),
        };
        n += 1;
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("station.toml");
        std::fs::write(&path, &text).unwrap();
        let pipe = *g.pick(&["base", "base", "a", "b", "zz"]);
        let mp = *g.pick(&["MABASE", "MABASE", "AUTRE", "NULLE"]);
        let master = g.chance(1, 2);
        let p = if g.chance(1, 2) {
            adv::Patch::GlonassBiases { value: (*g.pick(&["aligned", "aligned", "aligned", "x"])).into() }
        } else {
            let nt = g.below(4);
            adv::Patch::DropTypes { types: (0..nt).map(|_| *g.pick(&[1004u16, 1012, 1230, 1077, 1005, 1300])).collect() }
        };
        let pj = serde_json::to_string(&p).unwrap();
        let mut i = W::new();
        i.x(text.as_bytes()).b(master).x(pipe.as_bytes()).x(mp.as_bytes()).x(pj.as_bytes());
        let ed = if master { station_core::Edition::Master } else { station_core::Edition::Station };
        let mut o = W::new();
        match adv::rewrite_config(&path, ed, pipe, mp, &p) {
            Ok(b) => {
                o.t("ok");
                etat(&mut o, &dir, Some(&b), "conseil");
            }
            Err(e) => {
                o.t("E").x(crate::m_keyrot::json_class(&e).replace(&ds, "D").as_bytes());
                etat(&mut o, &dir, None, "conseil");
            }
        }
        c.case("st_advice_rewrite", &i, &o);
    }
    for _ in 0..1000 {
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let nj = g.below(4);
        let mut i = W::new();
        if g.chance(1, 3) {
            std::fs::write(dir.join(adv::JOURNAL_FILE), b"{\"a\":1}\nnon\n\xff\n").unwrap();
            i.b(true);
        } else {
            i.b(false);
        }
        i.t(nj);
        for _ in 0..nj {
            let pipe = *g.pick(&["base", "é"]);
            let code = *g.pick(&["glonass_bias_missing", "x\"y"]);
            let p = if g.chance(1, 2) {
                adv::Patch::GlonassBiases { value: "aligned".into() }
            } else {
                adv::Patch::DropTypes { types: vec![1004, 1012] }
            };
            let what = p.describe("MP");
            let backup = *g.pick(&["/a/station.toml.avant-conseil-1", "b", "/", ".."]);
            i.x(pipe.as_bytes()).x(code.as_bytes()).x(serde_json::to_string(&p).unwrap().as_bytes()).x(what.as_bytes()).x(backup.as_bytes());
            adv::journal(&dir, pipe, code, &p, &what, std::path::Path::new(backup));
        }
        let nr = g.below(6) as usize;
        i.t(nr);
        let v = adv::read_journal(&dir, nr);
        let mut o = W::new();
        o.x(crate::m_correction::normalise_at(&serde_json::to_string(&v).unwrap()).as_bytes());
        c.case("st_advice_journal", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&dir);
}

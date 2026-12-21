//! Parité de l'écriture de la configuration et de l'assistant sans réseau : `toml::to_string_pretty`
//! sur des configurations tirées (`scl_toml`), `setup::build_config` sur des demandes
//! d'enregistrement tirées (`scl_build`), `setup::add_receiver` sur un vrai fichier (`scl_add` :
//! configuration complète, identifiant de la chaîne ajoutée, copie `.avant-ajout`).

use std::io::Write;

use gnss_codec::geo::Llh;
use station_core::config::Config;
use station_core::setup::{add_receiver, build_config, CasterReq, SaveReq, SetupInput};
use station_core::Edition;

use crate::gen_config::document;
use crate::tok::{Corpus, Rng, W};

fn pretty(o: &mut W, c: &Config) {
    match toml::to_string_pretty(c) {
        Ok(t) => {
            o.x(t.as_bytes());
        }
        Err(e) => {
            o.t("E").x(e.to_string().as_bytes());
        }
    }
}

pub fn toml<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5c1_7041);
    let mut ok = 0;
    for _ in 0..20000 {
        let t = document(&mut g);
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        match Config::parse(&t) {
            Ok(cfg) => {
                ok += 1;
                pretty(&mut o, &cfg);
            }
            Err(_) => {
                o.t("E");
            }
        }
        c.case("scl_toml", &i, &o);
    }
    eprintln!("scl_toml : {ok} configurations écrites sur 20000");
}

const TEXTES: &[&str] = &[
    "", " ", "Base", "  Ma base  ", "é", "日本語のステーション名はとても長いですがそれでも六十四文字を超えるまで続けてみましょうかねえ、まだまだ足りません、もう少しです",
    "a\"b", "x'y", "l1\nl2", "/dev/ttyACM0", "/dev/serial/by-id/usb-u-blox_AG_-_www.u-blox.com_u-blox_GNSS_receiver-if00",
    "192.168.1.10:5015", "caster.centipede.fr", "  MP1 ", "MP1", "RTCM3 base", "\t", "ETRS89", "ITRF2014 époque 2026.8",
];

fn txt(g: &mut Rng) -> String {
    (*g.pick(TEXTES)).to_string()
}

fn opt(g: &mut Rng, i: &mut W) -> Option<String> {
    if g.chance(1, 2) {
        i.b(false);
        None
    } else {
        let s = txt(g);
        i.b(true).x(s.as_bytes());
        Some(s)
    }
}

/// Demande d'enregistrement tirée ; ses champs sont écrits dans i dans l'ordre que lit le C.
fn save_req(g: &mut Rng, i: &mut W) -> SaveReq {
    let name = txt(g);
    i.x(name.as_bytes());
    let key = if g.chance(1, 3) {
        let k = (*g.pick(&[
            "",
            "  ",
            "ed25519:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=",
            " ed25519:11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo= ",
            "ed25519:11qYAYKxCrfVS/7TyWQHOg7hcvPapiMlrwIaaPcHURo=",
            "ed25519:xyz",
            "rsa:abc",
        ]))
        .to_string();
        i.b(true).x(k.as_bytes());
        Some(k)
    } else {
        i.b(false);
        None
    };
    let tcp = g.chance(1, 3);
    i.b(tcp);
    let input = if tcp {
        let a = txt(g);
        i.x(a.as_bytes());
        SetupInput::Tcp { address: a }
    } else {
        let d = txt(g);
        i.x(d.as_bytes());
        let baud = if g.chance(1, 2) { Some(*g.pick(&[9600u32, 115200, 460800, 0, u32::MAX])) } else { None };
        match baud {
            Some(b) => i.b(true).t(b),
            None => i.b(false),
        };
        SetupInput::Serial { device: d, baud }
    };
    let position = if g.chance(2, 3) {
        let (a, b, h) = (g.f64_in(95.0), g.f64_in(190.0), g.f64_in(10000.0));
        let p = Llh {
            lat: *g.pick(&[45.123456789123, -90.0, 90.0, 90.0000001, 0.0, -0.0, a]),
            lon: *g.pick(&[2.98765432155, 180.0, -180.0, -180.5, b]),
            h: *g.pick(&[123.45678, -500.0, 9000.0, 9000.1, -500.01, h, 1e-5]),
        };
        i.b(true).f(p.lat).f(p.lon).f(p.h);
        Some(p)
    } else {
        i.b(false);
        None
    };
    let station_id = if g.chance(1, 2) {
        let v = *g.pick(&[0u16, 1, 4095, 4096, u16::MAX]);
        i.b(true).t(v);
        Some(v)
    } else {
        i.b(false);
        None
    };
    let antenna = opt(g, i);
    let frame = opt(g, i);
    let origin = opt(g, i);
    let host = txt(g);
    let port = *g.pick(&[2101u16, 0, 443, 65535]);
    let mountpoint = txt(g);
    i.x(host.as_bytes()).t(port).x(mountpoint.as_bytes());
    let user = opt(g, i);
    let password = (*g.pick(&["pw", "", "mot de passe", "p\"w"])).to_string();
    let version = *g.pick(&[1u8, 2, 0, 3, 255]);
    let tls = g.chance(1, 3);
    i.x(password.as_bytes()).t(version).b(tls);
    SaveReq {
        name,
        update_signing_key: key,
        input,
        position,
        station_id,
        antenna,
        frame,
        origin,
        caster: CasterReq { host, port, mountpoint, user, password, version, tls },
    }
}

pub fn build<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5c1_b11d);
    for _ in 0..8000 {
        let mut i = W::new();
        let r = save_req(&mut g, &mut i);
        let mut o = W::new();
        match build_config(&r) {
            Ok(cfg) => pretty(&mut o, &cfg),
            Err(e) => {
                o.t("E").x(format!("{e:#}").as_bytes());
            }
        }
        c.case("scl_build", &i, &o);
    }
}

pub fn add<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5c1_add0);
    let dir = std::env::temp_dir().join(format!("scl-oracle-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let path = dir.join("station.toml");
    let bak = dir.join("station.toml.avant-ajout");
    let mut n = 0;
    while n < 3000 {
        let t = document(&mut g);
        let master = g.chance(1, 2);
        let ed = if master { Edition::Master } else { Edition::Station };
        // configurations d'origine valides seulement (l'assistant les a déjà vérifiées)
        let Ok(base) = Config::parse(&t) else { continue };
        if base.validate(ed).is_err() && !g.chance(1, 10) {
            continue;
        }
        n += 1;
        let mut i = W::new();
        i.x(t.as_bytes()).b(master);
        let r = save_req(&mut g, &mut i);
        let mut o = W::new();
        match build_config(&r) {
            Err(_) => {
                o.t("B");
            }
            Ok(new) => {
                let _ = std::fs::remove_file(&bak);
                std::fs::write(&path, &t).unwrap();
                match add_receiver(&path, new, ed) {
                    Ok((full, id)) => {
                        o.x(id.as_bytes());
                        pretty(&mut o, &full);
                        o.b(std::fs::read(&bak).ok().as_deref() == Some(t.as_bytes()));
                    }
                    Err(e) => {
                        o.t("E").x(format!("{e:#}").as_bytes()).b(bak.exists());
                    }
                }
            }
        }
        c.case("scl_add", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&dir);
}

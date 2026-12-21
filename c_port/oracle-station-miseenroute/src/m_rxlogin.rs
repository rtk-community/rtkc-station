//! Parité de `rxlogin.rs` : `RxLogin::new`, `parse`, `from_command_file`, `command_line`,
//! `label`, `mask`, `file_text`, `login_reply`, appelés tels quels ; `load` et `save` sur un vrai
//! dossier (scénario décrit dans l'entrée, refait par le programme d'essai C ; le dossier est
//! remplacé par `@` dans les textes).

use std::io::Write;
use std::os::unix::fs::PermissionsExt;

use station_core::rxlogin::{login_reply, RxLogin};

use crate::tok::{Corpus, Rng, W};

const MORCEAUX: &[&str] = &[
    "login", "LOGIN", "Lgi", "lgi", "logout", ",", ", ", " ,", "base", "motdepasse-1", "Usine", "usine-2", " ", "\t",
    "\r", "\n", "\r\n", "\u{a0}", "\u{3000}", "\u{85}", "\u{7f}", "\u{1}", "é", "Σ", "#", "$R:", "$R?", "$r:", "$R", ": ",
    "Invalid password", "setPVTMode, Static", "USB1> ", "x", "0123456789012345678901234567890123456789", "a,b",
];

fn texte(g: &mut Rng, max: u64) -> String {
    let n = g.below(max + 1);
    let mut s = String::new();
    for _ in 0..n {
        s.push_str(g.pick(MORCEAUX));
    }
    s
}

fn champ(g: &mut Rng) -> String {
    match g.below(6) {
        0 => texte(g, 3),
        1 => "u".repeat(g.below(70) as usize + 1),
        _ => {
            let a = ["base", "admin", "Σοφία", "motdepasse-1", "p@ss w0rd", "x"];
            g.pick(&a).to_string()
        }
    }
}

fn sortie_login(o: &mut W, l: &RxLogin) {
    o.b(true).x(l.user.as_bytes()).x(l.command_line().as_bytes()).x(l.label().as_bytes()).x(l.file_text().as_bytes());
}

pub fn simples<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x7810_9a11);
    for _ in 0..3000 {
        let (u, p) = (champ(&mut g), champ(&mut g));
        let mut i = W::new();
        i.x(u.as_bytes()).x(p.as_bytes());
        let mut o = W::new();
        match RxLogin::new(&u, &p) {
            Ok(l) => {
                sortie_login(&mut o, &l);
                let t = texte(&mut g, 8) + &p + &texte(&mut g, 4) + &p;
                i.x(t.as_bytes());
                o.x(l.mask(&t).as_bytes());
            }
            Err(e) => {
                i.x(b"");
                o.b(false).x(format!("{e:#}").as_bytes());
            }
        }
        c.case("sm_rxl_new", &i, &o);
    }
    for k in 0..4000 {
        let t = match k % 4 {
            0 => texte(&mut g, 12),
            1 => format!("{}\n{}\n", champ(&mut g), champ(&mut g)),
            2 => format!("{}login, {}, {}{}\n{}", texte(&mut g, 3), champ(&mut g), champ(&mut g), texte(&mut g, 3), texte(&mut g, 6)),
            _ => format!("{}\r\n{}{}\n\n", champ(&mut g), texte(&mut g, 2), champ(&mut g)),
        };
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        match RxLogin::parse(&t) {
            Ok(l) => sortie_login(&mut o, &l),
            Err(e) => {
                o.b(false).x(format!("{e:#}").as_bytes());
            }
        }
        match RxLogin::from_command_file(&t) {
            Some(l) => sortie_login(&mut o, &l),
            None => {
                o.none();
            }
        }
        c.case("sm_rxl_parse", &i, &o);
    }
    for _ in 0..3000 {
        let l = RxLogin::new(g.pick(&["base", "Σ", "admin"]), g.pick(&["motdepasse-1", "pw", "Σx", "a b"])).unwrap();
        let rx = texte(&mut g, 14);
        let mut i = W::new();
        i.x(l.file_text().as_bytes()).x(rx.as_bytes());
        let mut o = W::new();
        match login_reply(&l, &rx) {
            None => o.t(0),
            Some(Ok(())) => o.t(1),
            Some(Err(t)) => o.t(-1).x(t.as_bytes()),
        };
        c.case("sm_rxl_reply", &i, &o);
    }
}

fn masque(s: &str, d: &str) -> String {
    s.replace(d, "@")
}

/// Scénarios sur disque : 0 rien, 1 fichier (mode, contenu), 2 dossier à la place du fichier,
/// 3 lien cassé ; puis `save` (si `secrets` est un fichier : échec) et relecture.
pub fn fichiers<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x7810_f11e);
    let d = format!("/tmp/essai-0/sm-oracle-rxl-{}", std::process::id());
    let dp = std::path::Path::new(&d);
    for k in 0..400 {
        let _ = std::fs::remove_dir_all(dp);
        std::fs::create_dir_all(dp.join("secrets")).unwrap();
        let f = dp.join("secrets").join("septentrio-login");
        let kind = k % 4;
        let mode = *g.pick(&[0o600u32, 0o644, 0o640, 0o400, 0o604, 0o700]);
        let body: Vec<u8> = match g.below(5) {
            0 => vec![0xff, 0xfe, b'a', b'\n'],
            1 => texte(&mut g, 8).into_bytes(),
            _ => format!("{}\n{}\n", champ(&mut g), champ(&mut g)).into_bytes(),
        };
        let mut i = W::new();
        i.t(kind).t(mode).x(&body);
        match kind {
            1 => {
                std::fs::write(&f, &body).unwrap();
                std::fs::set_permissions(&f, std::fs::Permissions::from_mode(mode)).unwrap();
            }
            2 => {
                std::fs::create_dir(&f).unwrap();
                std::fs::set_permissions(&f, std::fs::Permissions::from_mode(mode)).unwrap();
            }
            3 => std::os::unix::fs::symlink("/nulle-part/absent", &f).unwrap(),
            _ => {}
        }
        let mut o = W::new();
        match RxLogin::load(dp) {
            Ok(None) => o.t(0),
            Ok(Some(l)) => {
                o.t(1);
                sortie_login(&mut o, &l);
                &mut o
            }
            Err(e) => o.t(-1).x(masque(&format!("{e:#}"), &d).as_bytes()),
        };
        // save : secrets remplacé par un fichier une fois sur cinq
        let _ = std::fs::remove_dir_all(dp);
        std::fs::create_dir_all(dp).unwrap();
        let bloque = g.chance(1, 5);
        i.b(bloque);
        if bloque {
            std::fs::write(dp.join("secrets"), b"x").unwrap();
        }
        let l = RxLogin::new(g.pick(&["base", "Σ"]), g.pick(&["motdepasse-1", "a b"])).unwrap();
        i.x(l.file_text().as_bytes());
        match l.save(dp) {
            Ok(p) => {
                let m = std::fs::metadata(&p).unwrap().permissions().mode() & 0o777;
                let dm = std::fs::metadata(dp.join("secrets")).unwrap().permissions().mode() & 0o777;
                o.b(true).x(masque(&p.display().to_string(), &d).as_bytes()).t(m).t(dm);
                o.x(&std::fs::read(&p).unwrap());
                match RxLogin::load(dp) {
                    Ok(Some(r)) => o.b(r == l),
                    _ => o.b(false),
                };
            }
            Err(e) => {
                o.b(false).x(masque(&format!("{e:#}"), &d).as_bytes());
            }
        }
        c.case("sm_rxl_fichier", &i, &o);
    }
    let _ = std::fs::remove_dir_all(dp);
}

//! uiauth.rs et actionsession.rs : `verify_hash` (PBKDF2-HMAC-SHA256, lignes fabriquées avec
//! `ring` à peu de tours), `parse_basic`, `hash_password` (refus), `Login::check_at` (cache des
//! mots de passe admis, verrou après 10 échecs en une minute), `fingerprint`, `cookie_token`,
//! `set_cookie`, et `Sessions` (load, validate, revoke_*, rekey, list, fichier réécrit) sur un
//! vrai dossier.

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use base64::Engine;
use std::io::Write;
use std::num::NonZeroU32;
use std::path::Path;
use std::time::{Duration, Instant};
use station_core::actionsession::{cookie_token, fingerprint, set_cookie, Sessions};
use station_core::uiauth::{hash_password, parse_basic, verify_hash, Login, Verdict};

fn b64(b: &[u8]) -> String {
    base64::engine::general_purpose::STANDARD.encode(b)
}

fn ligne(g: &mut Rng, pw: &str, iters: u32, sel: usize) -> String {
    let salt = g.bytes(sel);
    let mut out = [0u8; 32];
    ring::pbkdf2::derive(ring::pbkdf2::PBKDF2_HMAC_SHA256, NonZeroU32::new(iters.max(1)).unwrap(), &salt, pw.as_bytes(), &mut out);
    format!("pbkdf2-sha256${iters}${}${}", b64(&salt), b64(&out))
}

const MDP: [&str; 8] = ["motdepasse", "station-é😀", "", "x", "12345678", "Pa$$w0rd:x", " espace ", "\u{0}nul\u{0}"];

fn alterer(g: &mut Rng, l: &str) -> String {
    let mut s = l.to_string();
    match g.below(14) {
        0 => s = s.replacen("pbkdf2-sha256", g.pick(&["pbkdf2-sha512", "PBKDF2-SHA256", ""]), 1),
        1 => s.push_str(g.pick(&["$", "$x", "\n", "  ", "\r\n"])),
        2 => s = format!("{}{s}", g.pick(&[" ", "\n", "\t"])),
        3 => {
            let parts: Vec<&str> = s.split('$').collect();
            if parts.len() == 4 {
                let it = *g.pick(&["999", "1000", "10000000", "10000001", "4294967296", "-5", "+1000", "", "0", "1e3"]);
                s = format!("{}${it}${}${}", parts[0], parts[2], parts[3]);
            }
        }
        4 => s = s.replace('=', ""),
        5 => s = s.replace('+', "-"),
        6 => {
            let n = g.below(s.len() as u64 + 1) as usize;
            s.truncate(n);
            while !s.is_char_boundary(s.len()) {
                s.pop();
            }
        }
        7 => s = "x".repeat(g.below(1100) as usize + 900),
        8 => s = gen::chaine(g, 20),
        9 => {
            let parts: Vec<&str> = s.split('$').collect();
            if parts.len() == 4 {
                let k = *g.pick(&[31, 33, 0, 32]);
                s = format!("{}${}${}${}", parts[0], parts[1], parts[2], b64(&g.bytes(k)));
            }
        }
        _ => {}
    }
    s
}

fn w_verdict(o: &mut W, v: Verdict) {
    o.t(match v {
        Verdict::Ok => 0,
        Verdict::Refused => 1,
        Verdict::Locked => 2,
    });
}

#[derive(serde::Serialize)]
struct Ent {
    id: String,
    token_sha256: String,
    created_utc: String,
    last_seen_utc: String,
    peer: String,
    agent: String,
}

fn sha256_hex(b: &[u8]) -> String {
    ring::digest::digest(&ring::digest::SHA256, b).as_ref().iter().map(|x| format!("{x:02x}")).collect()
}

fn lire(p: &Path) -> Option<Vec<u8>> {
    std::fs::read(p).ok()
}

pub fn auth<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xA0_7E_57);
    // verify_hash.
    for _ in 0..3000 {
        let pw = if g.chance(1, 2) { (*g.pick(&MDP)).to_string() } else { gen::chaine(&mut g, 12) };
        let iters = *g.pick(&[1000, 1000, 1001, 1500, 999]);
        let sel = *g.pick(&[16, 16, 8, 64, 7, 65, 12]);
        let src = if g.chance(3, 4) { pw.clone() } else { (*g.pick(&MDP)).to_string() };
        let mut l = ligne(&mut g, &src, iters, sel);
        if g.chance(1, 3) {
            l = alterer(&mut g, &l);
        }
        let mut i = W::new();
        i.x(l.as_bytes()).x(pw.as_bytes());
        let mut o = W::new();
        match verify_hash(&l, &pw) {
            Ok(b) => o.t(1).b(b),
            Err(e) => o.t(0).x(format!("{e:#}").as_bytes()),
        };
        c.case("st_auth_verify", &i, &o);
    }
    // parse_basic.
    for _ in 0..3000 {
        let h = match g.below(5) {
            0 => gen::chaine(&mut g, 20),
            1 => format!("{}{}", g.pick(&["Basic ", "basic ", "BASIC ", "Basic", "Bearer "]), b64(format!("{}:{}", gen::chaine(&mut g, 4), gen::chaine(&mut g, 6)).as_bytes())),
            2 => {
                let k = g.below(12) as usize;
                format!("Basic {}", b64(&g.bytes(k)))
            }
            3 => format!("Basic {}{}{}", g.pick(&[" ", "\t", ""]), b64(gen::chaine(&mut g, 8).as_bytes()), g.pick(&[" ", "=", "", "\u{a0}", "\u{3000}"])),
            _ => format!("Basic {}", b64(format!("u:{}", g.pick(&MDP)).as_bytes()).trim_end_matches('=')),
        };
        let mut i = W::new();
        i.x(h.as_bytes());
        let mut o = W::new();
        match parse_basic(&h) {
            Some((u, p)) => o.t(1).x(u.as_bytes()).x(p.as_bytes()),
            None => o.t(0),
        };
        c.case("st_auth_basic", &i, &o);
    }
    // hash_password : refus sous 8 caractères ; sinon la ligne se vérifie.
    for _ in 0..300 {
        let pw = if g.chance(1, 2) { (*g.pick(&MDP)).to_string() } else { gen::chaine(&mut g, 10) };
        let mut i = W::new();
        i.x(pw.as_bytes());
        let mut o = W::new();
        match hash_password(&pw) {
            Ok(l) => o.t(1).b(verify_hash(&l, &pw).unwrap_or(false)).t(l.len()),
            Err(e) => o.t(0).x(format!("{e:#}").as_bytes()),
        };
        c.case("st_auth_hash", &i, &o);
    }
    // fingerprint, cookie_token, set_cookie.
    for _ in 0..3000 {
        let l = if g.chance(1, 8) { None } else { Some(gen::chaine(&mut g, 30)) };
        let cookie = match g.below(4) {
            0 => gen::chaine(&mut g, 30),
            1 => format!("a=b; rtkc_session={}; c=d", gen::chaine(&mut g, 10)),
            2 => format!("{}rtkc_session={}{}", g.pick(&["", " ", ";", "x=1;", "rtkc_session=;"]), g.pick(&["", "tok", "a=b", "é"]), g.pick(&["", ";", " ; y=2", "\t"])),
            _ => format!("rtkc_session = x; {}", g.pick(&["Rtkc_session=y", "rtkc_session=z", ""])),
        };
        let tok = gen::chaine(&mut g, 10);
        let https = g.chance(1, 2);
        let mut i = W::new();
        match &l {
            Some(s) => i.x(s.as_bytes()),
            None => i.none(),
        };
        i.x(cookie.as_bytes()).x(tok.as_bytes()).b(https);
        let mut o = W::new();
        o.x(fingerprint(l.as_deref()).as_bytes());
        match cookie_token(Some(&cookie)) {
            Some(t) => o.x(t.as_bytes()),
            None => o.none(),
        };
        o.x(set_cookie(&tok, https).as_bytes());
        c.case("st_auth_cookie", &i, &o);
    }
    // Login::check_at : suites de vérifications, instants en ms depuis un départ commun.
    for _ in 0..400 {
        let pw = (*g.pick(&["motdepasse", "station-é😀", "12345678"])).to_string();
        let stored = match g.below(6) {
            0 => None,
            1 => Some(String::new()),
            _ => Some(ligne(&mut g, &pw, 1000, 16)),
        };
        let login = Login::new("/nonexistent".into(), stored.clone(), false);
        let t0 = Instant::now();
        let mut i = W::new();
        match &stored {
            Some(s) => i.x(s.as_bytes()),
            None => i.none(),
        };
        let n = g.below(25) + 1;
        i.t(n);
        let mut o = W::new();
        o.b(login.configured());
        let mut t = 0u64;
        for _ in 0..n {
            t += match g.below(5) {
                0 => 0,
                1 => g.below(200),
                2 => g.below(5000),
                3 => g.below(61_000),
                _ => *g.pick(&[59_999, 60_000, 60_001, 1]),
            };
            let essai = if g.chance(1, 3) { pw.clone() } else { (*g.pick(&MDP)).to_string() };
            i.t(t).x(essai.as_bytes());
            w_verdict(&mut o, login.check_at(&essai, t0 + Duration::from_millis(t)));
        }
        c.case("st_auth_check", &i, &o);
    }
    // Sessions sur un vrai dossier.
    let racine = std::env::temp_dir().join(format!("modele-0/station-reseau-oracle-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&racine);
    for k in 0..600 {
        let base = racine.join(format!("s{k}"));
        let sec = base.join("secrets");
        std::fs::create_dir_all(&sec).unwrap();
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(&sec, std::fs::Permissions::from_mode(0o700)).unwrap();
        let fp = fingerprint(Some(*g.pick(&["ligne-a", "ligne-b"])));
        let fp_file = if g.chance(4, 5) { fp.clone() } else { fingerprint(Some("autre")) };
        let toks: Vec<String> = (0..g.below(20)).map(|j| format!("jeton-{k}-{j}-{}", gen::chaine(&mut g, 4))).collect();
        let ents: Vec<Ent> = toks
            .iter()
            .enumerate()
            .map(|(j, t)| Ent {
                id: format!("{:012x}", g.next() & 0xffff_ffff_ffff),
                token_sha256: sha256_hex(t.as_bytes()),
                created_utc: "2026-11-01T10:00:00Z".into(),
                last_seen_utc: format!("29{:02}-0{}-01T00:00:{:02}Z", g.below(100), 1 + g.below(9), j % 60),
                peer: gen::chaine(&mut g, 6),
                agent: gen::chaine(&mut g, 8),
            })
            .collect();
        let contenu = match g.below(10) {
            0 => gen::chaine(&mut g, 20).into_bytes(),
            1 => Vec::new(),
            _ => {
                let v = serde_json::json!({"fingerprint": fp_file, "sessions": ents});
                if g.chance(1, 2) {
                    serde_json::to_vec_pretty(&v).unwrap()
                } else {
                    serde_json::to_vec(&v).unwrap()
                }
            }
        };
        let present = g.chance(9, 10);
        let f = sec.join("sessions.json");
        if present {
            std::fs::write(&f, &contenu).unwrap();
            std::fs::set_permissions(&f, std::fs::Permissions::from_mode(0o600)).unwrap();
        }
        let mut i = W::new();
        i.x(fp.as_bytes()).b(present).x(&contenu);
        let s = Sessions::load(&base, fp.clone());
        let mut o = W::new();
        o.t(s.len());
        match lire(&f) {
            Some(b) => o.x(&b),
            None => o.none(),
        };
        let nops = g.below(8);
        i.t(nops);
        for _ in 0..nops {
            let op = g.below(6);
            i.t(op);
            match op {
                0 | 1 => {
                    let t = if !toks.is_empty() && g.chance(3, 4) { toks[g.below(toks.len() as u64) as usize].clone() } else { gen::chaine(&mut g, 30) };
                    i.x(t.as_bytes());
                    if op == 0 {
                        match s.validate(&t) {
                            Some(id) => o.x(id.as_bytes()),
                            None => o.none(),
                        };
                    } else {
                        o.b(s.revoke_token(&t));
                    }
                }
                2 => {
                    let id = if !ents.is_empty() && g.chance(3, 4) { ents[g.below(ents.len() as u64) as usize].id.clone() } else { "x".into() };
                    i.x(id.as_bytes());
                    o.b(s.revoke_id(&id));
                }
                3 => {
                    o.t(s.revoke_all());
                }
                4 => {
                    let f2 = fingerprint(Some(gen::chaine(&mut g, 5).as_str()));
                    i.x(f2.as_bytes());
                    o.t(s.rekey(f2));
                }
                _ => {
                    let cur = if !ents.is_empty() && g.chance(1, 2) { Some(ents[g.below(ents.len() as u64) as usize].id.clone()) } else { None };
                    match &cur {
                        Some(c) => i.x(c.as_bytes()),
                        None => i.none(),
                    };
                    o.x(serde_json::to_string(&s.list(cur.as_deref())).unwrap().as_bytes());
                }
            }
            match lire(&f) {
                Some(b) => o.x(&b),
                None => o.none(),
            };
        }
        c.case("st_auth_sessions", &i, &o);
        let _ = std::fs::remove_dir_all(&base);
    }
    let _ = std::fs::remove_dir_all(&racine);
}

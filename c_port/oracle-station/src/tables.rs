//! Tables Unicode du port C tirées de la bibliothèque standard de Rust elle-même
//! (`station-oracle --tables-unicode > station/src/st_unicode_tables.h`) : `char::to_uppercase`,
//! `char::to_lowercase`, `char::is_alphabetic`, `char::is_numeric`. Le corpus les vérifie ensuite
//! sur tous les points de code (famille `unicode`).

fn ranges(f: impl Fn(char) -> bool) -> Vec<(u32, u32)> {
    let mut out: Vec<(u32, u32)> = Vec::new();
    for cp in 0..=0x10FFFFu32 {
        let Some(c) = char::from_u32(cp) else { continue };
        if f(c) {
            match out.last_mut() {
                Some(r) if r.1 + 1 == cp => r.1 = cp,
                _ => out.push((cp, cp)),
            }
        }
    }
    out
}

fn mapping(f: impl Fn(char) -> Vec<char>) -> Vec<(u32, Vec<u32>)> {
    let mut out = Vec::new();
    for cp in 0..=0x10FFFFu32 {
        let Some(c) = char::from_u32(cp) else { continue };
        let m = f(c);
        if m != vec![c] {
            out.push((cp, m.into_iter().map(|c| c as u32).collect()));
        }
    }
    out
}

pub fn print() {
    println!("/* SPDX-License-Identifier: AGPL-3.0-or-later");
    println!(" * Copyright (C) 2024-2026 Jean-Charles Lavaux */");
    println!("/* Tables Unicode de la bibliothèque standard de Rust (rustc de l'oracle), générées par");
    println!(" * `station-oracle --tables-unicode` : ne pas modifier à la main. */");
    println!("#ifndef ST_UNICODE_TABLES_H");
    println!("#define ST_UNICODE_TABLES_H");
    println!("#include <stdint.h>");
    for (nom, m) in [
        ("ST_UPPER", mapping(|c| c.to_uppercase().collect())),
        ("ST_LOWER", mapping(|c| c.to_lowercase().collect())),
    ] {
        println!("static const struct {{ uint32_t cp; uint8_t n; uint32_t to[3]; }} {nom}[{}] = {{", m.len());
        for (cp, v) in &m {
            let mut t = v.clone();
            t.resize(3, 0);
            println!("    {{0x{cp:X}, {}, {{0x{:X}, 0x{:X}, 0x{:X}}}}},", v.len(), t[0], t[1], t[2]);
        }
        println!("}};");
    }
    for (nom, r) in [("ST_ALPHA", ranges(|c| c.is_alphabetic())), ("ST_NUMERIC", ranges(|c| c.is_numeric()))] {
        println!("static const uint32_t {nom}[{}][2] = {{", r.len());
        for (a, b) in &r {
            println!("    {{0x{a:X}, 0x{b:X}}},");
        }
        println!("}};");
    }
    // `{:?}` d'une chaîne : caractères écrits \u{…} (hors \t \r \n \\ \" \0).
    let esc = ranges(|c| {
        let d = format!("{:?}", c.to_string());
        d.starts_with("\"\\u{")
    });
    println!("static const uint32_t ST_DEBUG_ESC[{}][2] = {{", esc.len());
    for (a, b) in &esc {
        println!("    {{0x{a:X}, 0x{b:X}}},");
    }
    println!("}};");
    println!("#endif");
}

//! Analyse d'URL (url 2.5.8, WHATWG) et IDNA (idna 1.1.0, UTS 46 par idna_adapter 1.2.2 /
//! ICU4X 2.4) : tables tirées des mêmes bibliothèques (`--tables-idna` : correspondance UTS 46,
//! validation après Punycode, NFC/NFD, classes bidi, types de jonction, marques, virama), puis
//! corpus : correspondance et normalisation de chaînes tirées, `domain_to_ascii_cow` (liste URL),
//! `Url::parse` (composants) et `hub::check_url`.

use crate::tok::{Corpus, Rng, W};
use std::io::Write;

use icu_normalizer::{ComposingNormalizerBorrowed, DecomposingNormalizerBorrowed};
use icu_properties::props::CanonicalCombiningClass;
use icu_properties::CodePointMapData;
use idna_adapter::*;

fn chars_of(c: char) -> std::iter::Once<char> {
    std::iter::once(c)
}

fn all_chars() -> impl Iterator<Item = char> {
    (0u32..=0x10FFFF).filter_map(char::from_u32)
}

/// Table d'une correspondance par caractère : plages (début, fin, sorte) — 0 identité, 1 U+FFFD,
/// 2 retiré, 3 explicite — puis les explicites (point, début dans les données, longueur).
fn table_map(name: &str, f: &dyn Fn(char) -> Vec<char>) {
    let mut ranges: Vec<(u32, u32, u32)> = Vec::new();
    let mut expl: Vec<(u32, u32, u32)> = Vec::new();
    let mut data: Vec<u32> = Vec::new();
    for c in all_chars() {
        let m = f(c);
        let kind = if m == [c] {
            0
        } else if m == ['\u{FFFD}'] {
            1
        } else if m.is_empty() {
            2
        } else {
            expl.push((c as u32, data.len() as u32, m.len() as u32));
            data.extend(m.iter().map(|x| *x as u32));
            3
        };
        let cp = c as u32;
        match ranges.last_mut() {
            Some(r) if r.2 == kind && r.1 + 1 == cp => r.1 = cp,
            _ => ranges.push((cp, cp, kind)),
        }
    }
    println!("static const uint32_t {name}_RANGES[][3] = {{");
    for r in &ranges {
        println!("    {{0x{:X}, 0x{:X}, {}}},", r.0, r.1, r.2);
    }
    println!("}};");
    println!("static const uint32_t {name}_EXPL[][3] = {{");
    for e in &expl {
        println!("    {{0x{:X}, {}, {}}},", e.0, e.1, e.2);
    }
    println!("}};");
    println!("static const uint32_t {name}_DATA[] = {{");
    for ch in data.chunks(12) {
        println!("    {},", ch.iter().map(|x| format!("0x{x:X}")).collect::<Vec<_>>().join(", "));
    }
    println!("}};");
}

pub fn tables() {
    let a = Adapter::new();
    let nfc = ComposingNormalizerBorrowed::new_nfc();
    let nfd = DecomposingNormalizerBorrowed::new_nfd();
    let ccc = CodePointMapData::<CanonicalCombiningClass>::new();
    println!("/* SPDX-License-Identifier: AGPL-3.0-or-later");
    println!(" * Copyright (C) 2024-2026 Jean-Charles Lavaux */");
    println!("/* Tables IDNA (UTS 46) et NFC tirées de idna_adapter 1.2.2 / ICU4X 2.4 par");
    println!(" * `station-oracle --tables-idna` : ne pas modifier à la main. */");
    table_map("IDNA_MAP", &|c| a.map_normalize(chars_of(c)).collect());
    table_map("IDNA_NV", &|c| a.normalize_validate(chars_of(c)).collect());
    // NFD complet de chaque caractère.
    table_map("NFD", &|c| {
        let mut b = [0u8; 4];
        nfd.normalize(c.encode_utf8(&mut b)).chars().collect()
    });
    // Classes de combinaison canonique non nulles.
    println!("static const uint32_t CCC_RANGES[][3] = {{");
    let mut prev: Option<(u32, u32, u8)> = None;
    for c in all_chars() {
        let v = ccc.get(c).0;
        let cp = c as u32;
        match &mut prev {
            Some(r) if r.2 == v && r.1 + 1 == cp => r.1 = cp,
            _ => {
                if let Some(r) = prev {
                    if r.2 != 0 {
                        println!("    {{0x{:X}, 0x{:X}, {}}},", r.0, r.1, r.2);
                    }
                }
                prev = Some((cp, cp, v));
            }
        }
    }
    if let Some(r) = prev {
        if r.2 != 0 {
            println!("    {{0x{:X}, 0x{:X}, {}}},", r.0, r.1, r.2);
        }
    }
    println!("}};");
    // Compositions primaires : (a, b) -> c, hors Hangul.
    let mut pairs: Vec<(u32, u32, u32)> = Vec::new();
    for c in all_chars() {
        let cp = c as u32;
        if (0xAC00..=0xD7A3).contains(&cp) {
            continue;
        }
        let mut b = [0u8; 4];
        let s = c.encode_utf8(&mut b);
        if nfc.normalize(s) != *s {
            continue;
        }
        let d: Vec<char> = nfd.normalize(s).chars().collect();
        if d.len() < 2 {
            continue;
        }
        for k in (0..d.len()).rev() {
            let last = d[k];
            let rest: String = d.iter().enumerate().filter(|(j, _)| *j != k).map(|(_, x)| *x).collect();
            let first: Vec<char> = nfc.normalize(&rest).chars().collect();
            if first.len() != 1 {
                continue;
            }
            let two: String = [first[0], last].iter().collect();
            if nfc.normalize(&two) == *s {
                pairs.push((first[0] as u32, last as u32, cp));
                break;
            }
        }
    }
    pairs.sort();
    pairs.dedup();
    println!("static const uint32_t NFC_PAIRS[][3] = {{");
    for p in &pairs {
        println!("    {{0x{:X}, 0x{:X}, 0x{:X}}},", p.0, p.1, p.2);
    }
    println!("}};");
    // Propriétés : bits par plage.
    println!("static const uint32_t IDNA_PROP_RANGES[][3] = {{");
    let mut prev: Option<(u32, u32, u32)> = None;
    let flush = |r: (u32, u32, u32)| {
        if r.2 != 0 {
            println!("    {{0x{:X}, 0x{:X}, 0x{:X}}},", r.0, r.1, r.2);
        }
    };
    for c in all_chars() {
        let bc = a.bidi_class(c);
        let m = bc.to_mask();
        let jt = a.joining_type(c);
        let mut v = 0u32;
        v |= u32::from(bc.is_ltr());
        v |= u32::from(bc.is_nonspacing_mark()) << 1;
        v |= u32::from(bc.is_european_number()) << 2;
        v |= u32::from(bc.is_arabic_number()) << 3;
        v |= u32::from(m.intersects(RTL_MASK)) << 4;
        v |= u32::from(m.intersects(FIRST_BC_MASK)) << 5;
        v |= u32::from(m.intersects(LAST_LTR_MASK)) << 6;
        v |= u32::from(m.intersects(LAST_RTL_MASK)) << 7;
        v |= u32::from(m.intersects(MIDDLE_LTR_MASK)) << 8;
        v |= u32::from(m.intersects(MIDDLE_RTL_MASK)) << 9;
        v |= u32::from(jt.is_transparent()) << 10;
        v |= u32::from(jt.to_mask().intersects(LEFT_OR_DUAL_JOINING_MASK)) << 11;
        v |= u32::from(jt.to_mask().intersects(RIGHT_OR_DUAL_JOINING_MASK)) << 12;
        v |= u32::from(a.is_mark(c)) << 13;
        v |= u32::from(a.is_virama(c)) << 14;
        let cp = c as u32;
        match &mut prev {
            Some(r) if r.2 == v && r.1 + 1 == cp => r.1 = cp,
            _ => {
                if let Some(r) = prev {
                    flush(r);
                }
                prev = Some((cp, cp, v));
            }
        }
    }
    if let Some(r) = prev {
        flush(r);
    }
    println!("}};");
}

// ---- Corpus ------------------------------------------------------------------------------------

const PIECES: [&str; 64] = [
    "a", "b", "z", "Z", "M", "0", "9", "-", ".", "..", "xn--", "XN--", "xn--a", "xn--nxasmq6b", "xn--mnchen-3ya", "xn--ls8h",
    "xn--zca", "xn---", "xn--55qx5d", "xn--a-ecp.ru", "é", "É", "ß", "ς", "Σ", "İ", "ı", "ﬀ", "Ⅸ", "①", "ｅ", "。", "．", "\u{200D}",
    "\u{200C}", "\u{0301}", "\u{094D}", "क", "ب", "ا", "\u{0644}", "א", "١", "1", "\u{06F1}", "日本", "€", "😀", "\u{00AD}", "\u{FE0F}",
    "\u{E0001}", "\u{FFFD}", "%", "%41", "%c3%a9", "%2e", "%00", " ", "\t", "@", ":", "[", "]", "/",
];

fn piece_str(g: &mut Rng, n: u64) -> String {
    let mut s = String::new();
    for _ in 0..g.range_i(1, n as i64) {
        if g.chance(1, 8) {
            loop {
                let cp = match g.below(4) {
                    0 => g.below(0x80) as u32,
                    1 => g.below(0x800) as u32,
                    2 => g.below(0x10000) as u32,
                    _ => g.below(0x110000) as u32,
                };
                if let Some(c) = char::from_u32(cp) {
                    s.push(c);
                    break;
                }
            }
        } else {
            s.push_str(g.pick(&PIECES));
        }
    }
    s
}

fn domain(g: &mut Rng) -> String {
    match g.below(10) {
        0 => (*g.pick(&[
            "example.org", "EXAMPLE.ORG", "münchen.de", "MÜNCHEN.DE", "xn--mnchen-3ya.de", "straße.de", "ПРИМЕР.РФ", "日本語。ＪＰ", "a..b", ".", "",
            "127.0.0.1", "0x7f.1", "0300.0250.1.1", "1.2.3.4.5", "4294967296", "1.2.3.256", "999999999999", "1.2.3.", "a.1", "1.a", "0x", "09", "[::1]",
            "[1:2:3:4:5:6:7:8]", "[::ffff:1.2.3.4]", "[1::2::3]", "[::1", "[]", "a\u{200C}b.com", "\u{0628}\u{200C}\u{0628}.com", "ab\u{0301}.com",
            "\u{0301}a.com", "a-.com", "-a.com", "ab--c.com", "xn--a.com", "xn--ls8h.la", "a%2eb.com", "%xx.com", "a b.com", "a<b.com", "a^b.com",
            "a|b.com", "a\u{7F}b.com", "\u{05D0}1.com", "1\u{05D0}.com", "\u{05D0}a.com", "\u{0627}\u{0661}\u{06F1}.com",
        ]))
        .to_string(),
        _ => {
            let n = g.range_i(1, 4);
            (0..n).map(|_| piece_str(g, 5)).collect::<Vec<_>>().join(".")
        }
    }
}

fn url(g: &mut Rng) -> String {
    if g.chance(1, 12) {
        return piece_str(g, 12);
    }
    let scheme = *g.pick(&["https://", "http://", "HTTPS://", "https:", "https:/", "https:\\\\", "ws://", "file://", "file:", "file:///", "ftp://",
        "mailto:", "foo://", "foo:", "a+b-c.d:", "1a:", "", "//", "h ttps://", " https://", "\thttps://"]);
    let mut s = String::from(scheme);
    if g.chance(1, 6) {
        s.push_str(g.pick(&["user", "u:p", ":p", "u:", "@", "a@b", "é:%41"]));
        s.push('@');
    }
    s.push_str(&domain(g));
    if g.chance(1, 4) {
        s.push(':');
        s.push_str(g.pick(&["443", "80", "8443", "0", "65535", "65536", "", "a", "08", "4433x"]));
    }
    match g.below(4) {
        0 => {}
        1 => s.push('/'),
        _ => s.push_str(g.pick(&["/a/b", "/a/../b", "/./x", "/%2e%2E/y", "//x", "\\a\\b", "/a?b=c", "?q", "#f", "/é", "/a b", "/c:/x", "/..", "/a/.", "/<>"])),
    }
    if g.chance(1, 8) {
        s.push_str(g.pick(&["?", "?a=1&b='", "#", "#frag ment", "?q#f", "\t", "\n"]));
    }
    if g.chance(1, 10) {
        s.push_str(g.pick(&[" ", "\u{1}", "\u{A0}", "\u{2028}", "\\"]));
    }
    s
}

pub fn corpus<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x1D7A);
    let a = Adapter::new();
    let nfc = ComposingNormalizerBorrowed::new_nfc();
    for _ in 0..20000 {
        let s = piece_str(&mut g, 10);
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        let m: String = a.map_normalize(s.chars()).collect();
        let v: String = a.normalize_validate(s.chars()).collect();
        let n = nfc.normalize(&s).into_owned();
        o.x(m.as_bytes()).x(v.as_bytes()).x(n.as_bytes());
        c.case("st_idna_map", &i, &o);
    }
    for k in 0..30000 {
        let d = domain(&mut g);
        let mut b = d.clone().into_bytes();
        if k % 50 == 0 && !b.is_empty() {
            let j = g.below(b.len() as u64) as usize;
            b[j] = 0x80 | (g.below(0x40) as u8);
        }
        let mut i = W::new();
        i.x(&b);
        let mut o = W::new();
        match idna::domain_to_ascii_cow(&b, idna::AsciiDenyList::URL) {
            Ok(s) => {
                o.t("ok").x(s.as_bytes());
            }
            Err(_) => {
                o.t("E");
            }
        }
        c.case("st_idna", &i, &o);
    }
    for _ in 0..40000 {
        let s = url(&mut g);
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        match url::Url::parse(&s) {
            Ok(u) => {
                o.t("ok").x(u.as_str().as_bytes()).x(u.scheme().as_bytes()).x(u.username().as_bytes());
                match u.password() {
                    Some(p) => o.x(p.as_bytes()),
                    None => o.none(),
                };
                match u.host_str() {
                    Some(h) => o.x(h.as_bytes()),
                    None => o.none(),
                };
                o.ou(u.port().map(u64::from)).x(u.path().as_bytes());
                match u.query() {
                    Some(q) => o.x(q.as_bytes()),
                    None => o.none(),
                };
                match u.fragment() {
                    Some(f) => o.x(f.as_bytes()),
                    None => o.none(),
                };
                o.b(u.cannot_be_a_base());
            }
            Err(e) => {
                o.t("E").x(e.to_string().as_bytes());
            }
        }
        c.case("st_url", &i, &o);
        let mut o = W::new();
        match station_core::hub::check_url(&s) {
            Ok((tls, n)) => {
                o.t("ok").b(tls).x(n.as_bytes());
            }
            Err(e) => {
                o.t("E").x(e.to_string().as_bytes());
            }
        }
        c.case("st_check_url", &i, &o);
    }
    // Adresses de hub plausibles (pour atteindre l'acceptation).
    for _ in 0..8000 {
        let host = match g.below(6) {
            0 => (*g.pick(&["127.0.0.1", "127.1", "[::1]", "[0:0::1]", "10.0.0.1", "192.168.1.10", "localhost", "[::ffff:127.0.0.1]", "0x7f.0.0.1"])).to_string(),
            1 => format!("{}.{}", piece_str(&mut g, 3), g.pick(&["fr", "org", "xn--p1ai"])),
            _ => (*g.pick(&["hub.example.org", "HUB.Example.ORG", "münchen.de", "a-b.c-d.fr", "x.y", "hub-.example.org", "_h.example.org", "a..b", "hub.example.org.", "é.fr"])).to_string(),
        };
        let s = format!(
            "{}{}{}{}",
            g.pick(&["https://", "http://", "https://", "HTTP://"]),
            host,
            g.pick(&["", "", ":443", ":8443", ":0", ":80", ":"]),
            g.pick(&["", "/", "", "//", "/x"])
        );
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        match station_core::hub::check_url(&s) {
            Ok((tls, n)) => {
                o.t("ok").b(tls).x(n.as_bytes());
            }
            Err(e) => {
                o.t("E").x(e.to_string().as_bytes());
            }
        }
        c.case("st_check_url", &i, &o);
    }
}

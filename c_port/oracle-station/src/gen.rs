//! Générateurs partagés du corpus : chaînes, textes JSON valides et altérés.
#![allow(dead_code)]

use crate::tok::Rng;
use serde_json::{json, Value};

/// Morceaux de chaîne « intéressants » : ASCII, accents, espaces Unicode, contrôles, guillemets.
const BOUTS: [&str; 24] = [
    "a", "Z", "0", " ", "é", "ü", "\u{3000}", "\u{a0}", "\u{85}", "\u{200b}", "\u{feff}", "😀", "\"",
    "\\", "/", "\n", "\t", "\r", "\u{1}", "\u{1f}", "\u{7f}", "=", ":", "x",
];

pub fn chaine(g: &mut Rng, max: u64) -> String {
    let n = g.below(max + 1);
    let mut s = String::new();
    for _ in 0..n {
        if g.chance(1, 2) {
            s.push((b'a' + g.below(26) as u8) as char);
        } else {
            s.push_str(g.pick(&BOUTS));
        }
    }
    s
}

pub fn nombre(g: &mut Rng) -> Value {
    match g.below(8) {
        0 => json!(g.next()),
        1 => json!(g.next() as i64),
        2 => json!(g.range_i(-1000, 1000)),
        3 => json!(g.f64_any()),
        4 => json!(g.f64_in(1e6)),
        5 => json!((g.next() as f64) / 7.0),
        6 => json!(*g.pick(&[0.1, 1e300, -1e-300, 5e-324, 2.5, 0.0, -0.0, 1e16, 1e15, 123456789.125])),
        _ => json!(g.below(10)),
    }
}

pub fn valeur(g: &mut Rng, prof: u32) -> Value {
    let k = if prof >= 4 { g.below(5) } else { g.below(8) };
    match k {
        0 => Value::Null,
        1 => Value::Bool(g.chance(1, 2)),
        2 | 3 => nombre(g),
        4 => Value::String(chaine(g, 8)),
        5 | 6 => {
            let n = g.below(5);
            let mut m = serde_json::Map::new();
            for _ in 0..n {
                let k = if g.chance(1, 3) { chaine(g, 4) } else { (*g.pick(&["id", "state", "inputs", "obs", "a", "b", "level"])).to_string() };
                m.insert(k, valeur(g, prof + 1));
            }
            Value::Object(m)
        }
        _ => Value::Array((0..g.below(5)).map(|_| valeur(g, prof + 1)).collect()),
    }
}

/// Texte JSON : valeur écrite (compacte, indentée), parfois altérée.
pub fn texte_json(g: &mut Rng) -> Vec<u8> {
    let v = valeur(g, 0);
    let mut t = if g.chance(1, 2) { serde_json::to_vec(&v).unwrap() } else { serde_json::to_vec_pretty(&v).unwrap() };
    match g.below(10) {
        0 if !t.is_empty() => {
            let n = g.below(t.len() as u64) as usize;
            t.truncate(n);
        }
        1 if !t.is_empty() => {
            let i = g.below(t.len() as u64) as usize;
            t[i] = *g.pick(&[b'"', b',', b'}', b']', b'\\', 0xff, b'0', b'.', b'e', b'-', b' ', 0, b'u']);
        }
        2 => {
            let i = g.below(t.len() as u64 + 1) as usize;
            let ins: &[u8] = g.pick(&[&b" "[..], b",", b"\t", b"\xc3\xa9", b"\xe9", b"//", b"\r\n", b"x"]);
            t.splice(i..i, ins.iter().copied());
        }
        _ => {}
    }
    t
}

/// Nombres JSON écrits à la main (bornes de u64/i64, exposants extrêmes, zéros, formes refusées).
pub fn texte_nombre(g: &mut Rng) -> String {
    const FIXES: [&str; 40] = [
        "0", "-0", "00", "01", "-01", "1.", "1.e5", ".5", "1e", "1e+", "1e-", "1E5", "1e400", "1e-400",
        "-1e400", "0e400", "0e999999999999", "1e-999999999999", "18446744073709551615",
        "18446744073709551616", "-9223372036854775808", "-9223372036854775809", "9223372036854775807",
        "9223372036854775808", "123456789012345678901234567890", "1234567890123456789012.5e-3",
        "0.000000000000000000000000000001", "2.2250738585072011e-308", "4.9e-324", "2.4e-324",
        "1.7976931348623157e308", "1.7976931348623159e308", "-", "+1", "1_0", "0x10", "Infinity",
        "NaN", "1e2147483647", "1e-2147483648",
    ];
    match g.below(4) {
        0 => (*g.pick(&FIXES)).to_string(),
        1 => {
            let mut s = String::new();
            if g.chance(1, 3) {
                s.push('-');
            }
            for _ in 0..g.range_i(1, 25) {
                s.push((b'0' + g.below(10) as u8) as char);
            }
            if g.chance(1, 2) {
                s.push('.');
                for _ in 0..g.range_i(0, 25) {
                    s.push((b'0' + g.below(10) as u8) as char);
                }
            }
            if g.chance(1, 2) {
                s.push(*g.pick(&['e', 'E']));
                if g.chance(1, 2) {
                    s.push(*g.pick(&['+', '-']));
                }
                s.push_str(&g.range_i(0, 400).to_string());
            }
            s
        }
        2 => format!("{}", g.f64_any()),
        _ => format!("{:e}", f64::from_bits(g.next())),
    }
}

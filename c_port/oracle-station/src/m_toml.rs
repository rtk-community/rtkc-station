//! Lecteur TOML (`toml::from_str::<toml::Table>`) : documents tirés (toutes les formes de clés,
//! de chaînes, de nombres, de dates, tableaux et tables en ligne sur plusieurs lignes, en-têtes,
//! tableaux de tables, clés pointées), altérés, et les fichiers de configuration du dépôt et des
//! essais du crate (chaînes r#"…"# de config.rs, settings/tests.rs, advice.rs, mode.rs…).

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;

pub fn dump(o: &mut W, v: &toml::Value) {
    match v {
        toml::Value::String(s) => {
            o.t("s").x(s.as_bytes());
        }
        toml::Value::Integer(i) => {
            o.t("i").t(*i);
        }
        toml::Value::Float(f) => {
            o.t("fl").f(*f);
        }
        toml::Value::Boolean(b) => {
            o.t("b").b(*b);
        }
        toml::Value::Datetime(d) => {
            o.t("d").x(d.to_string().as_bytes());
        }
        toml::Value::Array(a) => {
            o.t("a").t(a.len());
            for x in a {
                dump(o, x);
            }
        }
        toml::Value::Table(t) => {
            dump_table(o, t);
        }
    }
}

pub fn dump_table(o: &mut W, t: &toml::Table) {
    o.t("t").t(t.len());
    for (k, v) in t {
        o.x(k.as_bytes());
        dump(o, v);
    }
}

const BARE: [&str; 12] = ["a", "b", "c", "station", "pipeline", "id", "x-y", "_z", "1", "00", "A9", "k_k"];

fn cle_simple(g: &mut Rng) -> String {
    match g.below(10) {
        0 => format!("\"{}\"", gen::chaine(g, 4).replace(['"', '\\', '\n', '\r', '\u{1}', '\u{1f}', '\u{7f}'], "")),
        1 => format!("'{}'", gen::chaine(g, 4).replace(['\'', '\n', '\r', '\u{1}', '\u{1f}', '\u{7f}'], "")),
        2 => "\"é\\u00e9\\t\"".into(),
        3 => "''".into(),
        _ => (*g.pick(&BARE)).to_string(),
    }
}

fn cle(g: &mut Rng) -> String {
    let mut k = cle_simple(g);
    if g.chance(1, 4) {
        k.push_str(g.pick(&[".", " . ", ".\t"]));
        k.push_str(&cle_simple(g));
    }
    k
}

fn entier(g: &mut Rng) -> String {
    match g.below(12) {
        0 => format!("{}", g.next() as i64),
        1 => format!("0x{:x}", g.next() >> g.below(64)),
        2 => format!("0o{:o}", g.next() >> g.below(64)),
        3 => format!("0b{:b}", g.next() >> g.range_i(40, 63)),
        4 => (*g.pick(&["1_000", "+5", "-0", "+0", "9223372036854775807", "-9223372036854775808", "9223372036854775808", "18446744073709551615", "0xffffffffffffffff", "1__0", "_1", "1_", "01", "0_1", "0X1F", "+0x1", "0d10", "0o8", "0b2", "0x_1", "0xA_b"])).to_string(),
        _ => format!("{}", g.range_i(-1000, 100000)),
    }
}

fn flottant(g: &mut Rng) -> String {
    match g.below(8) {
        0 => format!("{:?}", g.f64_in(1e6)),
        1 => format!("{:e}", g.f64_any()),
        2 => (*g.pick(&["inf", "+inf", "-inf", "nan", "+nan", "-nan", "1e400", "-1e400", "1.", ".5", "1e", "1e+5", "1E05", "1_000.5_5", "1e_5", "00.5", "0.0", "-0.0", "3.14159", "6.02e23", "1e-400", "5e-324", "1.7976931348623157e308", "Inf", "NaN", "+.5", "1.5e3_0"])).to_string(),
        _ => format!("{}.{}", g.range_i(-500, 500), g.below(100000)),
    }
}

fn date(g: &mut Rng) -> String {
    match g.below(6) {
        0 => (*g.pick(&[
            "1979-05-27T07:32:00Z", "1979-05-27T00:32:00-07:00", "1979-05-27T00:32:00.999999+07:00", "1979-05-27 07:32:00",
            "1979-05-27t07:32:00z", "1979-05-27", "07:32:00", "00:32:00.999999", "07:32", "1979-05-27T07:32", "1979-05-27T07:32Z",
            "2024-02-29", "2023-02-29", "1979-13-01", "1979-05-32", "24:00:00", "23:60:00", "23:59:60", "1979-05-27T07:32:00+24:00",
            "1979-05-27T07:32:00+23:59", "1979-5-27", "1979-05-27T7:32:00", "07:32:00Z", "1979-05-27 07:32:00 Z", "1979-05-27  07:32",
            "1979-05-27T07:32:00.Z", "1979-05-27T07:32:00.1234567891234", "0000-01-01", "9999-12-31T23:59:59.000000000Z",
            "1979-05-27T07:32:00-00:00", "1979-05-27T07:32:00+0700", "1979-05-27T07:32:00.5-01:30",
        ]))
        .to_string(),
        _ => format!(
            "{:04}-{:02}-{:02}{}",
            g.range_i(0, 9999),
            g.range_i(0, 13),
            g.range_i(0, 32),
            match g.below(4) {
                0 => String::new(),
                _ => format!("{}{:02}:{:02}{}", g.pick(&["T", " ", "t"]), g.range_i(0, 24), g.range_i(0, 60), if g.chance(1, 2) { format!(":{:02}", g.range_i(0, 61)) } else { String::new() }),
            }
        ),
    }
}

fn chaine_toml(g: &mut Rng) -> String {
    let brut = gen::chaine(g, 8);
    match g.below(8) {
        0 => format!("'{}'", brut.replace(['\'', '\n', '\r'], "")),
        1 => format!("'''\n{}'''", brut.replace("'''", "")),
        2 => format!("\"\"\"\n{}\\\n   fin\"\"\"", brut.replace('\\', "\\\\").replace('"', "\\\"")),
        3 => (*g.pick(&[
            "\"\\e\\x41\\u00E9\\U0001F600\"", "\"\\x\"", "\"\\u12\"", "\"\\uD800\"", "\"\\U00110000\"", "\"a\\qb\"", "\"\\ \"",
            "\"\"\"\"\"\"", "\"\"\"a\"\"\"\"\"", "\"\"\"a\"\"\"\"\"\"", "''''''", "'''a'''''", "'''a''''''", "\"\"\"\\\n\n  \\\n x\"\"\"",
            "\"\"\"\\  \n x\"\"\"", "\"\"\"\\ x\"\"\"", "\"tab\there\"", "\"\u{7f}\"", "'\u{7f}'", "\"\r\n\"", "\"\"\"a\rb\"\"\"",
            "\"\"\"a\r\nb\"\"\"", "'''\r\nx'''",
        ]))
        .to_string(),
        _ => serde_json::to_string(&brut).unwrap().replace("\\u007f", "\\u007F"),
    }
}

fn valeur(g: &mut Rng, prof: u32) -> String {
    match if prof > 2 { g.below(6) } else { g.below(9) } {
        0 | 1 => entier(g),
        2 => flottant(g),
        3 => date(g),
        4 => (*g.pick(&["true", "false", "True", "tru", "falsee"])).to_string(),
        5 => chaine_toml(g),
        6 | 7 => {
            let n = g.below(4);
            let sep = *g.pick(&[", ", ",", ",\n  ", " , # c\n", ",\r\n"]);
            let items: Vec<String> = (0..n).map(|_| valeur(g, prof + 1)).collect();
            format!("[{}{}{}]", g.pick(&["", " ", "\n", "# x\n"]), items.join(sep), if g.chance(1, 3) { "," } else { "" })
        }
        _ => {
            let n = g.below(4);
            let sep = *g.pick(&[", ", ",", ",\n  "]);
            let items: Vec<String> = (0..n).map(|_| format!("{} = {}", cle(g), valeur(g, prof + 1))).collect();
            format!("{{{}{}{}}}", g.pick(&["", " ", "\n"]), items.join(sep), if g.chance(1, 4) { "," } else { "" })
        }
    }
}

pub fn document(g: &mut Rng) -> String {
    let mut t = String::new();
    if g.chance(1, 20) {
        t.push('\u{feff}');
    }
    for _ in 0..g.below(14) {
        match g.below(10) {
            0 => t.push_str(&format!("[{}]", cle(g))),
            1 => t.push_str(&format!("[[{}]]", cle(g))),
            2 => t.push_str(g.pick(&["# commentaire é", "", "   ", "#\u{7f}", "#\t", "[ a . b ]", "[[ a ]]", "[ [a] ]", "[a]]", "[]"])),
            _ => t.push_str(&format!("{}{}={}{}", cle(g), g.pick(&[" ", "", "\t"]), g.pick(&[" ", "", "\t"]), valeur(g, 0))),
        }
        if g.chance(1, 5) {
            t.push_str(" # fin");
        }
        t.push_str(g.pick(&["\n", "\n", "\r\n", "\n\n"]));
    }
    t
}

pub fn alterer(g: &mut Rng, t: &str) -> String {
    let mut b: Vec<char> = t.chars().collect();
    for _ in 0..g.range_i(1, 3) {
        if b.is_empty() {
            break;
        }
        let i = g.below(b.len() as u64) as usize;
        match g.below(3) {
            0 => {
                b.remove(i);
            }
            1 => b.insert(i, *g.pick(&['"', '\'', '[', ']', '{', '}', '=', '.', ',', '#', '\n', ' ', '\\', 'é', '\r', '_'])),
            _ => b[i] = *g.pick(&['"', '[', ']', '=', '.', ',', '\n', 'x', '0']),
        }
    }
    b.into_iter().collect()
}

/// Chaînes brutes r#"…"# d'un fichier source (fixtures des essais du crate).
fn chaines_brutes(path: &str) -> Vec<String> {
    let Ok(src) = std::fs::read_to_string(path) else { return vec![] };
    let mut out = Vec::new();
    let mut rest = src.as_str();
    while let Some(a) = rest.find("r#\"") {
        let after = &rest[a + 3..];
        let Some(b) = after.find("\"#") else { break };
        out.push(after[..b].to_string());
        rest = &after[b + 2..];
    }
    out
}

pub fn fixtures() -> Vec<String> {
    let base = concat!(env!("CARGO_MANIFEST_DIR"), "/../../");
    let mut v: Vec<String> = Vec::new();
    for f in ["deploy/station/station.example.toml", "c_port/station/tests/gel-socle/station-master-quatre-recepteurs.toml"] {
        if let Ok(t) = std::fs::read_to_string(format!("{base}{f}")) {
            v.push(t);
        }
    }
    for f in [
        "oracle/crates/station-core/src/config.rs",
        "oracle/crates/station-core/src/settings/tests.rs",
        "oracle/crates/station-core/src/advice.rs",
        "oracle/crates/station-core/src/mode.rs",
        "oracle/crates/station-core/src/correction.rs",
        "oracle/crates/station-core/src/key_rotation_state.rs",
        "oracle/crates/station-core/src/settings.rs",
    ] {
        v.extend(chaines_brutes(&format!("{base}{f}")));
    }
    v
}

/// Règles des tables : en-têtes, tableaux de tables, clés pointées et tables en ligne sur un petit
/// alphabet de clés (a, b, c), valeurs toujours valides.
pub fn tables(g: &mut Rng) -> String {
    let k = |g: &mut Rng| -> String {
        let n = g.range_i(1, 3);
        (0..n).map(|_| (*g.pick(&["a", "b", "c"])).to_string()).collect::<Vec<_>>().join(".")
    };
    let mut t = String::new();
    for _ in 0..g.range_i(1, 8) {
        match g.below(6) {
            0 => t.push_str(&format!("[{}]\n", k(g))),
            1 => t.push_str(&format!("[[{}]]\n", k(g))),
            2 => t.push_str(&format!("{} = {{ {} = 1 }}\n", k(g), k(g))),
            3 => t.push_str(&format!("{} = [{{ x = 1 }}]\n", k(g))),
            _ => t.push_str(&format!("{} = {}\n", k(g), g.below(9))),
        }
    }
    t
}

pub fn toml_parse<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x70A1);
    let fx = fixtures();
    let mut textes: Vec<String> = fx.clone();
    for _ in 0..15000 {
        textes.push(tables(&mut g));
    }
    for k in 0..30000 {
        let t = match k % 5 {
            0 if !fx.is_empty() => alterer(&mut g, &fx[k / 5 % fx.len()]),
            1 => {
                let d = document(&mut g);
                alterer(&mut g, &d)
            }
            _ => document(&mut g),
        };
        textes.push(t);
    }
    for t in &textes {
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        match toml::from_str::<toml::Table>(t) {
            Ok(tab) => dump_table(&mut o, &tab),
            Err(_) => {
                o.t("E");
            }
        }
        c.case("st_toml_parse", &i, &o);
    }
}

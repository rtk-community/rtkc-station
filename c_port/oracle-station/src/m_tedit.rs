//! Écrivain TOML façon toml_edit 0.25.19 : `DocumentMut` lu puis réécrit tel quel
//! (`st_te_rt`, tous les textes du lecteur TOML), et suites d'opérations de la Station
//! (`st_te_ops` : `get`, `insert` sur Table et InlineTable, `remove`, tableaux, tableaux de
//! tables, décor gardé) sur des configurations tirées, réécrites à la fin.

use crate::gen;
use crate::m_toml;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;
use toml_edit::{value, Array, ArrayOfTables, DocumentMut, Item, Table, TableLike};

fn rt(t: &str) -> W {
    let mut o = W::new();
    match t.parse::<DocumentMut>() {
        Ok(d) => {
            o.t("ok").x(d.to_string().as_bytes());
        }
        Err(_) => {
            o.t("E");
        }
    }
    o
}

const SP: [&str; 6] = ["", " ", "  ", "\t", " \t ", "   "];
const NL: [&str; 4] = ["\n", "\n", "\r\n", "\n\n"];

fn com(g: &mut Rng) -> String {
    if g.chance(1, 3) {
        format!("{}# {}", g.pick(&SP), gen::chaine(g, 10).replace(['\n', '\r', '\u{7f}'], " ").chars().filter(|c| *c >= ' ' || *c == '\t').collect::<String>())
    } else {
        String::new()
    }
}

fn nl(g: &mut Rng) -> String {
    let mut s = String::new();
    s.push_str(&com(g));
    s.push_str(g.pick(&NL));
    if g.chance(1, 5) {
        s.push_str(&format!("# note {}{}", g.below(99), g.pick(&NL)));
    }
    s
}

fn kv(g: &mut Rng, k: &str, v: &str) -> String {
    format!("{}{}{}={}{}{}", g.pick(&SP[..3]), k, g.pick(&SP), g.pick(&SP), v, nl(g))
}

fn sval(g: &mut Rng) -> String {
    match g.below(5) {
        0 => format!("'{}'", gen::chaine(g, 6).replace(['\'', '\n', '\r'], "")),
        _ => serde_json::to_string(g.pick(&["base", "a", "MABASE", "caster.example.org", "aligned", "x y", "é"])).unwrap(),
    }
}

/// Coordonnées réalistes (ECEF ou latitude, longitude, hauteur) pour les configurations propres.
fn coords_p(g: &mut Rng, propre: bool, llh: bool) -> String {
    if !propre {
        return coords(g);
    }
    let sep = *g.pick(&[", ", ",", " , ", ",\n  "]);
    let v: Vec<String> = if llh {
        vec![format!("{:?}", 43.0 + g.f64_in(5.0)), format!("{:?}", 2.0 + g.f64_in(3.0)), format!("{:?}", 100.0 + g.f64_in(90.0))]
    } else {
        vec![format!("{:?}", 4.2e6 + g.f64_in(1e4)), format!("{:?}", 1.7e5 + g.f64_in(1e4)), format!("{:?}", 4.78e6 + g.f64_in(1e4))]
    };
    format!("[{}{}{}]", g.pick(&["", " "]), v.join(sep), if g.chance(1, 4) { "," } else { "" })
}

fn coords(g: &mut Rng) -> String {
    let n = 3;
    let sep = *g.pick(&[", ", ",", " , ", ",\n  "]);
    let v: Vec<String> = (0..n).map(|_| format!("{}", g.pick(&["4100000.123", "-1.5", "0", "48.8", "2.35", "1e3", "100"]))).collect();
    format!("[{}{}{}]", g.pick(&["", " "]), v.join(sep), if g.chance(1, 4) { "," } else { "" })
}

/// Configuration de station tirée : commentaires, chaînes, sorties, tables de station sous
/// toutes leurs formes (en-tête, en ligne, clés pointées).
pub fn doc_station(g: &mut Rng) -> String {
    doc_station_opt(g, false)
}

/// `propre` : forme acceptée par `Config::parse` (une entrée au moins, pas de section inconnue).
pub fn doc_station_opt(g: &mut Rng, propre: bool) -> String {
    let mut t = String::new();
    if g.chance(1, 3) {
        t.push_str(&format!("# Station {}{}", g.below(100), g.pick(&NL)));
    }
    if g.chance(1, 2) {
        t.push_str(&format!("[station]{}", nl(g)));
        t.push_str(&{ let v = if propre { "\"Essai\"".to_string() } else { sval(g) }; kv(g, "name", &v) });
    }
    if !propre && g.chance(1, 6) {
        t.push_str(&format!("[hub]{}", nl(g)));
        t.push_str(&{ let v = "\"https://hub.example.org\""; kv(g, "url", &v) });
    }
    let np = if propre { g.range_i(1, 3) } else { g.range_i(0, 3) };
    for p in 0..np {
        t.push_str(g.pick(&["", "\n", "# chaîne\n"]));
        t.push_str(&format!("[[{}pipeline{}]]{}", g.pick(&["", " "]), g.pick(&["", " "]), nl(g)));
        let id = if !propre && g.chance(1, 6) { sval(g) } else { format!("\"{}\"", ["base", "a", "b"][p as usize]) };
        t.push_str(&{ let v = id; kv(g, "id", &v) });
        let st = g.below(6);
        if st == 1 {
            t.push_str(&{ let v = format!("{{ station_id = 7, ecef = {} }}", coords_p(g, propre, false)); kv(g, "station", &v) });
        } else if st == 2 {
            t.push_str(&{ let v = coords_p(g, propre, false); kv(g, "station.ecef", &v) });
            t.push_str(&{ let v = "3"; kv(g, "station.station_id", &v) });
        }
        for _ in 0..(g.below(3) + u64::from(propre)) {
            t.push_str(&format!("[[pipeline.input]]{}", nl(g)));
            if propre && g.chance(1, 3) {
                t.push_str(&{ let v = "\"serial\""; kv(g, "kind", &v) });
                t.push_str(&{ let v = format!("\"/dev/ttyACM{}\"", g.below(4)); kv(g, "device", &v) });
                t.push_str(&{ let v = "115200"; kv(g, "baud", &v) });
            } else {
                t.push_str(&{ let v = "\"tcp\""; kv(g, "kind", &v) });
                t.push_str(&{ let v = "\"127.0.0.1:5015\""; kv(g, "address", &v) });
            }
        }
        if st == 3 || st == 4 {
            t.push_str(&format!("[pipeline.station]{}", nl(g)));
            t.push_str(&{ let v = format!("{}", g.below(4096)); kv(g, "station_id", &v) });
            if g.chance(1, 4) {
                t.push_str("# position déclarée\n");
            }
            match g.below(3) {
                0 => t.push_str(&{ let v = coords_p(g, propre, false); kv(g, "ecef", &v) }),
                1 => t.push_str(&{ let v = coords_p(g, propre, true); kv(g, "llh", &v) }),
                _ => {}
            }
        }
        for _ in 0..g.below(3) {
            t.push_str(&format!("[[pipeline.output]]{}", nl(g)));
            t.push_str(&{ let v = "\"ntrip\""; kv(g, "kind", &v) });
            t.push_str(&{ let v = "\"caster.example.org\""; kv(g, "host", &v) });
            t.push_str(&{ let v = g.pick(&["\"MABASE\"", "\"AUTRE\"", "'MABASE'"]); kv(g, "mountpoint", &v) });
            if propre {
                t.push_str(&{ let v = "\"PW\""; kv(g, "password_env", &v) });
            }
            if g.chance(1, 2) {
                t.push_str(&{ let v = g.pick(&["[1230]", "[ 1004 , 1012 ]", "[]", "[1230,]", "[\n  1230, # x\n]"]); kv(g, "drop_types", &v) });
            }
        }
        if st == 5 {
            t.push_str(&format!("[pipeline.station]{}", nl(g)));
            t.push_str(&{ let v = "\"TRM59800.00 NONE\""; kv(g, "antenna", &v) });
        }
    }
    if !propre && g.chance(1, 4) {
        t.push_str(&format!("[a.b]{}", nl(g)));
        t.push_str(&{ let v = "1"; kv(g, "c", &v) });
    }
    if !propre && g.chance(1, 4) {
        t.push_str(&format!("[a]{}", nl(g)));
        t.push_str(&{ let v = "{ y = 1, z.w = 2 }"; kv(g, "x", &v) });
    }
    if g.chance(1, 3) {
        t.push_str(g.pick(&["# fin", "\n\n", "  ", "# fin\n"]));
    }
    t
}

#[derive(Clone)]
enum Step {
    K(String),
    A(String, usize),
}

fn nav<'a>(doc: &'a mut DocumentMut, path: &[Step]) -> Option<(&'a mut dyn TableLike, bool)> {
    let mut cur: &mut dyn TableLike = doc.as_table_mut();
    let mut inline = false;
    for s in path {
        match s {
            Step::K(k) => {
                let it = cur.get_mut(k)?;
                inline = it.is_value();
                cur = it.as_table_like_mut()?;
            }
            Step::A(k, i) => {
                cur = cur.get_mut(k)?.as_array_of_tables_mut()?.get_mut(*i)?;
                inline = false;
            }
        }
    }
    Some((cur, inline))
}

const KEYS: [&str; 22] = [
    "station", "ecef", "llh", "drop_types", "glonass_biases", "id", "name", "kind", "output", "input", "pipeline", "hub", "a", "b", "c", "x", "x y", "é", "a.b", "", "'q\"", "tab\t",
];

fn cle(g: &mut Rng) -> String {
    if g.chance(1, 10) {
        gen::chaine(g, 5)
    } else {
        (*g.pick(&KEYS)).to_string()
    }
}

fn chemin(g: &mut Rng) -> Vec<Step> {
    let mut p = Vec::new();
    match g.below(8) {
        0 => {}
        1 => p.push(Step::K((*g.pick(&["station", "a", "hub"])).into())),
        2 => {
            p.push(Step::K("a".into()));
            p.push(Step::K((*g.pick(&["b", "x"])).into()));
        }
        _ => {
            p.push(Step::A("pipeline".into(), g.below(3) as usize));
            match g.below(4) {
                0 => {}
                1 => p.push(Step::A((*g.pick(&["output", "input"])).into(), g.below(3) as usize)),
                _ => p.push(Step::K("station".into())),
            }
        }
    }
    p
}

fn ecrit_chemin(o: &mut W, p: &[Step]) {
    o.t(p.len());
    for s in p {
        match s {
            Step::K(k) => {
                o.t("k").x(k.as_bytes());
            }
            Step::A(k, i) => {
                o.t("a").x(k.as_bytes()).t(i);
            }
        }
    }
}

fn texte_val(g: &mut Rng) -> String {
    match g.below(5) {
        0 => (*g.pick(&["", "a'b", "a\"b", "a\\b", "l1\nl2", "'''", "\"\"\"", "x\u{1}y", "tab\t", "é", "aligned", "a.b/c: d", "\r", "''\n'''", "a\"\"\"b\n"])).to_string(),
        _ => gen::chaine(g, 12),
    }
}

fn flottant(g: &mut Rng) -> f64 {
    match g.below(6) {
        0 => *g.pick(&[0.0, -0.0, 1.0, -2.0, 1e300, 1e-300, 0.1, 4100000.1234, f64::INFINITY, f64::NEG_INFINITY, 1e16, 123456789012345680.0, 5e-324]),
        1 => (g.f64_in(1e7) * 1e4).round() / 1e4,
        _ => g.f64_any(),
    }
}

fn op(g: &mut Rng, doc: &mut DocumentMut, i: &mut W, o: &mut W) {
    let path = chemin(g);
    let k = cle(g);
    let code = g.below(12);
    i.t(code);
    ecrit_chemin(i, &path);
    i.x(k.as_bytes());
    let Some((t, inline)) = nav(doc, &path) else {
        // Arguments tirés quand même, pour que l'entrée se relise sans état.
        match code {
            0 => {
                i.x(texte_val(g).as_bytes());
            }
            1 => {
                i.t(g.next() as i64);
            }
            2 => {
                i.f(flottant(g));
            }
            3 => {
                i.b(g.chance(1, 2));
            }
            4 | 9 => {
                let n = g.below(4);
                i.t(n);
                for _ in 0..n {
                    i.t(g.range_i(-5, 2000));
                }
            }
            8 => {
                i.t(g.below(3));
            }
            _ => {}
        }
        o.t("nav");
        return;
    };
    match code {
        0 => {
            let s = texte_val(g);
            i.x(s.as_bytes());
            t.insert(&k, value(s.as_str()));
        }
        1 => {
            let v = g.next() as i64;
            i.t(v);
            t.insert(&k, value(v));
        }
        2 => {
            let v = flottant(g);
            i.f(v);
            t.insert(&k, value(v));
        }
        3 => {
            let v = g.chance(1, 2);
            i.b(v);
            t.insert(&k, value(v));
        }
        4 | 9 => {
            let n = g.below(4);
            i.t(n);
            let mut a = Array::new();
            for _ in 0..n {
                let v = g.range_i(-5, 2000);
                i.t(v);
                a.push(v);
            }
            if code == 9 {
                // correction.rs : décor de l'ancienne valeur gardé.
                let old = t.get(&k).and_then(|v| v.as_value()).map(|v| v.decor().clone());
                let mut item = Item::Value(toml_edit::Value::Array(a));
                if let (Some(d), Some(v)) = (old, item.as_value_mut()) {
                    *v.decor_mut() = d;
                }
                t.insert(&k, item);
            } else {
                t.insert(&k, value(a));
            }
        }
        5 => {
            if inline {
                o.t("inl");
                return;
            }
            t.insert(&k, Item::Table(Table::new()));
        }
        6 => {
            if inline {
                o.t("inl");
                return;
            }
            let mut a = ArrayOfTables::new();
            let mut x = Table::new();
            x.insert("kind", value("ntrip"));
            a.push(x);
            t.insert(&k, Item::ArrayOfTables(a));
        }
        7 => {
            o.b(t.remove(&k).is_some());
        }
        8 => {
            let idx = g.below(3) as usize;
            i.t(idx);
            match t.get_mut(&k).and_then(|x| x.as_array_of_tables_mut()) {
                Some(a) if idx < a.len() => {
                    a.remove(idx);
                    o.t("r");
                }
                _ => {
                    o.t("-");
                }
            }
        }
        10 => match t.get_mut(&k).and_then(|x| x.as_array_of_tables_mut()) {
            Some(a) => {
                let mut x = Table::new();
                x.insert("id", value("neuf"));
                x.insert("station", Item::Table(Table::new()));
                a.push(x);
                o.t("p");
            }
            None => {
                o.t("-");
            }
        },
        _ => {
            // Lecture : get, as_str, as_integer, as_array.
            match t.get(&k) {
                None => {
                    o.t("none");
                }
                Some(it) => {
                    if let Some(s) = it.as_str() {
                        o.t("s").x(s.as_bytes());
                    } else if let Some(v) = it.as_integer() {
                        o.t("i").t(v);
                    } else if let Some(a) = it.as_array() {
                        let v: Vec<i64> = a.iter().filter_map(|v| v.as_integer()).collect();
                        o.t("a").t(v.len());
                        for x in v {
                            o.t(x);
                        }
                    } else if it.is_array_of_tables() {
                        o.t("aot").t(it.as_array_of_tables().unwrap().len());
                    } else if it.is_table_like() {
                        o.t("tab");
                    } else {
                        o.t("val");
                    }
                }
            }
        }
    }
    o.t("ok");
}

pub fn tedit<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x7ED1);
    // 1. Aller-retour sur tous les textes du lecteur TOML.
    let fx = m_toml::fixtures();
    let mut textes: Vec<String> = fx.clone();
    for _ in 0..4000 {
        textes.push(m_toml::tables(&mut g));
    }
    for k in 0..16000 {
        let t = match k % 6 {
            0 if !fx.is_empty() => m_toml::alterer(&mut g, &fx[k / 6 % fx.len()]),
            1 => {
                let d = m_toml::document(&mut g);
                m_toml::alterer(&mut g, &d)
            }
            2 | 3 => doc_station(&mut g),
            _ => m_toml::document(&mut g),
        };
        textes.push(t);
    }
    for (a, b) in [("[", "]"), ("{x=", "}")] {
        for n in [79usize, 80, 81] {
            textes.push(format!("v = {}1{}\n", a.repeat(n), b.repeat(n)));
        }
    }
    for n in [78usize, 79, 80, 81] {
        textes.push(format!("{} = 1\n", vec!["a"; n].join(".")));
        textes.push(format!("[{}]\n", vec!["a"; n].join(".")));
    }
    for t in &textes {
        let mut i = W::new();
        i.x(t.as_bytes());
        c.case("st_te_rt", &i, &rt(t));
    }
    // 2. Suites d'opérations.
    for k in 0..12000 {
        let t = if k % 7 == 0 && !fx.is_empty() { fx[k / 7 % fx.len()].clone() } else { doc_station(&mut g) };
        let Ok(mut doc) = t.parse::<DocumentMut>() else { continue };
        let mut i = W::new();
        let mut o = W::new();
        i.x(t.as_bytes());
        let n = g.range_i(1, 7);
        i.t(n);
        for _ in 0..n {
            op(&mut g, &mut doc, &mut i, &mut o);
        }
        o.x(doc.to_string().as_bytes());
        c.case("st_te_ops", &i, &o);
    }
}

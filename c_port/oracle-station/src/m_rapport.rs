//! position_report.rs : rapports collés (IGN, OPUS, RTKLIB, générique), essais du crate et
//! variantes altérées ; table Unicode (`to_uppercase`, `is_alphabetic`) sur tous les points de code.

use crate::tok::{Corpus, Rng, W};
use std::io::Write;

const IGN: &str = include_str!("../../../oracle/crates/station-core/tests/fixtures/rapports/ign-calcul-gnss-en-ligne.txt");
const RTK: &str = include_str!("../../../oracle/crates/station-core/tests/fixtures/rapports/rtklib.pos");
const GEN: &str = include_str!("../../../oracle/crates/station-core/tests/fixtures/rapports/generique.txt");
const OPUS: &str = "OPUS SOLUTION REPORT\nSOFTWARE: page5 2008.25\nSOLUTION RUN: 2025-11-02\nANTENNA NAME: TRM59800.00 SCIS\nARP HEIGHT: 1.500\nREF FRAME: NAD_83(2011)(EPOCH:2010.0000) ITRF2014 (EPOCH:2025.8370)\n X: -1288390.000(m) 0.010(m) -1288391.000(m) 0.010(m)\n Y: -4720786.000(m) 0.020(m) -4720785.000(m) 0.020(m)\n Z: 4079778.000(m) 0.015(m) 4079778.500(m) 0.015(m)\n LAT: 40 0 1.23 0.010(m) 40 0 1.25 0.01(m)\n W LON: 105 15 39.33 0.01(m)\n EL HGT: 1650.123(m) 0.02(m)\n";

const LIGNES: [&str; 40] = [
    "X = 4100000.123", "Y = 310000.456", "Z = 4800000.789", "X: 4218241.0011 Y: 218780.6086 Z: 4763242.5719",
    "x(m) 4218241.0", "Latitude : 48 37 30.87344 N", "Longitude : 2 58 08.42229 E", "Longitude : 2 58 08.42229 W",
    "Hauteur ellipsoïdale : 170.512 m", "HELL = 170.5", "lat=45.5", "lon: -3.25", "height: 99.9", "RGF93", "ETRS89",
    "ITRF2014", "IGb14", "WGS 84", "NAD83", "Coordonnées ITRF2020 époque 2025.8", "EPOQUE DES COORDONNEES : 2025.836",
    "E_N = 0.0041  E_E = 0.0038  E_H = 0.0176", "RESULTATS", "POSITION RGF93 (m)", "COORDONNEES GEOGRAPHIQUES ETRS89",
    "EN-TETE ANTENNE : TRM59800.00 SCIS", "EN-TETE ANT H/E/N : 1.5230 0.0 0.0", "L1 N/E/H : 0.0 0.0 0.0",
    "L2 N/E/H : 0.001 0 0", "Date du calcul : 02/11/2025 10:00", "Logiciel : GNSS Software Bernese 5.2",
    "% program   : RTKPOST ver.2.4.3", "% x-ecef(m) y-ecef(m)", "2025/11/02 10:00:00.000 45.1234567 3.1 312.4 1 8",
    "2025/11/02 10:00:01.000 45.1234569 3.1 312.5 2 8", "REF FRAME: ITRF2020(EPOCH:2026.1)", "ANTENNA NAME: ADVNULLANTENNA NONE",
    "ARP HEIGHT: 0.0", "OPUS", "CALCUL EN LIGNE",
];

const BRUITS: [&str; 20] = ["ß", "ŉ", "ﬁ", "é", "İ", "ı", "\u{3000}", "\u{a0}", "😀", "ǅ", "ΐ", "X", ":", "=", "(M)", ",", "-", "\t", "ııé", "ŉŉŉ"];

fn alterer(g: &mut Rng, t: &str) -> String {
    let mut lines: Vec<String> = t.lines().map(str::to_string).collect();
    for _ in 0..g.below(5) {
        if lines.is_empty() {
            lines.push(String::new());
        }
        let k = g.below(lines.len() as u64) as usize;
        match g.below(9) {
            0 => {
                lines.remove(k);
            }
            1 => {
                let l = lines[k].clone();
                lines.insert(k, l);
            }
            2 => lines.insert(k, (*g.pick(&LIGNES)).to_string()),
            3 => lines[k] = lines[k].to_lowercase(),
            4 | 5 => {
                // Bruit Unicode à une position de caractère.
                let cs: Vec<char> = lines[k].chars().collect();
                let at = g.below(cs.len() as u64 + 1) as usize;
                let mut s: String = cs[..at].iter().collect();
                s.push_str(g.pick(&BRUITS));
                s.extend(cs[at..].iter());
                lines[k] = s;
            }
            6 => {
                // Un nombre changé.
                let l = lines[k].clone();
                if let Some(p) = l.find(|c: char| c.is_ascii_digit()) {
                    let rep = match g.below(4) {
                        0 => format!("{}", g.f64_in(7e6)),
                        1 => format!("{}", g.range_i(-200, 200)),
                        2 => "1".repeat(g.range_i(1, 400) as usize),
                        _ => format!("{:.3}", g.f64_in(90.0)),
                    };
                    lines[k] = format!("{}{}{}", &l[..p], rep, &l[p + 1..]);
                }
            }
            7 => lines[k] = lines[k].replace('.', ","),
            _ => lines[k] = format!("  {}", lines[k]),
        }
    }
    let sep = if g.chance(1, 8) { "\r\n" } else { "\n" };
    lines.join(sep)
}

fn synthese(g: &mut Rng) -> String {
    let n = g.range_i(1, 12);
    (0..n).map(|_| (*g.pick(&LIGNES)).to_string()).collect::<Vec<_>>().join("\n")
}

fn sortie(o: &mut W, t: &str) {
    match std::panic::catch_unwind(|| station_core::position_report::parse(t)) {
        Ok(Ok(p)) => {
            o.x(serde_json::to_string(&p).unwrap().as_bytes());
        }
        Ok(Err(e)) => {
            o.t("E").x(e.to_string().as_bytes());
        }
        Err(_) => {
            o.t("P");
        }
    }
}

pub fn rapport<O: Write>(c: &mut Corpus<O>) {
    std::panic::set_hook(Box::new(|_| {}));
    let mut g = Rng(0x4A9_9047);
    let bases = [IGN, RTK, GEN, OPUS];
    let mut fixes: Vec<String> = bases.iter().map(|s| s.to_string()).collect();
    fixes.push(
        IGN.replace("ADVNULLANTENNA   NONE", "TRM59800.00     SCIS")
            .replace("    0.0000     0.0000     0.0000", "    1.5230     0.0000     0.0000"),
    );
    fixes.push("Coordonnées ITRF2020 époque 2025.8\nX = 4100000.123\nY = 310000.456\nZ = 4800000.789\n".into());
    fixes.push("Latitude : 48 37 30.87344 N\nLongitude : 2 58 08.42229 E\nHauteur ellipsoïdale : 170.512 m\nRGF93".into());
    fixes.push("rien d'utile ici".into());
    fixes.push(String::new());
    fixes.push("x".repeat(512 * 1024 + 1));
    fixes.push("ßX: 4100000\nY: 310000\nZ: 4800000".into());
    fixes.push("ﬁX: 4100000\nY= 310000\nZ= 4800000".into());
    // Majuscule plus courte (ı → I) ou plus longue (ŉ → ʼN) que l'original : la position trouvée
    // dans la majuscule tombe au milieu d'un caractère de la ligne (panique de `xyz`).
    fixes.push("ııéX: 4100000\nY: 310000\nZ: 4800000".into());
    fixes.push("ŉŉŉX:é 4100000\nY: 310000\nZ: 4800000".into());
    fixes.push("ŉŉŉŉX:".into());
    fixes.push("Rapport\nııéY = 310000.456".into());
    for t in &fixes {
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        sortie(&mut o, t);
        c.case("st_position_report", &i, &o);
    }
    for k in 0..24000 {
        let t = match k % 6 {
            0 | 1 | 2 => alterer(&mut g, bases[k % 4]),
            3 => alterer(&mut g, &fixes[k % fixes.len().min(8)]),
            4 => synthese(&mut g),
            _ => {
                let s = synthese(&mut g);
                alterer(&mut g, &s)
            }
        };
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        sortie(&mut o, &t);
        c.case("st_position_report", &i, &o);
    }
    let _ = std::panic::take_hook();
}

/// Tous les points de code : `to_uppercase`, `to_lowercase`, `is_alphabetic`, `is_numeric`
/// (vérifie la table générée).
pub fn unicode<O: Write>(c: &mut Corpus<O>) {
    let mut cp = 0u32;
    while cp <= 0x10FFFF {
        let mut i = W::new();
        let mut o = W::new();
        i.t(cp);
        let mut s = String::new();
        let mut props = Vec::new();
        for k in cp..(cp + 256).min(0x110000) {
            if let Some(ch) = char::from_u32(k) {
                s.push(ch);
                props.push(ch.is_alphabetic() as u8 | (ch.is_numeric() as u8) << 1);
            }
        }
        i.x(s.as_bytes());
        o.x(s.to_uppercase().as_bytes()).x(&props);
        let low: String = s.chars().flat_map(|c| c.to_lowercase()).collect();
        o.x(low.as_bytes());
        c.case("st_unicode", &i, &o);
        cp += 256;
    }
}

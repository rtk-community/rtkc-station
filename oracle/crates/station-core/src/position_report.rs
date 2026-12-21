//! Lecture d'un rapport de calcul de position collé par le propriétaire (11/11/2026, points 5 et
//! 11) : la Station en tire la position, le repère, l'époque, l'exactitude, l'antenne et la hauteur
//! ARP, montre ce qu'elle a compris et attend la confirmation avant toute écriture.
//!
//! Lecteurs : IGN « Calcul GNSS en ligne » (Bernese, texte du mail « Rapport de calcul en ligne »),
//! OPUS de NGS (rapport texte), RTKLIB / MRTKLIB / rtkpost (`.pos` : moyenne des solutions
//! fixées), et un repli générique qui repère X/Y/Z ECEF ou latitude, longitude, hauteur étiquetés
//! dans n'importe quel texte (CSRS-PPP, AUSPOS… en attendant un lecteur dédié) : le repère et
//! l'époque sont alors à confirmer par l'utilisateur.
//!
//! Aucune conversion entre repères : la Station n'a pas de transformation sûre à sa disposition.
//! Un repère autre que RGF93 / ETRS89 (celui du réseau Centipède) est signalé.
//!
//! Convention d'antenne : un calcul fait avec une antenne inconnue (`… NONE` non calibrée,
//! `ADVNULLANTENNA`, `UNKNOWN`) et une hauteur ARP nulle donne un **centre de phase moyen** : la
//! Station l'indique et n'ajoute aucun décalage. Avec une vraie antenne calibrée et une hauteur ARP,
//! la position est celle du **repère au sol** : l'ARP s'en déduit en ajoutant la hauteur.

use anyhow::{bail, Result};
use serde::Serialize;

/// Ce que la Station a compris d'un rapport.
#[derive(Debug, Clone, Default, Serialize, PartialEq)]
pub struct Parsed {
    /// `ign`, `opus`, `rtklib` ou `generic`.
    pub service: &'static str,
    /// Nom lisible du service.
    pub service_name: String,
    /// Repère annoncé par le rapport (`RGF93`, `ETRS89`, `ITRF2020`, `WGS84`, `NAD83`…).
    pub frame: Option<String>,
    /// Époque des coordonnées (année décimale ou date), telle qu'écrite.
    pub epoch: Option<String>,
    /// Date du calcul, telle qu'écrite.
    pub computed_on: Option<String>,
    pub software: Option<String>,
    /// Position du rapport (repère au sol ou centre de phase, voir `point`), ECEF (m).
    pub ecef: Option<[f64; 3]>,
    /// Même position en latitude, longitude (degrés) et hauteur ellipsoïdale (m).
    pub llh: Option<[f64; 3]>,
    /// Exactitude annoncée [nord, est, haut] (m).
    pub sigma_neu_m: Option<[f64; 3]>,
    /// Antenne déclarée dans le calcul (type IGS et radôme).
    pub antenna: Option<String>,
    /// Hauteur ARP déclarée dans le calcul (m).
    pub arp_height_m: Option<f64>,
    /// Centres de phase du calcul tous nuls (antenne non calibrée).
    pub phase_centers_zero: Option<bool>,
    /// `phase_center` (centre de phase moyen, rien à ajouter), `marker` (repère au sol : ARP =
    /// position + hauteur) ou `arp`/`unknown`.
    pub point: &'static str,
    /// Position de l'ARP à déclarer (= `llh` sauf repère au sol avec hauteur).
    pub arp_llh: Option<[f64; 3]>,
    /// Texte « origine » proposé (service, date, exactitude).
    pub origin: String,
    /// Explication de la convention d'antenne, en clair.
    pub convention: String,
    /// Avertissements (repère, époque, solutions flottantes…).
    pub warnings: Vec<String>,
    /// Nombre de solutions moyennées (RTKLIB).
    pub solutions: Option<usize>,
}

/// Premier nombre décimal (signe, point ou virgule) d'une chaîne.
fn first_num(s: &str) -> Option<f64> {
    nums(s).into_iter().next()
}

/// Tous les nombres d'une chaîne, dans l'ordre ; un nombre collé à une lettre (« L1 », « G01 »)
/// n'en est pas un.
fn nums(s: &str) -> Vec<f64> {
    let b: Vec<char> = s.chars().collect();
    let mut out = Vec::new();
    let mut i = 0;
    while i < b.len() {
        let c = b[i];
        let signed = (c == '-' || c == '+') && i + 1 < b.len() && b[i + 1].is_ascii_digit();
        if !(c.is_ascii_digit() || signed) {
            i += 1;
            continue;
        }
        let start = i;
        let glued = start > 0 && (b[start - 1].is_alphabetic() || b[start - 1] == '_');
        let mut j = if signed { i + 1 } else { i };
        let mut dot = false;
        while j < b.len() {
            if b[j].is_ascii_digit() {
                j += 1;
            } else if !dot
                && (b[j] == '.' || b[j] == ',')
                && j + 1 < b.len()
                && b[j + 1].is_ascii_digit()
            {
                dot = true;
                j += 1;
            } else {
                break;
            }
        }
        if !glued {
            let t: String = b[start..j].iter().collect::<String>().replace(',', ".");
            if let Ok(v) = t.parse() {
                out.push(v);
            }
        }
        i = j;
    }
    out
}

/// Valeur après `key` (insensible à la casse) suivi de `:` ou `=` sur la ligne.
fn after<'a>(line: &'a str, key: &str) -> Option<&'a str> {
    let up = line.to_uppercase();
    let k = key.to_uppercase();
    let at = up.find(&k)?;
    // `to_uppercase` peut changer la longueur hors ASCII : repli sur la position d'origine.
    let rest = line.get(at + k.len()..).unwrap_or("");
    let rest = rest.trim_start();
    let rest = rest
        .strip_prefix(':')
        .or_else(|| rest.strip_prefix('='))
        .unwrap_or(rest);
    Some(rest.trim())
}

fn frame_of(text: &str) -> Option<String> {
    let up = text.to_uppercase();
    for (k, name) in [
        ("RGF93", "RGF93"),
        ("ETRF2000", "ETRF2000"),
        ("ETRF2014", "ETRF2014"),
        ("ETRF2020", "ETRF2020"),
        ("ETRS89", "ETRS89"),
        ("ITRF2020", "ITRF2020"),
        ("IGS20", "ITRF2020 (IGS20)"),
        ("ITRF2014", "ITRF2014"),
        ("IGB14", "ITRF2014 (IGb14)"),
        ("ITRF2008", "ITRF2008"),
        ("NAD83", "NAD83"),
        ("GDA2020", "GDA2020"),
        ("WGS84", "WGS84"),
        ("WGS 84", "WGS84"),
    ] {
        if up.contains(k) {
            return Some(name.to_string());
        }
    }
    None
}

/// Latitude ou longitude : degrés décimaux, ou degrés minutes secondes (`48 37 30.873 N`).
fn angle(s: &str) -> Option<f64> {
    let up = s.to_uppercase();
    let neg = up.contains(" S")
        || up.contains(" W")
        || up.contains(" O")
        || up.trim_end().ends_with('S')
        || up.trim_end().ends_with('W');
    let v = nums(s);
    let a = match v.as_slice() {
        [d, m, sec, ..]
            if *m >= 0.0 && *m < 60.0 && *sec >= 0.0 && *sec < 60.0 && d.fract() == 0.0 =>
        {
            d.abs() + m / 60.0 + sec / 3600.0
        }
        [d, ..] => d.abs(),
        [] => return None,
    };
    let sign = if neg || v.first().is_some_and(|d| *d < 0.0) {
        -1.0
    } else {
        1.0
    };
    Some(sign * a)
}

fn ecef_ok(p: [f64; 3]) -> bool {
    let r = (p[0] * p[0] + p[1] * p[1] + p[2] * p[2]).sqrt();
    (6_300_000.0..6_400_000.0).contains(&r)
}

fn to_llh(p: [f64; 3]) -> [f64; 3] {
    let l = gnss_codec::geo::ecef_to_llh(gnss_codec::geo::Ecef {
        x: p[0],
        y: p[1],
        z: p[2],
    });
    [l.lat, l.lon, l.h]
}

fn to_ecef(p: [f64; 3]) -> [f64; 3] {
    let e = gnss_codec::geo::llh_to_ecef(gnss_codec::geo::Llh {
        lat: p[0],
        lon: p[1],
        h: p[2],
    });
    [e.x, e.y, e.z]
}

/// X, Y, Z étiquetés (`X = 4218241.0011`, `X: … m`) dans un bloc de lignes.
fn xyz(lines: &[&str]) -> Option<[f64; 3]> {
    let mut v: [Option<f64>; 3] = [None; 3];
    for l in lines {
        let t = l.trim();
        let up = t.to_uppercase();
        // Plusieurs étiquettes sur une ligne (« X: … Y: … Z: … »).
        for (k, key) in ["X", "Y", "Z"].iter().enumerate() {
            if v[k].is_some() {
                continue;
            }
            let mut from = 0;
            while let Some(p) = up[from..].find(key) {
                let at = from + p;
                let before_ok = at == 0 || !up.as_bytes()[at - 1].is_ascii_alphanumeric();
                let rest = up[at + 1..].trim_start();
                if before_ok
                    && (rest.starts_with(':') || rest.starts_with('=') || rest.starts_with("(M)"))
                {
                    if let Some(n) = first_num(&t[at + 1..]).filter(|n| n.abs() > 1000.0) {
                        v[k] = Some(n);
                        break;
                    }
                }
                from = at + 1;
            }
        }
    }
    let p = [v[0]?, v[1]?, v[2]?];
    ecef_ok(p).then_some(p)
}

/// Antenne inconnue (pas de calibration) : position au centre de phase moyen.
fn uncalibrated(antenna: &str) -> bool {
    let up = antenna.to_uppercase();
    up.is_empty()
        || up.contains("ADVNULLANTENNA")
        || up.contains("UNKNOWN")
        || up.starts_with("NONE")
}

fn finish(mut p: Parsed) -> Result<Parsed> {
    if p.ecef.is_none() && p.llh.is_none() {
        bail!("aucune position reconnue dans ce texte : saisissez-la à la main");
    }
    if p.llh.is_none() {
        p.llh = p.ecef.map(to_llh);
    }
    if p.ecef.is_none() {
        p.ecef = p.llh.map(to_ecef);
    }
    if let (Some(e), Some(l)) = (p.ecef, p.llh) {
        let d = to_ecef(l);
        let gap = ((d[0] - e[0]).powi(2) + (d[1] - e[1]).powi(2) + (d[2] - e[2]).powi(2)).sqrt();
        if gap > 0.05 {
            p.warnings.push(format!("les coordonnées cartésiennes et géographiques du rapport diffèrent de {:.2} m : vérifiez le repère et l'ellipsoïde", gap));
        }
    }
    // Repère : celui du réseau Centipède est RGF93 / ETRS89.
    match p.frame.as_deref() {
        None => p.warnings.push("repère non indiqué : précisez-le (RGF93 pour le réseau Centipède)".into()),
        Some(f) if f.starts_with("RGF93") || f.starts_with("ETRS89") || f.starts_with("ETRF") => {}
        Some(f) => p.warnings.push(format!("repère {f} : le réseau Centipède attend RGF93 / ETRS89. La Station ne convertit pas : faites calculer la position dans ce repère (IGN « Calcul GNSS en ligne »), sinon l'écart peut atteindre plusieurs décimètres")),
    }
    if p.epoch.is_none() {
        p.warnings
            .push("époque des coordonnées non indiquée : à confirmer".into());
    }
    // Convention d'antenne.
    let h = p.arp_height_m.unwrap_or(0.0);
    let ant = p.antenna.clone().unwrap_or_default();
    if p.antenna.is_some() && uncalibrated(&ant) && h.abs() < 1e-4 {
        p.point = "phase_center";
        p.arp_llh = p.llh;
        p.convention = format!("Calcul fait avec l'antenne « {} » et une hauteur ARP nulle : la position obtenue est un centre de phase moyen, pas l'ARP. La Station la déclare telle quelle et n'ajoute aucun décalage (convention ADVNULLANTENNA du réseau Centipède).", ant.trim());
    } else if p.antenna.is_some() && !uncalibrated(&ant) && h.abs() >= 1e-4 {
        p.point = "marker";
        p.arp_llh = p.llh.map(|l| [l[0], l[1], l[2] + h]);
        p.convention = format!("Calcul fait avec l'antenne calibrée « {} » et une hauteur ARP de {:.4} m : la position du rapport est celle du repère au sol. La Station en déduit l'ARP en ajoutant cette hauteur (hauteur ellipsoïdale + {:.4} m).", ant.trim(), h, h);
    } else if p.antenna.is_some() && !uncalibrated(&ant) {
        p.point = "arp";
        p.arp_llh = p.llh;
        p.convention = format!("Calcul fait avec l'antenne calibrée « {} » sans hauteur : la position est celle de l'ARP, déclarée telle quelle.", ant.trim());
    } else {
        p.point = "unknown";
        p.arp_llh = p.llh;
        p.convention = "Antenne et hauteur du calcul inconnues : la position est déclarée telle quelle ; vérifiez si elle désigne l'ARP, un repère au sol ou un centre de phase.".into();
        if h.abs() >= 1e-4 {
            p.warnings.push(format!(
                "hauteur d'antenne {h:.4} m avec une antenne inconnue : vérifiez la convention"
            ));
        }
    }
    // Origine proposée.
    let mut o = p.service_name.clone();
    if let Some(d) = &p.computed_on {
        o.push_str(&format!(" du {}", d.split_whitespace().next().unwrap_or(d)));
    }
    if let Some(s) = &p.software {
        o.push_str(&format!(", {s}"));
    }
    if let Some(s) = p.sigma_neu_m {
        o.push_str(&format!(
            ", exactitude H ±{} mm",
            format!("{:.1}", s[2] * 1000.0).replace('.', ",")
        ));
    }
    if let Some(n) = p.solutions {
        o.push_str(&format!(", {n} solutions fixées"));
    }
    p.origin = o;
    Ok(p)
}

/// IGN « Calcul GNSS en ligne ».
fn ign(text: &str) -> Result<Parsed> {
    let lines: Vec<&str> = text.lines().collect();
    let mut p = Parsed {
        service: "ign",
        service_name: "calcul IGN".into(),
        ..Default::default()
    };
    let res = lines
        .iter()
        .position(|l| l.to_uppercase().contains("RESULTATS"))
        .unwrap_or(0);
    for (i, l) in lines.iter().enumerate() {
        let up = l.to_uppercase();
        if up.contains("DATE DU CALCUL") || up.contains("DATE DE CALCUL") {
            p.computed_on = after(l, "CALCUL").map(str::to_string);
        } else if up.starts_with("LOGICIEL") {
            p.software =
                after(l, "LOGICIEL").map(|s| s.replace("GNSS Software ", "").trim().to_string());
        } else if up.contains("EN-TETE ANTENNE") {
            p.antenna = after(l, "EN-TETE ANTENNE")
                .map(|s| s.split_whitespace().collect::<Vec<_>>().join(" "));
        } else if up.contains("EN-TETE ANT H/E/N") {
            p.arp_height_m = after(l, "H/E/N").and_then(first_num);
        } else if up.contains("EPOQUE") && i >= res {
            p.epoch = after(l, "COORDONNEES")
                .or_else(|| after(l, "EPOQUE"))
                .map(str::to_string);
        } else if (up.contains("E_N") || up.contains("E_H")) && i >= res {
            let n = after(l, "E_N").and_then(first_num);
            let e = after(l, "E_E").and_then(first_num);
            let h = after(l, "E_H").and_then(first_num);
            if let (Some(n), Some(e), Some(h)) = (n, e, h) {
                p.sigma_neu_m = Some([n, e, h]);
            }
        } else if up.trim_start().starts_with("L1 N/E/H") || up.trim_start().starts_with("L2 N/E/H")
        {
            let v = after(l, "N/E/H").map(nums).unwrap_or_default();
            let zero = v.iter().all(|x| x.abs() < 1e-6);
            p.phase_centers_zero = Some(p.phase_centers_zero.unwrap_or(true) && zero);
        }
    }
    // Bloc « POSITION RGF93 … » : X, Y, Z ; « COORDONNEES GEOGRAPHIQUES » : latitude, longitude, HELL.
    if let Some(at) = lines
        .iter()
        .skip(res)
        .position(|l| l.to_uppercase().contains("POSITION"))
    {
        let at = res + at;
        p.frame = frame_of(lines[at]);
        p.ecef = xyz(&lines[at..(at + 6).min(lines.len())]);
    }
    if let Some(at) = lines
        .iter()
        .skip(res)
        .position(|l| l.to_uppercase().contains("GEOGRAPHIQUES"))
    {
        let at = res + at;
        if p.frame.is_none() {
            p.frame = frame_of(lines[at]);
        }
        let (mut la, mut lo, mut h) = (None, None, None);
        for l in &lines[at..(at + 6).min(lines.len())] {
            let up = l.to_uppercase();
            if up.contains("LATITUDE") {
                la = after(l, "LATITUDE").and_then(angle);
            } else if up.contains("LONGITUDE") {
                lo = after(l, "LONGITUDE").and_then(angle);
            } else if up.contains("HELL") || up.contains("HAUTEUR ELL") {
                h = after(l, "HELL")
                    .or_else(|| after(l, "ELLIPSOIDALE"))
                    .and_then(first_num);
            }
        }
        if let (Some(a), Some(b), Some(c)) = (la, lo, h) {
            p.llh = Some([a, b, c]);
        }
    }
    if p.frame.is_none() {
        p.frame = frame_of(&lines[res..].join("\n"));
    }
    finish(p)
}

/// OPUS de NGS : `REF FRAME: NAD_83(2011)(EPOCH:2010.0000)  ITRF2014 (EPOCH:2025.8)`, `X: … (m)`,
/// `LAT:  40 0 1.23  …`, `EL HGT: … (m)`, `ANTENNA NAME:`, `ARP HEIGHT:`. Les coordonnées ITRF
/// (seconde colonne) sont retenues.
fn opus(text: &str) -> Result<Parsed> {
    let mut p = Parsed {
        service: "opus",
        service_name: "calcul OPUS (NGS)".into(),
        ..Default::default()
    };
    let (mut x, mut y, mut z, mut la, mut lo, mut h) = (None, None, None, None, None, None);
    let mut itrf = None;
    for l in text.lines() {
        let up = l.to_uppercase();
        let t = up.trim_start();
        if t.starts_with("REF FRAME") {
            itrf = up
                .split_whitespace()
                .find(|w| w.starts_with("ITRF") || w.starts_with("IGS"))
                .map(|w| w.split('(').next().unwrap_or(w).to_string());
            p.epoch = up
                .rsplit("EPOCH:")
                .next()
                .map(|s| s.trim_end_matches(')').trim().to_string());
        } else if t.starts_with("SOLUTION RUN") || t.starts_with("SOFTWARE") {
            if t.starts_with("SOFTWARE") {
                p.software = after(l, "SOFTWARE").map(str::to_string);
            } else {
                p.computed_on = after(l, "RUN").map(str::to_string);
            }
        } else if t.starts_with("ANTENNA NAME") {
            p.antenna = after(l, "ANTENNA NAME")
                .map(|s| s.split_whitespace().take(2).collect::<Vec<_>>().join(" "));
        } else if t.starts_with("ARP HEIGHT") {
            p.arp_height_m = after(l, "ARP HEIGHT").and_then(first_num);
        } else if t.starts_with("X:") || t.starts_with("Y:") || t.starts_with("Z:") {
            // Deux colonnes (NAD83, ITRF) : la seconde quand elle existe.
            let v: Vec<f64> = nums(&l[l.find(':').map(|i| i + 1).unwrap_or(0)..])
                .into_iter()
                .filter(|v| v.abs() > 1000.0)
                .collect();
            let val = v.get(1).or(v.first()).copied();
            match &t[..1] {
                "X" => x = val,
                "Y" => y = val,
                _ => z = val,
            }
        } else if t.starts_with("LAT:") {
            la = after(l, "LAT").and_then(angle);
        } else if t.starts_with("E LON:") || t.starts_with("W LON:") {
            lo = after(l, "LON")
                .and_then(angle)
                .map(|v| if t.starts_with('W') { -v.abs() } else { v });
        } else if t.starts_with("EL HGT:") {
            h = after(l, "EL HGT").and_then(first_num);
        }
    }
    p.frame = itrf.or_else(|| frame_of(text));
    if let (Some(x), Some(y), Some(z)) = (x, y, z) {
        p.ecef = Some([x, y, z]).filter(|e| ecef_ok(*e));
    }
    if p.ecef.is_none() {
        if let (Some(a), Some(b), Some(c)) = (la, lo, h) {
            p.llh = Some([a, b, c]);
        }
    }
    finish(p)
}

/// RTKLIB / MRTKLIB / rtkpost `.pos` : moyenne des solutions fixées (Q = 1), sinon de toutes.
fn rtklib(text: &str) -> Result<Parsed> {
    let mut p = Parsed {
        service: "rtklib",
        service_name: "calcul RTKLIB (.pos)".into(),
        ..Default::default()
    };
    let mut xyz_mode = false;
    let (mut fixed, mut all) = (Vec::new(), Vec::new());
    for l in text.lines() {
        if let Some(h) = l.strip_prefix('%') {
            let up = h.to_uppercase();
            if up.contains("X-ECEF") {
                xyz_mode = true;
            }
            if up.contains("PROGRAM") {
                p.software = h.split(':').nth(1).map(|s| s.trim().to_string());
            }
            if p.frame.is_none() {
                p.frame = frame_of(h);
            }
            continue;
        }
        let f: Vec<&str> = l.split_whitespace().collect();
        if f.len() < 6 {
            continue;
        }
        let v: Vec<f64> = f[2..6].iter().filter_map(|s| s.parse().ok()).collect();
        if v.len() != 4 {
            continue;
        }
        if p.epoch.is_none() {
            p.epoch = Some(f[0].to_string());
            p.computed_on = Some(f[0].replace('/', "-"));
        }
        let q = v[3] as u8;
        let pos = [v[0], v[1], v[2]];
        all.push(pos);
        if q == 1 {
            fixed.push(pos);
        }
    }
    let use_fixed = !fixed.is_empty();
    let set = if use_fixed { &fixed } else { &all };
    if set.is_empty() {
        bail!("aucune solution dans ce fichier .pos");
    }
    let n = set.len() as f64;
    let mean = [0, 1, 2].map(|k| set.iter().map(|p| p[k]).sum::<f64>() / n);
    if !use_fixed {
        p.warnings
            .push("aucune solution fixée : moyenne de solutions flottantes, à vérifier".into());
    }
    p.solutions = Some(set.len());
    if xyz_mode {
        p.ecef = Some(mean);
    } else {
        p.llh = Some(mean);
    }
    if p.frame.is_none() {
        p.frame = Some("WGS84".into());
        p.warnings.push("RTKLIB écrit « WGS84 » : le repère réel est celui de la base de référence ou des produits utilisés".into());
    }
    finish(p)
}

/// Repli générique : X/Y/Z étiquetés, ou latitude/longitude/hauteur.
fn generic(text: &str) -> Result<Parsed> {
    let lines: Vec<&str> = text.lines().collect();
    let mut p = Parsed {
        service: "generic",
        service_name: "rapport collé".into(),
        frame: frame_of(text),
        ..Default::default()
    };
    p.ecef = xyz(&lines);
    if p.ecef.is_none() {
        let (mut la, mut lo, mut h) = (None, None, None);
        for l in &lines {
            let up = l.to_uppercase();
            if la.is_none() && (up.contains("LAT")) {
                la = after(l, "LATITUDE")
                    .or_else(|| after(l, "LAT"))
                    .and_then(angle);
            }
            if lo.is_none() && (up.contains("LON")) {
                lo = after(l, "LONGITUDE")
                    .or_else(|| after(l, "LON"))
                    .and_then(angle);
            }
            if h.is_none()
                && (up.contains("HAUTEUR")
                    || up.contains("HEIGHT")
                    || up.contains("HELL")
                    || up.contains("ELL"))
            {
                h = l
                    .find(':')
                    .or_else(|| l.find('='))
                    .and_then(|i| first_num(&l[i + 1..]));
            }
        }
        if let (Some(a), Some(b), Some(c)) = (la, lo, h) {
            if (-90.0..=90.0).contains(&a) && (-180.0..=180.0).contains(&b) {
                p.llh = Some([a, b, c]);
            }
        }
    }
    p.warnings
        .push("rapport d'un service non reconnu : confirmez le repère et l'époque".into());
    finish(p)
}

/// Lit un rapport collé (64 Kio au plus) et rend ce qui a été compris.
pub fn parse(text: &str) -> Result<Parsed> {
    if text.len() > 512 * 1024 {
        bail!("texte trop long (512 Kio au plus)");
    }
    let up = text.to_uppercase();
    if up.contains("CALCUL GNSS EN LIGNE")
        || up.contains("CALCUL EN LIGNE")
        || (up.contains("EN-TETE ANTENNE") && up.contains("RESULTATS"))
    {
        return ign(text);
    }
    if up.contains("OPUS") && up.contains("REF FRAME") {
        return opus(text);
    }
    if up.contains("RTKPOST")
        || up.contains("RTKLIB")
        || up.contains("LATITUDE(DEG)")
        || up.contains("X-ECEF(M)")
    {
        return rtklib(text);
    }
    generic(text)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fixture(name: &str) -> String {
        std::fs::read_to_string(
            std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
                .join("tests/fixtures/rapports")
                .join(name),
        )
        .unwrap()
    }

    #[test]
    fn rapport_ign_du_proprietaire() {
        let p = parse(&fixture("ign-calcul-gnss-en-ligne.txt")).unwrap();
        assert_eq!(p.service, "ign");
        assert_eq!(p.ecef, Some([4218241.0011, 218780.6086, 4763242.5719]));
        assert_eq!(p.llh, Some([48.625242623, 2.969006192, 170.5124]));
        assert_eq!(p.frame.as_deref(), Some("RGF93"));
        assert_eq!(p.epoch.as_deref(), Some("2025.836"));
        assert_eq!(p.antenna.as_deref(), Some("ADVNULLANTENNA NONE"));
        assert_eq!(p.arp_height_m, Some(0.0));
        assert_eq!(p.phase_centers_zero, Some(true));
        assert_eq!(p.sigma_neu_m, Some([0.0041, 0.0038, 0.0176]));
        // Antenne inconnue, hauteur nulle : centre de phase moyen, aucun décalage.
        assert_eq!(p.point, "phase_center");
        assert_eq!(p.arp_llh, p.llh);
        assert!(
            p.convention.contains("centre de phase moyen")
                && p.convention.contains("aucun décalage")
        );
        assert_eq!(
            p.origin,
            "calcul IGN du 02/11/2025, Bernese 5.2, exactitude H ±17,6 mm"
        );
        // Cartésiennes et géographiques cohérentes : pas d'avertissement de repère.
        assert!(p.warnings.is_empty(), "{:?}", p.warnings);
    }

    #[test]
    fn antenne_calibree_et_hauteur_arp_au_repere_au_sol() {
        let t = fixture("ign-calcul-gnss-en-ligne.txt")
            .replace("ADVNULLANTENNA   NONE", "TRM59800.00     SCIS")
            .replace(
                "    0.0000     0.0000     0.0000",
                "    1.5230     0.0000     0.0000",
            );
        let p = parse(&t).unwrap();
        assert_eq!(p.point, "marker");
        assert_eq!(p.arp_height_m, Some(1.523));
        let arp = p.arp_llh.unwrap();
        assert!((arp[2] - (170.5124 + 1.523)).abs() < 1e-9);
        assert!(p.convention.contains("repère au sol"));
    }

    #[test]
    fn rtklib_moyenne_des_solutions_fixees() {
        let p = parse(&fixture("rtklib.pos")).unwrap();
        assert_eq!(p.service, "rtklib");
        assert_eq!(p.solutions, Some(3));
        let l = p.llh.unwrap();
        assert!(
            (l[0] - 45.1234567).abs() < 1e-9 && (l[2] - 312.4).abs() < 1e-6,
            "{l:?}"
        );
        assert!(p.warnings.iter().any(|w| w.contains("WGS84")));
    }

    #[test]
    fn repli_generique_et_repere_a_confirmer() {
        let p = parse(&fixture("generique.txt")).unwrap();
        assert_eq!(p.service, "generic");
        assert_eq!(p.ecef, Some([4100000.123, 310000.456, 4800000.789]));
        assert!(p.warnings.iter().any(|w| w.contains("repère non indiqué")));
        // Repère étranger au réseau : signalé, pas converti.
        let p = parse("Coordonnées ITRF2020 époque 2025.8\nX = 4100000.123\nY = 310000.456\nZ = 4800000.789\n").unwrap();
        assert_eq!(p.frame.as_deref(), Some("ITRF2020"));
        assert!(p.warnings.iter().any(|w| w.contains("ne convertit pas")));
        // Latitude en degrés minutes secondes.
        let p = parse("Latitude : 48 37 30.87344 N\nLongitude : 2 58 08.42229 E\nHauteur ellipsoïdale : 170.512 m\nRGF93").unwrap();
        let l = p.llh.unwrap();
        assert!(
            (l[0] - 48.625242622).abs() < 1e-8 && (l[1] - 2.969006192).abs() < 1e-8,
            "{l:?}"
        );
        assert!(parse("rien d'utile ici").is_err());
    }

    #[test]
    fn opus_retient_l_itrf() {
        let t = "OPUS SOLUTION REPORT\nSOFTWARE: page5 2008.25\nSOLUTION RUN: 2025-11-02\nANTENNA NAME: TRM59800.00 SCIS\nARP HEIGHT: 1.500\nREF FRAME: NAD_83(2011)(EPOCH:2010.0000) ITRF2014 (EPOCH:2025.8370)\n X: -1288390.000(m) 0.010(m) -1288391.000(m) 0.010(m)\n Y: -4720786.000(m) 0.020(m) -4720785.000(m) 0.020(m)\n Z: 4079778.000(m) 0.015(m) 4079778.500(m) 0.015(m)\n";
        let p = parse(t).unwrap();
        assert_eq!(p.service, "opus");
        assert_eq!(p.frame.as_deref(), Some("ITRF2014"));
        assert_eq!(p.ecef, Some([-1288391.0, -4720785.0, 4079778.5]));
        assert_eq!(p.point, "marker");
    }
}

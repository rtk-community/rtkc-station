//! Contrôle de conformité d'un fichier RINEX d'observations (3.0x ou 4.0x) et rapport par
//! satellite, à la manière des contrôles d'archive IGS (gfzrnx, teqc) :
//!
//! - **en-tête** : étiquettes en colonnes 61 à 80, lignes de 80 caractères au plus, enregistrements
//!   obligatoires selon la version (3.0x : `SYS / PHASE SHIFT`, et avec GLONASS
//!   `GLONASS SLOT / FRQ #` et `GLONASS COD/PHS/BIS` ; 4.0x : ces deux derniers dépréciés),
//!   types d'observation bien formés et en nombre annoncé, système de temps de
//!   `TIME OF FIRST OBS` pour un fichier multi-GNSS ;
//! - **données** : enregistrements d'époque `>` lisibles, dans l'ordre, nombre de satellites
//!   annoncé, satellites des seuls systèmes déclarés et sans doublon, lignes à la largeur des
//!   types déclarés, valeurs F14.3, première époque égale à `TIME OF FIRST OBS`, intervalle
//!   cohérent avec `INTERVAL`, trous ;
//! - **rapport par satellite** : époques, complétude, observations par type, sauts de cycle
//!   signalés (bit 0 de l'indicateur de perte de verrouillage sur les phases).
//!
//! Sources : formats RINEX 3.05 (IGS, 2020) et 4.02 (IGS/RTCM, 2024), tables A2 et A3.

use std::collections::{BTreeMap, HashMap, HashSet};

use serde::Serialize;

/// Gravité d'un constat.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Level {
    /// Non conforme : un lecteur strict refusera le fichier ou le lira mal.
    Error,
    /// Accepté par les lecteurs, mais contraire à une recommandation du format.
    Warning,
}

#[derive(Debug, Clone, Serialize)]
pub struct Finding {
    pub level: Level,
    /// Numéro de ligne (1 = première), 0 pour un constat sur le fichier entier.
    pub line: usize,
    pub message: String,
}

#[derive(Debug, Clone, Serialize)]
pub struct SatReport {
    pub sat: String,
    pub epochs: usize,
    /// Part des époques du fichier où le satellite figure (0 à 1).
    pub presence: f64,
    /// Observations présentes par type (`C1C`, `L1C`…).
    pub obs: BTreeMap<String, usize>,
    /// Sauts de cycle signalés (LLI bit 0) sur les phases.
    pub slips: usize,
}

#[derive(Debug, Clone, Serialize)]
pub struct ObsReport {
    pub version: String,
    pub marker: String,
    pub receiver: String,
    pub antenna: String,
    pub epochs: usize,
    /// Première et dernière époques (« AAAA-MM-JJ hh:mm:ss.s »).
    pub first: Option<String>,
    pub last: Option<String>,
    pub interval_s: Option<f64>,
    /// Trous (écart supérieur à 1,5 intervalle) et époques manquantes qu'ils représentent.
    pub gaps: usize,
    pub missing_epochs: usize,
    pub systems: Vec<String>,
    pub obs_types: BTreeMap<String, Vec<String>>,
    pub errors: usize,
    pub warnings: usize,
    /// Constats (les 50 premiers ; `errors` et `warnings` les comptent tous).
    pub findings: Vec<Finding>,
    pub sats: Vec<SatReport>,
    pub conform: bool,
}

const MAX_FINDINGS: usize = 50;

const LABELS: &[&str] = &[
    "RINEX VERSION / TYPE",
    "PGM / RUN BY / DATE",
    "COMMENT",
    "MARKER NAME",
    "MARKER NUMBER",
    "MARKER TYPE",
    "OBSERVER / AGENCY",
    "REC # / TYPE / VERS",
    "ANT # / TYPE",
    "APPROX POSITION XYZ",
    "ANTENNA: DELTA H/E/N",
    "ANTENNA: DELTA X/Y/Z",
    "ANTENNA:PHASECENTER",
    "ANTENNA: B.SIGHT XYZ",
    "ANTENNA: ZERODIR AZI",
    "ANTENNA: ZERODIR XYZ",
    "CENTER OF MASS: XYZ",
    "DOI",
    "LICENSE OF USE",
    "STATION INFORMATION",
    "SYS / # / OBS TYPES",
    "SIGNAL STRENGTH UNIT",
    "INTERVAL",
    "TIME OF FIRST OBS",
    "TIME OF LAST OBS",
    "RCV CLOCK OFFS APPL",
    "SYS / DCBS APPLIED",
    "SYS / PCVS APPLIED",
    "SYS / SCALE FACTOR",
    "SYS / PHASE SHIFT",
    "GLONASS SLOT / FRQ #",
    "GLONASS COD/PHS/BIS",
    "LEAP SECONDS",
    "# OF SATELLITES",
    "PRN / # OF OBS",
    "END OF HEADER",
];

struct Ctx {
    findings: Vec<Finding>,
    errors: usize,
    warnings: usize,
}

impl Ctx {
    fn push(&mut self, level: Level, line: usize, message: String) {
        match level {
            Level::Error => self.errors += 1,
            Level::Warning => self.warnings += 1,
        }
        if self.findings.len() < MAX_FINDINGS {
            self.findings.push(Finding {
                level,
                line,
                message,
            });
        }
    }
    fn err(&mut self, line: usize, m: impl Into<String>) {
        self.push(Level::Error, line, m.into());
    }
    fn warn(&mut self, line: usize, m: impl Into<String>) {
        self.push(Level::Warning, line, m.into());
    }
}

/// Sous-chaîne par colonnes (0-indexées, fin exclue), vide hors de la ligne.
fn col(line: &str, a: usize, b: usize) -> &str {
    let n = line.len();
    if a >= n || !line.is_char_boundary(a.min(n)) || !line.is_char_boundary(b.min(n)) {
        return "";
    }
    &line[a..b.min(n)]
}

/// Époque d'un enregistrement, en secondes depuis 1980 (calendrier grégorien, sans saut).
fn civil_seconds(y: i64, mo: i64, d: i64, h: i64, mi: i64, s: f64) -> Option<f64> {
    if !(1980..=2200).contains(&y)
        || !(1..=12).contains(&mo)
        || !(1..=31).contains(&d)
        || !(0..=23).contains(&h)
        || !(0..=59).contains(&mi)
        || !(0.0..61.0).contains(&s)
    {
        return None;
    }
    // Jours depuis l'époque civile (algorithme de Howard Hinnant).
    let (yy, mm) = if mo <= 2 {
        (y - 1, mo + 9)
    } else {
        (y, mo - 3)
    };
    let era = yy.div_euclid(400);
    let yoe = yy - era * 400;
    let doy = (153 * mm + 2) / 5 + d - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    let days = era * 146_097 + doe - 719_468;
    Some(days as f64 * 86_400.0 + (h * 3600 + mi * 60) as f64 + s)
}

fn fmt_epoch(y: i64, mo: i64, d: i64, h: i64, mi: i64, s: f64) -> String {
    format!("{y:04}-{mo:02}-{d:02} {h:02}:{mi:02}:{s:04.1}")
}

fn valid_obs_type(t: &str) -> bool {
    let b = t.as_bytes();
    b.len() == 3
        && matches!(b[0], b'C' | b'L' | b'D' | b'S' | b'X')
        && b[1].is_ascii_digit()
        && b[1] != b'0'
        && (b[2].is_ascii_uppercase() || b[0] == b'X')
}

/// Contrôle un fichier RINEX d'observations complet (texte décompressé).
pub fn check_obs(text: &str) -> ObsReport {
    let mut c = Ctx {
        findings: Vec::new(),
        errors: 0,
        warnings: 0,
    };
    let lines: Vec<&str> = text.lines().collect();
    let mut version = String::new();
    let mut vnum = 0.0;
    let mut marker = String::new();
    let mut receiver = String::new();
    let mut antenna = String::new();
    let mut seen: HashSet<&'static str> = HashSet::new();
    let mut obs_types: BTreeMap<char, Vec<String>> = BTreeMap::new();
    let mut declared: HashMap<char, usize> = HashMap::new();
    let mut cur_sys: Option<char> = None;
    let mut phase_shift_sys: HashSet<char> = HashSet::new();
    let mut interval: Option<f64> = None;
    let mut first_obs: Option<(f64, String)> = None;
    let mut marker_type: Option<String> = None;
    let mut end = None;

    for (i, line) in lines.iter().enumerate() {
        let n = i + 1;
        if line.len() > 80 {
            c.err(
                n,
                format!("en-tête : ligne de {} caractères (80 au plus)", line.len()),
            );
        }
        let label = col(line, 60, 80).trim_end();
        let Some(&known) = LABELS.iter().find(|l| **l == label) else {
            if label.is_empty() {
                c.err(n, "en-tête : étiquette absente des colonnes 61 à 80");
            } else {
                c.warn(n, format!("en-tête : étiquette inconnue « {label} »"));
            }
            continue;
        };
        if i == 0 && known != "RINEX VERSION / TYPE" {
            c.err(n, "la première ligne doit être RINEX VERSION / TYPE");
        }
        seen.insert(known);
        match known {
            "RINEX VERSION / TYPE" => {
                version = col(line, 0, 9).trim().to_string();
                vnum = version.parse().unwrap_or(0.0);
                if !(3.0..5.0).contains(&vnum) {
                    c.err(n, format!("version « {version} » : 3.0x ou 4.0x attendue"));
                }
                if col(line, 20, 21) != "O" {
                    c.err(
                        n,
                        "type de fichier : « O » (observations) attendu en colonne 21",
                    );
                }
            }
            "MARKER NAME" => marker = col(line, 0, 60).trim().to_string(),
            "MARKER TYPE" => marker_type = Some(col(line, 0, 20).trim().to_string()),
            "REC # / TYPE / VERS" => receiver = col(line, 20, 40).trim().to_string(),
            "ANT # / TYPE" => antenna = col(line, 20, 40).trim().to_string(),
            "APPROX POSITION XYZ" => {
                let ok =
                    (0..3).all(|k| col(line, 14 * k, 14 * k + 14).trim().parse::<f64>().is_ok());
                if !ok {
                    c.err(n, "APPROX POSITION XYZ illisible (3F14.4)");
                }
            }
            "SYS / # / OBS TYPES" => {
                let s = col(line, 0, 1).chars().next().unwrap_or(' ');
                if s != ' ' {
                    if !"GRECJIS".contains(s) {
                        c.err(n, format!("système « {s} » inconnu"));
                    }
                    match col(line, 3, 6).trim().parse::<usize>() {
                        Ok(k) => {
                            declared.insert(s, k);
                        }
                        Err(_) => c.err(
                            n,
                            "nombre de types d'observation illisible (colonnes 4 à 6)",
                        ),
                    }
                    if obs_types.contains_key(&s) {
                        c.err(n, format!("types d'observation de {s} déclarés deux fois"));
                    }
                    obs_types.insert(s, Vec::new());
                    cur_sys = Some(s);
                } else if cur_sys.is_none() {
                    c.err(n, "suite de SYS / # / OBS TYPES sans système");
                }
                if let Some(s) = cur_sys {
                    for k in 0..13 {
                        let t = col(line, 7 + 4 * k, 10 + 4 * k).trim();
                        if t.is_empty() {
                            continue;
                        }
                        if !valid_obs_type(t) {
                            c.err(n, format!("type d'observation « {t} » mal formé"));
                        }
                        obs_types.entry(s).or_default().push(t.to_string());
                    }
                }
            }
            "SYS / PHASE SHIFT" => {
                if let Some(s) = col(line, 0, 1).chars().next().filter(|c| *c != ' ') {
                    phase_shift_sys.insert(s);
                }
            }
            "INTERVAL" => match col(line, 0, 10).trim().parse::<f64>() {
                Ok(v) if v > 0.0 => interval = Some(v),
                _ => c.err(n, "INTERVAL illisible (F10.3, positif)"),
            },
            "TIME OF FIRST OBS" => {
                let f = |a, b| col(line, a, b).trim().parse::<i64>().ok();
                let s = col(line, 30, 43).trim().parse::<f64>().ok();
                match (f(0, 6), f(6, 12), f(12, 18), f(18, 24), f(24, 30), s) {
                    (Some(y), Some(mo), Some(d), Some(h), Some(mi), Some(s)) => {
                        match civil_seconds(y, mo, d, h, mi, s) {
                            Some(t) => first_obs = Some((t, col(line, 48, 51).trim().to_string())),
                            None => c.err(n, "TIME OF FIRST OBS hors calendrier"),
                        }
                    }
                    _ => c.err(n, "TIME OF FIRST OBS illisible (5I6,F13.7,5X,A3)"),
                }
            }
            "END OF HEADER" => {
                end = Some(i);
                break;
            }
            _ => {}
        }
        if known != "SYS / # / OBS TYPES" && known != "COMMENT" {
            cur_sys = None;
        }
    }

    let Some(end) = end else {
        c.err(0, "END OF HEADER absent : en-tête non terminé");
        return finish(
            c,
            version,
            marker,
            receiver,
            antenna,
            obs_types,
            Vec::new(),
            Stats::default(),
        );
    };

    // Enregistrements obligatoires.
    let v3 = vnum < 4.0;
    let mut required = vec![
        "PGM / RUN BY / DATE",
        "MARKER NAME",
        "OBSERVER / AGENCY",
        "REC # / TYPE / VERS",
        "ANT # / TYPE",
        "ANTENNA: DELTA H/E/N",
        "SYS / # / OBS TYPES",
        "TIME OF FIRST OBS",
    ];
    let has_glo = obs_types.contains_key(&'R');
    if has_glo {
        required.push("GLONASS SLOT / FRQ #");
    }
    if v3 {
        required.push("SYS / PHASE SHIFT");
        if has_glo {
            required.push("GLONASS COD/PHS/BIS");
        }
    }
    for r in required {
        if !seen.contains(r) {
            c.err(0, format!("enregistrement obligatoire absent : {r}"));
        }
    }
    if !seen.contains("APPROX POSITION XYZ") {
        c.warn(
            0,
            "APPROX POSITION XYZ absent (facultatif seulement pour un mobile)",
        );
    }
    match marker_type.as_deref() {
        None => c.warn(
            0,
            "MARKER TYPE absent : requis sauf pour GEODETIC et NON_GEODETIC",
        ),
        Some("") => c.err(0, "MARKER TYPE vide"),
        _ => {}
    }
    if !v3 {
        for d in ["SYS / PHASE SHIFT", "GLONASS COD/PHS/BIS"] {
            if seen.contains(d) {
                c.warn(0, format!("{d} : déprécié en RINEX 4, à omettre"));
            }
        }
    }
    if v3 {
        for s in obs_types.keys() {
            let has_phase = obs_types[s].iter().any(|t| t.starts_with('L'));
            if has_phase && seen.contains("SYS / PHASE SHIFT") && !phase_shift_sys.contains(s) {
                c.err(
                    0,
                    format!("SYS / PHASE SHIFT : aucun enregistrement pour {s}"),
                );
            }
        }
    }
    for (s, types) in &obs_types {
        if let Some(k) = declared.get(s) {
            if *k != types.len() {
                c.err(
                    0,
                    format!(
                        "SYS / # / OBS TYPES de {s} : {k} annoncés, {} listés",
                        types.len()
                    ),
                );
            }
        }
    }
    if obs_types.values().flatten().any(|t| t.starts_with('S'))
        && !seen.contains("SIGNAL STRENGTH UNIT")
    {
        c.warn(
            0,
            "observations S sans SIGNAL STRENGTH UNIT (DBHZ recommandé)",
        );
    }
    if !seen.contains("LEAP SECONDS") {
        c.warn(0, "LEAP SECONDS absent (recommandé)");
    }
    if obs_types.len() > 1 {
        if let Some((_, sys)) = &first_obs {
            if sys.is_empty() {
                c.err(
                    0,
                    "TIME OF FIRST OBS sans système de temps (obligatoire en multi-GNSS)",
                );
            }
        }
    }

    // Données.
    let mut st = Stats::default();
    let mut per_sat: BTreeMap<String, (usize, BTreeMap<String, usize>, usize)> = BTreeMap::new();
    let mut prev_t: Option<f64> = None;
    let mut diffs: Vec<f64> = Vec::new();
    let mut i = end + 1;
    while i < lines.len() {
        let line = lines[i];
        let n = i + 1;
        i += 1;
        if line.trim().is_empty() {
            continue;
        }
        if !line.starts_with('>') {
            c.err(n, "ligne hors d'un enregistrement d'époque (« > » attendu)");
            continue;
        }
        let f = |a, b| col(line, a, b).trim().parse::<i64>().ok();
        let sec = col(line, 18, 29).trim().parse::<f64>().ok();
        let flag = col(line, 31, 32).trim().parse::<u8>().ok();
        let nsat = col(line, 32, 35).trim().parse::<usize>().ok();
        let (Some(flag), Some(nsat)) = (flag, nsat) else {
            c.err(
                n,
                "enregistrement d'époque illisible (indicateur ou nombre de satellites)",
            );
            continue;
        };
        if flag > 1 {
            // Événement : `nsat` lignes spéciales suivent.
            i += nsat;
            continue;
        }
        let t = match (f(2, 6), f(7, 9), f(10, 12), f(13, 15), f(16, 18), sec) {
            (Some(y), Some(mo), Some(d), Some(h), Some(mi), Some(s)) => {
                civil_seconds(y, mo, d, h, mi, s).map(|t| (t, fmt_epoch(y, mo, d, h, mi, s)))
            }
            _ => None,
        };
        let Some((t, label)) = t else {
            c.err(
                n,
                "date de l'époque illisible (> AAAA MM JJ hh mm ss.sssssss)",
            );
            i += nsat;
            continue;
        };
        if st.epochs == 0 {
            st.first = Some(label.clone());
            if let Some((t0, _)) = &first_obs {
                if (t - t0).abs() > 1e-6 {
                    c.err(n, "première époque différente de TIME OF FIRST OBS");
                }
            }
        }
        if let Some(p) = prev_t {
            if t <= p {
                c.err(n, "époque non postérieure à la précédente");
            } else {
                diffs.push(t - p);
            }
        }
        prev_t = Some(t);
        st.last = Some(label);
        st.epochs += 1;
        let mut in_epoch: HashSet<String> = HashSet::new();
        for _ in 0..nsat {
            let Some(sl) = lines.get(i) else {
                c.err(n, "fichier tronqué : satellites annoncés manquants");
                break;
            };
            let sn = i + 1;
            i += 1;
            if sl.starts_with('>') {
                c.err(sn, "moins de satellites que le nombre annoncé à l'époque");
                i -= 1;
                break;
            }
            let id = col(sl, 0, 3).to_string();
            let s = id.chars().next().unwrap_or(' ');
            // ASCII exigé avant de découper : un caractère multi-octet faisait paniquer `id[1..]`.
            let prn_ok =
                id.is_ascii() && id.len() == 3 && id[1..].chars().all(|ch| ch.is_ascii_digit());
            if !prn_ok {
                c.err(
                    sn,
                    format!("identifiant de satellite « {id} » (A1,I2.2 attendu)"),
                );
                continue;
            }
            let Some(types) = obs_types.get(&s) else {
                c.err(sn, format!("satellite {id} d'un système non déclaré"));
                continue;
            };
            if !in_epoch.insert(id.clone()) {
                c.err(sn, format!("satellite {id} deux fois dans l'époque"));
            }
            if sl.len() > 3 + 16 * types.len() {
                c.err(
                    sn,
                    format!(
                        "ligne de {id} plus longue que ses {} types déclarés",
                        types.len()
                    ),
                );
            }
            let e = per_sat.entry(id.clone()).or_default();
            e.0 += 1;
            for (k, ty) in types.iter().enumerate() {
                let a = 3 + 16 * k;
                let v = col(sl, a, a + 14);
                if v.trim().is_empty() {
                    continue;
                }
                if v.trim().parse::<f64>().is_err() {
                    c.err(sn, format!("valeur {ty} de {id} illisible (F14.3)"));
                    continue;
                }
                *e.1.entry(ty.clone()).or_default() += 1;
                let lli = col(sl, a + 14, a + 15).trim().parse::<u8>().unwrap_or(0);
                if ty.starts_with('L') && lli & 1 == 1 {
                    e.2 += 1;
                }
            }
        }
    }
    // Intervalle et trous.
    if !diffs.is_empty() {
        let mut d = diffs.clone();
        d.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
        let typical = d[d.len() / 2];
        let iv = interval.unwrap_or(typical);
        st.interval = Some(iv);
        if let Some(h) = interval {
            if (typical - h).abs() > 1e-3 {
                c.warn(
                    0,
                    format!("INTERVAL {h} s, mais époques espacées de {typical} s"),
                );
            }
        } else {
            c.warn(0, "INTERVAL absent (recommandé)");
        }
        for x in diffs {
            if x > 1.5 * iv {
                st.gaps += 1;
                st.missing += ((x / iv).round() as usize).saturating_sub(1);
            }
        }
    }
    if st.epochs == 0 {
        c.err(0, "aucune époque");
    }
    let sats: Vec<SatReport> = per_sat
        .into_iter()
        .map(|(sat, (n, obs, slips))| SatReport {
            presence: if st.epochs > 0 {
                n as f64 / st.epochs as f64
            } else {
                0.0
            },
            sat,
            epochs: n,
            obs,
            slips,
        })
        .collect();
    finish(c, version, marker, receiver, antenna, obs_types, sats, st)
}

#[derive(Default)]
struct Stats {
    epochs: usize,
    first: Option<String>,
    last: Option<String>,
    interval: Option<f64>,
    gaps: usize,
    missing: usize,
}

#[allow(clippy::too_many_arguments)]
fn finish(
    c: Ctx,
    version: String,
    marker: String,
    receiver: String,
    antenna: String,
    obs_types: BTreeMap<char, Vec<String>>,
    sats: Vec<SatReport>,
    st: Stats,
) -> ObsReport {
    ObsReport {
        version,
        marker,
        receiver,
        antenna,
        epochs: st.epochs,
        first: st.first,
        last: st.last,
        interval_s: st.interval,
        gaps: st.gaps,
        missing_epochs: st.missing,
        systems: obs_types.keys().map(|s| s.to_string()).collect(),
        obs_types: obs_types
            .into_iter()
            .map(|(k, v)| (k.to_string(), v))
            .collect(),
        conform: c.errors == 0,
        errors: c.errors,
        warnings: c.warnings,
        findings: c.findings,
        sats,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn h(content: &str, label: &str) -> String {
        format!("{content:<60}{label}\n")
    }

    /// Identifiant de satellite de trois octets dont un caractère multi-octet (« Gé ») : signalé
    /// comme illisible, sans panique (trouvé par mutation, audit du 10/11).
    #[test]
    fn identifiant_de_satellite_non_ascii() {
        let mut s = sample("3.05", false);
        let fin = s.find("END OF HEADER").expect("fin d'en-tête");
        let i = fin + s[fin..].find("\nG").expect("une ligne de satellite GPS") + 1;
        s.replace_range(i..i + 3, "Gé");
        let r = check_obs(&s);
        assert!(r
            .findings
            .iter()
            .any(|f| f.message.contains("identifiant de satellite")));
    }

    fn sample(version: &str, with_shift: bool) -> String {
        let mut s = String::new();
        s += &h(
            &format!(
                "{version:>9}{:11}{:<20}{:<20}",
                "", "OBSERVATION DATA", "M: Mixed"
            ),
            "RINEX VERSION / TYPE",
        );
        s += &h(
            &format!(
                "{:<20}{:<20}{:<20}",
                "essai", "RTK Community", "20261106 120000 UTC"
            ),
            "PGM / RUN BY / DATE",
        );
        s += &h("TEST00FRA", "MARKER NAME");
        s += &h("GEODETIC", "MARKER TYPE");
        s += &h(
            &format!("{:<20}{:<40}", "", "RTK Community"),
            "OBSERVER / AGENCY",
        );
        s += &h(
            &format!("{:<20}{:<20}{:<20}", "", "SEPT MOSAIC-X5", ""),
            "REC # / TYPE / VERS",
        );
        s += &h(
            &format!("{:<20}{:<20}", "", "TWIVSP6037L     NONE"),
            "ANT # / TYPE",
        );
        s += &h(
            &format!("{:14.4}{:14.4}{:14.4}", 4_201_000.0, 177_000.0, 4_779_000.0),
            "APPROX POSITION XYZ",
        );
        s += &h(
            &format!("{:14.4}{:14.4}{:14.4}", 0.0, 0.0, 0.0),
            "ANTENNA: DELTA H/E/N",
        );
        s += &h("G    3 C1C L1C S1C", "SYS / # / OBS TYPES");
        s += &h("E    2 C1C L1C", "SYS / # / OBS TYPES");
        s += &h("DBHZ", "SIGNAL STRENGTH UNIT");
        s += &h(&format!("{:10.3}", 1.0), "INTERVAL");
        s += &h(
            "  2026    11     6    12     0    0.0000000     GPS",
            "TIME OF FIRST OBS",
        );
        if with_shift {
            s += &h("G", "SYS / PHASE SHIFT");
            s += &h("E", "SYS / PHASE SHIFT");
        }
        s += &h(&format!("{:6}", 18), "LEAP SECONDS");
        s += &h("", "END OF HEADER");
        for k in [0, 1, 2, 5] {
            s += &format!("> 2026 11 06 12 00{:11.7}  0  2\n", k as f64);
            s += &format!(
                "G05{:14.3}  {:14.3}{}7{:14.3}  \n",
                2.1e7,
                1.1e8,
                if k == 2 { '1' } else { ' ' },
                45.0
            );
            s += &format!("E11{:14.3}  {:14.3}  \n", 2.4e7, 1.3e8);
        }
        s
    }

    #[test]
    fn fichier_3_05_conforme_et_rapport_par_satellite() {
        let r = check_obs(&sample("3.05", true));
        assert!(r.conform, "{:?}", r.findings);
        assert_eq!(r.epochs, 4);
        assert_eq!((r.gaps, r.missing_epochs), (1, 2));
        let g = r.sats.iter().find(|s| s.sat == "G05").unwrap();
        assert_eq!((g.epochs, g.slips, g.obs["S1C"]), (4, 1, 4));
        assert_eq!(r.systems, vec!["E", "G"]);
    }

    #[test]
    fn decalages_de_phase_obligatoires_en_3_mais_deprecies_en_4() {
        let r = check_obs(&sample("3.04", false));
        assert!(!r.conform);
        assert!(
            r.findings
                .iter()
                .any(|f| f.message.contains("SYS / PHASE SHIFT")),
            "{:?}",
            r.findings
        );
        let r = check_obs(&sample("4.02", false));
        assert!(r.conform, "{:?}", r.findings);
        let r = check_obs(&sample("4.02", true));
        assert!(
            r.conform
                && r.findings
                    .iter()
                    .any(|f| f.level == Level::Warning && f.message.contains("déprécié"))
        );
    }

    #[test]
    fn defauts_de_forme_reperes() {
        let s = sample("3.05", true)
            .replace("G    3 C1C L1C S1C", "G    4 C1C L1C S1C")
            .replace("E11", "E 1")
            .replace(
                "> 2026 11 06 12 00  5.0000000",
                "> 2026 11 06 12 00  1.0000000",
            );
        let r = check_obs(&s);
        assert!(!r.conform);
        let all = r
            .findings
            .iter()
            .map(|f| f.message.clone())
            .collect::<Vec<_>>()
            .join(" | ");
        assert!(all.contains("4 annoncés, 3 listés"), "{all}");
        assert!(all.contains("« E 1 »"), "{all}");
        assert!(all.contains("non postérieure"), "{all}");
    }
}

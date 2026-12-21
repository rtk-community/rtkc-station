//! Contrôle croisé des récepteurs branchés sur une même antenne (séparateur) : les chaînes qui
//! déclarent le même `antenna_group` sont comparées entre elles à chaque instantané de l'état.
//!
//! Trois constats, jamais une action :
//! - **même récepteur lu deux fois** : C/N0 identiques au dixième sur **tous** les signaux communs
//!   (trente au moins). Deux récepteurs distincts sur une même antenne diffèrent de quelques
//!   dixièmes en MSM7 ; en MSM4 (C/N0 au dB près), ils coïncident souvent sur 80 à 90 % des signaux,
//!   jamais sur tous : seule une vraie copie l'est (hub, `sky::looks_duplicated_strict`) ;
//! - **récepteur affaibli** : C/N0 médian d'une bande inférieur de `WEAK_DB` ou plus à celui des
//!   autres récepteurs du groupe (port du séparateur, jarretière, connecteur, préampli non
//!   alimenté…) ;
//! - **satellites manquants** : un récepteur suit nettement moins de satellites que les autres,
//!   dans les constellations qu'il suit.
//!
//! Les différences d'échelle de C/N0 entre marques restent de l'ordre de 1 à 2 dB : les seuils
//! sont choisis au-dessus.

use std::collections::{BTreeMap, BTreeSet};

use serde::Serialize;

use crate::sky::SatView;
use crate::state::PipelineStatus;

/// Signaux communs minimaux pour conclure à un même récepteur.
pub const SAME_MIN_COMMON: usize = 30;
/// Part de C/N0 égaux au dixième au-delà de laquelle deux chaînes lisent le même récepteur.
pub const SAME_MIN_EQUAL: f64 = 0.9;
/// Écart médian (dB) d'une bande au-delà duquel un récepteur est jugé affaibli.
pub const WEAK_DB: f64 = 5.0;
/// Signaux d'une bande nécessaires pour juger un écart.
pub const WEAK_MIN_SIGNALS: usize = 5;
/// Part des satellites des autres en dessous de laquelle un récepteur en manque.
pub const MISSING_RATIO: f64 = 0.75;
/// Élévation minimale (°) des satellites comptés (quand elle est connue).
pub const MIN_ELEVATION: f64 = 15.0;

/// Un constat du contrôle croisé.
#[derive(Debug, Clone, PartialEq, Serialize)]
pub struct Finding {
    /// `warn` (rien d'automatique : la station ne coupe ni ne bascule rien).
    pub level: &'static str,
    pub group: String,
    /// Chaîne concernée.
    pub pipeline: String,
    /// `same_receiver`, `weak_band` ou `missing_satellites`.
    pub kind: &'static str,
    pub message: String,
}

fn visible(s: &SatView) -> bool {
    s.el.is_none_or(|e| e >= MIN_ELEVATION)
}

/// Clé de bande : constellation et chiffre de bande (`G2`, `E5`…).
fn band_of(sat: &SatView, sig: &str) -> String {
    format!("{}{}", sat.sys, sig.chars().next().unwrap_or('?'))
}

fn median(v: &mut [f64]) -> Option<f64> {
    if v.is_empty() {
        return None;
    }
    v.sort_by(|a, b| a.total_cmp(b));
    let n = v.len();
    Some(if n % 2 == 1 {
        v[n / 2]
    } else {
        (v[n / 2 - 1] + v[n / 2]) / 2.0
    })
}

/// (signaux communs, signaux de C/N0 égal au dixième) entre deux vues du ciel.
pub fn overlap(a: &[SatView], b: &[SatView]) -> (usize, usize) {
    let idx: BTreeMap<&str, &SatView> = b.iter().map(|s| (s.sat.as_str(), s)).collect();
    let (mut common, mut equal) = (0, 0);
    for sa in a {
        let Some(sb) = idx.get(sa.sat.as_str()) else {
            continue;
        };
        for (sig, va) in &sa.cnr {
            if let Some(vb) = sb.cnr.get(sig) {
                common += 1;
                if (va * 10.0).round() == (vb * 10.0).round() {
                    equal += 1;
                }
            }
        }
    }
    (common, equal)
}

/// Compare les chaînes de chaque groupe d'antenne (au moins deux chaînes avec des données).
pub fn check(pipes: &[PipelineStatus]) -> Vec<Finding> {
    let mut groups: BTreeMap<&str, Vec<&PipelineStatus>> = BTreeMap::new();
    for p in pipes {
        if let Some(g) = p.antenna_group.as_deref() {
            if !p.sky.is_empty() {
                groups.entry(g).or_default().push(p);
            }
        }
    }
    let mut out = Vec::new();
    for (g, members) in groups {
        if members.len() < 2 {
            continue;
        }
        let finding = |p: &PipelineStatus, kind: &'static str, message: String| Finding {
            level: "warn",
            group: g.to_string(),
            pipeline: p.id.clone(),
            kind,
            message,
        };
        // 1. Même récepteur lu par deux chaînes.
        let mut same: BTreeSet<usize> = BTreeSet::new();
        for i in 0..members.len() {
            for j in i + 1..members.len() {
                let (c, e) = overlap(&members[i].sky, &members[j].sky);
                if c >= SAME_MIN_COMMON && e as f64 >= SAME_MIN_EQUAL * c as f64 && e == c {
                    same.insert(j);
                    out.push(finding(
                        members[j],
                        "same_receiver",
                        format!(
                            "{} et {} lisent sans doute le même récepteur ({e}/{c} C/N0 identiques) : vérifier le port série de chacune",
                            members[i].id, members[j].id
                        ),
                    ));
                }
            }
        }
        // 2. Bande affaiblie : écart médian au C/N0 médian des autres, signal par signal.
        for (k, p) in members.iter().enumerate() {
            if same.contains(&k) {
                continue;
            }
            let mut by_band: BTreeMap<String, Vec<f64>> = BTreeMap::new();
            for s in p.sky.iter().filter(|s| visible(s)) {
                for (sig, v) in &s.cnr {
                    let mut others: Vec<f64> = members
                        .iter()
                        .enumerate()
                        .filter(|(o, _)| *o != k && !same.contains(o))
                        .filter_map(|(_, q)| {
                            q.sky
                                .iter()
                                .find(|x| x.sat == s.sat)
                                .and_then(|x| x.cnr.get(sig))
                                .copied()
                        })
                        .collect();
                    if let Some(m) = median(&mut others) {
                        by_band.entry(band_of(s, sig)).or_default().push(v - m);
                    }
                }
            }
            for (band, mut d) in by_band {
                if d.len() < WEAK_MIN_SIGNALS {
                    continue;
                }
                if let Some(m) = median(&mut d) {
                    if m <= -WEAK_DB {
                        out.push(finding(
                            p,
                            "weak_band",
                            format!(
                                "{} : C/N0 inférieur de {:.1} dB sur {band} aux autres récepteurs de l'antenne « {g} » (port du séparateur, jarretière, connecteur ?)",
                                p.id, -m
                            ),
                        ));
                    }
                }
            }
        }
        // 3. Satellites manquants, dans les constellations que la chaîne suit.
        for (k, p) in members.iter().enumerate() {
            let systems: BTreeSet<&str> = p.sky.iter().map(|s| s.sys.as_str()).collect();
            let mine: BTreeSet<&str> = p
                .sky
                .iter()
                .filter(|s| visible(s))
                .map(|s| s.sat.as_str())
                .collect();
            let theirs: BTreeSet<&str> = members
                .iter()
                .enumerate()
                .filter(|(o, _)| *o != k)
                .flat_map(|(_, q)| q.sky.iter())
                .filter(|s| visible(s) && systems.contains(s.sys.as_str()))
                .map(|s| s.sat.as_str())
                .collect();
            let seen = theirs.iter().filter(|s| mine.contains(*s)).count();
            if theirs.len() >= 8 && (seen as f64) < MISSING_RATIO * theirs.len() as f64 {
                out.push(finding(
                    p,
                    "missing_satellites",
                    format!(
                        "{} ne suit que {seen} des {} satellites vus par les autres récepteurs de l'antenne « {g} »",
                        p.id,
                        theirs.len()
                    ),
                ));
            }
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pipe(id: &str, group: Option<&str>, sky: Vec<SatView>) -> PipelineStatus {
        PipelineStatus {
            id: id.into(),
            position_declared: false,
            active_input: Some(0),
            inputs: vec![],
            outputs: vec![],
            frames_out: 0,
            filtered: 0,
            rewritten: 0,
            injected: 0,
            standby_frames: 0,
            switches: 0,
            switch_times_ms: Vec::new(),
            types: Default::default(),
            obs: Default::default(),
            sky,
            sky_position: None,
            autonomous_position: None,
            antenna_group: group.map(String::from),
            complete: None,
        }
    }

    /// Douze satellites GPS et Galileo, trois signaux chacun ; `d(i, k)` décale chaque C/N0.
    fn ciel(d: impl Fn(usize, usize) -> f64, sats: usize) -> Vec<SatView> {
        (0..sats)
            .map(|i| {
                let (sys, sigs) = if i.is_multiple_of(2) {
                    ("G", ["1C", "2W", "5Q"])
                } else {
                    ("E", ["1C", "5Q", "7Q"])
                };
                let base = 40.0 + (i % 7) as f64;
                SatView {
                    sat: format!("{sys}{:02}", i + 1),
                    sys: sys.into(),
                    az: Some(30.0 * i as f64),
                    el: Some(20.0 + 3.0 * i as f64),
                    cnr: sigs
                        .iter()
                        .enumerate()
                        .map(|(k, s)| (s.to_string(), base + k as f64 + d(i, k)))
                        .collect(),
                }
            })
            .collect()
    }

    /// Deux récepteurs distincts sur la même antenne : quelques dixièmes d'écart, en alternance.
    fn bruit(i: usize, k: usize) -> f64 {
        if (i + k).is_multiple_of(2) {
            0.3
        } else {
            -0.4
        }
    }

    #[test]
    fn recepteurs_sains_aucun_constat() {
        let p = vec![
            pipe("a", Some("toit"), ciel(|_, _| 0.0, 12)),
            pipe("b", Some("toit"), ciel(bruit, 12)),
            pipe("c", Some("toit"), ciel(|i, k| -bruit(i, k), 12)),
        ];
        assert!(check(&p).is_empty(), "{:?}", check(&p));
    }

    #[test]
    fn recepteurs_msm4_sur_un_separateur_restent_distincts() {
        // C/N0 au dB près : 46 signaux sur 48 égaux entre deux récepteurs distincts.
        let p = vec![
            pipe("a", Some("toit"), ciel(|_, _| 0.0, 12)),
            pipe(
                "b",
                Some("toit"),
                ciel(|i, k| if i == 0 && k < 2 { 1.0 } else { 0.0 }, 12),
            ),
        ];
        assert!(
            check(&p).iter().all(|f| f.kind != "same_receiver"),
            "{:?}",
            check(&p)
        );
    }

    #[test]
    fn meme_recepteur_lu_deux_fois() {
        let p = vec![
            pipe("exa2", Some("toit"), ciel(|_, _| 0.0, 12)),
            pipe("exa3", Some("toit"), ciel(|_, _| 0.0, 12)),
        ];
        let f = check(&p);
        assert_eq!(f.len(), 1, "{f:?}");
        assert_eq!(f[0].kind, "same_receiver");
        assert_eq!(f[0].pipeline, "exa3");
        assert!(f[0].message.contains("exa2 et exa3"), "{}", f[0].message);
    }

    #[test]
    fn bande_affaiblie_et_satellites_manquants() {
        // b : L2 de 7 dB plus bas (port du séparateur) ; c : la moitié des satellites seulement.
        let p = vec![
            pipe("a", Some("toit"), ciel(|_, _| 0.0, 12)),
            pipe(
                "b",
                Some("toit"),
                ciel(
                    |i, k| {
                        if i % 2 == 0 && k == 1 {
                            -7.0
                        } else {
                            bruit(i, k)
                        }
                    },
                    12,
                ),
            ),
            pipe("c", Some("toit"), ciel(|i, k| -bruit(i, k), 6)),
        ];
        let f = check(&p);
        let weak: Vec<_> = f.iter().filter(|x| x.kind == "weak_band").collect();
        assert_eq!(weak.len(), 1, "{f:?}");
        assert_eq!(weak[0].pipeline, "b");
        assert!(weak[0].message.contains("G2"), "{}", weak[0].message);
        let miss: Vec<_> = f
            .iter()
            .filter(|x| x.kind == "missing_satellites")
            .collect();
        assert_eq!(miss.len(), 1, "{f:?}");
        assert_eq!(miss[0].pipeline, "c");
        assert!(miss[0].message.contains("6 des 12"), "{}", miss[0].message);
    }

    #[test]
    fn sans_groupe_ou_seul_dans_son_groupe() {
        let p = vec![
            pipe("a", None, ciel(|_, _| 0.0, 12)),
            pipe("b", None, ciel(|_, _| 0.0, 12)),
            pipe("c", Some("mat"), ciel(|_, _| 0.0, 12)),
        ];
        assert!(check(&p).is_empty());
    }
}

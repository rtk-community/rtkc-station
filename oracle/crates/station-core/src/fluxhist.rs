//! Historique des flux RTCM, chaîne par chaîne (6/11 ; le propriétaire : « on n'a pas de skyplot,
//! de graphiques des flux RTCM, SNR… au niveau de Spider et Pivot c'est la base »).
//!
//! Toutes les 10 s, pour chaque chaîne : messages par seconde de chaque type RTCM, satellites par
//! constellation, C/N0 moyen par bande (satellites au-dessus de 15°), latence, débit reçu. 24 h en
//! mémoire. `GET /api/flux/history?minutes=60&points=360` rend des colonnes réduites (moyenne par
//! paquet) pour l'onglet Flux de la page.

use crate::sync::Recover;
use std::collections::{BTreeMap, VecDeque};
use std::sync::{Arc, LazyLock, Mutex};
use std::time::Duration;

use serde_json::{json, Value};

use crate::state::{now_ms, Shared};

pub const STEP_S: u64 = 10;
const KEEP: usize = 8640;

#[derive(Debug, Clone, Default)]
pub struct Point {
    pub t: i64,
    pub in_bps: f32,
    pub latency_ms: Option<f32>,
    /// Messages par seconde, par type.
    pub types: Vec<(u16, f32)>,
    /// Satellites par constellation (`G`, `R`, `E`, `C`, `J`, `S`, `I`).
    pub sats: Vec<(char, u16)>,
    /// C/N0 moyen par bande (`1`, `2`, `5`, `6`, `7`).
    pub cn0: Vec<(char, f32)>,
}

#[derive(Default)]
struct Chain {
    id: String,
    points: VecDeque<Point>,
    prev_types: BTreeMap<u16, u64>,
    prev_bytes: u64,
    prev_t: i64,
}

static HIST: LazyLock<Mutex<Vec<Chain>>> = LazyLock::new(|| Mutex::new(Vec::new()));

/// Un relevé (pur pour les essais : état d'une chaîne → point, à partir des cumuls précédents).
fn sample(c: &mut Chain, p: &crate::state::PipelineStatus, t: i64) -> Option<Point> {
    let bytes: u64 = p.inputs.iter().map(|i| i.bytes).sum();
    let dt = (t - c.prev_t) as f32 / 1000.0;
    let first = c.prev_t == 0;
    let mut types = Vec::new();
    for (ty, st) in &p.types {
        let prev = c.prev_types.get(ty).copied().unwrap_or(st.count);
        if !first && dt > 0.0 {
            let r = st.count.saturating_sub(prev) as f32 / dt;
            types.push((*ty, (r * 100.0).round() / 100.0));
        }
        c.prev_types.insert(*ty, st.count);
    }
    let in_bps = if first || dt <= 0.0 {
        0.0
    } else {
        bytes.saturating_sub(c.prev_bytes) as f32 / dt
    };
    c.prev_bytes = bytes;
    c.prev_t = t;
    if first {
        return None;
    }
    let sats = p
        .obs
        .satellites
        .iter()
        .filter_map(|(k, v)| {
            k.chars()
                .next()
                .map(|ch| (ch, (*v).min(u16::MAX as usize) as u16))
        })
        .collect();
    let cn0 = crate::agents::cn0_by_band(&p.sky)
        .into_iter()
        .filter_map(|(b, v)| b.chars().next().map(|ch| (ch, v as f32)))
        .collect();
    Some(Point {
        t,
        in_bps: (in_bps * 10.0).round() / 10.0,
        latency_ms: p.obs.latency_ms.map(|l| l as f32),
        types,
        sats,
        cn0,
    })
}

pub async fn run(shared: Arc<Shared>) {
    let mut iv = tokio::time::interval(Duration::from_secs(STEP_S));
    iv.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
    loop {
        iv.tick().await;
        let t = now_ms();
        let snaps: Vec<crate::state::PipelineStatus> = shared
            .pipelines
            .iter()
            .map(|p| p.recover().clone())
            .collect();
        let mut h = HIST.recover();
        for p in &snaps {
            let i = match h.iter().position(|c| c.id == p.id) {
                Some(i) => i,
                None => {
                    h.push(Chain {
                        id: p.id.clone(),
                        ..Default::default()
                    });
                    h.len() - 1
                }
            };
            let c = &mut h[i];
            if let Some(pt) = sample(c, p, t) {
                if c.points.len() >= KEEP {
                    c.points.pop_front();
                }
                c.points.push_back(pt);
            }
        }
    }
}

/// Colonnes réduites à `max_points` (moyenne par paquet ; une série absente d'un paquet vaut
/// `null`).
pub fn columns(points: &[&Point], max_points: usize) -> Value {
    let max_points = max_points.max(10);
    let chunk = points.len().div_ceil(max_points).max(1);
    let mut t = Vec::new();
    let mut in_bps = Vec::new();
    let mut lat = Vec::new();
    let mut types: BTreeMap<u16, Vec<Option<f64>>> = BTreeMap::new();
    let mut sats: BTreeMap<char, Vec<Option<f64>>> = BTreeMap::new();
    let mut cn0: BTreeMap<char, Vec<Option<f64>>> = BTreeMap::new();
    for p in points {
        for (k, _) in &p.types {
            types.entry(*k).or_default();
        }
        for (k, _) in &p.sats {
            sats.entry(*k).or_default();
        }
        for (k, _) in &p.cn0 {
            cn0.entry(*k).or_default();
        }
    }
    // Arrondi en f64 : un f32 arrondi puis converti s'affichait 9.300000190734863.
    let avg = |v: Vec<f32>, d: f64| -> Option<f64> {
        (!v.is_empty()).then(|| (f64::from(v.iter().sum::<f32>()) / v.len() as f64 * d).round() / d)
    };
    for c in points.chunks(chunk) {
        t.push(c[c.len() / 2].t);
        in_bps.push(avg(c.iter().map(|p| p.in_bps).collect(), 1.0));
        lat.push(avg(c.iter().filter_map(|p| p.latency_ms).collect(), 1.0));
        for (k, col) in types.iter_mut() {
            col.push(avg(
                c.iter()
                    .filter_map(|p| p.types.iter().find(|x| x.0 == *k).map(|x| x.1))
                    .collect(),
                100.0,
            ));
        }
        for (k, col) in sats.iter_mut() {
            col.push(avg(
                c.iter()
                    .filter_map(|p| p.sats.iter().find(|x| x.0 == *k).map(|x| x.1 as f32))
                    .collect(),
                10.0,
            ));
        }
        for (k, col) in cn0.iter_mut() {
            col.push(avg(
                c.iter()
                    .filter_map(|p| p.cn0.iter().find(|x| x.0 == *k).map(|x| x.1))
                    .collect(),
                10.0,
            ));
        }
    }
    json!({
        "t": t, "in_bps": in_bps, "latency_ms": lat,
        "types": types.into_iter().map(|(k, v)| (k.to_string(), json!(v))).collect::<serde_json::Map<_, _>>(),
        "sats": sats.into_iter().map(|(k, v)| (k.to_string(), json!(v))).collect::<serde_json::Map<_, _>>(),
        "cn0": cn0.into_iter().map(|(k, v)| (k.to_string(), json!(v))).collect::<serde_json::Map<_, _>>(),
    })
}

/// `GET /api/flux/history`.
pub fn history(minutes: u64, max_points: usize) -> Value {
    let since = now_ms() - (minutes.clamp(1, 1440) as i64) * 60_000;
    let h = HIST.recover();
    json!({
        "step_s": STEP_S,
        "chains": h.iter().map(|c| {
            let pts: Vec<&Point> = c.points.iter().filter(|p| p.t >= since).collect();
            let mut v = columns(&pts, max_points);
            v["id"] = json!(c.id);
            v
        }).collect::<Vec<_>>(),
    })
}

/// Rapport de qualité d'une chaîne sur une période (comme le contrôle qualité de Spider ou de
/// Pivot, sur ce que la station voit) : disponibilité, coupures de plus de 30 s, latence (médiane,
/// 95 %), satellites et C/N0 moyens, débit moyen de chaque type de message.
pub fn report_of(points: &[&Point], from: i64, to: i64) -> Value {
    let step = STEP_S as i64 * 1000;
    let expected = ((to - from) / step).max(1);
    let alive: Vec<&&Point> = points.iter().filter(|p| p.in_bps > 0.0).collect();
    // Coupures : relevés sans octets reçus, ou absents, de plus de 30 s d'affilée.
    let mut gaps: Vec<(i64, i64)> = Vec::new();
    let mut last_ok = from;
    for p in points {
        if p.in_bps > 0.0 {
            if p.t - last_ok > 30_000 + step {
                gaps.push((last_ok, p.t));
            }
            last_ok = p.t;
        }
    }
    if to - last_ok > 30_000 + step {
        gaps.push((last_ok, to));
    }
    let mut lat: Vec<f32> = points
        .iter()
        .filter_map(|p| p.latency_ms)
        .filter(|l| l.is_finite() && *l >= 0.0)
        .collect();
    lat.sort_by(f32::total_cmp);
    let pct = |q: f32| -> Option<f32> {
        (!lat.is_empty()).then(|| lat[((lat.len() - 1) as f32 * q).round() as usize])
    };
    let mean_by = |f: &dyn Fn(&Point) -> Vec<(String, f32)>| -> BTreeMap<String, f64> {
        let mut acc: BTreeMap<String, (f32, u32)> = BTreeMap::new();
        for p in &alive {
            for (k, v) in f(p) {
                let e = acc.entry(k).or_default();
                e.0 += v;
                e.1 += 1;
            }
        }
        acc.into_iter()
            .map(|(k, (s, n))| (k, (f64::from(s) / n.max(1) as f64 * 10.0).round() / 10.0))
            .collect()
    };
    let sats = mean_by(&|p| {
        p.sats
            .iter()
            .map(|(c, n)| (c.to_string(), *n as f32))
            .collect()
    });
    let cn0 = mean_by(&|p| p.cn0.iter().map(|(b, v)| (b.to_string(), *v)).collect());
    let types = mean_by(&|p| p.types.iter().map(|(t, r)| (t.to_string(), *r)).collect());
    let down_s: i64 = gaps.iter().map(|(a, b)| (b - a) / 1000).sum();
    json!({
        "from_ms": from, "to_ms": to,
        "availability_pct": ((alive.len() as f64 / expected as f64 * 1000.0).round() / 10.0).min(100.0),
        "gaps": gaps.iter().map(|(a, b)| json!({ "from_ms": a, "to_ms": b, "s": (b - a) / 1000 })).collect::<Vec<_>>(),
        "down_s": down_s,
        "latency_ms": { "p50": pct(0.5), "p95": pct(0.95), "max": lat.last() },
        "sats": sats, "cn0": cn0, "types": types,
        "in_bps": if alive.is_empty() { 0.0 } else { (alive.iter().map(|p| p.in_bps).sum::<f32>() / alive.len() as f32).round() },
    })
}

/// `GET /api/flux/report?hours=24` : rapport de qualité de chaque chaîne.
pub fn report(hours: u64) -> Value {
    let to = now_ms();
    let h = HIST.recover();
    json!({
        "hours": hours.clamp(1, 24),
        "chains": h.iter().map(|c| {
            // Depuis le premier relevé de la chaîne si la station tourne depuis moins longtemps.
            let since = to - hours.clamp(1, 24) as i64 * 3_600_000;
            let first = c.points.front().map(|p| p.t).unwrap_or(to);
            let from = since.max(first - STEP_S as i64 * 1000);
            let pts: Vec<&Point> = c.points.iter().filter(|p| p.t >= from).collect();
            let mut v = report_of(&pts, from, to);
            v["id"] = json!(c.id);
            v["signal"] = crate::sigqual::of(&c.id, from);
            v
        }).collect::<Vec<_>>(),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rapport_de_qualite() {
        // 10 min de relevés, coupure de 2 min au milieu.
        let pts: Vec<Point> = (1..=60)
            .map(|k| Point {
                t: k * 10_000,
                in_bps: if (25..37).contains(&k) { 0.0 } else { 800.0 },
                latency_ms: Some(100.0 + k as f32),
                types: vec![(1077, 1.0)],
                sats: vec![('G', 9)],
                cn0: vec![('1', 44.0)],
            })
            .collect();
        let refs: Vec<&Point> = pts.iter().collect();
        let r = report_of(&refs, 0, 600_000);
        assert_eq!(r["gaps"].as_array().unwrap().len(), 1, "{r}");
        assert_eq!(r["gaps"][0]["s"], 130);
        assert!(
            (r["availability_pct"].as_f64().unwrap() - 80.0).abs() < 0.1,
            "{r}"
        );
        assert_eq!(r["sats"]["G"], 9.0);
        assert_eq!(r["cn0"]["1"], 44.0);
        assert_eq!(r["latency_ms"]["p50"], 131.0);
    }

    #[test]
    fn moyennes_arrondies_sans_flottant_brut() {
        // Moyenne de 9 et 10 sur trois relevés, C/N0 décimal : affiché 9.3, 45.2, jamais
        // 9.300000190734863 (f32 arrondi puis converti).
        let pts: Vec<Point> = (1..=3)
            .map(|k| Point {
                t: k * 10_000,
                in_bps: 800.0,
                latency_ms: Some(100.0),
                types: vec![(1077, 1.0)],
                sats: vec![('C', if k == 1 { 10 } else { 9 })],
                cn0: vec![('1', 45.2)],
            })
            .collect();
        let refs: Vec<&Point> = pts.iter().collect();
        let r = report_of(&refs, 0, 30_000).to_string();
        assert!(r.contains(r#""C":9.3"#) && r.contains(r#""1":45.2"#), "{r}");
        let c = columns(&refs, 1).to_string();
        assert!(c.contains("45.2") && !c.contains("45.20000"), "{c}");
    }

    #[test]
    fn debits_par_type_et_colonnes() {
        let mut c = Chain {
            id: "base".into(),
            ..Default::default()
        };
        let mut p = crate::state::PipelineStatus::for_tests("base");
        p.types.entry(1077).or_default().count = 100;
        p.types.entry(1005).or_default().count = 10;
        p.obs.satellites.insert("G".into(), 9);
        assert!(
            sample(&mut c, &p, 10_000).is_none(),
            "premier relevé : cumuls seulement"
        );
        p.types.get_mut(&1077).unwrap().count = 200;
        p.types.get_mut(&1005).unwrap().count = 11;
        let pt = sample(&mut c, &p, 20_000).unwrap();
        assert_eq!(pt.types.iter().find(|x| x.0 == 1077).unwrap().1, 10.0);
        assert_eq!(pt.types.iter().find(|x| x.0 == 1005).unwrap().1, 0.1);
        assert_eq!(pt.sats, vec![('G', 9)]);
        let pts = [&pt, &pt, &pt];
        let v = columns(&pts, 10);
        assert_eq!(v["types"]["1077"][0], 10.0);
        assert_eq!(v["sats"]["G"].as_array().unwrap().len(), 3);
    }
}

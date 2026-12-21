//! fluxhist.rs (relevés, colonnes, rapport de qualité) et agents::cn0_by_band.
//! `Chain` et `sample` sont privés : recopiés à l'identique ci-dessous.

use crate::tok::{Corpus, Rng, W};
use std::collections::BTreeMap;
use std::io::Write;

use station_core::fluxhist::{columns, report_of, Point};
use station_core::sky::SatView;
use station_core::state::{InputStatus, PipelineStatus, TypeStat};

/// Copie à l'identique de `fluxhist::Chain` (privée), sans le champ `points`.
#[derive(Default)]
struct Chain {
    prev_types: BTreeMap<u16, u64>,
    prev_bytes: u64,
    prev_t: i64,
}

/// Copie à l'identique de `fluxhist::sample` (privée).
fn sample(c: &mut Chain, p: &PipelineStatus, t: i64) -> Option<Point> {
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
    let in_bps = if first || dt <= 0.0 { 0.0 } else { bytes.saturating_sub(c.prev_bytes) as f32 / dt };
    c.prev_bytes = bytes;
    c.prev_t = t;
    if first {
        return None;
    }
    let sats = p.obs.satellites.iter().filter_map(|(k, v)| k.chars().next().map(|ch| (ch, (*v).min(u16::MAX as usize) as u16))).collect();
    let cn0 = station_core::agents::cn0_by_band(&p.sky).into_iter().filter_map(|(b, v)| b.chars().next().map(|ch| (ch, v as f32))).collect();
    Some(Point { t, in_bps: (in_bps * 10.0).round() / 10.0, latency_ms: p.obs.latency_ms.map(|l| l as f32), types, sats, cn0 })
}

fn ciel(g: &mut Rng) -> Vec<SatView> {
    (0..g.below(12))
        .map(|_| {
            let mut cnr = BTreeMap::new();
            for _ in 0..g.below(4) {
                cnr.insert((*g.pick(&["1C", "2W", "5Q", "1X", "7Q", "", "é1"])).to_string(), g.range_i(-10, 520) as f64 / 10.0);
            }
            SatView {
                sat: format!("G{:02}", g.range_i(1, 32)),
                sys: "G".into(),
                az: None,
                el: if g.chance(1, 4) { None } else { Some(g.range_i(0, 900) as f64 / 10.0) },
                cnr,
            }
        })
        .collect()
}

fn pipe(g: &mut Rng) -> PipelineStatus {
    let mut p = base();
    p.inputs = (0..g.below(3)).map(|_| InputStatus::new("i".into())).collect();
    p
}

fn base() -> PipelineStatus {
    PipelineStatus {
        id: "base".into(),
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
        sky: vec![],
        sky_position: None,
        autonomous_position: None,
        antenna_group: None,
        complete: None,
    }
}

pub fn flux<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xF10C);
    for _ in 0..1500 {
        let mut ch = Chain::default();
        let mut p = pipe(&mut g);
        let n = g.range_i(1, 120);
        let mut t: i64 = *g.pick(&[0, 10_000, 1_700_000_000_000]);
        let mut i = W::new();
        let mut o = W::new();
        let mut pts: Vec<Point> = Vec::new();
        i.t(n);
        for _ in 0..n {
            t += *g.pick(&[10_000, 10_000, 10_000, 9_999, 0, -10_000, 40_000, 70_000, 1]);
            for inp in p.inputs.iter_mut() {
                inp.bytes = match g.below(6) {
                    0 => inp.bytes,
                    1 => inp.bytes / 2,
                    _ => inp.bytes + g.below(20000),
                };
            }
            for _ in 0..g.below(3) {
                let ty = *g.pick(&[1005u16, 1077, 1087, 1230, 4094]);
                let e = p.types.entry(ty).or_insert(TypeStat::default());
                e.count = if g.chance(1, 10) { e.count / 2 } else { e.count + g.below(200) };
            }
            p.obs.satellites.clear();
            for _ in 0..g.below(4) {
                let k = (*g.pick(&["G", "R", "E", "Gx", "", "é", "C"])).to_string();
                let v = g.below(40) as usize;
                let v = *g.pick(&[v, v, 70000, 65535]);
                p.obs.satellites.insert(k, v);
            }
            p.obs.latency_ms = match g.below(4) {
                0 => None,
                1 => Some(g.range_i(-500, 50000)),
                _ => Some(g.range_i(0, 3000)),
            };
            p.sky = ciel(&mut g);
            i.x(serde_json::to_string(&p).unwrap().as_bytes()).t(t);
            match sample(&mut ch, &p, t) {
                Some(pt) => {
                    o.t(1);
                    pts.push(pt);
                }
                None => {
                    o.t(0);
                }
            }
        }
        let refs: Vec<&Point> = pts.iter().collect();
        let mp = *g.pick(&[0usize, 1, 10, 11, 360, 3]);
        let from = t - g.range_i(0, 1_500_000);
        let to = t + g.range_i(-20_000, 100_000);
        i.t(mp).t(from).t(to);
        o.x(serde_json::to_string(&columns(&refs, mp)).unwrap().as_bytes());
        o.x(serde_json::to_string(&report_of(&refs, from, to)).unwrap().as_bytes());
        c.case("st_fluxhist", &i, &o);
    }
    // Essais du crate (rapport_de_qualite, moyennes_arrondies_sans_flottant_brut) par points donnés.
    for k in 0..2 {
        let pts: Vec<Point> = if k == 0 {
            (1..=60)
                .map(|k| Point {
                    t: k * 10_000,
                    in_bps: if (25..37).contains(&k) { 0.0 } else { 800.0 },
                    latency_ms: Some(100.0 + k as f32),
                    types: vec![(1077, 1.0)],
                    sats: vec![('G', 9)],
                    cn0: vec![('1', 44.0)],
                })
                .collect()
        } else {
            (1..=3)
                .map(|k| Point { t: k * 10_000, in_bps: 800.0, latency_ms: Some(100.0), types: vec![(1077, 1.0)], sats: vec![('C', if k == 1 { 10 } else { 9 })], cn0: vec![('1', 45.2)] })
                .collect()
        };
        let refs: Vec<&Point> = pts.iter().collect();
        let (from, to) = if k == 0 { (0, 600_000) } else { (0, 30_000) };
        let mut i = W::new();
        i.t(pts.len());
        for p in &pts {
            i.t(p.t).f(p.in_bps as f64).f(p.latency_ms.unwrap() as f64);
            i.t(p.types.len());
            for (a, b) in &p.types {
                i.t(*a).f(*b as f64);
            }
            i.t(p.sats.len());
            for (a, b) in &p.sats {
                i.t(*a as u32).t(*b);
            }
            i.t(p.cn0.len());
            for (a, b) in &p.cn0 {
                i.t(*a as u32).f(*b as f64);
            }
        }
        i.t(from).t(to);
        let mut o = W::new();
        o.x(serde_json::to_string(&columns(&refs, 1)).unwrap().as_bytes());
        o.x(serde_json::to_string(&report_of(&refs, from, to)).unwrap().as_bytes());
        c.case("st_fluxhist_points", &i, &o);
    }
}

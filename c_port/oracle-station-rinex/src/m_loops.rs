//! Boucles de fond : `sigqual::run` (vraie tâche tokio, plusieurs chaînes à la fois, fenêtre de
//! 10 s par STATION_SIGQC_WINDOW_S ; fenêtres closes lues par `sigqual::of`, instant de clôture
//! masqué), `fluxhist::run` + `history` + `report` et `etats::run` (corps des boucles recopiés
//! à l'identique ci-dessous, instant injecté : `HIST` est privé et `now_ms` lit l'horloge).

use crate::m_run::flux;
use crate::tok::{Corpus, Rng, W};
use std::collections::{BTreeMap, VecDeque};
use std::io::Write;

use gnss_engine::time::Epoch;
use serde_json::{json, Value};
use station_core::fluxhist::{columns, report_of, Point, STEP_S};
use station_core::sky::SatView;
use station_core::state::{InputStatus, PipelineStatus, TypeStat};

// ---- fluxhist (copie de `Chain`, `sample`, du corps de `run`, de `history` et `report`) -------
const KEEP: usize = 8640;

#[derive(Default)]
struct Chain {
    id: String,
    points: VecDeque<Point>,
    prev_types: BTreeMap<u16, u64>,
    prev_bytes: u64,
    prev_t: i64,
}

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

/// Corps de `fluxhist::run` à l'instant `t`.
fn tick(h: &mut Vec<Chain>, snaps: &[PipelineStatus], t: i64) {
    for p in snaps {
        let i = match h.iter().position(|c| c.id == p.id) {
            Some(i) => i,
            None => {
                h.push(Chain { id: p.id.clone(), ..Default::default() });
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

fn history(h: &[Chain], now: i64, minutes: u64, max_points: usize) -> Value {
    let since = now - (minutes.clamp(1, 1440) as i64) * 60_000;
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

fn report(h: &[Chain], now: i64, hours: u64) -> Value {
    let to = now;
    json!({
        "hours": hours.clamp(1, 24),
        "chains": h.iter().map(|c| {
            let since = to - hours.clamp(1, 24) as i64 * 3_600_000;
            let first = c.points.front().map(|p| p.t).unwrap_or(to);
            let from = since.max(first - STEP_S as i64 * 1000);
            let pts: Vec<&Point> = c.points.iter().filter(|p| p.t >= from).collect();
            let mut v = report_of(&pts, from, to);
            v["id"] = json!(c.id);
            v["signal"] = station_core::sigqual::of(&c.id, from);
            v
        }).collect::<Vec<_>>(),
    })
}

fn base(id: &str) -> PipelineStatus {
    let mut p = crate::m_run::pipeline();
    p.id = id.into();
    p.outputs.clear();
    p.active_input = Some(0);
    p
}

fn ciel(g: &mut Rng) -> Vec<SatView> {
    (0..g.below(6))
        .map(|_| {
            let mut cnr = BTreeMap::new();
            for _ in 0..g.below(3) {
                cnr.insert((*g.pick(&["1C", "2W", "5Q", "7Q"])).to_string(), g.range_i(100, 520) as f64 / 10.0);
            }
            SatView { sat: format!("G{:02}", g.range_i(1, 32)), sys: "G".into(), az: None, el: Some(g.range_i(0, 900) as f64 / 10.0), cnr }
        })
        .collect()
}

fn evolue(g: &mut Rng, p: &mut PipelineStatus) {
    for inp in p.inputs.iter_mut() {
        inp.bytes = if g.chance(1, 8) { inp.bytes / 2 } else { inp.bytes + g.below(20000) };
    }
    for _ in 0..g.below(3) {
        let ty = *g.pick(&[1005u16, 1077, 1087, 1230]);
        let e = p.types.entry(ty).or_insert(TypeStat::default());
        e.count += g.below(200);
    }
    p.obs.satellites.clear();
    for _ in 0..g.below(3) {
        p.obs.satellites.insert((*g.pick(&["G", "R", "E", "C"])).to_string(), g.below(40) as usize);
    }
    p.obs.latency_ms = if g.chance(1, 3) { None } else { Some(g.range_i(0, 3000)) };
    p.sky = ciel(g);
}

pub fn fluxhist<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xF1A5_0002);
    for k in 0..150 {
        let mut h: Vec<Chain> = Vec::new();
        let nc = 1 + g.below(3) as usize;
        let mut pipes: Vec<PipelineStatus> = (0..nc)
            .map(|q| {
                let mut p = base(&format!("fh{k}-{q}"));
                p.inputs = (0..1 + g.below(2)).map(|_| InputStatus::new("i".into())).collect();
                p
            })
            .collect();
        let long = k == 0;
        let n = if long { KEEP + 40 } else { g.range_i(1, 80) as usize };
        let mut t: i64 = 1_795_200_000_000 + g.range_i(0, 1000);
        let mut i = W::new();
        let mut o = W::new();
        i.t(n);
        for s in 0..n {
            t += if long { 10_000 } else { *g.pick(&[10_000i64, 10_000, 10_000, 10_001, 9_999, 0, 40_000]) };
            // Chaînes présentes à ce tic (une chaîne peut disparaître puis revenir).
            let mut snaps = Vec::new();
            for (q, p) in pipes.iter_mut().enumerate() {
                if !long {
                    evolue(&mut g, p);
                }
                if long || q == 0 || !g.chance(1, 6) {
                    snaps.push(p.clone());
                }
            }
            if long && s % 500 != 0 {
                // Relevés identiques : l'entrée du cas reste courte (marqueur de répétition).
                i.t("=").t(t);
            } else {
                i.t(snaps.len());
                for p in &snaps {
                    i.x(serde_json::to_string(p).unwrap().as_bytes());
                }
                i.t(t);
            }
            tick(&mut h, &snaps, t);
        }
        let now = t + g.range_i(-20_000, 600_000);
        let minutes = *g.pick(&[0u64, 1, 5, 60, 1440, 5000]);
        let mp = *g.pick(&[0usize, 10, 360, 3]);
        let hours = *g.pick(&[0u64, 1, 24, 30]);
        i.t(now).t(minutes).t(mp).t(hours);
        o.x(serde_json::to_string(&history(&h, now, minutes, mp)).unwrap().as_bytes());
        o.x(serde_json::to_string(&report(&h, now, hours)).unwrap().as_bytes());
        c.case("srx_fluxhist", &i, &o);
    }
}

// ---- etats (`etats::tick`, le corps de `etats::run`) ---------------------------------------------
/// `journal-etats.jsonl` : identifiant et horodatage masqués (horloge du système).
pub fn masque_etats(t: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    for l in String::from_utf8_lossy(t).lines() {
        match serde_json::from_str::<Value>(l) {
            Ok(mut v) => {
                if v.get("id").is_some() {
                    v["id"] = json!("#");
                }
                if v.get("at_utc").is_some() {
                    v["at_utc"] = json!("#");
                }
                out.extend_from_slice(v.to_string().as_bytes());
            }
            Err(_) => out.extend_from_slice(l.as_bytes()),
        }
        out.push(b'\n');
    }
    out
}

pub fn etats<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xE7A7_0003);
    let dir = std::path::PathBuf::from(format!("/tmp/essai-0/srx-oracle-etats-{}", std::process::id()));
    for _ in 0..600 {
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let n = 1 + g.below(40);
        let mut i = W::new();
        let mut o = W::new();
        i.t(n);
        let mut mem = station_core::etats::Memory::default();
        let mut now: i64 = 1_796_175_102_000 + g.range_i(0, 999);
        // Une fois sur cinq, la liaison démarre encore aux premiers passages (`starting`, état
        // initial) : ce n'est pas une coupure (relecture de la PR #73).
        let boot = if g.below(5) == 0 { 1 + g.below(5) } else { 0 };
        for j in 0..n {
            let snap = match if j < boot { 99 } else { g.below(10) } {
                99 => {
                    let st = if g.below(4) == 0 { json!([{"state": "starting"}, {"state": "disabled"}]) } else { json!([{"state": "starting", "last_error": null}]) };
                    json!({ "hubs": st, "pipelines": [{ "id": "A", "outputs": [{ "kind": "ntrip", "state": *g.pick(&["connected", "retry"]) }] }] })
                }
                0 => json!({}),
                1 => json!({"hubs": {"state": "ok"}}),
                2 => json!({"hubs": []}),
                _ => {
                    let nh = g.below(4);
                    let hubs: Vec<Value> = (0..nh)
                        .map(|_| {
                            let mut h = serde_json::Map::new();
                            match g.below(8) {
                                0 => {}
                                1 => {
                                    h.insert("state".into(), json!(3));
                                }
                                _ => {
                                    h.insert("state".into(), json!(*g.pick(&["ok", "ok", "ok", "ok", "retry", "retry", "retry", "refused", "error", "disabled", "connecting", "starting", "starting", "startin"])));
                                }
                            }
                            match g.below(6) {
                                0 | 1 => {}
                                2 => {
                                    h.insert("last_error".into(), Value::Null);
                                }
                                _ => {
                                    h.insert(
                                        "last_error".into(),
                                        json!(*g.pick(&[
                                            "hub injoignable : connexion refusée",
                                            "network : error sending request",
                                            "503 unavailable : service momentanément indisponible",
                                            "certificat refusé",
                                            "timed out",
                                            "Réseau coupé",
                                            "erreur 500",
                                            "",
                                            "ÉTRANGE 💥 réponse",
                                        ])),
                                    );
                                }
                            }
                            Value::Object(h)
                        })
                        .collect();
                    // Sorties de la station : indice de l'état de son réseau (`network_evidence`).
                    let pipelines: Value = match g.below(6) {
                        0 => json!(null),
                        1 => json!([{ "outputs": 3 }, 7, { "outputs": [{ "kind": "ntrip" }, { "state": "connected" }] }]),
                        _ => {
                            let outs: Vec<Value> = (0..g.below(4))
                                .map(|_| {
                                    json!({
                                        "kind": *g.pick(&["ntrip", "ntrip", "file", "tcp_server", ""]),
                                        "state": *g.pick(&["connected", "retry", "retry", "waiting_data", "writing", "error"]),
                                    })
                                })
                                .collect();
                            json!([{ "id": "A", "outputs": outs }, { "id": "B", "outputs": [] }])
                        }
                    };
                    json!({ "hubs": hubs, "pipelines": pipelines, "autre": 1 })
                }
            };
            // L'horloge avance d'un pas de boucle, parfois de beaucoup (coupure longue), parfois
            // pas du tout ; une fois sur cinquante elle recule.
            now += match g.below(50) {
                0 => -g.range_i(1, 400_000),
                1..=30 => 10_000,
                31..=40 => g.range_i(0, 60_000),
                _ => g.range_i(100_000, 400_000),
            };
            i.x(snap.to_string().as_bytes()).t(now);
            let r = station_core::etats::tick(&dir, &snap, now, &mut mem);
            o.b(r);
            match mem.since_ms {
                Some(v) => o.t(v),
                None => o.none(),
            };
            o.x(mem.reason.as_bytes()).x(mem.cause.as_bytes()).b(mem.open);
        }
        let t = std::fs::read(dir.join("journal-etats.jsonl")).unwrap_or_default();
        o.x(&masque_etats(&t));
        c.case("srx_etats", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&dir);
}

// ---- sigqual (vraie tâche) ---------------------------------------------------------------------
/// `of(id, since)` : instant de clôture (`at_ms`) masqué.
fn of_masque(id: &str, since: i64) -> String {
    let mut v = station_core::sigqual::of(id, since);
    if v.get("at_ms").is_some() {
        v["at_ms"] = json!(0);
    }
    v.to_string()
}

pub fn sigqual<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x51C9_0004);
    std::env::set_var("STATION_SIGQC_WINDOW_S", "10");
    let rt = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build().unwrap();
    let t0 = chrono::Utc::now().timestamp();
    let pid = std::process::id();
    let nch = 6;
    let mut i = W::new();
    i.t(nch);
    let mut ids = Vec::new();
    let mut handles = Vec::new();
    let mut flows = Vec::new();
    for k in 0..nch {
        let id = format!("sq{pid}-{k}");
        let ecef = match k % 3 {
            0 => Some([4_201_000.123, 177_000.456, 4_779_000.789]),
            1 => None,
            _ => None,
        };
        // Époques d'il y a une heure, au pas de 1 s ; position par une 1005 (k % 3 == 1) ou
        // absente (k % 3 == 2 : aucune fenêtre close).
        let st = Epoch::from_unix_utc((t0 - 3600 - (t0 % 60) - 18) as f64);
        let n = if k == 5 { 0 } else { 20 + g.below(60) as usize };
        let mut frames = flux(&mut g, 400 + k as u64, st, n, 1.0);
        if k % 3 == 1 {
            let sp = gnss_codec::station::StationPosition {
                msg_type: 1005,
                station_id: 7,
                gps: true,
                x: *g.pick(&[4_201_000.5, 10.0]),
                y: 177_000.0,
                z: 4_779_000.0,
                ..Default::default()
            };
            let f = gnss_codec::frame::encode_frame(&gnss_codec::station::encode_1005(&sp));
            frames.insert(0, f.clone());
            if sp.x < 1e6 {
                // Position refusée (norme sous 1 000 km), puis une bonne.
                let mut sp2 = sp;
                sp2.x = 4_201_000.5;
                frames.insert(3, gnss_codec::frame::encode_frame(&gnss_codec::station::encode_1005(&sp2)));
            }
        }
        i.x(id.as_bytes());
        match ecef {
            Some(e) => i.f(e[0]).f(e[1]).f(e[2]),
            None => i.none(),
        };
        i.t(frames.len());
        for f in &frames {
            i.x(f);
        }
        let tx = station_core::raw_tx(&id);
        let h = {
            let _g = rt.enter();
            rt.spawn(station_core::sigqual::run(id.clone(), ecef))
        };
        while tx.receiver_count() == 0 {
            std::thread::sleep(std::time::Duration::from_millis(1));
        }
        ids.push(id);
        handles.push(h);
        flows.push((tx, frames));
    }
    // Trames envoyées par paquets (canal de 512 : aucune perte).
    for (tx, frames) in &flows {
        for chunk in frames.chunks(256) {
            for f in chunk {
                let _ = tx.send(gnss_codec::Frame { raw: f.clone() });
            }
            while tx.len() > 0 {
                std::thread::sleep(std::time::Duration::from_millis(1));
            }
        }
    }
    // Une fenêtre se clôt au tic de 10 s (ou de 15 s si l'horloge murale retarde d'une ms).
    std::thread::sleep(std::time::Duration::from_millis(16_500));
    let mut o = W::new();
    for id in &ids {
        o.x(of_masque(id, 0).as_bytes()).x(of_masque(id, i64::MAX).as_bytes());
    }
    for h in handles {
        h.abort();
    }
    c.case("srx_sigqual", &i, &o);
}

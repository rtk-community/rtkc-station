//! state.rs (types, JSON, unplugged, overall_health, note_switch), autonomous.rs, crosscheck.rs.
//! Les flottants tirés sont de la forme k/10ⁿ (n ≤ 3) : relus à l'identique par le C depuis le JSON.

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use std::collections::BTreeMap;
use std::io::Write;

use gnss_engine::rxhealth::{Antenna, RxHealth};
use station_core::autonomous::{AutonomousView, Window};
use station_core::crosscheck;
use station_core::sky::SatView;
use station_core::state::{
    overall_health, unplugged, CompleteStatus, InputStatus, ObsSummary, OutputStatus, PipelineStatus, TypeStat,
};

fn dec(g: &mut Rng, m: i64, d: u32) -> f64 {
    g.range_i(-m, m) as f64 / 10f64.powi(d as i32)
}

const SIGS: [&str; 8] = ["1C", "2W", "2L", "5Q", "1X", "7Q", "2I", "6I"];

fn ciel(g: &mut Rng, n: usize) -> Vec<SatView> {
    let mut v = Vec::new();
    for _ in 0..n {
        let sys = *g.pick(&["G", "R", "E", "C"]);
        let sat = format!("{sys}{:02}", g.range_i(1, 36));
        let mut cnr = BTreeMap::new();
        for _ in 0..g.below(4) {
            cnr.insert((*g.pick(&SIGS)).to_string(), g.range_i(200, 520) as f64 / 10.0);
        }
        v.push(SatView {
            sat,
            sys: sys.to_string(),
            az: if g.chance(1, 6) { None } else { Some(g.range_i(0, 3599) as f64 / 10.0) },
            el: if g.chance(1, 6) { None } else { Some(g.range_i(-50, 900) as f64 / 10.0) },
            cnr,
        });
    }
    v
}

/// Copie d'un ciel : même récepteur (identique), affaibli (−6 dB sur une bande) ou avec des
/// satellites en moins.
fn variante(g: &mut Rng, s: &[SatView]) -> Vec<SatView> {
    let mode = g.below(4);
    let band = *g.pick(&["1", "2", "5"]);
    let garde: Vec<bool> = s.iter().map(|_| mode != 2 || g.chance(1, 2)).collect();
    s.iter()
        .zip(garde)
        .filter(|(_, k)| *k)
        .map(|(x, _)| {
            let mut y = x.clone();
            for (sig, v) in y.cnr.iter_mut() {
                match mode {
                    0 => {}
                    1 if sig.starts_with(band) => *v = ((*v - 6.5) * 10.0).round() / 10.0,
                    _ => *v = ((*v + g.range_i(-10, 10) as f64 / 10.0) * 10.0).round() / 10.0,
                }
            }
            y
        })
        .collect()
}

const ETATS_IN: [&str; 8] = ["connecting", "receiving", "silent", "error", "absent", "disabled", "maintenance", ""];
const ETATS_OUT: [&str; 12] = [
    "waiting_data", "connecting", "connected", "retry", "auth_refused", "not_found", "conflict", "listening", "writing",
    "error", "disabled", "x",
];

fn opt_i(g: &mut Rng, now: i64) -> Option<i64> {
    match g.below(5) {
        0 => None,
        1 => Some(*g.pick(&[i64::MIN, i64::MAX, 0, now, now - 5000, now - 4999, now + 1])),
        _ => Some(now - g.range_i(-100, 9000)),
    }
}

fn entree(g: &mut Rng, now: i64) -> InputStatus {
    let mut i = InputStatus::new(gen::chaine(g, 6));
    i.state = *g.pick(&ETATS_IN);
    i.bytes = g.next() >> g.below(64);
    i.frames = g.below(100000);
    i.crc_errors = g.below(10);
    i.discarded_bytes = g.below(1000);
    i.last_frame_ms = opt_i(g, now);
    i.state_since_ms = opt_i(g, now);
    i.connections = g.below(50);
    i.last_error = if g.chance(1, 3) { Some(gen::chaine(g, 8)) } else { None };
    i.ubx = g.chance(1, 2);
    i.sbf = g.chance(1, 2);
    if g.chance(1, 3) {
        i.rx_health = Some(RxHealth {
            antenna: *g.pick(&[Antenna::Ok, Antenna::Short, Antenna::Open, Antenna::NoCurrent, Antenna::Unknown]),
            temperature_c: if g.chance(1, 2) { Some(dec(g, 1500, 1)) } else { None },
            cpu_load_pct: if g.chance(1, 2) { Some(g.below(256) as u8) } else { None },
            cpu_overload: g.chance(1, 2),
            jamming: if g.chance(1, 2) { Some(g.below(4) as u8) } else { None },
            uptime_s: if g.chance(1, 2) { Some(g.next() as u32) } else { None },
        });
        i.rx_health_ms = opt_i(g, now);
    }
    i.antenna_seen_ok = g.chance(1, 2);
    i
}

fn sortie(g: &mut Rng) -> OutputStatus {
    let mut o = OutputStatus::new(gen::chaine(g, 6));
    o.kind = *g.pick(&["ntrip", "ntrip_caster", "serial", "tcp_server", "file", "rinex"]);
    o.name = if g.chance(1, 2) { Some(gen::chaine(g, 5)) } else { None };
    o.antenna = *g.pick(&["declared", "null"]);
    o.state = *g.pick(&ETATS_OUT);
    o.connected_since_ms = if g.chance(1, 2) { Some(g.next() as i64) } else { None };
    o.bytes_sent = g.next();
    o.frames_sent = g.below(1 << 20);
    o.sessions = g.below(100);
    o.next_retry_ms = if g.chance(1, 2) { Some(g.next() as i64 >> 4) } else { None };
    o.last_error = if g.chance(1, 3) { Some(gen::chaine(g, 8)) } else { None };
    o.conflict_hint = g.chance(1, 2);
    o.lagged_frames = g.below(10);
    o.clients = g.below(9) as usize;
    o
}

fn chaine(g: &mut Rng, now: i64, k: usize, sky: Vec<SatView>, group: Option<String>) -> PipelineStatus {
    let n_in = g.below(4) as usize;
    let mut types = BTreeMap::new();
    for _ in 0..g.below(5) {
        types.insert(*g.pick(&[1005u16, 1077, 1087, 1097, 1127, 1230, 4094, 0, 65535]), TypeStat { count: g.below(1000), last_ms: g.next() as i64 });
    }
    let mut obs = ObsSummary::default();
    for _ in 0..g.below(4) {
        obs.satellites.insert((*g.pick(&["G", "R", "E", "C", "J", "é"])).to_string(), g.below(40) as usize);
    }
    for _ in 0..g.below(3) {
        obs.bands.insert((*g.pick(&["G", "R", "E"])).to_string(), (0..g.below(3)).map(|_| (*g.pick(&["L1", "L2", "L5"])).to_string()).collect());
    }
    obs.latency_ms = opt_i(g, 0);
    obs.station_id = if g.chance(1, 2) { Some(g.below(4096) as u16) } else { None };
    obs.position_source = if g.chance(1, 2) { Some(*g.pick(&["receiver", "declared", "injected"])) } else { None };
    obs.receiver_offset_m = if g.chance(1, 2) { Some(dec(g, 100000, 3).abs()) } else { None };
    obs.hardware_declared = g.chance(1, 2);
    PipelineStatus {
        id: format!("p{k}{}", gen::chaine(g, 2)),
        position_declared: g.chance(1, 2),
        active_input: match g.below(5) {
            0 => None,
            1 => Some(g.below(5) as usize),
            _ => Some(0),
        },
        inputs: (0..n_in).map(|_| entree(g, now)).collect(),
        outputs: (0..g.below(4)).map(|_| sortie(g)).collect(),
        frames_out: g.next(),
        filtered: g.below(100),
        rewritten: g.below(100),
        injected: g.below(100),
        standby_frames: g.below(100),
        switches: g.below(100),
        switch_times_ms: Vec::new(),
        types,
        obs,
        sky,
        sky_position: if g.chance(1, 2) { Some(*g.pick(&["declared", "receiver"])) } else { None },
        autonomous_position: if g.chance(1, 2) {
            Some(AutonomousView { median_enu_m: [dec(g, 100000, 3), dec(g, 100000, 3), dec(g, 100000, 3)], n_solutions: g.below(121) as usize, last_solution_ms: g.next() as i64 })
        } else {
            None
        },
        antenna_group: group,
        complete: if g.chance(1, 4) {
            Some(CompleteStatus {
                from: (0..g.below(3)).map(|_| gen::chaine(g, 3)).collect(),
                missing: (0..g.below(3)).map(|_| *g.pick(&['G', 'R', 'E', 'é'])).collect(),
                added: g.below(1000),
            })
        } else {
            None
        },
    }
}

pub fn state<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x57A7E);
    for _ in 0..6000 {
        let now = 1_700_000_000_000 + g.range_i(0, 1_000_000);
        let n = g.below(6) as usize;
        let mut pipes = Vec::new();
        let nb = g.range_i(0, 40) as usize;
        let base = ciel(&mut g, nb);
        for k in 0..n {
            let grp = match g.below(4) {
                0 => None,
                1 => Some(gen::chaine(&mut g, 2)),
                _ => Some((*g.pick(&["ant", "toit"])).to_string()),
            };
            let sky = match g.below(4) {
                0 => vec![],
                1 => {
                    let m = g.range_i(0, 30) as usize;
                    ciel(&mut g, m)
                }
                _ => variante(&mut g, &base),
            };
            pipes.push(chaine(&mut g, now, k, sky, grp));
        }
        let mut i = W::new();
        i.x(serde_json::to_string(&pipes).unwrap().as_bytes()).t(now);
        let mut o = W::new();
        for p in &pipes {
            o.x(serde_json::to_string(p).unwrap().as_bytes()).b(unplugged(p));
        }
        let (l, why) = overall_health(&pipes, now);
        o.t(l).x(why.as_bytes());
        o.x(serde_json::to_string(&crosscheck::check(&pipes)).unwrap().as_bytes());
        c.case("st_state", &i, &o);
    }
    // note_switch / switches_last_hour : instants tirés (champ non sérialisé).
    for _ in 0..2000 {
        let mut p = chaine(&mut g, 0, 0, vec![], None);
        let n = g.range_i(1, 260);
        let mut t = g.range_i(-1000, 1_000_000);
        let mut i = W::new();
        let mut o = W::new();
        i.t(p.switches).t(n);
        for _ in 0..n {
            t = t.saturating_add(*g.pick(&[0, 1, 1000, 60_000, 1_800_000, 3_600_000, -5]));
            let q = t + g.range_i(-10, 4_000_000);
            i.t(t).t(q);
            p.note_switch(t);
            o.t(p.switches).t(p.switches_last_hour(q));
        }
        c.case("st_note_switch", &i, &o);
    }
}

pub fn autonomous<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xA070);
    for k in 0..3000 {
        let mut w = Window::default();
        let n = g.range_i(1, 300);
        let mut t: i64 = *g.pick(&[0, -100_000, 1_700_000_000_000, i64::MAX - 100_000_000]);
        let mut i = W::new();
        let mut o = W::new();
        i.t(n);
        for _ in 0..n {
            t = t.saturating_add(*g.pick(&[0, 1, 29_999, 30_000, 31_000, 60_001, 3_600_000, -1, -40_000]));
            match g.below(3) {
                0 => {
                    i.t(0).t(t);
                    o.b(w.due(t));
                }
                1 => {
                    let tt = if g.chance(1, 5) { t - 1 } else { t };
                    let enu = match g.below(6) {
                        0 => [f64::NAN, 0.0, 0.0],
                        1 => [f64::INFINITY, 1.0, 1.0],
                        _ if k % 2 == 0 => [dec(&mut g, 300, 1), dec(&mut g, 300, 1), dec(&mut g, 300, 1)],
                        _ => [g.f64_any(), g.f64_in(10.0), -0.0],
                    };
                    i.t(1).t(tt).f(enu[0]).f(enu[1]).f(enu[2]);
                    w.push(tt, enu);
                }
                _ => {
                    i.t(2).t(t);
                    match w.view(t) {
                        Some(v) => {
                            o.f(v.median_enu_m[0]).f(v.median_enu_m[1]).f(v.median_enu_m[2]).t(v.n_solutions).t(v.last_solution_ms).b(v.warning());
                        }
                        None => {
                            o.none();
                        }
                    }
                }
            }
        }
        c.case("st_autonomous", &i, &o);
    }
}

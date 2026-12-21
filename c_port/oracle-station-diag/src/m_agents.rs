//! Parité de `agents.rs` : fonctions pures (`family_of`, `notified`, noms, `sidereal`),
//! `SlotBank`, `Window`, `coordinate`, le moteur entier (`Engine::step` sur des suites
//! d'observations tirées : états d'entrée, satellites et C/N0 qui chutent, latence, sorties et
//! casters, matériel, position, hub et contexte du réseau ; suites longues de trois jours sidéraux
//! pour l'apprentissage du ciel), `learning`, `Learned` (serde), `report_json` et
//! `telemetry_summary` (rapport posé dans `REPORT`), `cn0_by_band`, `out_kind_host`. Tout est
//! appelé tel quel ; recopiés : `load` (privée, lecture serde de `Learned`).

use std::collections::BTreeMap;
use std::io::Write;

use serde_json::{json, Value};
use station_core::agents::*;

use crate::tok::{Corpus, Rng, W};

fn jo(v: &Value) -> Vec<u8> {
    serde_json::to_vec(v).unwrap()
}

pub fn simples<O: Write>(c: &mut Corpus<O>) {
    let classes = [
        "signal.sats_low", "signal.sats_drop", "signal.cn0_low", "diag.antenna_group", "signal.band_drop:5", "diag.interference:2",
        "signal.sys_missing:R", "diag.constellation:E", "flux.caster_auth", "flux.dns", "diag.internet", "flux.receiver_silent",
        "diag.receiver_flapping", "flux.latency", "materiel.undervoltage", "diag.power", "materiel.temp_rising",
        "diag.disk", "position.hub_moved", "diag.position", "autre", "x:y:z", "", "diag.clock", "diag.cpu", "diag.records",
        "signal.cn0_drop:1", "flux.caster_mount_taken:x", "diag.power_past",
    ];
    for cl in classes {
        let mut i = W::new();
        let mut o = W::new();
        i.x(cl.as_bytes());
        o.x(family_of(cl).as_bytes()).b(notified(cl));
        c.case("sd_ag_family", &i, &o);
    }
    for b in ["1", "2", "5", "6", "7", "8", "9", "", "G", "R", "E", "C", "J", "S", "I", "X"] {
        let mut i = W::new();
        let mut o = W::new();
        i.x(b.as_bytes());
        o.x(band_name(b).as_bytes()).x(sys_name(b).as_bytes());
        c.case("sd_ag_noms", &i, &o);
    }
    let mut g = Rng(0x51de);
    for k in 0..2000 {
        let t: i64 = match k % 5 {
            0 => g.next() as i64,
            1 => -(g.below(1 << 50) as i64),
            2 => i64::MAX - g.below(1000) as i64,
            3 => i64::MIN + g.below(1000) as i64,
            _ => 1_790_000_000_000 + g.below(1 << 40) as i64,
        };
        let mut i = W::new();
        let mut o = W::new();
        i.t(t);
        let (d, s) = sidereal(t);
        o.t(d).t(s);
        c.case("sd_ag_sidereal", &i, &o);
    }
    // SlotBank : suites de relevés, puis créneaux, attente, part apprise.
    for _ in 0..200 {
        let mut b = SlotBank::default();
        let mut i = W::new();
        let mut o = W::new();
        let n = 1 + g.below(900) as usize;
        let mut t = 1_790_000_000_000 + g.below(1 << 36) as i64;
        let step = *g.pick(&[30_000i64, 60_000, 600_000, 1_000]);
        i.t(n);
        for _ in 0..n {
            let x = g.below(400) as f64 / 10.0;
            i.t(t).f(x);
            b.push(t, x);
            t += step + g.below(3) as i64;
        }
        o.t(b.slots.len());
        for s in &b.slots {
            o.t(s.days).f(s.mean).f(s.var);
        }
        match b.cur {
            Some((k, d, s, n)) => o.t(k).t(d).f(s).t(n),
            None => o.none(),
        };
        i.t(t);
        let e = b.expected(t);
        match e {
            Some(s) => o.t(s.days).f(s.mean).f(s.var),
            None => o.none(),
        };
        o.f(b.ready_ratio());
        c.case("sd_ag_bank", &i, &o);
    }
    // Window
    for _ in 0..500 {
        let mut w = Window::default();
        let mut i = W::new();
        let mut o = W::new();
        let n = g.below(400) as usize;
        let keep = *g.pick(&[3_600_000i64, 10_800_000, 600_000]);
        let mut t = 1_790_000_000_000i64;
        i.t(n).t(keep);
        for _ in 0..n {
            let x = if g.chance(1, 20) { -0.0 } else { g.below(1000) as f64 / 7.0 - 50.0 };
            t += g.below(60_000) as i64;
            i.t(t).f(x);
            w.push(t, x, keep);
        }
        for _ in 0..4 {
            let a = t - g.below(7_200_000) as i64;
            let b = a + g.below(7_200_000) as i64;
            let m = 1 + g.below(30) as usize; // min_n = 0 : median_between panique sur fenêtre vide (défaut noté)
            i.t(a).t(b).t(m);
            o.of(w.mean_between(a, b, m)).of(w.median_between(a, b, m));
            match w.slope_per_h(a, b, m) {
                Some((k, r2)) => o.f(k).f(r2),
                None => o.none(),
            };
        }
        o.t(w.span_ms());
        c.case("sd_ag_window", &i, &o);
    }
    // cn0_by_band, out_kind_host
    for _ in 0..300 {
        let n = g.below(12) as usize;
        let mut sky = Vec::new();
        let mut i = W::new();
        i.t(n);
        for _ in 0..n {
            let el = if g.chance(1, 4) { None } else { Some(g.below(90) as f64) };
            let mut cnr = BTreeMap::new();
            for _ in 0..g.below(5) {
                let sig = g.pick(&["1C", "2W", "5Q", "7Q", "1X", "6C", "é"]).to_string();
                let v = if g.chance(1, 10) { 0.0 } else { 20.0 + g.below(300) as f64 / 10.0 };
                cnr.insert(sig, v);
            }
            match el {
                Some(e) => i.f(e),
                None => i.none(),
            };
            i.t(cnr.len());
            for (k, v) in &cnr {
                i.x(k.as_bytes()).f(*v);
            }
            sky.push(station_core::sky::SatView { sat: "G01".into(), sys: "G".into(), az: None, el, cnr });
        }
        let mut o = W::new();
        let r = cn0_by_band(&sky);
        o.t(r.len());
        for (k, v) in r {
            o.x(k.as_bytes()).f(v);
        }
        c.case("sd_ag_cn0", &i, &o);
    }
    for l in ["ntrip v2 caster.example.org:2101/MP", "ntrip caster:2101", "ntrip", "ntrip x a:b:c/d", "rinex jour", "fichiers 1h",
              "serveur tcp 0.0.0.0:5000", "caster local", "série /dev/ttyUSB0", "autre", "ntrip [::1]:2101/x", "ntrip a b/c:1"] {
        let mut i = W::new();
        let mut o = W::new();
        i.x(l.as_bytes());
        let (k, h) = out_kind_host(l);
        o.x(k.as_bytes());
        match h {
            Some(h) => o.x(h.as_bytes()),
            None => o.none(),
        };
        c.case("sd_ag_outkind", &i, &o);
    }
}

/// Observation écrite en JSON (lue par le banc C).
fn obs_json(o: &Obs) -> Value {
    let f32o = |v: Option<f32>| v.map(|x| json!(x as f64)).unwrap_or(Value::Null);
    json!({
        "t": o.t_ms,
        "host": {"temp": f32o(o.host.temp_c), "power": o.host.power, "disk": f32o(o.host.disk_used_pct),
                 "cpu": f32o(o.host.cpu_pct), "rss": f32o(o.host.rss_mb), "clock": o.host.clock_synced},
        "chains": o.chains.iter().map(|c| json!({
            "id": c.id, "group": c.group, "suspended": c.suspended, "input_state": c.input_state,
            "input_connections": c.input_connections, "age": c.last_frame_age_s,
            "sats": c.sats.iter().map(|(k, v)| json!([k, v])).collect::<Vec<_>>(),
            "cn0": c.cn0.iter().map(|(k, v)| json!([k, v])).collect::<Vec<_>>(),
            "latency": c.latency_ms, "offset": c.receiver_offset_m,
            "auto": c.autonomous_position.as_ref().map(|a| json!({"m": a.median_enu_m, "n": a.n_solutions, "last": a.last_solution_ms})),
            "outputs": c.outputs.iter().map(|s| json!({"kind": s.kind, "label": s.label, "host": s.host, "state": s.state, "last_error": s.last_error})).collect::<Vec<_>>(),
        })).collect::<Vec<_>>(),
        "hub": {"configured": o.hub.configured, "linked": o.hub.linked, "fleet": o.hub.fleet, "verdict": o.hub.position_verdict},
    })
}

struct Sim {
    chains: Vec<(String, Option<String>)>,
    sats: Vec<BTreeMap<String, usize>>,
    cn0: Vec<BTreeMap<String, f64>>,
    n_out: Vec<usize>,
    /// Valeurs collantes : tirées de nouveau avec une probabilité 1/p à chaque pas (les
    /// observations restent stables d'un pas à l'autre, comme sur une vraie station).
    stick: BTreeMap<String, u64>,
    /// Début du scénario, et pas restants d'une chute du C/N0 sur toutes les bandes de toutes
    /// les chaînes (antenne commune).
    t0: i64,
    antenne: u64,
}

fn st(g: &mut Rng, s: &mut Sim, key: String, p: u64, n: u64) -> u64 {
    let redraw = g.chance(1, p);
    let e = s.stick.entry(key).or_insert(0);
    if redraw {
        *e = g.below(n);
    }
    *e
}

fn tirer_obs(g: &mut Rng, s: &mut Sim, t: i64, k: usize, mode: u64, fleet: &Option<FleetContext>, hub: (bool, Option<bool>)) -> Obs {
    let etats = ["receiving", "receiving", "receiving", "receiving", "connecting", "error", "silent", "absent", "maintenance", "disabled"];
    let sorties = ["connected", "connected", "connected", "retry", "auth_refused", "not_found", "conflict", "connecting", "waiting_data", "disabled", "error"];
    let erreurs = [
        None,
        Some("dns error: failed to lookup address".to_string()),
        Some("envoi rclone : échec".to_string()),
        Some("Connexion refusée par le CASTER — RÉSOLUTION impossible".to_string()),
        Some("Connexion refusée par le CASTER — RÉSOLUTION impossible".repeat(3)),
        Some(String::new()),
        Some("timed out".to_string()),
    ];
    let mut chains = Vec::new();
    if s.antenne > 0 {
        s.antenne -= 1;
    } else if g.chance(1, 500) {
        s.antenne = 20 + g.below(60);
    }
    // mode 7 (long) : ciel qui dépend de l'heure sidérale, puis une chute après trois jours
    let (_, slot) = sidereal(t);
    let jour = (t - s.t0) / 86_400_000;
    let chute = mode == 7 && jour >= 3 && (t - s.t0) % 86_400_000 < 7_200_000;
    for (ci, (id, group)) in s.chains.clone().iter().enumerate() {
        let p_etat = match mode {
            1 => 40,
            4 if ci == 0 => 3,
            _ => 400,
        };
        let mut e = st(g, s, format!("{ci}etat"), p_etat, etats.len() as u64);
        if mode == 4 && ci == 0 {
            e = if e % 2 == 0 { 0 } else { 5 };
        }
        if mode == 5 && ci == 0 && k < 800 {
            e = 7;
        }
        if mode == 7 {
            s.sats[ci].insert("G".into(), if chute { 2 } else { 8 + slot % 5 });
            s.cn0[ci].insert("1".into(), 40.0 + (slot % 7) as f64 * 0.5);
        }
        if g.chance(1, 300) {
            // chute de satellites ou d'une constellation
            let sys = g.pick(&["G", "R", "E", "C"]).to_string();
            let v = if g.chance(1, 2) { 0 } else { g.below(4) as usize };
            s.sats[ci].insert(sys, v);
        } else if g.chance(1, 100) {
            let sys = g.pick(&["G", "R", "E", "C"]).to_string();
            s.sats[ci].insert(sys, 5 + g.below(8) as usize);
        }
        if g.chance(1, 200) {
            let b = g.pick(&["1", "2", "5"]).to_string();
            let d = g.below(15) as f64;
            let e = s.cn0[ci].entry(b).or_insert(42.0);
            *e = (*e - d).max(20.0);
        } else if g.chance(1, 60) {
            for v in s.cn0[ci].values_mut() {
                *v = 38.0 + g.below(80) as f64 / 10.0;
            }
        }
        let mut outputs = Vec::new();
        for j in 0..s.n_out[ci] {
            let (kind, label) = match j % 3 {
                0 => ("ntrip", format!("ntrip v2 caster{}.ex:2101/MP{j}", (ci + j) % 2)),
                1 => ("rinex", "rinex jour".to_string()),
                _ => ("tcp_server", "serveur tcp 0.0.0.0:5000".to_string()),
            };
            let (_, host) = out_kind_host(&label);
            let so = st(g, s, format!("{ci}o{j}"), 150, sorties.len() as u64) as usize;
            let le = st(g, s, format!("{ci}e{j}"), 200, erreurs.len() as u64) as usize;
            outputs.push(OutObs { kind: kind.into(), label, host, state: sorties[so].to_string(), last_error: erreurs[le].clone() });
        }
        let suspended = st(g, s, format!("{ci}susp"), 300, 8) == 7;
        let lat = st(g, s, format!("{ci}lat"), 60, 40);
        let off = st(g, s, format!("{ci}off"), 200, 10);
        let au = st(g, s, format!("{ci}auto"), 150, 8);
        let age = st(g, s, format!("{ci}age"), 20, 50);
        chains.push(ChainObs {
            id: id.clone(),
            group: group.clone(),
            suspended,
            input_state: if st(g, s, format!("{ci}none"), 300, 30) == 0 { None } else { Some(etats[e as usize].to_string()) },
            input_connections: st(g, s, format!("{ci}cx"), 100, 5),
            last_frame_age_s: if age < 40 { Some(age as f64 + 0.25) } else { None },
            sats: s.sats[ci].clone(),
            cn0: if s.antenne > 0 && group.as_deref() != Some("B") || chute {
                s.cn0[ci].iter().map(|(b, v)| (b.clone(), v - 9.0)).collect()
            } else {
                s.cn0[ci].clone()
            },
            latency_ms: match lat {
                0..=5 => None,
                6 => Some(2000 + 100 * lat as i64),
                _ => Some(200 + 7 * lat as i64 + g.below(20) as i64),
            },
            receiver_offset_m: if off < 5 { None } else { Some([0.01, 0.2, 0.45, 0.9, 0.31][off as usize - 5]) },
            autonomous_position: if au < 3 {
                Some(station_core::autonomous::AutonomousView {
                    median_enu_m: [au as f64 * 3.1, -(au as f64) * 1.7, au as f64 * 6.0 - 3.0],
                    n_solutions: 30 + au as usize * 40,
                    last_solution_ms: t - [1_000i64, 80_000, 20_000][au as usize],
                })
            } else {
                None
            },
            outputs,
        });
    }
    let temp = st(g, s, "temp".into(), 30, 50);
    let pw = st(g, s, "pw".into(), 200, 12);
    let host = HostObs {
        temp_c: if mode == 2 { Some(50.0 + (k as f32) * 0.05) } else if temp < 40 { Some(40.0 + temp as f32 * 0.5) } else { None },
        power: match pw {
            0 => vec!["under_voltage".into()],
            1 => vec!["under_voltage_occurred".into(), "throttled".into()],
            2 => vec!["freq_capped".into()],
            _ => vec![],
        },
        disk_used_pct: if mode == 2 { Some(60.0 + (k as f32) * 0.002) } else { Some(70.0 + st(g, s, "disk".into(), 100, 10) as f32) },
        cpu_pct: Some(if mode == 3 { 95.0 } else { st(g, s, "cpu".into(), 10, 100) as f32 }),
        rss_mb: if mode == 2 { Some(30.0 + (k as f32) * 0.05) } else { Some(40.0 + st(g, s, "rss".into(), 50, 10) as f32) },
        clock_synced: match st(g, s, "clock".into(), 300, 6) {
            0 => None,
            1 => Some(false),
            _ => Some(true),
        },
    };
    let pv = st(g, s, "verdict".into(), 300, 6);
    Obs {
        t_ms: t,
        host,
        chains,
        hub: HubObs {
            configured: hub.0,
            linked: hub.1,
            fleet: fleet.clone(),
            position_verdict: if pv < 3 { Some(["ok", "moved", "ambiguous"][pv as usize].to_string()) } else { None },
        },
    }
}

fn diag_json(d: &Diagnosis) -> Value {
    serde_json::to_value(d).unwrap()
}

fn step_out(o: &mut W, s: &StepOut) {
    o.x(&jo(&json!({"f": s.findings, "a": s.active.iter().map(diag_json).collect::<Vec<_>>(), "e": s.events})));
}

pub fn moteur<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xa9e7);
    let n_sc: usize = std::env::var("ST_AGENTS_SCENARIOS").ok().and_then(|v| v.parse().ok()).unwrap_or(48);
    for sc in 0..n_sc {
        let long = sc % 24 == 23;
        let mode = sc as u64 % 8;
        let nch = 1 + g.below(3) as usize;
        let mut sim = Sim { chains: vec![], sats: vec![], cn0: vec![], n_out: vec![], stick: BTreeMap::new(), t0: 0, antenne: 0 };
        for k in 0..nch {
            let group = if g.chance(1, 2) { Some(if k < 2 { "A" } else { "B" }.to_string()) } else { None };
            sim.chains.push((format!("ch{k}"), group));
            sim.sats.push(BTreeMap::from([("G".into(), 10), ("R".into(), 7), ("E".into(), 8)]));
            sim.cn0.push(BTreeMap::from([("1".into(), 44.0), ("2".into(), 40.0), ("5".into(), 45.0)]));
            sim.n_out.push(1 + g.below(3) as usize);
        }
        let fleet = if g.chance(1, 2) {
            Some(FleetContext {
                reporting: g.below(6) as u32,
                events: (0..g.below(4))
                    .map(|_| FleetEvent {
                        family: g.pick(&["signal.cn0", "flux.caster", "flux.caster_refused", "signal.sys:R", "materiel.power", "flux.receiver"]).to_string(),
                        count: g.below(5) as u32,
                        total: 5,
                        label: "x".into(),
                        cause: if g.chance(1, 2) { String::new() } else { "ionosphère agitée".into() },
                        since_utc: None,
                        includes_you: g.chance(1, 2),
                    })
                    .collect(),
            })
        } else {
            None
        };
        let hub = (g.chance(1, 2), if g.chance(1, 3) { None } else { Some(g.chance(1, 2)) });
        let n_steps = match (long, mode) {
            (true, _) => 9000,
            (_, 2 | 5) => 760 + g.below(200) as usize,
            _ => 60 + g.below(400) as usize,
        };
        let every = if long { 300 } else { 10 };
        let mut eng = Engine::default();
        if g.chance(1, 4) {
            // mémoire de départ (relue)
            let mut l = Learned::default();
            let mut b = SlotBank::default();
            for k in 0..40 {
                b.push(1_790_000_000_000 + k * 30_000, 20.0);
            }
            l.banks.insert("ch0|sats".into(), b);
            eng = Engine::with_learned(l);
        }
        let mut i = W::new();
        let mut o = W::new();
        let start = eng.learned.clone();
        i.x(&serde_json::to_vec(&start).unwrap()).t(n_steps).t(every);
        let mut t = 1_790_000_000_000 + g.below(86_400_000) as i64;
        sim.t0 = t;
        let mut last = StepOut::default();
        for k in 0..n_steps {
            let ob = tirer_obs(&mut g, &mut sim, t, k, mode, &fleet, hub);
            i.x(&jo(&obs_json(&ob)));
            last = eng.step(&ob);
            // pas écrits : tous les `every`, ceux qui ont des événements, le dernier
            if k % every == every - 1 || !last.events.is_empty() || k == n_steps - 1 {
                o.t(k);
                step_out(&mut o, &last);
            }
            t += if g.chance(1, 50) { 30_000 * (1 + g.below(20) as i64) } else { 30_000 };
        }
        i.t(t);
        o.x(&jo(&eng.learning()));
        o.x(&serde_json::to_vec(&eng.learned).unwrap());
        o.t(eng.steps);
        // rapport et télémétrie
        {
            let mut r = REPORT.lock().unwrap();
            r.at_ms = t;
            r.active = last.active.clone();
            r.findings = last.findings.clone();
            r.events = eng.events.iter().cloned().collect();
            r.learning = eng.learning();
            r.fleet = fleet.clone();
            r.hub_configured = hub.0;
            r.steps = eng.steps;
            r.running = true;
        }
        o.x(&jo(&report_json()));
        match telemetry_summary() {
            Some(v) => o.x(&jo(&v)),
            None => o.none(),
        };
        c.case("sd_ag_engine", &i, &o);
    }
    // rapport d'avant le premier pas
    {
        let mut r = REPORT.lock().unwrap();
        *r = Report::default();
    }
    let mut i = W::new();
    let mut o = W::new();
    i.t(0);
    o.x(&jo(&report_json()));
    match telemetry_summary() {
        Some(v) => o.x(&jo(&v)),
        None => o.none(),
    };
    c.case("sd_ag_report0", &i, &o);
}

/// `agents::load` (recopiée : privée).
fn load(s: &str) -> Learned {
    serde_json::from_str(s).unwrap_or_default()
}

pub fn appris<O: Write>(c: &mut Corpus<O>) {
    let cas = [
        "", "{}", "[]", "null", "{\"version\":2}", "{\"version\":-1}", "{\"version\":1.0}", "{\"version\":4294967296}",
        "{\"banks\":{}}", "{\"banks\":{\"a|sats\":{\"slots\":[]}}}", "{\"banks\":{\"a|sats\":{}}}",
        "{\"banks\":{\"a|sats\":{\"slots\":[{\"days\":3,\"mean\":10,\"var\":0.5}],\"cur\":[1,2,3.5,4]}},\"saved_utc\":\"x\"}",
        "{\"banks\":{\"a\":{\"slots\":[{\"days\":3,\"mean\":10}]}}}", "{\"banks\":{\"a\":{\"slots\":[{\"days\":3.0,\"mean\":1,\"var\":1}]}}}",
        "{\"banks\":{\"a\":{\"slots\":[],\"cur\":[1,-2,3,4]}}}", "{\"banks\":{\"a\":{\"slots\":[],\"cur\":[-1,2,3,4]}}}",
        "{\"banks\":{\"a\":{\"slots\":[],\"cur\":[1,2,3]}}}", "{\"banks\":{\"a\":{\"slots\":[],\"cur\":null}}}",
        "{\"banks\":{\"a\":{\"slots\":[],\"x\":1}},\"y\":[1,2]}", "{\"saved_utc\":null}", "{\"saved_utc\":3}",
        "{\"version\":1,\"version\":2}", "{\"banks\":{\"a\":{\"slots\":[]},\"a\":{\"slots\":[{\"days\":1,\"mean\":1,\"var\":1}]}}}",
        "{\"banks\":{\"a\":{\"slots\":[{\"days\":1,\"mean\":1e400,\"var\":1}]}}}", "  {\"version\":3}  ", "{\"version\":3} x",
        "{\"banks\":{\"a\":{\"slots\":[{\"days\":1,\"mean\":-0.0,\"var\":5e-324}],\"cur\":[18446744073709551615,-9223372036854775808,0,4294967295]}}}",
        "[2]", "[2,{}]", "[2,{},\"x\"]", "[2,{},null,4]", "[null]", "[2,{\"a\":[[]]}]", "[2,{\"a\":[[[3,10,0.5]],[1,2,3,4]]}]", "{\"banks\":{\"a\":{\"slots\":[[3,10,0.5]]}}}", "{\"banks\":{\"a\":{\"slots\":[[3,10]]}}}", "{\"banks\":{\"a\":[]}}", "{\"banks\":{\"a\":[[],null,1]}}", "{\"banks\":{\"a\":{\"slots\":[],\"slots\":[]}}}", "{\"banks\":{\"a\":{\"slots\":[{\"days\":1,\"days\":1,\"mean\":1,\"var\":1}]}}}", "{\"banks\":{\"a\":{\"slots\":[{\"days\":1,\"mean\":1,\"var\":1,\"x\":[{}]}]}}}", "{\"banks\":{\"b\":{\"slots\":[]},\"a\":{\"slots\":[{\"days\":2,\"mean\":1,\"var\":1}]},\"a\":{\"slots\":[]}}}", "{\"banks\":{\"a\":{\"slots\":[{\"days\":2,\"mean\":1,\"var\":1}]},\"a\":{\"slots\":[{\"days\":2}]}}}", "{\"banks\":{\"a\":{\"slots\":[],\"cur\":[1,2,3,4,5]}}}", "{\"banks\":{\"a\":{\"slots\":[],\"cur\":{\"0\":1}}}}", "{\"banks\":{\"a\":{\"slots\":[],\"cur\":[1,9223372036854775808,3,4]}}}", "{\"saved_utc\":\"\\u00e9\\ud800\"}", "{\"saved_utc\":\"\\u00e9t\\u00e9\"}", "{\"banks\":{\"a\":{\"slots\":[]}},\"banks\":{}}",
    ];
    for s in cas {
        let mut i = W::new();
        let mut o = W::new();
        i.x(s.as_bytes());
        o.x(&serde_json::to_vec(&load(s)).unwrap());
        c.case("sd_ag_learned", &i, &o);
    }
}

/// Valeur JSON tirée pour `FleetContext` : formes justes, presque justes et fausses.
fn tirer_valeur(g: &mut Rng, prof: u32) -> Value {
    match g.below(if prof > 2 { 7 } else { 9 }) {
        0 => Value::Null,
        1 => json!(g.chance(1, 2)),
        2 => json!(*g.pick(&[0u64, 1, 7, 4_294_967_295, 4_294_967_296, u64::MAX])),
        3 => json!(*g.pick(&[-1i64, i64::MIN])),
        4 => json!(*g.pick(&[0.0f64, 3.0, 2.5, -0.0, 1e300])),
        5 => json!(*g.pick(&["", "signal.cn0", "flux.caster", "é\u{1F600}", "2026-11-22T00:00:00Z", "a\"b\\c"])),
        6 => json!(g.below(100)),
        7 => Value::Array((0..g.below(4)).map(|_| tirer_valeur(g, prof + 1)).collect()),
        _ => tirer_evenement(g, prof + 1),
    }
}

fn bon_champ(g: &mut Rng, k: usize) -> Value {
    match k {
        0 | 3 | 4 => json!(*g.pick(&["signal.cn0", "flux.caster", "", "Panne commune"])),
        1 | 2 => json!(g.below(30)),
        5 => {
            if g.chance(1, 2) {
                Value::Null
            } else {
                json!("2026-11-21T10:00:00Z")
            }
        }
        6 => json!(g.chance(1, 2)),
        _ => json!({"x": [1]}),
    }
}

fn tirer_evenement(g: &mut Rng, prof: u32) -> Value {
    let champs = ["family", "count", "total", "label", "cause", "since_utc", "includes_you", "autre"];
    if g.chance(1, 6) {
        // forme tableau
        let n = g.below(9) as usize;
        return Value::Array(
            (0..n)
                .map(|k| if g.chance(1, 8) { tirer_valeur(g, prof + 1) } else { bon_champ(g, k.min(7)) })
                .collect(),
        );
    }
    let mut m = serde_json::Map::new();
    for (k, c) in champs.iter().enumerate() {
        if g.chance(if k < 3 { 9 } else { 5 }, 10) {
            let v = if g.chance(1, 10) { tirer_valeur(g, prof + 1) } else { bon_champ(g, k) };
            m.insert((*c).into(), v);
        }
    }
    Value::Object(m)
}

/// `serde_json::from_value::<FleetContext>` (contexte du réseau du hub, lu par `collect`).
pub fn flotte<O: Write>(c: &mut Corpus<O>) {
    let mut textes: Vec<String> = [
        "{}", "[]", "null", "3", "\"x\"", "{\"reporting\":4}", "{\"reporting\":4,\"events\":[]}", "{\"reporting\":null}",
        "{\"reporting\":-1}", "{\"reporting\":4.0}", "{\"reporting\":4294967296}", "{\"reporting\":4294967295,\"x\":1}",
        "{\"events\":null}", "{\"events\":{}}", "{\"events\":[{}]}", "{\"events\":[{\"family\":\"f\",\"count\":1}]}",
        "{\"events\":[{\"family\":\"f\",\"count\":1,\"total\":2}]}",
        "{\"events\":[{\"family\":\"f\",\"count\":1,\"total\":2,\"label\":\"L\",\"cause\":\"C\",\"since_utc\":\"s\",\"includes_you\":true,\"autre\":[]}]}",
        "{\"events\":[{\"family\":\"f\",\"count\":1,\"total\":2,\"since_utc\":null}]}",
        "{\"events\":[{\"family\":\"f\",\"count\":1,\"total\":2,\"label\":null}]}",
        "{\"events\":[{\"family\":\"f\",\"count\":1,\"total\":2,\"includes_you\":1}]}",
        "{\"events\":[{\"family\":3,\"count\":1,\"total\":2}]}", "{\"events\":[[\"f\",1,2]]}", "{\"events\":[[\"f\",1]]}",
        "{\"events\":[[\"f\",1,2,\"l\",\"c\",null,true]]}", "{\"events\":[[\"f\",1,2,\"l\",\"c\",null,true,0]]}", "[1]", "[1,[]]",
        "[1,[],2]", "[null]", "[1,[[\"f\",1,2]]]", "{\"reporting\":1,\"reporting\":2}", "{\"unavailable\":true}",
        "{\"events\":[{\"family\":\"f\",\"family\":\"g\",\"count\":1,\"total\":2}]}",
        "{\"events\":[{\"family\":\"\\u00e9\",\"count\":0,\"total\":0}]}",
    ]
    .iter()
    .map(|s| s.to_string())
    .collect();
    let mut g = Rng(0xf1ee7);
    for _ in 0..3000 {
        let v = if g.chance(1, 10) {
            tirer_valeur(&mut g, 0)
        } else {
            let mut m = serde_json::Map::new();
            if g.chance(4, 5) {
                let r = if g.chance(1, 8) { tirer_valeur(&mut g, 1) } else { json!(g.below(50)) };
                m.insert("reporting".into(), r);
            }
            if g.chance(4, 5) {
                let ev = if g.chance(1, 12) {
                    tirer_valeur(&mut g, 1)
                } else {
                    Value::Array((0..g.below(5)).map(|_| tirer_evenement(&mut g, 1)).collect())
                };
                m.insert("events".into(), ev);
            }
            if g.chance(1, 5) {
                m.insert("extra".into(), tirer_valeur(&mut g, 1));
            }
            if g.chance(1, 10) {
                Value::Array(vec![
                    m.get("reporting").cloned().unwrap_or(json!(0)),
                    m.get("events").cloned().unwrap_or(json!([])),
                ])
            } else {
                Value::Object(m)
            }
        };
        textes.push(v.to_string());
    }
    for s in textes {
        // Écart voulu (voir st_agents.h) : aucun texte porteur d'un octet NUL n'est tiré.
        let Ok(v) = serde_json::from_str::<Value>(&s) else { continue };
        let mut i = W::new();
        let mut o = W::new();
        i.x(s.as_bytes());
        match serde_json::from_value::<FleetContext>(v) {
            // comme dans le rapport (`json!`) : Value, clés triées
            Ok(f) => o.x(&jo(&serde_json::to_value(&f).unwrap())),
            Err(_) => o.none(),
        };
        c.case("sd_ag_fleet", &i, &o);
    }
}

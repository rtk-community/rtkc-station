//! Moteur des chaînes, partie sans réseau : la boucle `route` de lib.rs (choix de l'entrée par
//! `Selector`, complément d'éphémérides `EphSeen`, `closes_epoch`, `chain_processor`, complément
//! de constellations `complete::Completer`, `Processor`, `Sky`), `Completer` seul, et la partie
//! pure de localcaster.rs.
//!
//! `Selector`, `EphSeen`, `closes_epoch`, `is_observation`, `chain_processor` et le corps des
//! branches de `route` sont privés dans lib.rs : recopiés ici à l'identique (instant donné au
//! lieu de `now_ms()`, appels synchrones au lieu des canaux). `Completer`, `Processor`, `Sky`,
//! `PipelineStatus` et les fonctions de localcaster.rs sont appelés tels quels.

use crate::tok::{Corpus, Rng, W};
use gnss_codec::station::{encode_1005, encode_1033, ReceiverInfo, StationPosition};
use gnss_codec::Frame;
use std::collections::HashMap;
use std::io::Write;
use station_core::complete::Completer;
use station_core::config::{Config, Input, InputRole, Pipeline, StationRewrite};
use station_core::localcaster;
use station_core::pipeline::Processor;
use station_core::sky::Sky;
use station_core::state::{CompleteStatus, ObsSummary, PipelineStatus};

// ---- recopié de lib.rs -------------------------------------------------------------------------

fn is_observation(t: u16) -> bool {
    matches!(t, 1001..=1004 | 1009..=1012 | 1071..=1137)
}

fn closes_epoch(payload: &[u8]) -> bool {
    if let Some(h) = gnss_codec::msm::decode_msm_header(payload) {
        return !h.multiple_message;
    }
    let bit = match gnss_codec::frame::msg_type(payload) {
        1001..=1004 => 54,
        1009..=1012 => 51,
        _ => return false,
    };
    payload.get(bit / 8).is_some_and(|b| (b >> (7 - bit % 8)) & 1 == 0)
}

const EPOCH_WAIT_MAX_MS: i64 = 3_000;

#[derive(Debug)]
struct Selector {
    failover_ms: i64,
    last_obs: Vec<i64>,
    alive_since: Vec<i64>,
    active: Option<usize>,
    pending: Option<(usize, i64)>,
    await_epoch: Option<i64>,
}

#[derive(Debug, PartialEq)]
enum Route {
    Emit,
    Standby,
}

impl Selector {
    fn new(n: usize, failover_ms: i64) -> Self {
        Selector { failover_ms, last_obs: vec![i64::MIN / 2; n], alive_since: vec![i64::MAX; n], active: None, pending: None, await_epoch: None }
    }
    fn alive(&self, i: usize, now: i64) -> bool {
        now - self.last_obs[i] < self.failover_ms
    }
    fn desired(&self, now: i64) -> Option<usize> {
        let active_alive = self.active.is_some_and(|a| self.alive(a, now));
        for i in 0..self.last_obs.len() {
            if !self.alive(i, now) {
                continue;
            }
            if Some(i) == self.active || !active_alive {
                return Some(i);
            }
            if now - self.alive_since[i] >= self.failover_ms {
                return Some(i);
            }
        }
        if active_alive {
            self.active
        } else {
            None
        }
    }
    fn switch_to(&mut self, to: Option<usize>, now: i64) -> bool {
        self.pending = None;
        if to == self.active {
            return false;
        }
        let had = self.active.is_some();
        self.await_epoch = (had && to.is_some()).then_some(now);
        self.active = to;
        had && to.is_some()
    }
    fn on_frame(&mut self, idx: usize, t: u16, end_of_epoch: bool, now: i64) -> (Route, bool) {
        let mut switched = false;
        if is_observation(t) {
            if !self.alive(idx, now) {
                self.alive_since[idx] = now;
            }
            self.last_obs[idx] = now;
        }
        let want = self.desired(now);
        if want != self.active {
            let active_alive = self.active.is_some_and(|a| self.alive(a, now));
            match (active_alive, want, self.pending) {
                (true, Some(w), Some((p, since))) if p == w => {
                    if now - since > EPOCH_WAIT_MAX_MS {
                        switched = self.switch_to(want, now);
                    }
                }
                (true, Some(w), _) => self.pending = Some((w, now)),
                _ => switched = self.switch_to(want, now),
            }
        } else {
            self.pending = None;
        }
        if Some(idx) != self.active {
            return (Route::Standby, switched);
        }
        if let Some(since) = self.await_epoch {
            if is_observation(t) {
                if end_of_epoch || now - since > EPOCH_WAIT_MAX_MS {
                    self.await_epoch = None;
                }
                if end_of_epoch || self.await_epoch.is_some() {
                    return (Route::Standby, switched);
                }
            }
        }
        if end_of_epoch && is_observation(t) {
            if let Some((next, _)) = self.pending {
                switched |= self.switch_to(Some(next), now);
            }
        }
        (Route::Emit, switched)
    }
    fn on_tick(&mut self, now: i64) -> bool {
        let active_alive = self.active.is_some_and(|a| self.alive(a, now));
        if active_alive {
            if let Some((next, since)) = self.pending {
                if now - since > EPOCH_WAIT_MAX_MS {
                    return self.switch_to(Some(next), now);
                }
            }
            return false;
        }
        let want = self.desired(now);
        if want == self.active {
            return false;
        }
        self.switch_to(want, now)
    }
}

#[derive(Default)]
struct EphSeen {
    seen: HashMap<(u16, char, u8), (u32, i64)>,
}
const EPH_REPEAT_MS: i64 = 25_000;
impl EphSeen {
    fn note_receiver(&mut self, f: &Frame, now: i64) {
        if let Some(id) = gnss_codec::eph::ephemeris_id(f.payload()) {
            self.seen.insert((id.msg_type, id.sys, id.prn), (id.issue, now));
        }
    }
    fn admit_supplement(&mut self, f: &Frame, now: i64) -> bool {
        let Some(id) = gnss_codec::eph::ephemeris_id(f.payload()) else {
            return false;
        };
        let key = (id.msg_type, id.sys, id.prn);
        if let Some((issue, at)) = self.seen.get(&key) {
            if *issue == id.issue && now - at < EPH_REPEAT_MS {
                return false;
            }
        }
        self.seen.insert(key, (id.issue, now));
        true
    }
}

fn chain_processor(stations: &HashMap<String, Option<StationRewrite>>, p: &Pipeline, other: &str) -> Option<Processor> {
    let theirs = stations.get(other).cloned().flatten();
    let ours = p.station.as_ref();
    let g = |s: Option<&StationRewrite>| s.and_then(|s| s.antenna_group.clone());
    if g(ours).is_some() && g(ours) == g(theirs.as_ref()) {
        return None;
    }
    let mut st = theirs.unwrap_or_default();
    if let Some(o) = ours {
        st.station_id = o.station_id;
    }
    Some(Processor::new(Some(st), p.filter.clone()))
}

/// La boucle `route` rendue synchrone : chaque méthode est le corps d'une branche du `select!`.
struct RouteSim {
    p: Pipeline,
    proc_: Processor,
    sky: Sky,
    rank: Vec<Option<usize>>,
    is_chain: Vec<bool>,
    alt: HashMap<usize, Processor>,
    completer: Option<Completer>,
    seen_other: Vec<char>,
    sel: Selector,
    eph: EphSeen,
    st: PipelineStatus,
    emitted: Vec<Vec<u8>>,
    raw: Vec<Vec<u8>>,
}

impl RouteSim {
    fn new(cfg: &Config, p: Pipeline) -> Self {
        let stations: HashMap<String, Option<StationRewrite>> = cfg.pipelines.iter().map(|q| (q.id.clone(), q.station.clone())).collect();
        let st = PipelineStatus {
            id: p.id.clone(),
            position_declared: p.station.as_ref().is_some_and(|s| s.position_ecef().is_some()),
            active_input: None,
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
            sky: vec![],
            sky_position: None,
            autonomous_position: None,
            antenna_group: if matches!(p.inputs.first(), Some(Input::Chain { .. })) { None } else { p.station.as_ref().and_then(|s| s.antenna_group.clone()) },
            complete: None,
            obs: ObsSummary { hardware_declared: p.station.as_ref().is_some_and(|s| s.declares_hardware()), ..Default::default() },
        };
        let proc_ = Processor::new(p.station.clone(), p.filter.clone());
        let sky = Sky::new(p.station.as_ref().and_then(|s| s.position_ecef()));
        let failover_ms = p.failover_after_s.max(1) as i64 * 1000;
        let mut rank = Vec::new();
        let mut n_receivers = 0usize;
        for i in &p.inputs {
            if i.role() == InputRole::Receiver {
                rank.push(Some(n_receivers));
                n_receivers += 1;
            } else {
                rank.push(None);
            }
        }
        let is_chain = p.inputs.iter().map(|i| matches!(i, Input::Chain { .. })).collect();
        let alt = p
            .inputs
            .iter()
            .enumerate()
            .filter_map(|(k, i)| match i {
                Input::Chain { id } => chain_processor(&stations, &p, id).map(|pr| (k, pr)),
                _ => None,
            })
            .collect();
        let completer = p.complete.as_ref().map(|_| Completer::default());
        let mut s = RouteSim { proc_, sky, rank, is_chain, alt, completer, seen_other: Vec::new(), sel: Selector::new(n_receivers, failover_ms), eph: EphSeen::default(), st, emitted: vec![], raw: vec![], p };
        if let Some(c) = &s.p.complete {
            s.st.complete = Some(CompleteStatus { from: c.from.clone(), ..Default::default() });
        }
        s
    }

    fn input_of(&self, r: Option<usize>) -> Option<usize> {
        r.and_then(|r| self.rank.iter().position(|x| *x == Some(r)))
    }

    fn emit(&mut self, o: station_core::pipeline::Out, now: i64) {
        self.st.frames_out += 1;
        let t = self.st.types.entry(o.msg_type).or_default();
        t.count += 1;
        t.last_ms = now;
        self.emitted.push(o.frame.to_vec());
    }

    /// `pr` : processeur de l'entrée active (`alt`), sinon celui de la chaîne.
    fn process(&mut self, use_alt: Option<usize>, f: &Frame, now: i64) {
        self.sky.push(f, now);
        let out = match use_alt.and_then(|i| self.alt.get_mut(&i)) {
            Some(a) => a.process(f, now, &mut self.st),
            None => self.proc_.process(f, now, &mut self.st),
        };
        if let Some(o) = out {
            self.emit(o, now);
        }
    }

    fn input(&mut self, idx: usize, connection: u64, frame: Frame, now: i64) {
        let t = frame.msg_type();
        let active_in = self.input_of(self.sel.active);
        let alt_key = active_in.filter(|i| self.alt.contains_key(i));
        let Some(r_idx) = self.rank.get(idx).copied().flatten() else {
            let recent = match alt_key.and_then(|i| self.alt.get(&i)) {
                Some(a) => a.observations_recent(now),
                None => self.proc_.observations_recent(now),
            };
            if self.sel.active.is_some() && recent && self.eph.admit_supplement(&frame, now) {
                self.process(alt_key, &frame, now);
            } else {
                self.st.standby_frames += 1;
            }
            return;
        };
        let end_of_epoch = closes_epoch(frame.payload());
        let before = self.sel.active;
        let (r, switched) = self.sel.on_frame(r_idx, t, end_of_epoch, now);
        if r == Route::Emit {
            if self.sky.begin_source(idx, connection) {
                self.st.autonomous_position = None;
                self.eph.seen.clear();
                if let Some(c) = self.completer.as_mut() {
                    c.reset_source();
                }
            }
            if !self.is_chain.get(idx).copied().unwrap_or(false) {
                self.raw.push(frame.raw.clone());
            }
            self.eph.note_receiver(&frame, now);
            let frames = match self.completer.as_mut() {
                Some(c) => c.own(frame, now),
                None => vec![frame],
            };
            for f in frames {
                self.process(alt_key, &f, now);
            }
        } else {
            self.st.standby_frames += 1;
        }
        if self.sel.active != before {
            if before.is_some() {
                self.sky.reset_source();
                self.st.autonomous_position = None;
                if let Some(c) = self.completer.as_mut() {
                    c.reset_source();
                }
            }
            if switched {
                self.st.note_switch(now);
            }
            let k = self.sel.active.unwrap_or(0);
            self.proc_.set_input(k);
            for a in self.alt.values_mut() {
                a.set_input(k);
            }
            self.st.active_input = self.input_of(self.sel.active);
        }
    }

    fn other(&mut self, f: Frame, now: i64) {
        if self.sel.active.is_none() {
            return;
        }
        if let Some(c) = gnss_codec::msm::decode_msm_header(f.payload()).and_then(|h| station_core::complete::constellation_of(h.msg_type)) {
            if !self.seen_other.contains(&c) {
                self.seen_other.push(c);
            }
        }
        let Some(c) = self.completer.as_mut() else { return };
        let frames = c.other(f, now);
        let alt_key = self.input_of(self.sel.active).filter(|i| self.alt.contains_key(i));
        for f in frames {
            self.process(alt_key, &f, now);
        }
    }

    fn timeout(&mut self, now: i64) {
        let Some(c) = self.completer.as_mut() else { return };
        let frames = c.on_timeout(now);
        let alt_key = self.input_of(self.sel.active).filter(|i| self.alt.contains_key(i));
        for f in frames {
            self.process(alt_key, &f, now);
        }
    }

    fn tick(&mut self, now: i64) {
        if self.sel.on_tick(now) {
            self.st.note_switch(now);
        }
        if self.st.active_input != self.input_of(self.sel.active) {
            self.sky.reset_source();
            self.st.autonomous_position = None;
            if let Some(c) = self.completer.as_mut() {
                c.reset_source();
            }
            let k = self.sel.active.unwrap_or(0);
            self.proc_.set_input(k);
            for a in self.alt.values_mut() {
                a.set_input(k);
            }
            self.st.active_input = self.input_of(self.sel.active);
        }
        let alt_key = self.input_of(self.sel.active).filter(|i| self.alt.contains_key(i));
        let outs = match alt_key.and_then(|i| self.alt.get_mut(&i)) {
            Some(a) => a.tick(now, &mut self.st),
            None => self.proc_.tick(now, &mut self.st),
        };
        for o in outs {
            self.emit(o, now);
        }
        if let (Some(c), Some(cs)) = (self.completer.as_ref(), self.st.complete.as_mut()) {
            cs.added = c.added;
            cs.missing = c.missing(now, &self.seen_other);
        }
        self.st.sky = self.sky.view(now);
        self.st.sky_position = self.sky.position_source();
        self.st.autonomous_position = self.sky.autonomous_view(now);
    }
}

// ---- générateurs -------------------------------------------------------------------------------

struct Bits {
    b: Vec<u8>,
    n: usize,
}
impl Bits {
    fn new() -> Self {
        Bits { b: Vec::new(), n: 0 }
    }
    fn u(&mut self, v: u64, k: usize) {
        for i in (0..k).rev() {
            if self.n % 8 == 0 {
                self.b.push(0);
            }
            if (v >> i) & 1 != 0 {
                let l = self.b.len() - 1;
                self.b[l] |= 0x80 >> (self.n % 8);
            }
            self.n += 1;
        }
    }
}

/// MSM : type, station, époque (30 bits), drapeau « message multiple », satellites et signaux.
fn msm(g: &mut Rng, t: u16, station: u16, epoch: u32, multiple: bool) -> Vec<u8> {
    let mut w = Bits::new();
    w.u(t as u64, 12);
    w.u(station as u64, 12);
    w.u(epoch as u64 & 0x3fff_ffff, 30);
    w.u(multiple as u64, 1);
    w.u(0, 18);
    let mut sats = 0u64;
    for _ in 0..g.below(6) + 1 {
        sats |= 1 << g.below(40);
    }
    let mut sigs = 0u64;
    for _ in 0..g.below(3) + 1 {
        sigs |= 1 << *g.pick(&[1u64, 2, 8, 14, 15, 21]);
    }
    w.u(sats, 64);
    w.u(sigs, 32);
    let ncell = sats.count_ones() as usize * sigs.count_ones() as usize;
    if ncell <= 64 {
        let v = g.next();
        w.u(v & if ncell == 64 { u64::MAX } else { (1u64 << ncell) - 1 }, ncell);
    }
    let mut b = w.b;
    let k = g.below(40) as usize;
    b.extend(g.bytes(k));
    b
}

fn legacy(g: &mut Rng, station: u16) -> Vec<u8> {
    let mut w = Bits::new();
    w.u(*g.pick(&[1004u16, 1002, 1012, 1010]) as u64, 12);
    w.u(station as u64, 12);
    w.u(g.below(1 << 30), 30);
    w.u(g.below(2), 1);
    let mut b = w.b;
    let k = g.below(20) as usize + 2;
    b.extend(g.bytes(k));
    b
}

fn eph(g: &mut Rng) -> Vec<u8> {
    let mut w = Bits::new();
    w.u(*g.pick(&[1019u16, 1020, 1042, 1044, 1045, 1046, 1041]) as u64, 12);
    // PRN et numéro de publication peu variés : les mêmes reviennent.
    for _ in 0..8 {
        w.u(*g.pick(&[0u64, 1, 3, 7]), 8);
    }
    let mut b = w.b;
    let k = g.below(50) as usize + 20;
    b.extend((0..k).map(|_| *g.pick(&[0u8, 1, 0x55, 0xff])));
    b
}

/// État d'un récepteur simulé : époque courante (ms) et constellations émises.
struct Rx {
    station: u16,
    epoch_ms: u32,
    types: Vec<u16>,
    k: usize,
}

fn frame_of(g: &mut Rng, rx: &mut Rx) -> Vec<u8> {
    let payload = match g.below(20) {
        0..=13 => {
            let t = rx.types[rx.k % rx.types.len()];
            rx.k += 1;
            let last = rx.k % rx.types.len() == 0;
            let epoch = match t {
                1081..=1087 => {
                    let tod = (rx.epoch_ms as i64 + 3 * 3_600_000 - 18_000).rem_euclid(86_400_000) as u32;
                    (g.below(7) as u32) << 27 | tod
                }
                1121..=1127 => rx.epoch_ms.wrapping_sub(14_000),
                _ => rx.epoch_ms,
            };
            let mm = if g.chance(1, 30) { g.chance(1, 2) } else { !last };
            let p = msm(g, t, rx.station, epoch, mm);
            if last {
                rx.epoch_ms = rx.epoch_ms.wrapping_add(*g.pick(&[1000u32, 1000, 1000, 2000, 0, 500]));
            }
            p
        }
        14 => encode_1005(&StationPosition { msg_type: 1005, station_id: rx.station, gps: true, x: *g.pick(&[4201000.5, 0.0]), y: 177000.25, z: 4779000.75, ..Default::default() }),
        15 => encode_1033(&ReceiverInfo { station_id: rx.station, antenna: "TRM59800.00     NONE".into(), receiver: "SEPT POLARX5".into(), ..Default::default() }),
        16 | 17 => eph(g),
        18 => legacy(g, rx.station),
        _ => {
            let k = g.below(4) as usize;
            g.bytes(k)
        }
    };
    gnss_codec::encode_frame(&payload)
}

fn config(g: &mut Rng) -> String {
    let mut s = format!("[[pipeline]]\nid = \"base\"\nfailover_after_s = {}\n", g.pick(&[0, 1, 2, 3, 5]));
    if g.chance(1, 4) {
        s.push_str("[pipeline.filter]\ndrop_types = [1033, 1019]\n");
    }
    let groupe = *g.pick(&["g1", "g2"]);
    if g.chance(3, 4) {
        s.push_str(&format!("[pipeline.station]\nstation_id = {}\n", g.pick(&[0, 7, 4095, 2003])));
        if g.chance(2, 3) {
            s.push_str("ecef = [4201000.5, 177000.25, 4779000.75]\n");
        }
        if g.chance(1, 2) {
            s.push_str(&format!("antenna_group = \"{groupe}\"\n"));
        }
        if g.chance(1, 3) {
            s.push_str("antenna = \"LEIAR25.R4      LEIT\"\n");
        }
        if g.chance(1, 3) {
            s.push_str(&format!("inject_every_s = {}\n", g.pick(&[1, 5, 10])));
        }
    }
    if g.chance(1, 3) {
        s.push_str("[pipeline.complete]\nfrom = [\"autre\"]\n");
    }
    let n = g.below(4) + 1;
    for k in 0..n {
        if k > 0 && g.chance(1, 4) {
            s.push_str("[[pipeline.input]]\nkind = \"chain\"\nid = \"autre\"\n");
        } else {
            s.push_str(&format!("[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:{}\"\n", 9 + k));
            if k > 0 && g.chance(1, 4) {
                s.push_str("role = \"ephemeris\"\n");
            }
        }
    }
    s.push_str("[[pipeline]]\nid = \"autre\"\n");
    if g.chance(2, 3) {
        s.push_str(&format!("[pipeline.station]\nstation_id = 99\necef = [4201100.5, 177100.25, 4779100.75]\nantenna = \"TRM59800.00     NONE\"\n"));
        if g.chance(1, 2) {
            s.push_str(&format!("antenna_group = \"{}\"\n", g.pick(&["g1", "g2"])));
        }
    }
    s.push_str("[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:20\"\n");
    s
}

fn status(o: &mut W, st: &PipelineStatus) {
    o.x(serde_json::to_string(st).expect("état").as_bytes());
}

pub fn route<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5C_A0_7E);
    let n_cas = std::env::var("ST_CHAINES_ROUTE").ok().and_then(|v| v.parse().ok()).unwrap_or(2500);
    for _ in 0..n_cas {
        let toml = config(&mut g);
        let cfg = Config::parse(&toml).expect("configuration du banc");
        let p = cfg.pipelines[0].clone();
        let n_in = p.inputs.len();
        let mut sim = RouteSim::new(&cfg, p);
        let mut i = W::new();
        let mut o = W::new();
        i.x(toml.as_bytes());
        let base_epoch = (g.below(86_400) * 1000) as u32 + 3_600_000 * 24 * g.below(6) as u32;
        let mut rxs: Vec<Rx> = (0..n_in + 1)
            .map(|k| {
                let mut types = vec![1077u16, 1087, 1097, 1127, 1117];
                types.truncate(g.below(4) as usize + 1);
                if k == n_in || g.chance(1, 3) {
                    types = vec![*g.pick(&[1087u16, 1127, 1097]), *g.pick(&[1117u16, 1137])];
                }
                Rx { station: *g.pick(&[7u16, 99, 4095]), epoch_ms: base_epoch + (k as u32 % 2) * 1000, types, k: 0 }
            })
            .collect();
        let mut now: i64 = 1_763_700_000_000 + g.below(1 << 30) as i64;
        let n = g.below(150) + 10;
        i.t(n);
        for _ in 0..n {
            now += *g.pick(&[0, 0, 1, 50, 120, 299, 300, 301, 500, 1000, 1000, 2500, 3001, 6000, 20_000]);
            let before = (sim.emitted.len(), sim.raw.len());
            match g.below(14) {
                0..=8 => {
                    let mut idx = g.below(n_in as u64) as usize;
                    if g.chance(2, 3) {
                        idx = 0;
                    }
                    let conn = *g.pick(&[1u64, 1, 1, 2]);
                    let raw = frame_of(&mut g, &mut rxs[idx]);
                    i.t("i").t(now).t(idx).t(conn).x(&raw);
                    let mut fr = gnss_codec::Framer::new();
                    fr.push(&raw);
                    if let Some(f) = fr.next_frame() {
                        sim.input(idx, conn, f, now);
                    }
                }
                9 | 10 => {
                    let raw = frame_of(&mut g, &mut rxs[n_in]);
                    i.t("o").t(now).x(&raw);
                    let mut fr = gnss_codec::Framer::new();
                    fr.push(&raw);
                    if let Some(f) = fr.next_frame() {
                        sim.other(f, now);
                    }
                }
                11 => {
                    i.t("d").t(now);
                    sim.timeout(now);
                }
                _ => {
                    i.t("t").t(now);
                    sim.tick(now);
                }
            }
            o.t(sim.emitted.len() - before.0);
            for f in &sim.emitted[before.0..] {
                o.x(f);
            }
            o.t(sim.raw.len() - before.1);
            for f in &sim.raw[before.1..] {
                o.x(f);
            }
            match sim.completer.as_ref().and_then(|c| c.deadline()) {
                Some(d) => o.t(d),
                None => o.none(),
            };
        }
        status(&mut o, &sim.st);
        c.case("sc_route", &i, &o);
    }
}

/// `Completer` seul : trames du récepteur et de l'autre récepteur, échéances.
pub fn complete<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xC0_31_E7E);
    for _ in 0..3000 {
        let mut cp = Completer::default();
        let mut i = W::new();
        let mut o = W::new();
        let base_epoch = (g.below(86_400) * 1000) as u32;
        let mut own = Rx { station: 7, epoch_ms: base_epoch, types: vec![1077, 1097], k: 0 };
        if g.chance(1, 2) {
            own.types.push(1087);
        }
        let mut other = Rx { station: 99, epoch_ms: base_epoch, types: vec![*g.pick(&[1087u16, 1127]), 1117], k: 0 };
        let mut now: i64 = 1_763_700_000_000 + g.below(1 << 30) as i64;
        let n = g.below(80) + 5;
        i.t(n);
        let mut seen = Vec::new();
        for _ in 0..n {
            now += *g.pick(&[0, 1, 100, 299, 300, 301, 1000, 2001, 5001, 300_001]);
            let out = match g.below(7) {
                0..=2 => {
                    let raw = frame_of(&mut g, &mut own);
                    i.t("m").t(now).x(&raw);
                    let mut fr = gnss_codec::Framer::new();
                    fr.push(&raw);
                    fr.next_frame().map(|f| cp.own(f, now)).unwrap_or_default()
                }
                3..=5 => {
                    let raw = frame_of(&mut g, &mut other);
                    i.t("a").t(now).x(&raw);
                    let mut fr = gnss_codec::Framer::new();
                    fr.push(&raw);
                    if let Some(f) = fr.next_frame() {
                        if let Some(ch) = gnss_codec::msm::decode_msm_header(f.payload()).and_then(|h| station_core::complete::constellation_of(h.msg_type)) {
                            if !seen.contains(&ch) {
                                seen.push(ch);
                            }
                        }
                        cp.other(f, now)
                    } else {
                        vec![]
                    }
                }
                _ => {
                    i.t("d").t(now);
                    cp.on_timeout(now)
                }
            };
            o.t(out.len());
            for f in &out {
                o.x(&f.raw);
            }
            match cp.deadline() {
                Some(d) => o.t(d),
                None => o.none(),
            };
            o.t(cp.added);
            let m: String = cp.missing(now, &seen).into_iter().collect();
            o.x(m.as_bytes());
        }
        c.case("sc_complete", &i, &o);
    }
}

/// Partie pure de localcaster.rs.
pub fn localcaster<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x10CA1);
    let morceaux: &[&str] = &[
        "GET", "GET ", "POST", "get", "/", "/MP", "/MP2", " ", "\t", "\u{a0}", "\u{2003}", "\r\n", "\n", "Ntrip-Version", "ntrip-version",
        ": ", ":", "Ntrip/2.0", "NTRIP/2.0", "Ntrip/1.0", "Authorization", "authorization", "Basic ", "basic ", "BASIC ",
        "dTpw", "dTpwdw==", "dXNlcjpwYXNz", "dXNlcjpwYXNz=", "!!", "HTTP/1.1", "User-Agent: NTRIP x", "é", "\u{fffd}", ";",
    ];
    for _ in 0..6000 {
        let mut head = String::new();
        if g.chance(4, 5) {
            head.push_str(*g.pick(&["GET /MP HTTP/1.1\r\n", "GET / HTTP/1.0\r\n", "GET\r\n", "GET  /MP2  HTTP/1.1\r\n", "POST /MP HTTP/1.1\r\n"]));
        }
        for _ in 0..g.below(10) {
            head.push_str(g.pick(morceaux));
        }
        if g.chance(1, 2) {
            head.push_str("\r\n\r\n");
        }
        let mut i = W::new();
        let mut o = W::new();
        i.x(head.as_bytes());
        match localcaster::parse_request(&head) {
            None => {
                o.none();
            }
            Some(r) => {
                o.x(r.path.as_bytes()).b(r.v2);
                match &r.authorization {
                    Some(a) => o.x(a.as_bytes()),
                    None => o.none(),
                };
            }
        }
        // authorized
        let auth = if g.chance(1, 5) { None } else { Some(((*g.pick(&["u", "user", "", "é"])).to_string(), (*g.pick(&["p", "pass", "", "w"])).to_string())) };
        let hdr: Option<String> = if g.chance(1, 6) {
            None
        } else {
            let mut h = (*g.pick(&["Basic ", "basic ", "BASIC ", "Bearer ", "Basic  ", ""])).to_string();
            h.push_str(g.pick(&["dTpw", "dXNlcjpwYXNz", "OnA=", "w6k6dw==", "dTpw ", " dTpw", "dTp", "dTpw=", "Og==", "!!"]));
            Some(h)
        };
        match &auth {
            Some((u, p)) => i.x(u.as_bytes()).x(p.as_bytes()),
            None => i.none(),
        };
        match &hdr {
            Some(h) => i.x(h.as_bytes()),
            None => i.none(),
        };
        o.b(localcaster::authorized(&auth, hdr.as_deref()));
        // sourcetable (+ réponses)
        let name = (*g.pick(&["base", "a;b", "x\r\ny", "é"])).to_string();
        let mp = (*g.pick(&["MP", "M;P", "M\nP"])).to_string();
        let approx = if g.chance(1, 4) { None } else { Some(((g.f64_in(180.0) - 90.0) * 10.0).round() / 10.0).map(|la| (la, ((g.f64_in(360.0) - 180.0) * 10.0).round() / 10.0)) };
        let s = localcaster::Settings { listen: String::new(), mountpoint: mp.clone(), auth: auth.clone(), max_clients: 1, name: name.clone(), approx };
        i.x(name.as_bytes()).x(mp.as_bytes());
        match approx {
            Some((a, b)) => i.f(a).f(b),
            None => i.none(),
        };
        let v2 = g.chance(1, 2);
        i.b(v2);
        o.x(localcaster::sourcetable_response(&s, v2).as_bytes());
        c.case("sc_lcaster", &i, &o);
    }
}

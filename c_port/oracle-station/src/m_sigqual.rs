//! sigqual.rs : la boucle `run` (tokio, globale) est recopiée ici en machine à états synchrone
//! (même corps : trame reçue, tic de 5 s) ; `of` recopiée sur les fenêtres de la chaîne.
//! `window_ms` (privée) recopiée à l'identique.

use crate::tok::{Corpus, Rng, W};
use std::collections::VecDeque;
use std::io::Write;

use gnss_engine::eph::Ephemeris;
use gnss_engine::models::{azimuth_elevation, Geodetic};
use gnss_engine::sigqc::{SigQcWindow, SignalQc};
use gnss_engine::sim::{SimConfig, SimWorld};
use gnss_engine::stream::Feeder;
use gnss_engine::time::Epoch;
use serde_json::{json, Value};

/// Copie de `sigqual::window_ms` avec la variable donnée.
fn window_ms(env: Option<&str>) -> i64 {
    env.and_then(|v| v.parse::<i64>().ok()).map(|s| s.max(10).wrapping_mul(1000)).unwrap_or(900_000)
}

struct Run {
    feeder: Feeder,
    qc: SignalQc,
    started: i64,
    last_epoch: Option<Epoch>,
    pos: Option<[f64; 3]>,
    windows: VecDeque<(i64, SigQcWindow)>,
}

impl Run {
    fn frame(&mut self, f: &gnss_codec::Frame, now: i64) {
        if self.pos.is_none() {
            if let Some(sp) = gnss_codec::station::decode_1005(f.payload()) {
                if (sp.x * sp.x + sp.y * sp.y + sp.z * sp.z).sqrt() > 1.0e6 {
                    self.pos = Some([sp.x, sp.y, sp.z]);
                }
            }
        }
        for e in self.feeder.push(&f.raw, Epoch::from_unix_utc(now as f64 / 1000.0)) {
            self.last_epoch = Some(e.t);
            self.qc.push(&e);
        }
    }
    fn tick(&mut self, now: i64, window: i64) {
        if now - self.started < window {
            return;
        }
        self.started = now;
        let (Some(p), Some(t)) = (self.pos, self.last_epoch) else {
            self.qc = SignalQc::new();
            return;
        };
        let geo = Geodetic::from_ecef(&p);
        let nav = &self.feeder.nav;
        let w = self.qc.close(&|s| nav.select(s, t).map(|e| azimuth_elevation(&geo, &p, &e.state(t).pos).1.to_degrees()));
        self.qc = SignalQc::new();
        if w.epochs == 0 {
            return;
        }
        self.windows.push_back((now, w));
        while self.windows.len() > 96 {
            self.windows.pop_front();
        }
    }
    /// Copie de `sigqual::of` sur les fenêtres de cette chaîne.
    fn of(&self, since_ms: i64) -> Value {
        let v = &self.windows;
        let sel: Vec<&(i64, SigQcWindow)> = v.iter().filter(|(t, _)| *t >= since_ms).collect();
        let Some((t, last)) = sel.last() else {
            return json!(null);
        };
        let ok = sel.iter().filter(|(_, w)| w.igs_ok == Some(true)).count();
        let judged = sel.iter().filter(|(_, w)| w.igs_ok.is_some()).count();
        json!({ "at_ms": t, "last": last, "windows": sel.len(), "igs_ok_windows": ok, "judged_windows": judged })
    }
}

pub fn sigqual<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5160);
    for v in ["", "5", "10", "60", "-3", "x", "9223372036854775807", " 60", "+20"] {
        let mut i = W::new();
        let mut o = W::new();
        if v.is_empty() {
            i.none();
            o.t(window_ms(None));
        } else {
            i.x(v.as_bytes());
            o.t(window_ms(Some(v)));
        }
        c.case("st_sigqual_window_ms", &i, &o);
    }
    for k in 0..16 {
        let cfg = SimConfig { seed: 500 + k as u64, slip_every_s: if k % 3 == 0 { Some(40.0) } else { None }, ..Default::default() };
        let truth = cfg.marker.to_ecef();
        let start = cfg.start;
        let mut world = SimWorld::new(cfg);
        let declared = if k % 2 == 0 { Some(truth) } else { None };
        let t0 = (start.to_unix_utc() * 1000.0) as i64;
        let mut run = Run { feeder: Feeder::new(), qc: SignalQc::new(), started: t0, last_epoch: None, pos: declared, windows: VecDeque::new() };
        let window = *g.pick(&[30_000i64, 60_000, 120_000]);
        let n_ep = 300;
        let mut i = W::new();
        let mut o = W::new();
        match declared {
            Some(d) => {
                i.f(d[0]).f(d[1]).f(d[2]);
            }
            None => {
                i.none();
            }
        }
        i.t(t0).t(window);
        let mut ops: Vec<(u8, Vec<u8>, i64)> = Vec::new();
        for e in 0..n_ep {
            let t = start + e as f64;
            let now = (t.to_unix_utc() * 1000.) as i64 + 300;
            if e % 60 == 0 {
                for sat in world.nav.sats() {
                    for eph in world.nav.all(sat) {
                        if let Ephemeris::Kepler(kp) = eph {
                            if let Some(p) = gnss_engine::eph::to_rtcm(kp) {
                                ops.push((0, gnss_codec::frame::encode_frame(&p), now));
                            }
                        }
                    }
                }
                if declared.is_none() && e >= 60 {
                    let p = gnss_codec::station::StationPosition {
                        msg_type: 1005, station_id: 1, itrf_year: 0, gps: true, glonass: false, galileo: true,
                        non_physical: false, single_oscillator: false, quarter_cycle: 0,
                        x: truth[0], y: truth[1], z: truth[2], antenna_height: None,
                    };
                    ops.push((0, gnss_codec::frame::encode_frame(&gnss_codec::station::encode_1005(&p)), now));
                }
            }
            for p in gnss_engine::obs::encode_msm7(&world.next_epoch(t), 1) {
                ops.push((0, gnss_codec::frame::encode_frame(&p), now));
            }
            if e % 5 == 4 {
                ops.push((1, vec![], now));
            }
            if e % 50 == 49 {
                ops.push((2, vec![], now - g.range_i(0, 200_000)));
            }
        }
        i.t(ops.len());
        for (op, f, now) in &ops {
            i.t(*op);
            match op {
                0 => {
                    i.x(f).t(*now);
                    run.frame(&gnss_codec::Frame { raw: f.clone() }, *now);
                }
                1 => {
                    i.t(*now);
                    run.tick(*now, window);
                }
                _ => {
                    i.t(*now);
                    o.x(serde_json::to_string(&run.of(*now)).unwrap().as_bytes());
                }
            }
        }
        c.case("st_sigqual", &i, &o);
    }
}

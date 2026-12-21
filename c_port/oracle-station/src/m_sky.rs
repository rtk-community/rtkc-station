//! sky.rs : flux RTCM simulés (SimWorld de gnss-engine : éphémérides et MSM7), position déclarée
//! juste, déplacée ou absente (1005 du récepteur), identifiants MSM mêlés, changements de source,
//! trames tronquées ; vue du ciel, position utilisée et contrôle autonome après chaque époque.

use crate::tok::{Corpus, Rng, W};
use std::io::Write;

use gnss_codec::station::{encode_1005, StationPosition};
use gnss_engine::eph::Ephemeris;
use gnss_engine::models;
use gnss_engine::sim::{SimConfig, SimWorld};
use station_core::sky::Sky;

fn trame(p: &[u8]) -> Vec<u8> {
    gnss_codec::frame::encode_frame(p)
}

pub fn sky<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5C1E);
    for k in 0..48 {
        let mut cfg = SimConfig { seed: 100 + k as u64, ..Default::default() };
        if k % 2 == 0 {
            cfg.noise_code = 0.;
            cfg.noise_phase = 0.;
            cfg.tides = false;
            cfg.windup = false;
            cfg.ssr_offsets = false;
            cfg.sat_code_bias_m = 0.;
            cfg.rcv_code_bias_m = 0.;
            cfg.zwd_amplitude = 0.;
            cfg.zwd_m = models::saastamoinen_zenith(&cfg.marker, 0.5).1;
        }
        let truth = cfg.marker.to_ecef();
        let start = cfg.start;
        let declared = match k % 4 {
            0 => Some(truth),
            1 => Some(models::add(&truth, &cfg.marker.from_enu(&[g.f64_in(30.0), g.f64_in(30.0), g.f64_in(15.0)]))),
            2 => None,
            _ => Some([0.0, 0.0, 0.0]),
        };
        let pas = *g.pick(&[1.0, 5.0, 30.0, 31.0]);
        let n_ep = if pas >= 30.0 { 64 } else { 30 };
        let mut world = SimWorld::new(cfg);
        let mut sky = Sky::new(declared);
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
        let mut ops: Vec<(u8, Vec<u8>, i64, u64, u64)> = Vec::new();
        let mut id = 7u16;
        for e in 0..n_ep {
            let t = start + e as f64 * pas;
            let mut now = (t.to_unix_utc() * 1000.) as i64 + g.range_i(0, 900);
            if g.chance(1, 30) {
                now += 8000; // époque trop vieille pour le contrôle autonome
            }
            if e % 10 == 0 || g.chance(1, 20) {
                for sat in world.nav.sats() {
                    for eph in world.nav.all(sat) {
                        if let Ephemeris::Kepler(kp) = eph {
                            if let Some(p) = gnss_engine::eph::to_rtcm(kp) {
                                ops.push((0, trame(&p), now, 0, 0));
                            }
                        }
                    }
                }
            }
            if declared.is_none() && g.chance(1, 3) {
                let p = StationPosition {
                    msg_type: *g.pick(&[1005, 1006]),
                    station_id: id,
                    itrf_year: 0,
                    gps: true,
                    glonass: true,
                    galileo: true,
                    non_physical: false,
                    single_oscillator: false,
                    quarter_cycle: 0,
                    x: if g.chance(1, 8) { 0.0 } else { truth[0] + g.f64_in(10.0) },
                    y: truth[1],
                    z: truth[2],
                    antenna_height: Some(0.0),
                };
                ops.push((0, trame(&encode_1005(&p)), now, 0, 0));
            }
            if k % 8 == 3 && e == n_ep / 2 {
                id = 8; // identifiants MSM mêlés : suspendu jusqu'à une nouvelle source
            }
            for p in gnss_engine::obs::encode_msm7(&world.next_epoch(t), id) {
                let mut f = trame(&p);
                if g.chance(1, 60) {
                    f.truncate(f.len() / 2); // trame incomplète
                }
                ops.push((0, f, now, 0, 0));
            }
            if g.chance(1, 25) {
                ops.push((3, vec![], now, g.below(2), g.below(3)));
            }
            if g.chance(1, 40) {
                ops.push((4, vec![], now, 0, 0));
            }
            ops.push((1, vec![], now + g.range_i(0, 12000), 0, 0));
            ops.push((2, vec![], now + g.range_i(0, 70000), 0, 0));
        }
        i.t(ops.len());
        for (op, f, now, a, b) in &ops {
            i.t(*op);
            match op {
                0 => {
                    i.x(f).t(*now);
                    sky.push(&gnss_codec::Frame { raw: f.clone() }, *now);
                }
                1 => {
                    i.t(*now);
                    let v = sky.view(*now);
                    o.x(serde_json::to_string(&v).unwrap().as_bytes());
                    match sky.position_source() {
                        Some(s) => o.t(s),
                        None => o.none(),
                    };
                }
                2 => {
                    i.t(*now);
                    match sky.autonomous_view(*now) {
                        Some(v) => {
                            o.f(v.median_enu_m[0]).f(v.median_enu_m[1]).f(v.median_enu_m[2]).t(v.n_solutions).t(v.last_solution_ms);
                        }
                        None => {
                            o.none();
                        }
                    }
                }
                3 => {
                    i.t(*a).t(*b);
                    o.b(sky.begin_source(*a as usize, *b));
                }
                _ => {
                    sky.reset_source();
                }
            }
        }
        c.case("st_sky", &i, &o);
    }
}

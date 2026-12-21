//! Position autonome en code GPS/Galileo, sans corrections SSR.
use crate::{
    eph::NavStore,
    models::{self, Geodetic, V3},
    obs::{EpochObs, SatObs},
    sat::{Sys, C},
};
use nalgebra::{DMatrix, DVector};

#[derive(Debug, Clone)]
pub struct SppSolution {
    pub pos: V3,
    pub n_sats: usize,
    pub rms_m: f64,
    pub iono_free: bool,
}

fn code(so: &SatObs) -> Option<f64> {
    let bands: &[u8] = match so.sat.sys {
        Sys::Gps => &[2, 5],
        Sys::Galileo => &[5, 7],
        _ => return None,
    };
    let pick = |band| {
        crate::ppp::signal_priority(so.sat.sys, band)
            .iter()
            .find_map(|a| {
                so.signals
                    .iter()
                    .find(|s| s.sig.band == band && s.sig.attr == *a)
                    .and_then(|s| s.code)
                    .filter(|p| p.is_finite() && *p > 1e6 && *p < 1e8)
            })
    };
    let p1 = pick(1)?;
    for &band in bands {
        if let Some(p2) = pick(band) {
            let f1 = so.frequency(1)?;
            let f2 = so.frequency(band)?;
            return Some((f1 * f1 * p1 - f2 * f2 * p2) / (f1 * f1 - f2 * f2));
        }
    }
    None
}

/// Diagnostic seulement : un faible résidu ne prouve pas l'exactitude absolue.
pub fn solve(e: &EpochObs, nav: &NavStore, approx: Option<V3>) -> Option<SppSolution> {
    let mut seen = std::collections::HashSet::new();
    let mut obs: Vec<_> = e
        .sats
        .iter()
        .filter_map(|s| {
            if !seen.insert(s.sat) {
                return None;
            }
            let p = code(s)?;
            let tx = e.t - p / C;
            let eph = nav.select(s.sat, tx)?;
            let st0 = eph.state(tx);
            let st = eph.state(tx - st0.clk);
            if !st.pos.iter().chain([&st.clk]).all(|x| x.is_finite()) {
                return None;
            }
            Some((s.sat.sys, p + C * st.clk, st.pos))
        })
        .collect();
    let start = approx
        .filter(|p| {
            p.iter().all(|x| x.is_finite()) && models::norm(p) > 5e6 && models::norm(p) < 8e6
        })
        .unwrap_or([0.; 3]);
    for _ in 0..8 {
        let systems: Vec<_> = [Sys::Gps, Sys::Galileo]
            .into_iter()
            .filter(|sys| obs.iter().any(|o| o.0 == *sys))
            .collect();
        let n = 3 + systems.len();
        if obs.len() <= n {
            return None;
        }
        let mut x = DVector::zeros(n);
        for i in 0..3 {
            x[i] = start[i];
        }
        let mut converged = false;
        for _ in 0..15 {
            let pos = [x[0], x[1], x[2]];
            let surface = models::norm(&pos) > 5e6;
            let geo = Geodetic::from_ecef(&pos);
            let mut rows = Vec::new();
            let mut residuals = Vec::new();
            for (sys, p, sat) in &obs {
                let (range, los, rotated) = models::geometric_range(&pos, sat);
                let mut trop = 0.;
                if surface {
                    let el = models::azimuth_elevation(&geo, &pos, &rotated).1;
                    if el < 10f64.to_radians() {
                        continue;
                    }
                    let (dry, wet) = models::saastamoinen_zenith(&geo, 0.5);
                    trop = (dry + wet) / el.sin();
                }
                let clock = 3 + systems.iter().position(|s| s == sys)?;
                let mut row = vec![0.; n];
                for i in 0..3 {
                    row[i] = -los[i];
                }
                row[clock] = 1.;
                rows.extend(row);
                residuals.push(p - range - trop - x[clock]);
            }
            if residuals.len() <= n {
                return None;
            }
            let a = DMatrix::from_row_slice(residuals.len(), n, &rows);
            let v = DVector::from_vec(residuals);
            let svd = a.svd(true, true);
            if svd.rank(1e-8) != n {
                return None;
            }
            let delta = svd.solve(&v, 1e-8).ok()?;
            if !delta.iter().all(|v| v.is_finite()) {
                return None;
            }
            x += &delta;
            if delta.norm() < 1e-4 {
                converged = true;
                break;
            }
        }
        if !converged {
            return None;
        }
        let pos = [x[0], x[1], x[2]];
        if !(5e6..8e6).contains(&models::norm(&pos)) {
            return None;
        }
        let geo = Geodetic::from_ecef(&pos);
        let mut residuals = Vec::new();
        for (i, (sys, p, sat)) in obs.iter().enumerate() {
            let (range, _, rotated) = models::geometric_range(&pos, sat);
            let el = models::azimuth_elevation(&geo, &pos, &rotated).1;
            if el < 10f64.to_radians() {
                continue;
            }
            let (dry, wet) = models::saastamoinen_zenith(&geo, 0.5);
            let clock = 3 + systems.iter().position(|s| s == sys)?;
            residuals.push((i, p - range - (dry + wet) / el.sin() - x[clock]));
        }
        if residuals.len() <= n {
            return None;
        }
        let rms =
            (residuals.iter().map(|r| r.1 * r.1).sum::<f64>() / residuals.len() as f64).sqrt();
        if rms <= 10. {
            return Some(SppSolution {
                pos,
                n_sats: residuals.len(),
                rms_m: rms,
                iono_free: true,
            });
        }
        let worst = residuals
            .iter()
            .max_by(|a, b| a.1.abs().total_cmp(&b.1.abs()))?
            .0;
        obs.remove(worst);
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn paires_et_constellations_isolees() {
        for (sys, band) in [
            (Sys::Gps, 2),
            (Sys::Gps, 5),
            (Sys::Galileo, 5),
            (Sys::Galileo, 7),
        ] {
            let mut cfg = crate::sim::SimConfig {
                noise_code: 0.,
                noise_phase: 0.,
                tides: false,
                windup: false,
                ssr_offsets: false,
                sat_code_bias_m: 0.,
                rcv_code_bias_m: 0.,
                zwd_amplitude: 0.,
                ..Default::default()
            };
            cfg.zwd_m = models::saastamoinen_zenith(&cfg.marker, 0.5).1;
            let truth = cfg.marker.to_ecef();
            let start = cfg.start;
            let mut world = crate::sim::SimWorld::new(cfg);
            for seconds in [0., 900., 1800.] {
                let mut epoch = world.next_epoch(start + seconds);
                epoch.sats.retain(|s| s.sat.sys == sys);
                for sat in &mut epoch.sats {
                    sat.signals
                        .retain(|s| s.sig.band == 1 || s.sig.band == band);
                }
                let result =
                    solve(&epoch, &world.nav, None).expect("isolated constellation solution");
                let error = models::norm(&models::sub(&result.pos, &truth));
                assert!(error < 1., "{sys:?} 1/{band} at {seconds}: {error} m");
                for sat in &mut epoch.sats {
                    sat.signals.retain(|s| s.sig.band == 1);
                }
                assert!(
                    solve(&epoch, &world.nav, Some(truth)).is_none(),
                    "no single-frequency fallback"
                );
            }
        }
    }

    #[test]
    fn simulation_sans_ssr_position_et_horloges() {
        let mut cfg = crate::sim::SimConfig {
            noise_code: 0.,
            noise_phase: 0.,
            tides: false,
            windup: false,
            ssr_offsets: false,
            sat_code_bias_m: 0.,
            rcv_code_bias_m: 0.,
            zwd_amplitude: 0.,
            ..Default::default()
        };
        cfg.zwd_m = models::saastamoinen_zenith(&cfg.marker, 0.5).1;
        let truth = cfg.marker.to_ecef();
        let t = cfg.start;
        let mut world = crate::sim::SimWorld::new(cfg);
        let mut e = world.next_epoch(t);
        for so in &mut e.sats {
            if so.sat.sys == Sys::Galileo {
                for s in &mut so.signals {
                    if let Some(p) = s.code.as_mut() {
                        *p += 1234.;
                    }
                }
            }
        }
        for approx in [None, Some(models::add(&truth, &[20., -30., 15.]))] {
            let result = solve(&e, &world.nav, approx).expect("solution");
            let err = models::norm(&models::sub(&result.pos, &truth));
            assert!(err < 1., "écart {err} m");
            assert!(result.iono_free);
        }
        let mut outlier = e.clone();
        for s in &mut outlier.sats[0].signals {
            if let Some(p) = s.code.as_mut() {
                *p += 1000.;
            }
        }
        let result = solve(&outlier, &world.nav, Some(truth)).expect("rejet aberrant");
        assert!(models::norm(&models::sub(&result.pos, &truth)) < 1.);
        let mut duplicates = e.clone();
        duplicates.sats = vec![e.sats[0].clone(); 20];
        assert!(solve(&duplicates, &world.nav, Some(truth)).is_none());
        let mut invalid = e.clone();
        for sat in &mut invalid.sats {
            for s in &mut sat.signals {
                s.code = Some(f64::NAN);
            }
        }
        assert!(solve(&invalid, &world.nav, Some(truth)).is_none());
        e.sats.truncate(4);
        assert!(solve(&e, &world.nav, Some(truth)).is_none());
    }
}

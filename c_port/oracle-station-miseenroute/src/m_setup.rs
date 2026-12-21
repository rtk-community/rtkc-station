//! Parité des parties pures de `setup.rs` : `Accum` (moyenne et covariance de Welford) et
//! `mean_std`, appelés tels quels (la moyenne de position de la maintenance s'en sert).

use std::io::Write;

use station_core::setup::{mean_std, Accum};

use crate::tok::{Corpus, Rng, W};

pub fn setup<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5e7a_9001);
    for k in 0..3000 {
        let n = if k % 50 == 0 { 0 } else { g.below(40) as usize + 1 };
        // Autour d'un point de la Terre (ECEF), bruit de quelques centimètres à quelques mètres.
        let base = match g.below(5) {
            0 => [4_201_000.123, 177_000.456, 4_779_000.789],
            1 => [-2_700_000.0, -4_300_000.0, 3_850_000.0],
            2 => [0.0, 0.0, 6_356_752.3],
            3 => [6_378_137.0, 0.0, 0.0],
            _ => [g.f64_any(), g.f64_any(), g.f64_any()],
        };
        let s = *g.pick(&[0.001, 0.02, 1.5, 300.0]);
        let mut pts = Vec::new();
        let mut i = W::new();
        i.t(n);
        for _ in 0..n {
            let p = [
                base[0] + (g.below(2001) as f64 - 1000.0) * s / 1000.0,
                base[1] + (g.below(2001) as f64 - 1000.0) * s / 1000.0,
                base[2] + (g.below(2001) as f64 - 1000.0) * s / 1000.0,
            ];
            i.f(p[0]).f(p[1]).f(p[2]);
            pts.push(p);
        }
        let mut o = W::new();
        let mut a = Accum::default();
        for p in &pts {
            a.push(*p);
        }
        o.t(a.len()).b(a.is_empty());
        match mean_std(&pts) {
            None => {
                o.none();
            }
            Some((l, sd)) => {
                o.fc(l.lat).fc(l.lon).fc(l.h).fc(sd[0]).fc(sd[1]).fc(sd[2]);
            }
        }
        c.case("sm_mean_std", &i, &o);
    }
}

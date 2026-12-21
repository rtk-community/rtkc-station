//! Fenêtre du contrôle autonome : cadence et durée bornées, sans modifier les coordonnées.
use serde::Serialize;
use std::collections::VecDeque;

const PERIOD_MS: i64 = 30_000;
const WINDOW_MS: i64 = 3_600_000;

#[derive(Debug, Clone, Serialize)]
pub struct AutonomousView {
    pub median_enu_m: [f64; 3],
    pub n_solutions: usize,
    pub last_solution_ms: i64,
}
impl AutonomousView {
    pub fn warning(&self) -> bool {
        self.n_solutions >= 60
            && (self.median_enu_m[0].hypot(self.median_enu_m[1]) > 5.
                || self.median_enu_m[2].abs() > 10.)
    }
}

#[derive(Default)]
pub struct Window {
    samples: VecDeque<(i64, [f64; 3])>,
    last_attempt: Option<i64>,
    last_now: Option<i64>,
}
impl Window {
    fn advance(&mut self, now: i64) {
        // Un recul temporel invalide l'historique : ne pas compter deux fois les époques.
        if self.last_now.is_some_and(|last| now < last) {
            self.samples.clear();
            self.last_attempt = None;
        }
        self.last_now = Some(now);
        while self
            .samples
            .front()
            .is_some_and(|s| now.saturating_sub(s.0) >= WINDOW_MS)
        {
            self.samples.pop_front();
        }
    }
    pub fn due(&mut self, now: i64) -> bool {
        self.advance(now);
        if self
            .last_attempt
            .is_some_and(|last| now.saturating_sub(last) < PERIOD_MS)
        {
            return false;
        }
        self.last_attempt = Some(now);
        true
    }
    /// Une solution par tentative, jamais de mesure non finie ni d'époque répétée.
    pub fn push(&mut self, now: i64, enu: [f64; 3]) {
        if self.last_attempt != Some(now)
            || !enu.iter().all(|v| v.is_finite())
            || self.samples.back().is_some_and(|s| s.0 >= now)
        {
            return;
        }
        self.samples.push_back((now, enu));
        while self.samples.len() > 120 {
            self.samples.pop_front();
        }
    }
    pub fn view(&mut self, now: i64) -> Option<AutonomousView> {
        self.advance(now);
        let last = self.samples.back()?.0;
        // Sans solution récente, ne pas présenter la médiane comme un contrôle actuel.
        if now.saturating_sub(last) > 2 * PERIOD_MS {
            return None;
        }
        let n = self.samples.len();
        let mut median = [0.; 3];
        for (axis, value) in median.iter_mut().enumerate() {
            let mut values: Vec<_> = self.samples.iter().map(|s| s.1[axis]).collect();
            values.sort_by(f64::total_cmp);
            *value = if n.is_multiple_of(2) {
                values[n / 2 - 1] / 2. + values[n / 2] / 2.
            } else {
                values[n / 2]
            };
        }
        Some(AutonomousView {
            median_enu_m: median,
            n_solutions: n,
            last_solution_ms: last,
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn seuils_cadence_medianes_et_expiration() {
        for (enu, expected) in [
            ([20., 0., 0.], true),
            ([0., 0., 0.], false),
            ([3., 4., 10.], false),
            ([0., 0., -11.], true),
        ] {
            let mut w = Window::default();
            for i in 0..60 {
                let t = i * PERIOD_MS;
                assert!(w.due(t));
                w.push(t, enu);
                w.push(t, [999.; 3]);
                assert!(!w.due(t + 1));
                if i < 59 {
                    assert!(!w.view(t + 1).unwrap().warning());
                }
            }
            let v = w.view(59 * PERIOD_MS + 1).unwrap();
            assert_eq!(v.n_solutions, 60);
            assert_eq!(v.warning(), expected);
            assert!(w.view(62 * PERIOD_MS).is_none());
            assert!(w.due(200 * PERIOD_MS));
            w.push(200 * PERIOD_MS, [1.; 3]);
            assert_eq!(w.view(200 * PERIOD_MS).unwrap().n_solutions, 1);
            assert!(w.view(0).is_none());
        }
    }
    #[test]
    fn borne_et_nan() {
        let mut w = Window::default();
        assert!(w.due(0));
        w.push(0, [f64::NAN; 3]);
        assert!(w.view(0).is_none());
        for i in 1..500 {
            let t = i * PERIOD_MS;
            assert!(w.due(t));
            w.push(t, [i as f64; 3]);
        }
        assert_eq!(w.view(499 * PERIOD_MS).unwrap().n_solutions, 120);
    }
}

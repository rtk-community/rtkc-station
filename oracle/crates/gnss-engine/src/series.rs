//! Séries temporelles de positions journalières d'une base : tendance robuste (vitesse), sauts
//! (antenne changée, support déplacé, choc), points aberrants. Brique des « solutions
//! journalières » (voir `docs/solutions-journalieres.md`).
//!
//! Modèle par composante (Est, Nord, Haut) : un niveau par segment entre deux sauts et une vitesse
//! commune, ajustés par moindres carrés repondérés (Huber, échelle robuste par l'écart médian
//! absolu). Les sauts sont cherchés par segmentation binaire : à chaque tour, la coupure qui
//! sépare le mieux les résidus (différence des moyennes rapportée à son écart-type, sur les trois
//! composantes) est retenue si elle dépasse `step_sigma` écarts-types **et** `step_min_m` ; on
//! recommence avec le modèle enrichi.
//!
//! Limites assumées : bruit supposé blanc (la vitesse et son écart-type sont donc optimistes pour
//! des séries de plusieurs années, où domine un bruit de scintillation) ; pas de terme saisonnier
//! (à ajouter au-delà d'un an de données).

use nalgebra::{DMatrix, DVector};
use serde::{Deserialize, Serialize};

/// Une position journalière : jour julien modifié (milieu de la session), écart à une référence
/// fixe (Est, Nord, Haut, m) et écarts-types (m).
#[derive(Debug, Clone, Copy, Serialize, Deserialize)]
pub struct DailyPoint {
    pub mjd: f64,
    pub enu: [f64; 3],
    pub sigma: [f64; 3],
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(default)]
pub struct SeriesConfig {
    /// Jours minimaux de chaque côté d'un saut (et entre deux sauts).
    pub min_side: usize,
    /// Seuil de détection d'un saut (écarts-types de la différence des niveaux).
    pub step_sigma: f64,
    /// Taille minimale d'un saut (m, norme 3D).
    pub step_min_m: f64,
    /// Seuil des points aberrants (écarts-types robustes).
    pub outlier_sigma: f64,
    pub max_steps: usize,
}

impl Default for SeriesConfig {
    fn default() -> Self {
        SeriesConfig {
            min_side: 5,
            step_sigma: 6.0,
            step_min_m: 0.003,
            outlier_sigma: 5.0,
            max_steps: 5,
        }
    }
}

/// Saut détecté : premier jour après le saut, amplitude (Est, Nord, Haut, m) et significativité.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Step {
    pub mjd: f64,
    pub delta_enu: [f64; 3],
    pub significance: f64,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SeriesAnalysis {
    pub n: usize,
    pub span_days: f64,
    /// Vitesse (m/an) et écart-type (bruit blanc supposé : optimiste sur plusieurs années).
    pub velocity: [f64; 3],
    pub velocity_sigma: [f64; 3],
    pub steps: Vec<Step>,
    /// Jours aberrants (écart au modèle au-delà de `outlier_sigma` écarts-types robustes).
    pub outliers: Vec<f64>,
    /// Dispersion robuste des résidus (m), par composante.
    pub scatter: [f64; 3],
    /// Position du dernier segment au dernier jour (m) : la position « actuelle » estimée.
    pub last_level: [f64; 3],
}

const DAYS_PER_YEAR: f64 = 365.25;

fn median(v: &mut [f64]) -> f64 {
    v.sort_by(|a, b| a.total_cmp(b));
    let n = v.len();
    if n == 0 {
        return 0.0;
    }
    if n % 2 == 1 {
        v[n / 2]
    } else {
        0.5 * (v[n / 2 - 1] + v[n / 2])
    }
}

/// Écart-type robuste (1,4826 × écart médian absolu), avec un plancher.
fn robust_sigma(r: &[f64]) -> f64 {
    let mut a: Vec<f64> = r.to_vec();
    let m = median(&mut a);
    let mut d: Vec<f64> = r.iter().map(|x| (x - m).abs()).collect();
    (1.4826 * median(&mut d)).max(1e-5)
}

/// Ajustement d'une composante : un niveau par segment (à l'instant t0) et une vitesse commune,
/// moindres carrés pondérés.
struct Fit {
    /// Niveaux par segment (à t0) puis vitesse (m/an).
    x: Vec<f64>,
    /// Inverse de la matrice normale (sans le facteur d'échelle).
    cov: DMatrix<f64>,
    resid: Vec<f64>,
    scale: f64,
    weights: Vec<f64>,
}

fn solve(t: &[f64], t0: f64, y: &[f64], seg: &[usize], n_seg: usize, w: &[f64]) -> Option<Fit> {
    let n = y.len();
    let k = n_seg + 1;
    let a = DMatrix::from_fn(n, k, |i, j| {
        if j < n_seg {
            (seg[i] == j) as u8 as f64
        } else {
            (t[i] - t0) / DAYS_PER_YEAR
        }
    });
    let aw = DMatrix::from_fn(n, k, |i, j| a[(i, j)] * w[i]);
    let ch = nalgebra::Cholesky::new(a.transpose() * &aw)?;
    let x = ch.solve(&(aw.transpose() * DVector::from_column_slice(y)));
    let resid: Vec<f64> = (0..n).map(|i| y[i] - (a.row(i) * &x)[0]).collect();
    Some(Fit {
        x: x.iter().copied().collect(),
        cov: ch.inverse(),
        scale: robust_sigma(&resid),
        resid,
        weights: w.to_vec(),
    })
}

/// Ajustement robuste (Huber, échelle par l'écart médian absolu).
fn robust_fit(t: &[f64], t0: f64, y: &[f64], seg: &[usize], n_seg: usize) -> Option<Fit> {
    let mut w = vec![1.0; y.len()];
    let mut f = solve(t, t0, y, seg, n_seg, &w)?;
    for _ in 0..8 {
        let c = 1.345 * f.scale;
        for (wi, r) in w.iter_mut().zip(&f.resid) {
            *wi = if r.abs() <= c { 1.0 } else { c / r.abs() };
        }
        f = solve(t, t0, y, seg, n_seg, &w)?;
    }
    Some(f)
}

/// Analyse une série. `None` s'il y a moins de trois jours.
pub fn analyse(points: &[DailyPoint], cfg: &SeriesConfig) -> Option<SeriesAnalysis> {
    let mut pts: Vec<DailyPoint> = points
        .iter()
        .copied()
        .filter(|p| p.enu.iter().all(|v| v.is_finite()))
        .collect();
    if pts.len() < 3 {
        return None;
    }
    pts.sort_by(|a, b| a.mjd.total_cmp(&b.mjd));
    let n = pts.len();
    let t: Vec<f64> = pts.iter().map(|p| p.mjd).collect();
    let t0 = t.iter().sum::<f64>() / n as f64;
    let ys: Vec<Vec<f64>> = (0..3)
        .map(|c| pts.iter().map(|p| p.enu[c]).collect())
        .collect();
    // Un saut à l'indice k sépare [.., k) et [k, ..).
    let segments = |cuts: &[usize]| -> (Vec<usize>, usize) {
        let mut seg = vec![0usize; n];
        let mut s = 0;
        for (i, si) in seg.iter_mut().enumerate() {
            while s < cuts.len() && i >= cuts[s] {
                s += 1;
            }
            *si = s;
        }
        (seg, cuts.len() + 1)
    };
    let min_side = cfg.min_side.max(2);
    let mut cuts: Vec<usize> = Vec::new();
    let fits = loop {
        let (seg, n_seg) = segments(&cuts);
        let fits: Vec<Fit> = ys
            .iter()
            .map(|y| robust_fit(&t, t0, y, &seg, n_seg))
            .collect::<Option<_>>()?;
        if cuts.len() >= cfg.max_steps {
            break fits;
        }
        // Coupure supplémentaire : modèle refait avec elle (poids robustes du modèle courant), saut
        // = différence des niveaux voisins (droites parallèles), rapporté à son écart-type.
        let mut best: Option<(usize, f64, f64)> = None; // (indice, significativité, taille)
        for k in min_side..=n.saturating_sub(min_side) {
            if k >= n || cuts.contains(&k) {
                continue;
            }
            let s = seg[k];
            let left = (0..k).filter(|i| seg[*i] == s).count();
            let right = (k..n).filter(|i| seg[*i] == s).count();
            if left < min_side || right < min_side {
                continue;
            }
            let mut with: Vec<usize> = cuts.clone();
            with.push(k);
            with.sort_unstable();
            let (seg2, n_seg2) = segments(&with);
            let j = seg2[k - 1];
            let (mut chi2, mut size2) = (0.0, 0.0);
            for (c, y) in ys.iter().enumerate() {
                let Some(f) = solve(&t, t0, y, &seg2, n_seg2, &fits[c].weights) else {
                    continue;
                };
                let d = f.x[j + 1] - f.x[j];
                let var = (f.cov[(j, j)] + f.cov[(j + 1, j + 1)] - 2.0 * f.cov[(j, j + 1)])
                    * fits[c].scale.powi(2);
                chi2 += d * d / var.max(1e-12);
                size2 += d * d;
            }
            let sig = (chi2 / 3.0).sqrt();
            if best.is_none_or(|b| sig > b.1) {
                best = Some((k, sig, size2.sqrt()));
            }
        }
        match best {
            Some((k, sig, size)) if sig > cfg.step_sigma && size > cfg.step_min_m => {
                cuts.push(k);
                cuts.sort_unstable();
            }
            _ => break fits,
        }
    };
    let (seg, n_seg) = segments(&cuts);
    let steps = cuts
        .iter()
        .enumerate()
        .map(|(j, &k)| {
            let mut delta = [0.0; 3];
            let mut chi2 = 0.0;
            for c in 0..3 {
                let f = &fits[c];
                delta[c] = f.x[j + 1] - f.x[j];
                let var = (f.cov[(j, j)] + f.cov[(j + 1, j + 1)] - 2.0 * f.cov[(j, j + 1)])
                    * f.scale.powi(2);
                chi2 += delta[c] * delta[c] / var.max(1e-12);
            }
            Step {
                mjd: t[k],
                delta_enu: delta,
                significance: (chi2 / 3.0).sqrt(),
            }
        })
        .collect();
    let outliers = (0..n)
        .filter(|&i| (0..3).any(|c| fits[c].resid[i].abs() > cfg.outlier_sigma * fits[c].scale))
        .map(|i| t[i])
        .collect();
    let v = |c: usize| fits[c].x[n_seg];
    let v_sigma = |c: usize| (fits[c].cov[(n_seg, n_seg)]).sqrt() * fits[c].scale;
    let last = n_seg - 1;
    let level = |c: usize| fits[c].x[last] + v(c) * (t[n - 1] - t0) / DAYS_PER_YEAR;
    let _ = seg;
    Some(SeriesAnalysis {
        n,
        span_days: t[n - 1] - t[0],
        velocity: [v(0), v(1), v(2)],
        velocity_sigma: [v_sigma(0), v_sigma(1), v_sigma(2)],
        steps,
        outliers,
        scatter: [fits[0].scale, fits[1].scale, fits[2].scale],
        last_level: [level(0), level(1), level(2)],
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use rand::prelude::*;
    use rand_distr::StandardNormal;

    /// Série synthétique : vitesse (m/an), bruit (m) H et V, sauts (jour, Δ ENU).
    fn synth(
        seed: u64,
        days: usize,
        vel: [f64; 3],
        noise: [f64; 3],
        steps: &[(usize, [f64; 3])],
    ) -> Vec<DailyPoint> {
        let mut rng = StdRng::seed_from_u64(seed);
        (0..days)
            .map(|d| {
                let mut enu = [0.0; 3];
                for c in 0..3 {
                    let g: f64 = rng.sample(StandardNormal);
                    enu[c] = vel[c] * d as f64 / DAYS_PER_YEAR + noise[c] * g;
                    for (k, delta) in steps {
                        if d >= *k {
                            enu[c] += delta[c];
                        }
                    }
                }
                DailyPoint {
                    mjd: 61000.0 + d as f64,
                    enu,
                    sigma: noise,
                }
            })
            .collect()
    }

    #[test]
    fn vitesse_et_saut() {
        let pts = synth(
            1,
            200,
            [0.002, -0.001, 0.0005],
            [0.0015, 0.0015, 0.004],
            &[(120, [0.006, -0.002, 0.012])],
        );
        let a = analyse(&pts, &SeriesConfig::default()).unwrap();
        assert_eq!(a.steps.len(), 1, "{:?}", a.steps);
        let s = &a.steps[0];
        assert!((s.mjd - 61120.0).abs() <= 1.0, "{}", s.mjd);
        assert!((s.delta_enu[0] - 0.006).abs() < 0.0015, "{:?}", s.delta_enu);
        assert!((s.delta_enu[1] + 0.002).abs() < 0.0015, "{:?}", s.delta_enu);
        assert!((s.delta_enu[2] - 0.012).abs() < 0.004, "{:?}", s.delta_enu);
        for (c, want) in [0.002, -0.001, 0.0005].iter().enumerate() {
            assert!(
                (a.velocity[c] - want).abs() < 4.0 * a.velocity_sigma[c] + 0.0005,
                "vitesse {c} : {} ± {}",
                a.velocity[c],
                a.velocity_sigma[c]
            );
        }
        assert!(
            a.scatter[0] < 0.002 && a.scatter[2] < 0.005,
            "{:?}",
            a.scatter
        );
    }

    #[test]
    fn bruit_seul_sans_saut() {
        for seed in 2..12 {
            let pts = synth(seed, 150, [0.0; 3], [0.002, 0.002, 0.005], &[]);
            let a = analyse(&pts, &SeriesConfig::default()).unwrap();
            assert!(a.steps.is_empty(), "graine {seed} : {:?}", a.steps);
            assert!(a.outliers.len() <= 1, "graine {seed} : {:?}", a.outliers);
        }
    }

    /// Un jour aberrant (antenne masquée, mauvais produit) n'est pas un saut.
    #[test]
    fn jour_aberrant() {
        let mut pts = synth(7, 100, [0.0; 3], [0.0015, 0.0015, 0.004], &[]);
        pts[50].enu[2] += 0.04;
        let a = analyse(&pts, &SeriesConfig::default()).unwrap();
        assert!(a.steps.is_empty(), "{:?}", a.steps);
        assert_eq!(a.outliers, vec![61050.0]);
    }

    /// Deux sauts (changement d'antenne, puis retour) et une vitesse : tous retrouvés.
    #[test]
    fn deux_sauts() {
        let pts = synth(
            9,
            300,
            [0.0; 3],
            [0.0015, 0.0015, 0.004],
            &[(100, [0.0, 0.0, 0.025]), (220, [0.008, 0.005, -0.02])],
        );
        let a = analyse(&pts, &SeriesConfig::default()).unwrap();
        let days: Vec<f64> = a.steps.iter().map(|s| s.mjd).collect();
        assert_eq!(a.steps.len(), 2, "{days:?}");
        assert!(days.iter().any(|d| (d - 61100.0).abs() <= 1.0), "{days:?}");
        assert!(days.iter().any(|d| (d - 61220.0).abs() <= 1.0), "{days:?}");
    }
}

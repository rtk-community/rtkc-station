//! LAMBDA : résolution d'ambiguïtés entières par moindres carrés entiers (Teunissen 1995 ;
//! décorrélation et recherche d'après de Jonge & Tiberius 1996, structure reprise de RTKLIB).
//!
//! Entrées : ambiguïtés flottantes â et leur covariance Q (définie positive). Sorties : les `m`
//! meilleurs vecteurs entiers et leurs distances (â − a)ᵀ Q⁻¹ (â − a), triées.
//!
//! Pour la validation (module `ar`), le problème décorrélé est exposé (`Decorrelated`) : taux de
//! réussite par bootstrapping (Teunissen 1998), sous-ensemble le plus large atteignant un taux
//! donné (fixation partielle, Teunissen et al. 1999) et recherche sur ce sous-ensemble, qui dit
//! si elle est allée au bout. Une recherche interrompue ne garantit ni le minimum ni le deuxième
//! candidat : le test du ratio n'a alors pas de sens, l'appelant doit refuser.
//!
//! Vérifié par comparaison à une recherche exhaustive sur des problèmes aléatoires corrélés.

use nalgebra::{DMatrix, DVector};

/// Décomposition Q = Lᵀ D L, L unitaire triangulaire inférieure. `None` si Q n'est pas définie
/// positive.
fn ltdl(q: &DMatrix<f64>) -> Option<(DMatrix<f64>, Vec<f64>)> {
    let n = q.nrows();
    let mut a = q.clone();
    let mut l = DMatrix::zeros(n, n);
    let mut d = vec![0.0; n];
    for i in (0..n).rev() {
        d[i] = a[(i, i)];
        if d[i] <= 0.0 {
            return None;
        }
        let s = d[i].sqrt();
        for j in 0..=i {
            l[(i, j)] = a[(i, j)] / s;
        }
        for j in 0..i {
            for k in 0..=j {
                a[(j, k)] -= l[(i, k)] * l[(i, j)];
            }
        }
        let lii = l[(i, i)];
        for j in 0..=i {
            l[(i, j)] /= lii;
        }
    }
    Some((l, d))
}

fn gauss(l: &mut DMatrix<f64>, z: &mut DMatrix<f64>, i: usize, j: usize) {
    let n = l.nrows();
    let mu = l[(i, j)].round();
    if mu != 0.0 {
        for k in i..n {
            let v = l[(k, i)];
            l[(k, j)] -= mu * v;
        }
        for k in 0..n {
            let v = z[(k, i)];
            z[(k, j)] -= mu * v;
        }
    }
}

fn perm(l: &mut DMatrix<f64>, d: &mut [f64], j: usize, del: f64, z: &mut DMatrix<f64>) {
    let n = l.nrows();
    let eta = d[j] / del;
    let lam = d[j + 1] * l[(j + 1, j)] / del;
    d[j] = eta * d[j + 1];
    d[j + 1] = del;
    for k in 0..j {
        let a0 = l[(j, k)];
        let a1 = l[(j + 1, k)];
        l[(j, k)] = -l[(j + 1, j)] * a0 + a1;
        l[(j + 1, k)] = eta * a0 + lam * a1;
    }
    l[(j + 1, j)] = lam;
    for k in (j + 2)..n {
        l.swap((k, j), (k, j + 1));
    }
    for k in 0..n {
        z.swap((k, j), (k, j + 1));
    }
}

/// Décorrélation (réduction) : met à jour L, D et la transformation entière Z.
fn reduction(l: &mut DMatrix<f64>, d: &mut [f64], z: &mut DMatrix<f64>) {
    let n = l.nrows();
    if n < 2 {
        return;
    }
    let mut j = n as isize - 2;
    let mut k = n as isize - 2;
    while j >= 0 {
        let ju = j as usize;
        if j <= k {
            for i in (ju + 1)..n {
                gauss(l, z, i, ju);
            }
        }
        let del = d[ju] + l[(ju + 1, ju)] * l[(ju + 1, ju)] * d[ju + 1];
        if del + 1e-6 < d[ju + 1] {
            perm(l, d, ju, del, z);
            k = j;
            j = n as isize - 2;
        } else {
            j -= 1;
        }
    }
}

/// Itérations de recherche par défaut. La recherche décorrélée en demande quelques dizaines à
/// quelques milliers ; au-delà, l'ellipsoïde est trop grand pour que la fixation ait un sens.
pub const MAX_SEARCH_ITER: usize = 100_000;

/// Recherche des `m` meilleurs candidats dans l'espace décorrélé. Le booléen dit si la recherche
/// a exploré tout l'ellipsoïde (sinon elle a été interrompue après `max_iter` itérations).
fn search(
    l: &DMatrix<f64>,
    d: &[f64],
    zs: &DVector<f64>,
    m: usize,
    max_iter: usize,
) -> (Vec<DVector<f64>>, Vec<f64>, bool) {
    let n = l.nrows();
    let mut complete = false;
    let mut s: DMatrix<f64> = DMatrix::zeros(n, n);
    let mut dist = vec![0.0; n];
    let mut zb = vec![0.0; n];
    let mut z = vec![0.0; n];
    let mut step = vec![0.0; n];
    let mut cands: Vec<DVector<f64>> = Vec::new();
    let mut dists: Vec<f64> = Vec::new();
    let mut k = n - 1;
    let mut maxdist = f64::MAX;
    let mut imax = 0usize;
    zb[k] = zs[k];
    z[k] = zb[k].round();
    let mut y = zb[k] - z[k];
    step[k] = if y >= 0.0 { 1.0 } else { -1.0 };
    let sgn = |x: f64| {
        if x > 0.0 {
            1.0
        } else if x < 0.0 {
            -1.0
        } else {
            0.0
        }
    };
    for _ in 0..max_iter {
        let newdist = dist[k] + y * y / d[k];
        if newdist < maxdist {
            if k != 0 {
                k -= 1;
                dist[k] = newdist;
                for i in 0..=k {
                    s[(k, i)] = s[(k + 1, i)] + (z[k + 1] - zb[k + 1]) * l[(k + 1, i)];
                }
                zb[k] = zs[k] + s[(k, k)];
                z[k] = zb[k].round();
                y = zb[k] - z[k];
                step[k] = if y >= 0.0 { 1.0 } else { -1.0 };
            } else {
                if cands.len() < m {
                    if cands.is_empty() || newdist > dists[imax] {
                        imax = cands.len();
                    }
                    cands.push(DVector::from_vec(z.clone()));
                    dists.push(newdist);
                } else {
                    if newdist < dists[imax] {
                        cands[imax] = DVector::from_vec(z.clone());
                        dists[imax] = newdist;
                        imax = (0..m).fold(0, |a, i| if dists[i] > dists[a] { i } else { a });
                    }
                    maxdist = dists[imax];
                }
                z[0] += step[0];
                y = zb[0] - z[0];
                step[0] = -step[0] - sgn(step[0]);
            }
        } else {
            if k == n - 1 {
                complete = true;
                break;
            }
            k += 1;
            z[k] += step[k];
            y = zb[k] - z[k];
            step[k] = -step[k] - sgn(step[k]);
        }
    }
    let mut order: Vec<usize> = (0..cands.len()).collect();
    order.sort_by(|a, b| dists[*a].total_cmp(&dists[*b]));
    (
        order.iter().map(|&i| cands[i].clone()).collect(),
        order.iter().map(|&i| dists[i]).collect(),
        complete,
    )
}

/// Fonction d'erreur complémentaire (approximation de Tchebychev, erreur relative < 1,2·10⁻⁷
/// partout ; Press et al., *Numerical Recipes*, § 6.2). Suffisant pour des taux d'échec jusqu'à
/// 10⁻¹⁰⁰ et au-delà : l'erreur est relative.
pub fn erfc(x: f64) -> f64 {
    let z = x.abs();
    let t = 1.0 / (1.0 + 0.5 * z);
    let poly = -z * z - 1.265_512_23
        + t * (1.000_023_68
            + t * (0.374_091_96
                + t * (0.096_784_18
                    + t * (-0.186_288_06
                        + t * (0.278_868_07
                            + t * (-1.135_203_98
                                + t * (1.488_515_87 + t * (-0.822_152_23 + t * 0.170_872_77))))))));
    let r = t * poly.exp();
    if x >= 0.0 {
        r
    } else {
        2.0 - r
    }
}

/// Quantile de la loi normale centrée réduite (algorithme d'Acklam, erreur relative < 1,2·10⁻⁹).
pub fn norm_quantile(p: f64) -> f64 {
    const A: [f64; 6] = [
        -3.969_683_028_665_376e1,
        2.209_460_984_245_205e2,
        -2.759_285_104_469_687e2,
        1.383_577_518_672_69e2,
        -3.066_479_806_614_716e1,
        2.506_628_277_459_239,
    ];
    const B: [f64; 5] = [
        -5.447_609_879_822_406e1,
        1.615_858_368_580_409e2,
        -1.556_989_798_598_866e2,
        6.680_131_188_771_972e1,
        -1.328_068_155_288_572e1,
    ];
    const C: [f64; 6] = [
        -7.784_894_002_430_293e-3,
        -3.223_964_580_411_365e-1,
        -2.400_758_277_161_838,
        -2.549_732_539_343_734,
        4.374_664_141_464_968,
        2.938_163_982_698_783,
    ];
    const D: [f64; 4] = [
        7.784_695_709_041_462e-3,
        3.224_671_290_700_398e-1,
        2.445_134_137_142_996,
        3.754_408_661_907_416,
    ];
    if !(p > 0.0 && p < 1.0) {
        return if p <= 0.0 {
            f64::NEG_INFINITY
        } else {
            f64::INFINITY
        };
    }
    let tail = |q: f64| {
        (((((C[0] * q + C[1]) * q + C[2]) * q + C[3]) * q + C[4]) * q + C[5])
            / ((((D[0] * q + D[1]) * q + D[2]) * q + D[3]) * q + 1.0)
    };
    if p < 0.024_25 {
        tail((-2.0 * p.ln()).sqrt())
    } else if p > 1.0 - 0.024_25 {
        -tail((-2.0 * (1.0 - p).ln()).sqrt())
    } else {
        let q = p - 0.5;
        let r = q * q;
        (((((A[0] * r + A[1]) * r + A[2]) * r + A[3]) * r + A[4]) * r + A[5]) * q
            / (((((B[0] * r + B[1]) * r + B[2]) * r + B[3]) * r + B[4]) * r + 1.0)
    }
}

/// Quantile `p` de la loi du χ² à `k` degrés de liberté : exact pour k ≤ 2, approximation de
/// Wilson–Hilferty au-delà (erreur relative < 2 % aux quantiles élevés dès k = 3, < 1 % dès
/// k = 5 ; par excès, donc un seuil un peu plus tolérant).
pub fn chi2_quantile(k: usize, p: f64) -> f64 {
    match k {
        0 => 0.0,
        1 => norm_quantile(0.5 + p / 2.0).powi(2),
        2 => -2.0 * (1.0 - p).ln(),
        _ => {
            let k = k as f64;
            let a = 2.0 / (9.0 * k);
            k * (1.0 - a + norm_quantile(p) * a.sqrt()).powi(3)
        }
    }
}

/// Probabilité qu'une ambiguïté de variance conditionnelle `d` (cycles²) s'arrondisse juste :
/// P(|ε| < ½) = 2Φ(1/(2√d)) − 1, renvoyée sous forme de taux d'échec erfc(1/(2√(2d))).
fn bootstrap_failure(d: f64) -> f64 {
    if d <= 0.0 {
        return 0.0;
    }
    erfc(1.0 / (2.0 * (2.0 * d).sqrt()))
}

/// Problème décorrélé : Q_ẑ = Zᵀ Q Z = Lᵀ D L, ẑ = Zᵀ â, Z entière unimodulaire. L'ordre de
/// recherche (et de bootstrapping) va du dernier indice au premier : les ambiguïtés de rang élevé
/// sont les plus précises, et le bloc [p, n) a pour covariance marginale L_bᵀ D_b L_b.
#[derive(Debug, Clone)]
pub struct Decorrelated {
    pub l: DMatrix<f64>,
    pub d: Vec<f64>,
    /// Transformation : ẑ = Zᵀ â (les lignes de Zᵀ sont les combinaisons entières).
    pub z: DMatrix<f64>,
    pub zhat: DVector<f64>,
}

/// Résultat d'une recherche sur un sous-ensemble décorrélé.
#[derive(Debug, Clone)]
pub struct Search {
    /// Candidats entiers (espace décorrélé, indices [start, n)), par distance croissante.
    pub cands: Vec<DVector<f64>>,
    pub dists: Vec<f64>,
    /// L'ellipsoïde a été exploré en entier : `cands[0]` est le minimum et `cands[1]` le second.
    pub complete: bool,
}

/// Décorrèle â et Q. `None` si Q n'est pas définie positive ou si les dimensions diffèrent.
pub fn decorrelate(a: &DVector<f64>, q: &DMatrix<f64>) -> Option<Decorrelated> {
    let n = a.len();
    if n == 0 || q.nrows() != n || q.ncols() != n || a.iter().any(|v| !v.is_finite()) {
        return None;
    }
    let (mut l, mut d) = ltdl(q)?;
    let mut z = DMatrix::identity(n, n);
    reduction(&mut l, &mut d, &mut z);
    if d.iter().any(|v| !(v.is_finite() && *v > 0.0)) {
        return None;
    }
    let zhat = z.transpose() * a;
    Some(Decorrelated { l, d, z, zhat })
}

impl Decorrelated {
    pub fn len(&self) -> usize {
        self.d.len()
    }

    pub fn is_empty(&self) -> bool {
        self.d.is_empty()
    }

    /// Taux de réussite par bootstrapping du bloc [start, n) : borne inférieure du taux de
    /// réussite des moindres carrés entiers (Teunissen 1999), sous l'hypothèse d'un modèle juste.
    pub fn success_rate(&self, start: usize) -> f64 {
        let ln: f64 = self.d[start.min(self.len())..]
            .iter()
            .map(|&d| (-bootstrap_failure(d)).ln_1p())
            .sum();
        ln.exp()
    }

    /// Fixation partielle : premier indice `p` du plus grand bloc [p, n) dont le taux de réussite
    /// atteint `p0`, ou `None` si même l'ambiguïté la plus précise n'y arrive pas.
    pub fn partial_start(&self, p0: f64) -> Option<usize> {
        let n = self.len();
        let mut ln = 0.0;
        let ln_p0 = p0.clamp(0.0, 1.0).ln();
        let mut best = None;
        for j in (0..n).rev() {
            ln += (-bootstrap_failure(self.d[j])).ln_1p();
            if ln >= ln_p0 {
                best = Some(j);
            } else {
                break;
            }
        }
        best
    }

    /// Recherche des `m` meilleurs candidats du bloc [start, n).
    pub fn search(&self, start: usize, m: usize, max_iter: usize) -> Search {
        let n = self.len();
        if start >= n || m == 0 {
            return Search {
                cands: Vec::new(),
                dists: Vec::new(),
                complete: false,
            };
        }
        let k = n - start;
        let l = self.l.view((start, start), (k, k)).clone_owned();
        let zs = self.zhat.rows(start, k).clone_owned();
        let (cands, dists, complete) = search(&l, &self.d[start..], &zs, m, max_iter);
        Search {
            cands,
            dists,
            complete,
        }
    }

    /// Combinaisons entières du bloc [start, n) en fonction des ambiguïtés d'origine : lignes
    /// [start, n) de Zᵀ (ẑ_b = G â).
    pub fn rows_of(&self, start: usize) -> DMatrix<f64> {
        let n = self.len();
        self.z.columns(start, n - start).transpose()
    }
}

/// Résout les `m` meilleurs vecteurs entiers pour â et Q. Retourne les candidats (dans l'espace
/// d'origine) et leurs distances au carré, par ordre croissant. `None` aussi quand la recherche
/// n'est pas allée au bout (voir `lambda_with`).
pub fn lambda(
    a: &DVector<f64>,
    q: &DMatrix<f64>,
    m: usize,
) -> Option<(Vec<DVector<f64>>, Vec<f64>)> {
    let (c, d, complete) = lambda_with(a, q, m, MAX_SEARCH_ITER)?;
    complete.then_some((c, d))
}

/// Comme `lambda`, avec la limite d'itérations et l'indicateur de recherche complète.
pub fn lambda_with(
    a: &DVector<f64>,
    q: &DMatrix<f64>,
    m: usize,
    max_iter: usize,
) -> Option<(Vec<DVector<f64>>, Vec<f64>, bool)> {
    if m == 0 {
        return None;
    }
    let dec = decorrelate(a, q)?;
    let s = dec.search(0, m, max_iter);
    if s.cands.is_empty() {
        return None;
    }
    // Retour dans l'espace d'origine : Zᵀ F = E.
    let lu = dec.z.transpose().lu();
    let mut out = Vec::with_capacity(s.cands.len());
    for c in &s.cands {
        let f = lu.solve(c)?;
        out.push(f.map(|v| v.round()));
    }
    Some((out, s.dists, s.complete))
}

#[cfg(test)]
mod tests {
    use super::*;
    use rand::prelude::*;

    fn objective(a: &DVector<f64>, qinv: &DMatrix<f64>, cand: &DVector<f64>) -> f64 {
        let d = a - cand;
        (d.transpose() * qinv * &d)[(0, 0)]
    }

    #[test]
    fn diagonale_arrondi() {
        let a = DVector::from_vec(vec![1.3, -2.6, 7.49]);
        let q = DMatrix::from_diagonal(&DVector::from_vec(vec![0.1, 0.2, 0.05]));
        let (c, d) = lambda(&a, &q, 2).unwrap();
        assert_eq!(c[0].as_slice(), &[1.0, -3.0, 7.0]);
        assert!(d[0] < d[1]);
        let qinv = q.try_inverse().unwrap();
        assert!((d[0] - objective(&a, &qinv, &c[0])).abs() < 1e-9);
    }

    #[test]
    fn exemple_de_jonge_tiberius() {
        // Exemple classique (de Jonge & Tiberius 1996) : solution (5, 3, 4).
        let a = DVector::from_vec(vec![5.45, 3.10, 2.97]);
        let q = DMatrix::from_row_slice(
            3,
            3,
            &[
                6.290, 5.978, 0.544, 5.978, 6.292, 2.340, 0.544, 2.340, 6.288,
            ],
        );
        let (c, d) = lambda(&a, &q, 2).unwrap();
        assert_eq!(c[0].as_slice(), &[5.0, 3.0, 4.0], "{:?}", c[0]);
        assert!(d[0] < d[1]);
        // La solution est bien le minimum sur une boîte d'entiers autour du flottant.
        let qinv = q.clone().try_inverse().unwrap();
        let mut best = f64::MAX;
        for i in 0..=10 {
            for j in -2..=8 {
                for k in -2..=8 {
                    let v = DVector::from_vec(vec![i as f64, j as f64, k as f64]);
                    best = best.min(objective(&a, &qinv, &v));
                }
            }
        }
        assert!((best - d[0]).abs() < 1e-9, "{best} vs {}", d[0]);
    }

    #[test]
    fn contre_recherche_exhaustive() {
        let mut rng = StdRng::seed_from_u64(42);
        for trial in 0..40 {
            let n = 2 + trial % 4;
            // Covariance très corrélée : Q = B Bᵀ + ε I.
            let b = DMatrix::from_fn(n, n, |_, _| rng.gen_range(-1.0..1.0));
            let q = &b * b.transpose() * 0.3 + DMatrix::identity(n, n) * 0.01;
            let a = DVector::from_fn(n, |_, _| rng.gen_range(-5.0..5.0));
            let (c, d) = lambda(&a, &q, 2).unwrap();
            let qinv = q.clone().try_inverse().unwrap();
            assert!(
                (objective(&a, &qinv, &c[0]) - d[0]).abs() < 1e-6,
                "distance {trial}"
            );
            // Recherche exhaustive dans ±3 autour de l'arrondi.
            let base: Vec<f64> = a.iter().map(|v| v.round()).collect();
            let mut best = f64::MAX;
            let mut idx = vec![-3i32; n];
            loop {
                let v = DVector::from_fn(n, |i, _| base[i] + idx[i] as f64);
                best = best.min(objective(&a, &qinv, &v));
                let mut p = 0;
                loop {
                    if p == n {
                        break;
                    }
                    idx[p] += 1;
                    if idx[p] <= 3 {
                        break;
                    }
                    idx[p] = -3;
                    p += 1;
                }
                if p == n {
                    break;
                }
            }
            assert!(
                d[0] <= best + 1e-6,
                "essai {trial} : LAMBDA {} > exhaustif {best}",
                d[0]
            );
            assert!(d[0] <= d[1]);
        }
    }

    #[test]
    fn erfc_valeurs_de_reference() {
        for (x, v) in [
            (0.0, 1.0),
            (0.5, 0.479_500_122_2),
            (1.0, 0.157_299_207_1),
            (2.0, 4.677_734_981e-3),
            (3.0, 2.209_049_700e-5),
            (5.0, 1.537_459_794e-12),
            (-1.0, 1.842_700_792_9),
        ] {
            let e = erfc(x);
            assert!(((e - v) / v).abs() < 2e-7, "erfc({x}) = {e} au lieu de {v}");
        }
    }

    #[test]
    fn quantiles() {
        for (p, z) in [
            (0.5, 0.0),
            (0.975, 1.959_964),
            (0.999, 3.090_232),
            (1e-4, -3.719_016),
        ] {
            assert!((norm_quantile(p) - z).abs() < 1e-5, "z({p})");
        }
        // Tables du χ² à 0,999.
        for (k, v) in [
            (1, 10.828),
            (2, 13.816),
            (3, 16.266),
            (5, 20.515),
            (10, 29.588),
            (20, 45.315),
            (40, 73.402),
        ] {
            let q = chi2_quantile(k, 0.999);
            assert!(((q - v) / v).abs() < 0.02, "χ²_{k} = {q} au lieu de {v}");
        }
    }

    /// Taux de réussite : une ambiguïté d'écart-type 0,1 cycle s'arrondit juste avec
    /// P = 2Φ(5) − 1 = 1 − 5,733·10⁻⁷ ; σ = 0,5 cycle donne 2Φ(1) − 1 = 0,682 7.
    #[test]
    fn taux_de_reussite_bootstrapping() {
        let one = |sigma: f64| Decorrelated {
            l: DMatrix::identity(1, 1),
            d: vec![sigma * sigma],
            z: DMatrix::identity(1, 1),
            zhat: DVector::from_vec(vec![0.2]),
        };
        assert!((1.0 - one(0.1).success_rate(0) - 5.733e-7).abs() < 1e-9);
        assert!((one(0.5).success_rate(0) - 0.682_689_5).abs() < 1e-6);
        // Produit sur un bloc et choix du plus grand bloc au-dessus d'un seuil.
        let dec = Decorrelated {
            l: DMatrix::identity(4, 4),
            d: vec![0.25, 0.04, 0.01, 0.0025],
            z: DMatrix::identity(4, 4),
            zhat: DVector::zeros(4),
        };
        let p: Vec<f64> = (0..4).map(|i| dec.success_rate(i)).collect();
        assert!(p.windows(2).all(|w| w[0] <= w[1]), "{p:?}");
        assert_eq!(dec.partial_start(0.999), Some(2), "{p:?}");
        assert_eq!(dec.partial_start(0.98), Some(1), "{p:?}");
        assert_eq!(dec.partial_start(0.5), Some(0));
        assert_eq!(dec.partial_start(1.0 - 1e-300), None);
    }

    /// Une recherche interrompue est signalée, et `lambda` refuse de répondre.
    #[test]
    fn recherche_interrompue_signalee() {
        let mut rng = StdRng::seed_from_u64(7);
        let n = 12;
        let b = DMatrix::from_fn(n, n, |_, _| rng.gen_range(-1.0..1.0));
        let q = &b * b.transpose() * 4.0 + DMatrix::identity(n, n) * 0.5;
        let a = DVector::from_fn(n, |_, _| rng.gen_range(-5.0..5.0));
        // Trop peu d'itérations pour atteindre une feuille : aucun candidat.
        assert!(lambda_with(&a, &q, 2, 3).is_none());
        // Des candidats trouvés mais l'ellipsoïde pas entièrement exploré : signalé.
        let partial = (12..400).find_map(|it| {
            lambda_with(&a, &q, 2, it).filter(|(c, _, complete)| c.len() == 2 && !complete)
        });
        assert!(
            partial.is_some(),
            "aucune limite ne donne une recherche partielle"
        );
        let (_, _, complete) = lambda_with(&a, &q, 2, MAX_SEARCH_ITER).unwrap();
        assert!(complete);
        assert!(lambda(&a, &q, 2).is_some());
    }

    /// Recherche sur un bloc [p, n) = moindres carrés entiers du problème marginal de ce bloc.
    #[test]
    fn bloc_decorrele_egal_au_probleme_marginal() {
        let mut rng = StdRng::seed_from_u64(11);
        for trial in 0..20 {
            let n = 4 + trial % 5;
            let b = DMatrix::from_fn(n, n, |_, _| rng.gen_range(-1.0..1.0));
            let q = &b * b.transpose() * 0.2 + DMatrix::identity(n, n) * 0.02;
            let a = DVector::from_fn(n, |_, _| rng.gen_range(-5.0..5.0));
            let dec = decorrelate(&a, &q).unwrap();
            let start = 1 + trial % (n - 2);
            let k = n - start;
            // Covariance marginale du bloc dans l'espace décorrélé : (Zᵀ Q Z)[b, b].
            let qz = dec.z.transpose() * &q * &dec.z;
            let qb = qz.view((start, start), (k, k)).clone_owned();
            let zb = dec.zhat.rows(start, k).clone_owned();
            let s = dec.search(start, 2, MAX_SEARCH_ITER);
            assert!(s.complete);
            let (c, d) = lambda(&zb, &qb, 2).unwrap();
            assert!((s.dists[0] - d[0]).abs() < 1e-6, "essai {trial}");
            assert_eq!(s.cands[0], c[0], "essai {trial}");
            // Les lignes de Zᵀ redonnent bien ẑ du bloc à partir de â.
            let g = dec.rows_of(start);
            assert!((g * &a - zb).norm() < 1e-9);
        }
    }
}

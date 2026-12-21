//! Ajustement réseau des positions de stations à partir de lignes de base (contrôle de
//! déformation) : quelle station a bougé, sachant que chaque ligne de base ne mesure que la
//! position d'une station *relativement* à la position déclarée d'une autre.
//!
//! Inconnues : le déplacement `u_i` (ECEF, m) de chaque station par rapport à sa position
//! déclarée. Observations :
//! - chaque ligne de base A → B donne `u_B − u_A = l_AB`, où `l_AB` est l'écart de la solution de
//!   B (calculée depuis la position déclarée de A) à la position déclarée de B ;
//! - chaque station porte une pseudo-observation « pas de déplacement » `u_i = 0`, d'écart-type
//!   `sigma_prior`.
//!
//! Les trois composantes sont indépendantes et partagent la même matrice normale (laplacien
//! pondéré du graphe + diagonale), résolue par gradient conjugué préconditionné (grands réseaux,
//! sans matrice dense). La pseudo-observation d'une station qui a bougé est ensuite repondérée
//! (méthode danoise : poids × exp(1 − (r/k)²) au-delà de k, plancher 10⁻⁴) : son déplacement
//! est absorbé par elle seule au lieu d'être réparti sur ses voisines.
//!
//! Identifiabilité : il faut au moins trois stations reliées. Dans une composante de deux stations
//! la ligne de base ne dit pas laquelle a bougé (déplacement partagé, `identifiable = false`).

use crate::models::V3;

/// Ligne de base mesurée : `u[to] − u[from] = l`.
#[derive(Debug, Clone)]
pub struct Link {
    pub from: usize,
    pub to: usize,
    /// Écart observé (ECEF, m).
    pub l: V3,
    /// Écart-type par composante (m).
    pub sigma: f64,
}

#[derive(Debug, Clone)]
pub struct NetworkConfig {
    /// Écart-type de la pseudo-observation « station immobile » (m).
    pub sigma_prior: f64,
    /// Écart-type minimal d'une ligne de base (m) : bruit et erreurs non modélisées.
    pub min_link_sigma: f64,
    /// Seuil des résidus normalisés au-delà duquel une pseudo-observation est repondérée.
    pub k: f64,
    pub max_iter: usize,
}

impl Default for NetworkConfig {
    fn default() -> Self {
        NetworkConfig {
            sigma_prior: 0.01,
            min_link_sigma: 0.003,
            k: 2.5,
            max_iter: 20,
        }
    }
}

#[derive(Debug, Clone)]
pub struct StationResult {
    /// Déplacement estimé (ECEF, m).
    pub u: V3,
    /// Poids final de la pseudo-observation, rapporté au poids initial (1 : jugée immobile ;
    /// proche de 0 : jugée déplacée).
    pub prior_weight: f64,
    pub n_links: usize,
    /// Taille de la composante connexe du réseau qui contient la station.
    pub component_size: usize,
    /// La station appartient à une composante d'au moins trois stations.
    pub identifiable: bool,
}

#[derive(Debug, Clone)]
pub struct NetworkResult {
    pub stations: Vec<StationResult>,
    /// Résidu normalisé de chaque ligne de base (norme 3D / sigma), dans l'ordre de `links`.
    pub link_residuals: Vec<f64>,
    pub iterations: usize,
}

/// Ajuste le réseau de `n` stations.
pub fn adjust(n: usize, links: &[Link], cfg: &NetworkConfig) -> NetworkResult {
    let links: Vec<Link> = links
        .iter()
        .filter(|l| l.from < n && l.to < n && l.from != l.to && l.l.iter().all(|v| v.is_finite()))
        .cloned()
        .collect();
    let w_link: Vec<f64> = links
        .iter()
        .map(|l| 1.0 / l.sigma.max(cfg.min_link_sigma).powi(2))
        .collect();
    let w0 = 1.0 / cfg.sigma_prior.powi(2);
    let mut w_prior = vec![w0; n];
    let mut n_links = vec![0usize; n];
    for l in &links {
        n_links[l.from] += 1;
        n_links[l.to] += 1;
    }
    let comp = components(n, &links);
    let mut comp_size = vec![0usize; n];
    for i in 0..n {
        comp_size[i] = comp.iter().filter(|&&c| c == comp[i]).count();
    }

    let mut u = vec![[0.0; 3]; n];
    let mut iterations = 0;
    for it in 0..cfg.max_iter {
        iterations = it + 1;
        // Second membre : Σ w l (signe selon l'extrémité), par composante.
        let mut new_u = vec![[0.0; 3]; n];
        for k in 0..3 {
            let mut b = vec![0.0; n];
            for (l, w) in links.iter().zip(&w_link) {
                b[l.to] += w * l.l[k];
                b[l.from] -= w * l.l[k];
            }
            let x0: Vec<f64> = u.iter().map(|v| v[k]).collect();
            let x = cg(n, &links, &w_link, &w_prior, &b, x0);
            for i in 0..n {
                new_u[i][k] = x[i];
            }
        }
        let change = new_u
            .iter()
            .zip(&u)
            .map(|(a, b)| norm(&sub(a, b)))
            .fold(0.0, f64::max);
        u = new_u;
        // Repondération des pseudo-observations (stations isolées : pas d'information).
        let mut changed = false;
        for i in 0..n {
            if n_links[i] == 0 || comp_size[i] < 3 {
                continue;
            }
            let r = norm(&u[i]) / cfg.sigma_prior;
            let w = w0
                * if r > cfg.k {
                    (1.0 - (r / cfg.k).powi(2)).exp().max(1e-4)
                } else {
                    1.0
                };
            if (w - w_prior[i]).abs() > 1e-6 * w0 {
                changed = true;
            }
            w_prior[i] = w;
        }
        if !changed && change < 1e-5 {
            break;
        }
    }
    let link_residuals = links
        .iter()
        .zip(&w_link)
        .map(|(l, w)| norm(&sub(&sub(&u[l.to], &u[l.from]), &l.l)) * w.sqrt())
        .collect();
    let stations = (0..n)
        .map(|i| StationResult {
            u: u[i],
            prior_weight: w_prior[i] / w0,
            n_links: n_links[i],
            component_size: comp_size[i],
            identifiable: comp_size[i] >= 3,
        })
        .collect();
    NetworkResult {
        stations,
        link_residuals,
        iterations,
    }
}

/// Produit matrice normale × x, sans former la matrice.
fn apply(n: usize, links: &[Link], w_link: &[f64], w_prior: &[f64], x: &[f64]) -> Vec<f64> {
    let mut y: Vec<f64> = (0..n).map(|i| w_prior[i] * x[i]).collect();
    for (l, w) in links.iter().zip(w_link) {
        let d = x[l.to] - x[l.from];
        y[l.to] += w * d;
        y[l.from] -= w * d;
    }
    y
}

/// Gradient conjugué préconditionné par la diagonale.
fn cg(
    n: usize,
    links: &[Link],
    w_link: &[f64],
    w_prior: &[f64],
    b: &[f64],
    mut x: Vec<f64>,
) -> Vec<f64> {
    let mut diag = w_prior.to_vec();
    for (l, w) in links.iter().zip(w_link) {
        diag[l.to] += w;
        diag[l.from] += w;
    }
    let ax = apply(n, links, w_link, w_prior, &x);
    let mut r: Vec<f64> = (0..n).map(|i| b[i] - ax[i]).collect();
    let mut z: Vec<f64> = (0..n).map(|i| r[i] / diag[i]).collect();
    let mut p = z.clone();
    let mut rz: f64 = (0..n).map(|i| r[i] * z[i]).sum();
    let bn: f64 = b.iter().map(|v| v * v).sum::<f64>().sqrt().max(1e-30);
    for _ in 0..(4 * n + 50) {
        if r.iter().map(|v| v * v).sum::<f64>().sqrt() < 1e-12 * bn {
            break;
        }
        let ap = apply(n, links, w_link, w_prior, &p);
        let pap: f64 = (0..n).map(|i| p[i] * ap[i]).sum();
        if pap <= 0.0 {
            break;
        }
        let alpha = rz / pap;
        for i in 0..n {
            x[i] += alpha * p[i];
            r[i] -= alpha * ap[i];
        }
        z = (0..n).map(|i| r[i] / diag[i]).collect();
        let rz_new: f64 = (0..n).map(|i| r[i] * z[i]).sum();
        let beta = rz_new / rz;
        rz = rz_new;
        for i in 0..n {
            p[i] = z[i] + beta * p[i];
        }
    }
    x
}

/// Composantes connexes (union-find).
fn components(n: usize, links: &[Link]) -> Vec<usize> {
    let mut parent: Vec<usize> = (0..n).collect();
    fn find(p: &mut [usize], i: usize) -> usize {
        let mut r = i;
        while p[r] != r {
            r = p[r];
        }
        let mut j = i;
        while p[j] != r {
            let next = p[j];
            p[j] = r;
            j = next;
        }
        r
    }
    for l in links {
        let (a, b) = (find(&mut parent, l.from), find(&mut parent, l.to));
        if a != b {
            parent[a] = b;
        }
    }
    (0..n).map(|i| find(&mut parent, i)).collect()
}

fn sub(a: &V3, b: &V3) -> V3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}

fn norm(a: &V3) -> f64 {
    (a[0] * a[0] + a[1] * a[1] + a[2] * a[2]).sqrt()
}

#[cfg(test)]
mod tests {
    use super::*;
    use rand::rngs::StdRng;
    use rand::{Rng, SeedableRng};

    /// Lignes de base mesurées d'après les déplacements vrais, avec bruit.
    fn measure(pairs: &[(usize, usize)], truth: &[V3], noise: f64, rng: &mut StdRng) -> Vec<Link> {
        pairs
            .iter()
            .map(|&(a, b)| Link {
                from: a,
                to: b,
                l: [0, 1, 2].map(|k| truth[b][k] - truth[a][k] + noise * rng.gen_range(-1.0..1.0)),
                sigma: 0.003,
            })
            .collect()
    }

    fn close(a: &V3, b: &V3, tol: f64) -> bool {
        norm(&sub(a, b)) < tol
    }

    #[test]
    fn triangle_station_deplacee() {
        let mut rng = StdRng::seed_from_u64(1);
        let mut truth = vec![[0.0; 3]; 3];
        truth[0] = [0.04, -0.03, 0.02];
        let links = measure(&[(0, 1), (0, 2), (1, 2), (2, 1)], &truth, 0.002, &mut rng);
        let r = adjust(3, &links, &NetworkConfig::default());
        for i in 0..3 {
            assert!(
                close(&r.stations[i].u, &truth[i], 0.005),
                "{i} : {:?}",
                r.stations[i]
            );
        }
        assert!(r.stations[0].prior_weight < 0.2 && r.stations[1].prior_weight > 0.9);
        assert!(r.stations.iter().all(|s| s.identifiable));
    }

    #[test]
    fn chaine_station_du_milieu() {
        let mut rng = StdRng::seed_from_u64(2);
        let mut truth = vec![[0.0; 3]; 3];
        truth[1] = [0.0, 0.0, -0.08];
        let links = measure(&[(0, 1), (2, 1)], &truth, 0.001, &mut rng);
        let r = adjust(3, &links, &NetworkConfig::default());
        assert!(
            close(&r.stations[1].u, &truth[1], 0.005),
            "{:?}",
            r.stations[1]
        );
        assert!(
            close(&r.stations[0].u, &[0.0; 3], 0.005) && close(&r.stations[2].u, &[0.0; 3], 0.005)
        );
    }

    #[test]
    fn grand_reseau_bruite() {
        // 60 stations sur une grille irrégulière, chacune reliée à ses deux plus proches voisines ;
        // une station a bougé de 3 cm.
        let mut rng = StdRng::seed_from_u64(3);
        let n = 60;
        let pos: Vec<(f64, f64)> = (0..n)
            .map(|_| (rng.gen_range(0.0..300.0), rng.gen_range(0.0..300.0)))
            .collect();
        let mut pairs = Vec::new();
        for i in 0..n {
            let mut d: Vec<(f64, usize)> = (0..n)
                .filter(|&j| j != i)
                .map(|j| ((pos[i].0 - pos[j].0).hypot(pos[i].1 - pos[j].1), j))
                .collect();
            d.sort_by(|a, b| a.0.total_cmp(&b.0));
            for &(_, j) in d.iter().take(2) {
                pairs.push((j, i));
            }
        }
        let mut truth = vec![[0.0; 3]; n];
        truth[17] = [0.02, 0.02, 0.01];
        let links = measure(&pairs, &truth, 0.002, &mut rng);
        let r = adjust(n, &links, &NetworkConfig::default());
        let moved: Vec<usize> = (0..n).filter(|&i| norm(&r.stations[i].u) > 0.015).collect();
        assert_eq!(
            moved,
            vec![17],
            "{:?}",
            moved
                .iter()
                .map(|&i| (i, r.stations[i].u))
                .collect::<Vec<_>>()
        );
        assert!(
            close(&r.stations[17].u, &truth[17], 0.006),
            "{:?}",
            r.stations[17]
        );
    }

    #[test]
    fn paire_isolee_non_identifiable() {
        let mut rng = StdRng::seed_from_u64(4);
        let truth = vec![[0.05, 0.0, 0.0], [0.0; 3]];
        let links = measure(&[(0, 1)], &truth, 0.0, &mut rng);
        let r = adjust(2, &links, &NetworkConfig::default());
        assert!(!r.stations[0].identifiable && !r.stations[1].identifiable);
        // Déplacement partagé par moitié, sans repondération.
        assert!(
            (r.stations[0].u[0] - 0.025).abs() < 0.002
                && (r.stations[1].u[0] + 0.025).abs() < 0.002
        );
    }

    #[test]
    fn reseau_immobile() {
        let mut rng = StdRng::seed_from_u64(5);
        let truth = vec![[0.0; 3]; 5];
        let links = measure(
            &[(0, 1), (1, 2), (2, 3), (3, 4), (4, 0), (0, 2)],
            &truth,
            0.003,
            &mut rng,
        );
        let r = adjust(5, &links, &NetworkConfig::default());
        assert!(r
            .stations
            .iter()
            .all(|s| norm(&s.u) < 0.004 && s.prior_weight > 0.99));
        assert!(r.link_residuals.iter().all(|&x| x < 3.0));
    }
}

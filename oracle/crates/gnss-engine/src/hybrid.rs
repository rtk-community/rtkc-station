//! Couplage RTK + PPP au niveau des positions.
//!
//! Reprise de la proposition (archive du 3/11, `bancs-raccord/hybrid_ci_lab.py` :
//! intersection de covariances, veto de cohérence, époques et générations strictes), complétée
//! pour remplir les cinq conditions d'acceptation de `docs/feuille-de-route-precision.md` § 3 :
//!
//! 1. **Repères.** Chaque branche déclare son repère ; tout est ramené au repère de sortie par
//!    [`frames`](crate::frames) avant la moindre comparaison (le PPP sort en ITRF2020 à l'époque de
//!    la mesure, une base Centipède est en ETRF2000 : près d'un mètre d'écart en 2026). Le banc de
//!    un agent exigeait seulement deux étiquettes identiques, sans transformation.
//! 2. **Points.** Chaque branche déclare le point physique de sa position (ARP, centre de phase L1,
//!    repère au sol). Une branche est déplacée au point de sortie par les excentrements fournis
//!    (PCO L1 de l'antenne réelle, hauteur d'antenne) ; sans eux, elle est écartée.
//! 3. **Époques.** Appariement à la même époque GPS (tolérance explicite), âge maximal, jamais
//!    d'extrapolation ; époques et générations strictement croissantes (pas de rejeu).
//! 4. **Pondération.** Covariances complètes ; test de cohérence χ² à 3 degrés sur l'écart
//!    entre les branches avant toute fusion ; puis intersection de covariances (Julier et Uhlmann,
//!    1997) au poids qui minimise la trace : l'estimation reste cohérente quelle que soit la
//!    corrélation, inconnue, des deux branches (même récepteur, mêmes multitrajets).
//! 5. **Convergence.** Une branche n'entre que solide : fixée, σh < 2 cm, σu < 5 cm ; ni fixation
//!    partielle ni PPP flottant (ce dernier seulement sur option explicite, s'il est convergé).
//!
//! La sortie ne prétend jamais à une fixation entière et ne rétroagit sur aucun des deux filtres.

use nalgebra::{Matrix3, Vector3};
use serde::Serialize;

use crate::frames::RefFrame;
use crate::lambda::chi2_quantile;
use crate::models::{Geodetic, V3};
use crate::time::Epoch;

/// Point physique auquel une position se rapporte.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
pub enum Point {
    /// Point de référence de l'antenne (ARP).
    Arp,
    /// Centre de phase L1 (convention ADVNULLANTENNA du réseau Centipède).
    ApcL1,
    /// Repère au sol.
    Marker,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
pub enum Kind {
    Rtk,
    Ppp,
}

/// Solution d'une branche, telle que son moteur la produit.
#[derive(Debug, Clone)]
pub struct Branch {
    pub kind: Kind,
    /// Époque GPS de la mesure.
    pub t: Epoch,
    /// Position ECEF (m), dans `frame`, au point `point`.
    pub pos: V3,
    /// Covariance ECEF (m²).
    pub cov: [[f64; 3]; 3],
    pub frame: RefFrame,
    pub point: Point,
    /// Ambiguïtés fixées.
    pub fixed: bool,
    /// Fixation d'un sous-ensemble seulement.
    pub partial: bool,
    /// Génération de la configuration (référence de la base, produits) ; ne recule jamais.
    pub generation: u64,
}

/// Excentrements du récepteur suivi, Est, Nord, Haut (m).
#[derive(Debug, Clone, Copy, Default)]
pub struct Offsets {
    /// Repère au sol → ARP (hauteur d'antenne, excentrement).
    pub arp_from_marker: V3,
    /// ARP → centre de phase L1 (PCO L1 de l'antenne réelle).
    pub pco_l1: V3,
}

impl Offsets {
    /// Position du point par rapport au repère au sol.
    fn of(&self, p: Point) -> V3 {
        match p {
            Point::Marker => [0.0; 3],
            Point::Arp => self.arp_from_marker,
            Point::ApcL1 => [
                self.arp_from_marker[0] + self.pco_l1[0],
                self.arp_from_marker[1] + self.pco_l1[1],
                self.arp_from_marker[2] + self.pco_l1[2],
            ],
        }
    }
}

/// Règles du couplage.
#[derive(Debug, Clone)]
pub struct Policy {
    /// Repère et point de la sortie.
    pub frame: RefFrame,
    pub point: Point,
    /// Écart maximal entre les époques des deux branches (s).
    pub epoch_tol_s: f64,
    /// Âge maximal d'une branche à l'instant du couplage (s).
    pub max_age_s: f64,
    /// Risque du test de cohérence (χ² à 3 degrés).
    pub alpha: f64,
    /// Écart-type ajouté par axe dans le test de cohérence (erreurs systématiques résiduelles, m).
    pub floor_m: f64,
    /// Seuils d'une branche solide.
    pub max_sigma_h: f64,
    pub max_sigma_u: f64,
    /// Admettre un PPP flottant convergé (non par défaut).
    pub ppp_float_ok: bool,
}

impl Default for Policy {
    fn default() -> Self {
        Policy {
            frame: RefFrame::Etrf2000,
            point: Point::Arp,
            epoch_tol_s: 0.05,
            max_age_s: 30.0,
            alpha: 1e-3,
            floor_m: 0.005,
            max_sigma_h: 0.02,
            max_sigma_u: 0.05,
            ppp_float_ok: false,
        }
    }
}

/// Raison pour laquelle une branche est écartée, ou le couplage refusé.
#[derive(Debug, Clone, PartialEq, Serialize)]
pub enum Refusal {
    NotFinite,
    NotPositiveDefinite,
    Future { ahead_s: f64 },
    TooOld { age_s: f64 },
    OldGeneration { got: u64, current: u64 },
    PartialFix,
    Float,
    NotSolid { sigma_h: f64, sigma_u: f64 },
    PointUnknown { from: Point, to: Point },
    EpochMismatch { dt_s: f64 },
    Reversed,
    NoBranch,
    Inconsistent { score: f64, threshold: f64 },
}

impl std::fmt::Display for Refusal {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Refusal::NotFinite => write!(f, "valeurs non finies"),
            Refusal::NotPositiveDefinite => write!(f, "covariance non définie positive"),
            Refusal::Future { ahead_s } => write!(f, "époque dans le futur ({ahead_s:.2} s)"),
            Refusal::TooOld { age_s } => write!(f, "trop ancienne ({age_s:.1} s)"),
            Refusal::OldGeneration { got, current } => {
                write!(f, "génération {got} dépassée (en cours : {current})")
            }
            Refusal::PartialFix => write!(f, "fixation partielle"),
            Refusal::Float => write!(f, "ambiguïtés flottantes"),
            Refusal::NotSolid { sigma_h, sigma_u } => write!(
                f,
                "pas encore solide (σh {:.1} cm, σu {:.1} cm)",
                sigma_h * 100.0,
                sigma_u * 100.0
            ),
            Refusal::PointUnknown { from, to } => {
                write!(f, "excentrements inconnus pour passer de {from:?} à {to:?}")
            }
            Refusal::EpochMismatch { dt_s } => write!(f, "époques différentes ({dt_s:.2} s)"),
            Refusal::Reversed => write!(f, "époque déjà produite ou antérieure"),
            Refusal::NoBranch => write!(f, "aucune branche admissible"),
            Refusal::Inconsistent { score, threshold } => {
                write!(f, "branches incohérentes (χ² {score:.1} > {threshold:.1})")
            }
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
pub enum Mode {
    Fused,
    RtkOnly,
    PppOnly,
}

/// Position couplée. Jamais présentée comme une fixation entière.
#[derive(Debug, Clone, Serialize)]
pub struct Output {
    pub t: Epoch,
    pub pos: V3,
    pub cov: [[f64; 3]; 3],
    pub frame: &'static str,
    pub point: Point,
    pub mode: Mode,
    /// Poids de la branche RTK dans l'intersection de covariances.
    pub omega_rtk: Option<f64>,
    /// χ² de l'écart entre les branches, et son seuil.
    pub score: Option<f64>,
    pub threshold: f64,
    /// Branches écartées à cette époque, et pourquoi.
    pub dropped: Vec<(Kind, Refusal)>,
}

/// Couplage d'une suite d'époques.
#[derive(Debug, Clone)]
pub struct Coupler {
    pub policy: Policy,
    last: Option<Epoch>,
    generation: u64,
}

fn m3(c: &[[f64; 3]; 3]) -> Matrix3<f64> {
    Matrix3::from_fn(|i, j| c[i][j])
}

fn arr(m: &Matrix3<f64>) -> [[f64; 3]; 3] {
    let mut out = [[0.0; 3]; 3];
    for i in 0..3 {
        for j in 0..3 {
            out[i][j] = 0.5 * (m[(i, j)] + m[(j, i)]);
        }
    }
    out
}

fn v3(p: &V3) -> Vector3<f64> {
    Vector3::new(p[0], p[1], p[2])
}

/// Écarts-types horizontal et vertical d'une covariance ECEF, au point `p`.
pub fn sigma_hu(p: &V3, cov: &[[f64; 3]; 3]) -> (f64, f64) {
    let g = Geodetic::from_ecef(p);
    let (e, n, u) = g.enu_axes();
    let c = m3(cov);
    let q = |a: &V3| {
        let v = v3(a);
        (v.transpose() * c * v)[(0, 0)]
    };
    ((q(&e) + q(&n)).max(0.0).sqrt(), q(&u).max(0.0).sqrt())
}

/// Intersection de covariances au poids ω de `a` (et 1 − ω de `b`), centrée sur `a`.
fn intersect(
    a: &Vector3<f64>,
    ia: &Matrix3<f64>,
    b: &Vector3<f64>,
    ib: &Matrix3<f64>,
    w: f64,
) -> Option<(Vector3<f64>, Matrix3<f64>)> {
    let p = (ia * w + ib * (1.0 - w)).try_inverse()?;
    let x = a + p * (ib * (b - a)) * (1.0 - w);
    Some((x, p))
}

impl Coupler {
    pub fn new(policy: Policy) -> Self {
        Coupler {
            policy,
            last: None,
            generation: 0,
        }
    }

    /// Admet une branche : contrôles, puis passage au repère et au point de sortie.
    fn admit(&self, now: Epoch, b: &Branch, off: Option<&Offsets>) -> Result<Branch, Refusal> {
        let p = &self.policy;
        // L'époque aussi : une fraction NaN rendrait fausses toutes les comparaisons d'âge et
        // d'ordre qui suivent (la branche passerait, et `last` deviendrait NaN pour de bon).
        if b.pos
            .iter()
            .chain(b.cov.iter().flatten())
            .chain([&b.t.frac, &now.frac])
            .any(|v| !v.is_finite())
        {
            return Err(Refusal::NotFinite);
        }
        if m3(&b.cov).cholesky().is_none() {
            return Err(Refusal::NotPositiveDefinite);
        }
        if b.generation < self.generation {
            return Err(Refusal::OldGeneration {
                got: b.generation,
                current: self.generation,
            });
        }
        let age = now.diff(b.t);
        if age < -p.epoch_tol_s {
            return Err(Refusal::Future { ahead_s: -age });
        }
        if age > p.max_age_s {
            return Err(Refusal::TooOld { age_s: age });
        }
        if b.partial {
            return Err(Refusal::PartialFix);
        }
        if !b.fixed && !(b.kind == Kind::Ppp && p.ppp_float_ok) {
            return Err(Refusal::Float);
        }
        let (sh, su) = sigma_hu(&b.pos, &b.cov);
        if sh >= p.max_sigma_h || su >= p.max_sigma_u {
            return Err(Refusal::NotSolid {
                sigma_h: sh,
                sigma_u: su,
            });
        }
        // Repère : passage par ITRF2020 à l'époque de la mesure. La transformation est une
        // similitude de l'ordre de 1e-7 : la covariance n'en est pas changée.
        let itrf = b.frame.to_itrf2020(&b.pos, b.t);
        let mut pos = p.frame.from_itrf2020(&itrf, b.t);
        // Point : déplacement le long des axes locaux.
        if b.point != p.point {
            let off = off.ok_or(Refusal::PointUnknown {
                from: b.point,
                to: p.point,
            })?;
            let (from, to) = (off.of(b.point), off.of(p.point));
            let d = [to[0] - from[0], to[1] - from[1], to[2] - from[2]];
            let shift = Geodetic::from_ecef(&pos).from_enu(&d);
            for i in 0..3 {
                pos[i] += shift[i];
            }
        }
        Ok(Branch {
            pos,
            frame: p.frame,
            point: p.point,
            ..b.clone()
        })
    }

    /// Une époque de couplage, à l'instant `now` (temps GPS). `offsets` : excentrements du
    /// récepteur suivi, nécessaires seulement si une branche n'est pas au point de sortie.
    pub fn step(
        &mut self,
        now: Epoch,
        rtk: Option<&Branch>,
        ppp: Option<&Branch>,
        offsets: Option<&Offsets>,
    ) -> Result<Output, Refusal> {
        let threshold = chi2_quantile(3, 1.0 - self.policy.alpha);
        let mut dropped = Vec::new();
        let mut take = |b: Option<&Branch>, kind: Kind| -> Option<Branch> {
            let b = b?;
            debug_assert_eq!(b.kind, kind);
            match self.admit(now, b, offsets) {
                Ok(x) => Some(x),
                Err(e) => {
                    dropped.push((kind, e));
                    None
                }
            }
        };
        let r = take(rtk, Kind::Rtk);
        let mut q = take(ppp, Kind::Ppp);
        // Même époque, sans extrapolation : le RTK (plus précis, sans latence de produits) prime.
        if let (Some(a), Some(b)) = (&r, &q) {
            let dt = b.t.diff(a.t);
            if dt.abs() > self.policy.epoch_tol_s {
                dropped.push((Kind::Ppp, Refusal::EpochMismatch { dt_s: dt }));
                q = None;
            }
        }
        let t = match (&r, &q) {
            (Some(a), _) => a.t,
            (None, Some(b)) => b.t,
            (None, None) => {
                return Err(dropped
                    .into_iter()
                    .map(|(_, e)| e)
                    .next()
                    .unwrap_or(Refusal::NoBranch))
            }
        };
        if let Some(last) = self.last {
            if t.diff(last) <= 0.0 {
                return Err(Refusal::Reversed);
            }
        }
        let generation = r
            .iter()
            .chain(q.iter())
            .map(|b| b.generation)
            .max()
            .unwrap_or(self.generation);
        let out = match (r, q) {
            (Some(a), Some(b)) => {
                let (pa, pb) = (m3(&a.cov), m3(&b.cov));
                let (xa, xb) = (v3(&a.pos), v3(&b.pos));
                let d = xb - xa;
                let f = self.policy.floor_m.powi(2);
                let s = (pa + pb + Matrix3::identity() * f)
                    .try_inverse()
                    .ok_or(Refusal::NotPositiveDefinite)?;
                let score = (d.transpose() * s * d)[(0, 0)];
                if score > threshold {
                    return Err(Refusal::Inconsistent { score, threshold });
                }
                let ia = pa.try_inverse().ok_or(Refusal::NotPositiveDefinite)?;
                let ib = pb.try_inverse().ok_or(Refusal::NotPositiveDefinite)?;
                // Poids qui minimise la trace (fonction convexe de ω) : section dorée.
                let tr =
                    |w: f64| intersect(&xa, &ia, &xb, &ib, w).map_or(f64::MAX, |(_, p)| p.trace());
                let g = 0.5 * (5f64.sqrt() - 1.0);
                let (mut lo, mut hi) = (0.0f64, 1.0f64);
                for _ in 0..60 {
                    let (c1, c2) = (hi - g * (hi - lo), lo + g * (hi - lo));
                    if tr(c1) <= tr(c2) {
                        hi = c2;
                    } else {
                        lo = c1;
                    }
                }
                let w = 0.5 * (lo + hi);
                let (x, p) =
                    intersect(&xa, &ia, &xb, &ib, w).ok_or(Refusal::NotPositiveDefinite)?;
                Output {
                    t,
                    pos: [x[0], x[1], x[2]],
                    cov: arr(&p),
                    frame: self.policy.frame.name(),
                    point: self.policy.point,
                    mode: Mode::Fused,
                    omega_rtk: Some(w),
                    score: Some(score),
                    threshold,
                    dropped,
                }
            }
            (Some(one), None) | (None, Some(one)) => Output {
                t,
                pos: one.pos,
                cov: one.cov,
                frame: self.policy.frame.name(),
                point: self.policy.point,
                mode: if one.kind == Kind::Rtk {
                    Mode::RtkOnly
                } else {
                    Mode::PppOnly
                },
                omega_rtk: None,
                score: None,
                threshold,
                dropped,
            },
            (None, None) => unreachable!(),
        };
        self.last = Some(t);
        self.generation = generation;
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::frames::decimal_year;
    use crate::frames::itrf2020_to_etrf2000;

    /// Point vrai : ARP d'une base dans le Sud-Est de la France, ITRF2020.
    const VRAI_ITRF: V3 = [4_597_000.0, 403_000.0, 4_381_000.0];

    fn t(s: i64) -> Epoch {
        Epoch::from_gps(2441, 300_000.0 + s as f64)
    }

    fn cov_enu(p: &V3, se: f64, sn: f64, su: f64) -> [[f64; 3]; 3] {
        let g = Geodetic::from_ecef(p);
        let (e, n, u) = g.enu_axes();
        let mut c = [[0.0; 3]; 3];
        for i in 0..3 {
            for j in 0..3 {
                c[i][j] = se * se * e[i] * e[j] + sn * sn * n[i] * n[j] + su * su * u[i] * u[j];
            }
        }
        c
    }

    fn deplace(p: &V3, enu: V3) -> V3 {
        let d = Geodetic::from_ecef(p).from_enu(&enu);
        [p[0] + d[0], p[1] + d[1], p[2] + d[2]]
    }

    fn dist(a: &V3, b: &V3) -> f64 {
        ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)).sqrt()
    }

    /// Époque de branche non finie : refusée comme les positions non finies (avant : la branche
    /// passait tous les contrôles d'âge et d'ordre, et bloquait l'ordre des époques suivantes).
    #[test]
    fn epoque_non_finie_refusee() {
        let mut c = Coupler::new(Policy::default());
        let mut b = rtk(10, [0.0; 3]);
        b.t.frac = f64::NAN;
        assert_eq!(
            c.step(t(10), Some(&b), None, None).unwrap_err(),
            Refusal::NotFinite
        );
        // La suite fonctionne normalement.
        let ok = rtk(11, [0.0; 3]);
        assert_eq!(
            c.step(t(11), Some(&ok), None, None).unwrap().mode,
            Mode::RtkOnly
        );
    }

    /// RTK en ETRF2000 au point vrai, à quelques mm près.
    fn rtk(s: i64, err: V3) -> Branch {
        let vrai = itrf2020_to_etrf2000(&VRAI_ITRF, decimal_year(t(s)));
        let pos = deplace(&vrai, err);
        Branch {
            kind: Kind::Rtk,
            t: t(s),
            pos,
            cov: cov_enu(&pos, 0.006, 0.006, 0.012),
            frame: RefFrame::Etrf2000,
            point: Point::Arp,
            fixed: true,
            partial: false,
            generation: 1,
        }
    }

    /// PPP fixé en ITRF2020 (époque de la mesure).
    fn ppp(s: i64, err: V3) -> Branch {
        let pos = deplace(&VRAI_ITRF, err);
        Branch {
            kind: Kind::Ppp,
            t: t(s),
            pos,
            cov: cov_enu(&pos, 0.009, 0.009, 0.02),
            frame: RefFrame::Itrf2020,
            point: Point::Arp,
            fixed: true,
            partial: false,
            generation: 1,
        }
    }

    fn vrai_etrf(s: i64) -> V3 {
        itrf2020_to_etrf2000(&VRAI_ITRF, decimal_year(t(s)))
    }

    #[test]
    fn base_etrf2000_et_ppp_itrf2020_fusion_a_moins_d_un_centimetre() {
        // Condition d'acceptation : base déclarée en ETRF2000, PPP en ITRF2020, écart final < 1 cm.
        let mut c = Coupler::new(Policy::default());
        let o = c
            .step(
                t(0),
                Some(&rtk(0, [0.003, -0.002, 0.005])),
                Some(&ppp(0, [-0.004, 0.006, -0.01])),
                None,
            )
            .unwrap();
        assert_eq!(o.mode, Mode::Fused);
        assert!(
            dist(&o.pos, &vrai_etrf(0)) < 0.01,
            "{}",
            dist(&o.pos, &vrai_etrf(0))
        );
        let w = o.omega_rtk.unwrap();
        assert!((0.0..=1.0).contains(&w));
        // La fusion n'est jamais moins précise que la meilleure branche.
        let tr = |c: &[[f64; 3]; 3]| c[0][0] + c[1][1] + c[2][2];
        assert!(tr(&o.cov) <= tr(&rtk(0, [0.0; 3]).cov) + 1e-12);
        assert!(o.score.unwrap() < o.threshold);
    }

    #[test]
    fn sans_transformation_l_ecart_de_repere_serait_refuse() {
        // Le même PPP étiqueté à tort ETRF2000 : ≈ 90 cm d'écart, refus par le test de cohérence.
        let mut c = Coupler::new(Policy::default());
        let mut p = ppp(0, [0.0; 3]);
        p.frame = RefFrame::Etrf2000;
        let e = c
            .step(t(0), Some(&rtk(0, [0.0; 3])), Some(&p), None)
            .unwrap_err();
        assert!(matches!(e, Refusal::Inconsistent { .. }), "{e:?}");
    }

    #[test]
    fn centre_de_phase_l1_ramene_a_l_arp() {
        // RTK au centre de phase L1 (base ADVNULLANTENNA), PPP à l'ARP : PCO L1 de 6,4 cm en haut.
        let off = Offsets {
            arp_from_marker: [0.0, 0.0, 1.5],
            pco_l1: [0.001, -0.0005, 0.064],
        };
        let mut r = rtk(0, [0.0; 3]);
        r.pos = deplace(&r.pos, off.pco_l1);
        r.point = Point::ApcL1;
        let mut c = Coupler::new(Policy::default());
        let o = c
            .step(t(0), Some(&r), Some(&ppp(0, [0.0; 3])), Some(&off))
            .unwrap();
        assert_eq!(o.mode, Mode::Fused);
        assert!(dist(&o.pos, &vrai_etrf(0)) < 0.002);
        // Sans excentrements : la branche RTK est écartée, pas déplacée au hasard.
        let mut c = Coupler::new(Policy::default());
        let o = c
            .step(t(0), Some(&r), Some(&ppp(0, [0.0; 3])), None)
            .unwrap();
        assert_eq!(o.mode, Mode::PppOnly);
        assert!(matches!(
            o.dropped[0],
            (Kind::Rtk, Refusal::PointUnknown { .. })
        ));
        // Sortie au repère au sol : 1,5 m sous l'ARP.
        let mut c = Coupler::new(Policy {
            point: Point::Marker,
            ..Policy::default()
        });
        let o = c.step(t(0), Some(&r), None, Some(&off)).unwrap();
        assert!(dist(&o.pos, &deplace(&vrai_etrf(0), [0.0, 0.0, -1.5])) < 1e-6);
    }

    #[test]
    fn coupures_et_branches_seules() {
        let mut c = Coupler::new(Policy::default());
        assert_eq!(
            c.step(t(0), Some(&rtk(0, [0.0; 3])), None, None)
                .unwrap()
                .mode,
            Mode::RtkOnly
        );
        assert_eq!(
            c.step(t(1), None, Some(&ppp(1, [0.0; 3])), None)
                .unwrap()
                .mode,
            Mode::PppOnly
        );
        assert_eq!(
            c.step(t(2), None, None, None).unwrap_err(),
            Refusal::NoBranch
        );
        assert_eq!(
            c.step(t(3), Some(&rtk(3, [0.0; 3])), Some(&ppp(3, [0.0; 3])), None)
                .unwrap()
                .mode,
            Mode::Fused
        );
    }

    #[test]
    fn ppp_ancien_ou_decale_n_est_pas_extrapole() {
        let mut c = Coupler::new(Policy::default());
        // PPP d'une époque antérieure : écarté, le RTK sort seul.
        let o = c
            .step(t(5), Some(&rtk(5, [0.0; 3])), Some(&ppp(4, [0.0; 3])), None)
            .unwrap();
        assert_eq!(o.mode, Mode::RtkOnly);
        assert!(matches!(
            o.dropped[0],
            (Kind::Ppp, Refusal::EpochMismatch { .. })
        ));
        // PPP trop vieux à l'instant du couplage (produits SSR en retard).
        let o = c.step(t(100), None, Some(&ppp(60, [0.0; 3])), None);
        assert!(matches!(o, Err(Refusal::TooOld { .. })), "{o:?}");
        // Époque dans le futur.
        let o = c.step(t(101), Some(&rtk(110, [0.0; 3])), None, None);
        assert!(matches!(o, Err(Refusal::Future { .. })));
    }

    #[test]
    fn ni_rejeu_ni_generation_perimee() {
        let mut c = Coupler::new(Policy::default());
        c.step(t(10), Some(&rtk(10, [0.0; 3])), None, None).unwrap();
        assert_eq!(
            c.step(t(10), Some(&rtk(10, [0.0; 3])), None, None)
                .unwrap_err(),
            Refusal::Reversed
        );
        assert_eq!(
            c.step(t(11), Some(&rtk(9, [0.0; 3])), None, None)
                .unwrap_err(),
            Refusal::Reversed
        );
        let mut r = rtk(12, [0.0; 3]);
        r.generation = 2;
        c.step(t(12), Some(&r), None, None).unwrap();
        let o = c.step(t(13), Some(&rtk(13, [0.0; 3])), None, None);
        assert!(
            matches!(o, Err(Refusal::OldGeneration { got: 1, current: 2 })),
            "{o:?}"
        );
    }

    #[test]
    fn seules_les_branches_solides_entrent() {
        let mut c = Coupler::new(Policy::default());
        let mut r = rtk(0, [0.0; 3]);
        r.partial = true;
        let o = c
            .step(t(0), Some(&r), Some(&ppp(0, [0.0; 3])), None)
            .unwrap();
        assert_eq!(o.mode, Mode::PppOnly);
        assert_eq!(o.dropped, vec![(Kind::Rtk, Refusal::PartialFix)]);
        let mut p = ppp(1, [0.0; 3]);
        p.fixed = false;
        let o = c
            .step(t(1), Some(&rtk(1, [0.0; 3])), Some(&p), None)
            .unwrap();
        assert_eq!(o.dropped, vec![(Kind::Ppp, Refusal::Float)]);
        // PPP flottant convergé admis seulement sur option ; non convergé, jamais.
        let mut c2 = Coupler::new(Policy {
            ppp_float_ok: true,
            ..Policy::default()
        });
        assert_eq!(
            c2.step(t(1), Some(&rtk(1, [0.0; 3])), Some(&p), None)
                .unwrap()
                .mode,
            Mode::Fused
        );
        p.t = t(2);
        p.cov = cov_enu(&p.pos, 0.05, 0.05, 0.1);
        let o = c2
            .step(t(2), Some(&rtk(2, [0.0; 3])), Some(&p), None)
            .unwrap();
        assert!(matches!(
            o.dropped[0],
            (Kind::Ppp, Refusal::NotSolid { .. })
        ));
    }

    #[test]
    fn fausse_fixation_rtk_refusee() {
        // RTK fixé sur un mauvais entier : 10 cm d'erreur en hauteur pour σu = 1,2 cm.
        let mut c = Coupler::new(Policy::default());
        let e = c
            .step(
                t(0),
                Some(&rtk(0, [0.0, 0.0, 0.10])),
                Some(&ppp(0, [0.0; 3])),
                None,
            )
            .unwrap_err();
        assert!(matches!(e, Refusal::Inconsistent { .. }), "{e:?}");
        // Le refus ne consomme pas l'époque : un couplage ultérieur reste possible.
        assert!(c
            .step(t(1), Some(&rtk(1, [0.0; 3])), Some(&ppp(1, [0.0; 3])), None)
            .is_ok());
    }

    #[test]
    fn intersection_coherente_avec_erreurs_correlees() {
        // Deux branches dont les erreurs sont fortement corrélées (même récepteur) : la covariance
        // de l'intersection couvre l'erreur réelle, contrairement à la fusion « indépendante ».
        let mut rng = 12345u64;
        let mut gauss = || {
            // Box-Muller sur un générateur congruentiel : déterministe, sans dépendance.
            let mut u = || {
                rng = rng
                    .wrapping_mul(6364136223846793005)
                    .wrapping_add(1442695040888963407);
                ((rng >> 11) as f64 + 0.5) / (1u64 << 53) as f64
            };
            let (a, b) = (u(), u());
            (-2.0 * a.ln()).sqrt() * (2.0 * std::f64::consts::PI * b).cos()
        };
        let (mut chi_ci, mut chi_naif, n) = (0.0, 0.0, 2000);
        for k in 0..n {
            let commun = [gauss() * 0.006, gauss() * 0.006, gauss() * 0.012];
            let er = [
                commun[0] + gauss() * 0.001,
                commun[1] + gauss() * 0.001,
                commun[2] + gauss() * 0.002,
            ];
            let ep = [
                commun[0] + gauss() * 0.006,
                commun[1] + gauss() * 0.006,
                commun[2] + gauss() * 0.014,
            ];
            let (r, p) = (rtk(k, er), ppp(k, ep));
            let mut c = Coupler::new(Policy::default());
            let o = c.step(t(k), Some(&r), Some(&p), None).unwrap();
            let v = vrai_etrf(k);
            let d = Vector3::new(o.pos[0] - v[0], o.pos[1] - v[1], o.pos[2] - v[2]);
            chi_ci += (d.transpose() * m3(&o.cov).try_inverse().unwrap() * d)[(0, 0)];
            // Fusion « indépendante » (somme des informations) pour comparaison.
            let pp = c.admit(t(k), &p, None).unwrap();
            let (ia, ib) = (
                m3(&r.cov).try_inverse().unwrap(),
                m3(&pp.cov).try_inverse().unwrap(),
            );
            let pn = (ia + ib).try_inverse().unwrap();
            let xn = pn * (ia * v3(&r.pos) + ib * v3(&pp.pos));
            let dn = xn - v3(&v);
            chi_naif += (dn.transpose() * (ia + ib) * dn)[(0, 0)];
        }
        // χ² moyen ≤ 3 : la covariance annoncée par l'intersection n'est pas optimiste ; celle de
        // la fusion indépendante l'est nettement.
        assert!(chi_ci / n as f64 <= 3.3, "{}", chi_ci / n as f64);
        assert!(chi_naif / n as f64 > 4.0, "{}", chi_naif / n as f64);
    }
}

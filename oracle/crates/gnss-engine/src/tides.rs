//! Déplacements de marée de la station (IERS Conventions 2010, chapitre 7), au millimètre :
//!
//! - **marée terrestre solide** (§ 7.1.1) : étape 1 complète (degrés 2 et 3 en phase avec
//!   h2/l2 dépendant de la latitude, termes hors phase diurnes et semi-diurnes, contributions
//!   l⁽¹⁾) et étape 2 (corrections dépendant de la fréquence : bande diurne, table 7.3a, et
//!   longues périodes, table 7.3b). Même découpage que la routine de référence de l'IERS
//!   (DEHANTTIDEINEL), réécrit ici à partir des Conventions ;
//! - **marée polaire** (§ 7.1.4) avec le pôle moyen séculaire (mise à jour 2018) ;
//! - **surcharge océanique** (§ 7.1.2) à partir d'un fichier BLQ (11 ondes), arguments
//!   astronomiques par nombres de Doodson et corrections nodales (f, u).
//!
//! **Marée permanente.** Le déplacement calculé ici contient la partie permanente (moyenne
//! temporelle non nulle du degré 2) avec les nombres de Love nominaux. Le retrancher de la
//! position instantanée donne donc une position « conventionnellement sans marée »
//! (*conventional tide-free*), qui est la convention de l'ITRF, des produits IGS et des
//! coordonnées de référence utilisées par le hub (ITRF2020, ETRF2000). Il ne faut donc PAS
//! réintroduire la marée permanente (éq. 7.14) : [`permanent_tide_enu`] n'est fourni que pour
//! passer, sur demande, à une position « marée moyenne », et n'est appelé nulle part ailleurs.
//!
//! Limite connue : les positions du Soleil et de la Lune viennent de
//! [`crate::models::sun_moon_ecef`] (≈ 0,3° pour la Lune), ce qui laisse jusqu'à ≈ 1 à 2 mm
//! d'erreur sur la marée solide, quel que soit le soin apporté aux formules ci-dessous.

use crate::models::{add, norm, sun_moon_ecef, Geodetic, V3};
use crate::time::Epoch;
use serde::{Deserialize, Serialize};

/// Rayon équatorial de la Terre des Conventions IERS (m).
pub const RE_IERS: f64 = 6_378_136.6;
/// Rapports de masse Soleil/Terre et Lune/Terre (IERS 2010, table 1.1 et DE421).
const RAPPORT_SOLEIL: f64 = 332_946.048_2;
const RAPPORT_LUNE: f64 = 0.012_300_037_1;

// Nombres de Love et de Shida nominaux (IERS 2010, table 7.2).
const H2_0: f64 = 0.6078;
const L2_0: f64 = 0.0847;
const H3: f64 = 0.292;
const L3: f64 = 0.015;

/// Repère local géocentrique de la station (les formules de l'IERS sont en latitude
/// géocentrique) : sinus et cosinus de la latitude et de la longitude.
#[derive(Debug, Clone, Copy)]
struct Local {
    sin_phi: f64,
    cos_phi: f64,
    sin_la: f64,
    cos_la: f64,
}

impl Local {
    /// `None` au centre de la Terre ou pour une position non finie. Au pôle, la longitude
    /// n'est pas définie : on prend 0, le déplacement reste continu.
    fn new(station: &V3) -> Option<(Self, f64)> {
        let r = norm(station);
        if !r.is_finite() || r < 1.0 {
            return None;
        }
        let rxy = station[0].hypot(station[1]);
        let (sin_la, cos_la) = if rxy < 1e-6 {
            (0.0, 1.0)
        } else {
            (station[1] / rxy, station[0] / rxy)
        };
        Some((
            Local {
                sin_phi: station[2] / r,
                cos_phi: rxy / r,
                sin_la,
                cos_la,
            },
            r,
        ))
    }

    /// Vecteur ECEF d'un déplacement (radial, est, nord).
    fn ecef(&self, dr: f64, de: f64, dn: f64) -> V3 {
        [
            dr * self.cos_la * self.cos_phi - de * self.sin_la - dn * self.sin_phi * self.cos_la,
            dr * self.sin_la * self.cos_phi + de * self.cos_la - dn * self.sin_phi * self.sin_la,
            dr * self.sin_phi + dn * self.cos_phi,
        ]
    }
}

/// Un astre : vecteur ECEF (m), distance, facteur d'échelle de degré 2 (m).
#[derive(Debug, Clone, Copy)]
struct Astre {
    x: V3,
    r: f64,
    fac2: f64,
}

impl Astre {
    fn new(x: &V3, rapport_masse: f64) -> Option<Self> {
        let r = norm(x);
        if !r.is_finite() || r < RE_IERS {
            return None;
        }
        Some(Astre {
            x: *x,
            r,
            fac2: rapport_masse * RE_IERS * (RE_IERS / r).powi(3),
        })
    }
}

/// Étape 1, termes en phase de degrés 2 et 3 (éq. 7.5 et 7.6), h2 et l2 fonction de la latitude
/// (éq. 7.2).
fn etape1_en_phase(station: &V3, r_sta: f64, loc: &Local, a: &Astre) -> V3 {
    let p2 = (3.0 * loc.sin_phi * loc.sin_phi - 1.0) / 2.0;
    let h2 = H2_0 - 0.0006 * p2;
    let l2 = L2_0 + 0.0002 * p2;
    // Cosinus de l'angle géocentrique station–astre.
    let c = (station[0] * a.x[0] + station[1] * a.x[1] + station[2] * a.x[2]) / (r_sta * a.r);
    let fac3 = a.fac2 * (RE_IERS / a.r);
    // Coefficients sur le vecteur unitaire de la station (p) et sur celui de l'astre (x).
    let p2c = 3.0 * (h2 / 2.0 - l2) * c * c - h2 / 2.0;
    let x2c = 3.0 * l2 * c;
    let p3c = 2.5 * (H3 - 3.0 * L3) * c.powi(3) + 1.5 * (L3 - H3) * c;
    let x3c = 1.5 * L3 * (5.0 * c * c - 1.0);
    let mut d = [0.0; 3];
    for i in 0..3 {
        d[i] = a.fac2 * (x2c * a.x[i] / a.r + p2c * station[i] / r_sta)
            + fac3 * (x3c * a.x[i] / a.r + p3c * station[i] / r_sta);
    }
    d
}

/// Étape 1, termes hors phase (parties imaginaires de h et l dues à l'anélasticité du manteau,
/// éq. 7.10 et 7.11) : contributions (radial, est, nord) d'un astre, bandes diurne et
/// semi-diurne.
fn etape1_hors_phase(loc: &Local, a: &Astre) -> (f64, f64, f64) {
    let (x, y, z) = (a.x[0], a.x[1], a.x[2]);
    let k = a.fac2 / (a.r * a.r);
    let cos2phi = loc.cos_phi * loc.cos_phi - loc.sin_phi * loc.sin_phi;
    // Diurne : h_I = −0,0025, l_I = −0,0007.
    let (dhi, dli) = (-0.0025, -0.0007);
    let a_sin = x * loc.sin_la - y * loc.cos_la;
    let a_cos = x * loc.cos_la + y * loc.sin_la;
    let mut dr = -3.0 * dhi * loc.sin_phi * loc.cos_phi * k * z * a_sin;
    let mut dn = -3.0 * dli * cos2phi * k * z * a_sin;
    let mut de = -3.0 * dli * loc.sin_phi * k * z * a_cos;
    // Semi-diurne : h_I = −0,0022, l_I = −0,0007.
    let (dhi, dli) = (-0.0022, -0.0007);
    let cos2la = loc.cos_la * loc.cos_la - loc.sin_la * loc.sin_la;
    let sin2la = 2.0 * loc.cos_la * loc.sin_la;
    let b_sin = (x * x - y * y) * sin2la - 2.0 * x * y * cos2la;
    let b_cos = (x * x - y * y) * cos2la + 2.0 * x * y * sin2la;
    dr += -0.75 * dhi * loc.cos_phi * loc.cos_phi * k * b_sin;
    dn += 1.5 * dli * loc.sin_phi * loc.cos_phi * k * b_sin;
    de += -1.5 * dli * loc.cos_phi * k * b_cos;
    (dr, de, dn)
}

/// Étape 1, contribution de la dépendance en latitude l⁽¹⁾ (éq. 7.8 et 7.9) : (est, nord) d'un
/// astre, bandes diurne (l⁽¹⁾ = 0,0012) et semi-diurne (l⁽¹⁾ = 0,0024).
fn etape1_l1(loc: &Local, a: &Astre) -> (f64, f64) {
    let (x, y, z) = (a.x[0], a.x[1], a.x[2]);
    let k = a.fac2 / (a.r * a.r);
    let cos2phi = loc.cos_phi * loc.cos_phi - loc.sin_phi * loc.sin_phi;
    let l1 = 0.0012;
    let mut dn = -l1 * loc.sin_phi * loc.sin_phi * k * z * (x * loc.cos_la + y * loc.sin_la);
    let mut de = l1 * loc.sin_phi * cos2phi * k * z * (x * loc.sin_la - y * loc.cos_la);
    let l1 = 0.0024;
    let cos2la = loc.cos_la * loc.cos_la - loc.sin_la * loc.sin_la;
    let sin2la = 2.0 * loc.cos_la * loc.sin_la;
    let b_sin = (x * x - y * y) * sin2la - 2.0 * x * y * cos2la;
    let b_cos = (x * x - y * y) * cos2la + 2.0 * x * y * sin2la;
    dn += -l1 / 2.0 * loc.sin_phi * loc.cos_phi * k * b_cos;
    de += -l1 / 2.0 * loc.sin_phi * loc.sin_phi * loc.cos_phi * k * b_sin;
    (3.0 * de, 3.0 * dn)
}

/// Arguments fondamentaux des marées (degrés) : temps lunaire moyen τ, longitudes moyennes de
/// la Lune s, du Soleil h, du périgée lunaire p, opposé de la longitude du nœud N′ et
/// périhélie solaire ps (IERS 2010, § 7.1.1, expressions de la routine de référence).
#[derive(Debug, Clone, Copy)]
pub struct ArgumentsMaree {
    pub tau: f64,
    /// Longitude moyenne de la Lune telle que l'emploie l'étape 2 de la routine de référence
    /// (avec le terme de précession qu'elle y ajoute ; effet < 0,1 mm, conservé pour reproduire
    /// le cas d'essai publié).
    pub s: f64,
    /// Longitude moyenne de la Lune de la date (sans ce terme) : τ + s_date est le temps
    /// sidéral de Greenwich + 180°. C'est elle qui sert aux arguments de la surcharge océanique.
    pub s_date: f64,
    pub h: f64,
    pub p: f64,
    pub n_prime: f64,
    pub ps: f64,
}

impl ArgumentsMaree {
    /// `heure_ut` : heure UT du jour (0–24) ; `t` : siècles juliens TT depuis J2000.
    pub fn new(heure_ut: f64, t: f64) -> Self {
        let t2 = t * t;
        let t3 = t2 * t;
        let t4 = t3 * t;
        let s0 = 218.316_645_63 + 481_267.881_94 * t - 0.001_466_388_9 * t2 + 0.000_001_851_39 * t3;
        let tau = heure_ut * 15.0 + 280.460_618_4 + 36_000.770_053_6 * t + 0.000_387_93 * t2
            - 0.000_000_025_8 * t3
            - s0;
        let pr = 1.396_971_278 * t + 0.000_308_889 * t2 + 0.000_000_021 * t3 + 0.000_000_007 * t4;
        let s = s0 + pr;
        let h = 280.466_45 + 36_000.769_748_9 * t + 0.000_303_222_22 * t2 + 0.000_000_020 * t3
            - 0.000_000_006_54 * t4;
        let p = 83.353_243_12 + 4_069.013_635_25 * t - 0.010_321_722_22 * t2 - 0.000_012_499_1 * t3
            + 0.000_000_052_63 * t4;
        let n_prime =
            234.955_444_99 + 1_934.136_261_97 * t - 0.002_075_611_11 * t2 - 0.000_002_139_44 * t3
                + 0.000_000_016_50 * t4;
        let ps = 282.937_340_98 + 1.719_457_666_67 * t + 0.000_456_888_89 * t2
            - 0.000_000_017_78 * t3
            - 0.000_000_003_34 * t4;
        ArgumentsMaree {
            tau: tau.rem_euclid(360.0),
            s: s.rem_euclid(360.0),
            s_date: s0.rem_euclid(360.0),
            h: h.rem_euclid(360.0),
            p: p.rem_euclid(360.0),
            n_prime: n_prime.rem_euclid(360.0),
            ps: ps.rem_euclid(360.0),
        }
    }

    pub fn from_epoch(t: Epoch) -> Self {
        Self::new(heure_ut(t), t.julian_centuries_tt())
    }
}

/// Heure UT du jour (UT1 ≈ UTC : 0,9 s au plus, soit 0,004° sur les ondes diurnes).
fn heure_ut(t: Epoch) -> f64 {
    let (_, _, _, h, mi, s) = t.to_utc();
    f64::from(h) + f64::from(mi) / 60.0 + s / 3600.0
}

/// Table 7.3a (bande diurne) : multiplicateurs de (s, h, p, N′, ps) ajoutés à τ, puis
/// amplitudes en mm : radial en phase, radial hors phase, transverse en phase, transverse hors
/// phase.
const TABLE_DIURNE: [[f64; 9]; 31] = [
    [-3.0, 0.0, 2.0, 0.0, 0.0, -0.01, 0.0, 0.0, 0.0],
    [-3.0, 2.0, 0.0, 0.0, 0.0, -0.01, 0.0, 0.0, 0.0],
    [-2.0, 0.0, 1.0, -1.0, 0.0, -0.02, 0.0, 0.0, 0.0],
    [-2.0, 0.0, 1.0, 0.0, 0.0, -0.08, 0.0, -0.01, 0.01],
    [-2.0, 2.0, -1.0, 0.0, 0.0, -0.02, 0.0, 0.0, 0.0],
    [-1.0, 0.0, 0.0, -1.0, 0.0, -0.10, 0.0, 0.0, 0.0],
    [-1.0, 0.0, 0.0, 0.0, 0.0, -0.51, 0.0, -0.02, 0.03],
    [-1.0, 2.0, 0.0, 0.0, 0.0, 0.01, 0.0, 0.0, 0.0],
    [0.0, -2.0, 1.0, 0.0, 0.0, 0.01, 0.0, 0.0, 0.0],
    [0.0, 0.0, -1.0, 0.0, 0.0, 0.02, 0.0, 0.0, 0.0],
    [0.0, 0.0, 1.0, 0.0, 0.0, 0.06, 0.0, 0.0, 0.0],
    [0.0, 0.0, 1.0, 1.0, 0.0, 0.01, 0.0, 0.0, 0.0],
    [0.0, 2.0, -1.0, 0.0, 0.0, 0.01, 0.0, 0.0, 0.0],
    [1.0, -3.0, 0.0, 0.0, 1.0, -0.06, 0.0, 0.0, 0.0],
    [1.0, -2.0, 0.0, -1.0, 0.0, 0.01, 0.0, 0.0, 0.0],
    [1.0, -2.0, 0.0, 0.0, 0.0, -1.23, -0.07, 0.06, 0.01],
    [1.0, -1.0, 0.0, 0.0, -1.0, 0.02, 0.0, 0.0, 0.0],
    [1.0, -1.0, 0.0, 0.0, 1.0, 0.04, 0.0, 0.0, 0.0],
    [1.0, 0.0, 0.0, -1.0, 0.0, -0.22, 0.01, 0.01, 0.0],
    [1.0, 0.0, 0.0, 0.0, 0.0, 12.00, -0.80, -0.67, -0.03],
    [1.0, 0.0, 0.0, 1.0, 0.0, 1.73, -0.12, -0.10, 0.0],
    [1.0, 0.0, 0.0, 2.0, 0.0, -0.04, 0.0, 0.0, 0.0],
    [1.0, 1.0, 0.0, 0.0, -1.0, -0.50, -0.01, 0.03, 0.0],
    [1.0, 1.0, 0.0, 0.0, 1.0, 0.01, 0.0, 0.0, 0.0],
    [0.0, 1.0, 0.0, 1.0, -1.0, -0.01, 0.0, 0.0, 0.0],
    [1.0, 2.0, -2.0, 0.0, 0.0, -0.01, 0.0, 0.0, 0.0],
    [1.0, 2.0, 0.0, 0.0, 0.0, -0.11, 0.01, 0.01, 0.0],
    [2.0, -2.0, 1.0, 0.0, 0.0, -0.01, 0.0, 0.0, 0.0],
    [2.0, 0.0, -1.0, 0.0, 0.0, -0.02, 0.0, 0.0, 0.0],
    [3.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0],
    [3.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0],
];

/// Table 7.3b (longues périodes) : multiplicateurs de (s, h, p, N′, ps), puis amplitudes en
/// mm : radial en phase, nord en phase, radial hors phase, nord hors phase.
const TABLE_LONGUE: [[f64; 9]; 5] = [
    [0.0, 0.0, 0.0, 1.0, 0.0, 0.47, 0.23, 0.16, 0.07],
    [0.0, 2.0, 0.0, 0.0, 0.0, -0.20, -0.12, -0.11, -0.05],
    [1.0, 0.0, -1.0, 0.0, 0.0, -0.11, -0.08, -0.09, -0.04],
    [2.0, 0.0, 0.0, 0.0, 0.0, -0.13, -0.11, -0.15, -0.07],
    [2.0, 0.0, 0.0, 1.0, 0.0, -0.05, -0.05, -0.06, -0.03],
];

/// Étape 2, bande diurne (éq. 7.12) : (radial, est, nord) en mètres.
fn etape2_diurne(loc: &Local, arg: &ArgumentsMaree) -> (f64, f64, f64) {
    let la = loc.sin_la.atan2(loc.cos_la);
    let sin2phi = 2.0 * loc.sin_phi * loc.cos_phi;
    let cos2phi = loc.cos_phi * loc.cos_phi - loc.sin_phi * loc.sin_phi;
    let (mut dr, mut de, mut dn) = (0.0, 0.0, 0.0);
    for l in &TABLE_DIURNE {
        let theta = (arg.tau
            + l[0] * arg.s
            + l[1] * arg.h
            + l[2] * arg.p
            + l[3] * arg.n_prime
            + l[4] * arg.ps)
            .to_radians();
        let (s, c) = (theta + la).sin_cos();
        dr += sin2phi * (l[5] * s + l[6] * c);
        dn += cos2phi * (l[7] * s + l[8] * c);
        de += loc.sin_phi * (l[7] * c - l[8] * s);
    }
    (dr * 1e-3, de * 1e-3, dn * 1e-3)
}

/// Étape 2, longues périodes (éq. 7.13) : (radial, est, nord) en mètres.
fn etape2_longue(loc: &Local, arg: &ArgumentsMaree) -> (f64, f64, f64) {
    let p2 = (3.0 * loc.sin_phi * loc.sin_phi - 1.0) / 2.0;
    let sin2phi = 2.0 * loc.sin_phi * loc.cos_phi;
    let (mut dr, mut dn) = (0.0, 0.0);
    for l in &TABLE_LONGUE {
        let theta =
            (l[0] * arg.s + l[1] * arg.h + l[2] * arg.p + l[3] * arg.n_prime + l[4] * arg.ps)
                .to_radians();
        let (s, c) = theta.sin_cos();
        dr += p2 * (l[5] * c + l[7] * s);
        dn += sin2phi * (l[6] * c + l[8] * s);
    }
    (dr * 1e-3, 0.0, dn * 1e-3)
}

/// Marée terrestre solide complète (IERS 2010, § 7.1.1), ECEF (m), pour une station, le Soleil
/// et la Lune donnés en ECEF (m), l'heure UT du jour (0–24) et la date en siècles juliens TT
/// depuis J2000. Entrées non finies ou dégénérées : déplacement nul.
pub fn solid_tide_iers(station: &V3, sun: &V3, moon: &V3, heure_ut: f64, t_tt: f64) -> V3 {
    let Some((loc, r_sta)) = Local::new(station) else {
        return [0.0; 3];
    };
    let (Some(soleil), Some(lune)) = (
        Astre::new(sun, RAPPORT_SOLEIL),
        Astre::new(moon, RAPPORT_LUNE),
    ) else {
        return [0.0; 3];
    };
    if !heure_ut.is_finite() || !t_tt.is_finite() {
        return [0.0; 3];
    }
    let mut d = [0.0; 3];
    let (mut dr, mut de, mut dn) = (0.0, 0.0, 0.0);
    for a in [&soleil, &lune] {
        d = add(&d, &etape1_en_phase(station, r_sta, &loc, a));
        let (r, e, n) = etape1_hors_phase(&loc, a);
        let (e1, n1) = etape1_l1(&loc, a);
        dr += r;
        de += e + e1;
        dn += n + n1;
    }
    let arg = ArgumentsMaree::new(heure_ut, t_tt);
    for (r, e, n) in [etape2_diurne(&loc, &arg), etape2_longue(&loc, &arg)] {
        dr += r;
        de += e;
        dn += n;
    }
    add(&d, &loc.ecef(dr, de, dn))
}

/// Marée terrestre solide complète à l'instant `t` (éphémérides Soleil/Lune du moteur).
pub fn solid_tide(station: &V3, t: Epoch) -> V3 {
    let (sun, moon) = sun_moon_ecef(t);
    solid_tide_iers(station, &sun, &moon, heure_ut(t), t.julian_centuries_tt())
}

/// Partie permanente de la marée solide (éq. 7.14a–b), en Est, Nord, Haut (m), pour une
/// latitude géocentrique en radians. À AJOUTER à une position conventionnellement sans marée
/// pour obtenir une position « marée moyenne ». Non appliqué par le moteur (voir l'en-tête).
pub fn permanent_tide_enu(lat: f64) -> V3 {
    let (s, c) = lat.sin_cos();
    let p2 = (3.0 * s * s - 1.0) / 2.0;
    let up = (-0.1206 + 0.0001 * p2) * p2;
    let north = (-0.0252 - 0.0001 * p2) * 2.0 * s * c;
    [0.0, north, up]
}

// ---------------------------------------------------------------------------------------------
// Marée polaire

/// Pôle moyen séculaire (IERS 2010, mise à jour 2018 du § 7.1.4), en secondes d'arc, pour une
/// date en années décimales.
pub fn mean_pole_arcsec(annee: f64) -> (f64, f64) {
    let dt = annee - 2000.0;
    ((55.0 + 1.677 * dt) * 1e-3, (320.5 + 3.460 * dt) * 1e-3)
}

/// Année décimale d'une époque (pour le pôle moyen).
pub fn annee_decimale(t: Epoch) -> f64 {
    2000.0 + (t.mjd_utc() - 51_544.5) / 365.25
}

/// Marée polaire (éq. 7.26) en Est, Nord, Haut (m) : latitude et longitude en radians,
/// coordonnées du pôle (xp, yp) en secondes d'arc (EOP), date en années décimales.
/// Amplitude : jusqu'à ≈ 25 mm en hauteur et 7 mm en plan.
pub fn pole_tide_enu(lat: f64, lon: f64, xp: f64, yp: f64, annee: f64) -> V3 {
    if !(lat.is_finite() && lon.is_finite() && xp.is_finite() && yp.is_finite()) {
        return [0.0; 3];
    }
    let (xm, ym) = mean_pole_arcsec(annee);
    let m1 = xp - xm;
    let m2 = -(yp - ym);
    let (sl, cl) = lon.sin_cos();
    // Colatitude θ : sin 2θ = sin 2φ, cos 2θ = −cos 2φ, cos θ = sin φ.
    let up = -33.0 * (2.0 * lat).sin() * (m1 * cl + m2 * sl);
    let south = 9.0 * (2.0 * lat).cos() * (m1 * cl + m2 * sl);
    let east = 9.0 * lat.sin() * (m1 * sl - m2 * cl);
    [east * 1e-3, -south * 1e-3, up * 1e-3]
}

// ---------------------------------------------------------------------------------------------
// Surcharge océanique (BLQ)

/// Les 11 ondes d'un fichier BLQ, dans l'ordre des colonnes.
pub const ONDES_BLQ: [&str; 11] = [
    "M2", "S2", "N2", "K2", "K1", "O1", "P1", "Q1", "MF", "MM", "SSA",
];

/// Argument de chaque onde : multiplicateurs de (τ, s, h, p) et phase additionnelle en degrés
/// (convention de Doodson/Cartwright : +90° pour K1, −90° pour O1, P1, Q1).
const DOODSON_BLQ: [([f64; 4], f64); 11] = [
    ([2.0, 0.0, 0.0, 0.0], 0.0),    // M2
    ([2.0, 2.0, -2.0, 0.0], 0.0),   // S2
    ([2.0, -1.0, 0.0, 1.0], 0.0),   // N2
    ([2.0, 2.0, 0.0, 0.0], 0.0),    // K2
    ([1.0, 1.0, 0.0, 0.0], 90.0),   // K1
    ([1.0, -1.0, 0.0, 0.0], -90.0), // O1
    ([1.0, 1.0, -2.0, 0.0], -90.0), // P1
    ([1.0, -2.0, 0.0, 1.0], -90.0), // Q1
    ([0.0, 2.0, 0.0, 0.0], 0.0),    // Mf
    ([0.0, 1.0, 0.0, -1.0], 0.0),   // Mm
    ([0.0, 0.0, 2.0, 0.0], 0.0),    // Ssa
];

/// Arguments astronomiques (radians) des 11 ondes à l'instant `t`, sans correction nodale
/// (équivalent de la routine ARG2 de l'IERS).
pub fn arguments_blq(t: Epoch) -> [f64; 11] {
    let a = ArgumentsMaree::from_epoch(t);
    let mut out = [0.0; 11];
    for (i, (m, ph)) in DOODSON_BLQ.iter().enumerate() {
        out[i] = (m[0] * a.tau + m[1] * a.s_date + m[2] * a.h + m[3] * a.p + ph)
            .rem_euclid(360.0)
            .to_radians();
    }
    out
}

/// Corrections nodales (f, u en radians) des 11 ondes pour la longitude N du nœud ascendant
/// lunaire (radians) : formules classiques de Doodson (cycle de 18,6 ans). S2, P1 et Ssa,
/// purement solaires, ne sont pas modulées ; N2 et Q1 suivent M2 et O1.
pub fn corrections_nodales(n: f64) -> [(f64, f64); 11] {
    let (s1, c1) = n.sin_cos();
    let (s2, c2) = (2.0 * n).sin_cos();
    let (s3, c3) = (3.0 * n).sin_cos();
    let d = |x: f64| x.to_radians();
    let m2 = (1.0004 - 0.0373 * c1 + 0.0002 * c2, d(-2.14 * s1));
    let k2 = (
        1.0241 + 0.2863 * c1 + 0.0083 * c2 - 0.0015 * c3,
        d(-17.74 * s1 + 0.68 * s2 - 0.04 * s3),
    );
    let k1 = (
        1.0060 + 0.1150 * c1 - 0.0088 * c2 + 0.0006 * c3,
        d(-8.86 * s1 + 0.68 * s2 - 0.07 * s3),
    );
    let o1 = (
        1.0089 + 0.1871 * c1 - 0.0147 * c2 + 0.0014 * c3,
        d(10.80 * s1 - 1.34 * s2 + 0.19 * s3),
    );
    let mf = (
        1.0429 + 0.4135 * c1 - 0.0040 * c2,
        d(-23.74 * s1 + 2.68 * s2 - 0.38 * s3),
    );
    let mm = (1.0000 - 0.1300 * c1 + 0.0013 * c2, 0.0);
    let un = (1.0, 0.0);
    [m2, un, m2, k2, k1, o1, un, o1, mf, mm, un]
}

/// Coefficients de surcharge océanique d'une station : amplitudes (m) et phases (degrés,
/// retard positif par rapport à Greenwich) des 11 ondes, pour les composantes radiale (vers le
/// haut), ouest et sud.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct OceanLoading {
    pub station: String,
    /// `amp[c][j]` : composante c (0 radial, 1 ouest, 2 sud), onde j.
    pub amp: [[f64; 11]; 3],
    pub phase_deg: [[f64; 11]; 3],
    /// Appliquer les corrections nodales (f, u). Sans elles (approche simplifiée courante,
    /// celle de RTKLIB), l'erreur atteint ≈ 1 à 2 mm sur les sites côtiers à forte surcharge.
    #[serde(default = "vrai")]
    pub nodal: bool,
}

fn vrai() -> bool {
    true
}

impl OceanLoading {
    /// Déplacement Est, Nord, Haut (m) à l'instant `t`.
    pub fn displacement_enu(&self, t: Epoch) -> V3 {
        let args = arguments_blq(t);
        let nod = if self.nodal {
            let n = -ArgumentsMaree::from_epoch(t).n_prime.to_radians();
            corrections_nodales(n)
        } else {
            [(1.0, 0.0); 11]
        };
        let mut d = [0.0; 3]; // radial, ouest, sud
        for c in 0..3 {
            for j in 0..11 {
                let (f, u) = nod[j];
                d[c] +=
                    f * self.amp[c][j] * (args[j] + u - self.phase_deg[c][j].to_radians()).cos();
            }
        }
        let enu = [-d[1], -d[2], d[0]];
        if enu.iter().all(|x| x.is_finite()) {
            enu
        } else {
            [0.0; 3]
        }
    }

    /// Déplacement ECEF (m) pour une station de position géodésique `geo`.
    pub fn displacement(&self, geo: &Geodetic, t: Epoch) -> V3 {
        geo.from_enu(&self.displacement_enu(t))
    }
}

/// Contenu d'un fichier BLQ.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Blq {
    pub stations: Vec<OceanLoading>,
    /// Blocs de station rejetés (nom et raison) : le fichier reste utilisable pour les autres.
    pub rejets: Vec<String>,
}

/// Amplitude maximale admise (m) : au-delà, le bloc est considéré comme altéré (les plus
/// fortes surcharges connues sont de l'ordre de 0,1 m).
const AMPLITUDE_MAX_M: f64 = 1.0;
/// Taille maximale d'un nom de station retenu.
const NOM_MAX: usize = 64;

/// Les 11 nombres d'une ligne de données BLQ, ou `None` si la ligne n'en est pas une.
fn ligne_blq(l: &str) -> Option<[f64; 11]> {
    let mut v = [0.0; 11];
    let mut n = 0;
    for tok in l.split_whitespace() {
        if n >= 11 {
            return None;
        }
        let x: f64 = tok.parse().ok()?;
        if !x.is_finite() {
            return None;
        }
        v[n] = x;
        n += 1;
    }
    (n == 11).then_some(v)
}

/// Lit un fichier BLQ (format de H.-G. Scherneck / M. Bos, service de surcharge océanique
/// d'Onsala) : lignes de commentaire `$$`, puis par station une ligne de nom et six lignes de
/// 11 nombres (amplitudes radiale, ouest, sud en mètres ; phases radiale, ouest, sud en
/// degrés). Un bloc incomplet ou incohérent est rejeté sans empêcher la lecture des autres ;
/// aucune entrée ne provoque de panique.
pub fn parse_blq(text: &str) -> Blq {
    let mut blq = Blq::default();
    // « $$ » ouvre un commentaire jusqu'à la fin de la ligne, en tête de ligne comme après les
    // nombres (le fichier d'Onsala finit certaines lignes de phases par « $$ », #174).
    let mut lignes = text
        .lines()
        .map(|l| l.trim_end_matches('\r'))
        .map(|l| l.find("$$").map_or(l, |i| &l[..i]))
        .filter(|l| !l.trim_start().is_empty())
        .peekable();
    while let Some(l) = lignes.next() {
        if l.split_whitespace().all(|tok| tok.parse::<f64>().is_ok()) {
            // Nombres sans nom de station (reste d'un bloc rejeté ou fichier tronqué).
            continue;
        }
        let nom: String = l.trim().chars().take(NOM_MAX).collect();
        let mut bloc = [[0.0; 11]; 6];
        let mut complet = true;
        for ligne in &mut bloc {
            match lignes.peek().and_then(|l| ligne_blq(l)) {
                Some(v) => {
                    *ligne = v;
                    lignes.next();
                }
                None => {
                    complet = false;
                    break;
                }
            }
        }
        if !complet {
            blq.rejets.push(format!("{nom} : bloc incomplet"));
            continue;
        }
        if bloc[..3]
            .iter()
            .flatten()
            .any(|a| !(0.0..=AMPLITUDE_MAX_M).contains(a))
        {
            blq.rejets.push(format!("{nom} : amplitude hors limites"));
            continue;
        }
        if bloc[3..].iter().flatten().any(|p| p.abs() > 360.0) {
            blq.rejets.push(format!("{nom} : phase hors limites"));
            continue;
        }
        blq.stations.push(OceanLoading {
            station: nom,
            amp: [bloc[0], bloc[1], bloc[2]],
            phase_deg: [bloc[3], bloc[4], bloc[5]],
            nodal: true,
        });
    }
    blq
}

impl Blq {
    /// Coefficients d'une station, sans tenir compte de la casse : nom exact, sinon station dont
    /// le code (premier mot de la ligne de nom : « ALIC » dans « ALIC 50137M001 », code puis
    /// numéro DOMES au format d'Onsala) est `nom`, sinon le code à 4 caractères par lequel
    /// commence `nom` (un marqueur RINEX long « ZIM200CHE » trouve « ZIM2 14001M004 » ; jamais
    /// pour un `nom` qui contient une espace, comme un nom complet avec son numéro DOMES). `None`
    /// si la station est absente : l'appelant n'applique alors aucune surcharge et le signale.
    pub fn station(&self, nom: &str) -> Option<&OceanLoading> {
        let q = nom.trim();
        if q.is_empty() {
            return None;
        }
        if let Some(s) = self
            .stations
            .iter()
            .find(|s| s.station.eq_ignore_ascii_case(q))
        {
            return Some(s);
        }
        // Le raccourci par les 4 premiers caractères ne vaut que pour un marqueur sans espace :
        // un nom complet (code puis numéro DOMES, « ALIC 50137M002 ») est trouvé exactement ou
        // pas du tout, jamais par une autre station de même code.
        let court: String = q.chars().take(4).collect();
        let long = court.chars().count() == 4
            && court.len() < q.len()
            && !q.bytes().any(|b| b.is_ascii_whitespace());
        for cle in [Some(q), long.then_some(court.as_str())]
            .into_iter()
            .flatten()
        {
            if let Some(s) = self.stations.iter().find(|s| {
                s.station
                    .split_whitespace()
                    .next()
                    .is_some_and(|code| code.eq_ignore_ascii_case(cle))
            }) {
                return Some(s);
            }
        }
        None
    }
}

// ---------------------------------------------------------------------------------------------
// Déplacement total

/// Modèles de déplacement de la station au-delà de la marée solide ; tout est absent par
/// défaut (comportement historique : marée solide seule).
#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
pub struct StationTides {
    /// Surcharge océanique de la station (fichier BLQ) ; `None` : non appliquée.
    #[serde(default)]
    pub ocean: Option<OceanLoading>,
    /// Coordonnées du pôle (xp, yp) en secondes d'arc (EOP) ; `None` : marée polaire non
    /// appliquée (le moteur ne lit pas encore de fichier ERP).
    #[serde(default)]
    pub pole_arcsec: Option<(f64, f64)>,
}

impl StationTides {
    /// Déplacement ECEF (m) : surcharge océanique et marée polaire (zéro si rien n'est fourni).
    pub fn displacement(&self, geo: &Geodetic, t: Epoch) -> V3 {
        let mut enu = [0.0; 3];
        if let Some(o) = &self.ocean {
            enu = add(&enu, &o.displacement_enu(t));
        }
        if let Some((xp, yp)) = self.pole_arcsec {
            enu = add(
                &enu,
                &pole_tide_enu(geo.lat, geo.lon, xp, yp, annee_decimale(t)),
            );
        }
        geo.from_enu(&enu)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::models::{dot, scale, solid_tide_body, sub, unit, GM_MOON, GM_SUN};
    use crate::time::Epoch;

    const STA: V3 = [4_075_578.385, 931_852.890, 4_801_570.154];
    const SUN: V3 = [137_859_926_952.015, 54_228_127_881.435, 23_509_422_341.696];
    const MOON: V3 = [
        -179_996_231.920_342,
        -312_468_450.131_567,
        -169_288_918.592_160,
    ];

    /// Siècles juliens TT du 13 avril 2009 à 0 h UTC (MJD 54934, TT − UTC = 66,184 s).
    fn t_2009() -> f64 {
        (54_934.0 + 66.184 / 86_400.0 - 51_544.5) / 36_525.0
    }

    /// VALEURS PUBLIÉES : cas d'essai distribué avec la routine de référence DEHANTTIDEINEL
    /// de l'IERS (station, Soleil, Lune, 13 avril 2009 à 0 h UT) ; déplacement attendu en
    /// mètres. L'implémentation, écrite à partir des Conventions, le reproduit à mieux que
    /// 10⁻¹² m : toutes les étapes (1 en phase, hors phase, l⁽¹⁾, 2 diurne et longues périodes)
    /// y contribuent.
    #[test]
    fn maree_solide_cas_iers_2009() {
        let d = solid_tide_iers(&STA, &SUN, &MOON, 0.0, t_2009());
        let attendu = [
            0.077_004_203_571_081_26,
            0.063_040_563_218_249_68,
            0.055_165_681_525_972_47,
        ];
        for i in 0..3 {
            assert!(
                (d[i] - attendu[i]).abs() < 1e-12,
                "composante {i} : {} au lieu de {}",
                d[i],
                attendu[i]
            );
        }
    }

    /// Cohérence interne : l'étape 1 en phase retrouve l'ancienne formule du moteur
    /// (`solid_tide_body`), au facteur (r/Re)⁴ près (l'IERS met le rayon équatorial à l'échelle,
    /// l'ancienne formule le rayon de la station).
    #[test]
    fn etape1_en_phase_egale_ancienne_formule() {
        let (loc, r) = Local::new(&STA).unwrap();
        for (x, rapport, gm) in [(SUN, RAPPORT_SOLEIL, GM_SUN), (MOON, RAPPORT_LUNE, GM_MOON)] {
            let a = Astre::new(&x, rapport).unwrap();
            let neuf = etape1_en_phase(&STA, r, &loc, &a);
            let ancien = solid_tide_body(&STA, &x, gm);
            // Le degré 3 porte (r/Re)⁵ : à 2 % du degré 2, l'écart reste sous 10⁻⁵ m.
            let k = (RE_IERS / r).powi(4);
            let ecart = norm(&sub(&neuf, &scale(&ancien, k)));
            assert!(ecart < 2e-5, "écart {ecart}");
        }
    }

    /// Ordres de grandeur des corrections ajoutées (IERS 2010, § 7.1.1) : hors phase et l⁽¹⁾
    /// sous 2 mm, étape 2 diurne dominée par K1 (≈ 12 mm radial à 45°, nulle à l'équateur et
    /// au pôle), longues périodes sous 1 mm.
    #[test]
    fn corrections_ordres_de_grandeur() {
        let (loc, _) = Local::new(&STA).unwrap();
        let mut max_hp: f64 = 0.0;
        let mut max_l1: f64 = 0.0;
        for (x, rapport) in [(SUN, RAPPORT_SOLEIL), (MOON, RAPPORT_LUNE)] {
            let a = Astre::new(&x, rapport).unwrap();
            let (r, e, n) = etape1_hors_phase(&loc, &a);
            max_hp = max_hp.max(r.abs()).max(e.abs()).max(n.abs());
            let (e, n) = etape1_l1(&loc, &a);
            max_l1 = max_l1.max(e.abs()).max(n.abs());
        }
        assert!(max_hp > 1e-6 && max_hp < 2e-3, "{max_hp}");
        assert!(max_l1 > 1e-6 && max_l1 < 2e-3, "{max_l1}");

        // K1 : amplitude radiale de l'étape 2 sur un jour à 45° de latitude.
        let r45 = [RE_IERS * 0.5f64.sqrt(), 0.0, RE_IERS * 0.5f64.sqrt()];
        let (loc45, _) = Local::new(&r45).unwrap();
        let mut amp: f64 = 0.0;
        let mut longue: f64 = 0.0;
        for k in 0..240 {
            let h = k as f64 * 0.1;
            let arg = ArgumentsMaree::new(h, t_2009());
            amp = amp.max(etape2_diurne(&loc45, &arg).0.abs());
            let (r, _, n) = etape2_longue(&loc45, &arg);
            longue = longue.max(r.abs()).max(n.abs());
        }
        assert!(amp > 0.010 && amp < 0.0145, "amplitude diurne {amp}");
        assert!(longue < 1e-3, "{longue}");
        // Le terme K1 seul : 12,00 mm en phase, −0,80 mm hors phase (table 7.3a).
        let k1 = TABLE_DIURNE[19];
        assert_eq!(&k1[..5], &[1.0, 0.0, 0.0, 0.0, 0.0]);
        assert!((k1[5].hypot(k1[6]) - 12.027).abs() < 1e-3);
        // Équateur et pôle : sin 2φ = 0, pas de radial diurne.
        for p in [[RE_IERS, 0.0, 0.0], [0.0, 0.0, RE_IERS]] {
            let (l, _) = Local::new(&p).unwrap();
            let arg = ArgumentsMaree::new(5.0, t_2009());
            assert!(etape2_diurne(&l, &arg).0.abs() < 1e-12);
        }
    }

    /// K1 a la période sidérale : son argument τ + s vaut le temps sidéral de Greenwich + 180°.
    #[test]
    fn argument_k1_et_temps_sideral() {
        for (y, m, d, h) in [(2009, 4, 13, 0), (2026, 1, 21, 7), (2031, 11, 3, 19)] {
            let t = Epoch::from_utc(y, m, d, h, 0, 0.0);
            let a = ArgumentsMaree::from_epoch(t);
            let k1 = (a.tau + a.s_date).rem_euclid(360.0);
            let gmst = (t.gmst().to_degrees() + 180.0).rem_euclid(360.0);
            let e = (k1 - gmst + 180.0).rem_euclid(360.0) - 180.0;
            assert!(e.abs() < 0.01, "{y}-{m}-{d} : {e}°");
        }
    }

    /// VALEURS PUBLIÉES (éq. 7.14a–b) : la moyenne sur un cycle nodal (18,6 ans) de la marée
    /// solide calculée est la marée permanente ; on retrouve −0,1206 m × P2 en radial et
    /// −0,0252 m × sin 2φ vers le nord. C'est ce qui établit la convention « sans marée
    /// conventionnelle » des positions du moteur.
    #[test]
    fn maree_permanente_moyenne() {
        // Équateur et pôle.
        assert!((permanent_tide_enu(0.0)[2] - 0.060_325).abs() < 1e-6);
        assert!((permanent_tide_enu(std::f64::consts::FRAC_PI_2)[2] + 0.1205).abs() < 1e-6);
        let lat = 45f64.to_radians();
        let lon = 10f64.to_radians();
        let sta = [
            RE_IERS * lat.cos() * lon.cos(),
            RE_IERS * lat.cos() * lon.sin(),
            RE_IERS * lat.sin(),
        ];
        let (loc, _) = Local::new(&sta).unwrap();
        let up = unit(&sta);
        let nord = loc.ecef(0.0, 0.0, 1.0);
        let t0 = Epoch::from_utc(2010, 1, 1, 0, 0, 0.0);
        let n = 23_000;
        let pas = 18.6 * 365.25 * 86_400.0 / n as f64;
        let (mut mu, mut mn) = (0.0, 0.0);
        for k in 0..n {
            let d = solid_tide(&sta, t0 + k as f64 * pas);
            mu += dot(&d, &up);
            mn += dot(&d, &nord);
        }
        let (mu, mn) = (mu / n as f64, mn / n as f64);
        let p = permanent_tide_enu(lat);
        assert!((mu - p[2]).abs() < 1e-3, "radial {mu} / {}", p[2]);
        assert!((mn - p[1]).abs() < 1e-3, "nord {mn} / {}", p[1]);
    }

    #[test]
    fn maree_solide_entrees_degenerees() {
        assert_eq!(solid_tide_iers(&[0.0; 3], &SUN, &MOON, 0.0, 0.1), [0.0; 3]);
        assert_eq!(solid_tide_iers(&STA, &[0.0; 3], &MOON, 0.0, 0.1), [0.0; 3]);
        assert_eq!(solid_tide_iers(&STA, &SUN, &MOON, f64::NAN, 0.1), [0.0; 3]);
        // Au pôle, le déplacement reste fini.
        let d = solid_tide_iers(&[0.0, 0.0, 6_356_752.0], &SUN, &MOON, 3.0, 0.1);
        assert!(d.iter().all(|x| x.is_finite()) && norm(&d) < 0.5);
    }

    /// Marée polaire : pôle moyen 2018 et éq. 7.26 (valeurs calculées à la main).
    #[test]
    fn maree_polaire() {
        let (xm, ym) = mean_pole_arcsec(2020.0);
        assert!((xm - 0.088_54).abs() < 1e-9 && (ym - 0.389_7).abs() < 1e-9);
        // Pôle au pôle moyen : aucun déplacement.
        assert_eq!(pole_tide_enu(0.8, 0.3, xm, ym, 2020.0), [0.0; 3]);
        // m1 = 0,1″ à 45° N, longitude 0 : −33 mm × 0,1 en hauteur, rien en plan (cos 2φ = 0,
        // sin λ = 0).
        let d = pole_tide_enu(45f64.to_radians(), 0.0, xm + 0.1, ym, 2020.0);
        assert!((d[2] + 0.0033).abs() < 1e-9 && d[0].abs() < 1e-9 && d[1].abs() < 1e-9);
        // m2 = 0,2″ (yp sous le pôle moyen) à l'équateur (θ = 90°, cos 2θ = −1), longitude 90° :
        // S_θ = −9 × (−1) × 0,2 = 1,8 mm vers le sud ; hauteur nulle (sin 2θ = 0).
        let d = pole_tide_enu(0.0, std::f64::consts::FRAC_PI_2, xm, ym - 0.2, 2020.0);
        assert!((d[1] + 0.0018).abs() < 1e-9 && d[2].abs() < 1e-9, "{d:?}");
        // Est : 9 mm × sin φ × (m1 sin λ − m2 cos λ), au pôle Nord, longitude 0, m2 = 0,2″.
        let d = pole_tide_enu(std::f64::consts::FRAC_PI_2, 0.0, xm, ym - 0.2, 2020.0);
        assert!((d[0] + 0.0018).abs() < 1e-9, "{d:?}");
        assert_eq!(pole_tide_enu(f64::NAN, 0.0, 0.1, 0.3, 2020.0), [0.0; 3]);
        assert!((annee_decimale(Epoch::from_utc(2000, 1, 1, 12, 0, 0.0)) - 2000.0).abs() < 1e-9);
    }

    /// Bloc au format du service de surcharge d'Onsala (valeurs d'essai, non officielles).
    const BLQ: &str = "$$ Ocean loading displacement\n$$\n$$ COLUMN ORDER:  M2  S2  N2  K2  K1  O1  P1  Q1  MF  MM SSA\n$$\n  ONSA\n$$ Computed by OLMPP\n$$ ONSA,                      RADI TANG lon/lat:   11.9264   57.3958    0.000\n  .00352 .00123 .00080 .00032 .00187 .00112 .00063 .00003 .00082 .00044 .00037\n  .00144 .00035 .00035 .00008 .00053 .00049 .00018 .00009 .00012 .00005 .00006\n  .00086 .00023 .00023 .00006 .00029 .00028 .00010 .00007 .00004 .00002 .00001\n   -64.7  -52.0  -96.2  -55.2  -58.8 -151.4  -65.6 -138.1    8.4    5.2    2.1\n    85.5  114.5   56.5  113.6   99.4   19.1   94.1  -10.4 -167.4 -170.0 -177.7\n   109.5  147.0   92.7  148.8   50.5  -55.1   36.4 -170.4  -15.0    2.3    5.2\n$$\n  ZIM2\n  .00100 .00000 .00000 .00000 .00000 .00000 .00000 .00000 .00000 .00000 .00000\n  .00000 .00200 .00000 .00000 .00000 .00000 .00000 .00000 .00000 .00000 .00000\n  .00000 .00000 .00000 .00000 .00300 .00000 .00000 .00000 .00000 .00000 .00000\n    30.0     .0     .0     .0     .0     .0     .0     .0     .0     .0     .0\n      .0   45.0     .0     .0     .0     .0     .0     .0     .0     .0     .0\n      .0     .0     .0     .0  -60.0     .0     .0     .0     .0     .0     .0\n$$ END TABLE\n";

    #[test]
    fn blq_lecture_et_recherche() {
        let b = parse_blq(BLQ);
        assert!(b.rejets.is_empty(), "{:?}", b.rejets);
        assert_eq!(b.stations.len(), 2);
        let o = b.station("onsa").unwrap();
        assert_eq!(o.station, "ONSA");
        assert_eq!(o.amp[0][0], 0.00352);
        assert_eq!(o.amp[2][10], 0.00001);
        assert_eq!(o.phase_deg[0][5], -151.4);
        assert_eq!(o.phase_deg[2][7], -170.4);
        // Marqueur RINEX long : code à 4 caractères.
        assert_eq!(b.station("ZIM200CHE").unwrap().station, "ZIM2");
        // Station absente : rien (l'appelant n'applique pas de surcharge).
        assert!(b.station("BRST").is_none());
        assert!(b.station("").is_none());
        assert!(b.station("ZI").is_none());
        // Fins de ligne Windows.
        assert_eq!(parse_blq(&BLQ.replace('\n', "\r\n")), b);
    }

    #[test]
    fn blq_altere_sans_panique() {
        // Bloc tronqué, nombre non numérique, amplitude absurde, phase absurde, NaN.
        let tronque: String = BLQ.lines().take(10).collect::<Vec<_>>().join("\n");
        let b = parse_blq(&tronque);
        assert!(b.stations.is_empty());
        assert_eq!(b.rejets.len(), 1);
        let b = parse_blq(&BLQ.replace(".00352", ".0O352"));
        assert_eq!(b.stations.len(), 1, "le bloc sain reste lu");
        assert_eq!(b.stations[0].station, "ZIM2");
        assert!(parse_blq(&BLQ.replace(".00352", "7.5"))
            .station("ONSA")
            .is_none());
        assert!(parse_blq(&BLQ.replace("-151.4", "-951.4"))
            .station("ONSA")
            .is_none());
        assert!(parse_blq(&BLQ.replace(".00352", "NaN"))
            .station("ONSA")
            .is_none());
        assert!(parse_blq(&BLQ.replace(".00352", "-.0035"))
            .station("ONSA")
            .is_none());
        assert_eq!(parse_blq(""), Blq::default());
        assert_eq!(parse_blq("$$ rien\n\n"), Blq::default());
        // Mutations pseudo-aléatoires (générateur congruentiel, reproductible) : ni panique ni
        // valeur non finie.
        let base = BLQ.as_bytes();
        let mut x: u64 = 0x9E37_79B9_7F4A_7C15;
        let mut alea = move || {
            x = x
                .wrapping_mul(6_364_136_223_846_793_005)
                .wrapping_add(1_442_695_040_888_963_407);
            (x >> 33) as usize
        };
        let t = Epoch::from_utc(2026, 1, 21, 3, 0, 0.0);
        for _ in 0..3000 {
            let mut v = base.to_vec();
            for _ in 0..(1 + alea() % 6) {
                if v.is_empty() {
                    break;
                }
                let i = alea() % v.len();
                match alea() % 4 {
                    0 => v[i] = (alea() % 128) as u8,
                    1 => {
                        v.remove(i);
                    }
                    2 => v.insert(i, b"\n .-9eE$"[alea() % 8]),
                    _ => v.truncate(i.max(1)),
                }
            }
            let s = String::from_utf8_lossy(&v);
            for o in parse_blq(&s).stations {
                let d = o.displacement_enu(t);
                assert!(d.iter().all(|c| c.is_finite() && c.abs() < 40.0));
            }
        }
    }

    /// Arguments des ondes : comparaison à la formulation indépendante de la routine ARG2 de
    /// l'IERS (vitesses angulaires et éléments moyens rapportés à 1900, jours depuis 1975),
    /// réécrite ici pour l'essai. Écart toléré 0,05° (≈ 10⁻³ de l'amplitude).
    #[test]
    fn arguments_blq_contre_arg2() {
        const VITESSE: [f64; 11] = [
            1.40519e-4,
            1.45444e-4,
            1.37880e-4,
            1.45842e-4,
            0.72921e-4,
            0.67598e-4,
            0.72523e-4,
            0.64959e-4,
            0.053234e-4,
            0.026392e-4,
            0.003982e-4,
        ];
        const FACTEUR: [[f64; 4]; 11] = [
            [2.0, -2.0, 0.0, 0.0],
            [0.0, 0.0, 0.0, 0.0],
            [2.0, -3.0, 1.0, 0.0],
            [2.0, 0.0, 0.0, 0.0],
            [1.0, 0.0, 0.0, 0.25],
            [1.0, -2.0, 0.0, -0.25],
            [-1.0, 0.0, 0.0, -0.25],
            [1.0, -3.0, 1.0, -0.25],
            [0.0, 2.0, 0.0, 0.0],
            [0.0, 1.0, -1.0, 0.0],
            [2.0, 0.0, 0.0, 0.0],
        ];
        for (y, m, d, h, mi) in [
            (1990, 6, 25, 1, 10),
            (2009, 4, 13, 0, 0),
            (2026, 1, 21, 13, 37),
            (2035, 12, 31, 23, 59),
        ] {
            let t = Epoch::from_utc(y, m, d, h, mi, 0.0);
            let jour = (t.mjd_utc().floor() - 42_413.0) + 1.0; // 1er janvier 1975 = jour 1
            let sec = f64::from(h) * 3600.0 + f64::from(mi) * 60.0;
            let c = (27_392.500_528 + 1.000_000_035 * jour) / 36_525.0;
            let h0 = (279.696_68 + (36_000.768_930_485 + 3.03e-4 * c) * c).to_radians();
            let s0 = (((1.9e-6 * c - 0.001_133) * c + 481_267.883_141_37) * c + 270.434_358)
                .to_radians();
            let p0 = (((-1.2e-5 * c - 0.010_325) * c + 4_069.034_032_957_7) * c + 334.329_653)
                .to_radians();
            let nous = arguments_blq(t);
            for k in 0..11 {
                let a = VITESSE[k] * sec
                    + FACTEUR[k][0] * h0
                    + FACTEUR[k][1] * s0
                    + FACTEUR[k][2] * p0
                    + FACTEUR[k][3] * std::f64::consts::TAU;
                let e = (nous[k] - a + std::f64::consts::PI).rem_euclid(std::f64::consts::TAU)
                    - std::f64::consts::PI;
                assert!(
                    e.to_degrees().abs() < 0.05,
                    "{} le {y}-{m}-{d} : {}°",
                    ONDES_BLQ[k],
                    e.to_degrees()
                );
            }
        }
    }

    /// Corrections nodales : valeurs extrêmes classiques (Schureman) à N = 0 et N = 180°, et
    /// ondes solaires non modulées.
    #[test]
    fn corrections_nodales_valeurs_connues() {
        let a = corrections_nodales(0.0);
        let b = corrections_nodales(std::f64::consts::PI);
        // M2 : 0,963 à 1,038 ; O1 : 1,183 à 0,806 ; K1 : 1,113 à 0,882 ; K2 : 1,317 à 0,748.
        for (i, lo, hi) in [
            (0, 0.9633, 1.0379),
            (5, 0.8057, 1.1827),
            (4, 0.8816, 1.1128),
        ] {
            let (x, y) = (a[i].0.min(b[i].0), a[i].0.max(b[i].0));
            assert!(
                (x - lo).abs() < 2e-3 && (y - hi).abs() < 2e-3,
                "{i} {x} {y}"
            );
        }
        assert!((a[3].0 - 1.317).abs() < 3e-3 && (b[3].0 - 0.748).abs() < 3e-3);
        for n in [0.0, 1.0, 2.5, 4.0] {
            let c = corrections_nodales(n);
            for i in [1, 6, 10] {
                assert_eq!(c[i], (1.0, 0.0));
            }
            assert_eq!(c[2], c[0]);
            assert_eq!(c[7], c[5]);
            // u s'annule avec sin N aux nœuds, et |u(K1)| ≤ 9°.
            assert!(c[4].1.abs() < 9f64.to_radians() + 1e-9);
        }
        assert!(a.iter().all(|(_, u)| u.abs() < 1e-12));
    }

    /// Surcharge : conventions de signe (radial, OUEST, SUD → Est, Nord, Haut), phase en
    /// retard, période de S2 (12 h exactement) et effet borné des corrections nodales.
    #[test]
    fn surcharge_oceanique_conventions() {
        let b = parse_blq(BLQ);
        let mut z = b.station("ZIM2").unwrap().clone();
        z.nodal = false;
        let t = Epoch::from_utc(2026, 1, 21, 5, 20, 0.0);
        let a = arguments_blq(t);
        let d = z.displacement_enu(t);
        // Radial M2 : 1 mm, phase 30° ; ouest S2 : 2 mm, 45° ; sud K1 : 3 mm, −60°.
        assert!((d[2] - 0.001 * (a[0] - 30f64.to_radians()).cos()).abs() < 1e-12);
        assert!((d[0] + 0.002 * (a[1] - 45f64.to_radians()).cos()).abs() < 1e-12);
        assert!((d[1] + 0.003 * (a[4] + 60f64.to_radians()).cos()).abs() < 1e-12);
        // S2 : argument 30°/h de temps universel, nul à 0 h et à 12 h (à 0,012° près : écart
        // constant entre le temps sidéral et la longitude moyenne du Soleil, aberration).
        let t0 = Epoch::from_utc(2026, 1, 21, 0, 0, 0.0);
        assert!(arguments_blq(t0)[1].sin().abs() < 3e-4);
        let est0 = z.displacement_enu(t0)[0];
        let est12 = z.displacement_enu(t0 + 12.0 * 3600.0)[0];
        assert!(
            (est0 - est12).abs() < 1e-9 && (est0 + 0.002 * 45f64.to_radians().cos()).abs() < 1e-6
        );
        // Avec corrections nodales : S2 inchangée, M2 modulée de moins de 4 %, K1 de moins de 12 %.
        z.nodal = true;
        let dn = z.displacement_enu(t);
        assert!((dn[0] - d[0]).abs() < 1e-12);
        assert!((dn[2] - d[2]).abs() < 0.001 * 0.06);
        assert!((dn[1] - d[1]).abs() < 0.003 * 0.20);
        // Site réel : quelques millimètres, repère ECEF cohérent.
        let o = b.station("ONSA").unwrap();
        let geo = Geodetic {
            lat: 57.3958f64.to_radians(),
            lon: 11.9264f64.to_radians(),
            h: 45.0,
        };
        let mut max: f64 = 0.0;
        for k in 0..100 {
            let tk = t + k as f64 * 900.0;
            let e = o.displacement_enu(tk);
            let x = o.displacement(&geo, tk);
            assert!((norm(&e) - norm(&x)).abs() < 1e-12);
            max = max.max(norm(&e));
        }
        assert!(max > 0.002 && max < 0.012, "{max}");
    }

    /// Déplacement total optionnel : rien par défaut, somme des deux modèles sinon.
    #[test]
    fn deplacement_station_optionnel() {
        let geo = Geodetic {
            lat: 0.8,
            lon: 0.2,
            h: 100.0,
        };
        let t = Epoch::from_utc(2026, 1, 21, 5, 20, 0.0);
        assert_eq!(StationTides::default().displacement(&geo, t), [0.0; 3]);
        let o = parse_blq(BLQ).station("ONSA").unwrap().clone();
        let st = StationTides {
            ocean: Some(o.clone()),
            pole_arcsec: Some((0.15, 0.30)),
        };
        let attendu = geo.from_enu(&add(
            &o.displacement_enu(t),
            &pole_tide_enu(geo.lat, geo.lon, 0.15, 0.30, annee_decimale(t)),
        ));
        let d = st.displacement(&geo, t);
        assert!(norm(&sub(&d, &attendu)) < 1e-15 && norm(&d) > 1e-4);
        // Sérialisation : champs absents = modèles absents.
        let v: StationTides = serde_json::from_str("{}").unwrap();
        assert_eq!(v, StationTides::default());
    }

    /// Le filtre PPP applique bien le déplacement supplémentaire : avec une marée polaire
    /// volontairement énorme (pôle à 3″ du pôle moyen, ≈ 10 cm) que le simulateur ne contient
    /// pas, la position estimée se décale de l'opposé du déplacement ; sans elle, rien ne
    /// change (comportement par défaut).
    #[test]
    fn ppp_applique_le_deplacement_de_station() {
        use crate::ppp::{Ppp, PppConfig};
        use crate::sat::Sys;
        use crate::sim::{SimConfig, SimWorld};
        let mut w = SimWorld::new(SimConfig {
            duration_s: 1800.0,
            interval_s: 30.0,
            noise_code: 0.0,
            noise_phase: 0.0,
            seed: 3,
            ..Default::default()
        });
        let obs = w.generate();
        let prov = w.provider();
        let t = obs[obs.len() - 1].t;
        let vrai = w.truth_position(t);
        let geo = Geodetic::from_ecef(&vrai);
        let (xm, ym) = mean_pole_arcsec(annee_decimale(t));
        let marees = StationTides {
            ocean: None,
            pole_arcsec: Some((xm + 3.0, ym)),
        };
        let d = marees.displacement(&geo, t);
        assert!(norm(&d) > 0.05, "déplacement d'essai trop faible : {d:?}");
        let resoudre = |station_tides: StationTides| {
            let mut ppp = Ppp::new(PppConfig {
                bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
                sigma_phase: 0.001,
                station_tides,
                ..Default::default()
            });
            let mut pos = [0.0; 3];
            for e in &obs {
                pos = ppp.process(e, &prov).unwrap().pos;
            }
            pos
        };
        let sans = resoudre(StationTides::default());
        let avec = resoudre(marees);
        assert!(norm(&sub(&sans, &vrai)) < 0.02);
        let ecart = norm(&add(&sub(&avec, &sans), &d));
        assert!(ecart < 0.005, "décalage attendu −{d:?}, écart {ecart}");
    }
}

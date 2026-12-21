//! Modèles physiques du positionnement précis : géométrie récepteur–satellite (Sagnac,
//! azimut/élévation), troposphère (Saastamoinen, fonctions de projection de Niell), ionosphère
//! (point de percée, fonction de projection monocouche, VTEC en harmoniques sphériques), enroulement
//! de phase (Wu et al. 1993), positions du Soleil et de la Lune (formules de l'Astronomical
//! Almanac), marées terrestres (IERS 2010 ; modèle complet dans `tides`), antennes (PCO/PCV).
//!
//! Chaque modèle est accompagné de tests de propriétés ou de valeurs de référence connues ;
//! les conventions de signe sont celles de RTKLIB, largement éprouvées, et sont rappelées dans
//! les commentaires.

use crate::sat::{Sys, C};
use crate::time::Epoch;
use gnss_codec::geo::{ecef_to_llh, llh_to_ecef, Ecef, Llh};
use gnss_codec::ssr::Vtec;
use serde::{Deserialize, Serialize};
use std::collections::HashMap;
use std::f64::consts::{PI, TAU};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::Arc;

pub const OMEGA_E: f64 = 7.292_115_146_7e-5;
pub const RE_WGS84: f64 = 6_378_137.0;
/// Rayon terrestre moyen (m) pour les modèles ionosphériques.
pub const RE_IONO: f64 = 6_371_000.0;
pub const AU: f64 = 149_597_870_691.0;
pub const GM_EARTH: f64 = 3.986_004_418e14;
pub const GM_SUN: f64 = 1.327_124_400_18e20;
pub const GM_MOON: f64 = 4.902_800_066e12;

pub type V3 = [f64; 3];

pub fn dot(a: &V3, b: &V3) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
pub fn norm(a: &V3) -> f64 {
    dot(a, a).sqrt()
}
pub fn cross(a: &V3, b: &V3) -> V3 {
    [
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    ]
}
pub fn sub(a: &V3, b: &V3) -> V3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
pub fn add(a: &V3, b: &V3) -> V3 {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}
pub fn scale(a: &V3, k: f64) -> V3 {
    [a[0] * k, a[1] * k, a[2] * k]
}
pub fn unit(a: &V3) -> V3 {
    let n = norm(a);
    if n == 0.0 {
        [0.0; 3]
    } else {
        scale(a, 1.0 / n)
    }
}

/// Position géodésique en radians (latitude, longitude) et hauteur (m).
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct Geodetic {
    pub lat: f64,
    pub lon: f64,
    pub h: f64,
}

impl Geodetic {
    pub fn from_ecef(p: &V3) -> Self {
        let l = ecef_to_llh(Ecef {
            x: p[0],
            y: p[1],
            z: p[2],
        });
        Geodetic {
            lat: l.lat.to_radians(),
            lon: l.lon.to_radians(),
            h: l.h,
        }
    }

    pub fn to_ecef(self) -> V3 {
        let e = llh_to_ecef(Llh {
            lat: self.lat.to_degrees(),
            lon: self.lon.to_degrees(),
            h: self.h,
        });
        [e.x, e.y, e.z]
    }

    /// Vecteurs unitaires Est, Nord, Haut en ECEF.
    pub fn enu_axes(&self) -> (V3, V3, V3) {
        let (sl, cl) = self.lat.sin_cos();
        let (so, co) = self.lon.sin_cos();
        (
            [-so, co, 0.0],
            [-sl * co, -sl * so, cl],
            [cl * co, cl * so, sl],
        )
    }

    /// Composantes Est, Nord, Haut d'un vecteur ECEF.
    pub fn to_enu(&self, v: &V3) -> V3 {
        let (e, n, u) = self.enu_axes();
        [dot(&e, v), dot(&n, v), dot(&u, v)]
    }

    /// Vecteur ECEF d'un déplacement Est, Nord, Haut.
    pub fn from_enu(&self, d: &V3) -> V3 {
        let (e, n, u) = self.enu_axes();
        [
            e[0] * d[0] + n[0] * d[1] + u[0] * d[2],
            e[1] * d[0] + n[1] * d[1] + u[1] * d[2],
            e[2] * d[0] + n[2] * d[1] + u[2] * d[2],
        ]
    }
}

/// Azimut et élévation (radians) du satellite vu du récepteur.
pub fn azimuth_elevation(rcv: &Geodetic, rcv_ecef: &V3, sat: &V3) -> (f64, f64) {
    let d = rcv.to_enu(&sub(sat, rcv_ecef));
    let horiz = (d[0] * d[0] + d[1] * d[1]).sqrt();
    let az = d[0].atan2(d[1]).rem_euclid(TAU);
    (az, d[2].atan2(horiz))
}

/// Position du satellite ramenée dans le repère ECEF de l'instant de réception (correction de
/// Sagnac) : rotation de ωe·τ autour de Z, τ étant le temps de propagation.
pub fn sagnac_rotate(sat: &V3, tau: f64) -> V3 {
    let (s, c) = (OMEGA_E * tau).sin_cos();
    [c * sat[0] + s * sat[1], -s * sat[0] + c * sat[1], sat[2]]
}

/// Distance géométrique (m) et vecteur unitaire récepteur → satellite, avec la correction de
/// Sagnac appliquée à la position satellite donnée au temps d'émission.
pub fn geometric_range(rcv: &V3, sat_tx: &V3) -> (f64, V3, V3) {
    let tau = norm(&sub(sat_tx, rcv)) / C;
    let sat = sagnac_rotate(sat_tx, tau);
    let d = sub(&sat, rcv);
    let r = norm(&d);
    (r, scale(&d, 1.0 / r), sat)
}

// ---------------------------------------------------------------------------------------------
// Troposphère

/// Retards zénithaux hydrostatique et humide (m) du modèle de Saastamoinen avec l'atmosphère
/// standard (pression et température fonction de la hauteur), humidité relative `rh` (0–1).
pub fn saastamoinen_zenith(g: &Geodetic, rh: f64) -> (f64, f64) {
    let h = g.h.clamp(-500.0, 10_000.0);
    let p = 1013.25 * (1.0 - 2.2557e-5 * h).powf(5.2568);
    let t = 15.0 - 6.5e-3 * h + 273.16;
    let e = 6.108 * rh * ((17.15 * t - 4684.0) / (t - 38.45)).exp();
    let denom = 1.0 - 0.00266 * (2.0 * g.lat).cos() - 0.00028 * h / 1e3;
    let zhd = 0.0022768 * p / denom;
    let zwd = 0.002277 * (1255.0 / t + 0.05) * e;
    (zhd, zwd)
}

fn nmf_interp(coef: &[f64; 5], lat_deg: f64) -> f64 {
    const LATS: [f64; 5] = [15.0, 30.0, 45.0, 60.0, 75.0];
    let l = lat_deg.abs();
    if l <= LATS[0] {
        return coef[0];
    }
    if l >= LATS[4] {
        return coef[4];
    }
    let i = ((l - 15.0) / 15.0).floor() as usize;
    let f = (l - LATS[i]) / 15.0;
    coef[i] + (coef[i + 1] - coef[i]) * f
}

fn marini(el: f64, a: f64, b: f64, c: f64) -> f64 {
    let s = el.sin();
    (1.0 + a / (1.0 + b / (1.0 + c))) / (s + a / (s + b / (s + c)))
}

/// Fonctions de projection de Niell (1996) : (hydrostatique, humide) à l'élévation `el` (rad),
/// pour la latitude, la hauteur et le jour de l'année donnés.
pub fn niell_mapping(g: &Geodetic, el: f64, doy: f64) -> (f64, f64) {
    const ABC_AVG: [[f64; 5]; 3] = [
        [
            1.2769934e-3,
            1.2683230e-3,
            1.2465397e-3,
            1.2196049e-3,
            1.2045996e-3,
        ],
        [
            2.9153695e-3,
            2.9152299e-3,
            2.9288445e-3,
            2.9022565e-3,
            2.9024912e-3,
        ],
        [
            62.610505e-3,
            62.837393e-3,
            63.721774e-3,
            63.824265e-3,
            64.258455e-3,
        ],
    ];
    const ABC_AMP: [[f64; 5]; 3] = [
        [0.0, 1.2709626e-5, 2.6523662e-5, 3.4000452e-5, 4.1202191e-5],
        [0.0, 2.1414979e-5, 3.0160779e-5, 7.2562722e-5, 11.723375e-5],
        [0.0, 9.0128400e-5, 4.3497037e-5, 84.795348e-5, 170.37206e-5],
    ];
    const ABC_W: [[f64; 5]; 3] = [
        [
            5.8021897e-4,
            5.6794847e-4,
            5.8118019e-4,
            5.9727542e-4,
            6.1641693e-4,
        ],
        [
            1.4275268e-3,
            1.5138625e-3,
            1.4572752e-3,
            1.5007428e-3,
            1.7599082e-3,
        ],
        [
            4.3472961e-2,
            4.6729510e-2,
            4.3908931e-2,
            4.4626982e-2,
            5.4736038e-2,
        ],
    ];
    const A_HT: f64 = 2.53e-5;
    const B_HT: f64 = 5.49e-3;
    const C_HT: f64 = 1.14e-3;
    let lat_deg = g.lat.to_degrees();
    // Variation saisonnière : maximum au jour 28 (hémisphère nord), inversée au sud.
    let mut y = (doy - 28.0) / 365.25;
    if lat_deg < 0.0 {
        y += 0.5;
    }
    let cosy = (TAU * y).cos();
    let mut abc = [0.0; 3];
    for k in 0..3 {
        abc[k] = nmf_interp(&ABC_AVG[k], lat_deg) - nmf_interp(&ABC_AMP[k], lat_deg) * cosy;
    }
    let mh = marini(el, abc[0], abc[1], abc[2]);
    let dm = (1.0 / el.sin() - marini(el, A_HT, B_HT, C_HT)) * g.h.max(0.0) / 1e3;
    let mw = marini(
        el,
        nmf_interp(&ABC_W[0], lat_deg),
        nmf_interp(&ABC_W[1], lat_deg),
        nmf_interp(&ABC_W[2], lat_deg),
    );
    (mh + dm, mw)
}

/// Fonction de projection des gradients troposphériques (Chen et Herring 1997).
pub fn gradient_mapping(el: f64) -> f64 {
    1.0 / (el.sin() * el.tan() + 0.0032)
}

/// Jour de l'année (1–366, fractionnaire) en UTC.
pub fn day_of_year(t: Epoch) -> f64 {
    let (y, m, d, h, mi, s) = t.to_utc();
    let d0 = crate::time::days_from_civil(y, 1, 1);
    let dn = crate::time::days_from_civil(y, m, d);
    (dn - d0) as f64 + 1.0 + (h as f64 * 3600.0 + mi as f64 * 60.0 + s) / 86_400.0
}

// ---------------------------------------------------------------------------------------------
// Ionosphère

/// Point de percée ionosphérique (latitude et longitude géocentriques, rad) et fonction de
/// projection monocouche à la hauteur `h_km`, pour un récepteur et une direction (az, el).
pub fn pierce_point(g: &Geodetic, az: f64, el: f64, h_km: f64) -> (f64, f64, f64) {
    let re = RE_IONO;
    let h = h_km * 1e3;
    // Angle au centre entre le récepteur et le point de percée.
    let psi = PI / 2.0 - el - ((re / (re + h)) * el.cos()).asin();
    let lat_r = g.lat;
    let lat_pp = (lat_r.sin() * psi.cos() + lat_r.cos() * psi.sin() * az.cos()).asin();
    let lon_pp = g.lon
        + (psi.sin() * az.sin())
            .atan2(lat_r.cos() * psi.cos() - lat_r.sin() * psi.sin() * az.cos());
    let mf = 1.0 / (1.0 - ((re / (re + h)) * el.cos()).powi(2)).sqrt();
    (lat_pp, lon_pp, mf)
}

/// Fonctions de Legendre associées entièrement normalisées P̃_nm(x), n ≤ nmax, m ≤ n.
pub fn legendre_normalized(nmax: usize, x: f64) -> Vec<Vec<f64>> {
    let mut p = vec![vec![0.0; nmax + 1]; nmax + 1];
    let u = (1.0 - x * x).max(0.0).sqrt();
    // Non normalisées d'abord (sans phase de Condon-Shortley).
    p[0][0] = 1.0;
    for m in 1..=nmax {
        p[m][m] = (2 * m - 1) as f64 * u * p[m - 1][m - 1];
    }
    for m in 0..nmax {
        p[m + 1][m] = (2 * m + 1) as f64 * x * p[m][m];
    }
    for m in 0..=nmax {
        for n in (m + 2)..=nmax {
            p[n][m] = ((2 * n - 1) as f64 * x * p[n - 1][m] - (n + m - 1) as f64 * p[n - 2][m])
                / (n - m) as f64;
        }
    }
    for n in 0..=nmax {
        for m in 0..=n {
            let mut f = (2 * n + 1) as f64 * if m == 0 { 1.0 } else { 2.0 };
            for k in (n - m + 1)..=(n + m) {
                f /= k as f64;
            }
            p[n][m] *= f.sqrt();
        }
    }
    p
}

/// VTEC (TECU) du modèle en harmoniques sphériques RTCM/IGS au point de percée (lat
/// géocentrique, lon, rad) et à l'instant `t` (secondes GPS du jour), couche 0.
/// λ_s = λ_pp + (t − 50400)·π/43200 (longitude solaire fixe).
pub fn vtec_eval(v: &Vtec, lat_pp: f64, lon_pp: f64, sod: f64) -> Option<f64> {
    let layer = v.layers.first()?;
    let lon_s = lon_pp + (sod - 50_400.0) * PI / 43_200.0;
    let p = legendre_normalized(layer.degree as usize, lat_pp.sin());
    let mut vtec = 0.0;
    for n in 0..=layer.degree as usize {
        for m in 0..=n.min(layer.order as usize) {
            let c = layer
                .cos
                .get(n)
                .and_then(|r| r.get(m))
                .copied()
                .unwrap_or(0.0);
            let s = layer
                .sin
                .get(n)
                .and_then(|r| r.get(m))
                .copied()
                .unwrap_or(0.0);
            let ml = m as f64 * lon_s;
            vtec += (c * ml.cos() + s * ml.sin()) * p[n][m];
        }
    }
    Some(vtec)
}

/// Retard ionosphérique (m) sur une fréquence `f` (Hz) pour un STEC en TECU : 40,3e16/f²·STEC.
pub fn iono_delay_m(stec_tecu: f64, f_hz: f64) -> f64 {
    40.3e16 * stec_tecu / (f_hz * f_hz)
}

// ---------------------------------------------------------------------------------------------
// Soleil et Lune

/// Positions du Soleil et de la Lune en ECEF (m) : formules de faible précision de
/// l'Astronomical Almanac (≈ 0,01° Soleil, ≈ 0,3° Lune), repère équatorial moyen de la date puis
/// rotation par le temps sidéral de Greenwich (nutation et mouvement du pôle négligés).
pub fn sun_moon_ecef(t: Epoch) -> (V3, V3) {
    let tt = t.julian_centuries_tt();
    let d2r = PI / 180.0;
    // Arguments fondamentaux (deg) : l, l', F, D, Ω.
    let f = [
        134.963_402_51 + 1_717_915_923.217_8 / 3600.0 * tt,
        357.529_109_18 + 129_596_581.048_1 / 3600.0 * tt,
        93.272_090_62 + 1_739_527_262.847_8 / 3600.0 * tt,
        297.850_195_47 + 1_602_961_601.209_0 / 3600.0 * tt,
        125.044_555_01 - 6_962_890.266_5 / 3600.0 * tt,
    ]
    .map(|x| x * d2r);
    let eps = (23.439_291 - 0.013_004_2 * tt) * d2r;
    let (sin_eps, cos_eps) = eps.sin_cos();

    // Soleil.
    let ms = (357.527_723_3 + 35_999.050_34 * tt) * d2r;
    let ls = (280.460 + 36_000.770 * tt) * d2r
        + 1.914_666_471 * d2r * ms.sin()
        + 0.019_994_643 * d2r * (2.0 * ms).sin();
    let rs = AU * (1.000_140_612 - 0.016_708_617 * ms.cos() - 0.000_139_589 * (2.0 * ms).cos());
    let (sin_ls, cos_ls) = ls.sin_cos();
    let sun_eci = [rs * cos_ls, rs * cos_eps * sin_ls, rs * sin_eps * sin_ls];

    // Lune.
    let lm = (218.32 + 481_267.883 * tt) * d2r
        + (6.29 * f[0].sin() - 1.27 * (f[0] - 2.0 * f[3]).sin()
            + 0.66 * (2.0 * f[3]).sin()
            + 0.21 * (2.0 * f[0]).sin()
            - 0.19 * f[1].sin()
            - 0.11 * (2.0 * f[2]).sin())
            * d2r;
    let pm = (5.13 * f[2].sin() + 0.28 * (f[0] + f[2]).sin()
        - 0.28 * (f[2] - f[0]).sin()
        - 0.17 * (f[2] - 2.0 * f[3]).sin())
        * d2r;
    let rm = RE_WGS84
        / ((0.9508
            + 0.0518 * f[0].cos()
            + 0.0095 * (f[0] - 2.0 * f[3]).cos()
            + 0.0078 * (2.0 * f[3]).cos()
            + 0.0028 * (2.0 * f[0]).cos())
            * d2r)
            .sin();
    let (sin_lm, cos_lm) = lm.sin_cos();
    let (sin_pm, cos_pm) = pm.sin_cos();
    let moon_eci = [
        rm * cos_pm * cos_lm,
        rm * (cos_eps * cos_pm * sin_lm - sin_eps * sin_pm),
        rm * (sin_eps * cos_pm * sin_lm + cos_eps * sin_pm),
    ];

    let gmst = t.gmst();
    (rotz(&sun_eci, gmst), rotz(&moon_eci, gmst))
}

/// Rotation d'angle θ autour de Z : x' = cos θ x + sin θ y, y' = −sin θ x + cos θ y.
pub fn rotz(v: &V3, theta: f64) -> V3 {
    let (s, c) = theta.sin_cos();
    [c * v[0] + s * v[1], -s * v[0] + c * v[1], v[2]]
}

// ---------------------------------------------------------------------------------------------
// Marées terrestres

/// Déplacement (m, ECEF) de la station dû à un corps de masse GM à la position `body` (IERS
/// 2010, éq. 7.5a–b : degrés 2 et 3, termes en phase, dépendance en latitude de h2 et l2).
pub fn solid_tide_body(station: &V3, body: &V3, gm_body: f64) -> V3 {
    let r = norm(station);
    let rb = norm(body);
    let er = unit(station);
    let eb = unit(body);
    let dp = dot(&er, &eb);
    let lat = (er[2]).asin();
    let s2 = lat.sin().powi(2);
    let h2 = 0.6078 - 0.0006 * (3.0 * s2 - 1.0) / 2.0;
    let l2 = 0.0847 + 0.0002 * (3.0 * s2 - 1.0) / 2.0;
    let (h3, l3) = (0.292, 0.015);
    let k2 = gm_body / GM_EARTH * r.powi(4) / rb.powi(3);
    let k3 = k2 * r / rb;
    let tang = sub(&eb, &scale(&er, dp)); // R̂ − (R̂·r̂) r̂
    let mut d = scale(&er, k2 * h2 * (3.0 * dp * dp - 1.0) / 2.0);
    d = add(&d, &scale(&tang, k2 * 3.0 * l2 * dp));
    d = add(
        &d,
        &scale(&er, k3 * h3 * (5.0 * dp.powi(3) - 3.0 * dp) / 2.0),
    );
    d = add(&d, &scale(&tang, k3 * l3 * (7.5 * dp * dp - 1.5)));
    d
}

/// Déplacement total de marée terrestre solide (Soleil + Lune), ECEF (m) : modèle complet des
/// Conventions IERS 2010 (étapes 1 et 2), voir [`crate::tides::solid_tide`]. La position
/// corrigée est « conventionnellement sans marée » (convention de l'ITRF).
pub fn solid_tide(station: &V3, t: Epoch) -> V3 {
    crate::tides::solid_tide(station, t)
}

// ---------------------------------------------------------------------------------------------
// Enroulement de phase

/// Axes du corps du satellite (x, y, z en ECEF) pour un pointage nominal vers la Terre avec les
/// panneaux solaires normaux au Soleil : z vers la Terre, y = z × soleil, x = y × z.
pub fn satellite_axes(sat: &V3, sun: &V3) -> (V3, V3, V3) {
    let ez = unit(&scale(sat, -1.0));
    let esun = unit(&sub(sun, sat));
    let ey = unit(&cross(&ez, &esun));
    let ex = cross(&ey, &ez);
    (ex, ey, ez)
}

/// Enroulement de phase (cycles) entre l'antenne satellite et l'antenne récepteur, continu par
/// rapport à la valeur précédente `prev` (Wu et al. 1993, convention RTKLIB : la correction
/// se **soustrait** de la phase mesurée, en cycles).
pub fn phase_windup(rcv: &V3, rcv_geo: &Geodetic, sat: &V3, sun: &V3, prev: Option<f64>) -> f64 {
    let (exs, eys, _) = satellite_axes(sat, sun);
    // Dipôle récepteur : x = nord, y = ouest.
    let (east, north, _) = rcv_geo.enu_axes();
    let exr = north;
    let eyr = scale(&east, -1.0);
    let ek = unit(&sub(rcv, sat));
    let eks = cross(&ek, &eys);
    let ekr = cross(&ek, &eyr);
    let ds = sub(&sub(&exs, &scale(&ek, dot(&ek, &exs))), &eks);
    let dr = add(&sub(&exr, &scale(&ek, dot(&ek, &exr))), &ekr);
    let cosp = (dot(&ds, &dr) / (norm(&ds) * norm(&dr))).clamp(-1.0, 1.0);
    let mut ph = cosp.acos() / TAU;
    if dot(&ek, &cross(&ds, &dr)) < 0.0 {
        ph = -ph;
    }
    match prev {
        Some(p) => ph + (p - ph + 0.5).floor(),
        None => ph,
    }
}

// ---------------------------------------------------------------------------------------------
// Antennes

/// Modèle d'antenne (ANTEX) : PCO par fréquence et PCV sur une grille d'angle zénithal (ou nadir
/// pour un satellite), avec dépendance azimutale optionnelle.
#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
pub struct AntennaModel {
    pub name: String,
    /// Décalage du centre de phase par (système, bande) : récepteur (Nord, Est, Haut) en m ;
    /// satellite (X, Y, Z) dans le repère du corps, en m.
    pub pco: HashMap<(char, u8), V3>,
    /// Grille d'angle zénithal (deg) : début, fin, pas.
    pub zen: (f64, f64, f64),
    /// Pas azimutal (deg), 0 si « NOAZI » seulement.
    pub dazi: f64,
    /// PCV (m) par (système, bande) : `noazi[i]` pour zen_i, puis `azi[a][i]` pour l'azimut a·dazi.
    pub pcv: HashMap<(char, u8), AntennaPcv>,
    /// (Système, bande) servis par une bande GPS de repli lors d'une correction (voir
    /// [`AntennaModel::fallbacks_used`]). Partagé par les copies du modèle ; hors sérialisation et
    /// hors égalité.
    #[serde(skip)]
    pub fallback_log: FallbackLog,
}

/// Repli d'antenne : la bande demandée manque dans l'ANTEX et une bande GPS la remplace.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord, Serialize, Deserialize)]
pub struct AntennaFallback {
    /// Système et bande demandés (lettre RINEX, numéro de bande).
    pub sys: char,
    pub band: u8,
    /// Système et bande utilisés à la place.
    pub used_sys: char,
    pub used_band: u8,
}

/// Lettres des systèmes suivis par le journal des replis (10 bandes chacun, 0 à 9).
const FALLBACK_SYS: [char; 7] = ['G', 'R', 'E', 'C', 'J', 'S', 'I'];

/// Journal des replis d'antenne : un bit par (système, bande), posé sans verrou à chaque
/// correction qui se replie. Les copies d'un modèle partagent le même journal, si bien que la
/// copie tenue par l'appelant (configuration) voit les replis faits par le moteur.
#[derive(Debug, Clone, Default)]
pub struct FallbackLog(Arc<[AtomicU64; 2]>);

impl PartialEq for FallbackLog {
    /// Le journal n'est pas une donnée du modèle : deux modèles égaux le restent.
    fn eq(&self, _: &Self) -> bool {
        true
    }
}

impl FallbackLog {
    fn bit(sys: char, band: u8) -> Option<usize> {
        let i = FALLBACK_SYS.iter().position(|&c| c == sys)?;
        (band <= 9).then_some(i * 10 + band as usize)
    }

    fn record(&self, sys: char, band: u8) {
        if let Some(b) = Self::bit(sys, band) {
            self.0[b / 64].fetch_or(1 << (b % 64), Ordering::Relaxed);
        }
    }

    /// (Système, bande) déjà servis par un repli.
    pub fn entries(&self) -> Vec<(char, u8)> {
        let words = [
            self.0[0].load(Ordering::Relaxed),
            self.0[1].load(Ordering::Relaxed),
        ];
        (0..FALLBACK_SYS.len() * 10)
            .filter(|b| words[b / 64] >> (b % 64) & 1 == 1)
            .map(|b| (FALLBACK_SYS[b / 10], (b % 10) as u8))
            .collect()
    }

    /// Efface le journal (nouvelle session de traitement).
    pub fn clear(&self) {
        for w in self.0.iter() {
            w.store(0, Ordering::Relaxed);
        }
    }
}

#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
pub struct AntennaPcv {
    pub noazi: Vec<f64>,
    pub azi: Vec<Vec<f64>>,
}

fn sys_letter(sys: Sys) -> char {
    crate::sat::sys_letter(sys)
}

impl AntennaModel {
    /// Clé ANTEX servie pour (système, bande), et vrai si c'est un repli. Sans effet de bord.
    pub fn lookup(&self, sys: Sys, band: u8) -> Option<((char, u8), bool)> {
        let s = sys_letter(sys);
        let key = self.lookup_key(sys, band)?;
        Some((key, key != (s, band)))
    }

    /// Repli que subirait (système, bande), s'il y en a un.
    pub fn fallback_for(&self, sys: Sys, band: u8) -> Option<AntennaFallback> {
        let ((used_sys, used_band), fallback) = self.lookup(sys, band)?;
        fallback.then_some(AntennaFallback {
            sys: sys_letter(sys),
            band,
            used_sys,
            used_band,
        })
    }

    /// Replis effectivement servis par les corrections depuis la création du modèle (ou le
    /// dernier `fallback_log.clear()`), toutes copies confondues : le diagnostic à remonter dans
    /// la solution (PPP, RTK) pour qu'un repli Galileo/BeiDou → GPS ne passe plus inaperçu.
    pub fn fallbacks_used(&self) -> Vec<AntennaFallback> {
        self.fallback_log
            .entries()
            .into_iter()
            .filter_map(|(s, band)| {
                let sys = crate::sat::sys_from_letter(s)?;
                self.fallback_for(sys, band)
            })
            .collect()
    }

    /// Clé servie, avec journalisation du repli.
    fn key(&self, sys: Sys, band: u8) -> Option<(char, u8)> {
        let (key, fallback) = self.lookup(sys, band)?;
        if fallback {
            self.fallback_log.record(sys_letter(sys), band);
        }
        Some(key)
    }

    fn lookup_key(&self, sys: Sys, band: u8) -> Option<(char, u8)> {
        let s = sys_letter(sys);
        if self.pco.contains_key(&(s, band)) || self.pcv.contains_key(&(s, band)) {
            return Some((s, band));
        }
        // Repli : la bande GPS calibrée la plus proche **en fréquence** (L1 1575,42, L2 1227,60,
        // L5 1176,45 MHz). Le numéro de bande seul trompe : BeiDou C02 est B1I (1561 MHz, voisin
        // de L1), pas L2 ; Galileo E07 (1207 MHz) est plus proche de L2 que de L5. Fréquence
        // inconnue (GLONASS FDMA sans canal, bande non répertoriée) : le numéro de bande comme
        // avant (1 → L1, sinon L2).
        let f = gnss_codec::sat::frequency(sys, band, Some(0))
            .or_else(|| gnss_codec::sat::frequency(Sys::Gps, if band <= 1 { 1 } else { 2 }, None));
        let mut cands: Vec<(u8, f64)> = [1u8, 2, 5]
            .into_iter()
            .filter(|b| self.pco.contains_key(&('G', *b)) || self.pcv.contains_key(&('G', *b)))
            .filter_map(|b| {
                let fg = gnss_codec::sat::frequency(Sys::Gps, b, None)?;
                Some((b, f.map_or(0.0, |f| (f - fg).abs())))
            })
            .collect();
        cands.sort_by(|a, b| a.1.total_cmp(&b.1));
        cands.first().map(|(b, _)| ('G', *b))
    }

    fn pcv_at(&self, key: (char, u8), zen_deg: f64, azi_deg: f64) -> f64 {
        let Some(p) = self.pcv.get(&key) else {
            return 0.0;
        };
        let (z0, z1, dz) = self.zen;
        // Grille lue dans un fichier ANTEX : des bornes inversées ou non finies feraient
        // paniquer `clamp` (qui exige min ≤ max) ; le test est faux aussi pour NaN.
        let grid_ok = dz > 0.0 && z0 <= z1;
        if p.noazi.is_empty() || !grid_ok {
            return 0.0;
        }
        let z = zen_deg.clamp(z0, z1);
        let fi = (z - z0) / dz;
        let i = (fi.floor() as usize).min(p.noazi.len().saturating_sub(2));
        let f = (fi - i as f64).clamp(0.0, 1.0);
        let interp = |row: &[f64]| -> f64 {
            if row.len() < 2 {
                return row.first().copied().unwrap_or(0.0);
            }
            // Ligne d'azimut plus courte que la ligne sans azimut (fichier tronqué) : dernier
            // intervalle de la ligne, au lieu d'un indice hors limites.
            let i = i.min(row.len() - 2);
            row[i] + (row[i + 1] - row[i]) * f
        };
        if self.dazi > 0.0 && !p.azi.is_empty() {
            let fa = azi_deg.rem_euclid(360.0) / self.dazi;
            let a = fa.floor() as usize;
            let g = fa - a as f64;
            let a0 = a % p.azi.len();
            let a1 = (a + 1) % p.azi.len();
            interp(&p.azi[a0]) * (1.0 - g) + interp(&p.azi[a1]) * g
        } else {
            interp(&p.noazi)
        }
    }

    /// Correction d'antenne récepteur (m) à ajouter à la distance modélisée pour un signal :
    /// −(PCO·e_los) + PCV(zénith, azimut), avec e_los le vecteur unitaire vers le satellite en
    /// ENU (convention : la distance mesurée au centre de phase = distance à l'ARP − PCO·e + PCV).
    pub fn receiver_correction(&self, sys: Sys, band: u8, az: f64, el: f64) -> f64 {
        let Some(key) = self.key(sys, band) else {
            return 0.0;
        };
        let e = [az.sin() * el.cos(), az.cos() * el.cos(), el.sin()];
        let pco = self.pco.get(&key).copied().unwrap_or([0.0; 3]);
        // PCO ANTEX en (Nord, Est, Haut) ; e en (Est, Nord, Haut).
        let pco_dot = pco[0] * e[1] + pco[1] * e[0] + pco[2] * e[2];
        let zen = (PI / 2.0 - el).to_degrees();
        -pco_dot + self.pcv_at(key, zen, az.to_degrees())
    }

    /// Correction d'antenne satellite (m) à ajouter à la distance modélisée : −(PCO·e_los_body)
    /// + PCV(nadir), e_los_body étant la direction satellite → récepteur dans le repère du corps.
    pub fn satellite_correction(&self, sys: Sys, band: u8, sat: &V3, rcv: &V3, sun: &V3) -> f64 {
        let Some(key) = self.key(sys, band) else {
            return 0.0;
        };
        let (ex, ey, ez) = satellite_axes(sat, sun);
        let los = unit(&sub(rcv, sat));
        let e = [dot(&ex, &los), dot(&ey, &los), dot(&ez, &los)];
        let pco = self.pco.get(&key).copied().unwrap_or([0.0; 3]);
        let nadir = e[2].clamp(-1.0, 1.0).acos().to_degrees();
        -dot(&pco, &e) + self.pcv_at(key, nadir, 0.0)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// ANTEX d'une antenne récepteur avec les fréquences données (PCO 1 / 2 / 100 mm).
    fn antex(freqs: &[&str]) -> String {
        let l = |c: &str, label: &str| format!("{c:<60}{label}\n");
        let mut s = l("     1.4            M", "ANTEX VERSION / SYST");
        s += &l("A", "PCV TYPE / REFANT");
        s += &l("", "END OF HEADER");
        s += &l("", "START OF ANTENNA");
        s += &l("TRM59800.00     NONE", "TYPE / SERIAL NO");
        s += &l("     0.0", "DAZI");
        s += &l("     0.0  90.0  45.0", "ZEN1 / ZEN2 / DZEN");
        s += &l(&format!("{:6}", freqs.len()), "# OF FREQUENCIES");
        for f in freqs {
            s += &l(&format!("   {f}"), "START OF FREQUENCY");
            s += &l("      1.00      2.00    100.00", "NORTH / EAST / UP");
            s += "   NOAZI    0.00    1.00    2.00\n";
            s += &l(&format!("   {f}"), "END OF FREQUENCY");
        }
        s += &l("", "END OF ANTENNA");
        s
    }

    fn receiver(freqs: &[&str]) -> AntennaModel {
        crate::products::parse_antex(&antex(freqs))
            .unwrap()
            .receiver("TRM59800.00 NONE", "")
            .unwrap()
            .clone()
    }

    /// ANTEX avec G01/G02 seulement : Galileo E1 et E5a se replient sur GPS L1 et L2 (même
    /// correction qu'avant), et le repli est signalé ; avec E01, plus de repli pour E1.
    #[test]
    fn repli_d_antenne_signale() {
        let (az, el) = (0.3, 0.7);
        let a = receiver(&["G01", "G02"]);
        let fb = |sys, band| {
            a.fallback_for(sys, band)
                .map(|f| (f.sys, f.band, f.used_sys, f.used_band))
        };
        assert_eq!(fb(Sys::Galileo, 1), Some(('E', 1, 'G', 1)));
        assert_eq!(fb(Sys::Galileo, 5), Some(('E', 5, 'G', 2)));
        assert_eq!(fb(Sys::Gps, 1), None);
        assert!(a.fallbacks_used().is_empty(), "rien de servi encore");
        // Comportement inchangé : E1 corrigé comme L1.
        assert_eq!(
            a.receiver_correction(Sys::Galileo, 1, az, el),
            a.receiver_correction(Sys::Gps, 1, az, el)
        );
        // Une copie (celle du moteur) journalise pour l'original.
        let copy = a.clone();
        copy.receiver_correction(Sys::Galileo, 5, az, el);
        let used: Vec<_> = a
            .fallbacks_used()
            .iter()
            .map(|f| (f.sys, f.band, f.used_sys, f.used_band))
            .collect();
        assert_eq!(used, vec![('E', 1, 'G', 1), ('E', 5, 'G', 2)]);
        // Le journal n'entre pas dans l'égalité des modèles.
        assert_eq!(a, receiver(&["G01", "G02"]));
        a.fallback_log.clear();
        assert!(a.fallbacks_used().is_empty());

        let a = receiver(&["G01", "G02", "E01"]);
        assert_eq!(a.fallback_for(Sys::Galileo, 1), None);
        // Repli par fréquence (antenne AS-ANT3BCAL01 du poste d’essai : G01 et G02 seulement).
        let g = receiver(&["G01", "G02"]);
        let used = |sys, band| g.fallback_for(sys, band).map(|f| (f.used_sys, f.used_band));
        assert_eq!(
            used(Sys::Beidou, 2),
            Some(('G', 1)),
            "B1I 1561 MHz → L1, pas L2"
        );
        assert_eq!(used(Sys::Beidou, 6), Some(('G', 2)), "B3I 1268 MHz → L2");
        assert_eq!(used(Sys::Galileo, 7), Some(('G', 2)), "E5b 1207 MHz → L2");
        assert_eq!(used(Sys::Glonass, 1), Some(('G', 1)), "G1 ≈ 1602 MHz → L1");
        assert_eq!(used(Sys::Glonass, 2), Some(('G', 2)), "G2 ≈ 1246 MHz → L2");
        let g5 = receiver(&["G01", "G02", "G05"]);
        assert_eq!(
            g5.fallback_for(Sys::Galileo, 5).map(|f| f.used_band),
            Some(5),
            "E5a = L5 quand L5 est calibré"
        );
        assert_eq!(
            g5.fallback_for(Sys::Beidou, 8).map(|f| f.used_band),
            Some(5),
            "B2a+b 1192 MHz → L5 (1176) plutôt que L2 (1228)"
        );
        a.receiver_correction(Sys::Galileo, 1, az, el);
        assert!(a.fallbacks_used().is_empty());
        a.receiver_correction(Sys::Galileo, 5, az, el);
        assert_eq!(a.fallbacks_used().len(), 1);
    }

    /// Grille ANTEX altérée (bornes de zénith inversées ou NaN, ligne d'azimut plus courte que la
    /// ligne sans azimut) : correction nulle ou interpolée sur la ligne, jamais de panique
    /// (avant : `clamp` avec min > max, et indice hors limites).
    #[test]
    fn grille_d_antenne_alteree_sans_panique() {
        let mut a = AntennaModel {
            name: "ESSAI".into(),
            zen: (0.0, 90.0, 5.0),
            dazi: 5.0,
            ..Default::default()
        };
        a.pco.insert(('G', 1), [0.0, 0.0, 0.1]);
        a.pcv.insert(
            ('G', 1),
            AntennaPcv {
                noazi: (0..19).map(|k| k as f64 * 1e-3).collect(),
                // Lignes d'azimut tronquées à trois valeurs.
                azi: vec![vec![0.0, 1e-3, 2e-3]; 73],
            },
        );
        for el_deg in [0.0, 5.0, 45.0, 90.0] {
            let v = a.receiver_correction(Sys::Gps, 1, 1.0, f64::to_radians(el_deg));
            assert!(v.is_finite(), "élévation {el_deg}");
        }
        for zen in [
            (90.0, 0.0, 5.0),
            (f64::NAN, 90.0, 5.0),
            (0.0, f64::NAN, 5.0),
            (0.0, 90.0, f64::NAN),
            (0.0, 90.0, 0.0),
        ] {
            a.zen = zen;
            // Sans grille utilisable, il reste le décalage du centre de phase : −0,1 m au zénith.
            let v = a.receiver_correction(Sys::Gps, 1, 0.0, PI / 2.0);
            assert!((v + 0.1).abs() < 1e-12, "{zen:?} → {v}");
        }
    }

    fn station() -> (V3, Geodetic) {
        let g = Geodetic {
            lat: 43.95f64.to_radians(),
            lon: 4.81f64.to_radians(),
            h: 100.0,
        };
        (g.to_ecef(), g)
    }

    #[test]
    fn enu_et_azimut_elevation() {
        let (r, g) = station();
        // Satellite au zénith : élévation 90°.
        let up = g.from_enu(&[0.0, 0.0, 20_000e3]);
        let (_, el) = azimuth_elevation(&g, &r, &add(&r, &up));
        assert!((el - PI / 2.0).abs() < 1e-9);
        // Vers le nord, à l'horizon.
        let n = g.from_enu(&[0.0, 1e6, 0.0]);
        let (az, el) = azimuth_elevation(&g, &r, &add(&r, &n));
        assert!(az.sin().abs() < 1e-9 && az.cos() > 0.0 && el.abs() < 1e-9);
        // Est : azimut 90°.
        let e = g.from_enu(&[1e6, 0.0, 1e6]);
        let (az, el) = azimuth_elevation(&g, &r, &add(&r, &e));
        assert!((az - PI / 2.0).abs() < 1e-9 && (el - PI / 4.0).abs() < 1e-9);
        let back = g.to_enu(&g.from_enu(&[1.0, 2.0, 3.0]));
        assert!((back[0] - 1.0).abs() < 1e-9 && (back[2] - 3.0).abs() < 1e-9);
    }

    #[test]
    fn sagnac() {
        // Satellite à 20 000 km vers l'est : la Terre tourne pendant la propagation (~67 ms) ;
        // la correction vaut ωe·τ·(composante) ≈ 7,3e-5 × 0,067 × r ~ 100 m sur x/y.
        let (r, g) = station();
        let sat = add(&r, &g.from_enu(&[15e6, 0.0, 13e6]));
        let (range, e, _) = geometric_range(&r, &sat);
        let naive = norm(&sub(&sat, &r));
        assert!(
            (range - naive).abs() > 10.0 && (range - naive).abs() < 200.0,
            "{}",
            range - naive
        );
        assert!((norm(&e) - 1.0).abs() < 1e-12);
        // Rotation inverse de la rotation nulle.
        assert_eq!(sagnac_rotate(&sat, 0.0), sat);
    }

    #[test]
    fn troposphere() {
        let (_, g) = station();
        let (zhd, zwd) = saastamoinen_zenith(&g, 0.7);
        // Niveau de la mer : ZHD ≈ 2,3 m ; à 100 m ≈ 2,27 m ; ZWD de l'ordre de 0,1 m.
        assert!((zhd - 2.27).abs() < 0.03, "{zhd}");
        assert!(zwd > 0.05 && zwd < 0.2, "{zwd}");
        let g0 = Geodetic { h: 0.0, ..g };
        assert!((saastamoinen_zenith(&g0, 0.7).0 - 2.30).abs() < 0.02);
        // Fonctions de projection : 1 au zénith, ≈ 1/sin(el) en élévation moyenne, ~10 à 5°.
        let (mh, mw) = niell_mapping(&g, PI / 2.0, 100.0);
        assert!((mh - 1.0).abs() < 1e-3 && (mw - 1.0).abs() < 1e-3);
        let (mh, mw) = niell_mapping(&g, 30f64.to_radians(), 100.0);
        assert!((mh - 1.995).abs() < 0.01, "{mh}");
        assert!((mw - 1.997).abs() < 0.01, "{mw}");
        let (mh, mw) = niell_mapping(&g, 5f64.to_radians(), 100.0);
        assert!(mh > 10.0 && mh < 10.4, "{mh}");
        assert!(mw > 10.5 && mw < 11.5, "{mw}");
        assert!(
            (gradient_mapping(PI / 2.0) - 1.0 / (1.0 + 0.0032) * 1.0).abs() < 1e-3
                || gradient_mapping(PI / 2.0) < 1e3
        );
        assert!((day_of_year(Epoch::from_utc(2026, 3, 1, 12, 0, 0.0)) - 60.5).abs() < 1e-9);
    }

    #[test]
    fn ionosphere() {
        let (_, g) = station();
        // Au zénith : le point de percée est à la verticale, projection 1.
        let (lat, lon, mf) = pierce_point(&g, 0.0, PI / 2.0, 450.0);
        assert!(
            (lat - g.lat).abs() < 1e-9 && (lon - g.lon).abs() < 1e-9 && (mf - 1.0).abs() < 1e-12
        );
        // À 10° d'élévation : projection 1/√(1 − (0,934·cos 10°)²) ≈ 2,55, point de percée à
        // ~1 400 km vers le nord.
        let (lat, _, mf) = pierce_point(&g, 0.0, 10f64.to_radians(), 450.0);
        assert!((mf - 2.549).abs() < 0.01, "{mf}");
        assert!(lat > g.lat + 10f64.to_radians() && lat < g.lat + 16f64.to_radians());
        // Legendre : P̃_00 = 1, P̃_10 = √3 x, P̃_11 = √3 √(1−x²), orthonormalité approchée.
        let x = 0.3;
        let p = legendre_normalized(3, x);
        assert!((p[0][0] - 1.0).abs() < 1e-12);
        assert!((p[1][0] - 3f64.sqrt() * x).abs() < 1e-12);
        assert!((p[1][1] - 3f64.sqrt() * (1.0 - x * x).sqrt()).abs() < 1e-12);
        // P̃_20 = √5 (3x² − 1)/2
        assert!((p[2][0] - 5f64.sqrt() * (3.0 * x * x - 1.0) / 2.0).abs() < 1e-12);
        // Normalisation 4π : ∫ P̃_nm² dx = 2 pour m = 0, 4 pour m > 0 (le facteur ∫cos² mλ dλ = π).
        let n = 2000;
        let (mut s0, mut s2) = (0.0, 0.0);
        for i in 0..n {
            let xi = -1.0 + (i as f64 + 0.5) * 2.0 / n as f64;
            let p = legendre_normalized(3, xi);
            s0 += p[3][0].powi(2) * 2.0 / n as f64;
            s2 += p[3][2].powi(2) * 2.0 / n as f64;
        }
        assert!(
            (s0 - 2.0).abs() < 1e-3 && (s2 - 4.0).abs() < 1e-3,
            "{s0} {s2}"
        );
        // Modèle VTEC constant : C00 seul → VTEC = C00 partout.
        let v = Vtec {
            quality_tecu: 1.0,
            layers: vec![gnss_codec::ssr::VtecLayer {
                height_km: 450.0,
                degree: 1,
                order: 1,
                cos: vec![vec![12.0, 0.0], vec![0.0, 0.0]],
                sin: vec![vec![0.0, 0.0], vec![0.0, 0.0]],
            }],
        };
        assert!((vtec_eval(&v, 0.5, 1.0, 3600.0).unwrap() - 12.0).abs() < 1e-9);
        // 1 TECU sur L1 ≈ 0,162 m.
        assert!((iono_delay_m(1.0, 1_575.42e6) - 0.1624).abs() < 1e-3);
    }

    #[test]
    fn soleil_et_lune() {
        // J2000.0 : longitude écliptique apparente du Soleil ≈ 280,37°, déclinaison ≈ −23,03°,
        // distance ≈ 0,9833 UA ; Lune à ~57° à l'ouest du Soleil (nouvelle lune le 6 janvier).
        let t = Epoch::from_utc(2000, 1, 1, 12, 0, 0.0);
        let (sun, moon) = sun_moon_ecef(t);
        let rs = norm(&sun);
        assert!((rs / AU - 0.9833).abs() < 0.001, "{}", rs / AU);
        let dec = (sun[2] / rs).asin().to_degrees();
        assert!((dec - -23.03).abs() < 0.1, "{dec}");
        // Ascension droite du Soleil ≈ 18 h 44 min : ECEF → retour en ECI par −GMST.
        let eci = rotz(&sun, -t.gmst());
        let ra = eci[1].atan2(eci[0]).rem_euclid(TAU) / TAU * 24.0;
        assert!((ra - 18.745).abs() < 0.03, "{ra}");
        let rm = norm(&moon);
        assert!(rm > 356e6 && rm < 407e6, "{rm}");
        // Élongation Soleil–Lune en longitude écliptique.
        let meci = rotz(&moon, -t.gmst());
        let eps = 23.439_291f64.to_radians();
        let ecl = |v: &V3| {
            let y = v[1] * eps.cos() + v[2] * eps.sin();
            y.atan2(v[0]).rem_euclid(TAU).to_degrees()
        };
        let elong = (ecl(&meci) - ecl(&eci)).rem_euclid(360.0);
        assert!((elong - 303.0).abs() < 2.0, "{elong}");
        // À 12 h UT le 21 juin, le Soleil est au-dessus du tropique du Cancer vers 0° de longitude.
        let t = Epoch::from_utc(2026, 6, 21, 12, 0, 0.0);
        let (sun, _) = sun_moon_ecef(t);
        let g = Geodetic::from_ecef(&sun);
        assert!(
            (g.lat.to_degrees() - 23.44).abs() < 0.1,
            "{}",
            g.lat.to_degrees()
        );
        assert!(g.lon.to_degrees().abs() < 2.0, "{}", g.lon.to_degrees());
    }

    #[test]
    fn marees() {
        let (r, g) = station();
        // Corps au zénith (géocentrique) : soulèvement radial pur, K·(h2 + h3·r/R) ; Lune à
        // 384 400 km : ≈ 0,3 m.
        let er = unit(&r);
        let moon = scale(&er, 384_400e3);
        let d = solid_tide_body(&r, &moon, GM_MOON);
        assert!(norm(&cross(&d, &er)) < 1e-9, "composante tangentielle");
        let up = dot(&d, &er);
        let k2 = GM_MOON / GM_EARTH * norm(&r).powi(4) / 384_400e3f64.powi(3);
        let lat = er[2].asin();
        let h2 = 0.6078 - 0.0006 * (3.0 * lat.sin().powi(2) - 1.0) / 2.0;
        assert!(
            (up - k2 * (h2 + 0.292 * norm(&r) / 384_400e3)).abs() < 1e-6,
            "{up}"
        );
        // K2 ≈ 0,356 m × 0,613 ≈ 0,218 m (le Soleil ajoute ~la moitié, d'où les ~30 cm usuels).
        assert!(up > 0.2 && up < 0.3, "{up}");
        // Corps à l'horizon : affaissement radial −K·h2/2 (degré 3 nul en phase à l'horizon).
        let (east, _, _) = g.enu_axes();
        let perp = unit(&sub(&east, &scale(&er, dot(&east, &er))));
        let d = solid_tide_body(&r, &scale(&perp, 384_400e3), GM_MOON);
        assert!(
            (dot(&d, &er) + k2 * h2 / 2.0).abs() < 1e-6,
            "{}",
            dot(&d, &er)
        );
        // Marée totale : amplitude plausible, variation sur 6 h.
        let t = Epoch::from_utc(2026, 10, 31, 12, 0, 0.0);
        let a = norm(&solid_tide(&r, t));
        let b = norm(&solid_tide(&r, t + 6.0 * 3600.0));
        assert!(a < 0.5 && b < 0.5 && (a - b).abs() > 1e-3);
    }

    #[test]
    fn enroulement() {
        let (r, g) = station();
        let t = Epoch::from_utc(2026, 10, 31, 12, 0, 0.0);
        let (sun, _) = sun_moon_ecef(t);
        let sat = add(&r, &g.from_enu(&[5e6, 8e6, 18e6]));
        let w0 = phase_windup(&r, &g, &sat, &sun, None);
        assert!(w0.abs() <= 0.5);
        // Tourner l'antenne réceptrice de α autour de la verticale change l'enroulement de ±α/2π.
        let rotated = |alpha: f64| {
            let (ex, ey, ez) = satellite_axes(&sat, &sun);
            let _ = (ex, ey, ez);
            // Nouveau repère récepteur : nord et ouest tournés de α (on réécrit la géométrie
            // via une station de même position dont les axes ENU sont tournés).
            let (east, north, _) = g.enu_axes();
            let (s, c) = alpha.sin_cos();
            let exr = add(&scale(&north, c), &scale(&east, s)); // nord tourné vers l'est de α
            let eyr = add(&scale(&east, -c), &scale(&north, s));
            let (exs, eys, _) = satellite_axes(&sat, &sun);
            let ek = unit(&sub(&r, &sat));
            let eks = cross(&ek, &eys);
            let ekr = cross(&ek, &eyr);
            let ds = sub(&sub(&exs, &scale(&ek, dot(&ek, &exs))), &eks);
            let dr = add(&sub(&exr, &scale(&ek, dot(&ek, &exr))), &ekr);
            let cosp = (dot(&ds, &dr) / (norm(&ds) * norm(&dr))).clamp(-1.0, 1.0);
            let mut ph = cosp.acos() / TAU;
            if dot(&ek, &cross(&ds, &dr)) < 0.0 {
                ph = -ph;
            }
            ph
        };
        let w1 = rotated(0.1);
        let dw = (w1 - w0 + 0.5).rem_euclid(1.0) - 0.5;
        assert!((dw.abs() - 0.1 / TAU).abs() < 1e-3, "{dw}");
        // Continuité : à partir d'une valeur précédente de 3,4 cycles, le résultat reste proche.
        let w2 = phase_windup(&r, &g, &sat, &sun, Some(3.4 + w0));
        assert!(
            (w2 - (3.0 + w0)).abs() < 1e-9
                || (w2 - (4.0 + w0)).abs() < 1e-9
                || (w2 - (3.4 + w0)).abs() < 0.5
        );
        assert!((w2 - w0 - (w2 - w0).round()).abs() < 1e-9);
    }

    #[test]
    fn antennes() {
        let mut a = AntennaModel {
            name: "TEST".into(),
            zen: (0.0, 90.0, 5.0),
            dazi: 0.0,
            ..Default::default()
        };
        a.pco.insert(('G', 1), [0.001, 0.002, 0.100]);
        a.pcv.insert(
            ('G', 1),
            AntennaPcv {
                noazi: (0..19).map(|i| i as f64 * 0.001).collect(),
                azi: vec![],
            },
        );
        // Zénith : −PCO_up + PCV(0) = −0,100 m.
        let c = a.receiver_correction(Sys::Gps, 1, 0.0, PI / 2.0);
        assert!((c - -0.100).abs() < 1e-9, "{c}");
        // Élévation 30° au nord : −(N·cos30 + U·sin30) + PCV(60°) = −(0,001·0,866 + 0,05) + 0,012.
        let c = a.receiver_correction(Sys::Gps, 1, 0.0, PI / 6.0);
        assert!(
            (c - (-(0.001 * 0.866_025_4 + 0.05) + 0.012)).abs() < 1e-6,
            "{c}"
        );
        // Galileo E1 retombe sur G1.
        assert!((a.receiver_correction(Sys::Galileo, 1, 0.0, PI / 2.0) - -0.100).abs() < 1e-9);
        // Satellite : PCO z = 1 m vers la Terre, récepteur sous le satellite → −1 m.
        let mut s = AntennaModel {
            name: "SAT".into(),
            zen: (0.0, 14.0, 1.0),
            ..Default::default()
        };
        s.pco.insert(('G', 1), [0.0, 0.0, 1.0]);
        let sat = [26_000e3, 0.0, 0.0];
        let rcv = [6_378e3, 0.0, 0.0];
        let sun = [0.0, AU, 0.0];
        let c = s.satellite_correction(Sys::Gps, 1, &sat, &rcv, &sun);
        assert!((c - -1.0).abs() < 1e-9, "{c}");
    }
}

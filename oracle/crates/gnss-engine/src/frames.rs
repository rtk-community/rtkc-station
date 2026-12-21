//! Repères de référence : passage des solutions PPP (IGS20 ≈ ITRF2020, à l'époque de la mesure)
//! vers le repère des coordonnées déclarées des bases.
//!
//! En Europe, les coordonnées des stations sont en ETRS89 (réalisation ETRF2000) : RGF93 v2b est
//! ETRF2000 à l'époque 2019.0 (IGN). ETRS89 étant lié à la plaque eurasienne, il s'écarte de l'ITRF
//! d'environ 2,5 cm par an depuis 1989 : près d'un mètre en 2026. Comparer une solution PPP brute à
//! une coordonnée ETRF2000 donnerait donc un « déplacement » fictif de l'ordre du mètre.
//!
//! Transformation ITRF2020 → ETRF2000 : EPSG 10586 (EUREF Technical Note 1, mars 2024), Helmert à
//! 14 paramètres, convention « position vector », paramètres à l'époque 2015.0. Les vitesses
//! intra-plaques résiduelles en ETRF2000 (≲ 1 mm/an en France métropolitaine) sont négligées : la
//! coordonnée ETRF2000 obtenue à l'époque t vaut à l'époque de référence de RGF93 v2b (2019.0) à
//! quelques millimètres près.

use crate::models::V3;
use crate::time::Epoch;

pub mod rtcm;

/// Repère des coordonnées de référence d'une base.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RefFrame {
    /// ITRF2020 / IGS20 à l'époque de la mesure : la solution PPP telle quelle.
    Itrf2020,
    /// ETRF2000 (ETRS89), dont RGF93 v2b (ETRF2000 @ 2019.0).
    Etrf2000,
}

impl RefFrame {
    /// `ITRF2020`, `IGS20`, `ITRF` → ITRF2020 ; `ETRF2000`, `ETRS89`, `RGF93`, `RGF93V2B` → ETRF2000.
    pub fn parse(s: &str) -> Option<Self> {
        let k: String = s
            .chars()
            .filter(|c| c.is_ascii_alphanumeric())
            .collect::<String>()
            .to_ascii_uppercase();
        match k.as_str() {
            "ITRF2020" | "IGS20" | "ITRF" | "WGS84" => Some(Self::Itrf2020),
            "ETRF2000" | "ETRS89" | "RGF93" | "RGF93V2" | "RGF93V2B" => Some(Self::Etrf2000),
            _ => None,
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Self::Itrf2020 => "ITRF2020",
            Self::Etrf2000 => "ETRF2000",
        }
    }

    /// Exprime une position ITRF2020 (époque `t`) dans ce repère.
    pub fn from_itrf2020(self, p: &V3, t: Epoch) -> V3 {
        match self {
            Self::Itrf2020 => *p,
            Self::Etrf2000 => itrf2020_to_etrf2000(p, decimal_year(t)),
        }
    }

    /// Inverse de [`from_itrf2020`](Self::from_itrf2020).
    pub fn to_itrf2020(self, p: &V3, t: Epoch) -> V3 {
        match self {
            Self::Itrf2020 => *p,
            Self::Etrf2000 => etrf2000_to_itrf2020(p, decimal_year(t)),
        }
    }
}

/// Année décimale UTC (assez précise pour des paramètres qui varient de quelques 0,1 mm/an).
pub fn decimal_year(t: Epoch) -> f64 {
    // J2000.0 = 2000-01-01 12:00 TT ; l'écart TT/UTC (~69 s) est sans effet ici.
    2000.0 + (t.mjd_utc() - 51544.5) / 365.25
}

const MAS: f64 = 1e-3 / 3600.0 * std::f64::consts::PI / 180.0;

/// Paramètres EPSG 10586 à l'époque 2015.0 : T (m), R (mas), D (ppb), et leurs dérivées par an.
const T0: [f64; 3] = [0.0538, 0.0518, -0.0822];
const TD: [f64; 3] = [0.0001, 0.0, -0.0017];
const R0: [f64; 3] = [2.106, 12.740, -20.592];
const RD: [f64; 3] = [0.081, 0.490, -0.792];
const D0: f64 = 2.25;
const DD: f64 = 0.11;
const EPOCH0: f64 = 2015.0;

/// Helmert « position vector » : X' = X + T + D·X + R×X, avec R = [[0,-rz,ry],[rz,0,-rx],[-ry,rx,0]].
fn helmert(p: &V3, t: &V3, r: &V3, d: f64) -> V3 {
    [
        p[0] + t[0] + d * p[0] - r[2] * p[1] + r[1] * p[2],
        p[1] + t[1] + r[2] * p[0] + d * p[1] - r[0] * p[2],
        p[2] + t[2] - r[1] * p[0] + r[0] * p[1] + d * p[2],
    ]
}

fn params(year: f64) -> (V3, V3, f64) {
    let dt = year - EPOCH0;
    let t = [T0[0] + TD[0] * dt, T0[1] + TD[1] * dt, T0[2] + TD[2] * dt];
    let r = [
        (R0[0] + RD[0] * dt) * MAS,
        (R0[1] + RD[1] * dt) * MAS,
        (R0[2] + RD[2] * dt) * MAS,
    ];
    (t, r, (D0 + DD * dt) * 1e-9)
}

/// ITRF2020 à l'époque `year` → ETRF2000 à la même époque.
pub fn itrf2020_to_etrf2000(p: &V3, year: f64) -> V3 {
    let (t, r, d) = params(year);
    helmert(p, &t, &r, d)
}

/// ETRF2000 → ITRF2020 à l'époque `year` (inverse exact par deux itérations).
pub fn etrf2000_to_itrf2020(p: &V3, year: f64) -> V3 {
    let mut x = *p;
    for _ in 0..3 {
        let y = itrf2020_to_etrf2000(&x, year);
        for i in 0..3 {
            x[i] -= y[i] - p[i];
        }
    }
    x
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Point fictif (45° N, 4° E, 200 m). Valeurs de référence : PROJ 9.8.1, EPSG 9988 → 7930
    /// (« ITRF2020 to ETRF2000 (1) »).
    const P: V3 = [4506727.331382301, 315141.0745822487, 4487489.830222157];

    #[test]
    fn itrf2020_vers_etrf2000_comme_proj() {
        for (year, want) in [
            (
                2019.0,
                [4506727.753819725, 315140.5552252618, 4487489.435822481],
            ),
            (
                2026.84,
                [4506727.85155487, 315140.4060131396, 4487489.343398731],
            ),
        ] {
            let got = itrf2020_to_etrf2000(&P, year);
            for i in 0..3 {
                assert!(
                    (got[i] - want[i]).abs() < 1e-4,
                    "{year} axe {i} : {} / {}",
                    got[i],
                    want[i]
                );
            }
        }
    }

    #[test]
    fn aller_retour() {
        let e = itrf2020_to_etrf2000(&P, 2026.84);
        let back = etrf2000_to_itrf2020(&e, 2026.84);
        for i in 0..3 {
            assert!((back[i] - P[i]).abs() < 1e-6);
        }
        // Près d'un mètre d'écart en 2026 : la raison d'être de ce module.
        let d = crate::models::norm(&crate::models::sub(&e, &P));
        assert!(d > 0.9 && d < 1.1, "{d}");
    }

    #[test]
    fn noms() {
        assert_eq!(RefFrame::parse("RGF93 v2b"), Some(RefFrame::Etrf2000));
        assert_eq!(RefFrame::parse("igs20"), Some(RefFrame::Itrf2020));
        assert_eq!(RefFrame::parse("NAD83"), None);
        let t = Epoch::from_utc(2019, 1, 1, 0, 0, 0.0);
        assert!((decimal_year(t) - 2019.0).abs() < 0.002);
    }
}

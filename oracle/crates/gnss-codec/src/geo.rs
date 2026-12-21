//! Conversions géodésiques WGS84/GRS80 et distances.

use serde::{Deserialize, Serialize};

const A: f64 = 6_378_137.0;
const F: f64 = 1.0 / 298.257_223_563;
const E2: f64 = F * (2.0 - F);

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct Ecef {
    pub x: f64,
    pub y: f64,
    pub z: f64,
}

#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct Llh {
    /// Degrés.
    pub lat: f64,
    /// Degrés.
    pub lon: f64,
    /// Hauteur ellipsoïdale, mètres.
    pub h: f64,
}

pub fn ecef_to_llh(p: Ecef) -> Llh {
    let lon = p.y.atan2(p.x);
    let r = (p.x * p.x + p.y * p.y).sqrt();
    let mut lat = p.z.atan2(r * (1.0 - E2));
    let mut h = 0.0;
    for _ in 0..10 {
        let s = lat.sin();
        let n = A / (1.0 - E2 * s * s).sqrt();
        h = r / lat.cos() - n;
        let new_lat = p.z.atan2(r * (1.0 - E2 * n / (n + h)));
        if (new_lat - lat).abs() < 1e-13 {
            lat = new_lat;
            break;
        }
        lat = new_lat;
    }
    Llh {
        lat: lat.to_degrees(),
        lon: lon.to_degrees(),
        h,
    }
}

pub fn llh_to_ecef(p: Llh) -> Ecef {
    let (lat, lon) = (p.lat.to_radians(), p.lon.to_radians());
    let n = A / (1.0 - E2 * lat.sin().powi(2)).sqrt();
    Ecef {
        x: (n + p.h) * lat.cos() * lon.cos(),
        y: (n + p.h) * lat.cos() * lon.sin(),
        z: (n * (1.0 - E2) + p.h) * lat.sin(),
    }
}

/// Distance 3D entre deux points ECEF, en mètres.
pub fn ecef_distance(a: Ecef, b: Ecef) -> f64 {
    ((a.x - b.x).powi(2) + (a.y - b.y).powi(2) + (a.z - b.z).powi(2)).sqrt()
}

/// Écart Est/Nord/Haut (mètres) de `b` par rapport à `a`.
pub fn enu_delta(a: Ecef, b: Ecef) -> (f64, f64, f64) {
    let ref_llh = ecef_to_llh(a);
    let (lat, lon) = (ref_llh.lat.to_radians(), ref_llh.lon.to_radians());
    let (dx, dy, dz) = (b.x - a.x, b.y - a.y, b.z - a.z);
    let e = -lon.sin() * dx + lon.cos() * dy;
    let n = -lat.sin() * lon.cos() * dx - lat.sin() * lon.sin() * dy + lat.cos() * dz;
    let u = lat.cos() * lon.cos() * dx + lat.cos() * lon.sin() * dy + lat.sin() * dz;
    (e, n, u)
}

/// Distance orthodromique (km) entre deux couples lat/lon en degrés.
pub fn haversine_km(lat1: f64, lon1: f64, lat2: f64, lon2: f64) -> f64 {
    let (p1, p2) = (lat1.to_radians(), lat2.to_radians());
    let dp = p2 - p1;
    let dl = (lon2 - lon1).to_radians();
    let a = (dp / 2.0).sin().powi(2) + p1.cos() * p2.cos() * (dl / 2.0).sin().powi(2);
    2.0 * 6371.0088 * a.sqrt().asin()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn aller_retour_ecef_llh() {
        let p = Llh {
            lat: 43.949_317,
            lon: 4.805_528,
            h: 87.3,
        };
        let back = ecef_to_llh(llh_to_ecef(p));
        assert!((back.lat - p.lat).abs() < 1e-9);
        assert!((back.lon - p.lon).abs() < 1e-9);
        assert!((back.h - p.h).abs() < 1e-4);
    }

    #[test]
    fn enu_et_distances() {
        let a = llh_to_ecef(Llh {
            lat: 46.0,
            lon: 2.0,
            h: 100.0,
        });
        let b = llh_to_ecef(Llh {
            lat: 46.0,
            lon: 2.0,
            h: 100.05,
        });
        let (e, n, u) = enu_delta(a, b);
        assert!(e.abs() < 1e-6 && n.abs() < 1e-6 && (u - 0.05).abs() < 1e-6);
        assert!((ecef_distance(a, b) - 0.05).abs() < 1e-6);
        // Paris - Lyon ≈ 392 km.
        let d = haversine_km(48.8566, 2.3522, 45.7640, 4.8357);
        assert!((d - 392.0).abs() < 3.0, "{d}");
    }
}

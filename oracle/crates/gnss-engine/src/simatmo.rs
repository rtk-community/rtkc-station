//! Atmosphère commune d'un réseau simulé (chantier C-4, étape 2, `docs/rtk-reseau.md`).
//!
//! Le simulateur d'origine donnait à chaque récepteur sa propre atmosphère : une ionosphère qui
//! ne dépendait que de l'heure locale, une humidité identique partout. Deux bases éloignées ne
//! voyaient donc rien de ce que le RTK réseau doit mesurer. Ce module décrit **un seul champ**,
//! fonction du lieu et de l'heure, que tous les récepteurs d'un réseau simulé (bases et rovers)
//! interrogent : au même endroit et au même instant, ils voient la même chose.
//!
//! - **Ionosphère** : contenu vertical (VTEC, en TECU) sur une couche mince, somme d'un plan
//!   (valeur au centre, pentes est et nord), d'une dérive dans le temps, d'une bosse lisse qui
//!   peut se déplacer et d'une onde qui se propage. Le contenu oblique (STEC) s'en déduit par la
//!   fonction de projection habituelle de la couche mince ; le retard sur chaque fréquence
//!   (`models::iono_delay_m`) retarde le code et avance la phase.
//! - **Troposphère** : retard zénithal hydrostatique (Saastamoinen à la hauteur du récepteur,
//!   plus un écart de pression qui varie avec le lieu) et retard zénithal humide (plan, variation
//!   lente dans le temps, décroissance exponentielle avec la hauteur), projetés par les fonctions
//!   de Niell, plus des pentes en azimut (Chen et Herring).
//!
//! **Coordonnées planes du réseau** (`Atmosphere::plane_km`) : est = R·cos(lat₀)·(lon − lon₀),
//! nord = R·(lat − lat₀), R = 6371 km. Elles sont linéaires en latitude et longitude : un champ
//! « plan » l'est exactement dans ces coordonnées, et quiconque veut refaire le calcul (banc
//! Python, cœur réseau) n'a que cette formule à reprendre.
//!
//! **Deux géométries pour l'ionosphère** (`IonoRays`) :
//! - `Shell` (défaut, réaliste) : chaque récepteur a son point de percée et son obliquité. Même
//!   avec un champ vertical plan, le retard oblique d'un satellite n'est alors pas tout à fait
//!   plan d'un récepteur à l'autre (l'obliquité change avec l'élévation) : c'est la limite
//!   physique de l'interpolation par plan.
//! - `Parallel` (essais d'acceptation) : tous les récepteurs voient le satellite dans la
//!   direction où le voit le centre du réseau ; le point de percée d'un récepteur est celui du
//!   centre, translaté de la position du récepteur. Un champ vertical plan donne alors, pour
//!   chaque satellite, un retard oblique **exactement** plan en fonction de la position du
//!   récepteur : trois bases suffisent à retrouver la valeur en tout point.
//!
//! Tout est déterministe : aucun tirage au hasard, le champ ne dépend que de ses paramètres.

use crate::models::{
    azimuth_elevation, gradient_mapping, niell_mapping, pierce_point, saastamoinen_zenith,
    Geodetic, V3,
};
use crate::time::Epoch;
use serde::{Deserialize, Serialize};
use std::f64::consts::{PI, TAU};

/// Rayon (km) de la sphère des coordonnées planes du réseau.
pub const PLANE_RADIUS_KM: f64 = 6371.0;
/// Pression de l'atmosphère standard au niveau de la mer (hPa), celle de `saastamoinen_zenith`.
const P0_HPA: f64 = 1013.25;

/// Direction des rayons pour la traversée de la couche ionosphérique (voir l'en-tête du module).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum IonoRays {
    /// Couche mince réelle : point de percée et obliquité propres à chaque récepteur.
    #[default]
    Shell,
    /// Rayons parallèles à ceux du centre du réseau : champ plan exactement plan par satellite.
    Parallel,
}

/// Bosse lisse (gaussienne) de VTEC, qui peut se déplacer à vitesse constante.
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct IonoBump {
    /// Hauteur de la bosse en son centre (TECU ; négative : un creux).
    pub amplitude_tecu: f64,
    /// Centre à l'instant de référence, en coordonnées planes du réseau (km).
    pub east_km: f64,
    pub north_km: f64,
    /// Rayon (km) : écart-type de la gaussienne.
    pub radius_km: f64,
    /// Vitesse du centre (km/h).
    pub speed_east_kmh: f64,
    pub speed_north_kmh: f64,
}

/// Onde plane de VTEC qui se propage (perturbation ionosphérique itinérante).
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct IonoWave {
    pub amplitude_tecu: f64,
    pub wavelength_km: f64,
    pub period_s: f64,
    /// Direction de propagation (degrés depuis le nord, vers l'est).
    pub azimuth_deg: f64,
}

/// Champ ionosphérique : VTEC (TECU) sur une couche mince.
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct IonoField {
    /// Hauteur de la couche mince (km).
    pub shell_km: f64,
    /// VTEC au-dessus du centre du réseau à l'instant de référence (TECU).
    pub vtec_tecu: f64,
    /// Pentes vers l'est et vers le nord (TECU par 100 km).
    pub grad_east: f64,
    pub grad_north: f64,
    /// Dérive dans le temps, la même partout (TECU par heure).
    pub drift_tecu_h: f64,
    pub bump: Option<IonoBump>,
    pub wave: Option<IonoWave>,
    pub rays: IonoRays,
}

impl Default for IonoField {
    /// Journée calme des latitudes moyennes : 15 TECU, +0,5 TECU/100 km vers l'est,
    /// −1 TECU/100 km vers le nord (soit ≈ 1,8 mm par km sur L1 : l'ordre de grandeur des
    /// « 2 ppm » que suppose la ligne de base du moteur), +1 TECU par heure.
    fn default() -> Self {
        IonoField {
            shell_km: 450.0,
            vtec_tecu: 15.0,
            grad_east: 0.5,
            grad_north: -1.0,
            drift_tecu_h: 1.0,
            bump: None,
            wave: None,
            rays: IonoRays::Shell,
        }
    }
}

/// Champ troposphérique : retards zénithaux humide et hydrostatique, pentes en azimut.
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct TropoField {
    /// Retard zénithal humide au centre du réseau, à sa hauteur, à l'instant de référence (m).
    pub zwd_m: f64,
    /// Pentes du retard humide vers l'est et vers le nord (m par 100 km).
    pub grad_east: f64,
    pub grad_north: f64,
    /// Variation lente dans le temps, la même partout : amplitude (m) et période (s).
    pub zwd_amplitude: f64,
    pub zwd_period_s: f64,
    /// Hauteur d'échelle de l'humidité (m) : le retard humide est divisé par e tous les
    /// `wet_scale_height_m` mètres de montée.
    pub wet_scale_height_m: f64,
    /// Écart de pression à l'atmosphère standard, ramené au niveau de la mer : valeur au centre
    /// (hPa) et pentes vers l'est et le nord (hPa par 100 km). 1 hPa ≈ 2,3 mm de retard zénithal.
    pub pressure_hpa: f64,
    pub pressure_east: f64,
    pub pressure_north: f64,
    /// Pentes troposphériques en azimut (m), nord et est, communes à tout le réseau : le retard
    /// oblique reçoit `gradient_mapping(el)·(G_n·cos az + G_e·sin az)`.
    pub gradient_north_m: f64,
    pub gradient_east_m: f64,
}

impl Default for TropoField {
    /// Temps ordinaire : 12 cm d'humidité au zénith, +5 mm/100 km vers l'est, +3 mm/100 km vers
    /// le nord, ±2 cm en 6 h (comme le simulateur d'origine), hauteur d'échelle de 2 km, pression
    /// standard, pas de pente en azimut.
    fn default() -> Self {
        TropoField {
            zwd_m: 0.12,
            grad_east: 0.005,
            grad_north: 0.003,
            zwd_amplitude: 0.02,
            zwd_period_s: 21_600.0,
            wet_scale_height_m: 2000.0,
            pressure_hpa: 0.0,
            pressure_east: 0.0,
            pressure_north: 0.0,
            gradient_north_m: 0.0,
            gradient_east_m: 0.0,
        }
    }
}

/// Ionosphère vue d'un récepteur vers un satellite.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct IonoSample {
    /// Contenu oblique (TECU) : `vtec × mapping`.
    pub stec: f64,
    /// Contenu vertical au point de percée (TECU).
    pub vtec: f64,
    /// Fonction de projection (obliquité).
    pub mapping: f64,
    /// Point de percée, en coordonnées planes du réseau (km).
    pub pp_east_km: f64,
    pub pp_north_km: f64,
}

/// Atmosphère commune : un champ, fonction du lieu et de l'heure, pour tous les récepteurs.
#[derive(Debug, Clone, Copy, PartialEq, Serialize, Deserialize)]
pub struct Atmosphere {
    /// Centre du réseau : origine des coordonnées planes, et hauteur de référence de l'humidité.
    pub origin: Geodetic,
    /// Instant de référence (dérive, bosse, onde, variation de l'humidité).
    pub t0: Epoch,
    pub iono: IonoField,
    pub tropo: TropoField,
}

impl Atmosphere {
    /// Atmosphère par défaut (journée calme) autour d'un centre, à partir d'un instant.
    pub fn new(origin: Geodetic, t0: Epoch) -> Self {
        Atmosphere {
            origin,
            t0,
            iono: IonoField::default(),
            tropo: TropoField::default(),
        }
    }

    /// Coordonnées planes du réseau (est, nord, en km) d'un point donné par sa latitude et sa
    /// longitude (rad).
    pub fn plane_km(&self, lat: f64, lon: f64) -> (f64, f64) {
        // Écart de longitude ramené dans ]−π, π] (réseau à cheval sur l'antiméridien).
        let dlon = (lon - self.origin.lon + PI).rem_euclid(TAU) - PI;
        (
            PLANE_RADIUS_KM * self.origin.lat.cos() * dlon,
            PLANE_RADIUS_KM * (lat - self.origin.lat),
        )
    }

    /// Point de coordonnées planes (est, nord, km) et de hauteur `h` (m) : l'inverse de
    /// `plane_km`.
    pub fn geodetic_at(&self, east_km: f64, north_km: f64, h: f64) -> Geodetic {
        Geodetic {
            lat: self.origin.lat + north_km / PLANE_RADIUS_KM,
            lon: self.origin.lon + east_km / (PLANE_RADIUS_KM * self.origin.lat.cos()),
            h,
        }
    }

    /// VTEC (TECU) à l'instant `t` au point de coordonnées planes (est, nord, km).
    pub fn vtec(&self, t: Epoch, east_km: f64, north_km: f64) -> f64 {
        let f = &self.iono;
        let dt = t.diff(self.t0);
        let mut v = f.vtec_tecu
            + (f.grad_east * east_km + f.grad_north * north_km) / 100.0
            + f.drift_tecu_h * dt / 3600.0;
        if let Some(b) = &f.bump {
            let de = east_km - (b.east_km + b.speed_east_kmh * dt / 3600.0);
            let dn = north_km - (b.north_km + b.speed_north_kmh * dt / 3600.0);
            let r2 = b.radius_km * b.radius_km;
            if r2 > 0.0 {
                v += b.amplitude_tecu * (-(de * de + dn * dn) / (2.0 * r2)).exp();
            }
        }
        if let Some(w) = &f.wave {
            if w.wavelength_km > 0.0 && w.period_s > 0.0 {
                let (s, c) = w.azimuth_deg.to_radians().sin_cos();
                let along = east_km * s + north_km * c;
                v += w.amplitude_tecu * (TAU * (along / w.wavelength_km - dt / w.period_s)).sin();
            }
        }
        v
    }

    /// Ionosphère vue du récepteur `rcv` vers un satellite, à l'instant `t`. `az`, `el` (rad) :
    /// direction du satellite vue du récepteur ; `sat_ecef` : position du satellite (ECEF), qui
    /// ne sert qu'en rayons parallèles, pour la direction vue du centre. Pour que le champ soit
    /// exactement plan, tous les récepteurs doivent alors donner la même position (le simulateur
    /// prend celle du satellite à l'instant nominal de l'époque).
    pub fn iono(&self, t: Epoch, rcv: &Geodetic, az: f64, el: f64, sat_ecef: &V3) -> IonoSample {
        let (e, n, mapping) = match self.iono.rays {
            IonoRays::Shell => {
                let (lat_pp, lon_pp, mf) = pierce_point(rcv, az, el, self.iono.shell_km);
                let (e, n) = self.plane_km(lat_pp, lon_pp);
                (e, n, mf)
            }
            IonoRays::Parallel => {
                let o = &self.origin;
                let (az0, el0) = azimuth_elevation(o, &o.to_ecef(), sat_ecef);
                let (lat_pp, lon_pp, mf) = pierce_point(o, az0, el0, self.iono.shell_km);
                let (e0, n0) = self.plane_km(lat_pp, lon_pp);
                let (er, nr) = self.plane_km(rcv.lat, rcv.lon);
                (e0 + er, n0 + nr, mf)
            }
        };
        let vtec = self.vtec(t, e, n);
        IonoSample {
            stec: vtec * mapping,
            vtec,
            mapping,
            pp_east_km: e,
            pp_north_km: n,
        }
    }

    /// Retard zénithal humide (m) à l'instant `t`, au point de coordonnées planes (est, nord, km),
    /// **à la hauteur du centre du réseau** : la part du champ qui ne dépend pas de la hauteur du
    /// récepteur. Elle est plane quand l'humidité l'est.
    pub fn zwd_reference(&self, t: Epoch, east_km: f64, north_km: f64) -> f64 {
        let f = &self.tropo;
        let mut z = f.zwd_m + (f.grad_east * east_km + f.grad_north * north_km) / 100.0;
        if f.zwd_period_s > 0.0 {
            z += f.zwd_amplitude * (TAU * t.diff(self.t0) / f.zwd_period_s).sin();
        }
        z
    }

    /// Facteur de hauteur de l'humidité : le retard humide à la hauteur `h` (m) vaut celui de la
    /// hauteur du centre multiplié par ce facteur.
    pub fn wet_height_factor(&self, h: f64) -> f64 {
        let scale = self.tropo.wet_scale_height_m;
        if scale > 0.0 {
            (-(h - self.origin.h) / scale).exp()
        } else {
            1.0
        }
    }

    /// Retards zénithaux (hydrostatique, humide), en m, du récepteur `rcv` à l'instant `t`.
    pub fn zenith(&self, t: Epoch, rcv: &Geodetic) -> (f64, f64) {
        let f = &self.tropo;
        let (e, n) = self.plane_km(rcv.lat, rcv.lon);
        // Saastamoinen est proportionnel à la pression : un écart de pression au niveau de la
        // mer change le retard hydrostatique dans le même rapport, à toute hauteur.
        let dp = f.pressure_hpa + (f.pressure_east * e + f.pressure_north * n) / 100.0;
        let zhd = saastamoinen_zenith(rcv, 0.7).0 * (1.0 + dp / P0_HPA);
        let zwd = self.zwd_reference(t, e, n) * self.wet_height_factor(rcv.h);
        (zhd, zwd)
    }

    /// Part du retard oblique due aux pentes en azimut (m), dans la direction (`az`, `el`), rad.
    pub fn tropo_gradient(&self, az: f64, el: f64) -> f64 {
        let f = &self.tropo;
        if f.gradient_north_m == 0.0 && f.gradient_east_m == 0.0 {
            return 0.0;
        }
        gradient_mapping(el) * (f.gradient_north_m * az.cos() + f.gradient_east_m * az.sin())
    }

    /// Retard troposphérique oblique (m) du récepteur `rcv` dans la direction (`az`, `el`), rad,
    /// à l'instant `t` ; `doy` : jour de l'année (fonctions de projection de Niell).
    pub fn tropo(&self, t: Epoch, rcv: &Geodetic, az: f64, el: f64, doy: f64) -> f64 {
        let (zhd, zwd) = self.zenith(t, rcv);
        let (mh, mw) = niell_mapping(rcv, el, doy);
        zhd * mh + zwd * mw + self.tropo_gradient(az, el)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::models::iono_delay_m;

    fn atmosphere() -> Atmosphere {
        Atmosphere::new(
            Geodetic {
                lat: 43.6f64.to_radians(),
                lon: 1.4f64.to_radians(),
                h: 150.0,
            },
            Epoch::from_utc(2026, 10, 31, 10, 0, 0.0),
        )
    }

    /// Les coordonnées planes s'inversent exactement, et valent bien des kilomètres : 0,1° de
    /// latitude font 11,1 km vers le nord, 0,1° de longitude 8,05 km vers l'est à 43,6° nord.
    #[test]
    fn coordonnees_planes() {
        let a = atmosphere();
        let (e, n) = a.plane_km(a.origin.lat + 0.1f64.to_radians(), a.origin.lon);
        assert!(e.abs() < 1e-12 && (n - 11.119).abs() < 1e-3, "{e} {n}");
        let (e, n) = a.plane_km(a.origin.lat, a.origin.lon + 0.1f64.to_radians());
        assert!(n.abs() < 1e-12 && (e - 8.052).abs() < 1e-3, "{e} {n}");
        let g = a.geodetic_at(37.5, -62.25, 420.0);
        let (e, n) = a.plane_km(g.lat, g.lon);
        assert!(
            (e - 37.5).abs() < 1e-9 && (n + 62.25).abs() < 1e-9,
            "{e} {n}"
        );
        assert_eq!(g.h, 420.0);
        // À cheval sur l'antiméridien : l'écart de longitude reste petit.
        let mut b = a;
        b.origin.lon = 179.95f64.to_radians();
        let (e, _) = b.plane_km(b.origin.lat, (-179.95f64).to_radians());
        assert!((e - 8.052).abs() < 1e-3, "{e}");
    }

    /// Champ vertical : plan, dérive, bosse qui se déplace, onde qui se propage.
    #[test]
    fn champ_vertical() {
        let mut a = atmosphere();
        let t0 = a.t0;
        // Plan : 15 TECU au centre, +0,5 par 100 km vers l'est, −1 vers le nord, +1 par heure.
        assert_eq!(a.vtec(t0, 0.0, 0.0), 15.0);
        assert!((a.vtec(t0, 100.0, 0.0) - 15.5).abs() < 1e-12);
        assert!((a.vtec(t0, 0.0, 50.0) - 14.5).abs() < 1e-12);
        assert!((a.vtec(t0 + 1800.0, 0.0, 0.0) - 15.5).abs() < 1e-12);
        // Bosse de 4 TECU, rayon 30 km, centrée 60 km à l'ouest, qui avance de 120 km/h vers
        // l'est : elle passe au-dessus du centre au bout d'une demi-heure.
        a.iono.drift_tecu_h = 0.0;
        a.iono.bump = Some(IonoBump {
            amplitude_tecu: 4.0,
            east_km: -60.0,
            north_km: 0.0,
            radius_km: 30.0,
            speed_east_kmh: 120.0,
            speed_north_kmh: 0.0,
        });
        assert!((a.vtec(t0, -60.0, 0.0) - (15.0 - 0.3 + 4.0)).abs() < 1e-12);
        assert!((a.vtec(t0 + 1800.0, 0.0, 0.0) - 19.0).abs() < 1e-9);
        let au_loin = a.vtec(t0, 200.0, 0.0) - 16.0;
        assert!(au_loin.abs() < 1e-9, "{au_loin}");
        // Onde de 0,5 TECU, 200 km de longueur d'onde, 20 min de période, qui va vers l'est :
        // un quart de longueur d'onde à l'est, la crête ; elle y revient une période plus tard.
        a.iono.bump = None;
        a.iono.wave = Some(IonoWave {
            amplitude_tecu: 0.5,
            wavelength_km: 200.0,
            period_s: 1200.0,
            azimuth_deg: 90.0,
        });
        assert!((a.vtec(t0, 50.0, 0.0) - (15.25 + 0.5)).abs() < 1e-12);
        assert!((a.vtec(t0 + 1200.0, 50.0, 33.0) - (15.25 - 0.33 + 0.5)).abs() < 1e-9);
        assert!((a.vtec(t0 + 300.0, 100.0, 0.0) - (15.5 + 0.5)).abs() < 1e-9);
    }

    /// Couche mince : au zénith, le contenu oblique est le contenu vertical au-dessus du
    /// récepteur ; vers l'horizon, l'obliquité approche 3. Le retard est plus fort sur les
    /// fréquences basses (rapport des carrés des fréquences).
    #[test]
    fn couche_mince_et_frequences() {
        let a = atmosphere();
        let rcv = a.geodetic_at(20.0, 30.0, 100.0);
        let sat = [0.0; 3];
        let zenith = a.iono(a.t0, &rcv, 0.3, PI / 2.0, &sat);
        assert!((zenith.mapping - 1.0).abs() < 1e-12);
        assert!((zenith.stec - a.vtec(a.t0, 20.0, 30.0)).abs() < 1e-9);
        let bas = a.iono(a.t0, &rcv, 0.0, 10f64.to_radians(), &sat);
        assert!(bas.mapping > 2.4 && bas.mapping < 2.7, "{}", bas.mapping);
        // À 10° d'élévation plein nord, le point de percée est ≈ 1400 km plus au nord.
        assert!(
            bas.pp_north_km > 1200.0 && bas.pp_north_km < 1600.0,
            "{}",
            bas.pp_north_km
        );
        assert!((bas.pp_east_km - 20.0).abs() < 1.0, "{}", bas.pp_east_km);
        let (f1, f2) = (1_575.42e6, 1_227.60e6);
        let r = iono_delay_m(bas.stec, f2) / iono_delay_m(bas.stec, f1);
        assert!((r - (f1 / f2) * (f1 / f2)).abs() < 1e-12);
        // 1 TECU ≈ 16,2 cm sur L1.
        assert!((iono_delay_m(1.0, f1) - 0.1624).abs() < 1e-4);
    }

    /// Rayons parallèles : le contenu oblique d'un satellite est exactement plan en fonction de
    /// la position du récepteur ; avec la vraie couche mince, il ne l'est qu'à peu près.
    #[test]
    fn rayons_paralleles_exactement_plans() {
        let mut a = atmosphere();
        let o = a.origin;
        // Satellite à ≈ 20 200 km d'altitude, vu vers le sud-est.
        let sat = Geodetic {
            lat: o.lat - 0.5,
            lon: o.lon + 0.6,
            h: 20_200_000.0,
        }
        .to_ecef();
        let stec = |a: &Atmosphere, e: f64, n: f64| {
            let g = a.geodetic_at(e, n, 200.0);
            let (az, el) = azimuth_elevation(&g, &g.to_ecef(), &sat);
            a.iono(a.t0 + 600.0, &g, az, el, &sat).stec
        };
        // Écart entre la valeur au milieu de deux points distants de 80 km et la moyenne des
        // deux valeurs : nul pour un plan.
        let courbure = |a: &Atmosphere| {
            stec(a, 0.0, 0.0) - 0.5 * (stec(a, -30.0, -26.0) + stec(a, 30.0, 26.0))
        };
        a.iono.rays = IonoRays::Parallel;
        let c = courbure(&a);
        assert!(c.abs() < 1e-12, "rayons parallèles : {c} TECU");
        // La pente du plan est celle du champ vertical, multipliée par l'obliquité au centre.
        let (az0, el0) = azimuth_elevation(&o, &o.to_ecef(), &sat);
        let mf = pierce_point(&o, az0, el0, a.iono.shell_km).2;
        let pente = stec(&a, 100.0, 0.0) - stec(&a, 0.0, 0.0);
        assert!((pente - 0.5 * mf).abs() < 1e-9, "{pente} {mf}");
        a.iono.rays = IonoRays::Shell;
        let c = courbure(&a);
        assert!(c.abs() > 1e-6 && c.abs() < 0.05, "couche mince : {c} TECU");
    }

    /// Troposphère : l'humidité suit le plan et décroît avec la hauteur, la pression change la
    /// part hydrostatique, les pentes en azimut s'opposent d'un côté à l'autre du ciel.
    #[test]
    fn troposphere() {
        let mut a = atmosphere();
        let t = a.t0;
        let centre = a.geodetic_at(0.0, 0.0, a.origin.h);
        let (zhd, zwd) = a.zenith(t, &centre);
        assert!((zwd - 0.12).abs() < 1e-12);
        assert_eq!(zhd, saastamoinen_zenith(&centre, 0.7).0);
        assert!(zhd > 2.2 && zhd < 2.35, "{zhd}");
        // 100 km à l'est : +5 mm ; 2 km plus haut : divisé par e ; un quart de période : +2 cm.
        let est = a.geodetic_at(100.0, 0.0, a.origin.h);
        assert!((a.zenith(t, &est).1 - 0.125).abs() < 1e-12);
        let haut = a.geodetic_at(0.0, 0.0, a.origin.h + 2000.0);
        assert!((a.zenith(t, &haut).1 - 0.12 / std::f64::consts::E).abs() < 1e-12);
        assert!((a.zenith(t + 5400.0, &centre).1 - 0.14).abs() < 1e-12);
        // La part hydrostatique baisse avec la hauteur (≈ 2,7 cm pour 100 m).
        let plus_haut = a.geodetic_at(0.0, 0.0, a.origin.h + 100.0);
        let d = zhd - a.zenith(t, &plus_haut).0;
        assert!(d > 0.02 && d < 0.035, "{d}");
        // +10 hPa : +2,3 cm au niveau de la mer, un peu moins à 150 m.
        a.tropo.pressure_hpa = 10.0;
        let d = a.zenith(t, &centre).0 - zhd;
        assert!((d - zhd * 10.0 / 1013.25).abs() < 1e-12 && d > 0.02 && d < 0.024);
        a.tropo.pressure_hpa = 0.0;
        // Retard oblique : au zénith, la somme des deux retards zénithaux ; à 10°, ≈ 5,6 fois.
        let doy = 304.0;
        let z = a.tropo(t, &centre, 0.0, PI / 2.0, doy);
        assert!((z - (zhd + zwd)).abs() < 1e-9, "{z}");
        let bas = a.tropo(t, &centre, 0.0, 10f64.to_radians(), doy);
        assert!(bas / z > 5.4 && bas / z < 5.8, "{}", bas / z);
        // Pente de 1 mm vers le nord : +, − et 0 selon l'azimut ; nulle au zénith.
        assert_eq!(a.tropo_gradient(0.3, 0.2), 0.0);
        a.tropo.gradient_north_m = 0.001;
        let el = 10f64.to_radians();
        let (nord, sud, est) = (
            a.tropo_gradient(0.0, el),
            a.tropo_gradient(PI, el),
            a.tropo_gradient(PI / 2.0, el),
        );
        assert!(nord > 0.02 && nord < 0.04, "{nord}");
        assert!((nord + sud).abs() < 1e-15 && est.abs() < 1e-15);
        assert!(a.tropo_gradient(0.0, PI / 2.0).abs() < 1e-6);
        assert!((a.tropo(t, &centre, 0.0, el, doy) - bas - nord).abs() < 1e-12);
    }
}

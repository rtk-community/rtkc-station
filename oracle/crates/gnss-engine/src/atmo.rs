//! Atmosphère régionale (PPP-RTK) : extraction de l'ionosphère oblique et du retard troposphérique
//! humide de chaque base (PPP en position fixée), modèle régional à une époque (champ VTEC plan en
//! latitude/longitude avec un biais par station, ZWD interpolé en distance inverse après réduction
//! en hauteur), et contrainte ionosphérique pour un filtre PPP (`Ppp::process_with`).
//!
//! Conventions : STEC/VTEC en TECU (10¹⁶ e⁻/m²) ; couche mince à `H_IONO_KM` ; le biais par
//! station absorbe le biais différentiel de code du récepteur, que l'état ionosphérique du PPP
//! non combiné porte en commun sur tous ses satellites.

use crate::models::{pierce_point, Geodetic};
use crate::ppp::{Ppp, Solution, StateKey};
use crate::sat::{frequency, Sat};
use crate::time::Epoch;
use nalgebra::{DMatrix, DVector};
use serde::{Deserialize, Serialize};

/// Hauteur de la couche ionosphérique mince (km), celle du simulateur et des messages RTCM/IGS.
pub const H_IONO_KM: f64 = 450.0;
/// Hauteur d'échelle du ZWD (m) pour la réduction en hauteur.
pub const ZWD_SCALE_HEIGHT_M: f64 = 2000.0;
/// Incertitude formelle (m) au-delà de laquelle le ZWD d'une base n'entre pas dans le champ
/// régional. Une fixation « solide » de la position ne dit rien du ZWD : au simulateur, à la
/// première fixation (≈ 100 s), σ vaut 8 à 9 cm et l'erreur atteint ± 5 cm ; σ passe sous 3 cm
/// après 5 à 6 minutes de filtre (relevé du 3/11, six tirages). Le VTEC, lui, vient des STEC,
/// déterminés par la phase dès la fixation.
pub const ZWD_NODE_SIGMA_MAX: f64 = 0.03;

/// Modèle d'ionosphère consultable par un filtre : STEC (TECU) et incertitude au point de percée.
pub trait IonoModel {
    fn stec_tecu(
        &self,
        sat: Sat,
        lat_pp: f64,
        lon_pp: f64,
        mf: f64,
        t: Epoch,
    ) -> Option<(f64, f64)>;
    /// ZWD (m) et incertitude au récepteur, si le modèle en dispose (champ régional).
    fn zwd_m(&self, _lat: f64, _lon: f64, _h: f64, _t: Epoch) -> Option<(f64, f64)> {
        None
    }
}

/// Ionosphère oblique d'un satellite vue d'une station.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SlantIono {
    pub sat: Sat,
    pub az: f64,
    pub el: f64,
    pub lat_pp: f64,
    pub lon_pp: f64,
    pub mf: f64,
    /// STEC (TECU) sur la ligne de visée, biais récepteur compris.
    pub stec_tecu: f64,
    pub sigma_tecu: f64,
}

/// Atmosphère d'une station à une époque.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct StationAtmo {
    pub station: String,
    pub pos: Geodetic,
    pub t: Epoch,
    pub zhd: f64,
    pub zwd: f64,
    pub zwd_sigma: f64,
    pub slants: Vec<SlantIono>,
}

/// Extrait l'atmosphère d'un filtre après `process` : ZWD et, par satellite, le STEC déduit de
/// l'état ionosphérique (retard oblique sur la bande de référence de la constellation).
pub fn extract(station: &str, ppp: &Ppp, sol: &Solution) -> StationAtmo {
    let pos = sol.geodetic();
    let mut slants = Vec::new();
    for s in &sol.sats {
        if s.rejected {
            continue;
        }
        let Some(iono_m) = s.iono_m else { continue };
        let Some(ref_band) = ppp
            .cfg
            .bands
            .iter()
            .find(|(sys, _)| *sys == s.sat.sys)
            .and_then(|(_, b)| b.first().copied())
        else {
            continue;
        };
        let Some(f1) = frequency(s.sat.sys, ref_band, None) else {
            continue;
        };
        let (az, el) = (s.az_deg.to_radians(), s.el_deg.to_radians());
        let (lat_pp, lon_pp, mf) = pierce_point(&pos, az, el, H_IONO_KM);
        let to_tecu = f1 * f1 / 40.3e16;
        let var = ppp.variance(StateKey::Iono(s.sat)).unwrap_or(1.0);
        slants.push(SlantIono {
            sat: s.sat,
            az,
            el,
            lat_pp,
            lon_pp,
            mf,
            stec_tecu: iono_m * to_tecu,
            sigma_tecu: var.max(0.0).sqrt() * to_tecu,
        });
    }
    StationAtmo {
        station: station.to_string(),
        pos,
        t: sol.t,
        zhd: sol.zhd,
        zwd: sol.ztd_wet,
        zwd_sigma: sol.ztd_sigma,
        slants,
    }
}

/// Modèle régional à une époque.
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RegionalModel {
    pub t: Epoch,
    /// Centre du développement (rad).
    pub lat0: f64,
    pub lon0: f64,
    /// VTEC = a[0] + a[1]·Δlat° + a[2]·Δlon° + a[3]·Δlat°·Δlon° (TECU).
    pub a: [f64; 4],
    /// Incertitude a posteriori du VTEC (TECU), au centre.
    pub sigma_vtec: f64,
    /// Variances a posteriori des quatre coefficients.
    pub cov_diag: [f64; 4],
    /// Biais de code récepteur estimé par station et constellation (TECU, information).
    pub station_bias: Vec<(String, crate::sat::Sys, f64)>,
    /// Stations pour le ZWD : (lat, lon, h, zwd réduit au niveau h0, σ).
    pub zwd_nodes: Vec<(f64, f64, f64, f64, f64)>,
    pub h0: f64,
    pub n_obs: usize,
    /// Offrir aussi le ZWD en contrainte (faux par défaut : il n'est pas meilleur que les
    /// estimations des stations, encore biaisées de quelques millimètres pendant leur première
    /// demi-heure, ce qui se répercute en hauteur).
    #[serde(default)]
    pub zwd_constraint: bool,
}

/// Ajuste le modèle régional sur les stations d'une même époque. Pour chaque station, les
/// observations sont les **différences entre satellites** (satellite de référence : le plus haut),
/// ce qui élimine le biais de code du récepteur ; le champ n'a que quatre inconnues. Le biais de
/// chaque station est ensuite déduit (moyenne des résidus absolus), à titre d'information.
/// `sigma_bias_tecu` n'est plus utilisé que comme garde-fou (biais plafonné).
pub fn fit(stations: &[StationAtmo], sigma_bias_tecu: f64) -> Option<RegionalModel> {
    let ns = stations.len();
    if ns == 0 {
        return None;
    }
    let t = stations[0].t;
    let lat0 = stations.iter().map(|s| s.pos.lat).sum::<f64>() / ns as f64;
    let lon0 = stations.iter().map(|s| s.pos.lon).sum::<f64>() / ns as f64;
    let design = |o: &SlantIono| -> [f64; 4] {
        let dlat = (o.lat_pp - lat0).to_degrees();
        let dlon = (o.lon_pp - lon0).to_degrees();
        [o.mf, o.mf * dlat, o.mf * dlon, o.mf * dlat * dlon]
    };
    let mut ata = DMatrix::<f64>::zeros(4, 4);
    let mut atb = DVector::<f64>::zeros(4);
    let mut n_obs = 0usize;
    for s in stations {
        // Un satellite de référence par constellation : le biais de code du récepteur diffère
        // d'une constellation à l'autre.
        let mut systems: Vec<crate::sat::Sys> = s.slants.iter().map(|o| o.sat.sys).collect();
        systems.sort_by_key(|x| *x as u8);
        systems.dedup();
        for sys in systems {
            let Some(r) = s
                .slants
                .iter()
                .filter(|o| o.sat.sys == sys)
                .max_by(|a, b| a.el.total_cmp(&b.el))
            else {
                continue;
            };
            let hr = design(r);
            for o in s.slants.iter().filter(|o| o.sat.sys == sys) {
                if std::ptr::eq(o, r) {
                    continue;
                }
                let ho = design(o);
                let h = DVector::from_iterator(4, (0..4).map(|k| ho[k] - hr[k]));
                let y = o.stec_tecu - r.stec_tecu;
                let sigma = (o.sigma_tecu.powi(2) + r.sigma_tecu.powi(2))
                    .sqrt()
                    .max(0.05)
                    / o.el.sin().max(0.1);
                let w = 1.0 / (sigma * sigma);
                ata += &h * h.transpose() * w;
                atb += &h * (y * w);
                n_obs += 1;
            }
        }
    }
    if n_obs < 8 {
        return None;
    }
    let cov = ata.try_inverse()?;
    let x = &cov * atb;
    let a = [x[0], x[1], x[2], x[3]];
    let vtec_at = |lat: f64, lon: f64| {
        let dlat = (lat - lat0).to_degrees();
        let dlon = (lon - lon0).to_degrees();
        a[0] + a[1] * dlat + a[2] * dlon + a[3] * dlat * dlon
    };
    let mut station_bias = Vec::new();
    for s in stations {
        let mut systems: Vec<crate::sat::Sys> = s.slants.iter().map(|o| o.sat.sys).collect();
        systems.sort_by_key(|x| *x as u8);
        systems.dedup();
        for sys in systems {
            let v: Vec<f64> = s
                .slants
                .iter()
                .filter(|o| o.sat.sys == sys)
                .map(|o| o.stec_tecu - vtec_at(o.lat_pp, o.lon_pp) * o.mf)
                .collect();
            let b = v.iter().sum::<f64>() / v.len().max(1) as f64;
            station_bias.push((
                s.station.clone(),
                sys,
                b.clamp(-sigma_bias_tecu, sigma_bias_tecu),
            ));
        }
    }
    let h0 = stations.iter().map(|s| s.pos.h).sum::<f64>() / ns as f64;
    let zwd_nodes = stations
        .iter()
        .filter(|s| s.zwd.is_finite() && s.zwd_sigma <= ZWD_NODE_SIGMA_MAX)
        .map(|s| {
            let reduced = s.zwd * ((s.pos.h - h0) / ZWD_SCALE_HEIGHT_M).exp();
            (s.pos.lat, s.pos.lon, s.pos.h, reduced, s.zwd_sigma)
        })
        .collect();
    Some(RegionalModel {
        t,
        lat0,
        lon0,
        a,
        sigma_vtec: cov[(0, 0)].max(0.0).sqrt(),
        cov_diag: [cov[(0, 0)], cov[(1, 1)], cov[(2, 2)], cov[(3, 3)]].map(|v| v.max(0.0)),
        station_bias,
        zwd_nodes,
        h0,
        n_obs,
        zwd_constraint: false,
    })
}

impl RegionalModel {
    /// VTEC (TECU) au point (lat, lon) en rad.
    pub fn vtec_at(&self, lat: f64, lon: f64) -> f64 {
        let dlat = (lat - self.lat0).to_degrees();
        let dlon = (lon - self.lon0).to_degrees();
        self.a[0] + self.a[1] * dlat + self.a[2] * dlon + self.a[3] * dlat * dlon
    }

    /// Incertitude (TECU) du VTEC : propagation des incertitudes des coefficients, majorée
    /// avec l'éloignement (0,3 TECU/°, ce que le champ plan ne représente pas).
    pub fn sigma_at(&self, lat: f64, lon: f64) -> f64 {
        let dlat = (lat - self.lat0).to_degrees();
        let dlon = (lon - self.lon0).to_degrees();
        let d = (dlat * dlat + dlon * dlon).sqrt();
        (self.cov_diag[0]
            + self.cov_diag[1] * dlat * dlat
            + self.cov_diag[2] * dlon * dlon
            + self.cov_diag[3] * (dlat * dlon).powi(2)
            + (0.3 * d).powi(2))
        .sqrt()
    }

    /// ZWD (m) interpolé à (lat, lon, h) : distance inverse sur les stations, réduction en hauteur.
    pub fn zwd_at(&self, lat: f64, lon: f64, h: f64) -> Option<f64> {
        if self.zwd_nodes.is_empty() {
            return None;
        }
        let mut num = 0.0;
        let mut den = 0.0;
        for (la, lo, _, z, _) in &self.zwd_nodes {
            let d = crate::models::RE_IONO
                * ((lat - la).powi(2) + ((lon - lo) * lat.cos()).powi(2)).sqrt();
            let w = 1.0 / (d * d + 1.0e6); // 1 km de régularisation
            num += w * z;
            den += w;
        }
        Some(num / den * (-(h - self.h0) / ZWD_SCALE_HEIGHT_M).exp())
    }
}

impl IonoModel for RegionalModel {
    fn zwd_m(&self, lat: f64, lon: f64, h: f64, _t: Epoch) -> Option<(f64, f64)> {
        // Incertitude : la plus grande des incertitudes formelles des stations et de leur
        // dispersion autour de l'interpolé, 5 mm au moins ; sans contrainte au-delà de 2 cm.
        let z = self.zwd_at(lat, lon, h)?;
        let scale = (-(h - self.h0) / ZWD_SCALE_HEIGHT_M).exp();
        let spread = self
            .zwd_nodes
            .iter()
            .map(|(_, _, _, v, _)| (v * scale - z).abs())
            .fold(0.0, f64::max);
        let formal = self
            .zwd_nodes
            .iter()
            .map(|(_, _, _, _, sg)| *sg)
            .fold(0.0, f64::max);
        let sigma = spread.max(formal).max(0.005);
        (self.zwd_constraint && sigma <= 0.02).then_some((z, sigma))
    }
    fn stec_tecu(
        &self,
        _sat: Sat,
        lat_pp: f64,
        lon_pp: f64,
        mf: f64,
        _t: Epoch,
    ) -> Option<(f64, f64)> {
        Some((
            self.vtec_at(lat_pp, lon_pp) * mf,
            self.sigma_at(lat_pp, lon_pp) * mf,
        ))
    }
}

/// Modèle régional avec le biais d'une station donnée réappliqué (pour un rover dont le biais
/// récepteur est inconnu, la contrainte porte sur le STEC « vrai » : biais nul).
pub struct Unbiased<'a>(pub &'a RegionalModel);

impl IonoModel for Unbiased<'_> {
    fn zwd_m(&self, lat: f64, lon: f64, h: f64, t: Epoch) -> Option<(f64, f64)> {
        self.0.zwd_m(lat, lon, h, t)
    }
    fn stec_tecu(
        &self,
        sat: Sat,
        lat_pp: f64,
        lon_pp: f64,
        mf: f64,
        t: Epoch,
    ) -> Option<(f64, f64)> {
        self.0.stec_tecu(sat, lat_pp, lon_pp, mf, t)
    }
}

// ---------------------------------------------------------------------------------------------
// Message VTEC (RTCM 1264 / IGS SSR 201) et modèle depuis un magasin SSR

/// Rapproche le champ régional d'un développement en harmoniques sphériques (degré et ordre
/// `degree`) en longitude solaire fixe, par moindres carrés régularisés sur un échantillonnage
/// de la région (±`half_span_deg` autour du centre). Valable dans la région seulement : un
/// consommateur hors de la région ne doit pas l'utiliser (la qualité annoncée est celle du
/// centre, majorée).
pub fn to_vtec(model: &RegionalModel, degree: u8, half_span_deg: f64) -> gnss_codec::ssr::Vtec {
    use crate::models::legendre_normalized;
    use gnss_codec::ssr::{Vtec, VtecLayer};
    let sod = model.t.to_gps().1.rem_euclid(86_400.0);
    let n = degree as usize;
    // Coefficients : cos pour (n, m ≤ n) puis sin pour (n ≥ 1, 1 ≤ m ≤ n).
    let mut idx_cos = Vec::new();
    let mut idx_sin = Vec::new();
    for ni in 0..=n {
        for mi in 0..=ni {
            idx_cos.push((ni, mi));
            if mi > 0 {
                idx_sin.push((ni, mi));
            }
        }
    }
    let nx = idx_cos.len() + idx_sin.len();
    let mut ata = DMatrix::<f64>::zeros(nx, nx);
    let mut atb = DVector::<f64>::zeros(nx);
    let steps = 9;
    for i in 0..steps {
        for j in 0..steps {
            let dlat = -half_span_deg + 2.0 * half_span_deg * i as f64 / (steps - 1) as f64;
            let dlon = -half_span_deg + 2.0 * half_span_deg * j as f64 / (steps - 1) as f64;
            let lat = model.lat0 + dlat.to_radians();
            let lon = model.lon0 + dlon.to_radians();
            let y = model.vtec_at(lat, lon);
            let lon_s = lon + (sod - 50_400.0) * std::f64::consts::PI / 43_200.0;
            let p = legendre_normalized(n, lat.sin());
            let mut h = DVector::<f64>::zeros(nx);
            for (k, (ni, mi)) in idx_cos.iter().enumerate() {
                h[k] = p[*ni][*mi] * (*mi as f64 * lon_s).cos();
            }
            for (k, (ni, mi)) in idx_sin.iter().enumerate() {
                h[idx_cos.len() + k] = p[*ni][*mi] * (*mi as f64 * lon_s).sin();
            }
            ata += &h * h.transpose();
            atb += &h * y;
        }
    }
    // Régularisation : garde les coefficients dans la dynamique du message (±81 TECU).
    for k in 0..nx {
        ata[(k, k)] += 1e-3;
    }
    let x = ata
        .try_inverse()
        .map(|inv| inv * atb)
        .unwrap_or_else(|| DVector::zeros(nx));
    let mut cos = vec![vec![0.0; n + 1]; n + 1];
    let mut sin = vec![vec![0.0; n + 1]; n + 1];
    for (k, (ni, mi)) in idx_cos.iter().enumerate() {
        cos[*ni][*mi] = x[k];
    }
    for (k, (ni, mi)) in idx_sin.iter().enumerate() {
        sin[*ni][*mi] = x[idx_cos.len() + k];
    }
    Vtec {
        quality_tecu: (model.sigma_at(model.lat0 + half_span_deg.to_radians(), model.lon0))
            .clamp(0.05, 25.0),
        layers: vec![VtecLayer {
            height_km: H_IONO_KM,
            degree,
            order: degree,
            cos,
            sin,
        }],
    }
}

/// Message SSR VTEC (IGS 201 ou RTCM 1264 selon l'encodeur appelé ensuite) du champ régional.
pub fn to_message(
    model: &RegionalModel,
    cfg: &crate::combine::CombineConfig,
    iod_ssr: u8,
) -> gnss_codec::ssr::SsrMessage {
    use gnss_codec::ssr::{SsrBody, SsrKind, SsrMessage};
    SsrMessage {
        header: crate::combine::header(SsrKind::Vtec, None, model.t, cfg, iod_ssr),
        body: SsrBody::Vtec(to_vtec(model, 2, 4.0)),
    }
}

/// Modèle d'ionosphère lu dans un magasin SSR (message VTEC reçu) : contrainte PPP-RTK côté
/// consommateur.
pub struct SsrVtec<'a> {
    pub store: &'a crate::ssr::SsrStore,
    /// Âge maximal du message (s).
    pub max_age_s: f64,
}

impl IonoModel for SsrVtec<'_> {
    fn stec_tecu(
        &self,
        _sat: Sat,
        lat_pp: f64,
        lon_pp: f64,
        mf: f64,
        t: Epoch,
    ) -> Option<(f64, f64)> {
        let v = self.store.vtec.as_ref()?;
        if t.diff(v.epoch).abs() > self.max_age_s {
            return None;
        }
        let sod = t.to_gps().1.rem_euclid(86_400.0);
        let vtec = crate::models::vtec_eval(&v.value, lat_pp, lon_pp, sod)?;
        Some((vtec * mf, v.value.quality_tecu.max(0.05) * mf))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::models::{self, V3};
    use crate::ppp::{PosMode, PppConfig};
    use crate::sat::Sys;
    use crate::sim::{SimConfig, SimWorld};

    fn world(lat: f64, lon: f64, h: f64, duration_s: f64) -> SimWorld {
        SimWorld::new(SimConfig {
            duration_s,
            interval_s: 30.0,
            seed: 5,
            marker: Geodetic {
                lat: lat.to_radians(),
                lon: lon.to_radians(),
                h,
            },
            ..Default::default()
        })
    }

    fn cfg(mode: PosMode) -> PppConfig {
        PppConfig {
            mode,
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            use_phase_bias: true,
            ar: Some(crate::ar::ArConfig::default()),
            ..Default::default()
        }
    }

    /// Quatre bases en position fixée autour d'un rover : le champ VTEC régional retrouve le
    /// VTEC vrai du simulateur à mieux que 1 TECU, le ZWD à mieux que 1 cm, et la contrainte
    /// ionosphérique accélère la fixation du rover.
    #[test]
    fn modele_regional_et_contrainte_ppp() {
        let dur = 3600.0;
        let sites = [
            ("N", 45.5, 3.0, 400.0),
            ("S", 44.5, 3.0, 300.0),
            ("E", 45.0, 3.7, 500.0),
            ("W", 45.0, 2.3, 450.0),
        ];
        let mut worlds: Vec<(String, SimWorld, Vec<crate::obs::EpochObs>)> = sites
            .iter()
            .map(|(n, la, lo, h)| {
                let mut w = world(*la, *lo, *h, dur);
                let obs = w.generate();
                (n.to_string(), w, obs)
            })
            .collect();
        let mut rover_w = world(45.0, 3.0, 420.0, dur);
        let rover_obs = rover_w.generate();
        let n = rover_obs.len();

        // Filtres des bases en position fixée (vraie).
        let mut base_ppp: Vec<Ppp> = worlds
            .iter()
            .map(|(_, w, _)| Ppp::new(cfg(PosMode::Fixed(w.truth_position(w.cfg.start)))))
            .collect();
        let mut rover_free = Ppp::new(cfg(PosMode::Static));
        let mut rover_cons = Ppp::new(cfg(PosMode::Static));
        let (mut first_fix_free, mut first_fix_cons) = (None, None);
        let mut vtec_err_max: f64 = 0.0;
        let mut zwd_err_max: f64 = 0.0;
        let mut last_model = None;
        for k in 0..n {
            let mut stations = Vec::new();
            for (i, (name, w, obs)) in worlds.iter_mut().enumerate() {
                let prov = w.provider();
                if let Ok(sol) = base_ppp[i].process(&obs[k], &prov) {
                    if k >= 10 {
                        stations.push(extract(name, &base_ppp[i], &sol));
                    }
                }
            }
            let model = fit(&stations, 100.0);
            let prov = rover_w.provider();
            let e = &rover_obs[k];
            if let Ok(s) = rover_free.process(e, &prov) {
                if s.fixed && first_fix_free.is_none() {
                    first_fix_free = Some(k);
                }
            }
            let sol = match &model {
                Some(m) => rover_cons.process_with(e, &prov, Some(&Unbiased(m))),
                None => rover_cons.process(e, &prov),
            };
            if let Ok(s) = sol {
                if s.fixed && first_fix_cons.is_none() {
                    first_fix_cons = Some(k);
                }
            }
            if let Some(m) = &model {
                if k >= 60 {
                    // Vérité : VTEC du simulateur au-dessus du rover, ZWD vrai.
                    let geo = rover_w.cfg.marker;
                    let truth_vtec = rover_w.truth_vtec(e.t, geo.lon);
                    let err = (m.vtec_at(geo.lat, geo.lon) - truth_vtec).abs();
                    vtec_err_max = vtec_err_max.max(err);
                    let zwd = m.zwd_at(geo.lat, geo.lon, geo.h).unwrap();
                    zwd_err_max = zwd_err_max.max((zwd - rover_w.truth_zwd(e.t)).abs());
                }
                last_model = Some(m.clone());
            }
        }
        let m = last_model.unwrap();
        eprintln!(
            "régional : VTEC {:.2} TECU au centre (σ {:.2}), biais {:?}, erreur VTEC max {:.2} TECU, ZWD max {:.1} mm ; 1er fixe libre {:?}, contraint {:?}",
            m.a[0], m.sigma_vtec, m.station_bias, vtec_err_max, zwd_err_max * 1000.0, first_fix_free, first_fix_cons
        );
        assert!(vtec_err_max < 1.0, "{vtec_err_max}");
        assert!(zwd_err_max < 0.01, "{zwd_err_max}");
        let (ff, fc) = (first_fix_free.unwrap_or(n), first_fix_cons.unwrap_or(n));
        assert!(fc <= ff, "contraint {fc} > libre {ff}");
        let _ = V3::default();
        let _ = models::norm(&[0.0; 3]);

        // Message VTEC : encodage IGS, relecture, évaluation dans la région à 0,2 TECU du champ.
        use gnss_codec::ssr::{decode_ssr, encode_ssr_igs};
        let ccfg = crate::combine::CombineConfig::default();
        let msg = to_message(&m, &ccfg, 1);
        let bytes = encode_ssr_igs(&msg).expect("encodage VTEC");
        let back = decode_ssr(&bytes).expect("décodage VTEC");
        let mut store = crate::ssr::SsrStore::default();
        store.ingest(&back, m.t);
        let model_ssr = SsrVtec {
            store: &store,
            max_age_s: 600.0,
        };
        let mut worst: f64 = 0.0;
        for dlat in [-3.0f64, 0.0, 3.0] {
            for dlon in [-3.0f64, 0.0, 3.0] {
                let (la, lo) = (m.lat0 + dlat.to_radians(), m.lon0 + dlon.to_radians());
                let (v, _) = model_ssr
                    .stec_tecu(Sat::new(Sys::Gps, 1), la, lo, 1.0, m.t)
                    .unwrap();
                worst = worst.max((v - m.vtec_at(la, lo)).abs());
            }
        }
        eprintln!(
            "message VTEC : écart max au champ {worst:.3} TECU, qualité {:.2}",
            back.body.n_satellites()
        );
        assert!(worst < 0.2, "{worst}");
    }

    /// Station synthétique : champ VTEC uniforme vu par douze satellites, biais récepteur de
    /// 3 TECU, ZWD et son incertitude formelle donnés.
    fn station(name: &str, lat: f64, lon: f64, zwd: f64, zwd_sigma: f64) -> StationAtmo {
        let pos = Geodetic {
            lat: lat.to_radians(),
            lon: lon.to_radians(),
            h: 300.0,
        };
        let slants = (0..12u8)
            .map(|k| {
                let az = (30.0 * k as f64).to_radians();
                let el = (20.0 + 5.0 * k as f64).to_radians();
                let (lat_pp, lon_pp, mf) = pierce_point(&pos, az, el, H_IONO_KM);
                SlantIono {
                    sat: Sat::new(Sys::Gps, k + 1),
                    az,
                    el,
                    lat_pp,
                    lon_pp,
                    mf,
                    stec_tecu: 20.0 * mf + 3.0,
                    sigma_tecu: 0.1,
                }
            })
            .collect();
        StationAtmo {
            station: name.into(),
            pos,
            t: Epoch::new(1_400_000_000, 0.0),
            zhd: 2.3,
            zwd,
            zwd_sigma,
            slants,
        }
    }

    /// Un ZWD pas encore convergé (filtre jeune, σ de plusieurs centimètres) n'entre pas dans le
    /// champ ; le VTEC de la même station, si (il vient de la phase).
    #[test]
    fn zwd_non_converge_ecarte_du_champ() {
        let jeune = station("JEUNE", 45.0, 3.0, 0.068, 0.085);
        let m = fit(std::slice::from_ref(&jeune), 100.0).expect("champ VTEC");
        assert!((m.a[0] - 20.0).abs() < 0.5, "VTEC {}", m.a[0]);
        assert_eq!(m.zwd_at(m.lat0, m.lon0, m.h0), None);
        let mure = station("MURE", 45.2, 3.1, 0.121, 0.012);
        let m = fit(&[jeune, mure], 100.0).expect("champ VTEC");
        let z = m
            .zwd_at(45.2f64.to_radians(), 3.1f64.to_radians(), 300.0)
            .unwrap();
        assert!((z - 0.121).abs() < 1e-3, "ZWD {z}");
        assert_eq!(m.zwd_nodes.len(), 1);
    }
}

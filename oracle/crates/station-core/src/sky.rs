//! Le ciel vu par l'antenne : azimut, élévation et C/N0 de chaque satellite observé, calculés sur la
//! station même (éphémérides du flux, position déclarée ou, à défaut, celle de la 1005 du
//! récepteur). Fonctionne sans le hub. Aucune position n'est rendue, seulement des directions.

use std::collections::{BTreeMap, HashMap};

use gnss_codec::sat::Sat;
use gnss_engine::models::{azimuth_elevation, Geodetic};
use gnss_engine::stream::Feeder;
use gnss_engine::time::Epoch;
use serde::Serialize;

/// Un satellite dans la vue polaire.
#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct SatView {
    /// Identifiant RINEX (`G05`, `E11`…).
    pub sat: String,
    /// Constellation (`G`, `R`, `E`, `C`, `J`, `S`, `I`).
    pub sys: String,
    /// Azimut et élévation (degrés), absents tant que l'éphéméride ou la position manquent.
    pub az: Option<f64>,
    pub el: Option<f64>,
    /// C/N0 par signal (dB-Hz), p. ex. `{"1C": 44.0, "2W": 37.5}`.
    pub cnr: BTreeMap<String, f64>,
}

/// Satellites vus depuis plus longtemps que cela : retirés de la vue.
const KEEP_MS: i64 = 10_000;

pub struct Sky {
    feeder: Feeder,
    declared: Option<([f64; 3], Geodetic)>,
    receiver: Option<([f64; 3], Geodetic)>,
    sats: HashMap<Sat, (SatView, i64)>,
    autonomous: crate::autonomous::Window,
    last_epoch: Option<f64>,
    source_session: Option<(usize, u64)>,
    msm_station_id: Option<u16>,
    mixed_station_ids: bool,
}

fn geo(p: [f64; 3]) -> Option<([f64; 3], Geodetic)> {
    p.iter()
        .any(|v| *v != 0.0)
        .then(|| (p, Geodetic::from_ecef(&p)))
}

impl Sky {
    pub fn new(declared_ecef: Option<[f64; 3]>) -> Self {
        Self {
            feeder: Feeder::new(),
            declared: declared_ecef.and_then(geo),
            receiver: None,
            sats: HashMap::new(),
            autonomous: Default::default(),
            last_epoch: None,
            source_session: None,
            msm_station_id: None,
            mixed_station_ids: false,
        }
    }

    /// Trame RTCM reçue à `now_ms`.
    pub fn push(&mut self, f: &gnss_codec::Frame, now_ms: i64) {
        if self.mixed_station_ids {
            return;
        }
        if let Some(header) = gnss_codec::msm::decode_msm_header(f.payload()) {
            if self
                .msm_station_id
                .is_some_and(|id| id != header.station_id)
            {
                let session = self.source_session;
                self.reset_source();
                self.source_session = session;
                self.mixed_station_ids = true;
                tracing::warn!("contrôle autonome suspendu : identifiants MSM différents dans une même connexion");
                return;
            }
            self.msm_station_id = Some(header.station_id);
        }
        if self.declared.is_none() && matches!(f.msg_type(), 1005 | 1006) {
            if let Some(p) = gnss_codec::station::decode_1005(f.payload()) {
                self.receiver = geo([p.x, p.y, p.z]);
            }
        }
        let now = Epoch::from_unix_utc(now_ms as f64 / 1000.0);
        for e in self.feeder.push(&f.raw, now) {
            self.observe_autonomous(&e, now_ms);
            let pos = self.declared.as_ref().or(self.receiver.as_ref());
            // Instant d'émission approché (≈ 75 ms avant la réception) : suffisant pour la
            // direction d'un satellite (erreur < 0,01°).
            let t_tx = e.t - 0.075;
            for so in &e.sats {
                let mut cnr = BTreeMap::new();
                for s in &so.signals {
                    if let Some(c) = s.cnr.filter(|c| *c > 0.0) {
                        cnr.insert(
                            format!("{}{}", s.sig.band, s.sig.attr),
                            (c * 10.0).round() / 10.0,
                        );
                    }
                }
                let (az, el) = match (pos, self.feeder.nav.select(so.sat, t_tx)) {
                    (Some((ecef, g)), Some(eph)) => {
                        let st = eph.state(t_tx);
                        let (az, el) = azimuth_elevation(g, ecef, &st.pos);
                        (
                            Some((az.to_degrees().rem_euclid(360.0) * 10.0).round() / 10.0),
                            Some((el.to_degrees() * 10.0).round() / 10.0),
                        )
                    }
                    _ => (None, None),
                };
                self.sats.insert(
                    so.sat,
                    (
                        SatView {
                            sat: so.sat.to_string(),
                            sys: so.sat.sys.code().to_string(),
                            az,
                            el,
                            cnr,
                        },
                        now_ms,
                    ),
                );
            }
        }
    }

    fn observe_autonomous(&mut self, e: &gnss_engine::obs::EpochObs, now_ms: i64) {
        let epoch = e.t.to_unix_utc();
        let age = now_ms as f64 / 1000. - epoch;
        if epoch.is_finite()
            && (0.0..=5.0).contains(&age)
            && self.last_epoch.is_none_or(|last| epoch > last)
        {
            self.last_epoch = Some(epoch);
            if let Some((declared, geo)) = self.declared {
                if self.autonomous.due(now_ms) {
                    if let Some(sol) = gnss_engine::spp::solve(e, &self.feeder.nav, Some(declared))
                    {
                        self.autonomous.push(
                            now_ms,
                            geo.to_enu(&gnss_engine::models::sub(&sol.pos, &declared)),
                        );
                    }
                }
            }
        }
    }

    pub fn autonomous_view(&mut self, now_ms: i64) -> Option<crate::autonomous::AutonomousView> {
        self.autonomous.view(now_ms)
    }

    /// Réinitialise aussi les fragments du décodeur au changement de source.
    pub fn reset_source(&mut self) {
        *self = Self::new(self.declared.map(|p| p.0));
    }

    /// Same input index is not enough: reconnecting starts a new observation context.
    pub fn begin_source(&mut self, input: usize, connection: u64) -> bool {
        let identity = Some((input, connection));
        if self.source_session == identity {
            return false;
        }
        self.reset_source();
        self.source_session = identity;
        true
    }

    /// Satellites vus dans les dix dernières secondes, triés.
    pub fn view(&mut self, now_ms: i64) -> Vec<SatView> {
        self.sats.retain(|_, (_, t)| now_ms - *t < KEEP_MS);
        let mut v: Vec<SatView> = self.sats.values().map(|(s, _)| s.clone()).collect();
        v.sort_by(|a, b| a.sat.cmp(&b.sat));
        v
    }

    /// Origine de la position utilisée pour les directions : `declared`, `receiver` ou aucune.
    pub fn position_source(&self) -> Option<&'static str> {
        if self.declared.is_some() {
            Some("declared")
        } else if self.receiver.is_some() {
            Some("receiver")
        } else {
            None
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn mixed_station_ids_suspend_until_a_new_source_context() {
        let cfg = gnss_engine::sim::SimConfig::default();
        let t = cfg.start;
        let mut world = gnss_engine::sim::SimWorld::new(cfg);
        let epoch = world.next_epoch(t);
        let frames = |id| {
            gnss_engine::obs::encode_msm7(&epoch, id)
                .into_iter()
                .map(|p| gnss_codec::Frame {
                    raw: gnss_codec::frame::encode_frame(&p),
                })
                .collect::<Vec<_>>()
        };
        let a = frames(7);
        let b = frames(8);
        assert!(!a.is_empty() && !b.is_empty());
        let mut sky = Sky::new(None);
        sky.begin_source(0, 1);
        sky.push(&a[0], 0);
        sky.push(&b[0], 0);
        assert!(sky.mixed_station_ids);
        assert!(sky.view(0).is_empty() && sky.autonomous_view(0).is_none());
        assert!(!sky.begin_source(0, 1));
        sky.push(&a[0], 0);
        assert!(sky.mixed_station_ids);
        assert!(sky.begin_source(0, 2));
        sky.push(&b[0], 0);
        assert!(!sky.mixed_station_ids);
        assert_eq!(sky.msm_station_id, Some(8));
    }

    #[test]
    fn rtcm_simule_vers_mediane_autonome() {
        use gnss_engine::{
            eph::Ephemeris,
            models,
            sim::{SimConfig, SimWorld},
        };
        let mut cfg = SimConfig {
            noise_code: 0.,
            noise_phase: 0.,
            tides: false,
            windup: false,
            ssr_offsets: false,
            sat_code_bias_m: 0.,
            rcv_code_bias_m: 0.,
            zwd_amplitude: 0.,
            ..Default::default()
        };
        cfg.zwd_m = models::saastamoinen_zenith(&cfg.marker, 0.5).1;
        let truth = cfg.marker.to_ecef();
        let start = cfg.start;
        let displaced = models::add(&truth, &cfg.marker.from_enu(&[20., 0., 0.]));
        let mut world = SimWorld::new(cfg);
        let mut correct = Sky::new(Some(truth));
        let mut wrong = Sky::new(Some(displaced));
        let send = |payload: Vec<u8>, now, a: &mut Sky, b: &mut Sky| {
            let frame = gnss_codec::Frame {
                raw: gnss_codec::frame::encode_frame(&payload),
            };
            a.push(&frame, now);
            b.push(&frame, now);
        };
        let mut last = 0;
        for i in 0..60 {
            let t = start + i as f64 * 30.;
            last = (t.to_unix_utc() * 1000.) as i64 + 500;
            for sat in world.nav.sats() {
                for eph in world.nav.all(sat) {
                    if let Ephemeris::Kepler(k) = eph {
                        if let Some(payload) = gnss_engine::eph::to_rtcm(k) {
                            send(payload, last, &mut correct, &mut wrong);
                        }
                    }
                }
            }
            for payload in gnss_engine::obs::encode_msm7(&world.next_epoch(t), 7) {
                send(payload, last, &mut correct, &mut wrong);
            }
        }
        let good = correct.autonomous_view(last).unwrap();
        let bad = wrong.autonomous_view(last).unwrap();
        assert_eq!(good.n_solutions, 60);
        assert_eq!(bad.n_solutions, 60);
        assert!(!good.warning(), "{good:?}");
        assert!(bad.warning(), "{bad:?}");
        assert!((bad.median_enu_m[0] + 20.).abs() < 1., "{bad:?}");
    }

    #[test]
    fn autonome_fraicheur_doublon_et_changement_source() {
        let mut cfg = gnss_engine::sim::SimConfig {
            noise_code: 0.,
            noise_phase: 0.,
            tides: false,
            windup: false,
            ssr_offsets: false,
            sat_code_bias_m: 0.,
            rcv_code_bias_m: 0.,
            zwd_amplitude: 0.,
            ..Default::default()
        };
        cfg.zwd_m = gnss_engine::models::saastamoinen_zenith(&cfg.marker, 0.5).1;
        let truth = cfg.marker.to_ecef();
        let t = cfg.start;
        let mut world = gnss_engine::sim::SimWorld::new(cfg);
        let e = world.next_epoch(t);
        let now = (t.to_unix_utc() * 1000.) as i64;
        let mut sky = Sky::new(Some(truth));
        assert!(sky.begin_source(0, 1));
        sky.feeder.nav = world.nav.clone();
        sky.observe_autonomous(&e, now + 6000);
        assert!(sky.autonomous_view(now + 6000).is_none());
        sky.observe_autonomous(&e, now + 1);
        assert_eq!(sky.autonomous_view(now + 1).unwrap().n_solutions, 1);
        sky.observe_autonomous(&e, now + 2);
        assert_eq!(sky.autonomous_view(now + 2).unwrap().n_solutions, 1);
        assert!(!sky.begin_source(0, 1));
        assert_eq!(sky.autonomous_view(now + 2).unwrap().n_solutions, 1);
        // Same port, different connection: the former median/nav/fragments cannot survive.
        assert!(sky.begin_source(0, 2));
        assert!(sky.autonomous_view(now + 3).is_none());
        assert!(sky.feeder.nav.sats().is_empty());
        assert_eq!(sky.position_source(), Some("declared"));
    }
}

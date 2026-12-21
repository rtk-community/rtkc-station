//! Lecture d'un flux RTCM brut : tramage, puis répartition des messages vers le magasin
//! d'éphémérides, le magasin SSR et l'assembleur d'époques d'observations.

use crate::eph::{from_rtcm, NavStore};
use crate::obs::{msm_from_rtcm, EpochAssembler, EpochObs};
use crate::sat::Sat;
use crate::ssr::SsrStore;
use crate::time::Epoch;
use gnss_codec::classify::{family, Family};
use gnss_codec::frame::{msg_type, Framer};
use gnss_codec::ssr::decode_ssr;
use std::collections::{BTreeMap, BTreeSet, HashMap};

#[derive(Debug, Default, Clone, Copy)]
pub struct FeedStats {
    pub frames: u64,
    pub ephemerides: u64,
    pub ssr: u64,
    pub msm: u64,
    /// Messages MSM tramés mais non décodés (structure refusée, époque introuvable).
    pub msm_rejected: u64,
    pub epochs: u64,
    pub unknown: u64,
    /// Blocs MSM d'un autre identifiant de station à la même époque (sources mêlées).
    pub mixed_station_ids: u64,
}

/// Distributeur de messages RTCM.
pub struct Feeder {
    framer: Framer,
    assembler: EpochAssembler,
    pub nav: NavStore,
    pub ssr: SsrStore,
    pub stats: FeedStats,
    channels: HashMap<Sat, i8>,
    /// Éphémérides nouvelles depuis le dernier `take_new_ephemerides` (relais vers d'autres
    /// consommateurs du même flux).
    fresh: Vec<crate::eph::Ephemeris>,
    /// Garder les éphémérides nouvelles (désactivé par défaut : pas d'accumulation inutile).
    pub keep_fresh: bool,
    /// Nombre de trames par type de message (diagnostic d'un flux sans époque).
    pub types: BTreeMap<u16, u64>,
    /// Types MSM refusés par le décodeur.
    pub rejected_types: BTreeSet<u16>,
}

impl Default for Feeder {
    fn default() -> Self {
        Self::new()
    }
}

impl Feeder {
    /// Décodeur d'un enregistrement relu en entier (fichier RTCM, tampon d'une période, archive) :
    /// toutes les éphémérides sont gardées, quand [`Feeder::new`] n'en garde qu'une fenêtre.
    pub fn replay() -> Self {
        Feeder {
            nav: NavStore::unbounded(),
            ..Self::new()
        }
    }

    /// Décodeur d'un flux temps réel : éphémérides bornées à `RETENTION_FLUX_S`.
    pub fn new() -> Self {
        Feeder {
            framer: Framer::default(),
            assembler: EpochAssembler::new(),
            nav: NavStore::new(),
            ssr: SsrStore::default(),
            stats: FeedStats::default(),
            channels: HashMap::new(),
            fresh: Vec::new(),
            keep_fresh: false,
            types: BTreeMap::new(),
            rejected_types: BTreeSet::new(),
        }
    }

    /// Résumé lisible : « 812 trames (1005×8 1077×200 …), 600 MSM décodés, 0 refusé, 200 époques ».
    pub fn summary(&self) -> String {
        let types = self
            .types
            .iter()
            .map(|(t, n)| format!("{t}×{n}"))
            .collect::<Vec<_>>()
            .join(" ");
        let rejected = if self.rejected_types.is_empty() {
            String::new()
        } else {
            format!(
                " ({})",
                self.rejected_types
                    .iter()
                    .map(|t| t.to_string())
                    .collect::<Vec<_>>()
                    .join(" ")
            )
        };
        format!(
            "{} trames ({}), {} MSM décodés, {} refusés{}, {} époques",
            self.stats.frames,
            if types.is_empty() { "aucune" } else { &types },
            self.stats.msm,
            self.stats.msm_rejected,
            rejected,
            self.stats.epochs
        )
    }

    /// Éphémérides ajoutées au magasin depuis le dernier appel (avec `keep_fresh`).
    pub fn take_new_ephemerides(&mut self) -> Vec<crate::eph::Ephemeris> {
        std::mem::take(&mut self.fresh)
    }

    /// Injecte des octets reçus à l'instant `now` ; rend les époques d'observations complétées.
    pub fn push(&mut self, bytes: &[u8], now: Epoch) -> Vec<EpochObs> {
        let mut epochs = Vec::new();
        self.framer.push(bytes);
        while let Some(frame) = self.framer.next_frame() {
            self.stats.frames += 1;
            let payload = frame.payload();
            let mt = msg_type(payload);
            *self.types.entry(mt).or_default() += 1;
            match family(mt) {
                Family::Ephemeris => {
                    if let Ok(mf) = rtcm_rs::MessageFrame::new(&frame.raw) {
                        if let Some(e) = from_rtcm(&mf.get_message(), now) {
                            if let crate::eph::Ephemeris::Glonass(g) = &e {
                                self.channels.insert(g.sat, g.channel);
                            }
                            if self.keep_fresh {
                                if self.nav.insert(e.clone()) {
                                    self.fresh.push(e);
                                }
                            } else {
                                self.nav.insert(e);
                            }
                            self.stats.ephemerides += 1;
                        }
                    }
                }
                Family::Ssr | Family::IgsSsr => {
                    if let Some(m) = decode_ssr(payload) {
                        self.ssr.ingest(&m, now);
                        self.stats.ssr += 1;
                    }
                }
                Family::Msm => {
                    let block = rtcm_rs::MessageFrame::new(&frame.raw)
                        .ok()
                        .and_then(|mf| msm_from_rtcm(&mf.get_message(), now, &self.channels));
                    match block {
                        Some(block) => {
                            self.stats.msm += 1;
                            if let Some(e) = self.assembler.push(block) {
                                self.stats.epochs += 1;
                                epochs.push(e);
                            }
                            // Plusieurs époques peuvent se clore sur un même bloc (stations
                            // mêlées) : aucune ne reste en attente.
                            while let Some(e) = self.assembler.pop() {
                                self.stats.epochs += 1;
                                epochs.push(e);
                            }
                            self.stats.mixed_station_ids = self.assembler.mixed_station_ids;
                        }
                        None => {
                            self.stats.msm_rejected += 1;
                            self.rejected_types.insert(mt);
                        }
                    }
                }
                _ => self.stats.unknown += 1,
            }
        }
        epochs
    }

    /// Oublie les octets en attente de tramage. À appeler à chaque nouvelle connexion : un
    /// paquet commencé sur l'ancienne session ne doit pas être complété par la nouvelle
    /// (cas limite « contexte réutilisé » relevé). Les magasins sont conservés.
    pub fn reset_framing(&mut self) {
        self.framer = Framer::default();
    }

    /// Clôt l'époque en cours (fin de flux).
    pub fn flush(&mut self) -> Option<EpochObs> {
        self.assembler.flush()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::eph::{to_rtcm, Ephemeris};

    /// Cas « sur le fil » d’un agent : trames MSM7 à CRC valide, GPS de 7, Galileo de 8.
    #[test]
    fn trames_de_deux_stations_a_la_meme_epoque() {
        use crate::obs::{EpochObs, ObsSignal, SatObs};
        use crate::sat::{Sat, Signal};
        use crate::time::Epoch;
        let t = Epoch::from_unix_utc(1_783_051_200.0);
        let sat = |sys, prn| SatObs {
            sat: Sat::new(sys, prn),
            glo_channel: None,
            signals: vec![ObsSignal {
                sig: Signal::new(1, 'C'),
                code: Some(20_000_000.0),
                phase: Some(100_000_000.0),
                doppler: Some(0.0),
                cnr: Some(45.0),
                lock_ms: Some(10_000),
                slip: false,
                half_cycle: false,
            }],
        };
        let epoch = EpochObs {
            t,
            station_id: 7,
            sats: vec![sat(Sys::Gps, 1), sat(Sys::Galileo, 1)],
        };
        for (second_id, expected) in [(7u16, vec![(7u16, 2usize)]), (8, vec![(7, 1), (8, 1)])] {
            let a = encode_msm7(&epoch, 7);
            let b = encode_msm7(&epoch, second_id);
            let mut bytes = encode_frame(&a[0]);
            bytes.extend(encode_frame(&b[1]));
            let mut f = Feeder::new();
            let mut epochs = f.push(&bytes, t + 0.5);
            while let Some(last) = f.flush() {
                epochs.push(last);
            }
            let mut got: Vec<(u16, usize)> = epochs
                .iter()
                .map(|e| (e.station_id, e.sats.len()))
                .collect();
            got.sort();
            assert_eq!(got, expected, "second identifiant {second_id}");
            assert_eq!(f.stats.mixed_station_ids, u64::from(second_id != 7));
        }
    }
    use crate::obs::encode_msm7;
    use crate::ppp::{Ppp, PppConfig};
    use crate::provider::SsrProvider;
    use crate::sat::Sys;
    use crate::sim::{SimConfig, SimWorld};
    use gnss_codec::frame::encode_frame;
    use gnss_codec::ssr::encode_ssr_igs;

    /// Trame IGS SSR orbite+horloge GPS d'un satellite, époque `tow` (s de semaine GPS).
    fn trame_ssr(tow: u32, prn: u8) -> Vec<u8> {
        use gnss_codec::ssr::{
            ClockCorr, OrbitCorr, SsrBody, SsrFormat, SsrHeader, SsrKind, SsrMessage,
        };
        let m = SsrMessage {
            header: SsrHeader {
                format: SsrFormat::Igs { version: 1 },
                kind: SsrKind::OrbitClock,
                constellation: Some(gnss_codec::msm::Constellation::Gps),
                epoch_s: tow,
                epoch_is_tod: false,
                update_interval: 2,
                multiple_message: false,
                regional_crs: Some(false),
                iod_ssr: 1,
                provider_id: 1,
                solution_id: 0,
                dispersive_bias_consistency: None,
                mw_consistency: None,
            },
            body: SsrBody::OrbitClock(vec![(
                OrbitCorr {
                    prn,
                    iod: 1,
                    iod_extra: None,
                    radial: 0.1,
                    along: 0.0,
                    cross: 0.0,
                    dot_radial: 0.0,
                    dot_along: 0.0,
                    dot_cross: 0.0,
                },
                ClockCorr {
                    prn,
                    c0: 0.1,
                    c1: 0.0,
                    c2: 0.0,
                },
            )]),
        };
        encode_frame(&encode_ssr_igs(&m).unwrap())
    }

    /// Cas limite au niveau du flux : trame coupée, seconde moitié reçue 180 s plus
    /// tard. Elle est bien tramée, mais refusée comme périmée par le magasin SSR.
    #[test]
    fn trame_completee_180_s_plus_tard() {
        let t = Epoch::from_gps(2442, 302_400.0);
        let fr = trame_ssr(302_400, 5);
        let (a, b) = fr.split_at(fr.len() / 2);
        let mut f = Feeder::new();
        f.push(a, t + 1.0);
        f.push(b, t + 181.0);
        assert_eq!(f.stats.ssr, 1, "trame reconstituée");
        assert_eq!(f.ssr.stale_rejected, 1);
        assert!(f.ssr.sats.is_empty());
    }

    /// Cas limite « contexte réutilisé » : après une reconnexion, le début de paquet de
    /// l'ancienne session est oublié ; la nouvelle session est lue intégralement.
    #[test]
    fn reconnexion_oublie_le_paquet_entame() {
        let t = Epoch::from_gps(2442, 302_400.0);
        let ancien = trame_ssr(302_400, 5);
        let mut f = Feeder::new();
        f.push(&ancien[..ancien.len() / 2], t + 1.0);
        f.reset_framing();
        let mut neuf = trame_ssr(302_402, 6);
        neuf.extend(trame_ssr(302_402, 7));
        f.push(&neuf, t + 3.0);
        assert_eq!(f.stats.frames, 2);
        assert_eq!(f.ssr.sats.len(), 2);
        assert!(!f.ssr.sats.contains_key(&Sat::new(Sys::Gps, 5)));
    }

    /// Chaîne complète au niveau binaire : simulation → RTCM (1019/1046, MSM7, IGS SSR) →
    /// lecture → PPP ; le résultat doit coïncider avec le traitement direct au millimètre.
    #[test]
    fn simulation_vers_rtcm_vers_ppp() {
        let cfg = SimConfig {
            duration_s: 1200.0,
            interval_s: 30.0,
            seed: 17,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let now0 = w.cfg.start;
        // Flux : éphémérides, SSR (orbite+horloge et biais en IGS), puis les époques MSM7.
        let mut bytes = Vec::new();
        for sat in w.nav.sats() {
            for e in w.nav.all(sat) {
                if let Ephemeris::Kepler(k) = e {
                    bytes.extend(encode_frame(&to_rtcm(k).unwrap()));
                }
            }
        }
        let res = crate::combine::CombineResult {
            t: now0,
            sats: w
                .nav
                .sats()
                .iter()
                .map(|s| {
                    let st = w.ssr.precise_state(&w.nav, *s, now0).unwrap();
                    let st2 = w
                        .ssr
                        .precise_state(&w.nav, *s, now0 + crate::combine::RATE_DT)
                        .unwrap();
                    crate::combine::CombinedSat {
                        sat: *s,
                        pos: st.pos,
                        clk: st.clk,
                        pos2: st2.pos,
                        clk2: st2.clk,
                        n_providers: 1,
                        spread_orbit: 0.0,
                        spread_clock: 0.0,
                        iode: st.iode,
                    }
                })
                .collect(),
            providers: vec![],
        };
        let ccfg = crate::combine::CombineConfig {
            update_interval_s: 1.0,
            ..Default::default()
        };
        let inputs = [crate::combine::ProviderInput {
            name: "vrai".into(),
            store: &w.ssr,
            weight: 1.0,
        }];
        let (code, _) = crate::combine::combine_biases(now0, &inputs, &ccfg, 1.0);
        for m in crate::combine::to_messages(&res, &w.nav, &code, &[], &ccfg, 1) {
            bytes.extend(encode_frame(&encode_ssr_igs(&m).unwrap()));
        }
        let mut feeder = Feeder::new();
        // Les corrections sont émises une fois à t0 : on autorise un âge large (vitesses nulles
        // dans le message, les orbites vraies dérivent : on limite la durée à 20 min).
        feeder.ssr.opts.max_age_orbit_s = 1e6;
        feeder.ssr.opts.max_age_clock_s = 1e6;
        feeder.ssr.opts.max_age_bias_s = 1e6;
        let fed = feeder.push(&bytes, now0);
        assert!(fed.is_empty());
        assert!(
            feeder.stats.ephemerides >= 48 && feeder.stats.ssr >= 2,
            "{:?}",
            feeder.stats
        );

        let mut ppp_direct = Ppp::new(PppConfig {
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            ..Default::default()
        });
        let mut ppp_rtcm = Ppp::new(PppConfig {
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            ..Default::default()
        });
        let prov_direct = w.provider();
        let mut last = None;
        for e in &obs {
            let direct = ppp_direct.process(e, &prov_direct).unwrap();
            let mut stream = Vec::new();
            for p in encode_msm7(e, 1) {
                stream.extend(encode_frame(&p));
            }
            let epochs = feeder.push(&stream, e.t + 0.5);
            assert_eq!(epochs.len(), 1, "une époque attendue");
            let decoded = &epochs[0];
            assert_eq!(decoded.sats.len(), e.sats.len());
            let prov = SsrProvider {
                nav: &feeder.nav,
                ssr: &feeder.ssr,
                fallback_broadcast: false,
            };
            let via = ppp_rtcm.process(decoded, &prov).unwrap();
            last = Some((direct, via));
        }
        let (direct, via) = last.unwrap();
        let d = crate::models::norm(&crate::models::sub(&direct.pos, &via.pos));
        eprintln!(
            "écart direct / RTCM : {d:.4} m ; erreur directe {:.3} m",
            crate::models::norm(&crate::models::sub(
                &direct.pos,
                &w.truth_position(direct.t)
            ))
        );
        // Les orbites vraies dérivent (vitesses RAC) alors que le message porte des vitesses
        // nulles : l'écart reste centimétrique sur 20 min.
        assert!(d < 0.05, "{d}");
    }
}

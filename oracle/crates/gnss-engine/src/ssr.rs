//! Application des corrections SSR aux éphémérides radiodiffusées : magasin des dernières
//! corrections par satellite (orbite, horloge, horloge haute cadence, biais de code et de phase,
//! URA, VTEC) et calcul de la position et de l'horloge précises.
//!
//! Conventions (RTCM 10403.3 §3.5.12, IGS SSR v1.00) :
//!
//! * repère RAC : e_along = ṙ/|ṙ|, e_cross = (r × ṙ)/|r × ṙ|, e_radial = e_along × e_cross, avec
//!   r et ṙ la position et la vitesse ECEF issues de l'éphéméride radiodiffusée (même IOD) ;
//! * δO(t) = δO + δȮ·(t − t0) ; **X_orbite = X_radiodiffusé − [e_r e_a e_c]·δO** ;
//! * δC(t) = C0 + C1·(t − t0) + C2·(t − t0)² (+ horloge haute cadence) ; **t_sat = t_rd + δC/c** ;
//! * t0 = époque SSR + ½ intervalle de mise à jour (`half_interval`, vrai par défaut selon le
//!   standard ; RTKLIB prend t0 = époque : à vérifier sur un flux réel, l'effet est de l'ordre
//!   de ½·udi·C1, soit quelques mm à quelques cm sur l'horloge) ;
//! * les corrections se réfèrent au centre de phase de l'antenne satellite : pas de PCO à
//!   appliquer côté utilisateur, contrairement aux SP3 ;
//! * relativité périodique −2 r·ṙ/c² : déjà dans l'horloge radiodiffusée des orbites
//!   képlériennes (`KeplerEph::state`), ajoutée ici pour GLONASS quand une correction SSR est
//!   appliquée (convention RTKLIB, à vérifier) ;
//! * biais de code et de phase : valeurs **à ajouter** à l'observation (convention RTCM/IGS).

use crate::eph::{Ephemeris, NavStore, SatState};
use crate::sat::{Sat, Signal, Sys, C};
use crate::time::{Epoch, WEEK_S};
use gnss_codec::msm::Constellation;
use gnss_codec::ssr::{ClockCorr, OrbitCorr, PhaseBias, SsrBody, SsrFormat, SsrMessage, Vtec};
use serde::{Deserialize, Serialize};
use std::collections::HashMap;

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Timed<T> {
    pub value: T,
    /// Temps de référence t0 (époque SSR + ½ intervalle si demandé), temps GPS.
    pub t0: Epoch,
    /// Époque SSR telle que transmise, temps GPS.
    pub epoch: Epoch,
    pub update_interval_s: f64,
    pub iod_ssr: u8,
    pub received: Epoch,
    /// Fournisseur et solution qui l'ont émise : orbite, horloge et biais d'un même calcul
    /// doivent venir de la même source (une bascule entre sources ne les mélange pas).
    #[serde(default)]
    pub source: (u16, u8),
    /// Deux valeurs différentes reçues pour la même époque (ou de deux sources) : inutilisable
    /// jusqu'à une correction plus récente.
    #[serde(default)]
    pub contradicted: bool,
}

impl<T> Timed<T> {
    /// Utilisable avec une horloge donnée : même jeu (IOD SSR) et même source, sans contradiction.
    fn goes_with<U>(&self, clock: &Timed<U>) -> bool {
        !self.contradicted && self.iod_ssr == clock.iod_ssr && self.source == clock.source
    }
}

/// Mise à jour d'une correction : jamais par une plus ancienne ; à la même époque, une valeur
/// identique est un doublon, une valeur différente (ou d'une autre source) une contradiction.
#[derive(Debug, PartialEq)]
enum Update {
    Replaced,
    Duplicate,
    Older,
    Contradiction,
}

fn update<T: PartialEq>(cur: &mut Option<Timed<T>>, new: Timed<T>) -> Update {
    if let Some(c) = cur.as_mut() {
        let dt = new.epoch.diff(c.epoch);
        if dt < -1e-6 {
            return Update::Older;
        }
        if dt.abs() <= 1e-6 {
            if c.value == new.value && c.source == new.source && c.iod_ssr == new.iod_ssr {
                return Update::Duplicate;
            }
            c.contradicted = true;
            return Update::Contradiction;
        }
    }
    *cur = Some(new);
    Update::Replaced
}

fn update_map<T: PartialEq>(
    map: &mut HashMap<Signal, Timed<T>>,
    sig: Signal,
    new: Timed<T>,
) -> Update {
    let mut slot = map.remove(&sig);
    let r = update(&mut slot, new);
    if let Some(v) = slot {
        map.insert(sig, v);
    }
    r
}

#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
pub struct SsrSat {
    pub orbit: Option<Timed<OrbitCorr>>,
    pub clock: Option<Timed<ClockCorr>>,
    pub hr_clock: Option<Timed<f64>>,
    pub code_bias: HashMap<Signal, Timed<f64>>,
    pub phase_bias: HashMap<Signal, Timed<PhaseBias>>,
    pub yaw: Option<Timed<(f64, f64)>>,
    pub ura_m: Option<Timed<f64>>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct SsrOptions {
    /// t0 = époque + ½ intervalle (standard) ; faux : t0 = époque (RTKLIB).
    pub half_interval: bool,
    /// Époque des messages RTCM BeiDou en BDT (standard) : +14 s pour passer en GPST.
    pub bds_epoch_is_bdt: bool,
    /// Âge maximal (s) des corrections d'orbite et d'horloge, et de l'horloge haute cadence.
    pub max_age_orbit_s: f64,
    pub max_age_clock_s: f64,
    pub max_age_hr_clock_s: f64,
    /// Âge maximal des biais (s).
    pub max_age_bias_s: f64,
    /// Ajoute la relativité périodique pour GLONASS quand une correction est appliquée.
    pub glonass_relativity: bool,
}

impl Default for SsrOptions {
    fn default() -> Self {
        SsrOptions {
            half_interval: true,
            bds_epoch_is_bdt: true,
            max_age_orbit_s: 120.0,
            max_age_clock_s: 60.0,
            max_age_hr_clock_s: 10.0,
            max_age_bias_s: 1800.0,
            glonass_relativity: true,
        }
    }
}

/// Dernières corrections connues, par satellite.
#[derive(Debug, Clone, Default)]
pub struct SsrStore {
    pub sats: HashMap<Sat, SsrSat>,
    pub vtec: Option<Timed<Vtec>>,
    pub opts: SsrOptions,
    /// Fournisseur et solution du dernier message ingéré.
    pub provider_id: Option<u16>,
    pub solution_id: Option<u8>,
    pub messages: u64,
    /// Messages refusés parce que déjà périmés à leur arrivée (paquet retardé, époque figée).
    pub stale_rejected: u64,
    /// Messages refusés parce que datés du futur (époque fausse d'un fournisseur) : acceptés, ils
    /// feraient ignorer comme « plus anciennes » toutes les corrections justes qui suivent.
    pub future_rejected: u64,
    /// Entrées ignorées parce qu'une correction plus récente est déjà connue (paquet en retard).
    pub older_ignored: u64,
    /// Corrections contradictoires (même époque, valeur ou source différente) : écartées
    /// jusqu'à l'époque suivante.
    pub contradictions: u64,
}

/// Avance maximale (s) de l'époque d'un message sur son instant de réception. Large : en
/// relecture de fichier, l'instant de réception est celui de la dernière époque d'observations
/// (jusqu'à plusieurs minutes de retard sur le flux pour des données décimées).
const MAX_FUTURE_S: f64 = 300.0;

fn constellation_sys(c: Constellation) -> Sys {
    c
}

impl SsrStore {
    pub fn new(opts: SsrOptions) -> Self {
        SsrStore {
            opts,
            ..Default::default()
        }
    }

    /// Époque GPS d'un en-tête SSR, levée d'ambiguïté par l'instant de réception.
    pub fn epoch_of(&self, m: &SsrMessage, received: Epoch) -> Epoch {
        let h = &m.header;
        if h.epoch_is_tod {
            return Epoch::from_glonass_tod(h.epoch_s as f64, received);
        }
        let mut tow = h.epoch_s as f64;
        if h.format == SsrFormat::Rtcm
            && h.constellation == Some(Constellation::Beidou)
            && self.opts.bds_epoch_is_bdt
        {
            tow += crate::time::BDT_GPS_OFFSET_S as f64;
        }
        let (week, _) = received.to_gps();
        let e = Epoch::from_gps(week, tow);
        let d = e.diff(received);
        if d > WEEK_S as f64 / 2.0 {
            Epoch::from_gps(week - 1, tow)
        } else if d < -(WEEK_S as f64) / 2.0 {
            Epoch::from_gps(week + 1, tow)
        } else {
            e
        }
    }

    /// Ingère un message décodé. Retourne le nombre d'entrées mises à jour.
    pub fn ingest(&mut self, m: &SsrMessage, received: Epoch) -> usize {
        self.messages += 1;
        self.provider_id = Some(m.header.provider_id);
        self.solution_id = Some(m.header.solution_id);
        let epoch = self.epoch_of(m, received);
        let udi = m.header.update_interval_s();
        let t0 = if self.opts.half_interval {
            epoch + udi / 2.0
        } else {
            epoch
        };
        let iod_ssr = m.header.iod_ssr;
        // Paquet déjà périmé à l'arrivée (retardé dans un tampon, complété tard avec son époque
        // d'origine) : refusé, il ne doit jamais passer pour une correction récente.
        let max_age = match &m.body {
            SsrBody::Orbit(_) => self.opts.max_age_orbit_s,
            SsrBody::Clock(_) | SsrBody::OrbitClock(_) => self.opts.max_age_clock_s,
            SsrBody::HighRateClock(_) => self.opts.max_age_hr_clock_s,
            _ => self.opts.max_age_bias_s,
        };
        if received.diff(epoch) > max_age {
            self.stale_rejected += 1;
            return 0;
        }
        // Époque dans le futur (le champ de 20 bits va jusqu'à 12 jours, et se replie à ± une
        // demi-semaine) : refusée. Mémorisée, elle bloquerait ce satellite jusqu'à 3,5 jours,
        // toute correction juste étant alors « plus ancienne ».
        if epoch.diff(received) > max_age.max(MAX_FUTURE_S) {
            self.future_rejected += 1;
            return 0;
        }
        fn mk<T>(stamp: &Timed<()>, value: T) -> Timed<T> {
            Timed {
                value,
                t0: stamp.t0,
                epoch: stamp.epoch,
                update_interval_s: stamp.update_interval_s,
                iod_ssr: stamp.iod_ssr,
                received: stamp.received,
                source: stamp.source,
                contradicted: false,
            }
        }
        let stamp = Timed {
            value: (),
            t0,
            epoch,
            update_interval_s: udi,
            iod_ssr,
            received,
            source: (m.header.provider_id, m.header.solution_id),
            contradicted: false,
        };
        let Some(c) = m.header.constellation else {
            if let SsrBody::Vtec(v) = &m.body {
                self.vtec = Some(mk(&stamp, v.clone()));
                return 1;
            }
            return 0;
        };
        let sys = constellation_sys(c);
        let mut n = 0;
        let (mut older, mut contra) = (0u64, 0u64);
        let mut count = |r: Update| match r {
            Update::Replaced => n += 1,
            Update::Duplicate => {}
            Update::Older => older += 1,
            Update::Contradiction => contra += 1,
        };
        match &m.body {
            SsrBody::Orbit(v) => {
                for o in v {
                    let e = self.sats.entry(Sat::new(sys, o.prn)).or_default();
                    count(update(&mut e.orbit, mk(&stamp, *o)));
                }
            }
            SsrBody::Clock(v) => {
                for c in v {
                    let e = self.sats.entry(Sat::new(sys, c.prn)).or_default();
                    count(update(&mut e.clock, mk(&stamp, *c)));
                }
            }
            SsrBody::OrbitClock(v) => {
                for (o, c) in v {
                    let e = self.sats.entry(Sat::new(sys, o.prn)).or_default();
                    let ro = update(&mut e.orbit, mk(&stamp, *o));
                    let rc = update(&mut e.clock, mk(&stamp, *c));
                    // Une entrée par satellite, comme avant : remplacée si l'une l'est.
                    count(match (ro, rc) {
                        (Update::Contradiction, _) | (_, Update::Contradiction) => {
                            Update::Contradiction
                        }
                        (Update::Replaced, _) | (_, Update::Replaced) => Update::Replaced,
                        (Update::Older, _) | (_, Update::Older) => Update::Older,
                        _ => Update::Duplicate,
                    });
                }
            }
            SsrBody::HighRateClock(v) => {
                for h in v {
                    let e = self.sats.entry(Sat::new(sys, h.prn)).or_default();
                    count(update(&mut e.hr_clock, mk(&stamp, h.dclk)));
                }
            }
            SsrBody::CodeBias(v) => {
                for entry in v {
                    let e = self.sats.entry(Sat::new(sys, entry.prn)).or_default();
                    for b in &entry.biases {
                        if let Some(sig) = b.signal {
                            count(update_map(&mut e.code_bias, sig, mk(&stamp, b.bias)));
                        }
                    }
                }
            }
            SsrBody::PhaseBias(v) => {
                for entry in v {
                    let e = self.sats.entry(Sat::new(sys, entry.prn)).or_default();
                    if update(
                        &mut e.yaw,
                        mk(&stamp, (entry.yaw_deg, entry.yaw_rate_deg_s)),
                    ) == Update::Older
                    {
                        count(Update::Older);
                        continue;
                    }
                    for b in &entry.biases {
                        if let Some(sig) = b.signal {
                            count(update_map(&mut e.phase_bias, sig, mk(&stamp, *b)));
                        }
                    }
                }
            }
            SsrBody::Ura(v) => {
                for u in v {
                    let e = self.sats.entry(Sat::new(sys, u.prn)).or_default();
                    count(update(&mut e.ura_m, mk(&stamp, u.ura_m)));
                }
            }
            SsrBody::Vtec(v) => {
                self.vtec = Some(mk(&stamp, v.clone()));
                n += 1;
            }
        }
        self.older_ignored += older;
        self.contradictions += contra;
        n
    }

    /// Biais de code (m, à ajouter) d'un signal, s'il est connu et récent.
    /// Avec l'horloge du satellite, il doit venir du même jeu (IOD SSR) et de la même source.
    pub fn code_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<f64> {
        let s = self.sats.get(&sat)?;
        let b = s.code_bias.get(&sig)?;
        if b.contradicted || s.clock.as_ref().is_some_and(|c| !b.goes_with(c)) {
            return None;
        }
        (t.diff(b.epoch).abs() <= self.opts.max_age_bias_s).then_some(b.value)
    }

    /// Biais de phase (m, à ajouter) d'un signal.
    pub fn phase_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<&PhaseBias> {
        let s = self.sats.get(&sat)?;
        let b = s.phase_bias.get(&sig)?;
        if b.contradicted || s.clock.as_ref().is_some_and(|c| !b.goes_with(c)) {
            return None;
        }
        (t.diff(b.epoch).abs() <= self.opts.max_age_bias_s).then_some(&b.value)
    }

    /// Les valeurs d'IOD sous lesquelles une éphéméride peut être désignée par un SSR.
    pub fn iod_candidates(eph: &Ephemeris) -> Vec<u32> {
        match eph {
            Ephemeris::Kepler(e) => match e.sat.sys {
                Sys::Galileo => vec![e.iode, e.iode & 0xff],
                Sys::Beidou => {
                    let (_, sow) = e.toe.to_bdt();
                    vec![
                        e.iode,
                        ((sow / 720.0).round() as u32) % 240,
                        ((sow / 8.0).round() as u32) & 0x3ff,
                    ]
                }
                _ => vec![e.iode],
            },
            Ephemeris::Glonass(g) => vec![g.iode],
        }
    }

    /// Éphéméride désignée par l'IOD d'une correction d'orbite.
    pub fn matching_eph(nav: &NavStore, sat: Sat, iod: u32, t: Epoch) -> Option<&Ephemeris> {
        let mut best: Option<&Ephemeris> = None;
        for e in nav.all(sat) {
            if !e.healthy() || !Self::iod_candidates(e).contains(&iod) {
                continue;
            }
            if t.diff(e.toe()).abs() > 1.5 * e.max_age() {
                continue;
            }
            if best.is_none_or(|b| t.diff(e.toe()).abs() < t.diff(b.toe()).abs()) {
                best = Some(e);
            }
        }
        best
    }

    /// Position, vitesse et horloge précises à l'instant d'émission `t`, ou `None` si les
    /// corrections manquent, sont périmées ou ne correspondent à aucune éphéméride.
    pub fn precise_state(&self, nav: &NavStore, sat: Sat, t: Epoch) -> Option<SatState> {
        let s = self.sats.get(&sat)?;
        let orbit = s.orbit.as_ref()?;
        let clock = s.clock.as_ref()?;
        if t.diff(orbit.epoch).abs() > self.opts.max_age_orbit_s
            || t.diff(clock.epoch).abs() > self.opts.max_age_clock_s
        {
            return None;
        }
        // Orbite et horloge : même jeu (IOD SSR), même source, sans contradiction.
        if clock.contradicted || !orbit.goes_with(clock) {
            return None;
        }
        let eph = Self::matching_eph(nav, sat, orbit.value.iod, t)?;
        let mut st = eph.state(t);
        let (r, v) = (st.pos, st.vel);
        let vn = norm(&v);
        let ea = [v[0] / vn, v[1] / vn, v[2] / vn];
        let rc = cross(&r, &v);
        let rcn = norm(&rc);
        if vn == 0.0 || rcn == 0.0 {
            return None;
        }
        let ec = [rc[0] / rcn, rc[1] / rcn, rc[2] / rcn];
        let er = cross(&ea, &ec);
        let dt = t.diff(orbit.t0);
        let o = &orbit.value;
        let d = [
            o.radial + o.dot_radial * dt,
            o.along + o.dot_along * dt,
            o.cross + o.dot_cross * dt,
        ];
        for k in 0..3 {
            st.pos[k] -= er[k] * d[0] + ea[k] * d[1] + ec[k] * d[2];
        }
        let dtc = t.diff(clock.t0);
        let c = &clock.value;
        let mut dclk = c.c0 + c.c1 * dtc + c.c2 * dtc * dtc;
        if let Some(h) = &s.hr_clock {
            if t.diff(h.epoch).abs() <= self.opts.max_age_hr_clock_s && h.goes_with(clock) {
                dclk += h.value;
            }
        }
        st.clk += dclk / C;
        st.clk_drift += c.c1 / C;
        if sat.sys == Sys::Glonass && self.opts.glonass_relativity {
            st.clk -= 2.0 * dot(&st.pos, &st.vel) / (C * C);
        }
        st.var = match &s.ura_m {
            Some(u) if t.diff(u.epoch).abs() <= self.opts.max_age_bias_s => u.value * u.value,
            _ => 0.03 * 0.03,
        };
        Some(st)
    }

    /// Âge (s) de la correction d'orbite la plus récente d'un satellite.
    pub fn orbit_age(&self, sat: Sat, t: Epoch) -> Option<f64> {
        Some(t.diff(self.sats.get(&sat)?.orbit.as_ref()?.epoch))
    }
}

fn norm(v: &[f64; 3]) -> f64 {
    dot(v, v).sqrt()
}
fn dot(a: &[f64; 3], b: &[f64; 3]) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
fn cross(a: &[f64; 3], b: &[f64; 3]) -> [f64; 3] {
    [
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    ]
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::eph::{EphSource, KeplerEph};
    use gnss_codec::ssr::{SsrHeader, SsrKind};

    fn eph(toe: Epoch, iode: u32) -> KeplerEph {
        KeplerEph {
            sat: Sat::new(Sys::Gps, 7),
            source: EphSource::GpsLnav,
            iode,
            iodc: iode,
            toe,
            toc: toe,
            sqrt_a: 5_153.7,
            e: 0.0123,
            i0: 0.96,
            omega0: 1.7,
            omega: -0.5,
            m0: 2.1,
            delta_n: 0.0,
            omega_dot: 0.0,
            idot: 0.0,
            cuc: 0.0,
            cus: 0.0,
            crc: 0.0,
            crs: 0.0,
            cic: 0.0,
            cis: 0.0,
            af0: 1.5e-4,
            af1: -2.0e-12,
            af2: 0.0,
            tgd: [0.0; 2],
            ura_index: 0,
            health: 0,
            healthy: true,
        }
    }

    fn msg(kind: SsrKind, epoch_s: u32, udi: u8, body: SsrBody) -> SsrMessage {
        SsrMessage {
            header: SsrHeader {
                format: SsrFormat::Igs { version: 1 },
                kind,
                constellation: Some(Constellation::Gps),
                epoch_s,
                epoch_is_tod: false,
                update_interval: udi,
                multiple_message: false,
                regional_crs: matches!(kind, SsrKind::Orbit | SsrKind::OrbitClock).then_some(false),
                iod_ssr: 3,
                provider_id: 1,
                solution_id: 0,
                dispersive_bias_consistency: None,
                mw_consistency: None,
            },
            body,
        }
    }

    fn orbite_horloge(prn: u8, radial: f64) -> SsrBody {
        SsrBody::OrbitClock(vec![(
            OrbitCorr {
                prn,
                iod: 42,
                iod_extra: None,
                radial,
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
        )])
    }

    /// Cas limite relevé (complément SSR V2) : un paquet partiel complété 180 s plus
    /// tard porte toujours son époque d'origine (GPST « figé ») ; il ne doit pas passer pour
    /// une correction récente.
    #[test]
    fn paquet_complete_tard_refuse() {
        let toe = Epoch::from_gps(2442, 302_400.0);
        let mut nav = NavStore::new();
        nav.insert(Ephemeris::Kepler(eph(toe, 42)));
        let sat = Sat::new(Sys::Gps, 7);
        let mut store = SsrStore::new(SsrOptions::default());
        let m = msg(SsrKind::OrbitClock, 302_400 + 60, 2, orbite_horloge(7, 0.5));
        // Arrivée 180 s après l'époque du message.
        let arrived = toe + 60.0 + 180.0;
        assert_eq!(store.ingest(&m, arrived), 0);
        assert_eq!(store.stale_rejected, 1);
        assert!(store.precise_state(&nav, sat, arrived).is_none());
        // Le même message à l'heure est accepté.
        assert_eq!(store.ingest(&m, toe + 61.0), 1);
        assert!(store.precise_state(&nav, sat, toe + 62.0).is_some());
    }

    /// Un paquet en retard (encore valide) ne remplace jamais une correction plus récente.
    /// Une époque fausse, datée de deux jours plus tard, ne doit pas geler le satellite : avant,
    /// elle était mémorisée et toutes les corrections justes suivantes étaient ignorées comme
    /// « plus anciennes », jusqu'à 3,5 jours (audit du 10/11).
    #[test]
    fn epoque_du_futur_refusee() {
        let toe = Epoch::from_gps(2442, 302_400.0);
        let mut nav = NavStore::new();
        nav.insert(Ephemeris::Kepler(eph(toe, 42)));
        let sat = Sat::new(Sys::Gps, 7);
        let mut store = SsrStore::default();
        let m = |tow: u32| msg(SsrKind::OrbitClock, tow, 2, orbite_horloge(7, 0.5));
        assert_eq!(store.ingest(&m(302_400), toe + 2.0), 1);
        assert_eq!(store.ingest(&m(302_400 + 2 * 86_400), toe + 7.0), 0);
        assert_eq!(store.future_rejected, 1);
        assert_eq!(
            store.ingest(&m(302_410), toe + 12.0),
            1,
            "la suite est acceptée"
        );
        assert_eq!(store.older_ignored, 0);
        assert!(store.precise_state(&nav, sat, toe + 12.0).is_some());
        // Une légère avance (horloge du serveur en retard, relecture décimée) reste admise.
        assert_eq!(store.ingest(&m(302_500), toe + 13.0), 1);
        assert_eq!(store.future_rejected, 1);
    }

    #[test]
    fn paquet_ancien_ne_remplace_pas_le_recent() {
        let toe = Epoch::from_gps(2442, 302_400.0);
        let mut store = SsrStore::new(SsrOptions::default());
        let sat = Sat::new(Sys::Gps, 7);
        let recent = msg(SsrKind::OrbitClock, 302_400 + 90, 2, orbite_horloge(7, 0.9));
        let ancien = msg(SsrKind::OrbitClock, 302_400 + 60, 2, orbite_horloge(7, 0.5));
        assert_eq!(store.ingest(&recent, toe + 91.0), 1);
        assert_eq!(store.ingest(&ancien, toe + 95.0), 0);
        assert_eq!(store.older_ignored, 1);
        let o = store.sats[&sat].orbit.as_ref().unwrap();
        assert_eq!(o.value.radial, 0.9);
        assert_eq!(o.epoch, Epoch::from_gps(2442, 302_490.0));
    }

    /// Même époque, autre valeur : contradiction (deux sources mêlées, ou flux corrompu).
    /// L'entrée est écartée jusqu'à la correction suivante ; un doublon identique ne compte pas.
    #[test]
    fn contradiction_a_la_meme_epoque() {
        let toe = Epoch::from_gps(2442, 302_400.0);
        let mut nav = NavStore::new();
        nav.insert(Ephemeris::Kepler(eph(toe, 42)));
        let sat = Sat::new(Sys::Gps, 7);
        let mut store = SsrStore::new(SsrOptions::default());
        let a = msg(SsrKind::OrbitClock, 302_400 + 60, 2, orbite_horloge(7, 0.5));
        assert_eq!(store.ingest(&a, toe + 61.0), 1);
        assert_eq!(store.ingest(&a, toe + 61.5), 0);
        assert_eq!(store.contradictions, 0);
        assert!(store.precise_state(&nav, sat, toe + 62.0).is_some());
        let b = msg(SsrKind::OrbitClock, 302_400 + 60, 2, orbite_horloge(7, 0.7));
        store.ingest(&b, toe + 62.0);
        assert_eq!(store.contradictions, 1);
        assert!(store.precise_state(&nav, sat, toe + 62.5).is_none());
        // Rejouer la première valeur ne lève pas la contradiction ; l'époque suivante, si.
        store.ingest(&a, toe + 63.0);
        assert!(store.precise_state(&nav, sat, toe + 63.5).is_none());
        let c = msg(SsrKind::OrbitClock, 302_400 + 65, 2, orbite_horloge(7, 0.5));
        assert_eq!(store.ingest(&c, toe + 66.0), 1);
        assert!(store.precise_state(&nav, sat, toe + 66.5).is_some());
    }

    /// Bascule entre deux sources SSR sur un même mountpoint : l'orbite de l'une ne s'applique
    /// jamais avec l'horloge de l'autre, même à IOD SSR égal.
    #[test]
    fn orbite_et_horloge_de_sources_differentes() {
        let toe = Epoch::from_gps(2442, 302_400.0);
        let mut nav = NavStore::new();
        nav.insert(Ephemeris::Kepler(eph(toe, 42)));
        let sat = Sat::new(Sys::Gps, 7);
        let mut store = SsrStore::new(SsrOptions::default());
        let o = msg(
            SsrKind::Orbit,
            302_400 + 60,
            2,
            SsrBody::Orbit(vec![OrbitCorr {
                prn: 7,
                iod: 42,
                iod_extra: None,
                radial: 0.5,
                along: 0.0,
                cross: 0.0,
                dot_radial: 0.0,
                dot_along: 0.0,
                dot_cross: 0.0,
            }]),
        );
        let mut h = msg(
            SsrKind::Clock,
            302_400 + 60,
            2,
            SsrBody::Clock(vec![ClockCorr {
                prn: 7,
                c0: 0.1,
                c1: 0.0,
                c2: 0.0,
            }]),
        );
        h.header.provider_id = 2;
        store.ingest(&o, toe + 61.0);
        store.ingest(&h, toe + 61.0);
        assert!(store.precise_state(&nav, sat, toe + 62.0).is_none());
        h.header.provider_id = 1;
        h.header.epoch_s += 5;
        store.ingest(&h, toe + 66.0);
        assert!(store.precise_state(&nav, sat, toe + 66.5).is_some());
    }

    /// Un biais de code ne s'applique qu'avec l'horloge de son jeu (IOD SSR) et de sa source.
    #[test]
    fn biais_du_meme_jeu_que_l_horloge() {
        let toe = Epoch::from_gps(2442, 302_400.0);
        let sat = Sat::new(Sys::Gps, 7);
        let sig = Signal::new(1, 'C');
        let mut store = SsrStore::new(SsrOptions::default());
        store.ingest(
            &msg(SsrKind::OrbitClock, 302_400 + 60, 2, orbite_horloge(7, 0.5)),
            toe + 61.0,
        );
        let mut b = msg(
            SsrKind::CodeBias,
            302_400 + 60,
            2,
            SsrBody::CodeBias(vec![gnss_codec::ssr::CodeBiasEntry {
                prn: 7,
                biases: vec![gnss_codec::ssr::CodeBias {
                    indicator: 0,
                    signal: Some(sig),
                    bias: -1.25,
                }],
            }]),
        );
        b.header.iod_ssr = 4;
        store.ingest(&b, toe + 61.0);
        assert_eq!(store.code_bias(sat, sig, toe + 62.0), None);
        b.header.iod_ssr = 3;
        b.header.epoch_s += 5;
        store.ingest(&b, toe + 66.0);
        assert_eq!(store.code_bias(sat, sig, toe + 66.5), Some(-1.25));
    }

    #[test]
    fn application_orbite_et_horloge() {
        let toe = Epoch::from_gps(2442, 302_400.0);
        let mut nav = NavStore::new();
        nav.insert(Ephemeris::Kepler(eph(toe, 42)));
        let sat = Sat::new(Sys::Gps, 7);
        let t = toe + 100.0;
        let brdc = nav.select(sat, t).unwrap().state(t);

        // Correction connue dans le repère RAC, intervalle 60 s : t0 = époque + 30 s.
        let epoch_s = 302_400 + 60; // époque SSR = toe + 60 → t0 = toe + 90, dt = 10 s
        let o = OrbitCorr {
            prn: 7,
            iod: 42,
            iod_extra: None,
            radial: 0.5,
            along: -1.0,
            cross: 0.25,
            dot_radial: 0.001,
            dot_along: 0.002,
            dot_cross: -0.0005,
        };
        let c = ClockCorr {
            prn: 7,
            c0: 1.2,
            c1: 0.01,
            c2: 0.0001,
        };
        let mut store = SsrStore::new(SsrOptions::default());
        let received = toe + 61.0;
        store.ingest(
            &msg(
                SsrKind::OrbitClock,
                epoch_s,
                6,
                SsrBody::OrbitClock(vec![(o, c)]),
            ),
            received,
        );
        let p = store.precise_state(&nav, sat, t).unwrap();

        // Repère RAC construit indépendamment.
        let (r, v) = (brdc.pos, brdc.vel);
        let ea = {
            let n = norm(&v);
            [v[0] / n, v[1] / n, v[2] / n]
        };
        let ec = {
            let h = cross(&r, &v);
            let n = norm(&h);
            [h[0] / n, h[1] / n, h[2] / n]
        };
        let er = cross(&ea, &ec);
        let dt = 10.0;
        let d = [0.5 + 0.001 * dt, -1.0 + 0.002 * dt, 0.25 - 0.0005 * dt];
        for k in 0..3 {
            let expected = r[k] - (er[k] * d[0] + ea[k] * d[1] + ec[k] * d[2]);
            assert!((p.pos[k] - expected).abs() < 1e-9, "{k}");
        }
        // |δX| = |δO| (repère orthonormé).
        let dx: f64 = (0..3)
            .map(|k| (p.pos[k] - r[k]).powi(2))
            .sum::<f64>()
            .sqrt();
        let dn: f64 = d.iter().map(|x| x * x).sum::<f64>().sqrt();
        assert!((dx - dn).abs() < 1e-9);
        // Horloge : + (C0 + C1·dt + C2·dt²)/c.
        let dclk = (1.2 + 0.01 * dt + 0.0001 * dt * dt) / C;
        assert!((p.clk - brdc.clk - dclk).abs() < 1e-15);
        assert_eq!(p.iode, 42);

        // Horloge haute cadence ajoutée quand elle est fraîche.
        store.ingest(
            &msg(
                SsrKind::HighRateClock,
                302_400 + 105,
                0,
                SsrBody::HighRateClock(vec![gnss_codec::ssr::HighRateClock { prn: 7, dclk: 0.03 }]),
            ),
            toe + 106.0,
        );
        let p2 = store.precise_state(&nav, sat, toe + 108.0).unwrap();
        let dt2 = 18.0;
        let dclk2 = (1.2 + 0.01 * dt2 + 0.0001 * dt2 * dt2 + 0.03) / C;
        let brdc2 = nav.select(sat, toe + 108.0).unwrap().state(toe + 108.0);
        assert!((p2.clk - brdc2.clk - dclk2).abs() < 1e-15);

        // Sans demi-intervalle : dt = 40 s.
        let mut store2 = SsrStore::new(SsrOptions {
            half_interval: false,
            ..Default::default()
        });
        store2.ingest(
            &msg(
                SsrKind::OrbitClock,
                epoch_s,
                6,
                SsrBody::OrbitClock(vec![(o, c)]),
            ),
            received,
        );
        let p3 = store2.precise_state(&nav, sat, t).unwrap();
        let dclk3 = (1.2 + 0.01 * 40.0 + 0.0001 * 1600.0) / C;
        assert!((p3.clk - brdc.clk - dclk3).abs() < 1e-15);

        // IOD inconnu ou correction périmée : rien.
        let mut store3 = SsrStore::new(SsrOptions::default());
        let mut o2 = o;
        o2.iod = 43;
        store3.ingest(
            &msg(
                SsrKind::OrbitClock,
                epoch_s,
                6,
                SsrBody::OrbitClock(vec![(o2, c)]),
            ),
            received,
        );
        assert!(store3.precise_state(&nav, sat, t).is_none());
        assert!(store.precise_state(&nav, sat, toe + 400.0).is_none());
    }

    #[test]
    fn epoques() {
        let store = SsrStore::new(SsrOptions::default());
        let received = Epoch::from_gps(2443, 10.0);
        let m = msg(SsrKind::Clock, 604_790, 0, SsrBody::Clock(vec![]));
        // Époque de fin de semaine reçue juste après le changement de semaine.
        assert_eq!(store.epoch_of(&m, received).to_gps(), (2442, 604_790.0));
        let mut g = msg(SsrKind::Clock, 43_200 + 15, 0, SsrBody::Clock(vec![]));
        g.header.constellation = Some(Constellation::Glonass);
        g.header.format = SsrFormat::Rtcm;
        g.header.epoch_is_tod = true;
        let received = Epoch::from_utc(2026, 10, 31, 9, 0, 0.0); // 12:00 MSK
        let e = store.epoch_of(&g, received);
        assert!((e.diff(received) - 15.0).abs() < 1e-6);
    }

    #[test]
    fn candidats_iod() {
        let toe = Epoch::from_bdt(900, 86_400.0 + 7200.0);
        let mut e = eph(toe, 5);
        e.sat = Sat::new(Sys::Beidou, 20);
        let c = SsrStore::iod_candidates(&Ephemeris::Kepler(e));
        assert!(c.contains(&5));
        assert!(c.contains(&(93_600 / 720)));
        let mut e = eph(Epoch::from_gps(2442, 0.0), 0x2ab);
        e.sat = Sat::new(Sys::Galileo, 3);
        let c = SsrStore::iod_candidates(&Ephemeris::Kepler(e));
        assert_eq!(c, vec![0x2ab, 0xab]);
    }
}

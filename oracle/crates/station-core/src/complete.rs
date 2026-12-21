//! Complément de constellations (`[pipeline.complete]`, Master) : un récepteur qui ne suit pas
//! une constellation (GLONASS absent, BeiDou coupé par le firmware…) est complété, époque par
//! époque, par un autre récepteur branché sur la même antenne. Un seul flux en sort.
//!
//! Règles :
//! - une constellation est « manquante » quand le récepteur de la chaîne n'en a émis aucun MSM
//!   depuis 5 s ; seules les constellations manquantes sont prises chez l'autre récepteur ;
//! - les MSM pris portent l'identifiant de station de la chaîne et le drapeau « autre message à
//!   suivre » (MMB) à 1 ; la trame qui clôt l'époque (MMB à 0) reste la dernière de l'époque :
//!   elle est retenue au plus 300 ms, le temps que l'autre récepteur livre la même époque ;
//! - les époques sont comparées en temps GPS (GLONASS : UTC + 3 h, secondes intercalaires ;
//!   BeiDou : GPS − 14 s) ; un MSM qui arrive après la clôture de son époque est écarté ;
//! - les éphémérides d'une constellation manquante (1019, 1020, 1041–1046) passent aussi, si le
//!   récepteur de la chaîne n'en émet pas lui-même.

use std::collections::HashMap;

use gnss_codec::msm::{decode_msm_header, MsmEpoch};
use gnss_codec::{try_encode_frame, Frame};

/// Silence d'une constellation au-delà duquel elle est prise chez l'autre récepteur (ms).
pub const MISSING_AFTER_MS: i64 = 5_000;
/// Attente maximale de l'autre récepteur avant de clore l'époque (ms).
pub const HOLD_MS: i64 = 300;
const DAY_MS: i64 = 86_400_000;

/// Lettre de constellation d'un type de message (MSM ou éphémérides).
pub fn constellation_of(t: u16) -> Option<char> {
    Some(match t {
        1071..=1077 | 1019 => 'G',
        1081..=1087 | 1020 => 'R',
        1091..=1097 | 1045 | 1046 => 'E',
        1101..=1107 => 'S',
        1111..=1117 | 1044 => 'J',
        1121..=1127 | 1042 => 'C',
        1131..=1137 | 1041 => 'I',
        _ => return None,
    })
}

fn is_eph(t: u16) -> bool {
    matches!(t, 1019 | 1020 | 1041 | 1042 | 1044 | 1045 | 1046)
}

/// Époque d'un MSM en millisecondes du jour, temps GPS.
pub fn epoch_key(e: MsmEpoch) -> i64 {
    let ms = match e {
        MsmEpoch::GpsTow(t) => t as i64,
        MsmEpoch::BdsTow(t) => t as i64 + 14_000,
        MsmEpoch::Glonass { tod_ms, .. } => {
            // GPS − UTC en vigueur (table, ou saut annoncé par les signaux).
            let leap_s = gnss_codec::time::current_gps_utc_leap_s();
            tod_ms as i64 - 3 * 3_600_000 + leap_s * 1000
        }
    };
    ms.rem_euclid(DAY_MS)
}

fn same_epoch(a: i64, b: i64) -> bool {
    let d = (a - b).rem_euclid(DAY_MS);
    d <= 10 || d >= DAY_MS - 10
}

/// Met le drapeau MMB (bit 54) d'un MSM à 1 et l'identifiant de station à `station_id`.
fn not_last(payload: &mut [u8], station_id: Option<u16>) {
    if payload.len() > 6 {
        payload[6] |= 0x02;
    }
    if let Some(id) = station_id {
        crate::pipeline::set_station_id(payload, id);
    }
}

/// Ce que le complément rend : trames à traiter et émettre dans l'ordre.
#[derive(Default)]
pub struct Completer {
    /// Dernier MSM émis par le récepteur de la chaîne, par constellation.
    own_obs: HashMap<char, i64>,
    /// Dernière éphéméride du récepteur de la chaîne, par constellation.
    own_eph: HashMap<char, i64>,
    /// Identifiant de station des MSM du récepteur de la chaîne (avant réécriture).
    station_id: Option<u16>,
    /// MSM de l'autre récepteur en attente de leur époque (époque, arrivée, charge utile).
    pending: Vec<(i64, i64, Vec<u8>)>,
    /// Époques que l'autre récepteur a closes.
    closed_other: Vec<i64>,
    /// Trame de clôture retenue (époque, trame, depuis).
    held: Option<(i64, Frame, i64)>,
    /// Dernière époque close.
    released: Option<i64>,
    /// L'autre récepteur a complété il y a moins de 3 s : les clôtures l'attendent.
    active_recently: bool,
    last_other_ms: i64,
    /// MSM et éphémérides ajoutés depuis le démarrage.
    pub added: u64,
}

impl Completer {
    /// Drop pending epochs on a receiver-context change, keeping lifetime statistics.
    pub fn reset_source(&mut self) {
        let added = self.added;
        *self = Self::default();
        self.added = added;
    }
    /// Constellations manquantes en ce moment (pour l'état de la chaîne).
    pub fn missing(&self, now: i64, seen_other: &[char]) -> Vec<char> {
        seen_other
            .iter()
            .copied()
            .filter(|c| self.is_missing(*c, now))
            .collect()
    }

    fn is_missing(&self, c: char, now: i64) -> bool {
        self.own_obs
            .get(&c)
            .is_none_or(|t| now - *t > MISSING_AFTER_MS)
    }

    /// Échéance de la trame retenue, s'il y en a une.
    pub fn deadline(&self) -> Option<i64> {
        self.held.as_ref().map(|(_, _, since)| since + HOLD_MS)
    }

    /// Trame du récepteur de la chaîne (déjà retenue par le choix d'entrée) : rend les trames à
    /// émettre maintenant (vide si la clôture d'époque est retenue).
    pub fn own(&mut self, f: Frame, now: i64) -> Vec<Frame> {
        let t = f.msg_type();
        if is_eph(t) {
            if let Some(c) = constellation_of(t) {
                self.own_eph.insert(c, now);
            }
            return vec![f];
        }
        let Some(h) = decode_msm_header(f.payload()) else {
            return vec![f];
        };
        if let Some(c) = constellation_of(h.msg_type) {
            self.own_obs.insert(c, now);
        }
        self.station_id = Some(h.station_id);
        if h.multiple_message {
            return vec![f];
        }
        // Clôture d'époque : on la retient si l'autre récepteur n'a pas encore livré cette époque.
        let e = epoch_key(h.epoch);
        let mut out = Vec::new();
        if let Some((he, hf, _)) = self.held.take() {
            // Clôture précédente encore retenue (récepteur à plus de 3 Hz) : elle part d'abord.
            out.extend(self.release(he, hf));
        }
        if self.closed_other.iter().any(|x| same_epoch(*x, e)) || !self.has_pending_or_soon(e, now)
        {
            out.extend(self.release(e, f));
        } else {
            self.held = Some((e, f, now));
        }
        out
    }

    /// Faut-il attendre l'autre récepteur pour l'époque `e` ? Oui s'il a déjà livré une partie de
    /// cette époque, ou s'il complète en ce moment (dernière livraison il y a moins de 3 s).
    fn has_pending_or_soon(&self, e: i64, now: i64) -> bool {
        self.pending.iter().any(|(pe, _, _)| same_epoch(*pe, e))
            || (self.active_recently && now - self.last_other_ms <= 3_000)
    }

    /// Trame de l'autre récepteur (chaîne `from`).
    pub fn other(&mut self, f: Frame, now: i64) -> Vec<Frame> {
        let t = f.msg_type();
        self.pending.retain(|(_, at, _)| now - at <= 2_000);
        if self.closed_other.len() > 8 {
            self.closed_other.drain(..self.closed_other.len() - 8);
        }
        if is_eph(t) {
            let Some(c) = constellation_of(t) else {
                return vec![];
            };
            let own_eph_recent = self.own_eph.get(&c).is_some_and(|x| now - *x < 300_000);
            if self.is_missing(c, now) && !own_eph_recent && !self.own_obs.is_empty() {
                self.added += 1;
                return vec![f];
            }
            return vec![];
        }
        let Some(h) = decode_msm_header(f.payload()) else {
            return vec![];
        };
        let e = epoch_key(h.epoch);
        let closes = !h.multiple_message;
        let keep = constellation_of(h.msg_type).is_some_and(|c| self.is_missing(c, now))
            && !self.own_obs.is_empty();
        let late = self.released.is_some_and(|r| same_epoch(r, e));
        if keep {
            // Même en retard, l'autre récepteur complète : les clôtures suivantes l'attendront.
            self.active_recently = true;
            self.last_other_ms = now;
            if !late {
                let mut p = f.payload().to_vec();
                not_last(&mut p, self.station_id);
                self.pending.push((e, now, p));
            }
        }
        if closes {
            self.closed_other.push(e);
            if self
                .held
                .as_ref()
                .is_some_and(|(he, _, _)| same_epoch(*he, e))
            {
                if let Some((he, hf, _)) = self.held.take() {
                    return self.release(he, hf);
                }
            }
        }
        vec![]
    }

    /// Échéance passée : la clôture retenue part, avec ce qui est arrivé de son époque.
    pub fn on_timeout(&mut self, now: i64) -> Vec<Frame> {
        match self.deadline() {
            Some(d) if now >= d => match self.held.take() {
                Some((he, hf, _)) => self.release(he, hf),
                None => vec![],
            },
            _ => vec![],
        }
    }

    fn release(&mut self, e: i64, closing: Frame) -> Vec<Frame> {
        let mut out = Vec::new();
        let mut rest = Vec::new();
        for (pe, at, p) in self.pending.drain(..) {
            if same_epoch(pe, e) {
                match try_encode_frame(&p) {
                    Ok(raw) => out.push(Frame { raw }),
                    Err(err) => tracing::warn!("complément d'époque écarté : {err}"),
                }
            } else if (pe - e).rem_euclid(DAY_MS) < DAY_MS / 2 {
                // Époque à venir : gardée.
                rest.push((pe, at, p));
            }
        }
        self.pending = rest;
        self.added += out.len() as u64;
        self.released = Some(e);
        out.push(closing);
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use gnss_codec::encode_frame;

    /// En-tête MSM minimal (un satellite, un signal) : type, station, époque brute, MMB.
    fn msm(t: u16, station: u16, epoch: u32, mmb: bool) -> Frame {
        let mut bits: Vec<bool> = Vec::new();
        let mut put = |v: u64, n: usize| {
            for k in (0..n).rev() {
                bits.push((v >> k) & 1 == 1);
            }
        };
        put(t as u64, 12);
        put(station as u64, 12);
        put(epoch as u64, 30);
        put(mmb as u64, 1);
        put(0, 3 + 7 + 2 + 2 + 1 + 3);
        put(1u64 << 63, 64);
        put(1u64 << 31, 32);
        put(1, 1);
        put(0, 40);
        let mut p = vec![0u8; bits.len().div_ceil(8)];
        for (i, b) in bits.iter().enumerate() {
            if *b {
                p[i / 8] |= 1 << (7 - i % 8);
            }
        }
        Frame {
            raw: encode_frame(&p),
        }
    }

    fn glo_epoch(gps_tow_ms: u32) -> u32 {
        // Jour 3, ms du jour en temps GLONASS = GPS − 18 s + 3 h.
        let tod = (gps_tow_ms as i64 - 18_000 + 3 * 3_600_000).rem_euclid(DAY_MS) as u32;
        (3 << 27) | tod
    }

    #[test]
    fn epoques_comparees_en_temps_gps() {
        let t = 36_000_000u32;
        let g = decode_msm_header(msm(1077, 1, t, false).payload()).unwrap();
        let r = decode_msm_header(msm(1087, 1, glo_epoch(t), false).payload()).unwrap();
        let c = decode_msm_header(msm(1127, 1, t - 14_000, false).payload()).unwrap();
        assert_eq!(epoch_key(g.epoch), epoch_key(r.epoch));
        assert_eq!(epoch_key(g.epoch), epoch_key(c.epoch));
    }

    #[test]
    fn glonass_manquant_pris_chez_l_autre_recepteur_avant_la_cloture() {
        let mut c = Completer::default();
        let t = 36_000_000u32;
        // Époque 1 : A émet GPS puis Galileo (clôture) ; B (même antenne) émet GPS et GLONASS.
        assert_eq!(c.own(msm(1077, 7, t, true), 0).len(), 1);
        // B a de l'avance : son GLONASS attend la clôture de A.
        assert!(c.other(msm(1077, 99, t, true), 10).is_empty());
        assert!(c.other(msm(1087, 99, glo_epoch(t), false), 20).is_empty());
        let out = c.own(msm(1097, 7, t, false), 30);
        assert_eq!(out.len(), 2, "GLONASS de B puis clôture de A");
        let h0 = decode_msm_header(out[0].payload()).unwrap();
        assert_eq!(h0.msg_type, 1087);
        assert_eq!(h0.station_id, 7, "identifiant de station de la chaîne");
        assert!(
            h0.multiple_message,
            "d'autres messages suivent dans l'époque"
        );
        let h1 = decode_msm_header(out[1].payload()).unwrap();
        assert_eq!(h1.msg_type, 1097);
        assert!(!h1.multiple_message, "la clôture de A reste la dernière");
        assert_eq!(c.added, 1);
        // Le GPS de B n'est jamais pris : A en émet.
    }

    #[test]
    fn cloture_retenue_puis_liberee_par_l_autre_ou_le_delai() {
        let mut c = Completer::default();
        let t = 36_000_000u32;
        // Une première époque où B arrive en retard : rien n'est pris, mais B est vu actif.
        c.own(msm(1077, 7, t, false), 0);
        assert!(c.other(msm(1087, 99, glo_epoch(t), false), 100).is_empty());
        // Époque suivante : A clôt avant B ; la clôture est retenue…
        let t2 = t + 1000;
        assert!(c.own(msm(1077, 7, t2, false), 1000).is_empty());
        assert_eq!(c.deadline(), Some(1000 + HOLD_MS));
        // … et part avec le GLONASS de B dès que B clôt son époque.
        let out = c.other(msm(1087, 99, glo_epoch(t2), false), 1080);
        assert_eq!(out.len(), 2);
        assert_eq!(out[0].msg_type(), 1087);
        assert_eq!(out[1].msg_type(), 1077);
        // Époque d'après : B ne vient pas, le délai libère la clôture seule.
        let t3 = t2 + 1000;
        assert!(c.own(msm(1077, 7, t3, false), 2000).is_empty());
        assert!(c.on_timeout(2100).is_empty());
        let out = c.on_timeout(2000 + HOLD_MS);
        assert_eq!(out.len(), 1);
        // Le GLONASS de B arrivé après la clôture est écarté.
        assert!(c
            .other(msm(1087, 99, glo_epoch(t3), false), 2400)
            .is_empty());
        assert!(c.own(msm(1077, 7, t3 + 1000, false), 3000).is_empty() || c.deadline().is_none());
    }

    #[test]
    fn constellation_que_la_chaine_emet_jamais_prise() {
        let mut c = Completer::default();
        let t = 36_000_000u32;
        c.own(msm(1087, 7, glo_epoch(t), true), 0);
        c.other(msm(1087, 99, glo_epoch(t), false), 10);
        let out = c.own(msm(1077, 7, t, false), 20);
        assert_eq!(out.len(), 1, "A a son GLONASS : celui de B n'est pas pris");
        // A perd GLONASS depuis plus de 5 s : celui de B est pris.
        let t2 = t + 6000;
        c.own(msm(1077, 7, t2, true), 6000);
        c.other(msm(1087, 99, glo_epoch(t2), false), 6010);
        let out = c.own(msm(1097, 7, t2, false), 6020);
        assert_eq!(out.len(), 2);
        // Éphéméride GLONASS de B : passe, A n'en émet pas.
        let eph = Frame {
            raw: encode_frame(&[0x3f, 0xc0, 0, 0, 0, 0]),
        };
        assert_eq!(eph.msg_type(), 1020);
        assert_eq!(c.other(eph, 6100).len(), 1);
        assert_eq!(c.missing(6100, &['G', 'R']), vec!['R']);
    }

    #[test]
    fn source_change_drops_held_epoch_without_resetting_statistics() {
        let mut c = Completer::default();
        let t = 36_000_000;
        c.own(msm(1077, 7, t, false), 0);
        c.other(msm(1087, 99, glo_epoch(t), false), 100);
        assert!(c.own(msm(1077, 7, t + 1000, false), 1000).is_empty());
        assert!(c.deadline().is_some());
        c.added = 12;
        c.reset_source();
        assert_eq!(c.added, 12);
        assert!(c.deadline().is_none());
        assert!(c.on_timeout(2000).is_empty());
        let fresh = c.own(msm(1077, 8, t + 2000, false), 2000);
        assert_eq!(fresh.len(), 1);
        assert_eq!(decode_msm_header(fresh[0].payload()).unwrap().station_id, 8);
    }
}

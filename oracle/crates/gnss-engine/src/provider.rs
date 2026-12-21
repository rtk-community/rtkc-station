//! Fournisseurs d'états satellites et de biais pour les filtres : éphémérides radiodiffusées
//! seules, radiodiffusées + SSR, ou produits précis (SP3/CLK/BIA, module `products`).

use crate::eph::{NavStore, SatState};
use crate::sat::{frequency, Sat, Signal, Sys};
use crate::ssr::SsrStore;
use crate::time::Epoch;

/// Origine des biais de code satellite à appliquer.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum BiasSource {
    /// Biais par signal des messages SSR (ou OSB des fichiers BIA).
    Products,
    /// TGD/BGD radiodiffusés (horloge référée à la combinaison sans ionosphère P1/P2).
    Broadcast,
    None,
}

pub trait SatProvider {
    /// État du satellite à l'instant d'émission (temps GPS).
    fn sat_state(&self, sat: Sat, t_tx: Epoch) -> Option<SatState>;
    /// Biais de code (m) **à ajouter** à la pseudodistance d'un signal.
    fn code_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<f64>;
    /// Biais de phase (m) **à ajouter** à la phase d'un signal, et indicateur « entier ».
    fn phase_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<(f64, bool)>;
    /// Écart (m, ECEF) entre le centre de phase satellite de la bande `band` et celui que
    /// `sat_state` a retenu, pour les orbites rapportées au centre de masse (SP3). Les PCO
    /// diffèrent d'une fréquence à l'autre de plusieurs centimètres (jusqu'à 15 cm en Galileo
    /// entre E1 et E5a) : sans cet écart, un modèle non combiné fausse chaque ambiguïté d'une
    /// fraction propre au satellite. `None` : rien à corriger (orbites au centre de phase).
    fn sat_pco_delta(&self, _sat: Sat, _band: u8, _t_tx: Epoch) -> Option<[f64; 3]> {
        None
    }
    /// Canal GLONASS.
    fn glo_channel(&self, sat: Sat) -> Option<i8>;
    /// Nom pour les journaux.
    fn name(&self) -> &'static str;
}

/// Éphémérides radiodiffusées seules ; biais TGD/BGD si demandé.
pub struct BroadcastProvider<'a> {
    pub nav: &'a NavStore,
    pub bias: BiasSource,
}

/// TGD/BGD (m, à ajouter) pour un signal : l'horloge radiodiffusée se réfère à la combinaison
/// sans ionosphère P1/P2 (GPS/QZSS), E1/E5b (Galileo I/NAV), B3I (BeiDou).
fn broadcast_group_delay(nav: &NavStore, sat: Sat, sig: Signal, t: Epoch) -> Option<f64> {
    use crate::eph::Ephemeris;
    let e = nav.select(sat, t)?;
    let Ephemeris::Kepler(k) = e else {
        return Some(0.0);
    };
    let c = crate::sat::C;
    let f1 = frequency(sat.sys, 1, None).unwrap_or(1.0);
    let fj = frequency(sat.sys, sig.band, None)?;
    let gamma = (f1 / fj) * (f1 / fj);
    Some(match sat.sys {
        Sys::Gps | Sys::Qzss => match sig.band {
            1 => -c * k.tgd[0],
            2 => -c * gamma * k.tgd[0],
            _ => 0.0,
        },
        Sys::Galileo => match (k.source, sig.band) {
            (crate::eph::EphSource::GalInav, 1) => -c * k.tgd[1],
            (crate::eph::EphSource::GalInav, 7) => -c * gamma * k.tgd[1],
            (crate::eph::EphSource::GalInav, 5) => -c * gamma * k.tgd[0],
            (crate::eph::EphSource::GalFnav, 1) => -c * k.tgd[0],
            (crate::eph::EphSource::GalFnav, 5) => -c * gamma * k.tgd[0],
            _ => 0.0,
        },
        Sys::Beidou => match sig.band {
            2 => -c * k.tgd[0],
            7 => -c * k.tgd[1],
            _ => 0.0,
        },
        _ => 0.0,
    })
}

impl SatProvider for BroadcastProvider<'_> {
    fn sat_state(&self, sat: Sat, t_tx: Epoch) -> Option<SatState> {
        Some(self.nav.select(sat, t_tx)?.state(t_tx))
    }
    fn code_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<f64> {
        match self.bias {
            BiasSource::Broadcast => broadcast_group_delay(self.nav, sat, sig, t),
            _ => None,
        }
    }
    fn phase_bias(&self, _sat: Sat, _sig: Signal, _t: Epoch) -> Option<(f64, bool)> {
        None
    }
    fn glo_channel(&self, sat: Sat) -> Option<i8> {
        self.nav.glo_channel(sat)
    }
    fn name(&self) -> &'static str {
        "radiodiffusé"
    }
}

/// Éphémérides radiodiffusées corrigées par SSR, biais SSR.
pub struct SsrProvider<'a> {
    pub nav: &'a NavStore,
    pub ssr: &'a SsrStore,
    /// Replis sur l'éphéméride seule quand la correction manque (déconseillé en PPP).
    pub fallback_broadcast: bool,
}

impl SatProvider for SsrProvider<'_> {
    fn sat_state(&self, sat: Sat, t_tx: Epoch) -> Option<SatState> {
        match self.ssr.precise_state(self.nav, sat, t_tx) {
            Some(s) => Some(s),
            None if self.fallback_broadcast => Some(self.nav.select(sat, t_tx)?.state(t_tx)),
            None => None,
        }
    }
    fn code_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<f64> {
        self.ssr.code_bias(sat, sig, t)
    }
    fn phase_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<(f64, bool)> {
        self.ssr
            .phase_bias(sat, sig, t)
            .map(|b| (b.bias, b.integer_indicator))
    }
    fn glo_channel(&self, sat: Sat) -> Option<i8> {
        self.nav.glo_channel(sat)
    }
    fn name(&self) -> &'static str {
        "SSR"
    }
}

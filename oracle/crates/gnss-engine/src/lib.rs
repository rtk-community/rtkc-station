//! gnss-engine : moteur GNSS du Hub de RTK Community (orbites, SSR, modèles, PPP/PPP-AR, combinaison,
//! post-traitement, atmosphère régionale). Les boucles indexées sont la forme naturelle des
//! récurrences numériques : le lint `needless_range_loop` est désactivé pour tout le crate.
#![allow(clippy::needless_range_loop)]

pub mod ar;
pub mod atmo;
pub mod baseline;
pub mod bases;
pub mod combine;
pub mod crinex;
pub mod eph;
pub mod frames;
pub mod hybrid;
pub mod lambda;
pub mod models;
pub mod motion;
pub mod netrtk;
pub mod network;
pub mod obs;
pub mod ppp;
pub mod products;
pub mod provider;
pub mod rinexqc;
pub mod rxhealth;
pub mod series;
pub mod sigqc;
pub mod sim;
pub mod simatmo;
pub mod simnet;
pub mod ssr;
pub mod stream;
pub mod sat {
    //! Satellites, signaux et fréquences (définis dans gnss-codec).
    pub use gnss_codec::sat::*;
}
pub mod sbf;
pub mod spp;
pub mod tides;
pub mod time;
pub mod ubx;

//! gnss-codec : briques de décodage GNSS du Hub de RTK Community.
//!
//! - [`frame`] : tramage RTCM3 et CRC-24Q, extraction incrémentale depuis un flux.
//! - [`station`] : 1005/1006 (position de l'ARP), 1033 (matériel), réécriture de position.
//! - [`msm`] : en-têtes MSM, satellites, signaux et bandes suivies.
//! - [`ssr`] : classement RTCM SSR, en-tête IGS SSR (4076).
//! - [`classify`] : famille d'un message et décodage complet JSON (rtcm-rs).
//! - [`time`] : échelles de temps GNSS et latence d'un flux.
//! - [`sat`] : satellites, signaux RINEX, fréquences.
//! - [`geo`], [`nmea`] : géodésie et phrases GGA.
// Hors essais, pas d'`unwrap()` : une donnée inattendue devient une erreur, pas une panique.
#![cfg_attr(not(test), deny(clippy::unwrap_used))]

pub mod bits;
pub mod classify;
pub mod crs;
pub mod eph;
pub mod frame;
pub mod geo;
pub mod msm;
pub mod nmea;
pub mod sat;
pub mod ssr;
pub mod station;
pub mod time;

pub use frame::{encode_frame, try_encode_frame, Frame, FrameError, Framer};

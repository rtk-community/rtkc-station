//! Aide de mise au point (ST_DEBUG_VALID) : raisons de refus des configurations tirées.

use crate::m_tedit;
use crate::tok::Rng;

pub fn debug_valid() {
    let mut g = Rng(1);
    for _ in 0..60 {
        let t = m_tedit::doc_station_opt(&mut g, true);
        match station_core::config::Config::parse(&t) {
            Ok(c) => {
                if let Err(e) = c.validate(station_core::Edition::Master) {
                    eprintln!("V {e:#}");
                }
            }
            Err(e) => eprintln!("P {e:#}"),
        }
    }
}

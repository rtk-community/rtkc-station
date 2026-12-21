//! Oracle du port C de station-core, lot A, tranche 2, points 4 et 5 : identifiant du récepteur
//! (rxlogin), reprise RTKBase (rtkbase), parties pures de l'assistant (setup) et de la
//! maintenance, mises à jour. Même format de corpus que les autres oracles (`tok.rs`, partagé
//! avec oracle-engine). `ST_ORACLE_SEULS=rxlogin,rtkbase` ne génère que les familles nommées.

#[path = "../../oracle-engine/src/tok.rs"]
mod tok;

mod m_rtkbase;
mod m_rxlogin;
mod m_osupdate;
mod m_setup;

use std::io::BufWriter;
use tok::Corpus;

fn main() {
    let stdout = std::io::stdout();
    let mut c = Corpus::new(BufWriter::with_capacity(1 << 20, stdout.lock()));
    let seuls = std::env::var("ST_ORACLE_SEULS").unwrap_or_default();
    let veut = |nom: &str| seuls.is_empty() || seuls.split(',').any(|s| s == nom);
    if veut("rxlogin") {
        m_rxlogin::simples(&mut c);
        m_rxlogin::fichiers(&mut c);
    }
    if veut("rtkbase") {
        m_rtkbase::rtkbase(&mut c);
    }
    if veut("osupdate") {
        m_osupdate::osupdate(&mut c);
    }
    if veut("setup") {
        m_setup::setup(&mut c);
    }
}

//! Oracle du port C de station-core, lot A, tranche 2 (appairage). Même format de corpus que les
//! autres oracles (`tok.rs`, partagé avec oracle-engine) : une ligne `fonction<TAB>entrée<TAB>sortie`.
//! `ST_ORACLE_SEULS=code,session` ne génère que les familles nommées.

#[path = "../../oracle-engine/src/tok.rs"]
mod tok;
#[path = "../../oracle-station/src/gen.rs"]
mod gen;

mod m_pairing;

use std::io::BufWriter;
use tok::Corpus;

fn main() {
    let stdout = std::io::stdout();
    let mut c = Corpus::new(BufWriter::with_capacity(1 << 20, stdout.lock()));
    let seuls = std::env::var("ST_ORACLE_SEULS").unwrap_or_default();
    let veut = |nom: &str| seuls.is_empty() || seuls.split(',').any(|s| s == nom);
    if veut("code") {
        m_pairing::code(&mut c);
    }
    if veut("session") {
        m_pairing::session(&mut c);
    }
    if veut("config") {
        m_pairing::config(&mut c);
    }
    if veut("enroll") {
        m_pairing::enroll(&mut c);
    }
    eprintln!("station-appairage-oracle : {} cas", c.count);
}

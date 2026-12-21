//! Oracle du port C de station-core, lot A, tranche 2 (réseau, API HTTP, lien vers le hub,
//! surveillance, SNMP, interface…). Même format de corpus que les autres oracles (`tok.rs`,
//! partagé avec oracle-engine) : une ligne `fonction<TAB>entrée<TAB>sortie`.
//! `ST_ORACLE_SEULS=monitor,snmp` ne génère que les familles nommées.

#[path = "../../oracle-engine/src/tok.rs"]
mod tok;
#[path = "../../oracle-station/src/gen.rs"]
mod gen;

mod m_monitor;
mod m_snmp;
mod m_auth;
mod m_serde;
mod m_notify;
mod m_pipeline;
mod m_pairing;
mod m_mail;
mod m_hub;

use std::io::BufWriter;
use tok::Corpus;

fn main() {
    let stdout = std::io::stdout();
    let mut c = Corpus::new(BufWriter::with_capacity(1 << 20, stdout.lock()));
    let seuls = std::env::var("ST_ORACLE_SEULS").unwrap_or_default();
    let veut = |nom: &str| seuls.is_empty() || seuls.split(',').any(|s| s == nom);
    if veut("monitor") {
        m_monitor::monitor(&mut c);
    }
    if veut("snmp") {
        m_snmp::snmp(&mut c);
    }
    if veut("auth") {
        m_auth::auth(&mut c);
    }
    if veut("serde") {
        m_serde::serde(&mut c);
    }
    if veut("notify") {
        m_notify::notify(&mut c);
    }
    if veut("pipeline") {
        m_pipeline::pipeline(&mut c);
    }
    if veut("mail") {
        m_mail::mail(&mut c);
    }
    if veut("hub") {
        m_hub::hub(&mut c);
    }
    if veut("pairing") {
        m_pairing::pairing(&mut c);
    }
    eprintln!("station-reseau-oracle : {} cas", c.count);
}

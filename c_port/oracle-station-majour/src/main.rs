//! Oracle du port C de station-core, lot A, tranche 2, point 5 : mises à jour de la Station
//! (update.rs, manualupd.rs) et du récepteur (firmware.rs, firmware_unicore.rs, receiver_job.rs).
//! Même format de corpus que les autres oracles (`tok.rs`, partagé avec oracle-engine).
//! `ST_ORACLE_SEULS=update,manualupd` ne génère que les familles nommées.

#[path = "../../oracle-engine/src/tok.rs"]
mod tok;

mod disque;
mod m_banc;
mod m_firmware;
mod m_manualupd;
mod m_unicore;
mod m_update;
mod m_rxjob;
mod rj;

// Chemins `crate::…` de receiver_job.rs (compilé tel quel, voir rj.rs).
pub use rj::{archive_dir, receiver_job, update};
pub use station_core::{apply, config, firmware, firmware_unicore, hub, rxlogin, settings, sync, system};

use std::io::BufWriter;
use tok::Corpus;

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.get(1).map(String::as_str) == Some("banc-fw") {
        return m_banc::main(&args[2..]);
    }
    let stdout = std::io::stdout();
    let mut c = Corpus::new(BufWriter::with_capacity(1 << 20, stdout.lock()));
    let seuls = std::env::var("ST_ORACLE_SEULS").unwrap_or_default();
    let veut = |nom: &str| seuls.is_empty() || seuls.split(',').any(|s| s == nom);
    if veut("update") {
        m_update::pures(&mut c);
        m_update::disque(&mut c);
    }
    if veut("manualupd") {
        m_manualupd::tailles(&mut c);
        m_manualupd::extraire(&mut c);
        m_manualupd::etat(&mut c);
        let faux = m_manualupd::faux();
        m_manualupd::installer(&mut c, &faux);
    }
    if veut("firmware") {
        m_firmware::parse(&mut c);
        m_firmware::rapport(&mut c);
        m_firmware::procedure(&mut c);
        m_firmware::charger(&mut c);
    }
    if veut("rxjob") {
        m_rxjob::pures(&mut c);
        m_rxjob::disque(&mut c);
    }
    if veut("unicore") {
        m_unicore::pures(&mut c);
        m_unicore::rapport(&mut c);
        m_unicore::procedure(&mut c);
        m_unicore::charger(&mut c);
    }
}

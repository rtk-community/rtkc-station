//! Oracle du port C de station-core, lot A, tranche 2, point 6 : pilier, system, backup, agents,
//! diag. Même format de corpus que les autres oracles (`tok.rs`, partagé avec oracle-engine).
//! `ST_ORACLE_SEULS=pilier,system` ne génère que les familles nommées.
//!
//! Sous-commandes du banc (pas de corpus) : `dechiffrer <archive> <clé> <dossier>`
//! (`backup::restore`), `lister <archive> <clé>` (`backup::list`).

#[path = "../../oracle-engine/src/tok.rs"]
mod tok;

mod m_agents;
mod m_backup;
mod m_diag;
mod m_pilier;
mod m_serde;
mod m_system;
mod tables;

use std::io::BufWriter;
use tok::Corpus;

fn main() {
    let args: Vec<String> = std::env::args().collect();
    match args.get(1).map(String::as_str) {
        Some("tables-casse") => {
            tables::tables_casse();
            return;
        }
        Some("dechiffrer") => std::process::exit(m_backup::dechiffrer(&args[2..])),
        Some("lister") => std::process::exit(m_backup::lister(&args[2..])),
        Some("cle") => std::process::exit(m_backup::cle(&args[2..])),
        Some("flux-pilier") => std::process::exit(m_pilier::flux(&args[2..])),
        _ => {}
    }
    let stdout = std::io::stdout();
    let mut c = Corpus::new(BufWriter::with_capacity(1 << 20, stdout.lock()));
    let seuls = std::env::var("ST_ORACLE_SEULS").unwrap_or_default();
    let veut = |nom: &str| seuls.is_empty() || seuls.split(',').any(|s| s == nom);
    if veut("system") {
        m_system::logs(&mut c);
        m_system::power(&mut c);
        m_system::watchdog(&mut c);
        m_system::info(&mut c);
        m_system::storage(&mut c);
        m_serde::serde(&mut c);
    }
    if veut("backup") {
        m_backup::simples(&mut c);
        m_backup::archives(&mut c);
        m_backup::run_once(&mut c);
    }
    if veut("agents") {
        m_agents::simples(&mut c);
        m_agents::appris(&mut c);
        m_agents::moteur(&mut c);
        m_agents::flotte(&mut c);
    }
    if veut("diag") {
        m_diag::noyau(&mut c);
        m_diag::texte(&mut c);
        m_diag::reseau(&mut c);
        m_diag::machine(&mut c);
        m_diag::disques(&mut c);
        m_diag::recepteur(&mut c);
    }
    if veut("pilier") {
        m_pilier::pilier(&mut c);
    }
}

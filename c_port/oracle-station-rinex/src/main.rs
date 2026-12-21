//! Oracle du port C de station-core, lot A, tranche 2 : rinex en réseau, boucles de fond,
//! déclaration au hub. Même format de corpus que les autres oracles (`tok.rs`, partagé avec
//! oracle-engine). `ST_ORACLE_SEULS=run,loops` ne génère que les familles nommées.

#[path = "../../oracle-engine/src/tok.rs"]
mod tok;

mod m_declare;
mod m_loops;
mod m_run;

use std::io::BufWriter;
use tok::Corpus;

fn main() {
    let stdout = std::io::stdout();
    let mut c = Corpus::new(BufWriter::with_capacity(1 << 20, stdout.lock()));
    let seuls = std::env::var("ST_ORACLE_SEULS").unwrap_or_default();
    let veut = |nom: &str| seuls.is_empty() || seuls.split(',').any(|s| s == nom);
    if veut("loops") {
        m_loops::fluxhist(&mut c);
        m_loops::etats(&mut c);
        m_loops::sigqual(&mut c);
    }
    if veut("declare") {
        m_declare::declare(&mut c);
    }
    if veut("run") {
        m_run::run(&mut c);
    }
}

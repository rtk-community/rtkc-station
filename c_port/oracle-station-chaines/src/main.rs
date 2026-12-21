//! Oracle du port C de station-core, lot A, tranche 2 : moteur des chaînes (partie sans réseau).
//! Même format de corpus que les autres oracles (`tok.rs`, partagé avec oracle-engine).
//! `ST_ORACLE_SEULS=route,sink` ne génère que les familles nommées ; `ST_CHAINES_ROUTE` et
//! `ST_CHAINES_SINK` fixent le nombre de scénarios.

#[path = "../../oracle-engine/src/tok.rs"]
mod tok;

mod m_route;
mod m_rx;
mod m_sink;

use std::io::BufWriter;
use tok::Corpus;

fn main() {
    // `--jeux <dossier>` : flux de récepteurs simulés pour le banc des exécutables.
    let args: Vec<String> = std::env::args().collect();
    if args.len() == 3 && args[1] == "--jeux" {
        m_sink::jeux(std::path::Path::new(&args[2]));
        return;
    }
    let stdout = std::io::stdout();
    let mut c = Corpus::new(BufWriter::with_capacity(1 << 20, stdout.lock()));
    let seuls = std::env::var("ST_ORACLE_SEULS").unwrap_or_default();
    let veut = |nom: &str| seuls.is_empty() || seuls.split(',').any(|s| s == nom);
    if veut("lcaster") {
        m_route::localcaster(&mut c);
    }
    if veut("complete") {
        m_route::complete(&mut c);
    }
    if veut("route") {
        m_route::route(&mut c);
    }
    if veut("receivers") {
        m_rx::receivers(&mut c);
    }
    if veut("hotplug") {
        m_sink::hotplug(&mut c);
    }
    if veut("sink") {
        m_sink::sink(&mut c);
    }
}

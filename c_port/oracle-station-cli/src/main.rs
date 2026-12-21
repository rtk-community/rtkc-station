//! Oracle du port C de l'exécutable de la Station (lot A, tranche 2, point 7) : écriture de la
//! configuration (`toml::to_string_pretty(&Config)`), `setup::build_config` et
//! `setup::add_receiver`, `apply::apply` (scl_apply), appelés tels quels. Même format de corpus que les autres oracles
//! (`tok.rs`, partagé avec oracle-engine). `ST_ORACLE_SEULS=toml,build,add,apply` ne génère que les
//! familles nommées.

#[path = "../../oracle-engine/src/tok.rs"]
mod tok;

mod gen_config;
mod m_cli;
mod m_rx;
mod m_setup;

use std::io::BufWriter;
use tok::Corpus;

fn main() {
    let stdout = std::io::stdout();
    let mut c = Corpus::new(BufWriter::with_capacity(1 << 20, stdout.lock()));
    let seuls = std::env::var("ST_ORACLE_SEULS").unwrap_or_default();
    let veut = |nom: &str| seuls.is_empty() || seuls.split(',').any(|s| s == nom);
    if veut("toml") {
        m_cli::toml(&mut c);
    }
    if veut("build") {
        m_cli::build(&mut c);
    }
    if veut("add") {
        m_cli::add(&mut c);
    }
    if veut("sniff") {
        m_setup::sniffs(&mut c);
    }
    if veut("survey") {
        m_setup::surveys(&mut c);
    }
    if veut("apply") {
        m_rx::run(&mut c);
    }
}

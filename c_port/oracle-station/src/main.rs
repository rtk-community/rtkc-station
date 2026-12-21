//! Oracle du port C de station-core (lot A, tranche 1). Même format de corpus que les autres
//! oracles (`tok.rs`, partagé avec oracle-engine) : une ligne `fonction<TAB>entrée<TAB>sortie`.
//! `ST_ORACLE_SEULS=json,backoff` ne génère que les familles nommées.

#[path = "../../oracle-engine/src/tok.rs"]
mod tok;

mod gen;
mod m_base;
mod m_texte;
mod m_rapport;
mod m_state;
mod m_sky;
mod m_flux;
mod m_sigqual;
mod m_etats;
mod m_toml;
mod m_config;
mod m_valid;
mod m_correction;
mod m_records;
mod m_secret;
mod m_mode;
mod m_ubx;
mod m_files;
mod copie_archive_dir;
mod copie_config_file;
mod copie_records;
mod m_position;
mod m_garde;
mod m_tedit;
mod m_reecriture;
mod m_debug;
mod m_settings;
mod m_url;
mod m_intent;
mod m_keyrot;
mod m_rinex;
mod copie_rinex;
mod tables;

use std::io::BufWriter;
use tok::Corpus;

fn main() {
    if std::env::var("ST_DEBUG_VALID").is_ok() {
        m_debug::debug_valid();
        return;
    }
    if std::env::args().any(|a| a == "--tables-idna") {
        m_url::tables();
        return;
    }
    if std::env::args().any(|a| a == "--tables-unicode") {
        tables::print();
        return;
    }
    let stdout = std::io::stdout();
    let mut c = Corpus::new(BufWriter::with_capacity(1 << 20, stdout.lock()));
    let seuls = std::env::var("ST_ORACLE_SEULS").unwrap_or_default();
    let veut = |nom: &str| seuls.is_empty() || seuls.split(',').any(|s| s == nom);
    if veut("json") {
        m_base::json(&mut c);
    }
    if veut("backoff") {
        m_base::backoff(&mut c);
    }
    if veut("capacity") {
        m_base::capacity(&mut c);
    }
    if veut("redact") {
        m_texte::redact(&mut c);
    }
    if veut("reports") {
        m_texte::reports(&mut c);
    }
    if veut("unicode") {
        m_rapport::unicode(&mut c);
    }
    if veut("rapport") {
        m_rapport::rapport(&mut c);
    }
    if veut("state") {
        m_state::state(&mut c);
    }
    if veut("autonomous") {
        m_state::autonomous(&mut c);
    }
    if veut("sky") {
        m_sky::sky(&mut c);
    }
    if veut("flux") {
        m_flux::flux(&mut c);
    }
    if veut("sigqual") {
        m_sigqual::sigqual(&mut c);
    }
    if veut("etats") {
        m_etats::etats(&mut c);
    }
    if veut("lifecycle") {
        m_etats::lifecycle(&mut c);
    }
    if veut("toml") {
        m_toml::toml_parse(&mut c);
    }
    if veut("config") {
        m_config::config(&mut c);
    }
    if veut("valid") {
        m_valid::valid(&mut c);
    }
    if veut("garde") {
        m_garde::garde(&mut c);
    }
    if veut("position") {
        m_position::position(&mut c);
    }
    if veut("files") {
        m_files::files(&mut c);
    }
    if veut("ubx") {
        m_ubx::ubx(&mut c);
    }
    if veut("mode") {
        m_mode::mode(&mut c);
    }
    if veut("secret") {
        m_secret::secret(&mut c);
    }
    if veut("records") {
        m_records::records(&mut c);
    }
    if veut("correction") {
        m_correction::correction(&mut c);
    }
    if veut("tedit") {
        m_tedit::tedit(&mut c);
    }
    if veut("reecriture") {
        m_reecriture::correction(&mut c);
        m_reecriture::advice(&mut c);
    }
    if veut("settings") {
        m_settings::settings(&mut c);
    }
    if veut("url") {
        m_url::corpus(&mut c);
    }
    if veut("intent") {
        m_intent::intents(&mut c);
    }
    if veut("keyrot") {
        m_keyrot::keyrot(&mut c);
    }
    if veut("rinex") {
        m_rinex::rinex(&mut c);
    }
    eprintln!("oracle-station : {} cas", c.count);
}

//! mode.rs : `load` (pub(crate)), `startup_mode`, `remember_edition`, `with_effective_mode`
//! (privées) recopiées à l'identique sur les fonctions publiques ; `validate_mode(m)` obtenu par
//! `validate` d'une copie dont `mode = Some(m)`. Sur de vrais dossiers temporaires.

use crate::copie_config_file as cf;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;
use std::path::Path;

use station_core::config::Config;
use station_core::mode::Mode;
use station_core::Edition;

fn validate_mode(c: &Config, m: Mode) -> anyhow::Result<()> {
    let mut c = c.clone();
    c.mode = Some(m);
    c.validate(Edition::Station)
}

fn remember_edition(base: &Path, edition: Edition) -> anyhow::Result<()> {
    let path = base.join("mode-transition").join("legacy-edition");
    let value = format!("{}\n", edition.code());
    match cf::read_secret(&path, 32) {
        Ok(existing) => anyhow::ensure!(existing == value, "provenance d’édition contradictoire"),
        Err(error) if error.downcast_ref::<std::io::Error>().is_some_and(|io| io.kind() == std::io::ErrorKind::NotFound) => {
            cf::create_secret(&path, value.as_bytes())?;
        }
        Err(error) => return Err(error),
    }
    Ok(())
}

fn startup_mode(config: &Config, edition: Edition) -> anyhow::Result<Mode> {
    validate_mode(config, Mode::Pro)?;
    let requested = config.mode(edition);
    if requested == Mode::Simple && validate_mode(config, Mode::Simple).is_err() {
        return Ok(Mode::Pro);
    }
    Ok(requested)
}

fn with_effective_mode(mut config: Config, mode: Mode, edition: Edition) -> Config {
    if mode != config.mode(edition) {
        config.mode = Some(mode);
    }
    config
}

/// Copie de `mode::load`, erreurs de lecture et d'analyse ramenées à leur texte de tête.
fn load(path: &Path, base: &Path, edition: Edition) -> Result<Config, String> {
    let text = station_core::config_file::read_external(path).map_err(|_| "lecture refusée".to_string())?;
    let original = Config::parse(&text).map_err(|e| e.to_string())?;
    let inferred = startup_mode(&original, edition).map_err(|e| e.to_string())?;
    let _ = remember_edition(base, edition);
    Ok(with_effective_mode(original, inferred, edition))
}

pub fn mode<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x30DE);
    let mut n = 0;
    let mut k = 0;
    while n < 3000 {
        k += 1;
        let t = crate::m_valid::document(&mut g);
        if let Ok(cfg) = Config::parse(&t) {
            if !cfg.hub.is_empty() || cfg.backup.is_some() || cfg.notify.is_some() || cfg.snmp.is_some() {
                continue;
            }
        }
        let base = std::path::PathBuf::from(format!("/tmp/essai-0/station-oracle-mode-{}-{k}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&base).unwrap();
        let pre = *g.pick(&[None, Some("station\n"), Some("master\n"), Some("x")]);
        if let Some(p) = pre {
            let d = base.join("mode-transition");
            std::fs::create_dir_all(&d).unwrap();
            std::fs::write(d.join("legacy-edition"), p).unwrap();
        }
        let absent = g.chance(1, 30);
        if !absent {
            std::fs::write(base.join("station.toml"), &t).unwrap();
        }
        let ed = *g.pick(&[Edition::Station, Edition::Master]);
        let mut i = W::new();
        i.x(t.as_bytes()).b(absent);
        match pre {
            Some(p) => i.x(p.as_bytes()),
            None => i.none(),
        };
        i.b(ed == Edition::Master);
        let mut o = W::new();
        match load(&base.join("station.toml"), &base, ed) {
            Ok(cfg) => o.x(serde_json::to_string(&cfg).unwrap().as_bytes()),
            Err(e) => o.t("E").x(e.as_bytes()),
        };
        o.x(&std::fs::read(base.join("mode-transition/legacy-edition")).unwrap_or_default());
        c.case("st_mode_load", &i, &o);
        let _ = std::fs::remove_dir_all(&base);
        n += 1;
    }
}

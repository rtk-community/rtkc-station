use anyhow::{ensure, Result};
use serde::{Deserialize, Serialize};
use std::{io::ErrorKind, path::Path};

use crate::{config::Config, Edition};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Deserialize, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Mode {
    Simple,
    Pro,
}

impl From<Edition> for Mode {
    fn from(edition: Edition) -> Self {
        match edition {
            Edition::Station => Self::Simple,
            Edition::Master => Self::Pro,
        }
    }
}

impl Mode {
    pub fn code(self) -> &'static str {
        match self {
            Self::Simple => "simple",
            Self::Pro => "pro",
        }
    }
}

fn remember_edition(base: &Path, edition: Edition) -> Result<()> {
    let path = base.join("mode-transition").join("legacy-edition");
    let value = format!("{}\n", edition.code());
    match crate::config_file::read_secret(&path, 32) {
        Ok(existing) => ensure!(existing == value, "provenance d’édition contradictoire"),
        Err(error)
            if error
                .downcast_ref::<std::io::Error>()
                .is_some_and(|io| io.kind() == ErrorKind::NotFound) =>
        {
            crate::config_file::create_secret(&path, value.as_bytes())?;
        }
        Err(error) => return Err(error),
    }
    Ok(())
}

/// Load the legacy configuration without rewriting it, so the previous
/// binary can still read it after rollback.
pub(crate) fn load(path: &Path, base: &Path, edition: Edition) -> Result<Config> {
    let original = Config::parse(&crate::config_file::read_external(path)?)?;
    let inferred = startup_mode(&original, edition)?;
    if let Err(error) = remember_edition(base, edition) {
        tracing::warn!(%error, "provenance Station non enregistrée, identité historique du binaire conservée");
    }
    // A missing pending.json does not certify rollback compatibility (Docker
    // and manual installation do not use the A/B launcher).
    Ok(with_effective_mode(original, inferred, edition))
}

fn startup_mode(config: &Config, edition: Edition) -> Result<Mode> {
    config.validate_mode(Mode::Pro)?;
    let requested = config.mode(edition);
    if requested == Mode::Simple && config.validate_mode(Mode::Simple).is_err() {
        tracing::warn!("configuration avancée conservée en mode pro");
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

#[cfg(test)]
mod tests {
    use super::*;

    fn fixture(receivers: usize) -> String {
        let mut text = String::from(
            "# Configuration de banc\n[station]\nname = 'Banc'\n\n[[pipeline]]\nid = 'base'\n",
        );
        for port in 12001..12001 + receivers {
            text.push_str(&format!(
                "\n[[pipeline.input]]\nkind = 'tcp'\naddress = '127.0.0.1:{port}'\n"
            ));
        }
        text.push_str("\n[[pipeline.output]]\nkind = 'file'\ndir = 'archives'\n");
        text
    }

    #[test]
    fn station_et_master_conservent_le_toml_au_demarrage() {
        for (edition, count) in [(Edition::Station, 1), (Edition::Master, 4)] {
            let dir = tempfile::tempdir().unwrap();
            let path = dir.path().join("station.toml");
            let original = fixture(count);
            std::fs::write(&path, &original).unwrap();
            let config = load(&path, dir.path(), edition).unwrap();
            assert_eq!(config.mode(edition), edition.into());
            assert_eq!(config.pipelines[0].inputs.len(), count);
            assert_eq!(std::fs::read_to_string(&path).unwrap(), original);
            assert_eq!(
                std::fs::read_to_string(dir.path().join("mode-transition/legacy-edition")).unwrap(),
                format!("{}\n", edition.code())
            );
            load(&path, dir.path(), edition).unwrap();
            assert_eq!(std::fs::read_to_string(&path).unwrap(), original);
        }
    }

    #[test]
    fn demarrage_probatoire_preserve_le_fichier_pour_ancien_binaire() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("station.toml");
        let original = fixture(4);
        std::fs::write(&path, &original).unwrap();
        let bin = crate::update::bin_dir(dir.path());
        std::fs::create_dir(&bin).unwrap();
        let pending = bin.join("pending.json");
        std::fs::write(&pending, "{}").unwrap();
        let config = load(&path, dir.path(), Edition::Master).unwrap();
        assert_eq!(config.mode(Edition::Master), Mode::Pro);
        assert!(config.mode.is_none());
        assert_eq!(std::fs::read_to_string(&path).unwrap(), original);
        std::fs::remove_file(pending).unwrap();
        assert_eq!(load(&path, dir.path(), Edition::Master).unwrap().mode, None);
    }

    #[test]
    fn configuration_avancee_demarre_malgre_indice_simple_ou_contradictoire() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("station.toml");
        let original = fixture(4);
        std::fs::write(&path, &original).unwrap();
        remember_edition(dir.path(), Edition::Master).unwrap();
        let config = load(&path, dir.path(), Edition::Station).unwrap();
        assert_eq!(config.mode, Some(Mode::Pro));
        assert_eq!(config.pipelines[0].inputs.len(), 4);
        assert_eq!(std::fs::read_to_string(&path).unwrap(), original);
        assert_eq!(
            std::fs::read_to_string(dir.path().join("mode-transition/legacy-edition")).unwrap(),
            "master\n"
        );
    }

    /// Forme du `station.toml` du poste d’essai (édition Master, quatre récepteurs, EXA/EXA2/EXA4 vers
    /// caster.example.org, serveur TCP 5016, RINEX) : voir `docs/exploitation/maj-54-station.md`.
    const MASTER_QUATRE: &str = include_str!("../tests/fixtures/station-master-quatre.toml");

    fn ntrip_outputs(config: &Config) -> Vec<(String, String, u16, String, bool)> {
        let mut found = Vec::new();
        for pipeline in &config.pipelines {
            for output in &pipeline.outputs {
                if let crate::config::Output::Ntrip {
                    host,
                    port,
                    mountpoint,
                    ..
                } = output
                {
                    found.push((
                        pipeline.id.clone(),
                        host.clone(),
                        *port,
                        mountpoint.clone(),
                        output.enabled(),
                    ));
                }
            }
        }
        found
    }

    fn assert_54_intact(config: &Config) {
        let ids: Vec<&str> = config.pipelines.iter().map(|p| p.id.as_str()).collect();
        assert_eq!(ids, ["septentrio-mosaic-x5", "um980", "exa3-um980", "x20p"]);
        assert!(config.pipelines.iter().all(|p| p.enabled));
        let exemple = |pipeline: &str, mountpoint: &str, enabled: bool| {
            (
                pipeline.to_string(),
                "caster.example.org".to_string(),
                2101,
                mountpoint.to_string(),
                enabled,
            )
        };
        assert_eq!(
            ntrip_outputs(config),
            [
                exemple("septentrio-mosaic-x5", "EXA", true),
                exemple("um980", "EXA3", false),
                exemple("exa3-um980", "EXA2", true),
                exemple("x20p", "EXA4", true),
            ]
        );
        let mosaic = &config.pipelines[0];
        assert!(mosaic.outputs.iter().any(|o| matches!(
            o,
            crate::config::Output::TcpServer { listen, .. } if listen == "0.0.0.0:5016"
        )));
        assert!(mosaic.outputs.iter().any(|o| matches!(
            o,
            crate::config::Output::Rinex {
                period: crate::config::RinexPeriod::Daily,
                hatanaka: true,
                ..
            }
        )));
        assert!(mosaic
            .outputs
            .iter()
            .any(|o| matches!(o, crate::config::Output::File { .. })));
        for pipeline in &config.pipelines {
            let station = pipeline.station.as_ref().unwrap();
            assert_eq!(station.antenna.as_deref(), Some("ADVNULLANTENNA"));
            assert_eq!(station.antenna_group.as_deref(), Some("EXA"));
            assert!(station.llh.is_some());
        }
        assert_eq!(config.api.user.as_deref(), Some("admin"));
        // admin_without_code (ancien code d'action) : accepté au chargement, jamais réécrit.
        assert!(config.notify.is_some());
    }

    /// Mise à jour du poste d’essai : la configuration de l'édition Master est lue telle quelle par le
    /// nouveau programme Master (contrôle `--check`, puis démarrage), passe en mode pro sans
    /// rien écrire dans `station.toml`, et l'ancien programme peut la relire après un retour
    /// arrière (aucune clé `mode` ajoutée, même si une page réécrit la configuration).
    #[test]
    fn station_toml_du_54_master_charge_inchange_en_mode_pro() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("station.toml");
        std::fs::write(&path, MASTER_QUATRE).unwrap();
        // Ce que fait `--check` (mettre-a-jour.sh, avant tout changement).
        let checked = Config::load(&path).unwrap();
        checked.validate(Edition::Master).unwrap();
        assert_54_intact(&checked);
        // Ce que fait le démarrage du service, deux fois de suite.
        for _ in 0..2 {
            let config = load(&path, dir.path(), Edition::Master).unwrap();
            assert_eq!(config.mode(Edition::Master), Mode::Pro);
            assert_eq!(config.mode, None);
            assert_54_intact(&config);
            assert_eq!(std::fs::read_to_string(&path).unwrap(), MASTER_QUATRE);
            // Une page qui réécrirait la configuration n'y ajoute pas de mode : l'ancien
            // programme (`deny_unknown_fields`) la relit après un retour arrière.
            let rewritten = toml::to_string(&config).unwrap();
            let table: toml::Table = rewritten.parse().unwrap();
            assert!(!table.contains_key("mode"), "{rewritten}");
            assert_54_intact(&Config::parse(&rewritten).unwrap());
        }
        assert_eq!(
            std::fs::read_to_string(dir.path().join("mode-transition/legacy-edition")).unwrap(),
            "master\n"
        );
        // Rien d'autre n'est créé à côté de la configuration.
        let mut entries: Vec<String> = std::fs::read_dir(dir.path())
            .unwrap()
            .map(|e| e.unwrap().file_name().to_string_lossy().into_owned())
            .collect();
        entries.sort();
        assert_eq!(entries, ["mode-transition", "station.toml"]);
    }

    /// Le même fichier lancé par le programme `rtkc-station` (erreur de paquet, ou futur
    /// programme unique) : il démarre, garde les quatre chaînes et leurs sorties, et ne réécrit
    /// rien ; la provenance Master déjà notée n'est pas remplacée.
    #[test]
    fn station_toml_du_54_garde_ses_chaines_sous_le_programme_station() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("station.toml");
        std::fs::write(&path, MASTER_QUATRE).unwrap();
        load(&path, dir.path(), Edition::Master).unwrap();
        let config = load(&path, dir.path(), Edition::Station).unwrap();
        assert_54_intact(&config);
        assert_eq!(std::fs::read_to_string(&path).unwrap(), MASTER_QUATRE);
        assert_eq!(
            std::fs::read_to_string(dir.path().join("mode-transition/legacy-edition")).unwrap(),
            "master\n"
        );
    }
}

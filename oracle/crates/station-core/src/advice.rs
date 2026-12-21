//! Conseils du hub appliqués par Station de RTK Community (document 10, revue du 4/11 point 5).
//!
//! Certains constats du hub portent un réglage proposé (`station_patch`). La station ne l'applique
//! **jamais d'elle-même** : le propriétaire clique « Appliquer » et confirme par son code d'action
//! (ou le code de son application, double authentification). La station relit alors le conseil
//! auprès du hub (le réglage doit être celui affiché), réécrit `station.toml` sur place
//! (commentaires gardés, copie `station.toml.avant-conseil-<date>`), note l'opération dans
//! `advice.jsonl` et redémarre (code 76).
//!
//! Réglages reconnus (liste fermée ; tout autre est refusé) :
//! - `drop_types` : types retirés de la sortie NTRIP qui alimente ce point de montage ;
//! - `glonass_biases` = `aligned` : 1230 injectée « alignés, biais nuls » (seulement si le
//!   récepteur aligne ses observations : u-blox F9/X20, Unicore, Septentrio réglés ainsi).

use std::path::{Path, PathBuf};

use anyhow::{bail, Context, Result};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};

pub const JOURNAL_FILE: &str = "advice.jsonl";

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "op", rename_all = "snake_case", deny_unknown_fields)]
pub enum Patch {
    DropTypes { types: Vec<u16> },
    GlonassBiases { value: String },
}

impl Patch {
    pub fn check(&self) -> Result<()> {
        match self {
            Patch::DropTypes { types } => {
                if types.is_empty() || types.len() > 32 {
                    bail!("drop_types : 1 à 32 types");
                }
                // Jamais la position ni l'antenne : les rovers en ont besoin.
                if let Some(t) = types
                    .iter()
                    .find(|t| !(1001..=1299).contains(*t) || matches!(t, 1005 | 1006 | 1033))
                {
                    bail!("drop_types : type {t} refusé");
                }
            }
            Patch::GlonassBiases { value } => {
                if value != "aligned" {
                    bail!("glonass_biases : seule la valeur « aligned » est reconnue");
                }
            }
        }
        Ok(())
    }

    /// Phrase pour l'interface et le journal.
    pub fn describe(&self, mountpoint: &str) -> String {
        match self {
            Patch::DropTypes { types } => format!(
                "retirer {} de la sortie vers {mountpoint}",
                types
                    .iter()
                    .map(u16::to_string)
                    .collect::<Vec<_>>()
                    .join(", ")
            ),
            Patch::GlonassBiases { .. } => {
                "émettre la 1230 « alignés, biais nuls » (glonass_biases = \"aligned\")".into()
            }
        }
    }
}

/// Le réglage proposé par le hub pour ce constat, dans une réponse `stream-advice` fraîche.
pub fn find_patch(advice: &Value, code: &str) -> Option<Patch> {
    advice["findings"]
        .as_array()?
        .iter()
        .find(|f| f["code"] == code)
        .and_then(|f| serde_json::from_value(f["station_patch"].clone()).ok())
}

/// Applique le réglage au document TOML (en mémoire) ; rend ce qui a changé.
pub fn apply(
    doc: &mut toml_edit::DocumentMut,
    pipeline: &str,
    mountpoint: &str,
    patch: &Patch,
) -> Result<String> {
    patch.check()?;
    let pipes = doc
        .get_mut("pipeline")
        .and_then(|p| p.as_array_of_tables_mut())
        .context("station.toml : pas de table [[pipeline]]")?;
    let t = pipes
        .iter_mut()
        .find(|t| t.get("id").and_then(|v| v.as_str()) == Some(pipeline))
        .with_context(|| format!("station.toml : chaîne {pipeline} introuvable"))?;
    match patch {
        Patch::DropTypes { types } => {
            let outs = t
                .get_mut("output")
                .and_then(|o| o.as_array_of_tables_mut())
                .with_context(|| format!("chaîne {pipeline} : aucune sortie"))?;
            let mut n = 0;
            for o in outs.iter_mut() {
                let is_it = o.get("kind").and_then(|v| v.as_str()) == Some("ntrip")
                    && o.get("mountpoint").and_then(|v| v.as_str()) == Some(mountpoint);
                if !is_it {
                    continue;
                }
                let mut all: Vec<i64> = o
                    .get("drop_types")
                    .and_then(|v| v.as_array())
                    .map(|a| a.iter().filter_map(|v| v.as_integer()).collect())
                    .unwrap_or_default();
                all.extend(types.iter().map(|&t| i64::from(t)));
                all.sort_unstable();
                all.dedup();
                let mut arr = toml_edit::Array::new();
                for v in all {
                    arr.push(v);
                }
                o.insert("drop_types", toml_edit::value(arr));
                n += 1;
            }
            if n == 0 {
                bail!(
                    "chaîne {pipeline} : aucune sortie NTRIP vers le point de montage {mountpoint}"
                );
            }
        }
        Patch::GlonassBiases { value } => {
            if t.get("station").is_none() {
                t.insert("station", toml_edit::Item::Table(toml_edit::Table::new()));
            }
            let st = t
                .get_mut("station")
                .and_then(|s| s.as_table_like_mut())
                .with_context(|| format!("chaîne {pipeline} : [pipeline.station] illisible"))?;
            st.insert("glonass_biases", toml_edit::value(value.as_str()));
        }
    }
    Ok(patch.describe(mountpoint))
}

/// Réécrit `station.toml` (copie gardée), puis vérifie que la configuration se charge, est
/// valable pour l'édition et porte le réglage. Rend la copie.
pub fn rewrite_config(
    path: &Path,
    edition: crate::Edition,
    pipeline: &str,
    mountpoint: &str,
    patch: &Patch,
) -> Result<PathBuf> {
    let snapshot = crate::config_file::Snapshot::open(path)?;
    let text = &snapshot.text;
    let mut doc: toml_edit::DocumentMut = text
        .parse()
        .with_context(|| format!("{} : TOML illisible", path.display()))?;
    apply(&mut doc, pipeline, mountpoint, patch)?;
    let new = doc.to_string();
    // Vérifiée avant d'écrire : une configuration refusée au démarrage arrêterait la station.
    let cfg: crate::config::Config =
        toml::from_str(&new).context("configuration modifiée illisible")?;
    cfg.validate(edition)
        .context("configuration modifiée refusée")?;
    let p = cfg
        .pipelines
        .iter()
        .find(|p| p.id == pipeline)
        .context("chaîne disparue")?;
    let applied = match patch {
        Patch::DropTypes { types } => p.outputs.iter().any(|o| match o {
            crate::config::Output::Ntrip {
                mountpoint: m,
                drop_types,
                ..
            } => m == mountpoint && types.iter().all(|t| drop_types.contains(t)),
            _ => false,
        }),
        Patch::GlonassBiases { .. } => p
            .station
            .as_ref()
            .is_some_and(|s| s.glonass_biases == Some(crate::config::GlonassBiases::Aligned)),
    };
    if !applied {
        bail!("configuration modifiée : réglage absent à la relecture");
    }
    let backup = snapshot.commit(&new, "conseil")?;
    Ok(backup)
}

/// Une ligne de journal.
pub fn journal(base: &Path, pipeline: &str, code: &str, patch: &Patch, what: &str, backup: &Path) {
    let line = json!({
        "at_utc": horodate::Horodate::now().to_rfc3339_secs(),
        "pipeline": pipeline, "code": code, "patch": patch, "what": what,
        "backup": backup.file_name().and_then(|n| n.to_str()),
    });
    use std::io::Write;
    if let Ok(mut f) = std::fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(base.join(JOURNAL_FILE))
    {
        let _ = writeln!(f, "{line}");
    }
}

/// Dernières lignes du journal (au plus `n`), la plus récente en dernier.
pub fn read_journal(base: &Path, n: usize) -> Vec<Value> {
    let Ok(text) = std::fs::read_to_string(base.join(JOURNAL_FILE)) else {
        return Vec::new();
    };
    let all: Vec<Value> = text
        .lines()
        .filter_map(|l| serde_json::from_str(l).ok())
        .collect();
    all.into_iter().rev().take(n).rev().collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    const TOML: &str = r#"# Station d'essai
[station]
name = "Essai conseils"

[[pipeline]]
id = "base"
[pipeline.station]
station_id = 7 # identifiant RTCM
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:5015"
[[pipeline.output]]
kind = "ntrip"
host = "caster.example.org"
mountpoint = "MABASE"
user = "MABASE"
password_env = "PW"
drop_types = [1230] # déjà retiré
[[pipeline.output]]
kind = "ntrip"
host = "autre.example.org"
mountpoint = "AUTRE"
user = "AUTRE"
password_env = "PW"
"#;

    #[test]
    fn reglages_reconnus() {
        let v = json!({ "findings": [
            { "code": "glonass_bias_missing", "station_patch": { "op": "glonass_biases", "value": "aligned" } },
            { "code": "legacy_obs_duplicate", "station_patch": { "op": "drop_types", "types": [1004, 1012] } },
            { "code": "x", "station_patch": { "op": "rm_rf", "path": "/" } },
            { "code": "antenna_generic" } ] });
        assert_eq!(
            find_patch(&v, "glonass_bias_missing"),
            Some(Patch::GlonassBiases {
                value: "aligned".into()
            })
        );
        assert_eq!(
            find_patch(&v, "legacy_obs_duplicate"),
            Some(Patch::DropTypes {
                types: vec![1004, 1012]
            })
        );
        assert_eq!(find_patch(&v, "x"), None);
        assert_eq!(find_patch(&v, "antenna_generic"), None);
        assert!(Patch::DropTypes { types: vec![1005] }.check().is_err());
        assert!(Patch::DropTypes { types: vec![] }.check().is_err());
        assert!(Patch::GlonassBiases {
            value: "biais".into()
        }
        .check()
        .is_err());
    }

    #[test]
    fn reecriture_sur_place() {
        let d = tempfile::tempdir().unwrap();
        let p = d.path().join("station.toml");
        std::fs::write(&p, TOML).unwrap();
        let drop = Patch::DropTypes {
            types: vec![1012, 1004],
        };
        let b = rewrite_config(&p, crate::Edition::Master, "base", "MABASE", &drop).unwrap();
        assert_eq!(std::fs::read_to_string(&b).unwrap(), TOML);
        let t = std::fs::read_to_string(&p).unwrap();
        assert!(t.contains("drop_types = [1004, 1012, 1230]"), "{t}");
        assert!(t.contains("# identifiant RTCM") && t.contains("# Station d'essai"));
        // L'autre caster n'est pas touché.
        let c: crate::config::Config = toml::from_str(&t).unwrap();
        match &c.pipelines[0].outputs[1] {
            crate::config::Output::Ntrip { drop_types, .. } => assert!(drop_types.is_empty()),
            _ => unreachable!(),
        }
        let gl = Patch::GlonassBiases {
            value: "aligned".into(),
        };
        rewrite_config(&p, crate::Edition::Master, "base", "MABASE", &gl).unwrap();
        let t = std::fs::read_to_string(&p).unwrap();
        assert!(t.contains("glonass_biases = \"aligned\""), "{t}");
        // Point de montage sans sortie, chaîne inconnue : rien d'écrit.
        let before = std::fs::read_to_string(&p).unwrap();
        assert!(rewrite_config(&p, crate::Edition::Master, "base", "NULLE", &drop).is_err());
        assert!(rewrite_config(&p, crate::Edition::Master, "autre", "MABASE", &gl).is_err());
        assert_eq!(std::fs::read_to_string(&p).unwrap(), before);
    }

    #[test]
    fn chaine_sans_table_station() {
        let mut doc: toml_edit::DocumentMut = "[[pipeline]]\nid = \"a\"\n".parse().unwrap();
        apply(
            &mut doc,
            "a",
            "M",
            &Patch::GlonassBiases {
                value: "aligned".into(),
            },
        )
        .unwrap();
        assert!(doc.to_string().contains("[pipeline.station]"));
    }
}

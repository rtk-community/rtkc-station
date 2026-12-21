//! Application de la correction suggérée par le hub (document 9) : le propriétaire, et lui seul,
//! décide d'ajouter à la coordonnée déclarée de sa base l'écart `suggested_delta_enu_m` rendu par
//! `GET /api/v1/station/position-check`.
//!
//! Déroulement d'une application (`POST /api/correction/apply`) :
//! 1. l'utilisateur est connecté (mot de passe de la station, session jusqu'à « Se déconnecter ») ;
//! 2. l'écart demandé doit être celui que le hub suggère **en ce moment** (lecture fraîche de
//!    `position-check`, même valeur au millimètre près) : la station n'applique jamais un écart
//!    libre, seulement celui que le hub a calculé et que le propriétaire a vu ;
//! 3. le changement est **déclaré au hub** d'abord (`POST /station/reference-change`, raison
//!    `network_suggestion`, idempotent) : ainsi la nouvelle 1005 n'est pas prise pour un
//!    déplacement et devient la référence du hub ; si la déclaration échoue, rien n'est appliqué ;
//! 4. `station.toml` est réécrit sur place (seule la valeur `ecef` ou `llh` de la chaîne change,
//!    commentaires et mise en forme conservés), après copie `station.toml.avant-correction-<date>` ;
//! 5. la station s'arrête avec le code 76 : systemd (`Restart=always`), le lanceur en conteneur
//!    et le script de supervision la relancent avec la nouvelle coordonnée.
//!
//! Le journal local `corrections.jsonl` (à côté de la configuration) garde la trace de chaque
//! application : date, chaîne, écart, déclaration ; jamais la coordonnée elle-même.

use std::path::{Path, PathBuf};

use anyhow::{bail, Context, Result};
use gnss_codec::geo::{ecef_to_llh, Ecef};
use gnss_engine::models::Geodetic;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};

use crate::config::{Config, StationRewrite};

/// Code de sortie demandant une relance : la configuration a changé.
pub const EXIT_RESTART: i32 = 76;
tokio::task_local! {
    /// Requête venue du réseau local, posée par `api::mark_local` pour la durée de la requête.
    pub static LOCAL_PEER: bool;
}

/// Adresse du réseau local : boucle, privée (RFC 1918, ULA) ou lien local, hors du tunnel
/// WireGuard du hub (10.88.0.0/16, `WG_SUBNET` par défaut), traité comme l'extérieur.
pub fn is_local_peer(ip: std::net::IpAddr) -> bool {
    match ip {
        std::net::IpAddr::V4(v) => {
            let o = v.octets();
            v.is_loopback() || (v.is_private() && !(o[0] == 10 && o[1] == 88)) || v.is_link_local()
        }
        std::net::IpAddr::V6(v) => {
            if let Some(m) = v.to_ipv4_mapped() {
                return is_local_peer(std::net::IpAddr::V4(m));
            }
            let s = v.segments()[0];
            v.is_loopback() || (s & 0xfe00) == 0xfc00 || (s & 0xffc0) == 0xfe80
        }
    }
}

/// Journal des corrections appliquées.
pub const JOURNAL_FILE: &str = "corrections.jsonl";
/// Tolérance entre l'écart demandé et l'écart suggéré par le hub (m).
pub const TOLERANCE_M: f64 = 0.0015;
/// Âge maximal de la lecture `position-check` acceptée (s) : deux cadences du document 7.
pub const MAX_AGE_S: i64 = 2 * 300;
/// Écart maximal appliqué en une fois (m) : au-delà, c'est une nouvelle mesure, pas une correction.
pub const MAX_DELTA_M: f64 = 5.0;

/// A freshly fetched response can still describe an expired observation.
pub fn check_observation_age(pc: &Value, now_ms: i64) -> Result<()> {
    if pc["time_scale"].as_str() != Some("UTC") {
        bail!("échelle de temps du contrôle absente ou invalide");
    }
    let (observed, decalage) = horodate::Horodate::parse_from_rfc3339_with_offset(
        pc["observed_at_utc"]
            .as_str()
            .context("date d'observation absente")?,
    )
    .context("date d'observation invalide")?;
    if decalage != 0 {
        bail!("date d'observation non UTC");
    }
    let ttl = pc["stale_after_s"]
        .as_u64()
        .filter(|v| *v > 0)
        .context("durée de validité du contrôle absente ou invalide")?
        .min(MAX_AGE_S as u64) as i64;
    if now_ms
        .checked_sub(observed.timestamp_millis())
        .filter(|age| *age >= 0 && *age <= ttl * 1000)
        .is_none()
    {
        bail!("observation du hub périmée ou datée dans le futur : position conservée");
    }
    Ok(())
}

/// Demande d'application venue de l'interface.
#[derive(Debug, Clone, Deserialize)]
pub struct ApplyRequest {
    /// Chaîne (`base`, `base2`…) ; omise : la première.
    #[serde(default)]
    pub pipeline: Option<String>,
    /// Écart est, nord, haut (m) tel que vu par le propriétaire.
    pub delta_enu_m: [f64; 3],
    /// Commentaire transmis au hub avec la déclaration (512 caractères au plus).
    #[serde(default)]
    pub comment: Option<String>,
}

/// Résultat rendu à l'interface.
#[derive(Debug, Clone, Serialize)]
pub struct Applied {
    pub applied: bool,
    pub pipeline: String,
    pub delta_enu_m: [f64; 3],
    pub declaration_id: Option<i64>,
    pub reference_generation: Option<i64>,
    pub backup: String,
    pub restart_in_s: u64,
}

/// Vérifie que l'écart demandé est bien celui que le hub suggère : même valeur à 1,5 mm près,
/// lecture récente, écart raisonnable. Rend la génération de référence et de source à déclarer.
pub fn check_against_hub(
    pc: &Value,
    fetched_ms: i64,
    now_ms: i64,
    delta: [f64; 3],
) -> std::result::Result<(Option<i64>, Option<i64>), String> {
    let age_ms = now_ms
        .checked_sub(fetched_ms)
        .filter(|age| *age >= 0)
        .ok_or_else(|| {
            "horodatage du contrôle de position incohérent : attendez une nouvelle lecture"
                .to_string()
        })?;
    if age_ms > MAX_AGE_S * 1000 {
        return Err("le contrôle de position du hub date de plus de dix minutes : attendez sa prochaine lecture".into());
    }
    let Some(sug) = pc["suggested_delta_enu_m"].as_array() else {
        return Err("le hub ne suggère plus d'écart (position jugée stable ou contrôle incomplet) : rien à appliquer".into());
    };
    if sug.len() != 3 {
        return Err("écart suggéré par le hub illisible".into());
    }
    let sug: Vec<f64> = sug.iter().filter_map(Value::as_f64).collect();
    if sug.len() != 3 {
        return Err("écart suggéré par le hub illisible".into());
    }
    if delta.iter().any(|v| !v.is_finite()) {
        return Err("écart demandé illisible".into());
    }
    if (0..3).any(|k| (sug[k] - delta[k]).abs() > TOLERANCE_M) {
        return Err(format!(
            "l'écart demandé ({}) n'est plus celui que le hub suggère ({}) : rechargez la page",
            fmt_enu(delta),
            fmt_enu([sug[0], sug[1], sug[2]])
        ));
    }
    let norm = delta.iter().map(|v| v * v).sum::<f64>().sqrt();
    if norm > MAX_DELTA_M {
        return Err(format!(
            "écart de {norm:.2} m : au-delà de {MAX_DELTA_M} m, refaites une mesure plutôt qu'une correction"
        ));
    }
    if norm < 0.001 {
        return Err("écart nul : rien à appliquer".into());
    }
    Ok((
        pc["reference"]["reference_generation"]
            .as_i64()
            .or_else(|| pc["reference"]["generation"].as_i64()),
        pc["reference"]["source_generation"].as_i64(),
    ))
}

pub fn fmt_enu(d: [f64; 3]) -> String {
    format!("E {:+.3} N {:+.3} U {:+.3} m", d[0], d[1], d[2])
}

/// The supplied Hub acknowledges a declaration, not an applied coordinate change.
/// A successful HTTP status alone must never authorize rewriting the local position.
pub fn check_declaration(v: &Value, mountpoint: &str, reference_generation: i64) -> Result<()> {
    if mountpoint.is_empty()
        || reference_generation < 0
        || v["accepted"].as_bool() != Some(true)
        || v["applied"].as_bool() != Some(false)
        || v["kind"].as_str() != Some("reference_change")
        || v["mountpoint"].as_str() != Some(mountpoint)
        || !v["declaration_id"].as_i64().is_some_and(|id| id > 0)
        || v["reference_generation"].as_i64() != Some(reference_generation)
    {
        bail!("acquittement de déclaration incomplet ou incohérent : position conservée");
    }
    Ok(())
}

/// Coordonnée corrigée : la position déclarée (ECEF ou LLH) décalée de `delta` (est, nord, haut,
/// m) dans le repère local de la station. Rendue dans la forme déclarée (`ecef` ou `llh`).
pub fn shifted(rw: &StationRewrite, delta: [f64; 3]) -> Result<StationRewrite> {
    let p = rw.position_ecef().context(
        "cette chaîne ne déclare pas de coordonnée dans station.toml (le récepteur émet la sienne)",
    )?;
    let d = Geodetic::from_ecef(&p).from_enu(&delta);
    let n = [p[0] + d[0], p[1] + d[1], p[2] + d[2]];
    let mut out = rw.clone();
    if rw.ecef.is_some() {
        out.ecef = Some([round(n[0], 4), round(n[1], 4), round(n[2], 4)]);
    } else {
        let l = ecef_to_llh(Ecef {
            x: n[0],
            y: n[1],
            z: n[2],
        });
        // Dix décimales en degrés (≈ 10 µm), quatre en hauteur.
        out.llh = Some([round(l.lat, 10), round(l.lon, 10), round(l.h, 4)]);
    }
    Ok(out)
}

fn round(v: f64, digits: i32) -> f64 {
    let f = 10f64.powi(digits);
    (v * f).round() / f
}

/// Écrit la coordonnée corrigée dans `station.toml` (valeur `ecef` ou `llh` de la chaîne
/// `pipeline`, mise en forme et commentaires conservés), après copie de sauvegarde. Rend le chemin
/// de la copie.
pub fn rewrite_config(path: &Path, pipeline: &str, new: &StationRewrite) -> Result<PathBuf> {
    let snapshot = crate::config_file::Snapshot::open(path)?;
    rewrite_snapshot(&snapshot, pipeline, new)
}

/// Reuse the snapshot locked before contacting the Hub; do not reopen another version.
pub(crate) fn rewrite_snapshot(
    snapshot: &crate::config_file::Snapshot,
    pipeline: &str,
    new: &StationRewrite,
) -> Result<PathBuf> {
    let mut doc: toml_edit::DocumentMut = snapshot
        .text
        .parse()
        .context("configuration : TOML illisible")?;
    let pipes = doc
        .get_mut("pipeline")
        .and_then(|p| p.as_array_of_tables_mut())
        .context("station.toml : pas de table [[pipeline]]")?;
    let t = pipes
        .iter_mut()
        .find(|t| t.get("id").and_then(|v| v.as_str()) == Some(pipeline))
        .with_context(|| format!("station.toml : chaîne {pipeline} introuvable"))?;
    let st = t
        .get_mut("station")
        .and_then(|s| s.as_table_like_mut())
        .with_context(|| {
            format!("station.toml : chaîne {pipeline} sans table [pipeline.station]")
        })?;
    let (key, vals) = match (new.ecef, new.llh) {
        (Some(e), _) => ("ecef", e),
        (None, Some(l)) => ("llh", l),
        _ => bail!("coordonnée corrigée absente"),
    };
    let mut arr = toml_edit::Array::new();
    for v in vals {
        arr.push(v);
    }
    // Décoration de l'ancienne valeur (commentaire en fin de ligne) conservée.
    let old_decor = st
        .get(key)
        .and_then(|v| v.as_value())
        .map(|v| v.decor().clone());
    let mut item = toml_edit::Item::Value(toml_edit::Value::Array(arr));
    if let (Some(d), Some(v)) = (old_decor, item.as_value_mut()) {
        *v.decor_mut() = d;
    }
    st.insert(key, item);
    let other = if key == "ecef" { "llh" } else { "ecef" };
    st.remove(other);
    let updated = doc.to_string();
    let check = Config::parse(&updated).context("configuration corrigée illisible")?;
    let got = check
        .pipelines
        .iter()
        .find(|p| p.id == pipeline)
        .and_then(|p| p.station.as_ref())
        .and_then(StationRewrite::position_ecef)
        .context("configuration réécrite : coordonnée absente")?;
    let want = new.position_ecef().unwrap_or([f64::NAN; 3]);
    if (0..3)
        .any(|k| !got[k].is_finite() || !want[k].is_finite() || (got[k] - want[k]).abs() > 0.001)
    {
        bail!("configuration réécrite : coordonnée inattendue");
    }
    let backup = snapshot.commit(&updated, "correction")?;
    Ok(backup)
}

/// Une ligne de journal (sans coordonnée).
pub fn journal(base: &Path, pipeline: &str, delta: [f64; 3], declaration: &Value, backup: &Path) {
    let line = json!({
        "at_utc": horodate::Horodate::now().to_rfc3339_secs(),
        "pipeline": pipeline, "delta_enu_m": delta,
        "declaration_id": declaration["declaration_id"], "reference_generation": declaration["reference_generation"],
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

    #[test]
    fn reseau_local() {
        let l = |s: &str| is_local_peer(s.parse().unwrap());
        assert!(l("127.0.0.1") && l("192.168.1.20") && l("10.0.0.5") && l("172.16.3.4"));
        assert!(l("::1") && l("fd00::1") && l("fe80::1") && l("::ffff:192.168.1.20"));
        // Tunnel du hub, internet : pas le réseau local (création du mot de passe refusée).
        assert!(!l("10.88.0.2") && !l("203.0.113.7") && !l("2001:db8::1"));
    }

    #[test]
    fn observation_datee_et_duree_bornee() {
        let date = "2026-11-07T08:00:00Z";
        let now = horodate::Horodate::parse_from_rfc3339(date)
            .unwrap()
            .timestamp_millis();
        let valid = json!({"time_scale":"UTC","observed_at_utc":date,"stale_after_s":120});
        assert!(check_observation_age(&valid, now).is_ok());
        assert!(check_observation_age(&valid, now + 120_000).is_ok());
        for t in [now - 1, now + 120_001, i64::MIN, i64::MAX] {
            assert!(check_observation_age(&valid, t).is_err());
        }
        for (field, value) in [
            ("time_scale", json!("GPST")),
            ("time_scale", Value::Null),
            ("observed_at_utc", json!("bad")),
            ("observed_at_utc", Value::Null),
            ("observed_at_utc", json!("2026-11-07T09:00:00+01:00")),
            ("stale_after_s", json!(0)),
            ("stale_after_s", json!(-1)),
            ("stale_after_s", Value::Null),
        ] {
            let mut bad = valid.clone();
            bad[field] = value;
            assert!(check_observation_age(&bad, now).is_err(), "{bad}");
        }
        let mut generous = valid;
        generous["stale_after_s"] = json!(u64::MAX);
        assert!(check_observation_age(&generous, now + 600_000).is_ok());
        assert!(check_observation_age(&generous, now + 600_001).is_err());
    }

    #[test]
    fn acquittement_reference_explicite_et_coherent() {
        let valid = json!({"accepted":true,"applied":false,"kind":"reference_change",
            "mountpoint":"TEST","declaration_id":7,"reference_generation":3});
        assert!(check_declaration(&valid, "TEST", 3).is_ok());
        for (field, bad) in [
            ("accepted", json!(false)),
            ("accepted", Value::Null),
            ("applied", json!(true)),
            ("applied", Value::Null),
            ("kind", json!("other")),
            ("mountpoint", json!("OTHER")),
            ("declaration_id", json!(0)),
            ("declaration_id", Value::Null),
            ("reference_generation", json!(4)),
            ("reference_generation", Value::Null),
        ] {
            let mut value = valid.clone();
            value[field] = bad;
            assert!(check_declaration(&value, "TEST", 3).is_err(), "{value}");
        }
        assert!(check_declaration(&Value::Null, "TEST", 3).is_err());
        assert!(check_declaration(&valid, "", 3).is_err());
        assert!(check_declaration(&valid, "TEST", -1).is_err());
    }

    #[test]
    fn suggestion_ne_filtre_pas_les_champs_invalides() {
        let pc = json!({"suggested_delta_enu_m":[1,null,2,3]});
        assert!(check_against_hub(&pc, 0, 0, [1., 2., 3.]).is_err());
    }
    use gnss_codec::geo::{llh_to_ecef, Llh};

    fn rw_ecef() -> StationRewrite {
        StationRewrite {
            ecef: Some(llh_to_ecef(Llh {
                lat: 45.0,
                lon: 3.0,
                h: 400.0,
            }))
            .map(|e| [e.x, e.y, e.z]),
            ..Default::default()
        }
    }

    #[test]
    fn decalage_enu_en_ecef_et_en_llh() {
        let rw = rw_ecef();
        let p = rw.position_ecef().unwrap();
        let n = shifted(&rw, [-0.10, 0.05, -0.20]).unwrap();
        let q = n.position_ecef().unwrap();
        let (e, no, u) = gnss_codec::geo::enu_delta(
            Ecef {
                x: p[0],
                y: p[1],
                z: p[2],
            },
            Ecef {
                x: q[0],
                y: q[1],
                z: q[2],
            },
        );
        assert!(
            (e + 0.10).abs() < 2e-4 && (no - 0.05).abs() < 2e-4 && (u + 0.20).abs() < 2e-4,
            "{e} {no} {u}"
        );
        assert!(n.llh.is_none());
        // Forme LLH : rendue en LLH, même décalage.
        let rw2 = StationRewrite {
            llh: Some([45.0, 3.0, 400.0]),
            ..Default::default()
        };
        let n2 = shifted(&rw2, [-0.10, 0.05, -0.20]).unwrap();
        assert!(n2.ecef.is_none());
        let l = n2.llh.unwrap();
        assert!((l[2] - 399.8).abs() < 1e-3, "{}", l[2]);
        let q2 = n2.position_ecef().unwrap();
        assert!((0..3).all(|k| (q2[k] - q[k]).abs() < 1e-3));
        // Sans coordonnée déclarée : refus.
        assert!(shifted(&StationRewrite::default(), [0.1, 0.0, 0.0]).is_err());
    }

    #[test]
    fn verification_contre_le_hub() {
        let pc = json!({ "suggested_delta_enu_m": [-0.1, 0.05, -0.2],
                         "reference": { "reference_generation": 3, "source_generation": 7 } });
        let ok = check_against_hub(&pc, 1_000_000, 1_000_000 + 60_000, [-0.1004, 0.0496, -0.2]);
        assert_eq!(ok, Ok((Some(3), Some(7))));
        // Trop vieux.
        assert!(check_against_hub(&pc, 0, 601_000, [-0.1, 0.05, -0.2]).is_err());
        // A future fetch time or overflowing age must not admit a correction.
        for (fetched, now) in [(1001, 1000), (i64::MIN, i64::MAX), (i64::MAX, i64::MIN)] {
            assert!(check_against_hub(&pc, fetched, now, [-0.1, 0.05, -0.2]).is_err());
        }
        assert!(check_against_hub(&pc, 0, MAX_AGE_S * 1000, [-0.1, 0.05, -0.2]).is_ok());

        // Pas la même valeur.
        assert!(check_against_hub(&pc, 0, 1000, [-0.1, 0.05, -0.19])
            .unwrap_err()
            .contains("rechargez"));
        // Plus de suggestion.
        let none = json!({ "suggested_delta_enu_m": null, "reference": {} });
        assert!(check_against_hub(&none, 0, 1000, [-0.1, 0.05, -0.2])
            .unwrap_err()
            .contains("rien à appliquer"));
        // Trop grand.
        let big = json!({ "suggested_delta_enu_m": [6.0, 0.0, 0.0], "reference": {} });
        assert!(check_against_hub(&big, 0, 1000, [6.0, 0.0, 0.0])
            .unwrap_err()
            .contains("mesure"));
    }

    #[test]
    fn reecriture_conserve_le_reste() {
        let d = tempfile::tempdir().unwrap();
        let p = d.path().join("station.toml");
        std::fs::write(&p, "# Ma station\n[station]\nname = \"Toit\"\n\n[[pipeline]]\nid = \"base\"\n[pipeline.station]\nstation_id = 12\nllh = [45.0, 3.0, 400.0] # mesure du 3/11\nantenna = \"TRM59800.00 NONE\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5000\"\n").unwrap();
        let rw = StationRewrite {
            llh: Some([45.0, 3.0, 400.0]),
            ..Default::default()
        };
        let new = shifted(&rw, [0.0, 0.0, -0.20]).unwrap();
        let backup = rewrite_config(&p, "base", &new).unwrap();
        assert!(backup.exists());
        let t = std::fs::read_to_string(&p).unwrap();
        assert!(t.starts_with("# Ma station\n"), "{t}");
        assert!(t.contains("# mesure du 3/11"), "{t}");
        assert!(t.contains("station_id = 12") && t.contains("antenna = \"TRM59800.00 NONE\""));
        assert!(t.contains("llh = [45.0, 3.0, 399.8]"), "{t}");
        assert!(rewrite_config(&p, "base2", &new).is_err());
    }
}

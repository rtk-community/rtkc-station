//! Atomic trust state: key and verified chain live in the same configuration commit.
//! This does not resist rollback of the complete local configuration by its owner.
use anyhow::{ensure, Context, Result};
use horodate::Horodate;
use serde::{Deserialize, Serialize};
use serde_json::Value;

#[derive(Debug, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Record {
    schema: u32,
    endpoint: String,
    anchor: String,
    chain: Vec<Value>,
    seq: u64,
}
fn read(record: &str, endpoint: &str, pinned: &str, now: Horodate) -> Result<Record> {
    ensure!(record.len() <= 65536, "historique de clés trop long");
    let r: Record = serde_json::from_str(record)?;
    ensure!(
        r.schema == 1 && r.endpoint == endpoint,
        "historique d'une autre autorité"
    );
    let verified = crate::key_rotation::audit(&r.anchor, 0, &Value::Array(r.chain.clone()), now)?;
    ensure!(
        verified.key == pinned && verified.seq == r.seq,
        "clé et historique incohérents"
    );
    Ok(r)
}
pub fn validate(cfg: &crate::hub::HubConfig, now: Horodate) -> Result<()> {
    if let Some(record) = &cfg.update_key_history {
        let (_, endpoint) = crate::hub::check_url(&cfg.url)?;
        read(
            record,
            &endpoint,
            cfg.update_signing_key.as_deref().context("clé absente")?,
            now,
        )?;
    }
    Ok(())
}
/// Remote prefixes predating the initial local pin are not trusted or persisted.
/// Once a record exists, its entire verified suffix must remain byte-equivalent as JSON values.
pub fn advance(
    cfg: &crate::hub::HubConfig,
    remote: &Value,
    now: Horodate,
) -> Result<Option<(String, String)>> {
    let pinned = cfg
        .update_signing_key
        .as_deref()
        .context("clé locale absente")?;
    let (_, endpoint) = crate::hub::check_url(&cfg.url)?;
    let entries = remote.as_array().context("chaîne absente")?;
    ensure!(entries.len() <= 32, "chaîne trop longue");
    let mut record = match &cfg.update_key_history {
        Some(text) => read(text, &endpoint, pinned, now)?,
        None => Record {
            schema: 1,
            endpoint,
            anchor: pinned.into(),
            chain: vec![],
            seq: 0,
        },
    };
    if entries.is_empty() {
        ensure!(record.chain.is_empty(), "historique distant en recul");
        return Ok(None);
    }
    let start = entries
        .iter()
        .position(|e| e["statement"]["old_key"].as_str() == Some(&record.anchor));
    let Some(start) = start else {
        ensure!(record.chain.is_empty(), "ancre historique distante absente");
        return Ok(None);
    };
    let suffix = &entries[start..];
    ensure!(
        suffix.starts_with(&record.chain),
        "historique distant changé ou tronqué"
    );
    if suffix.len() == record.chain.len() {
        return Ok(None);
    }
    let added = Value::Array(suffix[record.chain.len()..].to_vec());
    let candidate = crate::key_rotation::audit(pinned, record.seq, &added, now)?;
    // Recheck the entire retained chain as well (cycles across separate polls).
    record.chain = suffix.to_vec();
    let whole =
        crate::key_rotation::audit(&record.anchor, 0, &Value::Array(record.chain.clone()), now)?;
    ensure!(whole.key == candidate.key, "chaîne incohérente");
    record.seq = candidate.seq;
    let text = crate::update::canonical(&serde_json::to_value(record)?);
    ensure!(text.len() <= 65536, "historique trop long");
    Ok(Some((candidate.key, text)))
}

#[cfg(test)]
mod tests {
    use super::*;
    use base64::Engine;
    use ring::signature::{Ed25519KeyPair, KeyPair};
    use serde_json::json;
    fn enc(b: &[u8]) -> String {
        format!(
            "ed25519:{}",
            base64::engine::general_purpose::STANDARD.encode(b)
        )
    }
    fn key(n: u8) -> Ed25519KeyPair {
        Ed25519KeyPair::from_seed_unchecked(&[n; 32]).unwrap()
    }
    fn pubkey(k: &Ed25519KeyPair) -> String {
        enc(k.public_key().as_ref())
    }
    fn step(a: &Ed25519KeyPair, b: &Ed25519KeyPair, seq: u64) -> Value {
        let statement = json!({"kind":"rtkc-update-key-rotation","hub_instance_id":"fixture","seq":seq,"old_key":pubkey(a),"new_key":pubkey(b),"rotated_at_utc":"2020-01-01T00:00:00Z"});
        let text = crate::update::canonical(&statement);
        json!({"statement":statement,"signature_old":enc(a.sign(text.as_bytes()).as_ref()),"signature_new":enc(b.sign(text.as_bytes()).as_ref())})
    }
    fn text(k: &Ed25519KeyPair) -> String {
        format!(
            r#"[station]
name="rotation fixture"
[[pipeline]]
id="base"
enabled=false
[[pipeline.input]]
kind="tcp"
address="127.0.0.1:9"
[hub]
url="http://127.0.0.1:18080"
token_file="secrets/token"
update_signing_key="{}"
"#,
            pubkey(k)
        )
    }
    fn cfg(k: &Ed25519KeyPair) -> crate::hub::HubConfig {
        crate::config::Config::parse(&text(k))
            .unwrap()
            .hub
            .remove(0)
    }
    #[test]
    fn retained_chain_rejects_truncation_tampering_and_cycles() {
        let (a, b, c) = (key(1), key(2), key(3));
        let now = Horodate::now();
        let chain = json!([step(&a, &b, 1)]);
        let mut h = cfg(&a);
        let (p, r) = advance(&h, &chain, now).unwrap().unwrap();
        h.update_signing_key = Some(p);
        h.update_key_history = Some(r);
        validate(&h, now).unwrap();
        assert!(advance(&h, &chain, now).unwrap().is_none());
        assert!(advance(&h, &json!([]), now).is_err());
        assert!(advance(&h, &json!([step(&a, &c, 1)]), now).is_err());
        assert!(advance(&h, &json!([step(&a, &b, 1), step(&b, &a, 2)]), now).is_err());
        let extended = json!([step(&a, &b, 1), step(&b, &c, 2)]);
        assert_eq!(advance(&h, &extended, now).unwrap().unwrap().0, pubkey(&c));
        let mut invalid = extended.clone();
        invalid[1]["signature_new"] = json!("invalid");
        assert!(advance(&h, &invalid, now).is_err());
        h.url = "http://127.0.0.1:18081".into();
        assert!(validate(&h, now).is_err());
    }
    #[test]
    fn initial_pin_ignores_untrusted_earlier_prefix_explicitly() {
        let (a, b, c) = (key(1), key(2), key(3));
        let chain = json!([step(&a, &b, 1), step(&b, &c, 2)]);
        let (new, record) = advance(&cfg(&b), &chain, Horodate::now()).unwrap().unwrap();
        assert_eq!(new, pubkey(&c));
        let r: Record = serde_json::from_str(&record).unwrap();
        assert_eq!(r.anchor, pubkey(&b));
        assert_eq!(r.chain.len(), 1);
    }
    #[test]
    fn configuration_commits_key_and_history_together_and_rejects_stale_caller() {
        let (a, b) = (key(1), key(2));
        let d = tempfile::tempdir().unwrap();
        let p = d.path().join("station.toml");
        std::fs::write(&p, text(&a)).unwrap();
        let initial = crate::config::Config::load(&p).unwrap();
        let change = crate::settings::Change::HubRotate {
            pipeline: None,
            expected_config: crate::pairing::config_fingerprint(&initial).unwrap(),
            chain: json!([step(&a, &b, 1)]),
        };
        let saved = crate::settings::rewrite(&p, crate::Edition::Station, &change).unwrap();
        let new = crate::config::Config::load(&p).unwrap();
        new.validate(crate::Edition::Station).unwrap();
        assert_eq!(
            new.hub[0].update_signing_key.as_deref(),
            Some(pubkey(&b).as_str())
        );
        assert!(new.hub[0].update_key_history.is_some());
        let old = crate::config::Config::load(&saved.backup).unwrap();
        assert_eq!(
            old.hub[0].update_signing_key,
            initial.hub[0].update_signing_key
        );
        assert!(old.hub[0].update_key_history.is_none());
        let bytes = std::fs::read(&p).unwrap();
        assert!(crate::settings::rewrite(&p, crate::Edition::Station, &change).is_err());
        assert_eq!(std::fs::read(&p).unwrap(), bytes);
        let mut broken = new;
        broken.hub[0].update_signing_key = initial.hub[0].update_signing_key.clone();
        assert!(broken.validate(crate::Edition::Station).is_err());
    }
}

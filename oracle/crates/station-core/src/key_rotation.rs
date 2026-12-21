//! Offline contract-17bis admission. No key write, network call or runtime activation.
use anyhow::{ensure, Result};
use horodate::Horodate;
use serde_json::Value;
use std::collections::HashSet;

#[derive(Debug, PartialEq, Eq)]
pub struct Candidate {
    pub key: String,
    pub seq: u64,
    pub steps: usize,
}

/// Audit a suffix starting at the locally pinned key, not an arbitrary /meta key.
/// Historical prefixes must not be silently discarded by a future caller.
/// Persistence, endpoint binding and pending-task key retention are not implemented here.
pub fn audit(pinned: &str, last_seq: u64, chain: &Value, now: Horodate) -> Result<Candidate> {
    ensure!(
        crate::update::public_key_valid(pinned),
        "ancre locale invalide"
    );
    let entries = chain
        .as_array()
        .ok_or_else(|| anyhow::anyhow!("chaîne absente"))?;
    ensure!(entries.len() <= 32, "chaîne trop longue");
    // Bound recursive serialization before calling canonical(): remote JSON parser has its
    // own depth budget; fields below are flat, fixed and typed before signature verification.
    let mut result = Candidate {
        key: pinned.into(),
        seq: last_seq,
        steps: 0,
    };
    let mut visited = HashSet::from([pinned.to_owned()]);
    let mut previous_time = None;
    for entry in entries {
        let envelope = entry
            .as_object()
            .ok_or_else(|| anyhow::anyhow!("enveloppe invalide"))?;
        ensure!(
            envelope.len() == 3
                && envelope.contains_key("statement")
                && envelope.contains_key("signature_old")
                && envelope.contains_key("signature_new"),
            "enveloppe ambiguë"
        );
        let statement = &entry["statement"];
        let map = statement
            .as_object()
            .ok_or_else(|| anyhow::anyhow!("déclaration invalide"))?;
        ensure!(map.len() == 6, "champs de déclaration inattendus");
        ensure!(
            statement["kind"] == "rtkc-update-key-rotation",
            "type de déclaration incorrect"
        );
        let instance = statement["hub_instance_id"].as_str().unwrap_or("");
        ensure!(
            !instance.is_empty() && instance.len() <= 128,
            "instance informative invalide"
        );
        let seq = statement["seq"]
            .as_u64()
            .ok_or_else(|| anyhow::anyhow!("séquence invalide"))?;
        ensure!(
            seq > result.seq && seq <= i64::MAX as u64,
            "rejeu ou recul de séquence"
        );
        let old = statement["old_key"].as_str().unwrap_or("");
        let new = statement["new_key"].as_str().unwrap_or("");
        ensure!(
            old == result.key && crate::update::public_key_valid(new),
            "chaîne non reliée à l'ancre"
        );
        ensure!(visited.insert(new.into()), "cycle ou réutilisation de clé");
        let stamp = statement["rotated_at_utc"].as_str().unwrap_or("");
        ensure!(stamp.len() <= 40, "date trop longue");
        let at = stamp.parse::<Horodate>()?;
        ensure!(
            at <= now && previous_time.is_none_or(|before| at >= before),
            "date future ou recul temporel"
        );
        let old_sig = entry["signature_old"].as_str().unwrap_or("");
        let new_sig = entry["signature_new"].as_str().unwrap_or("");
        ensure!(
            old_sig.len() == 96 && new_sig.len() == 96,
            "signatures malformées"
        );
        ensure!(
            crate::update::verify(old, statement, old_sig)
                && crate::update::verify(new, statement, new_sig),
            "deux signatures requises"
        );
        result = Candidate {
            key: new.into(),
            seq,
            steps: result.steps + 1,
        };
        previous_time = Some(at);
    }
    Ok(result)
}

#[cfg(test)]
mod tests {
    use super::*;
    use base64::Engine;
    use ring::signature::{Ed25519KeyPair, KeyPair};
    use serde_json::json;
    fn key(seed: u8) -> Ed25519KeyPair {
        Ed25519KeyPair::from_seed_unchecked(&[seed; 32]).unwrap()
    }
    fn enc(bytes: &[u8]) -> String {
        format!(
            "ed25519:{}",
            base64::engine::general_purpose::STANDARD.encode(bytes)
        )
    }
    fn public(key: &Ed25519KeyPair) -> String {
        enc(key.public_key().as_ref())
    }
    fn rotation(old: &Ed25519KeyPair, new: &Ed25519KeyPair, seq: u64, instance: &str) -> Value {
        let statement = json!({"kind":"rtkc-update-key-rotation","hub_instance_id":instance,"seq":seq,"old_key":public(old),"new_key":public(new),"rotated_at_utc":"2026-11-07T12:00:00Z"});
        let bytes = crate::update::canonical(&statement);
        json!({"statement":statement,"signature_old":enc(old.sign(bytes.as_bytes()).as_ref()),"signature_new":enc(new.sign(bytes.as_bytes()).as_ref())})
    }
    #[test]
    fn chain_and_restored_instance_remain_bound_to_local_anchor() {
        let (a, b, c) = (key(1), key(2), key(3));
        let now = "2026-11-08T00:00:00Z".parse().unwrap();
        let chain = json!([
            rotation(&a, &b, 1, "before"),
            rotation(&b, &c, 2, "restored")
        ]);
        assert_eq!(
            audit(&public(&a), 0, &chain, now).unwrap(),
            Candidate {
                key: public(&c),
                seq: 2,
                steps: 2
            }
        );
        assert!(audit(&public(&c), 0, &chain, now).is_err());
        assert!(audit(&public(&a), 1, &chain, now).is_err());
        let empty = audit(&public(&a), 7, &json!([]), now).unwrap();
        assert_eq!(empty.key, public(&a));
        assert_eq!(empty.seq, 7);
    }
    #[test]
    fn malformed_replay_fork_cycle_and_single_signature_fail_closed() {
        let (a, b, c) = (key(1), key(2), key(3));
        let now = "2026-11-08T00:00:00Z".parse().unwrap();
        let good = rotation(&a, &b, 1, "fixture");
        let mut cases = vec![
            Value::Null,
            json!([good.clone(), good.clone()]),
            json!([good.clone(), rotation(&a, &c, 2, "fork")]),
            json!([good.clone(), rotation(&b, &a, 2, "cycle")]),
            json!(vec![good.clone(); 33]),
        ];
        for field in ["signature_old", "signature_new"] {
            let mut bad = good.clone();
            bad[field] = json!("invalid");
            cases.push(json!([bad]));
        }
        for (field, value) in [
            ("seq", json!(-1)),
            ("kind", json!("other")),
            ("rotated_at_utc", json!("2099-01-01T00:00:00Z")),
            ("new_key", json!(public(&c))),
        ] {
            let mut bad = good.clone();
            bad["statement"][field] = value;
            cases.push(json!([bad]));
        }
        let mut bad = good.clone();
        bad["extra"] = json!(true);
        cases.push(json!([bad]));
        for case in cases {
            assert!(audit(&public(&a), 0, &case, now).is_err());
        }
    }
}

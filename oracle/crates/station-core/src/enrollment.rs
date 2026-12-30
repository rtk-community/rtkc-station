//! Private, resumable automatic enrollment; never logs invitation or access secrets.
use anyhow::{ensure, Context, Result};
use base64::Engine;
use ring::signature::KeyPair;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::path::Path;
const B64: base64::engine::general_purpose::GeneralPurpose =
    base64::engine::general_purpose::STANDARD;
#[derive(Debug, thiserror::Error)]
#[error("hub temporairement indisponible (HTTP {0})")]
struct RetryableStatus(u16);

fn retryable(error: &anyhow::Error) -> bool {
    error.is::<RetryableStatus>()
        || error
            .downcast_ref::<reqwest::Error>()
            .is_some_and(|e| e.is_connect() || e.is_timeout() || e.is_body())
}

async fn retry_attempts<F, Fut>(
    attempts: u8,
    delay: std::time::Duration,
    mut attempt: F,
) -> Result<()>
where
    F: FnMut() -> Fut,
    Fut: std::future::Future<Output = Result<()>>,
{
    ensure!((1..=6).contains(&attempts), "1 à 6 tentatives requises");
    for n in 1..=attempts {
        match attempt().await {
            Ok(()) => return Ok(()),
            Err(e) if n < attempts && retryable(&e) => {
                // Never print an invitation, token, endpoint or underlying transport error.
                tracing::warn!(
                    attempt = n,
                    "appairage temporairement indisponible ; reprise bornée"
                );
                tokio::time::sleep(delay).await;
            }
            Err(e) => return Err(e),
        }
    }
    unreachable!("bounded nonempty retry loop")
}

/// Optional installation retries. The same journal and invitation are reused each time.
/// No background worker and no automatic service start, including after success.
pub async fn run_with_attempts(
    config: &Path,
    invitation: &Path,
    edition: crate::Edition,
    attempts: u8,
) -> Result<()> {
    use rand::Rng;
    let delay = std::time::Duration::from_secs(rand::thread_rng().gen_range(10..=30));
    retry_attempts(attempts, delay, || run(config, invitation, edition)).await
}
#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Invitation {
    pub id: String,
    pub station_id: String,
    pub pipeline: String,
    pub mountpoint: String,
    pub url: String,
    pub ca_pem: String,
    pub secret: String,
}
#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Journal {
    schema: u32,
    invitation_hash: String,
    pkcs8: String,
    expected_config: String,
    binding: Option<Value>,
    confirmed: bool,
}
fn digest(bytes: &[u8]) -> String {
    ring::digest::digest(&ring::digest::SHA256, bytes)
        .as_ref()
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}
fn identifier(s: &str) -> bool {
    !s.is_empty()
        && s.len() <= 80
        && s.bytes()
            .all(|b| b.is_ascii_alphanumeric() || b"-_".contains(&b))
}
fn load_private(path: &Path) -> Result<String> {
    let s = crate::config_file::Snapshot::open_bounded(path, 65536)?;
    s.require_private()?;
    Ok(s.text.clone())
}
fn save_journal(path: &Path, expected: &str, journal: &Journal) -> Result<String> {
    let snapshot = crate::config_file::Snapshot::open_bounded(path, 65536)?;
    snapshot.require_private()?;
    ensure!(
        snapshot.text == expected,
        "journal modifié par une autre reprise"
    );
    let text = serde_json::to_string(journal)?;
    snapshot.commit(&text, "reglage")?;
    Ok(text)
}

async fn request(
    client: &reqwest::Client,
    key: &ring::signature::Ed25519KeyPair,
    url: &str,
    path: &str,
    value: Value,
) -> Result<Value> {
    let bytes = serde_json::to_vec(&value)?;
    let t = horodate::Horodate::now().timestamp();
    let msg = format!("rtkc-pairing-v1 POST {path} {t} {}", digest(&bytes));
    let response = client
        .post(format!("{url}{path}"))
        .header("X-Pairing-Time", t.to_string())
        .header(
            "X-Pairing-Signature",
            B64.encode(key.sign(msg.as_bytes()).as_ref()),
        )
        .header("Content-Type", "application/json")
        .body(bytes)
        .send()
        .await
        .context("hub d'appairage injoignable")?;
    if response.status().is_server_error()
        || response.status() == reqwest::StatusCode::TOO_MANY_REQUESTS
    {
        return Err(RetryableStatus(response.status().as_u16()).into());
    }
    crate::pairing::body(response).await
}
fn installed(
    config: &crate::config::Config,
    base: &Path,
    i: &Invitation,
    b: &Value,
) -> Result<bool> {
    let first = config
        .pipelines
        .first()
        .map(|p| p.id.as_str())
        .unwrap_or("");
    let Some(h) = config
        .hub
        .iter()
        .find(|h| h.pipeline.as_deref().unwrap_or(first) == i.pipeline)
    else {
        return Ok(false);
    };
    if h.url.trim_end_matches('/') != i.url.trim_end_matches('/')
        || h.update_signing_key.as_deref() != b["update_signing_key"].as_str()
    {
        return Ok(false);
    }
    let token = load_private(&base.join(&h.token_file))?;
    let Some(ca) = &h.ca_file else {
        return Ok(false);
    };
    let ca = load_private(&base.join(ca))?;
    Ok(Some(token.trim()) == b["token"].as_str() && ca == i.ca_pem)
}

/// One bounded attempt; caller retries the same invitation and private journal on failure.
/// No receiver commands, caster streams or live configuration reloads are performed here.
pub async fn run(
    config_path: &Path,
    invitation_path: &Path,
    edition: crate::Edition,
) -> Result<()> {
    let invitation_text = load_private(invitation_path)?;
    let i: Invitation = serde_json::from_str(&invitation_text)?;
    ensure!(
        identifier(&i.id) && identifier(&i.station_id) && identifier(&i.pipeline),
        "identité d'invitation invalide"
    );
    ensure!(
        crate::texte64::decoder(&i.secret)?.len() == 32,
        "secret d'invitation invalide"
    );
    let (_, url) = crate::hub::check_url(&i.url)?;
    ensure!(url.starts_with("https://"), "invitation HTTPS obligatoire");
    let client = crate::pairing::client(Some(&i.ca_pem))?;
    let cfg = crate::config::Config::load(config_path)?;
    cfg.validate(edition)?;
    ensure!(
        cfg.pipelines.iter().any(|p| p.id == i.pipeline),
        "chaîne inconnue"
    );
    let base = config_path.parent().context("configuration sans dossier")?;
    let journal_path = base
        .join("secrets")
        .join(format!("enrollment-{}.json", i.id));
    let hash = digest(crate::update::canonical(&serde_json::to_value(&i)?).as_bytes());
    if matches!(std::fs::symlink_metadata(&journal_path),Err(e) if e.kind()==std::io::ErrorKind::NotFound)
    {
        let first = cfg.pipelines.first().map(|p| p.id.as_str()).unwrap_or("");
        ensure!(
            !cfg.hub
                .iter()
                .any(|h| h.pipeline.as_deref().unwrap_or(first) == i.pipeline),
            "liaison déjà configurée : remplacement hors appairage initial"
        );
        let key = ring::signature::Ed25519KeyPair::generate_pkcs8(&ring::rand::SystemRandom::new())
            .map_err(|_| anyhow::anyhow!("création de clé impossible"))?;
        let j = Journal {
            schema: 1,
            invitation_hash: hash.clone(),
            pkcs8: B64.encode(key.as_ref()),
            expected_config: crate::pairing::config_fingerprint(&cfg)?,
            binding: None,
            confirmed: false,
        };
        crate::config_file::create_secret(&journal_path, &serde_json::to_vec(&j)?)?;
    }
    let mut journal_text = load_private(&journal_path)?;
    let mut j: Journal = serde_json::from_str(&journal_text)?;
    ensure!(
        j.schema == 1 && j.invitation_hash == hash,
        "journal d'une autre invitation"
    );
    let key = ring::signature::Ed25519KeyPair::from_pkcs8(&crate::texte64::decoder(&j.pkcs8)?)
        .map_err(|_| anyhow::anyhow!("clé de reprise invalide"))?;
    let path = format!("/api/v1/station-enrollment/{}", i.id);
    if j.binding.is_none() {
        ensure!(
            crate::pairing::config_fingerprint(&cfg)? == j.expected_config,
            "configuration modifiée avant activation"
        );
        let result=request(&client,&key,&url,&path,json!({"secret":i.secret,"station_pub":format!("ed25519:{}",B64.encode(key.public_key().as_ref()))})).await?;
        ensure!(
            result["state"] == "claimed"
                && result["station_id"] == i.station_id
                && result["invitation_id"] == i.id,
            "identité de reçu invalide"
        );
        let b = result["hub"].clone();
        ensure!(
            b["mountpoint"] == i.mountpoint && b["ca_pem"] == i.ca_pem,
            "autorité ou point de montage modifié"
        );
        ensure!(
            b["update_signing_key"]
                .as_str()
                .is_some_and(crate::update::public_key_valid),
            "clé de publication invalide"
        );
        ensure!(
            b["token"].as_str().is_some_and(|t| t.starts_with("st1.")
                && t.len() <= 4096
                && !t.contains(char::is_whitespace)),
            "jeton invalide"
        );
        j.binding = Some(b);
        journal_text = save_journal(&journal_path, &journal_text, &j)?;
    }
    let binding = j.binding.as_ref().context("reçu absent")?;
    let current = crate::config::Config::load(config_path)?;
    if !installed(&current, base, &i, binding)? {
        ensure!(!j.confirmed, "liaison confirmée modifiée localement");
        let permit = crate::settings::WritePermit::acquire().context("autre écriture en cours")?;
        crate::settings::rewrite(
            config_path,
            edition,
            &crate::settings::Change::HubPaired {
                pipeline: i.pipeline.clone(),
                url: url.clone(),
                token: binding["token"].as_str().context("jeton absent")?.into(),
                ca_pem: i.ca_pem.clone(),
                signing_key: binding["update_signing_key"]
                    .as_str()
                    .context("clé absente")?
                    .into(),
                replace: false,
                expected_config: j.expected_config.clone(),
                more: vec![],
                casters: vec![],
            },
        )?;
        permit.commit();
    }
    if !j.confirmed {
        let response = request(&client, &key, &url, &format!("{path}/confirm"), json!({})).await?;
        ensure!(response["state"] == "confirmed", "confirmation non reçue");
        j.confirmed = true;
        save_journal(&journal_path, &journal_text, &j)?;
    }
    Ok(())
}

#[cfg(test)]
mod retry_tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};

    #[tokio::test]
    async fn retries_transient_failure_without_exceeding_budget() {
        let calls = AtomicUsize::new(0);
        retry_attempts(3, std::time::Duration::ZERO, || async {
            let n = calls.fetch_add(1, Ordering::SeqCst);
            if n < 2 {
                Err(RetryableStatus(503).into())
            } else {
                Ok(())
            }
        })
        .await
        .unwrap();
        assert_eq!(calls.load(Ordering::SeqCst), 3);
        calls.store(0, Ordering::SeqCst);
        assert!(retry_attempts(2, std::time::Duration::ZERO, || async {
            calls.fetch_add(1, Ordering::SeqCst);
            Err(RetryableStatus(429).into())
        })
        .await
        .is_err());
        assert_eq!(calls.load(Ordering::SeqCst), 2);
    }

    #[tokio::test]
    async fn local_or_authentication_errors_are_not_retried() {
        let calls = AtomicUsize::new(0);
        assert!(retry_attempts(6, std::time::Duration::ZERO, || async {
            calls.fetch_add(1, Ordering::SeqCst);
            anyhow::bail!("permanent refusal")
        })
        .await
        .is_err());
        assert_eq!(calls.load(Ordering::SeqCst), 1);
        for count in [0, 7, 255] {
            assert!(retry_attempts(count, std::time::Duration::ZERO, || async {
                calls.fetch_add(1, Ordering::SeqCst);
                Ok(())
            })
            .await
            .is_err());
        }
        assert_eq!(calls.load(Ordering::SeqCst), 1);
    }
}

//! Offline rotation journal prototype. Never edits Station configuration or activates keys.
//! A checkpoint must come from an independent trusted caller, never from this journal itself.
use anyhow::{ensure, Result};
use horodate::Horodate;
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::path::Path;

const MAX_BYTES: usize = 64 * 1024;
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Binding {
    pub endpoint: String,
    pub anchor: String,
}
impl Binding {
    pub fn new(endpoint: &str, anchor: &str) -> Result<Self> {
        let (_, canonical) = crate::hub::check_url(endpoint)?;
        ensure!(crate::update::public_key_valid(anchor), "ancre invalide");
        Ok(Self {
            endpoint: canonical,
            anchor: anchor.into(),
        })
    }
}
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Checkpoint {
    pub seq: u64,
    pub digest: String,
}
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Document {
    schema: u32,
    binding: Binding,
    chain: Value,
}
fn digest(text: &str) -> String {
    ring::digest::digest(&ring::digest::SHA256, text.as_bytes())
        .as_ref()
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}
fn inspect(text: &str, binding: &Binding, now: Horodate) -> Result<(Document, Checkpoint)> {
    ensure!(text.len() <= MAX_BYTES, "journal trop long");
    let document: Document = serde_json::from_str(text)?;
    ensure!(
        document.schema == 1 && &document.binding == binding,
        "journal d'une autre autorité"
    );
    let candidate = crate::key_rotation::audit(&binding.anchor, 0, &document.chain, now)?;
    let canonical = crate::update::canonical(&serde_json::to_value(&document)?);
    Ok((
        document,
        Checkpoint {
            seq: candidate.seq,
            digest: digest(&canonical),
        },
    ))
}

pub struct Journal {
    snapshot: crate::config_file::Snapshot,
    document: Document,
    checkpoint: Checkpoint,
    parent: std::path::PathBuf,
}
impl Journal {
    /// Explicit bootstrap only. An existing or deleted journal is never silently re-created by open.
    pub fn initialize(path: &Path, binding: Binding, now: Horodate) -> Result<Checkpoint> {
        ensure!(
            Binding::new(&binding.endpoint, &binding.anchor)? == binding,
            "liaison non canonique"
        );
        let document = Document {
            schema: 1,
            binding,
            chain: serde_json::json!([]),
        };
        let text = crate::update::canonical(&serde_json::to_value(&document)?);
        let (_, checkpoint) = inspect(&text, &document.binding, now)?;
        crate::config_file::create_secret(path, text.as_bytes())?;
        Ok(checkpoint)
    }
    pub fn open(
        path: &Path,
        binding: &Binding,
        expected: &Checkpoint,
        now: Horodate,
    ) -> Result<Self> {
        let snapshot = crate::config_file::Snapshot::open_bounded(path, MAX_BYTES as u64)?;
        snapshot.require_private()?;
        let (document, checkpoint) = inspect(&snapshot.text, binding, now)?;
        ensure!(
            &checkpoint == expected,
            "journal en recul, en avance non acquittée ou changé : réconciliation requise"
        );
        Ok(Self {
            snapshot,
            document,
            checkpoint,
            parent: path
                .parent()
                .ok_or_else(|| anyhow::anyhow!("journal sans dossier"))?
                .to_owned(),
        })
    }
    /// Accept only a complete history extending the exact saved prefix. Never pick a branch.
    pub fn prepare(&self, complete: &Value, now: Horodate) -> Result<Prepared> {
        let saved = self.document.chain.as_array().expect("validated array");
        let proposed = complete
            .as_array()
            .ok_or_else(|| anyhow::anyhow!("historique absent"))?;
        ensure!(
            proposed.len() > saved.len() && proposed.starts_with(saved),
            "historique tronqué, divergent ou inchangé"
        );
        crate::key_rotation::audit(&self.document.binding.anchor, 0, complete, now)?;
        let document = Document {
            schema: 1,
            binding: self.document.binding.clone(),
            chain: complete.clone(),
        };
        let text = crate::update::canonical(&serde_json::to_value(&document)?);
        let (_, checkpoint) = inspect(&text, &document.binding, now)?;
        ensure!(
            checkpoint.seq > self.checkpoint.seq,
            "séquence non croissante"
        );
        Ok(Prepared {
            text,
            checkpoint,
            previous: self.checkpoint.clone(),
        })
    }
    pub fn commit(self, prepared: Prepared) -> Result<Checkpoint> {
        ensure!(
            prepared.previous == self.checkpoint,
            "préparation d'un autre état"
        );
        // Bound backups and orphan files too; a failed commit must not fill the disk by retries.
        for (count, entry) in std::fs::read_dir(&self.parent)?.enumerate() {
            ensure!(
                count < 126,
                "dossier du journal plein : revue locale requise"
            );
            entry?;
        }
        self.snapshot.commit(&prepared.text, "reglage")?;
        Ok(prepared.checkpoint)
    }
}
/// Opaque preparation: no caller can manufacture a key or sequence bypassing prepare().
pub struct Prepared {
    text: String,
    checkpoint: Checkpoint,
    previous: Checkpoint,
}

impl Prepared {
    pub fn checkpoint(&self) -> &Checkpoint {
        &self.checkpoint
    }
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
    fn fixture() -> (Binding, Value, Horodate) {
        let a = Ed25519KeyPair::from_seed_unchecked(&[1; 32]).unwrap();
        let b = Ed25519KeyPair::from_seed_unchecked(&[2; 32]).unwrap();
        let binding = Binding::new("http://127.0.0.1:9999", &enc(a.public_key().as_ref())).unwrap();
        let statement = json!({"kind":"rtkc-update-key-rotation","hub_instance_id":"fixture","seq":1,"old_key":binding.anchor,"new_key":enc(b.public_key().as_ref()),"rotated_at_utc":"2026-11-08T00:00:00Z"});
        let bytes = crate::update::canonical(&statement);
        let chain = json!([{"statement":statement,"signature_old":enc(a.sign(bytes.as_bytes()).as_ref()),"signature_new":enc(b.sign(bytes.as_bytes()).as_ref())}]);
        (binding, chain, "2026-11-08T01:00:00Z".parse().unwrap())
    }
    #[test]
    fn oversized_journal_is_refused_before_utf8_decoding() {
        use std::io::Write;
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("trust/journal.json");
        let (binding, _, now) = fixture();
        let initial = Journal::initialize(&path, binding.clone(), now).unwrap();
        let mut file = std::fs::File::create(&path).unwrap();
        file.write_all(&[0xff]).unwrap();
        file.set_len(MAX_BYTES as u64 + 1).unwrap();
        drop(file);
        let error = match Journal::open(&path, &binding, &initial, now) {
            Ok(_) => panic!("oversized journal accepted"),
            Err(error) => error,
        };
        assert!(error.to_string().contains("65536"), "{error}");
        assert_eq!(
            std::fs::metadata(&path).unwrap().len(),
            MAX_BYTES as u64 + 1
        );
    }

    #[test]
    fn binding_checkpoint_and_complete_prefix_are_mandatory() {
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("trust/journal.json");
        let (binding, chain, now) = fixture();
        let initial = Journal::initialize(&path, binding.clone(), now).unwrap();
        assert!(Journal::initialize(&path, binding.clone(), now).is_err());
        let journal = Journal::open(&path, &binding, &initial, now).unwrap();
        assert!(Journal::open(&path, &binding, &initial, now).is_err());
        let prepared = journal.prepare(&chain, now).unwrap();
        let next = prepared.checkpoint.clone();
        assert_eq!(journal.commit(prepared).unwrap(), next);
        assert!(Journal::open(&path, &binding, &initial, now).is_err());
        let mut foreign = binding.clone();
        foreign.endpoint = "http://127.0.0.1:9998".into();
        assert!(Journal::open(&path, &foreign, &next, now).is_err());
        let reopened = Journal::open(&path, &binding, &next, now).unwrap();
        assert!(reopened.prepare(&json!([]), now).is_err());
        assert!(reopened.prepare(&chain, now).is_err());
        drop(reopened);
        // Restoring a correctly signed old snapshot still fails the independent watermark.
        let old = Document {
            schema: 1,
            binding: binding.clone(),
            chain: json!([]),
        };
        std::fs::write(&path, serde_json::to_vec(&old).unwrap()).unwrap();
        assert!(Journal::open(&path, &binding, &next, now).is_err());
        std::fs::remove_file(&path).unwrap();
        assert!(Journal::open(&path, &binding, &next, now).is_err());
    }
    #[cfg(unix)]
    #[test]
    fn private_single_link_and_directory_budget_are_required() {
        use std::os::unix::fs::PermissionsExt;
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("trust/journal.json");
        let (binding, chain, now) = fixture();
        let initial = Journal::initialize(&path, binding.clone(), now).unwrap();
        let alias = root.path().join("alias");
        std::fs::hard_link(&path, &alias).unwrap();
        assert!(Journal::open(&path, &binding, &initial, now).is_err());
        std::fs::remove_file(alias).unwrap();
        std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o644)).unwrap();
        assert!(Journal::open(&path, &binding, &initial, now).is_err());
        std::fs::set_permissions(&path, std::fs::Permissions::from_mode(0o600)).unwrap();
        let journal = Journal::open(&path, &binding, &initial, now).unwrap();
        let prepared = journal.prepare(&chain, now).unwrap();
        for i in 0..127 {
            std::fs::write(
                path.parent().unwrap().join(format!("orphan-{i}")),
                b"fixture",
            )
            .unwrap();
        }
        let before = std::fs::read(&path).unwrap();
        let count = std::fs::read_dir(path.parent().unwrap()).unwrap().count();
        assert!(journal.commit(prepared).is_err());
        assert_eq!(std::fs::read(&path).unwrap(), before);
        assert_eq!(
            std::fs::read_dir(path.parent().unwrap()).unwrap().count(),
            count
        );
    }

    #[test]
    #[ignore = "child fixture launched by crash_before_and_after_commit"]
    fn crash_child() {
        let root =
            std::path::PathBuf::from(std::env::var_os("STATION_KEY_JOURNAL_TEST_ROOT").unwrap());
        let (binding, chain, now) = fixture();
        let initial_doc = Document {
            schema: 1,
            binding: binding.clone(),
            chain: json!([]),
        };
        let text = crate::update::canonical(&serde_json::to_value(initial_doc).unwrap());
        let (_, initial) = inspect(&text, &binding, now).unwrap();
        let journal =
            Journal::open(&root.join("trust/journal.json"), &binding, &initial, now).unwrap();
        let prepared = journal.prepare(&chain, now).unwrap();
        if std::env::var("STATION_KEY_JOURNAL_TEST_PHASE").unwrap() == "after" {
            journal.commit(prepared).unwrap();
        }
        std::fs::write(root.join("ready"), b"fixture ready").unwrap();
        std::thread::sleep(std::time::Duration::from_secs(30));
        panic!("parent should terminate fixture");
    }
    #[test]
    fn crash_before_and_after_commit() {
        use std::time::{Duration, Instant};
        struct Child(std::process::Child);
        impl Drop for Child {
            fn drop(&mut self) {
                let _ = self.0.kill();
                let _ = self.0.wait();
            }
        }
        for phase in ["before", "after"] {
            let root = tempfile::tempdir().unwrap();
            let path = root.path().join("trust/journal.json");
            let (binding, chain, now) = fixture();
            let initial = Journal::initialize(&path, binding.clone(), now).unwrap();
            let journal = Journal::open(&path, &binding, &initial, now).unwrap();
            let next = journal.prepare(&chain, now).unwrap().checkpoint.clone();
            drop(journal);
            let mut child = Child(
                std::process::Command::new(std::env::current_exe().unwrap())
                    .args([
                        "--exact",
                        "key_rotation_journal::tests::crash_child",
                        "--ignored",
                        "--nocapture",
                    ])
                    .env("STATION_KEY_JOURNAL_TEST_ROOT", root.path())
                    .env("STATION_KEY_JOURNAL_TEST_PHASE", phase)
                    .stdout(std::process::Stdio::null())
                    .stderr(std::process::Stdio::null())
                    .spawn()
                    .unwrap(),
            );
            let deadline = Instant::now() + Duration::from_secs(5);
            while !root.path().join("ready").exists() && Instant::now() < deadline {
                assert!(child.0.try_wait().unwrap().is_none());
                std::thread::sleep(Duration::from_millis(10));
            }
            assert!(root.path().join("ready").exists());
            child.0.kill().unwrap();
            child.0.wait().unwrap();
            let expected = if phase == "before" { &initial } else { &next };
            drop(Journal::open(&path, &binding, expected, now).unwrap());
            let wrong = if phase == "before" { &next } else { &initial };
            assert!(Journal::open(&path, &binding, wrong, now).is_err());
        }
    }

    #[cfg(unix)]
    #[test]
    fn linked_journal_and_invalid_history_cannot_commit() {
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join("trust/journal.json");
        let (binding, mut chain, now) = fixture();
        let initial = Journal::initialize(&path, binding.clone(), now).unwrap();
        let original = std::fs::read(&path).unwrap();
        let journal = Journal::open(&path, &binding, &initial, now).unwrap();
        chain[0]["signature_new"] = json!("bad");
        assert!(journal.prepare(&chain, now).is_err());
        drop(journal);
        assert_eq!(std::fs::read(&path).unwrap(), original);
        let target = root.path().join("target");
        std::fs::rename(&path, &target).unwrap();
        std::os::unix::fs::symlink(&target, &path).unwrap();
        assert!(Journal::open(&path, &binding, &initial, now).is_err());
        assert_eq!(std::fs::read(target).unwrap(), original);
    }
}

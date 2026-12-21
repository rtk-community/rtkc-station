//! Durable reference-change intent. A lost reply never authorizes a new POST.
//! A repeated, explicitly confirmed apply may only consult the Hub operation registry.

use anyhow::{bail, Context, Result};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::fs::{File, OpenOptions};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};

const LIMIT: u64 = 16 * 1024;
const RETENTION_MS: i64 = (24 * 60 - 5) * 60 * 1000;

pub fn digest(bytes: &[u8]) -> String {
    ring::digest::digest(&ring::digest::SHA256, bytes)
        .as_ref()
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

#[derive(Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Intent {
    pub key: String,
    pub pipeline: String,
    pub hub: String,
    pub instance: String,
    pub mountpoint: String,
    pub source_generation: i64,
    pub reference_generation: i64,
    pub created_ms: i64,
    pub config_sha256: String,
    pub delta_enu_m: [f64; 3],
    pub body: Value,
}

#[derive(Clone, Serialize, Deserialize, PartialEq, Eq)]
pub enum Phase {
    Pending,
    Acknowledged,
    Applied,
}

#[derive(Clone, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Record {
    pub intent: Intent,
    pub phase: Phase,
    pub acknowledgement: Option<Value>,
}

#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Envelope {
    version: u32,
    record: Record,
    sha256: String,
}

/// File lock is kept for the complete local/HTTP transaction, also across awaits.
pub struct Journal {
    _lock: File,
    dir: File,
    path: PathBuf,
    pub record: Option<Record>,
}

fn private_file(path: &Path, create: bool) -> Result<File> {
    let mut opts = OpenOptions::new();
    opts.read(true).write(create).create(create);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
    }
    let file = opts.open(path)?;
    if !file.metadata()?.is_file() {
        bail!("journal de correction : fichier ordinaire attendu");
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::MetadataExt;
        let m = file.metadata()?;
        // Only the station account may inspect or replace intent contents.
        if m.mode() & 0o077 != 0 || m.nlink() != 1 || m.uid() != unsafe { libc::geteuid() } {
            bail!("journal de correction : propriétaire ou permissions incorrects");
        }
    }
    Ok(file)
}

impl Journal {
    pub fn open(base: &Path, pipeline: &str) -> Result<Self> {
        let directory = base.join("correction-intents");
        let mut builder = std::fs::DirBuilder::new();
        #[cfg(unix)]
        {
            use std::os::unix::fs::DirBuilderExt;
            builder.mode(0o700);
        }
        match builder.create(&directory) {
            Ok(()) => File::open(base)?.sync_all()?,
            Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {}
            Err(e) => return Err(e.into()),
        }
        let mut opts = OpenOptions::new();
        opts.read(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            opts.custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW | libc::O_NONBLOCK);
        }
        let dir = opts.open(&directory)?;
        if !dir.metadata()?.is_dir() {
            bail!("journal de correction : dossier attendu");
        }
        #[cfg(unix)]
        {
            use std::os::unix::fs::MetadataExt;
            let m = dir.metadata()?;
            if m.mode() & 0o077 != 0 || m.uid() != unsafe { libc::geteuid() } {
                bail!("journal de correction : dossier non privé");
            }
        }
        // Anchor child operations to the opened inode on the supported Linux target.
        #[cfg(target_os = "linux")]
        let directory = {
            use std::os::fd::AsRawFd;
            PathBuf::from(format!("/proc/self/fd/{}", dir.as_raw_fd()))
        };
        let name = digest(pipeline.as_bytes());
        let lock = private_file(&directory.join(format!("{name}.lock")), true)?;
        lock.try_lock()
            .context("une correction est déjà en cours")?;
        let path = directory.join(format!("{name}.json"));
        let record = match private_file(&path, false) {
            Ok(file) => {
                if file.metadata()?.len() > LIMIT {
                    bail!("journal de correction trop long");
                }
                let mut data = Vec::new();
                file.take(LIMIT + 1).read_to_end(&mut data)?;
                if data.len() as u64 > LIMIT {
                    bail!("journal de correction trop long");
                }
                let env: Envelope = serde_json::from_slice(&data)
                    .context("journal de correction incomplet ou corrompu")?;
                if env.version != 1
                    || env.sha256 != digest(&serde_json::to_vec(&env.record)?)
                    || env.record.intent.pipeline != pipeline
                {
                    bail!("journal de correction : identité ou empreinte incorrecte");
                }
                env.record.intent.validate()?;
                Some(env.record)
            }
            Err(e)
                if e.downcast_ref::<std::io::Error>()
                    .is_some_and(|e| e.kind() == std::io::ErrorKind::NotFound) =>
            {
                if lock.metadata()?.len() != 0 {
                    bail!("journal de correction supprimé : réconciliation manuelle nécessaire");
                }
                None
            }
            Err(e) => return Err(e),
        };
        Ok(Self {
            _lock: lock,
            dir,
            path,
            record,
        })
    }

    fn save(&mut self, record: Record) -> Result<()> {
        let env = Envelope {
            version: 1,
            sha256: digest(&serde_json::to_vec(&record)?),
            record: record.clone(),
        };
        let data = serde_json::to_vec(&env)?;
        if data.len() as u64 > LIMIT {
            bail!("intention de correction trop longue");
        }
        let temporary = self
            .path
            .with_extension(format!("{}.tmp", uuid::Uuid::new_v4()));
        let mut options = OpenOptions::new();
        options.write(true).create_new(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            options.mode(0o600).custom_flags(libc::O_NOFOLLOW);
        }
        let result = (|| -> Result<()> {
            let mut file = options.open(&temporary)?;
            file.write_all(&data)?;
            file.sync_all()?;
            std::fs::rename(&temporary, &self.path)?;
            self.dir.sync_all()?;
            Ok(())
        })();
        if result.is_err() {
            let _ = std::fs::remove_file(&temporary);
        }
        result?;
        self.record = Some(record);
        Ok(())
    }

    pub fn begin(&mut self, intent: Intent) -> Result<()> {
        intent.validate()?;
        if self
            .record
            .as_ref()
            .is_some_and(|r| r.phase != Phase::Applied)
        {
            bail!("une déclaration reste incertaine : aucune nouvelle clé autorisée");
        }
        if let Some(previous) = &self.record {
            let old = &previous.intent;
            if old.hub != intent.hub
                || old.instance != intent.instance
                || old.mountpoint != intent.mountpoint
                || intent.reference_generation <= old.reference_generation
            {
                bail!("correction déjà appliquée : attendez une nouvelle référence du Hub, ou faites réconcilier le contexte");
            }
        }
        self.save(Record {
            intent,
            phase: Phase::Pending,
            acknowledgement: None,
        })?;
        // This marker is durable before any HTTP request. Missing JSON after this
        // point cannot be mistaken for a new installation.
        let mut lock = &self._lock;
        lock.write_all(b"1")?;
        self._lock.sync_all()?;
        self.dir.sync_all()?;
        Ok(())
    }

    pub async fn declare(
        &mut self,
        client: &crate::hub::Client,
        proposed: Intent,
        now: i64,
    ) -> Result<Value> {
        if let Some(record) = self.record.as_ref().filter(|r| r.phase != Phase::Applied) {
            record.intent.check_resume(&proposed, now)?;
            let lookup = uuid::Uuid::new_v4().to_string();
            let reply = client
                .get(&record.intent.lookup_path(&lookup))
                .await
                .map_err(|e| anyhow::anyhow!("déclaration incertaine : consultation seule, aucune nouvelle écriture ({})", e.code))?;
            record
                .intent
                .check_resume(&proposed, crate::state::now_ms())?;
            return record
                .intent
                .check_lookup(&reply, &lookup, crate::state::now_ms());
        }
        let key = uuid::Uuid::parse_str(&proposed.key)?;
        self.begin(proposed.clone())?;
        client
            .post_idempotent(
                "/api/v1/station/reference-change",
                &proposed.body,
                proposed.source_generation,
                key,
            )
            .await
            .map_err(|e| {
                anyhow::anyhow!(
                    "déclaration incertaine : intention conservée, aucune relance automatique ({})",
                    e.code
                )
            })
    }

    pub fn acknowledge(&mut self, ack: Value) -> Result<()> {
        let mut record = self.record.clone().context("intention absente")?;
        crate::correction::check_declaration(
            &ack,
            &record.intent.mountpoint,
            record.intent.reference_generation,
        )?;
        record.phase = Phase::Acknowledged;
        record.acknowledgement = Some(ack);
        self.save(record)
    }

    pub fn applied(&mut self) -> Result<()> {
        let mut record = self.record.clone().context("intention absente")?;
        if record.phase != Phase::Acknowledged {
            bail!("acquittement durable absent");
        }
        record.phase = Phase::Applied;
        self.save(record)
    }
}

impl Intent {
    fn validate(&self) -> Result<()> {
        uuid::Uuid::parse_str(&self.key).context("clé d'opération invalide")?;
        crate::hub::check_url(&self.hub)?;
        if self.pipeline.is_empty()
            || self.pipeline.len() > 1024
            || self.instance.is_empty()
            || self.instance.len() > 128
            || self.mountpoint.is_empty()
            || self.mountpoint.len() > 128
            || self.source_generation < 0
            || self.reference_generation < 0
            || self.created_ms < 0
            || self.config_sha256.len() != 64
            || !self.config_sha256.bytes().all(|c| c.is_ascii_hexdigit())
            || self.delta_enu_m.iter().any(|v| !v.is_finite())
            || self.delta_enu_m.iter().map(|v| v * v).sum::<f64>().sqrt()
                > crate::correction::MAX_DELTA_M
            || self.body["mountpoint"].as_str() != Some(&self.mountpoint)
            || self.body["expected_reference_generation"].as_i64()
                != Some(self.reference_generation)
        {
            bail!("intention de correction invalide");
        }
        Ok(())
    }

    pub fn check_resume(&self, proposed: &Self, now: i64) -> Result<()> {
        if self.hub != proposed.hub
            || self.instance != proposed.instance
            || self.pipeline != proposed.pipeline
            || self.mountpoint != proposed.mountpoint
            || self.config_sha256 != proposed.config_sha256
            || self.delta_enu_m != proposed.delta_enu_m
            || self.source_generation != proposed.source_generation
            || self.reference_generation != proposed.reference_generation
            || now
                .checked_sub(self.created_ms)
                .filter(|age| (0..RETENTION_MS).contains(age))
                .is_none()
        {
            bail!("déclaration en attente : contexte changé ou délai dépassé, réconciliation manuelle nécessaire");
        }
        Ok(())
    }

    pub fn lookup_path(&self, lookup: &str) -> String {
        format!(
            "/api/v1/station/operations/{}?kind=reference_change&body_sha256={}&lookup_id={lookup}",
            self.key,
            digest(&serde_json::to_vec(&self.body).expect("JSON value"))
        )
    }

    pub fn check_lookup(&self, reply: &Value, lookup: &str, now: i64) -> Result<Value> {
        crate::correction::check_observation_age(reply, now)?;
        let observed = horodate::Horodate::parse_from_rfc3339(
            reply["observed_at_utc"]
                .as_str()
                .with_context(|| "réponse du hub : observed_at_utc absent ou non textuel")?,
        )?
        .timestamp_millis();
        if now
            .checked_sub(observed)
            .is_none_or(|age| !(0..=30_000).contains(&age))
        {
            bail!("consultation d'opération périmée");
        }
        if reply["key"].as_str() != Some(&self.key)
            || reply["kind"].as_str() != Some("reference_change")
            || reply["state"].as_str() != Some("committed")
            || reply["lookup_id"].as_str() != Some(lookup)
            || reply["hub_instance_id"].as_str() != Some(&self.instance)
            || reply["source_generation"].as_i64() != Some(self.source_generation)
            || reply["reference_generation"].as_i64() != Some(self.reference_generation)
            || reply["body_sha256"].as_str()
                != Some(digest(&serde_json::to_vec(&self.body)?).as_str())
            || reply["status_code"].as_u64() != Some(202)
        {
            bail!("consultation d'opération non liée à l'intention : position conservée");
        }
        let ack = reply["result"].clone();
        crate::correction::check_declaration(&ack, &self.mountpoint, self.reference_generation)?;
        Ok(ack)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn intent() -> Intent {
        Intent {
            key: uuid::Uuid::new_v4().to_string(),
            pipeline: "base".into(),
            hub: "http://127.0.0.1:1".into(),
            instance: "test-instance".into(),
            mountpoint: "TEST".into(),
            source_generation: 4,
            reference_generation: 3,
            created_ms: crate::state::now_ms(),
            config_sha256: digest(b"test config"),
            delta_enu_m: [0.1, 0., 0.],
            body: json!({"mountpoint":"TEST","expected_reference_generation":3,"reason":"network_suggestion"}),
        }
    }

    fn ack() -> Value {
        json!({"accepted":true,"applied":false,"kind":"reference_change","mountpoint":"TEST",
            "declaration_id":1,"reference_generation":3})
    }

    fn lookup(i: &Intent, id: &str) -> Value {
        json!({"key":i.key,"kind":"reference_change","state":"committed","lookup_id":id,
            "hub_instance_id":i.instance,"source_generation":4,"reference_generation":3,
            "body_sha256":digest(&serde_json::to_vec(&i.body).unwrap()),"status_code":202,"result":ack(),
            "time_scale":"UTC","observed_at_utc":horodate::Horodate::now().to_rfc3339(),"stale_after_s":30})
    }

    #[test]
    fn durable_intent_lock_ack_and_completion() {
        let dir = tempfile::tempdir().unwrap();
        let i = intent();
        let mut j = Journal::open(dir.path(), "base").unwrap();
        assert!(Journal::open(dir.path(), "base").is_err());
        j.begin(i.clone()).unwrap();
        assert!(j.begin(intent()).is_err());
        assert!(j.applied().is_err());
        drop(j);
        let mut j = Journal::open(dir.path(), "base").unwrap();
        assert_eq!(j.record.as_ref().unwrap().intent.key, i.key);
        assert!(j.acknowledge(json!({"accepted":false})).is_err());
        j.acknowledge(ack()).unwrap();
        drop(j);
        let mut j = Journal::open(dir.path(), "base").unwrap();
        assert!(j.record.as_ref().unwrap().phase == Phase::Acknowledged);
        j.applied().unwrap();
        assert!(j.begin(intent()).is_err());
        let mut next = intent();
        next.reference_generation = 4;
        next.body["expected_reference_generation"] = 4.into();
        j.begin(next).unwrap();
        assert_ne!(j.record.as_ref().unwrap().intent.key, i.key);
    }

    #[test]
    fn corrupted_or_special_records_refuse_replacement() {
        let dir = tempfile::tempdir().unwrap();
        let mut j = Journal::open(dir.path(), "base").unwrap();
        j.begin(intent()).unwrap();
        let file = dir
            .path()
            .join("correction-intents")
            .join(format!("{}.json", digest(b"base")));
        drop(j);
        std::fs::write(&file, b"{").unwrap();
        assert!(Journal::open(dir.path(), "base").is_err());
        assert_eq!(std::fs::read(&file).unwrap(), b"{");
        std::fs::write(&file, vec![b'x'; LIMIT as usize + 1]).unwrap();
        assert!(Journal::open(dir.path(), "base").is_err());
        #[cfg(unix)]
        {
            use std::os::unix::fs::{symlink, PermissionsExt};
            std::fs::remove_file(&file).unwrap();
            let victim = dir.path().join("victim");
            std::fs::write(&victim, "unchanged").unwrap();
            symlink(&victim, &file).unwrap();
            assert!(Journal::open(dir.path(), "base").is_err());
            assert_eq!(std::fs::read_to_string(&victim).unwrap(), "unchanged");
            std::fs::remove_file(&file).unwrap();
            std::fs::set_permissions(
                dir.path().join("correction-intents"),
                std::fs::Permissions::from_mode(0o755),
            )
            .unwrap();
            assert!(Journal::open(dir.path(), "base").is_err());
        }
    }

    #[test]
    fn deleted_record_is_not_a_new_operation() {
        let dir = tempfile::tempdir().unwrap();
        let mut j = Journal::open(dir.path(), "base").unwrap();
        j.begin(intent()).unwrap();
        let file = dir
            .path()
            .join("correction-intents")
            .join(format!("{}.json", digest(b"base")));
        drop(j);
        std::fs::remove_file(file).unwrap();
        assert!(Journal::open(dir.path(), "base").is_err());
    }

    #[test]
    #[ignore = "subprocess fixture, launched by sigkill_preserves_journal_phases"]
    fn crash_fixture() {
        let base = std::env::var("STATION_INTENT_TEST_DIR").expect("fixture directory");
        let phase = std::env::var("STATION_INTENT_TEST_PHASE").unwrap();
        let mut j = Journal::open(Path::new(&base), "base").unwrap();
        j.begin(intent()).unwrap();
        if phase != "pending" {
            j.acknowledge(ack()).unwrap();
        }
        if phase == "applied" {
            j.applied().unwrap();
        }
        std::fs::write(Path::new(&base).join("ready"), "ready").unwrap();
        std::thread::sleep(std::time::Duration::from_secs(30));
    }

    #[test]
    #[cfg(unix)]
    fn sigkill_preserves_journal_phases() {
        use std::process::{Command, Stdio};
        for (name, phase) in [
            ("pending", Phase::Pending),
            ("ack", Phase::Acknowledged),
            ("applied", Phase::Applied),
        ] {
            let dir = tempfile::tempdir().unwrap();
            let mut child = Command::new(std::env::current_exe().unwrap())
                .args([
                    "--exact",
                    "correction_intent::tests::crash_fixture",
                    "--ignored",
                    "--nocapture",
                ])
                .env("STATION_INTENT_TEST_DIR", dir.path())
                .env("STATION_INTENT_TEST_PHASE", name)
                .stdout(Stdio::null())
                .stderr(Stdio::null())
                .spawn()
                .unwrap();
            let started = std::time::Instant::now();
            while !dir.path().join("ready").exists() && started.elapsed().as_secs() < 5 {
                if child.try_wait().unwrap().is_some() {
                    break;
                }
                std::thread::sleep(std::time::Duration::from_millis(10));
            }
            let ready = dir.path().join("ready").exists();
            let _ = child.kill(); // SIGKILL, not a cooperative close.
            child.wait().unwrap();
            assert!(ready, "child failed before {name}");
            let mut j = Journal::open(dir.path(), "base").unwrap();
            assert!(j.record.as_ref().unwrap().phase == phase);
            if phase != Phase::Applied {
                assert!(j.begin(intent()).is_err());
            } else {
                assert!(j.begin(intent()).is_err());
                let mut next = intent();
                next.reference_generation = 4;
                next.body["expected_reference_generation"] = 4.into();
                j.begin(next).unwrap();
            }
        }
    }

    #[test]
    fn changed_context_or_expired_intent_cannot_resume() {
        let i = intent();
        let now = i.created_ms;
        assert!(i.check_resume(&i, now).is_ok());
        assert!(i.check_resume(&i, now - 1).is_err());
        assert!(i.check_resume(&i, now + RETENTION_MS).is_err());
        for field in 0..8 {
            let mut changed = i.clone();
            match field {
                0 => changed.hub.push('x'),
                1 => changed.instance.push('x'),
                2 => changed.mountpoint.push('x'),
                3 => changed.pipeline.push('x'),
                4 => changed.config_sha256.push('x'),
                5 => changed.source_generation += 1,
                6 => changed.reference_generation += 1,
                _ => changed.delta_enu_m[0] += 0.001,
            }
            assert!(i.check_resume(&changed, now).is_err());
        }
    }

    #[test]
    fn operation_lookup_must_bind_every_field() {
        let i = intent();
        let valid = lookup(&i, "fresh");
        assert_eq!(
            i.check_lookup(&valid, "fresh", crate::state::now_ms())
                .unwrap(),
            ack()
        );
        for field in [
            "key",
            "kind",
            "state",
            "lookup_id",
            "hub_instance_id",
            "source_generation",
            "reference_generation",
            "body_sha256",
            "status_code",
            "result",
            "time_scale",
            "observed_at_utc",
            "stale_after_s",
        ] {
            let mut bad = valid.clone();
            bad[field] = Value::Null;
            assert!(
                i.check_lookup(&bad, "fresh", crate::state::now_ms())
                    .is_err(),
                "{field}"
            );
        }
        let mut stale = valid;
        stale["observed_at_utc"] = (horodate::Horodate::now() - horodate::Duration::seconds(31))
            .to_rfc3339()
            .into();
        stale["stale_after_s"] = 600.into();
        assert!(i
            .check_lookup(&stale, "fresh", crate::state::now_ms())
            .is_err());
    }

    #[tokio::test]
    async fn lost_reply_then_explicit_lookup_never_posts_twice() {
        use axum::{
            extract::{Query, State},
            http::StatusCode,
            routing::{get, post},
            Json,
        };
        use std::sync::{
            atomic::{AtomicUsize, Ordering},
            Arc, Mutex,
        };
        #[derive(Clone)]
        struct Hub {
            intent: Arc<Mutex<Intent>>,
            posts: Arc<AtomicUsize>,
            known: Arc<AtomicUsize>,
        }
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let url = format!("http://{}", listener.local_addr().unwrap());
        let mut i = intent();
        i.hub = url.clone();
        let hub = Hub {
            intent: Arc::new(Mutex::new(i.clone())),
            posts: Arc::new(AtomicUsize::new(0)),
            known: Arc::new(AtomicUsize::new(1)),
        };
        let router = axum::Router::new()
            .route("/api/v1/station/reference-change", post(|State(h): State<Hub>, headers: axum::http::HeaderMap, Json(body): Json<Value>| async move {
                h.posts.fetch_add(1, Ordering::SeqCst);
                let i = h.intent.lock().unwrap();
                assert_eq!(headers["idempotency-key"], i.key);
                assert_eq!(headers["if-match"], "\"4\"");
                assert_eq!(body, i.body);
                // Hub effect exists, but response cannot be accepted (proxy/transport failure).
                StatusCode::BAD_GATEWAY
            }))
            .route("/api/v1/station/operations/{key}", get(|State(h): State<Hub>, Query(q): Query<std::collections::HashMap<String,String>>| async move {
                if h.known.load(Ordering::SeqCst) == 0 { return (StatusCode::NOT_FOUND, Json(json!({"code":"operation_unknown"}))); }
                (StatusCode::OK, Json(lookup(&h.intent.lock().unwrap(), &q["lookup_id"])))
            })).with_state(hub.clone());
        let server = tokio::spawn(async move {
            axum::serve(listener, router).await.unwrap();
        });
        let dir = tempfile::tempdir().unwrap();
        std::fs::write(dir.path().join("token"), "st1.local.synthetic").unwrap();
        let cfg: crate::hub::HubConfig =
            toml::from_str(&format!("url = {url:?}\ntoken_file = \"token\"\n")).unwrap();
        let client = crate::hub::Client::new(&cfg, dir.path()).unwrap();
        let mut j = Journal::open(dir.path(), "base").unwrap();
        assert!(j
            .declare(&client, i.clone(), crate::state::now_ms())
            .await
            .is_err());
        drop(j); // process restart equivalent for persisted state; true SIGKILL is a separate bench.
        let mut j = Journal::open(dir.path(), "base").unwrap();
        assert_eq!(
            j.declare(&client, i.clone(), crate::state::now_ms())
                .await
                .unwrap(),
            ack()
        );
        hub.known.store(0, Ordering::SeqCst);
        assert!(j.declare(&client, i, crate::state::now_ms()).await.is_err());
        assert_eq!(hub.posts.load(Ordering::SeqCst), 1);
        assert!(j.record.as_ref().unwrap().phase == Phase::Pending);
        server.abort();
    }
}

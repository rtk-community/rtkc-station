//! `receiver_job.rs` de station-core compilé tel quel (copié par build.rs, sans ses `//!`) dans
//! le module `receiver_job`, avec `archive_dir.rs` ; son enfant `acces` atteint les fonctions
//! privées (seul un module enfant le peut). Les chemins `crate::…` du fichier se résolvent par
//! les réexportations de main.rs, sauf `crate::update`, dont deux fonctions sont `pub(crate)` :
//! `read_json` est recopiée à l'identique (update.rs:372-392) ; `download` ne sert qu'à
//! `receiver_job::run`, que l'oracle n'appelle jamais (le banc lance l'exécutable Rust).

pub mod update {
    pub use station_core::update::*;
    use serde_json::Value;
    use std::path::Path;

    /// update.rs:372-392, à l'identique.
    pub(crate) fn read_json(p: &Path) -> Option<Value> {
        use std::io::Read;
        const MAX: u64 = 64 * 1024;
        let mut options = std::fs::OpenOptions::new();
        options.read(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            options.custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK);
        }
        let file = options.open(p).ok()?;
        let metadata = file.metadata().ok()?;
        if !metadata.is_file() || metadata.len() > MAX {
            return None;
        }
        let mut bytes = Vec::new();
        file.take(MAX + 1).read_to_end(&mut bytes).ok()?;
        if bytes.len() as u64 > MAX {
            return None;
        }
        let value: Value = serde_json::from_slice(&bytes).ok()?;
        value.is_object().then_some(value)
    }

    /// Jamais appelée par l'oracle (seulement par `receiver_job::run`).
    pub(crate) async fn download(
        _client: &station_core::hub::Client,
        _path: &str,
        _expected: u64,
    ) -> Result<Vec<u8>, String> {
        unreachable!("receiver_job::run n'est pas appelé par l'oracle")
    }
}

#[allow(dead_code)]
pub mod archive_dir {
    include!(concat!(env!("OUT_DIR"), "/archive_dir.rs"));
}

#[allow(dead_code, unused_imports)]
pub mod receiver_job {
    include!(concat!(env!("OUT_DIR"), "/receiver_job.rs"));

    /// Fonctions privées du fichier, rendues à l'oracle.
    pub mod acces {
        use super::*;

        pub fn file_name_ok(name: &str) -> bool {
            super::file_name_ok(name)
        }
        pub fn write_json<T: Serialize>(p: &Path, v: &T) -> Result<()> {
            super::write_json(p, v)
        }
        pub fn managed_firmware(job: &Job, directory: &Path) -> Result<PathBuf> {
            super::managed_firmware(job, directory)
        }
        pub fn read_firmware(path: &Path, expected: u64) -> Result<Vec<u8>> {
            super::read_firmware(path, expected)
        }
        pub fn authorize_restart(job: &Job, cfg: &crate::config::Config, now: horodate::Horodate) -> Result<()> {
            super::authorize_restart(job, cfg, now)
        }
        /// `job_lock` : garde gardée par l'appelant (verrou tenu tant qu'elle vit).
        pub struct Garde(#[allow(dead_code)] JobGuard);
        pub fn job_lock(directory: &Path) -> Result<Garde> {
            super::job_lock(directory).map(Garde)
        }
        pub fn queue_job(directory: &Path, job: &Job, bytes: &[u8]) -> Result<()> {
            super::queue_job(directory, job, bytes)
        }
        pub struct Resultats(ResultDirectory);
        pub struct Instantane(ResultSnapshot);
        pub fn results_create(logical: &Path) -> Result<Resultats> {
            ResultDirectory::create(logical).map(Resultats)
        }
        impl Resultats {
            pub fn admit_order(&self, id: i64, body: &Value) -> Result<()> {
                self.0.admit_order(id, body)
            }
            pub fn pending(&self, pipeline: &str, el: usize, rl: usize) -> Result<Vec<(Instantane, JobResult)>> {
                self.0
                    .pending(pipeline, el, rl)
                    .map(|v| v.into_iter().map(|(s, r)| (Instantane(s), r)).collect())
            }
            pub fn archive(&self, s: &Instantane) -> Result<()> {
                self.0.archive(&s.0)
            }
        }
        impl Instantane {
            pub fn name(&self) -> &str {
                &self.0.name
            }
        }
    }
}

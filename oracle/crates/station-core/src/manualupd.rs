//! Mise à jour manuelle de la Station, sans hub : le propriétaire envoie depuis la page (onglet
//! Système) le binaire de la publication, ou son archive `.tar.gz`, avec son manifeste signé.
//!
//! Avant toute écriture/exécution : signature avec une clé pré-épinglée et taille/empreinte du
//! binaire conformes au manifeste. Puis SHA-256 de l'envoi (si donné), exécutable ELF de la
//! même architecture que la station en service, `--version` qui répond avec la même édition. Puis
//! la bascule A/B du contrat 17 ([`crate::update::apply`]) : `bin/<version>-<empreinte>/`,
//! `bin/previous` ← version en service, `bin/pending.json` (origine « manual »), arrêt avec le
//! code 75 ; le lanceur démarre la nouvelle version. Celle-ci se confirme seule après une minute
//! de marche saine ; sinon le lanceur revient à la précédente (trois démarrages ou 15 min).

use crate::sync::Recover;
use std::io::Read;
use std::path::{Path, PathBuf};
use std::time::Duration;

use anyhow::{bail, Context, Result};
use serde_json::{json, Value};

use crate::Edition;

/// Taille maximale d'un envoi (binaire ou archive).
pub const MAX_BYTES: usize = 128 << 20;

fn sha256_hex(b: &[u8]) -> String {
    ring::digest::digest(&ring::digest::SHA256, b)
        .as_ref()
        .iter()
        .map(|x| format!("{x:02x}"))
        .collect()
}

/// Dossier des versions (comme le hub) : `STATION_BASE_DIR`, sinon celui de la configuration.
pub fn base_dir(config_dir: &Path) -> PathBuf {
    std::env::var_os("STATION_BASE_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|| config_dir.to_path_buf())
}

/// Architecture d'un exécutable ELF (champ `e_machine`).
fn elf_machine(b: &[u8]) -> Option<u16> {
    if b.len() < 20 || !b.starts_with(b"\x7fELF") {
        return None;
    }
    Some(if b[5] == 2 {
        u16::from_be_bytes([b[18], b[19]])
    } else {
        u16::from_le_bytes([b[18], b[19]])
    })
}

/// Nom du binaire de l'édition dans une archive de publication.
fn bin_name(edition: Edition) -> &'static str {
    match edition {
        Edition::Station => "rtkc-station",
        Edition::Master => "rtkc-station-master",
    }
}

/// Binaire de l'édition : l'envoi lui-même, ou le membre de même nom d'une archive `.tar.gz`.
pub fn extract(upload: &[u8], edition: Edition) -> Result<Vec<u8>> {
    extract_bounded(upload, edition, MAX_BYTES, 2 * MAX_BYTES + (1 << 20))
}

fn extract_bounded(
    upload: &[u8],
    edition: Edition,
    max_binary: usize,
    max_archive: usize,
) -> Result<Vec<u8>> {
    if upload.len() > max_binary {
        bail!("envoi trop volumineux");
    }
    if upload.starts_with(b"\x7fELF") {
        return Ok(upload.to_vec());
    }
    if !upload.starts_with(&[0x1f, 0x8b]) {
        bail!("ni un exécutable ni une archive .tar.gz");
    }
    let want = bin_name(edition);
    // La borne porte aussi sur les membres ignorés et les extensions TAR.
    let decoder = flate2::read::GzDecoder::new(upload).take(max_archive as u64 + 1);
    let mut ar = tar::Archive::new(decoder);
    let mut found = None;
    for e in ar.entries().context("archive illisible")? {
        let mut e = e.context("archive illisible")?;
        let path = e.path().context("archive illisible")?.into_owned();
        if path.file_name().and_then(|n| n.to_str()) == Some(want) {
            if !e.header().entry_type().is_file() {
                bail!("{want} n'est pas un fichier ordinaire");
            }
            if found.is_some() {
                bail!("plusieurs binaires {want} dans l'archive");
            }
            if e.size() > max_binary as u64 {
                bail!("{want} trop gros dans l'archive");
            }
            let mut v = Vec::new();
            e.read_to_end(&mut v).context("lecture de l'archive")?;
            found = Some(v);
        }
    }
    let mut decoder = ar.into_inner();
    // Termine la lecture pour vérifier le CRC gzip, même après la fin TAR.
    std::io::copy(&mut decoder, &mut std::io::sink()).context("archive gzip incomplète")?;
    if decoder.limit() == 0 {
        bail!("archive décompressée trop volumineuse");
    }
    found.with_context(|| format!("l'archive ne contient pas {want} (édition de cette station)"))
}

/// Version annoncée par le binaire (`--version`), qui doit être celle de la même édition.
async fn version_of(path: &Path, edition: Edition) -> Result<String> {
    use tokio::io::AsyncReadExt;
    const MAX_VERSION_BYTES: usize = 1024;
    let out = tokio::time::timeout(Duration::from_secs(15), async {
        let mut child = tokio::process::Command::new(path)
            .arg("--version")
            .env_clear()
            .stdin(std::process::Stdio::null())
            .stdout(std::process::Stdio::piped())
            .stderr(std::process::Stdio::null())
            .kill_on_drop(true)
            .spawn()
            .context("le nouveau binaire ne démarre pas sur cette machine")?;
        let mut bytes = Vec::new();
        child
            .stdout
            .take()
            .context("sortie du binaire absente")?
            .take((MAX_VERSION_BYTES + 1) as u64)
            .read_to_end(&mut bytes)
            .await?;
        if bytes.len() > MAX_VERSION_BYTES {
            child.kill().await?;
            bail!("réponse --version trop longue");
        }
        if !child.wait().await?.success() {
            bail!("le nouveau binaire a échoué à --version");
        }
        Ok::<_, anyhow::Error>(bytes)
    })
    .await
    .context("le nouveau binaire ne répond pas à --version")??;
    let text = std::str::from_utf8(&out)
        .context("réponse --version non UTF-8")?
        .trim();
    let ver = text
        .strip_prefix(&format!("{} ", edition.name()))
        .filter(|v| !v.is_empty() && !v.contains(' '))
        .with_context(|| format!("autre édition ou binaire inconnu : « {text} »"))?;
    if !ver
        .chars()
        .all(|c| c.is_ascii_alphanumeric() || matches!(c, '.' | '-' | '+'))
    {
        bail!("version illisible : « {ver} »");
    }
    Ok(ver.to_string())
}

/// Vérifie l'envoi et prépare la bascule. Rend la description de la version installée ; la
/// station doit ensuite s'arrêter avec [`crate::update::EXIT_RESTART`].
pub async fn install(
    base_dir: &Path,
    edition: Edition,
    upload: &[u8],
    expected_sha256: Option<&str>,
    pinned_key: Option<&str>,
    signed_release: &Value,
) -> Result<Value> {
    let key = pinned_key
        .filter(|k| !k.is_empty())
        .context("clé de publication non configurée")?;
    let manifest = &signed_release["manifest"];
    if !crate::update::verify(
        key,
        manifest,
        signed_release["signature"].as_str().unwrap_or(""),
    ) {
        bail!("signature du manifeste invalide");
    }
    let (expected_edition, arch) = crate::update::identity(edition);
    if manifest["edition"].as_str() != Some(expected_edition)
        || manifest["arch"].as_str() != Some(arch.as_str())
    {
        bail!("édition ou architecture du manifeste étrangère");
    }
    let version = manifest["version"]
        .as_str()
        .filter(|v| {
            !v.is_empty()
                && v.len() <= 128
                && v.bytes()
                    .all(|c| c.is_ascii_alphanumeric() || matches!(c, b'.' | b'-' | b'+'))
        })
        .context("version du manifeste invalide")?;
    let got = sha256_hex(upload);
    if let Some(want) = expected_sha256
        .map(|s| s.trim().to_ascii_lowercase())
        .filter(|s| !s.is_empty())
    {
        if want.len() != 64 || !want.chars().all(|c| c.is_ascii_hexdigit()) {
            bail!("SHA-256 attendu : 64 chiffres hexadécimaux");
        }
        if want != got {
            bail!("SHA-256 différent de celui donné : fichier abîmé ou autre fichier");
        }
    }
    let bin = extract(upload, edition)?;
    crate::update::check_binary(&bin, manifest).map_err(anyhow::Error::msg)?;
    let ours = std::env::current_exe()
        .ok()
        .and_then(|e| std::fs::read(e).ok())
        .and_then(|b| elf_machine(&b));
    match (elf_machine(&bin), ours) {
        (None, _) => bail!("pas un exécutable ELF"),
        (Some(a), Some(b)) if a != b => {
            bail!("binaire d'une autre architecture que cette machine (ELF {a} ≠ {b})")
        }
        _ => {}
    }
    let sha = sha256_hex(&bin);
    // Essai du binaire avant la bascule, dans un dossier à part.
    let versions = crate::update::VersionDirectory::versions(base_dir)?;
    let trial_dir = versions
        .path
        .join(format!(".essai-{}", uuid::Uuid::new_v4()));
    std::fs::create_dir(&trial_dir)?;
    let trial = trial_dir.join(bin_name(edition));
    let ver = async {
        use std::io::Write;
        let mut options = std::fs::OpenOptions::new();
        options.write(true).create_new(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            options.mode(0o700);
        }
        let mut file = options.open(&trial)?;
        file.write_all(&bin)?;
        file.sync_all()?;
        drop(file);
        version_of(&trial, edition).await
    }
    .await;
    let _ = std::fs::remove_file(&trial);
    let _ = std::fs::remove_dir(&trial_dir);
    let ver = ver?;
    if ver != version {
        bail!("version du programme différente du manifeste signé");
    }
    let dir = format!("{ver}-{}", &sha[..8]);
    let pending = json!({
        "update_id": 0,
        "origin": "manual",
        "version": ver,
        "sha256": sha,
        "attempts": 0,
        "confirm_within_s": 300,
        "applied_at_utc": horodate::Horodate::now().to_rfc3339(),
    });
    crate::update::apply(base_dir, &dir, &bin, &pending)?;
    Ok(json!({ "version": ver, "dir": dir, "sha256": sha, "uploaded_sha256": got }))
}

fn history_snapshot(path: &Path, limit: usize) -> (Vec<String>, bool, Option<String>) {
    let read = || -> std::io::Result<(Vec<String>, bool)> {
        #[cfg(target_os = "linux")]
        let directory = crate::archive_dir::open(path)?;
        #[cfg(target_os = "linux")]
        let path = crate::archive_dir::anchor(&directory);
        let mut selected = Vec::new();
        let mut partial = false;
        for (index, entry) in std::fs::read_dir(path)?.enumerate() {
            if index >= limit {
                partial = true;
                break;
            }
            let entry = entry?;
            let metadata = std::fs::symlink_metadata(entry.path())?;
            if !metadata.is_file() {
                continue;
            }
            let Some(name) = entry.file_name().to_str().map(str::to_owned) else {
                continue;
            };
            if !name.ends_with(".json") {
                continue;
            }
            selected.push((metadata.modified()?, name));
            selected.sort_by(|a, b| b.cmp(a));
            selected.truncate(8);
        }
        Ok((
            selected.into_iter().map(|(_, name)| name).collect(),
            partial,
        ))
    };
    match read() {
        Ok((names, partial)) => (names, partial, None),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => (vec![], false, None),
        Err(_) => (vec![], true, Some("historique illisible".into())),
    }
}

/// Ce que la page montre : version en service, versions gérées, bascule en attente, dernier
/// retour arrière.
pub fn state(base_dir: &Path, edition: Edition) -> Value {
    let bin = crate::update::bin_dir(base_dir);
    let link = |n: &str| {
        std::fs::read_link(bin.join(n))
            .ok()
            .map(|p| p.to_string_lossy().into_owned())
    };
    let read = |n: &str| crate::update::read_json(&bin.join(n));
    let (history, history_partial, history_error) = history_snapshot(&bin.join("history"), 4096);
    let (e, arch) = crate::update::identity(edition);
    json!({
        "edition": e, "arch": arch, "version": env!("CARGO_PKG_VERSION"),
        "current": link("current"), "previous": link("previous"),
        "pending": read("pending.json"), "rollback": read("rollback.json"),
        "history": history, "history_partial": history_partial,
        "history_error": history_error, "history_order": "file_modified_desc",
    })
}

/// Confirmation d'une mise à jour manuelle au démarrage de la nouvelle version : après une minute
/// de marche, si un récepteur est lu (ou qu'aucun n'est branché) ; au plus tard en 5 min si une
/// sortie est reliée. Sinon arrêt (code 75) : le lanceur revient à la version précédente.
pub async fn confirm(
    shared: std::sync::Arc<crate::state::Shared>,
    base_dir: PathBuf,
    pending: Value,
) {
    let ver = pending["version"].as_str().unwrap_or("?").to_string();
    tracing::info!("mise à jour manuelle {ver} : confirmation après une minute de marche saine");
    let started = std::time::Instant::now();
    loop {
        tokio::time::sleep(Duration::from_secs(10)).await;
        let el = started.elapsed().as_secs();
        let (receiving, unplugged, connected) = {
            let mut r = false;
            let mut all_off = true;
            let mut c = false;
            for p in &shared.pipelines {
                let s = p.recover();
                if s.inputs.iter().any(|i| i.state == "receiving") {
                    r = true;
                }
                if !crate::state::unplugged(&s) {
                    all_off = false;
                }
                if s.outputs
                    .iter()
                    .any(|o| matches!(o.state, "connected" | "listening" | "writing"))
                {
                    c = true;
                }
            }
            (r, all_off, c)
        };
        if el >= 60 && (receiving || unplugged) || el >= 240 && connected {
            if let Err(error) = crate::update::archive(&base_dir, "pending", &pending) {
                tracing::error!("mise à jour manuelle {ver} : archivage refusé : {error}");
                crate::notify::publish(
                    "update",
                    "update",
                    "warning",
                    format!(
                        "mise à jour {ver} : confirmation non enregistrée ; vérifier le stockage"
                    ),
                );
                return;
            }
            tracing::info!("mise à jour manuelle {ver} confirmée");
            crate::notify::publish(
                "update",
                "update",
                "info",
                format!("mise à jour {ver} installée et confirmée"),
            );
            return;
        }
        if el > 300 {
            tracing::error!("mise à jour manuelle {ver} : rien ne marche après 5 min ; arrêt pour retour arrière");
            crate::lifecycle::exit(crate::update::EXIT_RESTART, "mise à jour installée");
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn history_is_bounded_and_ordered_by_time_not_uuid() {
        let d = tempfile::tempdir().unwrap();
        for i in 0..12 {
            let path = d.path().join(format!("{:02}.json", 20 - i));
            std::fs::write(&path, b"{}").unwrap();
            let file = std::fs::File::open(path).unwrap();
            file.set_modified(std::time::UNIX_EPOCH + Duration::from_secs(i))
                .unwrap();
        }
        let (names, partial, error) = history_snapshot(d.path(), 32);
        assert_eq!(names.len(), 8);
        assert_eq!(names[0], "09.json");
        assert!(!partial && error.is_none());
        let (names, partial, error) = history_snapshot(d.path(), 3);
        assert!(partial && error.is_none());
        assert_eq!(names.len(), 3);
        #[cfg(unix)]
        {
            let link = d.path().join("link");
            std::os::unix::fs::symlink(d.path(), &link).unwrap();
            let (names, partial, error) = history_snapshot(&link, 32);
            assert!(names.is_empty() && partial && error.is_some());
        }
    }

    #[tokio::test]
    #[ignore = "real 60-second confirmation; run explicitly on PC"]
    async fn manual_confirmation_real_timer_success_and_storage_failure() {
        let good = tempfile::tempdir().unwrap();
        let bad = tempfile::tempdir().unwrap();
        let pending = json!({"version":"test", "origin":"manual", "attempts":1, "update_id":0});
        for dir in [&good, &bad] {
            std::fs::create_dir(dir.path().join("bin")).unwrap();
            std::fs::write(
                dir.path().join("bin/pending.json"),
                serde_json::to_vec(&pending).unwrap(),
            )
            .unwrap();
        }
        std::fs::write(bad.path().join("bin/history"), b"blocked").unwrap();
        let shared = std::sync::Arc::new(crate::state::Shared {
            edition: Edition::Station,
            name: "fixture".into(),
            started_ms: 0,
            pipelines: vec![],
            hub: vec![],
            corrections: vec![],
            advice_applied: vec![],
        });
        let start = std::time::Instant::now();
        tokio::time::timeout(Duration::from_secs(75), async {
            tokio::join!(
                confirm(shared.clone(), good.path().to_path_buf(), pending.clone()),
                confirm(shared, bad.path().to_path_buf(), pending.clone())
            );
        })
        .await
        .unwrap();
        assert!(start.elapsed() >= Duration::from_secs(60));
        assert!(!good.path().join("bin/pending.json").exists());
        assert_eq!(
            std::fs::read_dir(good.path().join("bin/history"))
                .unwrap()
                .count(),
            1
        );
        assert_eq!(
            crate::update::read_json(&bad.path().join("bin/pending.json")),
            Some(pending)
        );
        assert_eq!(
            std::fs::read(bad.path().join("bin/history")).unwrap(),
            b"blocked"
        );
    }

    fn signed_release(bytes: &[u8]) -> (String, Value) {
        use base64::Engine;
        use ring::signature::{Ed25519KeyPair, KeyPair};
        let doc = Ed25519KeyPair::generate_pkcs8(&ring::rand::SystemRandom::new()).unwrap();
        let key = Ed25519KeyPair::from_pkcs8(doc.as_ref()).unwrap();
        let (edition, arch) = crate::update::identity(Edition::Station);
        let manifest = json!({"version":"9.9.9", "edition":edition,"arch":arch,
            "size":bytes.len(),"sha256":sha256_hex(bytes)});
        let b64 = base64::engine::general_purpose::STANDARD;
        let public = format!("ed25519:{}", b64.encode(key.public_key().as_ref()));
        let signature = format!(
            "ed25519:{}",
            b64.encode(
                key.sign(crate::update::canonical(&manifest).as_bytes())
                    .as_ref()
            )
        );
        (public, json!({"manifest":manifest,"signature":signature}))
    }

    #[tokio::test]
    async fn signature_obligatoire_avant_toute_ecriture() {
        let d = tempfile::tempdir().unwrap();
        let base = d.path().join("absent");
        let bytes = b"\x7fELF";
        let (key, release) = signed_release(bytes);
        let (foreign_key, _) = signed_release(bytes);
        for (public, envelope, upload) in [
            (None, release.clone(), bytes.as_slice()),
            (
                Some(foreign_key.as_str()),
                release.clone(),
                bytes.as_slice(),
            ),
            (Some(key.as_str()), Value::Null, bytes.as_slice()),
            (
                Some(key.as_str()),
                release.clone(),
                b"\x7fELFchanged".as_slice(),
            ),
        ] {
            assert!(
                install(&base, Edition::Station, upload, None, public, &envelope)
                    .await
                    .is_err()
            );
            assert!(!base.exists());
        }
        assert!(crate::update::verify(
            &key,
            &release["manifest"],
            release["signature"].as_str().unwrap()
        ));
        assert!(crate::update::check_binary(bytes, &release["manifest"]).is_ok());
    }

    #[cfg(unix)]
    #[tokio::test]
    #[ignore = "requires the harmless binary built by scripts/test-signed-manual-update.sh"]
    async fn installation_signee_fixture_locale() {
        let candidate =
            std::env::var_os("STATION_TEST_UPDATE_BINARY").expect("local fixture required");
        let bytes = std::fs::read(candidate).unwrap();
        let (key, release) = signed_release(&bytes);
        let dir = tempfile::tempdir().unwrap();
        let installed = install(
            dir.path(),
            Edition::Station,
            &bytes,
            None,
            Some(&key),
            &release,
        )
        .await
        .unwrap();
        assert_eq!(installed["version"], "9.9.9");
        let current = crate::update::bin_dir(dir.path()).join("current/rtkc-station");
        assert_eq!(std::fs::read(current).unwrap(), bytes);
        let pending: Value = serde_json::from_slice(
            &std::fs::read(crate::update::bin_dir(dir.path()).join("pending.json")).unwrap(),
        )
        .unwrap();
        assert_eq!(pending["origin"], "manual");
        assert_eq!(pending["version"], "9.9.9");
    }

    #[test]
    fn archive_bornee_ambigue_ou_corrompue_refusee() {
        fn archive(names: &[(&str, usize)]) -> Vec<u8> {
            let gz = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::fast());
            let mut tar = tar::Builder::new(gz);
            for (name, size) in names {
                let mut h = tar::Header::new_gnu();
                h.set_size(*size as u64);
                h.set_mode(0o755);
                h.set_cksum();
                tar.append_data(&mut h, name, &vec![0u8; *size][..])
                    .unwrap();
            }
            tar.into_inner().unwrap().finish().unwrap()
        }
        let good = archive(&[("rtkc-station", 64)]);
        let gz = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::fast());
        let mut tar = tar::Builder::new(gz);
        let mut link = tar::Header::new_gnu();
        link.set_entry_type(tar::EntryType::Symlink);
        link.set_size(0);
        link.set_mode(0o777);
        tar.append_link(&mut link, "rtkc-station", "elsewhere")
            .unwrap();
        let linked = tar.into_inner().unwrap().finish().unwrap();
        assert!(extract_bounded(&linked, Edition::Station, 1024, 4096).is_err());
        assert_eq!(
            extract_bounded(&good, Edition::Station, 1024, 4096)
                .unwrap()
                .len(),
            64
        );
        let duplicate = archive(&[("a/rtkc-station", 64), ("b/rtkc-station", 64)]);
        assert!(extract_bounded(&duplicate, Edition::Station, 1024, 4096).is_err());
        let bomb = archive(&[("ignored", 8192), ("rtkc-station", 64)]);
        assert!(extract_bounded(&bomb, Edition::Station, 1024, 4096).is_err());
        let mut corrupt = good.clone();
        let crc = corrupt.len() - 8;
        corrupt[crc] ^= 1;
        assert!(extract_bounded(&corrupt, Edition::Station, 1024, 4096).is_err());
        assert!(extract_bounded(&good[..good.len() - 4], Edition::Station, 1024, 4096).is_err());
        assert!(extract_bounded(b"\x7fELF12345", Edition::Station, 8, 4096).is_err());
    }

    #[test]
    fn archive_et_binaire_de_l_edition() {
        let elf = {
            let mut v = b"\x7fELF\x02\x01\x01".to_vec();
            v.resize(64, 0);
            v[18] = 0xb7; // AArch64
            v
        };
        assert_eq!(elf_machine(&elf), Some(0xb7));
        assert_eq!(extract(&elf, Edition::Station).unwrap(), elf);
        // Archive de publication : les deux éditions, on prend la bonne.
        let mut tgz = Vec::new();
        {
            let gz = flate2::write::GzEncoder::new(&mut tgz, flate2::Compression::fast());
            let mut t = tar::Builder::new(gz);
            for (name, fill) in [("rtkc-station", 1u8), ("rtkc-station-master", 2u8)] {
                let mut data = elf.clone();
                data.push(fill);
                let mut h = tar::Header::new_gnu();
                h.set_size(data.len() as u64);
                h.set_mode(0o755);
                h.set_cksum();
                t.append_data(&mut h, format!("station-aarch64/{name}"), &data[..])
                    .unwrap();
            }
            t.into_inner().unwrap().finish().unwrap();
        }
        assert_eq!(*extract(&tgz, Edition::Master).unwrap().last().unwrap(), 2);
        assert_eq!(*extract(&tgz, Edition::Station).unwrap().last().unwrap(), 1);
        assert!(extract(b"bonjour", Edition::Station).is_err());
    }

    #[tokio::test]
    #[cfg(unix)]
    async fn version_refuse_echec_sortie_excessive_et_octets_invalides() {
        use std::os::unix::fs::PermissionsExt;
        let d = tempfile::tempdir().unwrap();
        let s = d.path().join("version-test");
        for (body, expected) in [
            ("echo 'Station de RTK Community 9.9.9'; exit 1", "échoué"),
            ("while :; do printf '0123456789'; done", "trop longue"),
            ("printf '\\377'", "non UTF-8"),
        ] {
            std::fs::write(&s, format!("#!/bin/sh\n{body}\n")).unwrap();
            std::fs::set_permissions(&s, std::fs::Permissions::from_mode(0o755)).unwrap();
            let err = version_of(&s, Edition::Station).await.unwrap_err();
            assert!(format!("{err:#}").contains(expected), "{err:#}");
        }
    }

    #[tokio::test]
    async fn sha_faux_ou_binaire_d_une_autre_edition_refuses() {
        let d = tempfile::tempdir().unwrap();
        let (key, release) = signed_release(b"\x7fELF");
        let err = install(
            d.path(),
            Edition::Station,
            b"\x7fELF",
            Some(&"0".repeat(64)),
            Some(&key),
            &release,
        )
        .await
        .unwrap_err();
        assert!(format!("{err:#}").contains("SHA-256"), "{err:#}");
        // Un « binaire » qui annonce l'autre édition : script exécutable de test.
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let s = d.path().join("faux");
            std::fs::write(
                &s,
                "#!/bin/sh\necho 'Station de RTK Community Master 9.9.9'\n",
            )
            .unwrap();
            std::fs::set_permissions(&s, std::fs::Permissions::from_mode(0o755)).unwrap();
            let e = version_of(&s, Edition::Station).await.unwrap_err();
            assert!(format!("{e:#}").contains("autre édition"), "{e:#}");
            assert_eq!(version_of(&s, Edition::Master).await.unwrap(), "9.9.9");
        }
    }
}

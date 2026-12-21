//! Récepteurs branchés à chaud ou à froid (6/11 ; le propriétaire : « ça devrait être plug and
//! play, il n'y a pas de défaut, on branche à chaud ou à froid, il détecte le nouveau
//! périphérique »).
//!
//! - Un récepteur **débranché** n'est pas une panne : son entrée passe à l'état `absent`
//!   (`input.rs`), sans alerte ni voyant rouge, et la chaîne reprend seule dès qu'il revient.
//! - Un récepteur **nouveau** est vu ici : toutes les 3 s, `/dev/serial/by-id` est relu ; chaque
//!   périphérique qui n'est pas déjà dans la configuration est **écouté** (rien n'est jamais écrit
//!   sur le port) aux vitesses usuelles. S'il émet des observations GNSS utilisables (RTCM MSM,
//!   UBX RAWX, SBF MeasEpoch), une chaîne est ajoutée à `station.toml` (copie gardée, journal) et
//!   la station redémarre quelques secondes ; sinon (NMEA seul, rien de reconnu), il est montré
//!   dans Réglages comme « à configurer ». Un appareil USB à plusieurs ports (Septentrio) ne donne
//!   qu'une chaîne. `[station] auto_receivers = false` garde la détection et retire l'ajout.

use crate::sync::Recover;
use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};
use std::sync::{LazyLock, Mutex};
use std::time::Duration;

use serde::Serialize;
use serde_json::{json, Value};

use crate::config::{Config, Input, Output};
use crate::setup::{sniff, Sniff};
use crate::Edition;

const SCAN_EVERY: Duration = Duration::from_secs(3);
const SETTLE: Duration = Duration::from_millis(1500);
const LISTEN: Duration = Duration::from_millis(2500);
/// Vitesses essayées sur un adaptateur série (FTDI, CP210x, CH340) ; un port USB natif
/// (u-blox, Septentrio, `ttyACM`) n'en a pas besoin.
pub const BAUDS: [u32; 7] = [115_200, 460_800, 921_600, 230_400, 38_400, 57_600, 9_600];

/// Dossier des noms stables (`STATION_SERIAL_BY_ID` pour les essais).
pub fn by_id_dir() -> PathBuf {
    std::env::var_os("STATION_SERIAL_BY_ID")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("/dev/serial/by-id"))
}

#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct Detected {
    pub path: String,
    pub label: String,
    pub at_utc: String,
    /// `probing`, `added`, `to_configure`, `not_gnss`, `same_device`, `error`.
    pub state: &'static str,
    pub format: Option<&'static str>,
    pub baud: Option<u32>,
    pub observations: bool,
    pub model: Option<String>,
    pub chain: Option<String>,
    pub message: String,
}

pub static DETECTED: LazyLock<Mutex<BTreeMap<String, Detected>>> =
    LazyLock::new(|| Mutex::new(BTreeMap::new()));

/// Ce qu'a vu la détection (pour la page Réglages).
pub fn detected() -> Value {
    let d = DETECTED.recover();
    json!(d.values().collect::<Vec<_>>())
}

/// Ports série déjà pris par la configuration (entrées et sorties série), chemins résolus.
pub fn known_devices(cfg: &Config) -> BTreeSet<PathBuf> {
    let mut v = BTreeSet::new();
    let mut add = |d: &str| {
        let p = PathBuf::from(d);
        v.insert(std::fs::canonicalize(&p).unwrap_or(p.clone()));
        v.insert(p);
    };
    for p in &cfg.pipelines {
        for i in &p.inputs {
            if let Input::Serial { device, .. } = i {
                add(device);
            }
        }
        for o in &p.outputs {
            if let Output::Serial { device, .. } = o {
                add(device);
            }
        }
    }
    v
}

/// Appareil physique d'un nom stable : tout ce qui précède `-ifNN` (un récepteur USB à plusieurs
/// ports n'est qu'un appareil).
pub fn device_key(label: &str) -> String {
    match label.rfind("-if") {
        Some(i) => label[..i].to_string(),
        None => label.to_string(),
    }
}

/// Marque ou adaptateur d'après le nom stable.
pub fn model_hint(label: &str) -> Option<String> {
    let l = label.to_ascii_lowercase();
    let m = if l.contains("u-blox") || l.contains("ublox") {
        "u-blox"
    } else if l.contains("septentrio") {
        "Septentrio"
    } else if l.contains("unicore") || l.contains("um980") || l.contains("um982") {
        "Unicore"
    } else if l.contains("trimble") {
        "Trimble"
    } else if l.contains("ftdi") {
        "adaptateur série FTDI"
    } else if l.contains("cp210") || l.contains("silicon_labs") {
        "adaptateur série CP210x"
    } else if l.contains("1a86") || l.contains("ch340") || l.contains("ch34") {
        "adaptateur série CH340"
    } else if l.contains("prolific") || l.contains("pl2303") {
        "adaptateur série PL2303"
    } else {
        return None;
    };
    Some(m.to_string())
}

/// Port USB natif : la vitesse ne compte pas, un seul essai.
pub fn native_usb(label: &str, target: Option<&Path>) -> bool {
    let l = label.to_ascii_lowercase();
    l.contains("u-blox")
        || l.contains("septentrio")
        || target.is_some_and(|t| t.to_string_lossy().contains("ttyACM"))
}

/// Format reconnu et utilisabilité : des observations sont nécessaires pour une base.
pub fn classify(s: &Sniff) -> (Option<&'static str>, bool) {
    if s.rtcm_frames > 0 && s.has_observations {
        (Some("rtcm"), true)
    } else if s.ubx_rawx > 0 {
        (Some("ubx"), true)
    } else if s.sbf_meas > 0 {
        (Some("sbf"), true)
    } else if s.rtcm_frames > 0 {
        (Some("rtcm"), false)
    } else if s.ubx_frames > 0 {
        (Some("ubx"), false)
    } else if s.sbf_blocks > 0 {
        (Some("sbf"), false)
    } else if s.nmea_sentences > 0 {
        (Some("nmea"), false)
    } else {
        (None, false)
    }
}

/// Identifiant de chaîne lisible et libre : `ublox`, `septentrio`, `unicore`, sinon `rx-<n° de
/// série>` ; suffixe 2, 3… s'il est pris.
pub fn chain_id(label: &str, existing: &[String]) -> String {
    let base = match model_hint(label).as_deref() {
        Some("u-blox") => "ublox".to_string(),
        Some("Septentrio") => "septentrio".to_string(),
        Some("Unicore") => "unicore".to_string(),
        Some("Trimble") => "trimble".to_string(),
        _ => {
            // usb-FTDI_FT230X_Basic_UART_FX000001-if00-port0 → fx000001
            let k = device_key(label);
            let serial: String = k
                .rsplit('_')
                .next()
                .unwrap_or("")
                .chars()
                .filter(|c| c.is_ascii_alphanumeric())
                .take(12)
                .collect::<String>()
                .to_ascii_lowercase();
            if serial.is_empty() {
                "recepteur".into()
            } else {
                format!("rx-{serial}")
            }
        }
    };
    if !existing.contains(&base) {
        return base;
    }
    (2..)
        .map(|n| format!("{base}{n}"))
        .find(|c| !existing.iter().any(|e| e == c))
        .expect("suite infinie : un nom libre existe")
}

/// Écoute un port sans rien y écrire : quelques secondes par vitesse, jusqu'à reconnaître un
/// format. Rend ce qui a été vu et la vitesse retenue.
pub async fn probe(path: &Path, bauds: &[u32]) -> anyhow::Result<(Sniff, Option<u32>)> {
    use tokio::io::AsyncReadExt;
    use tokio_serial::SerialPortBuilderExt;
    let mut last = Sniff::default();
    for &b in bauds {
        let mut port = match tokio_serial::new(path.to_string_lossy(), b).open_native_async() {
            Ok(p) => p,
            Err(e) => anyhow::bail!("ouverture de {} : {e}", path.display()),
        };
        let mut buf = Vec::with_capacity(16 * 1024);
        let mut chunk = [0u8; 4096];
        let deadline = tokio::time::Instant::now() + LISTEN;
        while buf.len() < 12 * 1024 {
            let left = deadline.saturating_duration_since(tokio::time::Instant::now());
            if left.is_zero() {
                break;
            }
            match tokio::time::timeout(left, port.read(&mut chunk)).await {
                Ok(Ok(0)) | Err(_) => break,
                Ok(Ok(n)) => buf.extend_from_slice(&chunk[..n]),
                Ok(Err(e)) => anyhow::bail!("lecture de {} : {e}", path.display()),
            }
        }
        drop(port);
        let s = sniff(&buf);
        if classify(&s).0.is_some() {
            return Ok((s, Some(b)));
        }
        last = s;
    }
    Ok((last, None))
}

fn now_utc() -> String {
    horodate::Horodate::now().to_rfc3339_secs()
}

fn set(d: Detected) {
    DETECTED.recover().insert(d.path.clone(), d);
}

/// Entrées présentes dans le dossier des noms stables : (chemin, nom, cible).
pub fn present() -> Vec<(PathBuf, String, Option<PathBuf>)> {
    present_in(&by_id_dir())
}

/// Comme [`present`], dans un dossier donné.
pub fn present_in(dir: &Path) -> Vec<(PathBuf, String, Option<PathBuf>)> {
    let Ok(rd) = std::fs::read_dir(dir) else {
        return Vec::new();
    };
    let mut v: Vec<_> = rd
        .flatten()
        .map(|e| {
            let p = e.path();
            let t = std::fs::canonicalize(&p).ok();
            (p, e.file_name().to_string_lossy().into_owned(), t)
        })
        .collect();
    v.sort();
    v
}

/// Un passage : nouveaux périphériques écoutés, chaîne ajoutée si c'est un récepteur GNSS
/// utilisable. Rend `true` si la configuration a été réécrite (la station doit redémarrer).
pub async fn scan_once(config_path: &Path, edition: Edition, auto: bool) -> bool {
    let entries = present();
    // Périphériques retirés : oubliés (rebranchés, ils seront de nouveau écoutés).
    {
        let paths: BTreeSet<String> = entries.iter().map(|e| e.0.display().to_string()).collect();
        DETECTED.recover().retain(|k, _| paths.contains(k));
    }
    let Ok(cfg) = Config::load(config_path) else {
        return false;
    };
    let known = known_devices(&cfg);
    // Appareils déjà servis par une chaîne (un de leurs ports est dans la configuration).
    let known_keys: BTreeSet<String> = entries
        .iter()
        .filter(|(p, _, t)| known.contains(p) || t.as_ref().is_some_and(|t| known.contains(t)))
        .map(|(_, l, _)| device_key(l))
        .collect();
    for (path, label, target) in entries {
        let key = path.display().to_string();
        if known.contains(&path) || target.as_ref().is_some_and(|t| known.contains(t)) {
            continue;
        }
        if DETECTED.recover().contains_key(&key) {
            continue;
        }
        let model = model_hint(&label);
        let mut d = Detected {
            path: key.clone(),
            label: label.clone(),
            at_utc: now_utc(),
            state: "probing",
            format: None,
            baud: None,
            observations: false,
            model: model.clone(),
            chain: None,
            message: "écoute en cours (rien n'est envoyé au périphérique)".into(),
        };
        if known_keys.contains(&device_key(&label)) {
            d.state = "same_device";
            d.message = "autre port d'un récepteur déjà en service".into();
            set(d);
            continue;
        }
        set(d.clone());
        tracing::info!("[branchement] nouveau périphérique {label} : écoute");
        tokio::time::sleep(SETTLE).await;
        let bauds: Vec<u32> = if native_usb(&label, target.as_deref()) {
            vec![BAUDS[0]]
        } else {
            BAUDS.to_vec()
        };
        let (s, baud) = match probe(&path, &bauds).await {
            Ok(r) => r,
            Err(e) => {
                d.state = "error";
                d.message = format!("{e:#}");
                set(d);
                continue;
            }
        };
        let (format, usable) = classify(&s);
        d.format = format;
        d.baud = baud;
        d.observations = usable;
        if !usable {
            d.state = if format.is_some() {
                "to_configure"
            } else {
                "not_gnss"
            };
            d.message = match format {
                Some("nmea") => "récepteur GNSS qui n'émet que du NMEA : Système › Récepteur, « Configurer mon récepteur » (sortie RTCM ou brute)".into(),
                Some(f) => format!("récepteur GNSS ({f}) sans observations : Système › Récepteur, « Configurer mon récepteur »"),
                None => "aucune donnée GNSS reconnue (autre appareil, ou récepteur muet à configurer)".into(),
            };
            tracing::info!("[branchement] {label} : {}", d.message);
            set(d);
            continue;
        }
        let ids: Vec<String> = cfg.pipelines.iter().map(|p| p.id.clone()).collect();
        let id = chain_id(&label, &ids);
        if !auto {
            d.state = "to_configure";
            d.chain = Some(id);
            d.message = format!(
                "récepteur GNSS ({}) détecté ; ajout automatique désactivé : Réglages, « Ajouter un récepteur »",
                format.unwrap_or("?")
            );
            set(d);
            continue;
        }
        if !crate::settings::begin_write() {
            // Un réglage est en cours d'écriture : on réessaiera au prochain passage.
            DETECTED.recover().remove(&key);
            continue;
        }
        let change = crate::settings::Change::ReceiverAdd {
            id: Some(id.clone()),
            input: crate::setup::SetupInput::Serial {
                device: key.clone(),
                baud,
            },
            station_id: None,
            antenna: None,
        };
        match crate::settings::rewrite(config_path, edition, &change) {
            Ok(w) => {
                let base = config_path
                    .parent()
                    .map(Path::to_path_buf)
                    .unwrap_or_default();
                let what = format!(
                    "récepteur branché détecté ({}{}, {}) : {}",
                    model
                        .as_deref()
                        .map(|m| format!("{m}, "))
                        .unwrap_or_default(),
                    format.unwrap_or("?").to_uppercase(),
                    baud.map(|b| format!("{b} bauds")).unwrap_or_default(),
                    w.what
                );
                crate::settings::journal(&base, &what, &w.backup);
                tracing::warn!("[branchement] {what} ; relance de la station");
                crate::notify::publish(
                    "receiver_added",
                    &format!("hotplug:{id}"),
                    "info",
                    format!(
                        "nouveau récepteur branché, chaîne « {id} » ajoutée ; la station redémarre"
                    ),
                );
                d.state = "added";
                d.chain = Some(id);
                d.message = what;
                set(d);
                return true;
            }
            Err(e) => {
                crate::settings::cancel_write();
                d.state = "error";
                d.message = format!("ajout refusé : {e:#}");
                tracing::warn!("[branchement] {label} : {}", d.message);
                set(d);
            }
        }
    }
    false
}

/// Tâche de détection (mode station seulement, pas pendant l'assistant d'installation).
pub async fn run(config_path: PathBuf, edition: Edition, auto: bool) {
    // Laisser les chaînes ouvrir leurs ports d'abord.
    tokio::time::sleep(Duration::from_secs(5)).await;
    loop {
        if scan_once(&config_path, edition, auto).await {
            tokio::time::sleep(Duration::from_secs(2)).await;
            crate::lifecycle::exit(
                crate::correction::EXIT_RESTART,
                "récepteur branché ajouté à la configuration",
            );
        }
        tokio::time::sleep(SCAN_EVERY).await;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn noms_modeles_et_identifiants() {
        let ftdi = "usb-FTDI_FT230X_Basic_UART_FX000001-if00-port0";
        assert_eq!(device_key(ftdi), "usb-FTDI_FT230X_Basic_UART_FX000001");
        assert_eq!(model_hint(ftdi).as_deref(), Some("adaptateur série FTDI"));
        assert_eq!(chain_id(ftdi, &[]), "rx-fx000001");
        let ub = "usb-u-blox_AG_-_www.u-blox.com_u-blox_GNSS_receiver-if00";
        assert_eq!(chain_id(ub, &["ublox".into()]), "ublox2");
        assert!(native_usb(ub, None));
        assert!(!native_usb(ftdi, Some(Path::new("/dev/ttyUSB0"))));
        let s1 = "usb-Septentrio_Septentrio_USB_Device_3000001-if00";
        let s2 = "usb-Septentrio_Septentrio_USB_Device_3000001-if02";
        assert_eq!(device_key(s1), device_key(s2), "un seul appareil");
    }

    #[test]
    fn formats_reconnus() {
        let mut s = Sniff {
            nmea_sentences: 5,
            ..Default::default()
        };
        assert_eq!(classify(&s), (Some("nmea"), false));
        s.rtcm_frames = 10;
        assert_eq!(
            classify(&s),
            (Some("rtcm"), false),
            "RTCM sans observations"
        );
        s.has_observations = true;
        assert_eq!(classify(&s), (Some("rtcm"), true));
        let u = Sniff {
            ubx_frames: 4,
            ubx_rawx: 2,
            ..Default::default()
        };
        assert_eq!(classify(&u), (Some("ubx"), true));
        assert_eq!(classify(&Sniff::default()), (None, false));
    }

    /// De bout en bout sur un pseudo-terminal : un « récepteur » RTCM branché dans un dossier
    /// de noms stables est écouté (rien n'y est écrit), reconnu, et sa chaîne ajoutée à
    /// station.toml ; un second passage ne le rajoute pas ; un NMEA seul reste « à configurer ».
    #[cfg(unix)]
    #[tokio::test]
    async fn branchement_d_un_recepteur_rtcm() {
        use std::os::fd::FromRawFd;
        use std::os::unix::fs::symlink;
        let d = tempfile::tempdir().unwrap();
        let byid = d.path().join("by-id");
        std::fs::create_dir_all(&byid).unwrap();
        std::env::set_var("STATION_SERIAL_BY_ID", &byid);
        let cfgp = d.path().join("station.toml");
        std::fs::write(
            &cfgp,
            "[station]\nname = \"essai\"\n[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:9\"\n",
        )
        .unwrap();
        // Pseudo-terminal : côté maître, le « récepteur » ; côté esclave, le port.
        let (mut m, mut s) = (0, 0);
        let mut name = [0 as libc::c_char; 128];
        unsafe {
            assert_eq!(
                libc::openpty(
                    &mut m,
                    &mut s,
                    name.as_mut_ptr(),
                    // `null_mut` : macOS attend `*mut` (Linux `*const`, où `*mut` se convertit).
                    std::ptr::null_mut(),
                    std::ptr::null_mut()
                ),
                0
            );
        }
        let slave = unsafe { std::ffi::CStr::from_ptr(name.as_ptr()) }
            .to_string_lossy()
            .into_owned();
        symlink(
            &slave,
            byid.join("usb-FTDI_FT230X_Basic_UART_ESSAI42-if00-port0"),
        )
        .unwrap();
        // Trames RTCM valides (CRC) de type 1077 (MSM7 GPS) : la reconnaissance se fonde sur le
        // type des messages, pas sur leur contenu.
        let mut msm = vec![0u8; 24];
        msm[0] = 0x43;
        msm[1] = 0x50;
        let mut frames = Vec::new();
        for _ in 0..5 {
            frames.extend(gnss_codec::encode_frame(&msm));
        }
        let mut master = unsafe { std::fs::File::from_raw_fd(m) };
        let stop = std::sync::Arc::new(std::sync::atomic::AtomicBool::new(false));
        let st2 = stop.clone();
        let writer = std::thread::spawn(move || {
            use std::io::Write;
            while !st2.load(std::sync::atomic::Ordering::SeqCst) {
                let _ = master.write_all(&frames);
                std::thread::sleep(Duration::from_millis(100));
            }
        });
        let added = scan_once(&cfgp, Edition::Station, true).await;
        stop.store(true, std::sync::atomic::Ordering::SeqCst);
        writer.join().unwrap();
        crate::settings::cancel_write();
        assert!(added, "{:?}", detected());
        let cfg = Config::load(&cfgp).unwrap();
        let p = cfg
            .pipelines
            .iter()
            .find(|p| p.id == "rx-essai42")
            .expect("chaîne ajoutée");
        assert!(
            matches!(&p.inputs[0], Input::Serial { device, baud: 115_200, .. } if device.ends_with("ESSAI42-if00-port0"))
        );
        let j = std::fs::read_to_string(d.path().join("reglages.jsonl")).unwrap();
        assert!(j.contains("récepteur branché détecté"), "{j}");
        // Déjà dans la configuration : plus rien à faire.
        assert!(!scan_once(&cfgp, Edition::Station, true).await);
        unsafe {
            libc::close(s);
        }
        std::env::remove_var("STATION_SERIAL_BY_ID");
        DETECTED.lock().unwrap().clear();
    }
}

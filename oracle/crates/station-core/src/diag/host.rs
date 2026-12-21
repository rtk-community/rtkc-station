//! Diagnostic du micro-ordinateur : alimentation, température, mémoire, disques (carte SD, SSD
//! USB), appareils USB, journal du noyau, démarrages. Tout est lu sans privilège (/sys, /proc,
//! journal si le compte du service est dans le groupe `systemd-journal`) ; ce qui manque est dit.

use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};
use serde_json::{json, Value};

use super::kernel::{Cat, CatSummary};
use super::Check;

// ---------------------------------------------------------------------------------------------
// Appareils USB

#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct UsbDevice {
    /// Port (`1-1.2`).
    pub port: String,
    pub id: String,
    pub name: String,
    /// `hub`, `disque`, `série`, `autre`.
    pub kind: &'static str,
    pub speed_mbps: Option<u32>,
    /// Pilotes des interfaces (`uas`, `usb-storage`, `cdc_acm`, `ftdi_sio`…).
    pub drivers: Vec<String>,
    /// Disques créés pour cet appareil (`sda`).
    pub disks: Vec<String>,
    pub max_power_ma: Option<u32>,
}

fn rd(p: &Path) -> String {
    std::fs::read_to_string(p)
        .map(|s| s.trim().to_string())
        .unwrap_or_default()
}

/// Appareils USB lus dans `<sys>/bus/usb/devices` (sans numéro de série) ; les disques sont
/// rattachés par le chemin de `<sys>/block/*`.
pub fn usb_devices(sys: &Path) -> Vec<UsbDevice> {
    let Ok(rd_dir) = std::fs::read_dir(sys.join("bus/usb/devices")) else {
        return vec![];
    };
    let blocks: Vec<(String, PathBuf)> = std::fs::read_dir(sys.join("block"))
        .into_iter()
        .flatten()
        .flatten()
        .filter_map(|e| {
            let n = e.file_name().to_string_lossy().to_string();
            Some((n, std::fs::canonicalize(e.path()).ok()?))
        })
        .collect();
    let mut out = Vec::new();
    for e in rd_dir.flatten().take(128) {
        let port = e.file_name().to_string_lossy().to_string();
        if port.contains(':') || port.starts_with("usb") {
            continue;
        }
        let dir = std::fs::canonicalize(e.path()).unwrap_or(e.path());
        let mut drivers = Vec::new();
        let mut classes = Vec::new();
        for i in std::fs::read_dir(&dir).into_iter().flatten().flatten() {
            let n = i.file_name().to_string_lossy().to_string();
            if !n.starts_with(&format!("{port}:")) {
                continue;
            }
            classes.push(rd(&i.path().join("bInterfaceClass")));
            if let Some(d) = std::fs::read_link(i.path().join("driver"))
                .ok()
                .and_then(|l| l.file_name().map(|x| x.to_string_lossy().to_string()))
            {
                if !drivers.contains(&d) {
                    drivers.push(d);
                }
            }
        }
        let dev_class = rd(&dir.join("bDeviceClass"));
        let disks: Vec<String> = blocks
            .iter()
            .filter(|(_, p)| p.starts_with(&dir))
            .map(|(n, _)| n.clone())
            .collect();
        let has = |d: &str| drivers.iter().any(|x| x == d);
        let kind = if dev_class == "09" {
            "hub"
        } else if classes.iter().any(|c| c == "08") || has("uas") || has("usb-storage") {
            "disque"
        } else if [
            "cdc_acm",
            "ftdi_sio",
            "cp210x",
            "ch341",
            "pl2303",
            "usbserial_generic",
            "option",
        ]
        .iter()
        .any(|d| has(d))
        {
            "série"
        } else {
            "autre"
        };
        let name = format!(
            "{} {}",
            rd(&dir.join("manufacturer")),
            rd(&dir.join("product"))
        )
        .trim()
        .to_string();
        out.push(UsbDevice {
            port,
            id: format!(
                "{}:{}",
                rd(&dir.join("idVendor")),
                rd(&dir.join("idProduct"))
            ),
            name,
            kind,
            speed_mbps: rd(&dir.join("speed")).parse::<f64>().ok().map(|s| s as u32),
            drivers,
            disks,
            max_power_ma: rd(&dir.join("bMaxPower"))
                .trim_end_matches("mA")
                .parse()
                .ok(),
        });
    }
    out.sort_by(|a, b| a.port.cmp(&b.port));
    out
}

// ---------------------------------------------------------------------------------------------
// Montages

#[derive(Debug, Clone, PartialEq)]
pub struct Mount {
    pub dev: String,
    pub mount: String,
    pub fstype: String,
    pub source: String,
    /// Écriture permise pour ce processus (options du montage vu par le service).
    pub rw_here: bool,
    /// Écriture permise par le système de fichiers lui-même (options du superbloc).
    pub rw_super: bool,
}

/// `/proc/self/mountinfo` : `id parent maj:min racine point options … - type source superopts`.
pub fn parse_mountinfo(s: &str) -> Vec<Mount> {
    s.lines()
        .filter_map(|l| {
            let (a, b) = l.split_once(" - ")?;
            let f: Vec<&str> = a.split_whitespace().collect();
            let g: Vec<&str> = b.split_whitespace().collect();
            if f.len() < 6 || g.len() < 3 {
                return None;
            }
            let ro = |o: &str| o.split(',').any(|x| x == "ro");
            Some(Mount {
                dev: f[2].to_string(),
                mount: f[4]
                    .replace("\\040", " ")
                    .replace("\\011", "\t")
                    .replace("\\134", "\\"),
                fstype: g[0].to_string(),
                source: g[1].to_string(),
                rw_here: !ro(f[5]),
                rw_super: !ro(g[2]),
            })
        })
        .collect()
}

/// Systèmes de fichiers de disques en lecture seule au niveau du superbloc (le noyau les y a
/// repassés après des erreurs) : seulement la racine et les disques qui portent des données de
/// la station, car d'autres montages peuvent être en lecture seule à dessein.
pub fn readonly_disks<'a>(mounts: &'a [Mount], data: &[PathBuf]) -> Vec<&'a Mount> {
    let deepest = |p: &PathBuf| {
        mounts
            .iter()
            .filter(|m| p.starts_with(&m.mount))
            .max_by_key(|m| m.mount.len())
            .map(|m| m.mount.clone())
    };
    let wanted: Vec<String> = data.iter().filter_map(deepest).collect();
    mounts
        .iter()
        .filter(|m| {
            m.source.starts_with("/dev/")
                && !m.rw_super
                && matches!(
                    m.fstype.as_str(),
                    "ext4" | "ext3" | "ext2" | "btrfs" | "xfs" | "f2fs"
                )
                && (m.mount == "/" || wanted.contains(&m.mount))
        })
        .collect()
}

// ---------------------------------------------------------------------------------------------
// Disques : SSD présent mais pas utilisé, disques non montés

/// Un dossier de données de la station, tel que déclaré (`relative` : chemin relatif à
/// /etc/rtkc-station).
#[derive(Debug, Clone)]
pub struct DataPath {
    pub label: &'static str,
    pub path: PathBuf,
    pub relative: bool,
    /// Chemin absolu (relatif : rapporté au dossier de la configuration).
    pub abs: PathBuf,
}

/// Nom français d'un dossier de données (`recordings` → « enregistrements »).
pub fn fr_label(l: &str) -> &str {
    match l {
        "configuration" => "configuration",
        "state" => "état",
        "recordings" => "enregistrements",
        "archives" => "archives RINEX",
        x => x,
    }
}

/// Disque enrichi : transport USB et modèle.
fn disk_extra(sys: &Path, device: &str) -> (bool, String) {
    let name = device.trim_start_matches("/dev/");
    let p = sys.join("block").join(name);
    let usb = std::fs::canonicalize(&p)
        .map(|c| c.to_string_lossy().contains("/usb"))
        .unwrap_or(false);
    let model = format!(
        "{} {}",
        rd(&p.join("device/vendor")),
        rd(&p.join("device/model"))
    )
    .trim()
    .to_string();
    (usb, model)
}

/// Propriétaire et droits d'un dossier (`basegnss`, `0750`), et si ce processus peut y écrire.
#[cfg(unix)]
fn owner_and_access(p: &Path) -> Option<(String, String, bool)> {
    use std::os::unix::ffi::OsStrExt;
    use std::os::unix::fs::MetadataExt;
    let m = std::fs::metadata(p).ok()?;
    let uid = m.uid();
    let name = std::fs::read_to_string("/etc/passwd")
        .ok()
        .and_then(|s| {
            s.lines().find_map(|l| {
                let f: Vec<&str> = l.split(':').collect();
                (f.len() > 2 && f[2] == uid.to_string()).then(|| f[0].to_string())
            })
        })
        .unwrap_or_else(|| format!("uid {uid}"));
    let c = std::ffi::CString::new(p.as_os_str().as_bytes()).ok()?;
    // SAFETY : chemin terminé par NUL ; `access` ne modifie rien.
    let w = unsafe { libc::access(c.as_ptr(), libc::W_OK) } == 0;
    Some((name, format!("{:04o}", m.mode() & 0o7777), w))
}

#[cfg(not(unix))]
fn owner_and_access(_: &Path) -> Option<(String, String, bool)> {
    None
}

/// Constats sur les disques à partir de l'inventaire (`storage_inventory::collect`).
pub fn storage_checks(
    inv: &Value,
    mounts: &[Mount],
    usb: &[UsbDevice],
    data: &[DataPath],
    sys: &Path,
    kernel: &[CatSummary],
) -> (Vec<Check>, Vec<Value>) {
    let mut checks = Vec::new();
    let mut disks_out = Vec::new();
    let disks = inv["disks"].as_array().cloned().unwrap_or_default();
    let placements = inv["placements"].as_array().cloned().unwrap_or_default();
    let mut on_sd: Vec<&str> = placements
        .iter()
        .filter(|p| matches!(p["kind"].as_str(), Some("SD") | Some("eMMC")))
        .filter_map(|p| p["data"].as_str())
        .map(fr_label)
        .collect();
    on_sd.dedup();
    let used_devices: Vec<&str> = placements
        .iter()
        .filter_map(|p| p["device"].as_str())
        .collect();
    let mut unmounted = Vec::new();
    for d in &disks {
        let dev = d["device"].as_str().unwrap_or("");
        let kind = d["kind"].as_str().unwrap_or("unknown");
        let (is_usb, model) = disk_extra(sys, dev);
        let vols = d["volumes"].as_array().cloned().unwrap_or_default();
        disks_out.push(json!({
            "device": dev, "kind": kind, "usb": is_usb, "model": model,
            "size_bytes": d["size_bytes"], "smart": d["smart"], "volumes": vols,
        }));
        let size = d["size_bytes"].as_u64().unwrap_or(0);
        if size == 0 || matches!(kind, "SD" | "eMMC") {
            continue;
        }
        let label = if model.is_empty() {
            dev.to_string()
        } else {
            format!("{dev} ({model})")
        };
        if vols.is_empty() {
            unmounted.push(label);
            continue;
        }
        // Disque monté que la station n'utilise pas, alors que ses données sont sur la carte SD.
        if used_devices.contains(&dev) || on_sd.is_empty() {
            continue;
        }
        for v in &vols {
            let mp = v["mount"].as_str().unwrap_or("");
            if mp == "/" || mp.starts_with("/boot") {
                continue;
            }
            let mut why = Vec::new();
            if let Some(m) = mounts.iter().find(|m| m.mount == mp) {
                if m.rw_super && !m.rw_here {
                    why.push(format!("{mp} est en lecture seule pour la Station : le service n'a le droit d'écrire que dans /etc/rtkc-station et /var/lib/rtkc-station (ReadWritePaths du service systemd)"));
                }
            }
            if let Some((owner, mode, w)) = owner_and_access(Path::new(mp)) {
                if !w {
                    why.push(format!("{mp} appartient au compte « {owner} » (droits {mode}) : le compte rtkc ne peut pas y écrire"));
                }
            }
            for p in data.iter().filter(|p| p.relative) {
                why.push(format!(
                    "le dossier « {} » ({}) est un chemin relatif : il est placé sous /etc/rtkc-station, donc sur la carte SD",
                    p.path.display(),
                    fr_label(p.label)
                ));
            }
            checks.push(Check {
                key: format!("ssd_unused:{dev}"),
                title: "Disque supplémentaire non utilisé par la Station".into(),
                level: "warning",
                detail: format!(
                    "{label} détecté et monté sur {mp}, non utilisé par la Station : {} sur la carte SD",
                    on_sd.join(", ")
                ),
                since_ms: None,
                cause: Some(if why.is_empty() {
                    "les dossiers de la Station ne pointent pas vers ce disque".into()
                } else {
                    why.join(" ; ")
                }),
                check: vec![
                    "Système › Disques et données › Déplacement SSD : copie vérifiée puis bascule (demande le contrôleur de stockage)".into(),
                    format!("Sinon, à la main : un dossier sur {mp} appartenant à rtkc, ajouté à ReadWritePaths du service, puis un chemin absolu dans Réglages › Enregistrements"),
                ],
                source: None,
            });
        }
    }
    // Disque USB vu sur l'USB mais aucun disque créé : l'adaptateur n'est pas pris en charge.
    for u in usb
        .iter()
        .filter(|u| u.kind == "disque" && u.disks.is_empty())
    {
        checks.push(Check {
            key: format!("usb_disk_missing:{}", u.port),
            title: "Disque USB vu mais non reconnu".into(),
            level: "critical",
            detail: format!(
                "{} ({}, port {}, pilote {}) branché, mais aucun disque n'a été créé",
                if u.name.is_empty() { "appareil de stockage" } else { &u.name },
                u.id,
                u.port,
                if u.drivers.is_empty() { "aucun".into() } else { u.drivers.join(", ") }
            ),
            since_ms: None,
            cause: Some("adaptateur USB-SATA mal pris en charge par le pilote UAS (JMicron, ASMedia, Realtek), alimentation insuffisante du disque (Pi 5 : 600 mA par défaut sur l'USB), câble ou hub".into()),
            check: vec![
                "Journaux › Noyau : chercher les lignes « uas », « reset », « error -71 »".into(),
                format!("Essayer sans UAS : ajouter usb-storage.quirks={}:u à /boot/firmware/cmdline.txt, puis redémarrer", u.id),
                "Brancher le disque sur un hub USB alimenté ou une alimentation officielle 5 V 5 A (Pi 5)".into(),
            ],
            source: None,
        });
    }
    if !unmounted.is_empty() {
        checks.push(Check {
            key: "disk_unmounted".into(),
            title: "Disque détecté mais non monté".into(),
            level: "warning",
            detail: format!("{} : vu par le système, sans point de montage", unmounted.join(", ")),
            since_ms: None,
            cause: Some("aucune ligne dans /etc/fstab, système de fichiers non reconnu ou disque non formaté".into()),
            check: vec![
                "Sur la machine : lsblk -f pour voir le système de fichiers".into(),
                "Ajouter le montage dans /etc/fstab (avec nofail) ou utiliser Déplacement SSD".into(),
            ],
            source: None,
        });
    }
    // Systèmes de fichiers en lecture seule (erreurs) et erreurs du noyau sur les disques.
    let abs: Vec<PathBuf> = data.iter().map(|d| d.abs.clone()).collect();
    let ro = readonly_disks(mounts, &abs);
    let kerr: Vec<&CatSummary> = kernel
        .iter()
        .filter(|k| {
            matches!(
                k.cat,
                Cat::Ext4 | Cat::DiskIo | Cat::Mmc | Cat::ReadOnly | Cat::Uas
            )
        })
        .collect();
    let mut c = Check::new("disk_health", "Santé des disques (carte SD, eMMC, SSD)");
    if !ro.is_empty() {
        c.level = "critical";
        c.detail = format!(
            "passé en lecture seule par le noyau : {}",
            ro.iter()
                .map(|m| format!("{} ({})", m.mount, m.source))
                .collect::<Vec<_>>()
                .join(", ")
        );
    } else if !kerr.is_empty() {
        c.level = if kerr.iter().any(|k| k.level == "critical") {
            "critical"
        } else {
            "warning"
        };
        c.detail = kerr
            .iter()
            .map(|k| format!("{} : {} ligne(s)", k.label, k.count))
            .collect::<Vec<_>>()
            .join(" ; ");
    } else {
        c.level = "ok";
        c.detail = "aucune erreur de disque dans le journal du noyau depuis le démarrage".into();
    }
    if c.level != "ok" {
        c.cause = Some("carte SD usée ou contrefaite, coupure de courant pendant une écriture, adaptateur USB-SATA ou câble défaillant".into());
        c.check = vec![
            "Journaux › Noyau : lignes d'erreur de disque".into(),
            "Sauvegarder la configuration (Réglages › Sauvegarde) et prévoir une carte SD neuve de marque".into(),
            "Préférer un SSD pour les enregistrements".into(),
        ];
    }
    checks.insert(0, c);
    (checks, disks_out)
}

// ---------------------------------------------------------------------------------------------
// Alimentation

/// Ce que l'on sait de l'alimentation.
#[derive(Debug, Clone, Default, Serialize)]
pub struct Power {
    pub throttled: Option<u32>,
    pub flags: Vec<&'static str>,
    /// Alarme de sous-tension du capteur `rpi_volt`.
    pub rpi_volt_alarm: Option<bool>,
    /// Sous-tensions annoncées par le noyau depuis le démarrage.
    pub kernel_undervoltage: Option<usize>,
    pub kernel_last_ms: Option<i64>,
}

pub fn power_check(p: &Power, is_pi: bool, now: i64) -> Check {
    let mut c = Check::new("power", "Alimentation");
    let advice = || {
        vec![
            "Alimentation officielle : 5,1 V 3 A (Pi 4), 5 V 5 A (Pi 5), câble court".into(),
            "Récepteurs et disques sur un hub USB alimenté".into(),
        ]
    };
    let cause = "bloc d'alimentation trop faible ou câble trop fin/long, trop d'appareils alimentés par l'USB du micro-ordinateur (récepteurs, SSD)";
    let kernel_recent = p.kernel_last_ms.is_some_and(|t| now - t < 3_600_000);
    if p.flags.contains(&"under_voltage") || p.rpi_volt_alarm == Some(true) {
        c.level = "critical";
        c.detail = "sous-tension en ce moment".into();
    } else if p.kernel_undervoltage.unwrap_or(0) > 0 || p.flags.contains(&"under_voltage_occurred")
    {
        c.level = if kernel_recent { "critical" } else { "warning" };
        c.detail = match p.kernel_undervoltage {
            Some(n) if n > 0 => {
                format!("{n} sous-tension(s) depuis le démarrage (journal du noyau)")
            }
            _ => "une sous-tension a eu lieu depuis le démarrage".into(),
        };
    } else if p.throttled.is_some() || p.rpi_volt_alarm.is_some() {
        c.level = "ok";
        c.detail = match (p.throttled, p.rpi_volt_alarm) {
            (Some(_), _) => {
                "alimentation correcte (firmware : aucun bridage ni sous-tension)".into()
            }
            _ => "alimentation correcte (alarme de sous-tension du noyau, capteur rpi_volt)".into(),
        };
        if p.flags.iter().any(|f| {
            f.starts_with("throttled") || f.starts_with("freq_capped") || f.starts_with("soft_temp")
        }) {
            c.level = "warning";
            c.detail =
                "processeur bridé ou fréquence plafonnée (température ou alimentation)".into();
        }
    } else if p.kernel_undervoltage == Some(0) {
        c.level = "ok";
        c.detail = "aucune sous-tension dans le journal du noyau depuis le démarrage (pas de capteur lisible)".into();
    } else {
        c.level = "unknown";
        c.detail = if is_pi {
            "non mesurable sous ce système : ni get_throttled du firmware ni capteur rpi_volt lisibles, et journal du noyau inaccessible".into()
        } else {
            "non mesurable sous ce système".into()
        };
        c.check = vec!["Ajouter le compte rtkc au groupe systemd-journal (relancer install.sh) pour lire le journal du noyau".into()];
        return c;
    }
    if c.level != "ok" {
        c.cause = Some(cause.into());
        c.check = advice();
    }
    c
}

// ---------------------------------------------------------------------------------------------
// Démarrages

#[derive(Debug, Clone, Default, Serialize, Deserialize, PartialEq)]
pub struct Boot {
    /// Empreinte de `boot_id` (pas l'identifiant lui-même).
    pub id: String,
    pub started_ms: i64,
    pub last_seen_ms: i64,
    /// Fin du démarrage : `propre`, `brutale`, `inconnue` ; absent pour le démarrage en cours.
    #[serde(default)]
    pub end: Option<String>,
}

/// Fin d'un démarrage d'après les dernières lignes de son journal (`journalctl -b -1 -o cat`).
pub fn boot_end(tail: &str) -> &'static str {
    if tail.trim().is_empty() {
        return "inconnue";
    }
    let l = tail.to_ascii_lowercase();
    let clean = [
        "systemd-shutdown",
        "reached target system reboot",
        "reached target system power off",
        "reached target power-off",
        "reached target reboot",
        "reached target system halt",
        "reboot: restarting system",
        "reboot: power down",
        "journal stopped",
        "shutting down.",
    ];
    if clean.iter().any(|c| l.contains(c)) {
        "propre"
    } else {
        "brutale"
    }
}

/// Note le démarrage en cours ; rend vrai si c'est un nouveau démarrage.
pub fn note_boot(boots: &mut Vec<Boot>, id: &str, started_ms: i64, now: i64) -> bool {
    if let Some(b) = boots.last_mut() {
        if b.id == id {
            b.last_seen_ms = now;
            return false;
        }
    }
    boots.push(Boot {
        id: id.to_string(),
        started_ms,
        last_seen_ms: now,
        end: None,
    });
    if boots.len() > 20 {
        boots.remove(0);
    }
    true
}

pub fn boots_check(boots: &[Boot], uptime_s: Option<u64>, now: i64) -> Check {
    let mut c = Check::new("boots", "Démarrages de la machine");
    let up = uptime_s
        .map(|u| format!("en marche depuis {}", super::dur(u as i64)))
        .unwrap_or_else(|| "durée de marche inconnue".into());
    let recent: Vec<&Boot> = boots
        .iter()
        .rev()
        .skip(1)
        .filter(|b| now - b.last_seen_ms < 7 * 86_400_000)
        .collect();
    let brutal: Vec<&&Boot> = recent
        .iter()
        .filter(|b| b.end.as_deref() == Some("brutale"))
        .collect();
    if !brutal.is_empty() {
        c.level = "warning";
        let last = brutal[0];
        c.detail = format!(
            "{up} ; {} arrêt(s) brutal(aux) sur 7 jours, le dernier vers {}",
            brutal.len(),
            super::utc(last.last_seen_ms)
        );
        c.cause = Some("coupure de courant, sous-tension, blocage de la machine (chien de garde) ou débranchement".into());
        c.check = vec![
            "Alimentation ci-dessus et onduleur éventuel".into(),
            "Journaux › Service : dernières lignes avant l'arrêt".into(),
        ];
    } else {
        c.level = "ok";
        c.detail = if recent.is_empty() {
            up
        } else {
            format!(
                "{up} ; {} redémarrage(s) propre(s) sur 7 jours",
                recent.len()
            )
        };
    }
    c
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mountinfo_et_lecture_seule() {
        let s = "29 1 179:2 / / ro,noatime shared:1 - ext4 /dev/mmcblk0p2 rw,errors=remount-ro\n\
                 40 29 8:1 / /mnt/rtkbase-ssd ro,relatime shared:5 - ext4 /dev/sda1 rw\n\
                 41 29 179:3 / /data rw,relatime shared:6 - ext4 /dev/mmcblk0p3 ro,errors=remount-ro\n\
                 42 29 0:5 / /run rw - tmpfs tmpfs rw";
        let m = parse_mountinfo(s);
        assert_eq!(m.len(), 4);
        assert!(!m[0].rw_here && m[0].rw_super);
        assert_eq!(m[1].mount, "/mnt/rtkbase-ssd");
        let ro = readonly_disks(&m, &[PathBuf::from("/data/enregistrements")]);
        assert_eq!(ro.len(), 1);
        assert_eq!(ro[0].mount, "/data");
        assert!(readonly_disks(&m, &[]).is_empty());
    }

    /// Cas du poste d’essai (11/11) : SSD monté sur /mnt/rtkbase-ssd, lecture seule pour le service, RINEX
    /// en chemin relatif sur la carte SD.
    #[test]
    fn ssd_monte_mais_inutilise() {
        let inv = json!({
            "disks": [
                {"device": "/dev/mmcblk0", "kind": "SD", "size_bytes": 32_000_000_000u64, "volumes": [{"mount": "/"}]},
                {"device": "/dev/sda", "kind": "unknown", "size_bytes": 256_000_000_000u64, "volumes": [{"mount": "/mnt/rtkbase-ssd"}]},
                {"device": "/dev/sdb", "kind": "SSD", "size_bytes": 500_000_000_000u64, "volumes": []}
            ],
            "placements": [
                {"data": "configuration", "device": "/dev/mmcblk0", "kind": "SD"},
                {"data": "archives", "device": "/dev/mmcblk0", "kind": "SD"}
            ]
        });
        let mounts =
            parse_mountinfo("40 29 8:1 / /mnt/rtkbase-ssd ro,relatime - ext4 /dev/sda1 rw");
        let data = vec![DataPath {
            label: "archives",
            path: "enregistrements".into(),
            relative: true,
            abs: "/etc/rtkc-station/enregistrements".into(),
        }];
        let usb = vec![UsbDevice {
            port: "2-1".into(),
            id: "152d:0578".into(),
            name: "JMicron JMS578".into(),
            kind: "disque",
            speed_mbps: Some(5000),
            drivers: vec!["uas".into()],
            disks: vec![],
            max_power_ma: None,
        }];
        let (checks, disks) =
            storage_checks(&inv, &mounts, &usb, &data, Path::new("/nonexistent"), &[]);
        assert_eq!(disks.len(), 3);
        assert_eq!(checks[0].key, "disk_health");
        assert_eq!(checks[0].level, "ok");
        let s = checks
            .iter()
            .find(|c| c.key == "ssd_unused:/dev/sda")
            .expect("SSD inutilisé");
        assert!(s
            .detail
            .contains("monté sur /mnt/rtkbase-ssd, non utilisé par la Station"));
        assert!(s.detail.contains("archives RINEX"));
        let cause = s.cause.as_deref().unwrap();
        assert!(cause.contains("ReadWritePaths"));
        assert!(cause.contains("chemin relatif"));
        assert!(s.check[0].contains("Déplacement SSD"));
        assert!(checks
            .iter()
            .any(|c| c.key == "usb_disk_missing:2-1" && c.level == "critical"));
        assert!(checks
            .iter()
            .any(|c| c.key == "disk_unmounted" && c.detail.contains("/dev/sdb")));
    }

    #[test]
    fn appareils_usb_lus_dans_sys() {
        let d = tempfile::tempdir().unwrap();
        let sys = d.path();
        let dev = sys.join("devices/usb2/2-1");
        std::fs::create_dir_all(dev.join("2-1:1.0")).unwrap();
        std::fs::create_dir_all(sys.join("bus/usb/devices")).unwrap();
        std::fs::create_dir_all(sys.join("block")).unwrap();
        for (f, v) in [
            ("idVendor", "152d"),
            ("idProduct", "0578"),
            ("manufacturer", "JMicron"),
            ("product", "USB to ATA/ATAPI Bridge"),
            ("speed", "5000"),
            ("bDeviceClass", "00"),
            ("bMaxPower", "8mA"),
        ] {
            std::fs::write(dev.join(f), v).unwrap();
        }
        std::fs::write(dev.join("2-1:1.0/bInterfaceClass"), "08").unwrap();
        #[cfg(unix)]
        {
            std::os::unix::fs::symlink(&dev, sys.join("bus/usb/devices/2-1")).unwrap();
            std::os::unix::fs::symlink(sys.join("devices/usb2"), sys.join("bus/usb/devices/usb2"))
                .unwrap();
            let blk = dev.join("2-1:1.0/host0/target0:0:0/0:0:0:0/block/sda");
            std::fs::create_dir_all(&blk).unwrap();
            std::os::unix::fs::symlink(&blk, sys.join("block/sda")).unwrap();
            let v = usb_devices(sys);
            assert_eq!(v.len(), 1);
            assert_eq!(v[0].kind, "disque");
            assert_eq!(v[0].id, "152d:0578");
            assert_eq!(v[0].speed_mbps, Some(5000));
            assert_eq!(v[0].disks, vec!["sda".to_string()]);
            assert_eq!(v[0].max_power_ma, Some(8));
        }
    }

    #[test]
    fn alimentation_mesurable_ou_non() {
        let now = 10_000_000;
        let c = power_check(&Power::default(), true, now);
        assert_eq!(c.level, "unknown");
        assert!(c.detail.starts_with("non mesurable sous ce système"));
        let c = power_check(
            &Power {
                rpi_volt_alarm: Some(false),
                ..Default::default()
            },
            true,
            now,
        );
        assert_eq!(c.level, "ok");
        assert!(c.detail.contains("rpi_volt"));
        let c = power_check(
            &Power {
                kernel_undervoltage: Some(3),
                kernel_last_ms: Some(now - 1000),
                ..Default::default()
            },
            true,
            now,
        );
        assert_eq!(c.level, "critical");
        assert!(c.detail.contains("3 sous-tension"));
        let c = power_check(
            &Power {
                throttled: Some(0x50000),
                flags: vec!["under_voltage_occurred", "throttled_occurred"],
                ..Default::default()
            },
            true,
            now,
        );
        assert_eq!(c.level, "warning");
    }

    #[test]
    fn demarrages_et_arrets_brutaux() {
        assert_eq!(boot_end(""), "inconnue");
        assert_eq!(
            boot_end("systemd-shutdown[1]: Syncing filesystems\nreboot: Restarting system"),
            "propre"
        );
        assert_eq!(boot_end("rtkc-station[812]: INFO caster relié"), "brutale");
        let mut b = Vec::new();
        assert!(note_boot(&mut b, "a", 0, 1000));
        assert!(!note_boot(&mut b, "a", 0, 2000));
        assert_eq!(b[0].last_seen_ms, 2000);
        assert!(note_boot(&mut b, "b", 3000, 4000));
        b[0].end = Some("brutale".into());
        let c = boots_check(&b, Some(3600), 5000);
        assert_eq!(c.level, "warning");
        assert!(c.detail.contains("1 arrêt(s) brutal"));
    }
}

//! Lignes du journal du noyau : classement des lignes utiles (USB, disques, alimentation,
//! températures, mémoire) et résumé. Le texte est lu par `journalctl -k` (groupe
//! `systemd-journal`) ou, à défaut, par `dmesg` ; aucune commande ne dépend de la demande.

use serde::Serialize;
use serde_json::{json, Value};

/// Catégorie d'une ligne du noyau.
#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum Cat {
    /// Appareil USB retiré (`USB disconnect`).
    UsbDisconnect,
    /// Appareil USB branché (`new … USB device`).
    UsbNew,
    /// Remise à zéro d'un appareil USB par le contrôleur (`reset … USB device`).
    UsbReset,
    /// Énumération en échec (`error -71`, `device not accepting address`, `unable to enumerate`).
    UsbEnumError,
    /// Surintensité sur un port USB (`over-current`).
    UsbOvercurrent,
    /// Pilote UAS des disques USB en difficulté (`uas_eh_abort_handler`, `uas … tag`).
    Uas,
    /// Erreur d'entrée-sortie d'un disque (`I/O error`, `Buffer I/O error`, `critical medium error`).
    DiskIo,
    /// Erreur du système de fichiers ext4.
    Ext4,
    /// Système de fichiers repassé en lecture seule.
    ReadOnly,
    /// Carte SD ou eMMC (`mmc0: … timeout`, `error -110`).
    Mmc,
    /// Sous-tension signalée par le noyau (Raspberry Pi : `Undervoltage detected!`).
    Undervoltage,
    /// Tension revenue à la normale.
    VoltageOk,
    /// Température critique, bridage thermique.
    Thermal,
    /// Mémoire épuisée : un processus tué (`Out of memory`).
    Oom,
    /// Port série USB créé ou retiré (`ttyUSB0`, `ttyACM0`).
    Serial,
    /// Autre ligne d'erreur du noyau (niveau `err` ou pire).
    OtherError,
}

impl Cat {
    pub fn label(self) -> &'static str {
        match self {
            Cat::UsbDisconnect => "appareil USB retiré",
            Cat::UsbNew => "appareil USB branché",
            Cat::UsbReset => "appareil USB remis à zéro",
            Cat::UsbEnumError => "appareil USB non reconnu (erreur d'énumération)",
            Cat::UsbOvercurrent => "surintensité sur un port USB",
            Cat::Uas => "disque USB : pilote UAS en difficulté",
            Cat::DiskIo => "erreur de lecture ou d'écriture d'un disque",
            Cat::Ext4 => "erreur du système de fichiers ext4",
            Cat::ReadOnly => "système de fichiers passé en lecture seule",
            Cat::Mmc => "carte SD ou eMMC : erreur ou délai dépassé",
            Cat::Undervoltage => "sous-tension détectée",
            Cat::VoltageOk => "tension revenue à la normale",
            Cat::Thermal => "température critique ou bridage thermique",
            Cat::Oom => "mémoire épuisée : processus tué",
            Cat::Serial => "port série USB créé ou retiré",
            Cat::OtherError => "autre erreur du noyau",
        }
    }

    /// Gravité : `critical`, `warning` ou `info`.
    pub fn level(self) -> &'static str {
        match self {
            Cat::ReadOnly | Cat::Ext4 | Cat::DiskIo | Cat::Oom | Cat::Undervoltage => "critical",
            Cat::UsbEnumError
            | Cat::UsbOvercurrent
            | Cat::Uas
            | Cat::Mmc
            | Cat::Thermal
            | Cat::UsbReset
            | Cat::OtherError => "warning",
            _ => "info",
        }
    }

    pub const ALL: [Cat; 16] = [
        Cat::UsbDisconnect,
        Cat::UsbNew,
        Cat::UsbReset,
        Cat::UsbEnumError,
        Cat::UsbOvercurrent,
        Cat::Uas,
        Cat::DiskIo,
        Cat::Ext4,
        Cat::ReadOnly,
        Cat::Mmc,
        Cat::Undervoltage,
        Cat::VoltageOk,
        Cat::Thermal,
        Cat::Oom,
        Cat::Serial,
        Cat::OtherError,
    ];
}

/// Une ligne du noyau, horodatée (ms Unix, si connue) et avec sa priorité syslog (0 à 7).
#[derive(Debug, Clone, PartialEq, Serialize)]
pub struct Line {
    pub at_ms: Option<i64>,
    pub priority: Option<u8>,
    pub text: String,
}

/// Classe une ligne ; `None` : ligne sans intérêt pour le diagnostic.
pub fn classify(text: &str, priority: Option<u8>) -> Option<Cat> {
    let l = text.to_ascii_lowercase();
    let has = |s: &str| l.contains(s);
    if has("remounting filesystem read-only") || has("remount-ro") && has("error") {
        return Some(Cat::ReadOnly);
    }
    if has("ext4-fs error") || has("ext4-fs (") && has("error") {
        return Some(Cat::Ext4);
    }
    if has("undervoltage detected") || has("under-voltage detected") {
        return Some(Cat::Undervoltage);
    }
    if has("voltage normalised") || has("voltage normalized") {
        return Some(Cat::VoltageOk);
    }
    if has("over-current") || has("overcurrent") {
        return Some(Cat::UsbOvercurrent);
    }
    if has("uas_eh_abort_handler")
        || has("uas_eh_device_reset_handler")
        || has("uas_eh_bus_reset_handler")
        || (has(" uas") || l.starts_with("uas")) && (has("tag#") || has("abort") || has("reset"))
    {
        return Some(Cat::Uas);
    }
    if has("i/o error") || has("critical medium error") || has("blk_update_request") {
        return Some(Cat::DiskIo);
    }
    if l.starts_with("mmc") && (has("timeout") || has("error") || has("timed out")) {
        return Some(Cat::Mmc);
    }
    if has("usb disconnect") {
        return Some(Cat::UsbDisconnect);
    }
    if has("device descriptor read")
        || has("device not accepting address")
        || has("unable to enumerate usb device")
        || has("cannot enable. maybe the usb cable is bad")
        || has("error -71")
        || has("error -110") && has("usb")
    {
        return Some(Cat::UsbEnumError);
    }
    if has("reset") && has("usb device number") {
        return Some(Cat::UsbReset);
    }
    if has("new ") && has("usb device number") {
        return Some(Cat::UsbNew);
    }
    if has("out of memory") || has("oom-kill") || has("oom_reaper") {
        return Some(Cat::Oom);
    }
    if has("critical temperature")
        || has("thermal") && (has("critical") || has("throttl"))
        || has("cpu clock throttled")
    {
        return Some(Cat::Thermal);
    }
    if (has("ttyusb") || has("ttyacm"))
        && (has("now attached") || has("now disconnected") || has("usb acm device"))
    {
        return Some(Cat::Serial);
    }
    if priority.is_some_and(|p| p <= 3) {
        return Some(Cat::OtherError);
    }
    None
}

/// Lit la sortie `journalctl -k -o json --output-fields=MESSAGE,PRIORITY` (une ligne JSON par
/// entrée ; `__REALTIME_TIMESTAMP` en µs est toujours présent).
pub fn parse_journal_json(s: &str) -> Vec<Line> {
    s.lines()
        .filter_map(|l| serde_json::from_str::<Value>(l).ok())
        .filter_map(|v| {
            let text = match &v["MESSAGE"] {
                Value::String(s) => s.clone(),
                // Message binaire : tableau d'octets.
                Value::Array(a) => String::from_utf8_lossy(
                    &a.iter()
                        .filter_map(|b| b.as_u64().map(|x| x as u8))
                        .collect::<Vec<_>>(),
                )
                .into_owned(),
                _ => return None,
            };
            let at_ms = v["__REALTIME_TIMESTAMP"]
                .as_str()
                .and_then(|t| t.parse::<i64>().ok())
                .map(|us| us / 1000);
            let priority = v["PRIORITY"].as_str().and_then(|p| p.parse::<u8>().ok());
            Some(Line {
                at_ms,
                priority,
                text,
            })
        })
        .collect()
}

/// Lit la sortie de `dmesg -x --time-format iso` :
/// `kern  :err   : 2026-11-11T10:00:00,123456+01:00 message`.
pub fn parse_dmesg(s: &str) -> Vec<Line> {
    s.lines()
        .filter_map(|l| {
            let mut parts = l.splitn(3, ':');
            let fac = parts.next()?.trim();
            let lvl = parts.next()?.trim();
            let rest = parts.next()?.trim_start();
            if fac.is_empty() || fac.contains(' ') {
                return Some(Line {
                    at_ms: None,
                    priority: None,
                    text: l.to_string(),
                });
            }
            let priority = match lvl {
                "emerg" => Some(0),
                "alert" => Some(1),
                "crit" => Some(2),
                "err" => Some(3),
                "warn" => Some(4),
                "notice" => Some(5),
                "info" => Some(6),
                "debug" => Some(7),
                _ => None,
            };
            let (ts, text) = rest.split_once(' ').unwrap_or((rest, ""));
            let at_ms = horodate::Horodate::parse_from_str(ts, "%Y-%m-%dT%H:%M:%S,%f%:z")
                .ok()
                .map(|t| t.timestamp_millis());
            let text = if at_ms.is_some() { text } else { rest };
            Some(Line {
                at_ms,
                priority,
                text: text.to_string(),
            })
        })
        .collect()
}

/// Port USB d'une ligne (`usb 1-1.2: …` → `1-1.2`).
pub fn usb_port(text: &str) -> Option<&str> {
    let rest = text.strip_prefix("usb ")?;
    let (port, _) = rest.split_once(':')?;
    port.chars()
        .all(|c| c.is_ascii_digit() || c == '-' || c == '.')
        .then_some(port)
}

/// Résumé par catégorie : nombre, dernière ligne et son heure.
#[derive(Debug, Clone, Serialize)]
pub struct CatSummary {
    pub cat: Cat,
    pub label: &'static str,
    pub level: &'static str,
    pub count: usize,
    pub last_ms: Option<i64>,
    pub last: String,
}

pub fn summarize(lines: &[Line]) -> Vec<CatSummary> {
    let mut out: Vec<CatSummary> = Vec::new();
    for l in lines {
        let Some(c) = classify(&l.text, l.priority) else {
            continue;
        };
        match out.iter_mut().find(|s| s.cat == c) {
            Some(s) => {
                s.count += 1;
                s.last_ms = l.at_ms.or(s.last_ms);
                s.last = l.text.clone();
            }
            None => out.push(CatSummary {
                cat: c,
                label: c.label(),
                level: c.level(),
                count: 1,
                last_ms: l.at_ms,
                last: l.text.clone(),
            }),
        }
    }
    out.sort_by_key(|s| s.cat);
    out
}

/// Lignes utiles (classées), les plus récentes en dernier.
pub fn relevant(lines: &[Line], n: usize) -> Vec<Value> {
    let v: Vec<Value> = lines
        .iter()
        .filter_map(|l| {
            let c = classify(&l.text, l.priority)?;
            Some(json!({
                "at_utc": l.at_ms.and_then(horodate::Horodate::from_timestamp_millis)
                    .map(|t| t.to_rfc3339_secs()),
                "level": match c.level() { "critical" => "error", "warning" => "warn", _ => "info" },
                "target": "noyau",
                "category": c,
                "message": super::redact::text(&l.text),
            }))
        })
        .collect();
    let skip = v.len().saturating_sub(n);
    v.into_iter().skip(skip).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lignes_usb_et_disques() {
        let c = |s: &str| classify(s, Some(6));
        assert_eq!(
            c("usb 1-1.2: USB disconnect, device number 5"),
            Some(Cat::UsbDisconnect)
        );
        assert_eq!(
            c("usb 1-1.2: new high-speed USB device number 6 using xhci-hcd"),
            Some(Cat::UsbNew)
        );
        assert_eq!(
            c("usb 2-1: reset SuperSpeed USB device number 2 using xhci-hcd"),
            Some(Cat::UsbReset)
        );
        assert_eq!(
            c("usb 2-1: device descriptor read/64, error -71"),
            Some(Cat::UsbEnumError)
        );
        assert_eq!(
            c("usb usb2-port1: Cannot enable. Maybe the USB cable is bad?"),
            Some(Cat::UsbEnumError)
        );
        assert_eq!(
            c("usb usb1-port2: over-current condition"),
            Some(Cat::UsbOvercurrent)
        );
        assert_eq!(
            c("sd 0:0:0:0: [sda] tag#3 uas_eh_abort_handler 0 uas-tag 1 inflight: CMD OUT"),
            Some(Cat::Uas)
        );
        assert_eq!(
            c("blk_update_request: I/O error, dev sda, sector 2048 op 0x1:(WRITE)"),
            Some(Cat::DiskIo)
        );
        assert_eq!(
            c("EXT4-fs error (device mmcblk0p2): ext4_lookup:1700: inode #2: comm ls: deleted inode referenced"),
            Some(Cat::Ext4)
        );
        assert_eq!(
            c("EXT4-fs (mmcblk0p2): Remounting filesystem read-only"),
            Some(Cat::ReadOnly)
        );
        assert_eq!(
            c("mmc0: Timeout waiting for hardware interrupt."),
            Some(Cat::Mmc)
        );
        assert_eq!(
            c("hwmon hwmon1: Undervoltage detected!"),
            Some(Cat::Undervoltage)
        );
        assert_eq!(c("hwmon hwmon1: Voltage normalised"), Some(Cat::VoltageOk));
        assert_eq!(
            c("Out of memory: Killed process 812 (rtkrcv)"),
            Some(Cat::Oom)
        );
        assert_eq!(
            c("cdc_acm 1-1.3:1.0: ttyACM0: USB ACM device"),
            Some(Cat::Serial)
        );
        assert_eq!(
            c("ftdi_sio ttyUSB0: FTDI USB Serial Device converter now disconnected from ttyUSB0"),
            Some(Cat::Serial)
        );
        assert_eq!(c("Booting Linux on physical CPU 0x0"), None);
        assert_eq!(
            classify("brcmfmac: brcmf_set_channel: set chanspec fail", Some(3)),
            Some(Cat::OtherError)
        );
    }

    #[test]
    fn sortie_json_de_journalctl() {
        let s = r#"{"__REALTIME_TIMESTAMP":"1762855200000000","PRIORITY":"6","MESSAGE":"usb 1-1.2: USB disconnect, device number 5"}
{"__REALTIME_TIMESTAMP":"1762855201000000","PRIORITY":"3","MESSAGE":[117,115,98]}
pas du json"#;
        let l = parse_journal_json(s);
        assert_eq!(l.len(), 2);
        assert_eq!(l[0].at_ms, Some(1_762_855_200_000));
        assert_eq!(l[0].priority, Some(6));
        assert_eq!(l[1].text, "usb");
        assert_eq!(usb_port(&l[0].text), Some("1-1.2"));
        assert_eq!(usb_port("usb usb2-port1: over-current"), None);
    }

    #[test]
    fn sortie_de_dmesg() {
        let s = "kern  :err   : 2026-11-11T10:00:00,123456+01:00 usb 2-1: device descriptor read/64, error -71\nkern  :info  : 2026-11-11T10:00:01,000000+01:00 usb 2-1: new SuperSpeed USB device number 3 using xhci-hcd";
        let l = parse_dmesg(s);
        assert_eq!(l.len(), 2);
        assert_eq!(l[0].priority, Some(3));
        assert!(l[0].text.starts_with("usb 2-1:"));
        assert!(l[0].at_ms.is_some());
        let sum = summarize(&l);
        assert_eq!(sum.len(), 2);
        assert_eq!(sum[0].cat, Cat::UsbNew);
        assert_eq!(sum[1].cat, Cat::UsbEnumError);
        assert_eq!(relevant(&l, 1).len(), 1);
    }
}

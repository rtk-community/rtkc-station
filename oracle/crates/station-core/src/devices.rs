//! Périphériques série branchés (7/11 ; le propriétaire : « je n'ai pas d'autre moyen de lire les
//! périphériques USB ») : chaque nom stable de `/dev/serial/by-id`, avec ce que le noyau sait de
//! l'appareil USB (fabricant, produit, numéro de série, **port USB physique** `1-1.3`, vitesse), la
//! chaîne qui l'utilise et ce qu'elle en reçoit, ou le résultat de la détection s'il est libre ;
//! et les ports de la configuration qui ne sont plus branchés (chaîne à retirer ou récepteur à
//! rebrancher). Lecture seule : rien n'est ouvert ni écrit sur un port.

use crate::sync::Recover;
use std::path::{Path, PathBuf};

use serde::Serialize;
use serde_json::{json, Value};

use crate::config::{Config, Input, Output};

/// Racine de sysfs (`STATION_SYS_DIR` pour les essais).
fn sys_dir() -> PathBuf {
    std::env::var_os("STATION_SYS_DIR")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("/sys"))
}

#[derive(Debug, Clone, Serialize, PartialEq, Default)]
pub struct UsbInfo {
    pub vendor_id: Option<String>,
    pub product_id: Option<String>,
    pub manufacturer: Option<String>,
    pub product: Option<String>,
    pub serial: Option<String>,
    /// Port physique (`1-1.3` : bus 1, port 1 du concentrateur racine, port 3 du concentrateur).
    pub port: Option<String>,
    pub speed_mbps: Option<f64>,
}

fn attr(dir: &Path, name: &str) -> Option<String> {
    std::fs::read_to_string(dir.join(name))
        .ok()
        .map(|s| s.trim().to_string())
        .filter(|s| !s.is_empty())
}

/// Appareil USB derrière un terminal (`ttyUSB0`, `ttyACM1`) : on remonte de
/// `/sys/class/tty/<nom>/device` jusqu'au dossier qui porte `idVendor`.
pub fn usb_info(tty: &str) -> Option<UsbInfo> {
    usb_info_in(&sys_dir(), tty)
}

fn usb_info_in(sys: &Path, tty: &str) -> Option<UsbInfo> {
    let dev = std::fs::canonicalize(sys.join("class/tty").join(tty).join("device")).ok()?;
    let mut d: Option<&Path> = Some(dev.as_path());
    while let Some(p) = d {
        if p.join("idVendor").exists() {
            return Some(UsbInfo {
                vendor_id: attr(p, "idVendor"),
                product_id: attr(p, "idProduct"),
                manufacturer: attr(p, "manufacturer"),
                product: attr(p, "product"),
                serial: attr(p, "serial"),
                port: p.file_name().map(|n| n.to_string_lossy().into_owned()),
                speed_mbps: attr(p, "speed").and_then(|s| s.parse().ok()),
            });
        }
        d = p.parent();
    }
    None
}

/// Usage d'un port par la configuration.
#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct Use {
    pub pipeline: String,
    /// `input` ou `output`.
    pub role: &'static str,
    pub enabled: bool,
}

/// Qui utilise quel port : chemins tels qu'écrits et chemins résolus.
fn uses(cfg: &Config) -> Vec<(String, Use)> {
    let mut v = Vec::new();
    for p in &cfg.pipelines {
        for i in &p.inputs {
            if let Input::Serial { device, .. } = i {
                v.push((
                    device.clone(),
                    Use {
                        pipeline: p.id.clone(),
                        role: "input",
                        enabled: p.enabled,
                    },
                ));
            }
        }
        for o in &p.outputs {
            if let Output::Serial { device, .. } = o {
                v.push((
                    device.clone(),
                    Use {
                        pipeline: p.id.clone(),
                        role: "output",
                        enabled: p.enabled,
                    },
                ));
            }
        }
    }
    v
}

fn same_port(configured: &str, path: &Path, target: Option<&Path>) -> bool {
    let c = Path::new(configured);
    if c == path || Some(c) == target {
        return true;
    }
    std::fs::canonicalize(c)
        .ok()
        .is_some_and(|r| Some(r.as_path()) == target)
}

/// État d'une chaîne vu par la surveillance (débit, âge de la dernière trame).
fn pipe_now(id: &str) -> Value {
    let st = crate::monitor::STATE.recover();
    st.pipes
        .iter()
        .find(|p| p.id == id)
        .map(|p| {
            json!({
                "input_state": p.input_state,
                "unplugged": p.unplugged,
                "suspended": p.suspended,
                "in_bps": p.in_bps,
                "last_frame_age_s": p.last_frame_age_s,
                "satellites": p.satellites,
            })
        })
        .unwrap_or(Value::Null)
}

/// Périphériques présents, et ports configurés absents.
pub fn list(cfg: &Config) -> Value {
    list_in(cfg, &crate::hotplug::by_id_dir(), &sys_dir())
}

fn list_in(cfg: &Config, by_id: &Path, sys: &Path) -> Value {
    let used = uses(cfg);
    let detected = crate::hotplug::DETECTED.recover().clone();
    let mut devices = Vec::new();
    let mut seen: Vec<usize> = Vec::new();
    for (path, label, target) in crate::hotplug::present_in(by_id) {
        let tty = target
            .as_ref()
            .and_then(|t| t.file_name())
            .map(|n| n.to_string_lossy().into_owned());
        let users: Vec<Value> = used
            .iter()
            .enumerate()
            .filter(|(_, (dev, _))| same_port(dev, &path, target.as_deref()))
            .map(|(k, (_, u))| {
                seen.push(k);
                json!({"pipeline": u.pipeline, "role": u.role, "enabled": u.enabled, "now": pipe_now(&u.pipeline)})
            })
            .collect();
        let det = detected.get(&path.display().to_string()).cloned();
        devices.push(json!({
            "label": label,
            "path": path.display().to_string(),
            "tty": tty,
            "model": crate::hotplug::model_hint(&label),
            "usb": tty.as_deref().and_then(|t| usb_info_in(sys, t)),
            "used_by": users,
            "detection": det,
        }));
    }
    let missing: Vec<Value> = used
        .iter()
        .enumerate()
        .filter(|(k, _)| !seen.contains(k))
        .map(|(_, (dev, u))| {
            json!({"device": dev, "pipeline": u.pipeline, "role": u.role, "enabled": u.enabled, "now": pipe_now(&u.pipeline)})
        })
        .collect();
    json!({ "by_id_dir": by_id.display().to_string(), "devices": devices, "missing": missing })
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Arborescence sysfs et by-id d'essai : un FTDI sur le port 1-1.3, un u-blox natif.
    #[test]
    fn peripheriques_et_ports_usb() {
        let d = tempfile::tempdir().unwrap();
        let sys = d.path().join("sys");
        let usb = sys.join("devices/platform/usb1/1-1/1-1.3");
        let iface = usb.join("1-1.3:1.0/ttyUSB1");
        std::fs::create_dir_all(&iface).unwrap();
        for (k, v) in [
            ("idVendor", "0403"),
            ("idProduct", "6015"),
            ("manufacturer", "FTDI"),
            ("product", "FT230X Basic UART"),
            ("serial", "FX000002"),
            ("speed", "12"),
        ] {
            std::fs::write(usb.join(k), format!("{v}\n")).unwrap();
        }
        std::fs::create_dir_all(sys.join("class/tty/ttyUSB1")).unwrap();
        std::os::unix::fs::symlink(&iface, sys.join("class/tty/ttyUSB1/device")).unwrap();
        let byid = d.path().join("by-id");
        std::fs::create_dir_all(&byid).unwrap();
        let dev = d.path().join("dev");
        std::fs::create_dir_all(&dev).unwrap();
        std::fs::write(dev.join("ttyUSB1"), "").unwrap();
        std::fs::write(dev.join("ttyACM0"), "").unwrap();
        let ftdi = byid.join("usb-FTDI_FT230X_Basic_UART_FX000002-if00-port0");
        let ublox = byid.join("usb-u-blox_AG_-_www.u-blox.com_u-blox_GNSS_receiver-if00");
        std::os::unix::fs::symlink(dev.join("ttyUSB1"), &ftdi).unwrap();
        std::os::unix::fs::symlink(dev.join("ttyACM0"), &ublox).unwrap();
        let info = usb_info_in(&sys, "ttyUSB1").unwrap();
        assert_eq!(info.port.as_deref(), Some("1-1.3"));
        assert_eq!(info.serial.as_deref(), Some("FX000002"));
        assert_eq!(info.speed_mbps, Some(12.0));
        assert!(usb_info_in(&sys, "ttyACM0").is_none());

        let toml = format!(
            "[station]\nname = \"x\"\n[[pipeline]]\nid = \"exa3\"\n[[pipeline.input]]\nkind = \"serial\"\ndevice = \"{}\"\n\
             [[pipeline]]\nid = \"um980\"\n[[pipeline.input]]\nkind = \"serial\"\ndevice = \"/dev/serial/by-id/usb-FTDI_FT230X_Basic_UART_FX000003-if00-port0\"\n",
            ftdi.display()
        );
        let cfg: Config = toml::from_str(&toml).unwrap();
        let v = list_in(&cfg, &byid, &sys);
        let devs = v["devices"].as_array().unwrap();
        assert_eq!(devs.len(), 2);
        let f = devs.iter().find(|x| x["tty"] == "ttyUSB1").unwrap();
        assert_eq!(f["usb"]["port"], "1-1.3");
        assert_eq!(f["model"], "adaptateur série FTDI");
        assert_eq!(f["used_by"][0]["pipeline"], "exa3");
        let u = devs.iter().find(|x| x["tty"] == "ttyACM0").unwrap();
        assert_eq!(u["used_by"].as_array().unwrap().len(), 0);
        assert_eq!(u["model"], "u-blox");
        // Port configuré absent : la chaîne fantôme est signalée.
        let m = v["missing"].as_array().unwrap();
        assert_eq!(m.len(), 1);
        assert_eq!(m[0]["pipeline"], "um980");
    }
}

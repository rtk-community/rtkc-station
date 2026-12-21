//! Parité de `rtkbase.rs` : `parse_settings`, `Enabled::parse` et `import`, appelés tels quels
//! sur des `settings.conf` tirés (base simple, fork à plusieurs récepteurs, valeurs bancales).

use std::collections::{BTreeMap, BTreeSet};
use std::io::Write;

use station_core::rtkbase::{import, parse_settings, Enabled, Options};

use crate::tok::{Corpus, Rng, W};

const IDS: &[&str] = &["usb_1", "usb_2", "main", "", "Σ", "x y", "Usb-3", "a.b"];

fn val(g: &mut Rng, k: &str) -> String {
    let v: String = match k {
        "com_port" => g.pick(&["ttyACM0", "/dev/ttyUSB0", "/dev/serial/by-id/usb-u-blox-if00", " ttyS1 ", "", "  "]).to_string(),
        "com_port_settings" => g.pick(&["115200:8:n:1", "460800:8:n:1", " 921600 :8", "abc", "", "+9600", "4294967296:8"]).to_string(),
        "receiver" => g.pick(&["u-blox ZED-F9P", "Septentrio_Mosaic-X5", "unknown", "", " UM980 ", "Mosaic", "x20p \"q\""]).to_string(),
        "receiver_format" | "format" => g.pick(&["rtcm3", "RTCM3.3", "ubx", " sbf ", "unicore", "", "binex", "UBX"]).to_string(),
        "receiver_firmware" => g.pick(&["4.15.1", "4.14.10.1", "4", "", " 5 . 0", "4.15", "x.y", "3.99"]).to_string(),
        "position" => g
            .pick(&[
                "47.0 2.5 120.25", "47.123456789123 -1.5 inf", "0 0 10", "91 0 1", "45 181 1", "45 2", "45 2 3 4", "-0.0 -0.0 -0.0",
                "48.5\u{3000}2.25 NaN", "a 45 2 3", "", "45.000000000499 2.0000000005 1.00005",
            ])
            .to_string(),
        "antenna_info" => g.pick(&["ADVNULLANTENNA", " TRM59800.00 NONE ", "", "a\\b\"c"]).to_string(),
        "svr_port" | "local_ntripc_port" | "rtcm_svr_port" => g.pick(&["2101", "80", "", "65536", "+2102", " 2101", "0"]).to_string(),
        "svr_addr" => g.pick(&["caster.centipede.fr", " rtk2go.com ", "", "a\"b"]).to_string(),
        "mnt_name" | "local_ntripc_mnt_name" => g.pick(&["BASE1", "Your_mount_name", "", " M2 ", "LOCAL", "  "]).to_string(),
        "svr_pwd" | "local_ntripc_pwd" => g.pick(&["secret", "", " pw ", "x"]).to_string(),
        "source" => g.pick(&["main", "usb_1", "usb_2", "", " main ", "inconnu", "Σ"]).to_string(),
        "receiver_options" => g.pick(&["", "-TADJ=1", "  "]).to_string(),
        "rtcm_msg" => g.pick(&["1004,1005(10),1006,1230(10)", "1077,1087", "", " 1230", "11230"]).to_string(),
        "label" => g.pick(&["F9P toit", "", "  ", "Mosaic sud", "Σ base", "u-blox"]).to_string(),
        "device" => g.pick(&["/dev/serial/by-id/usb-x-if00", "/dev/ttyACM1", "", " "]).to_string(),
        "baudrate" => g.pick(&["115200", " 460800 ", "x", ""]).to_string(),
        "local_ntripc_user" => g.pick(&["user", "", " u "]).to_string(),
        _ => "x".to_string(),
    };
    match g.below(5) {
        0 => format!("'{v}'"),
        1 => format!("\"{v}\""),
        _ => v,
    }
}

fn settings(g: &mut Rng) -> String {
    let mut t = String::new();
    if g.chance(1, 6) {
        t.push_str("# RTKBase\n; commentaire\nversion=2.6\n");
    }
    if !g.chance(1, 8) {
        t.push_str("[main]\n");
        for k in ["com_port", "com_port_settings", "receiver", "receiver_format", "receiver_firmware", "position", "antenna_info"] {
            if g.chance(4, 5) {
                let v = val(g, k);
                t.push_str(&format!("{k}{}{v}\n", g.pick(&["=", " = ", "  =\t"])));
            }
        }
    }
    let multi = g.chance(1, 2);
    if multi {
        for _ in 0..g.below(4) {
            let id = *g.pick(IDS);
            t.push_str(&format!("[ receiver_stream_{id} ]\n"));
            for f in ["label", "device", "baudrate", "format"] {
                if g.chance(3, 4) {
                    let v = val(g, f);
                    t.push_str(&format!("stream_{id}_{f}={v}\n"));
                }
            }
        }
    }
    for l in ['A', 'B', 'C', 'D', 'E', 'F'] {
        if !g.chance(1, 2) {
            continue;
        }
        let low = l.to_ascii_lowercase();
        t.push_str(&format!("[ntrip_{}]\n", if g.chance(1, 10) { low } else { l }));
        for (k, kind) in [
            (format!("svr_addr_{low}"), "svr_addr"),
            (format!("svr_port_{low}"), "svr_port"),
            (format!("mnt_name_{low}"), "mnt_name"),
            (format!("svr_pwd_{low}"), "svr_pwd"),
            (format!("ntrip_{low}_source"), "source"),
            (format!("ntrip_{low}_receiver_options"), "receiver_options"),
            (format!("rtcm_msg_{low}"), "rtcm_msg"),
        ] {
            if g.chance(5, 6) {
                let v = val(g, kind);
                t.push_str(&format!("{k}={v}\n"));
            }
        }
    }
    if g.chance(1, 2) {
        t.push_str("[local_ntrip_caster]\n");
        for k in ["local_ntripc_port", "local_ntripc_mnt_name", "local_ntripc_user", "local_ntripc_pwd"] {
            let v = val(g, k);
            t.push_str(&format!("{k}={v}\n"));
        }
    }
    if g.chance(1, 3) {
        let v = val(g, "rtcm_svr_port");
        t.push_str(&format!("[rtcm_svr]\nrtcm_svr_port={v}\n"));
    }
    if g.chance(1, 10) {
        t.push_str("[main]\ncom_port=/dev/ttyUSB9\n[\nligne sans égal\n[]\n=vide\n");
    }
    t
}

const SERVICES: &[&str] = &[
    "ntrip_a", "NTRIP_B", "ntrip_c", "ntrip_f", "ntrip_g", "ntrip_", "ntrip_ab", "local_caster", "local_ntrip_caster", "rtcm_server",
    "rtcm_svr", "file", "File", "inconnu", "ntrip_É", " ", "",
];

pub fn rtkbase<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x47cb_a5e0);
    for _ in 0..3000 {
        let n = g.below(5);
        let list: Vec<&str> = (0..n).map(|_| *g.pick(SERVICES)).collect();
        let l = list.join(if g.chance(1, 2) { "," } else { " , " });
        let mut i = W::new();
        i.x(l.as_bytes());
        let mut o = W::new();
        match Enabled::parse(&l) {
            Ok(e) => {
                o.b(true);
                for b in e.ntrip {
                    o.b(b);
                }
                o.b(e.local_caster).b(e.rtcm_server).b(e.file);
            }
            Err(e) => {
                o.b(false).x(format!("{e:#}").as_bytes());
            }
        }
        c.case("sm_rtk_enabled", &i, &o);
    }
    for _ in 0..6000 {
        let text = settings(&mut g);
        let s = parse_settings(&text);
        let mut o_ = Options::default();
        let mut i = W::new();
        i.x(text.as_bytes());
        // Options
        let has_en = g.chance(1, 2);
        i.b(has_en);
        if has_en {
            let mut e = Enabled::default();
            for k in 0..6 {
                e.ntrip[k] = g.chance(2, 3);
            }
            e.local_caster = g.chance(1, 2);
            e.rtcm_server = g.chance(1, 2);
            e.file = g.chance(1, 2);
            for b in e.ntrip {
                i.b(b);
            }
            i.b(e.local_caster).b(e.rtcm_server).b(e.file);
            o_.enabled = Some(e);
        }
        let mut devs = BTreeMap::new();
        for _ in 0..g.below(3) {
            devs.insert(g.pick(IDS).to_string(), g.pick(&["/dev/serial/by-id/usb-Y-if00", "/dev/ttyACM3", "/dev/serial/by-path/p"]).to_string());
        }
        i.t(devs.len());
        for (k, v) in &devs {
            i.x(k.as_bytes()).x(v.as_bytes());
        }
        o_.devices = devs;
        let mut ready = BTreeSet::new();
        for _ in 0..g.below(3) {
            ready.insert(g.pick(&["main", "usb_1", "all", "Σ", "usb_2"]).to_string());
        }
        i.t(ready.len());
        for r in &ready {
            i.x(r.as_bytes());
        }
        o_.rtcm_ready = ready;
        o_.master = g.chance(1, 3);
        i.b(o_.master);
        if g.chance(1, 2) {
            let cfg = g
                .pick(&[
                    "setSBFOutput, Stream1, USB1\nlogin, base, motdepasse-1, Usine, usine-2\n",
                    "# rien\n",
                    "LGI, admin, pw\n",
                    "login, , x\n",
                ])
                .to_string();
            i.x(cfg.as_bytes());
            o_.receiver_cfg = Some(cfg);
        } else {
            i.none();
        }
        let mut o = W::new();
        // parse_settings : sections et clés dans l'ordre de BTreeMap
        let mut d = String::new();
        for (sec, m) in &s {
            d.push_str(&format!("[{sec}]\n"));
            for (k, v) in m {
                d.push_str(&format!("{k}={v}\n"));
            }
        }
        o.x(d.as_bytes());
        match import(&s, &o_) {
            Ok(r) => {
                o.b(true).x(r.toml.as_bytes()).t(r.secrets.len());
                for (n, v) in &r.secrets {
                    o.x(n.as_bytes()).x(v.as_bytes());
                }
                o.t(r.warnings.len());
                for w in &r.warnings {
                    o.x(w.as_bytes());
                }
                o.t(r.blocking.len());
                for w in &r.blocking {
                    o.x(w.as_bytes());
                }
            }
            Err(e) => {
                o.b(false).x(format!("{e:#}").as_bytes());
            }
        }
        c.case("sm_rtk_import", &i, &o);
    }
}

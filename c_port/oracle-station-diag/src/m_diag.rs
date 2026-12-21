//! Parité de `diag.rs` et `diag/{kernel,network,host,receiver}.rs` : fonctions pures appelées
//! telles quelles (classement et lecture des journaux du noyau, `dur`, `utc`, `strip_ansi`,
//! `line_level`, `lines_text`, routes, serveurs de noms, `host_port`, lignes du réseau, montages,
//! lecture seule, alimentation, démarrages, appareils USB et disques sur des arborescences /sys
//! simulées, suivi d'une chaîne et ses neuf lignes). Recopiées (privées) : `journal_denied`,
//! `checks_text`.

use std::collections::{BTreeMap, VecDeque};
use std::io::Write;
use std::path::{Path, PathBuf};

use serde_json::{json, Value};
use station_core::diag::{self, host, kernel, network, receiver, Check, Event};
use station_core::state::{InputStatus, OutputStatus, PipelineStatus, TypeStat};

use crate::tok::{Corpus, Rng, W};

fn jo(v: &Value) -> Vec<u8> {
    serde_json::to_vec(v).unwrap()
}

/// `diag::journal_denied` (privée).
fn journal_denied(stderr: &str) -> bool {
    let s = stderr.to_ascii_lowercase();
    s.contains("not seeing messages") || s.contains("insufficient permissions") || s.contains("permission denied")
}

/// `diag::checks_text` (privée).
fn checks_text(out: &mut String, title: &str, checks: &Value) {
    out.push_str(&format!("\n## {title}\n"));
    for c in checks.as_array().into_iter().flatten() {
        let lvl = match c["level"].as_str() {
            Some("critical") => "CRITIQUE ",
            Some("warning") => "ATTENTION",
            Some("info") => "INFO     ",
            Some("ok") => "BON      ",
            _ => "INCONNU  ",
        };
        out.push_str(&format!(
            "[{lvl}] {} — {}{}\n",
            c["title"].as_str().unwrap_or(""),
            c["detail"].as_str().unwrap_or(""),
            c["since_ms"].as_i64().map(|t| format!(" (depuis {})", diag::utc(t))).unwrap_or_default()
        ));
        if let Some(x) = c["cause"].as_str() {
            out.push_str(&format!("            cause probable : {x}\n"));
        }
        for x in c["check"].as_array().into_iter().flatten() {
            out.push_str(&format!("            à vérifier : {}\n", x.as_str().unwrap_or("")));
        }
    }
}

const FRAG: &[&str] = &[
    "usb 1-1.2: USB disconnect, device number 5",
    "usb 1-1.2: new high-speed USB device number 6 using xhci-hcd",
    "usb 2-1: reset SuperSpeed USB device number 2 using xhci-hcd",
    "usb 2-1: device descriptor read/64, error -71",
    "usb usb2-port1: Cannot enable. Maybe the USB cable is bad?",
    "usb usb1-port2: over-current condition",
    "sd 0:0:0:0: [sda] tag#3 uas_eh_abort_handler 0 uas-tag 1 inflight: CMD OUT",
    "blk_update_request: I/O error, dev sda, sector 2048 op 0x1:(WRITE)",
    "EXT4-fs error (device mmcblk0p2): ext4_lookup:1700: inode #2",
    "EXT4-fs (mmcblk0p2): Remounting filesystem read-only",
    "EXT4-fs (sda1): mounted filesystem, error count 2",
    "mmc0: Timeout waiting for hardware interrupt.",
    "hwmon hwmon1: Undervoltage detected!",
    "hwmon hwmon1: Voltage normalised",
    "Out of memory: Killed process 812 (rtkrcv)",
    "cdc_acm 1-1.3:1.0: ttyACM0: USB ACM device",
    "ftdi_sio ttyUSB0: FTDI USB Serial Device converter now disconnected from ttyUSB0",
    "Booting Linux on physical CPU 0x0",
    "brcmfmac: brcmf_set_channel: set chanspec fail",
    "thermal thermal_zone0: critical temperature reached",
    "cpu clock throttled",
    "uas: probe of 2-1:1.0 failed with error -110 reset",
    "usb 3-1.4.2: device not accepting address 7, error -110",
    "usb 1-1: unable to enumerate USB device",
    "oom-kill:constraint=CONSTRAINT_NONE",
    "remount-ro after errors",
    "UNDER-VOLTAGE DETECTED",
    "usb 1-1.x: new full-speed USB device number 3",
    "usb : rien",
    "usb 1-1.2 sans deux-points",
    "ÉTÉ usb 1-1.2: USB disconnect",
    "",
    " ",
    "usb 1-1.2:",
];

fn ligne(g: &mut Rng) -> String {
    let mut s = String::new();
    for _ in 0..1 + g.below(2) {
        if !s.is_empty() {
            s.push_str(g.pick(&[" ", " ; ", "", " ERROR ", " WARN  ", "\t"]));
        }
        s.push_str(g.pick(FRAG));
    }
    if g.chance(1, 6) {
        s = s.to_uppercase();
    }
    if g.chance(1, 8) {
        s.insert_str(0, g.pick(&["\u{1b}[2m", "\u{1b}[0m \u{1b}[33m WARN\u{1b}[0m ", "\u{1b}x", "\u{1b}[", "Ω"]));
    }
    s
}

fn prio(g: &mut Rng) -> Option<u8> {
    if g.chance(1, 4) {
        None
    } else {
        Some(g.below(9) as u8)
    }
}

fn line_out(o: &mut W, l: &kernel::Line) {
    match l.at_ms {
        Some(t) => o.t(t),
        None => o.none(),
    };
    match l.priority {
        Some(p) => o.t(p),
        None => o.none(),
    };
    o.x(l.text.as_bytes());
}

pub fn noyau<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xd1a6);
    for _ in 0..3000 {
        let s = ligne(&mut g);
        let p = prio(&mut g);
        let mut i = W::new();
        let mut o = W::new();
        i.x(s.as_bytes());
        match p {
            Some(p) => i.t(p),
            None => i.none(),
        };
        match kernel::classify(&s, p) {
            Some(cat) => o.x(&jo(&json!(cat))).x(cat.label().as_bytes()).x(cat.level().as_bytes()),
            None => o.none(),
        };
        match kernel::usb_port(&s) {
            Some(x) => o.x(x.as_bytes()),
            None => o.none(),
        };
        o.x(diag::line_level(&s, p).as_bytes());
        o.x(diag::strip_ansi(&s).as_bytes());
        o.b(journal_denied(&s));
        c.case("sd_dg_kline", &i, &o);
    }
    // journalctl -o json
    for _ in 0..400 {
        let mut t = String::new();
        for _ in 0..g.below(12) {
            let v = match g.below(10) {
                0 => "pas du json".to_string(),
                1 => format!("{{\"MESSAGE\":[{},{},{}],\"PRIORITY\":\"{}\"}}", g.below(300), g.below(256), g.pick(&["-1", "1.5", "200", "\"x\""]), g.below(300)),
                2 => format!("{{\"MESSAGE\":null,\"__REALTIME_TIMESTAMP\":\"{}\"}}", g.next()),
                3 => format!("[{}]", g.below(9)),
                4 => format!("{{\"MESSAGE\":[195,169,255,{}],\"__REALTIME_TIMESTAMP\":\"-{}\",\"PRIORITY\":\"+{}\"}}", g.below(256), g.below(1 << 50), g.below(9)),
                5 => format!("{{\"MESSAGE\":{},\"MESSAGE\":\"double\",\"__REALTIME_TIMESTAMP\":\"{}9\"}}", json!(ligne(&mut g)), i64::MAX),
                _ => json!({
                    "__REALTIME_TIMESTAMP": if g.chance(1, 8) { json!(g.next()) } else { json!(format!("{}", 1_762_855_200_000_000u64 + g.below(1 << 40))) },
                    "PRIORITY": if g.chance(1, 6) { json!(3) } else { json!(format!("{}", g.below(8))) },
                    "MESSAGE": ligne(&mut g),
                })
                .to_string(),
            };
            t.push_str(&v);
            t.push_str(g.pick(&["\n", "\r\n", "\n\n"]));
        }
        let l = kernel::parse_journal_json(&t);
        let mut i = W::new();
        let mut o = W::new();
        let n = g.below(8) as usize;
        i.x(t.as_bytes()).t(n);
        o.t(l.len());
        for x in &l {
            line_out(&mut o, x);
        }
        o.x(&jo(&json!(kernel::summarize(&l))));
        o.x(&jo(&json!(kernel::relevant(&l, n))));
        c.case("sd_dg_kjournal", &i, &o);
    }
    // dmesg -x --time-format iso
    let ts = [
        "2026-11-11T10:00:00,123456+01:00",
        "2026-11-11T10:00:00,123456789+01:00",
        "2026-11-11T10:00:00,1234567891+01:00",
        "2026-11-11T10:00:00,0+00:00",
        "2026-11-11T10:00:60,5-05:30",
        "2026-02-29T10:00:00,1+01:00",
        "2024-02-29T23:59:59,999999999-23:59",
        "2026-13-01T10:00:00,1+01:00",
        "2026-11-11T24:00:00,1+01:00",
        "2026-11-11T10:00:00+01:00",
        "2026-11-11T10:00:00,1+0100",
        "2026-11-11T10:00:00,1+01::30",
        "2026-11-11T10:00:00,1+01:60",
        "2026-11-11T10:00:00,1Z",
        "2026-11-11T10:00:00,1+1:00",
        "2026-11-11T10:00:00,1\u{2212}01:00",
        "2026-11-11T10:00:00,1+01:00x",
        "26-1-1T1:2:3,4+00:00",
        "+12026-11-11T10:00:00,1+01:00",
        "-0001-12-31T23:00:00,1-01:00",
        "+262143-12-31T23:59:59,1-00:01",
        "-262144-01-01T00:00:00,1+00:01",
        "99999-11-11T10:00:00,1+01:00",
        "2026-11-11T10:00:00,1+99:00",
        "2026-11-11T10:00:00,1+24:00",
        "2026-11-11T10:00:00,1+23:59",
        "2026-11-11T\u{a0}10:00:00,1+01:00",
        "2026-11-11T10:00:00,\u{3000}1+\u{2003}01:00",
        "2026-11-11T10:00:00,1 +01:00",
        "",
        "2026-11-11T10:00:00,",
        "2026-04-31T10:00:00,1+01:00",
        "1900-02-29T10:00:00,1+01:00",
        "2000-02-29T10:00:00,1+01:00",
    ];
    for k in 0..900 {
        let mut t = String::new();
        for _ in 0..1 + g.below(6) {
            let fac = g.pick(&["kern", "user", "", "kern x", "daemon"]);
            let lv = g.pick(&["err", "warn", "info", "notice", "debug", "emerg", "alert", "crit", "x", ""]);
            let s = if k % 7 == 0 {
                g.pick(&ts).to_string()
            } else {
                format!("2026-{:02}-{:02}T{:02}:{:02}:{:02},{}+0{}:00", 1 + g.below(12), 1 + g.below(28), g.below(24), g.below(60), g.below(61), g.below(1_000_000), g.below(9))
            };
            let line = match g.below(8) {
                0 => ligne(&mut g),
                1 => format!("{fac}:{lv}"),
                2 => format!("{fac}  :{lv:6}: {s}"),
                _ => format!("{fac:6}:{lv:6}: {}{} {}", g.pick(&["", " ", "\t"]), if g.chance(1, 4) { g.pick(&ts).to_string() } else { s }, ligne(&mut g)),
            };
            t.push_str(&line);
            t.push('\n');
        }
        let l = kernel::parse_dmesg(&t);
        let mut i = W::new();
        let mut o = W::new();
        i.x(t.as_bytes());
        o.t(l.len());
        for x in &l {
            line_out(&mut o, x);
        }
        o.x(&jo(&json!(kernel::summarize(&l))));
        c.case("sd_dg_kdmesg", &i, &o);
    }
}

pub fn texte<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xd1a7);
    for k in 0..400 {
        let s: i64 = match k % 4 {
            0 => g.below(200) as i64,
            1 => g.below(1 << 20) as i64,
            2 => g.next() as i64,
            _ => -(g.below(1 << 30) as i64),
        };
        let ms: i64 = match k % 3 {
            0 => g.next() as i64,
            1 => 1_762_855_200_000 + g.below(1 << 40) as i64,
            _ => *g.pick(&[i64::MIN, i64::MAX, 0, -1, 8_210_298_412_800_000, -8_334_632_851_200_001]),
        };
        let mut i = W::new();
        let mut o = W::new();
        i.t(s).t(ms);
        o.x(diag::dur(s).as_bytes()).x(diag::utc(ms).as_bytes());
        c.case("sd_dg_dur", &i, &o);
    }
    let lv = ["error", "warn", "info", "debug", "", "x"];
    for _ in 0..300 {
        let n = g.below(6) as usize;
        let lines: Vec<Value> = (0..n)
            .map(|_| {
                let mut m = serde_json::Map::new();
                if g.chance(4, 5) {
                    m.insert("at_utc".into(), if g.chance(1, 5) { json!(null) } else { json!("2026-11-11T10:00:00Z") });
                }
                if g.chance(9, 10) {
                    m.insert("level".into(), json!(g.pick(&lv)));
                }
                if g.chance(9, 10) {
                    m.insert("target".into(), json!(g.pick(&["service", "noyau", "station_core::x"])));
                }
                if g.chance(9, 10) {
                    m.insert("message".into(), if g.chance(1, 10) { json!(3) } else { json!(ligne(&mut g)) });
                }
                Value::Object(m)
            })
            .collect();
        let mut v = json!({"lines": lines});
        if g.chance(1, 3) {
            v["reason"] = json!(g.pick(&["journal non lisible", "é"]));
        }
        if g.chance(1, 10) {
            v = json!([1]);
        }
        let checks: Vec<Value> = (0..g.below(5))
            .map(|_| {
                json!({"title": ligne(&mut g), "detail": "d", "level": g.pick(&["critical", "warning", "info", "ok", "unknown", "x"]),
                       "since_ms": if g.chance(1, 2) { json!(g.next() as i64 / 1000) } else { json!(null) },
                       "cause": if g.chance(1, 2) { json!("c") } else { json!(null) },
                       "check": (0..g.below(3)).map(|k| format!("v{k}")).collect::<Vec<_>>()})
            })
            .collect();
        let mut i = W::new();
        let mut o = W::new();
        i.x(&jo(&v)).x(&jo(&json!(checks)));
        o.x(diag::lines_text(&v).as_bytes());
        let mut t = String::new();
        checks_text(&mut t, "Titre é", &json!(checks));
        o.x(t.as_bytes());
        c.case("sd_dg_text", &i, &o);
    }
}

pub fn reseau<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xd1a8);
    let route = [
        "Iface\tDestination\tGateway \tFlags\nwlan0\t0000A8C0\t00000000\t0001\neth0\t00000000\t0101A8C0\t0003\n",
        "Iface\n",
        "",
        "eth0\t00000000\t0101A8C0\n",
        "h\nx 00000000 +FFFFFFFF\ny 00000000 1FFFFFFFF\nz 00000000 g\nw 00000000 abc\n",
        "h\nx 00000000\ny 00000000 -1\nz 00000000 0100007F 1\n",
        "h\r\neth1 00000000 00000000\r\n",
    ];
    let r6 = [
        "00000000000000000000000000000000 00 00000000000000000000000000000000 00 fe800000000000000000000000000001 00000400 00000001 00000000 00000003 eth0\n",
        "00000000000000000000000000000000 00 0 0 0 0 0 0 0 lo\n0 00 0 0 0 0 0 0 0 wlan0\n",
        "x 00 0 0 0 0 0 0 0 a\n0 01 0 0 0 0 0 0 0 b\n",
        "",
        "0 00 0 0 0 0 0 0 0\n",
    ];
    let wl = "Inter-| sta-|   Quality        |\n face | tus | link level noise\n wlan0: 0000   54.  -56.  -256\n wlan1: 0000   x.  -56\n wlan1: 0 7.5..\n eth0:0 1e2\nwlan2 : 0 3\n";
    let rc = ["# x\nnameserver 127.0.0.53\nsearch lan\nnameserver ::1", "nameserverX\n  nameserver\t1.1.1.1  \n", ""];
    let urls = [
        "https://hub.example/api", "http://u:p@10.0.0.2:8080/x", "https://[::1]:9/", "https://[::1]/", "https://[::1]x/",
        "https://[::1", "ftp://h", "h", "https://h:", "https://h:99999", "https://h:+80", "https://a@b@c:5/", "https://:5",
        "http://h:80:90", "://x", "https://[fe80::1%eth0]:443", "HTTPS://h", "https://h/a:5", "https://h?x:5",
    ];
    for k in 0..60 {
        let mut i = W::new();
        let mut o = W::new();
        let r = route[k % route.len()];
        let s6 = r6[k % r6.len()];
        let w = g.pick(&["wlan0", "wlan1", "eth0", "wlan2", "x"]);
        let rs = rc[k % rc.len()];
        let u = urls[k % urls.len()];
        i.x(r.as_bytes()).x(s6.as_bytes()).x(wl.as_bytes()).x(w.as_bytes()).x(rs.as_bytes()).x(u.as_bytes());
        match network::default_route_v4(r) {
            Some((a, b)) => o.x(a.as_bytes()).x(b.as_bytes()),
            None => o.none(),
        };
        match network::default_route_v6(s6) {
            Some(a) => o.x(a.as_bytes()),
            None => o.none(),
        };
        o.of(network::parse_wireless(wl, w));
        let ns = network::nameservers(rs);
        o.t(ns.len());
        for n in &ns {
            o.x(n.as_bytes());
        }
        match network::host_port(u) {
            Some((h, p)) => o.x(h.as_bytes()).t(p),
            None => o.none(),
        };
        c.case("sd_dg_net", &i, &o);
    }
    // lignes du réseau
    for _ in 0..600 {
        let ifaces: Vec<network::Iface> = (0..g.below(4))
            .map(|k| network::Iface {
                name: format!("if{k}"),
                state: g.pick(&["up", "down", "unknown", "dormant"]).to_string(),
                carrier: *g.pick(&[None, Some(true), Some(false)]),
                wireless: g.chance(1, 2),
                addresses: (0..g.below(3)).map(|j| format!("192.168.1.{j}")).collect(),
                speed_mbps: None,
                wifi_quality: if g.chance(1, 2) { Some(g.below(80) as f64 + 0.5) } else { None },
            })
            .collect();
        let probes: Vec<network::Probe> = (0..g.below(4))
            .map(|k| {
                let mut p = network::Probe { name: format!("c{k}"), host: g.pick(&["a.ex", "b.ex", "127.0.0.1"]).to_string(), port: *g.pick(&[2101u16, 443]), at_ms: 5, ..Default::default() };
                match g.below(3) {
                    0 => p.dns_error = Some("nom introuvable (x)".into()),
                    1 => {
                        p.dns_ms = Some(g.below(3000));
                        p.tcp_error = Some("connexion refusée (port fermé)".into());
                    }
                    _ => {
                        p.dns_ms = Some(g.below(3000));
                        p.tcp_ms = Some(g.below(2500));
                    }
                }
                p
            })
            .collect();
        let outputs: Vec<network::OutputView> = (0..g.below(4))
            .map(|k| network::OutputView {
                chain: format!("ch{k}"),
                name: "n".into(),
                host: g.pick(&["a.ex", "b.ex", "127.0.0.1"]).to_string(),
                port: *g.pick(&[2101u16, 443]),
                state: g.pick(&["connected", "retry", "auth_refused", "not_found", "conflict", "connecting", "waiting_data", "error"]).to_string(),
                sessions: *g.pick(&[0u64, 1, 2, 21, 50]),
                bps: if g.chance(1, 2) { Some(g.below(100_000) as f64 / 7.0) } else { None },
                last_error: None,
            })
            .collect();
        let r4 = ("eth0".to_string(), "192.168.1.1".to_string());
        let r6 = "eth1".to_string();
        let dns: Vec<String> = (0..g.below(3)).map(|k| format!("10.0.0.{k}")).collect();
        let route4 = if g.chance(1, 2) { Some(&r4) } else { None };
        let route6 = if g.chance(1, 2) { Some(&r6) } else { None };
        let internet = *g.pick(&[None, Some(true), Some(false)]);
        let clock = *g.pick(&[(None, None), (Some(true), Some(20_000i64)), (Some(true), None), (Some(false), Some(3)), (Some(true), Some(-1500))]);
        let daemon = *g.pick(&["systemd-timesyncd", "chrony", "inconnu"]);
        let v = network::checks(&network::Facts { ifaces: &ifaces, route4, route6, dns: &dns, probes: &probes, internet, outputs: &outputs, clock, daemon });
        let mut i = W::new();
        let mut o = W::new();
        i.x(&jo(&json!({"ifaces": ifaces, "route4": route4, "route6": route6, "dns": dns, "probes": probes, "internet": internet,
                        "outputs": outputs, "clock": [clock.0, clock.1], "daemon": daemon})));
        o.x(&jo(&json!(v)));
        c.case("sd_dg_netchecks", &i, &o);
    }
}

pub fn machine<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xd1a9);
    let mi = [
        "29 1 179:2 / / ro,noatime shared:1 - ext4 /dev/mmcblk0p2 rw,errors=remount-ro",
        "40 29 8:1 / /mnt/rtkbase-ssd ro,relatime shared:5 - ext4 /dev/sda1 rw",
        "41 29 179:3 / /data rw,relatime shared:6 - ext4 /dev/mmcblk0p3 ro,errors=remount-ro",
        "42 29 0:5 / /run rw - tmpfs tmpfs rw",
        "43 29 8:2 / /mnt/a\\040b\\134040 rw - xfs /dev/sdb1 ro",
        "44 29 8:3 / /data/sous rw - btrfs /dev/sdc1 ro",
        "45 29 8:3 / /data/sous/x rw - vfat /dev/sdc2 ro",
        "pas assez - x",
        "1 2 3 4 5 6 -  ",
        "1 2 3 4 /x ro,rw - f2fs /dev/x ro,rw",
        "1 2 3 4 / rw - ext4 notdev ro",
    ];
    for _ in 0..300 {
        let mut s = String::new();
        for _ in 0..g.below(7) {
            s.push_str(g.pick(&mi));
            s.push('\n');
        }
        let data: Vec<PathBuf> = (0..g.below(4))
            .map(|_| PathBuf::from(*g.pick(&["/data/sous/x/y", "/data", "/mnt/rtkbase-ssd/a", "/", "/srv", "/data//sous/./x", "rel/x", "/mnt/a b\\040"])))
            .collect();
        let m = host::parse_mountinfo(&s);
        let ro = host::readonly_disks(&m, &data);
        let mut i = W::new();
        let mut o = W::new();
        i.x(s.as_bytes()).t(data.len());
        for d in &data {
            i.x(d.to_str().unwrap().as_bytes());
        }
        o.t(m.len());
        for x in &m {
            o.x(x.dev.as_bytes()).x(x.mount.as_bytes()).x(x.fstype.as_bytes()).x(x.source.as_bytes()).b(x.rw_here).b(x.rw_super);
        }
        o.t(ro.len());
        for x in &ro {
            o.x(x.mount.as_bytes());
        }
        c.case("sd_dg_mount", &i, &o);
    }
    // alimentation
    let flags = ["under_voltage", "under_voltage_occurred", "throttled", "freq_capped", "soft_temp_limit", "freq_capped_occurred"];
    for _ in 0..400 {
        let now = 1_762_855_200_000i64 + g.below(1 << 30) as i64;
        let p = host::Power {
            throttled: if g.chance(1, 2) { Some(g.below(1 << 20) as u32) } else { None },
            flags: (0..g.below(3)).map(|_| *g.pick(&flags)).collect(),
            rpi_volt_alarm: *g.pick(&[None, Some(true), Some(false)]),
            kernel_undervoltage: *g.pick(&[None, Some(0), Some(1), Some(7)]),
            kernel_last_ms: if g.chance(1, 2) { Some(now - g.below(7_200_000) as i64) } else { None },
        };
        let pi = g.chance(1, 2);
        let mut i = W::new();
        let mut o = W::new();
        i.x(&jo(&json!(p))).b(pi).t(now);
        o.x(&jo(&json!(host::power_check(&p, pi, now))));
        c.case("sd_dg_power", &i, &o);
    }
    // démarrages
    let tails = ["", "  \n", "systemd-shutdown[1]: Syncing", "Reached target System Reboot.", "kernel: panic", "JOURNAL STOPPED", "x\nreboot: Power down\n", "shutting down"];
    for _ in 0..400 {
        let now = 1_762_855_200_000i64 + g.below(1 << 32) as i64;
        let mut boots: Vec<host::Boot> = (0..g.below(24))
            .map(|k| host::Boot {
                id: format!("b{}", g.below(4)),
                started_ms: now - (k as i64 + 1) * 86_400_000,
                last_seen_ms: now - g.below(15 * 86_400_000) as i64,
                end: g.pick(&[None, Some("propre"), Some("brutale"), Some("inconnue")]).map(String::from),
            })
            .collect();
        let tail = *g.pick(&tails);
        let id = format!("b{}", g.below(5));
        let up = if g.chance(1, 4) { None } else { Some(g.below(1 << 24)) };
        let mut i = W::new();
        let mut o = W::new();
        i.x(&jo(&json!(boots))).x(tail.as_bytes()).x(id.as_bytes()).t(now);
        match up {
            Some(u) => i.t(u),
            None => i.none(),
        };
        o.x(host::boot_end(tail).as_bytes());
        let fresh = host::note_boot(&mut boots, &id, now - 1000, now);
        o.b(fresh).x(&jo(&json!(boots)));
        o.x(&jo(&json!(host::boots_check(&boots, up, now))));
        c.case("sd_dg_boots", &i, &o);
    }
    // Vec<Boot> relu (serde)
    let docs = [
        "[]", "", "{}", "[{\"id\":\"a\",\"started_ms\":1,\"last_seen_ms\":2}]", "[{\"id\":\"a\",\"started_ms\":1,\"last_seen_ms\":2,\"end\":null}]",
        "[{\"id\":\"a\",\"started_ms\":-1,\"last_seen_ms\":2,\"end\":\"brutale\",\"x\":[1]}]", "[[\"a\",1,2]]", "[[\"a\",1,2,\"propre\"]]",
        "[[\"a\",1]]", "[[\"a\",1,2,null,5]]", "[{\"id\":\"a\",\"id\":\"b\",\"started_ms\":1,\"last_seen_ms\":2}]",
        "[{\"id\":\"a\",\"started_ms\":1.0,\"last_seen_ms\":2}]", "[{\"id\":\"a\",\"started_ms\":9223372036854775808,\"last_seen_ms\":2}]",
        "[{\"id\":1,\"started_ms\":1,\"last_seen_ms\":2}]", "[{\"id\":\"a\",\"started_ms\":1,\"last_seen_ms\":2,\"end\":3}]", " [] ", "[] x",
        "[{\"started_ms\":1,\"last_seen_ms\":2}]", "\u{feff}[]",
    ];
    for d in docs {
        let mut i = W::new();
        let mut o = W::new();
        i.x(d.as_bytes());
        match serde_json::from_slice::<Vec<host::Boot>>(d.as_bytes()) {
            Ok(b) => o.x(&jo(&json!(b))),
            Err(_) => o.none(),
        };
        c.case("sd_dg_bootparse", &i, &o);
    }
    for l in ["configuration", "state", "recordings", "archives", "x", ""] {
        let mut i = W::new();
        let mut o = W::new();
        i.x(l.as_bytes());
        o.x(host::fr_label(l).as_bytes());
        c.case("sd_dg_frlabel", &i, &o);
    }
}

fn ecrire(p: &Path, s: &str) {
    std::fs::create_dir_all(p.parent().unwrap()).unwrap();
    std::fs::write(p, s).unwrap();
}

/// Arborescence /sys simulée : appareils USB (interfaces, pilotes), disques rattachés.
fn faux_sys(g: &mut Rng, root: &Path) -> Value {
    let _ = std::fs::remove_dir_all(root);
    let dev = root.join("devices/platform/usb1");
    let bus = root.join("bus/usb/devices");
    std::fs::create_dir_all(&bus).unwrap();
    std::fs::create_dir_all(root.join("block")).unwrap();
    let mut desc = vec![];
    for k in 0..g.below(6) {
        let port = if g.chance(1, 8) { format!("usb{k}") } else if g.chance(1, 10) { format!("1-{k}:1.0") } else { format!("1-{k}") };
        let d = dev.join(&port);
        std::fs::create_dir_all(&d).unwrap();
        std::os::unix::fs::symlink(&d, bus.join(&port)).unwrap();
        if g.chance(4, 5) {
            ecrire(&d.join("idVendor"), &format!("{:04x}\n", g.below(65536)));
            ecrire(&d.join("idProduct"), "5740\n");
        }
        if g.chance(1, 2) {
            ecrire(&d.join("manufacturer"), g.pick(&["u-blox AG", " ", "Ω"]));
        }
        if g.chance(1, 2) {
            ecrire(&d.join("product"), g.pick(&["ZED-F9P", "Disque", ""]));
        }
        ecrire(&d.join("bDeviceClass"), g.pick(&["09", "00", "ef"]));
        if g.chance(2, 3) {
            ecrire(&d.join("speed"), g.pick(&["480", "12", "5000.5", "x", "-3", "1e20"]));
        }
        if g.chance(2, 3) {
            ecrire(&d.join("bMaxPower"), g.pick(&["500mA", "100mAmA", "2mA", "x", "4294967296mA"]));
        }
        for j in 0..g.below(3) {
            let i = d.join(format!("{port}:1.{j}"));
            std::fs::create_dir_all(&i).unwrap();
            ecrire(&i.join("bInterfaceClass"), g.pick(&["08", "02", "ff", "0a"]));
            if g.chance(2, 3) {
                let drv = root.join("bus/usb/drivers").join(g.pick(&["uas", "usb-storage", "cdc_acm", "ftdi_sio", "option", "hub", "x"]));
                std::fs::create_dir_all(&drv).unwrap();
                std::os::unix::fs::symlink(&drv, i.join("driver")).unwrap();
            }
            if g.chance(1, 3) {
                let b = i.join(format!("host{j}/block/sd{}{}", (b'a' + k as u8) as char, j));
                std::fs::create_dir_all(&b).unwrap();
                std::os::unix::fs::symlink(&b, root.join("block").join(format!("sd{}{}", (b'a' + k as u8) as char, j))).unwrap();
                ecrire(&b.join("device/vendor"), "ATA ");
                ecrire(&b.join("device/model"), g.pick(&["Samsung SSD", ""]));
            }
        }
        desc.push(json!(port));
    }
    if g.chance(1, 3) {
        let b = root.join("devices/platform/mmc/block/mmcblk0");
        std::fs::create_dir_all(&b).unwrap();
        std::os::unix::fs::symlink(&b, root.join("block/mmcblk0")).unwrap();
    }
    json!(desc)
}

pub fn disques<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xd1aa);
    // arborescences gardées après la génération : le banc C les relit (mêmes chemins)
    let base = PathBuf::from("/tmp/essai-0/sd-oracle-diag");
    for k in 0..120 {
        let root = base.join(format!("sys{k}"));
        faux_sys(&mut g, &root);
        let usb = host::usb_devices(&root);
        // inventaire tiré
        let disks: Vec<Value> = (0..g.below(4))
            .map(|j| {
                let dev = g.pick(&["/dev/sda", "/dev/sdb", "/dev/mmcblk0", "/dev/nvme0n1", "/dev//dev/sda0"]).to_string();
                let vols: Vec<Value> = (0..g.below(3))
                    .map(|_| json!({"mount": g.pick(&["/", "/boot/firmware", "/mnt/ssd", "/srv/data", "/tmp", "/nonexistent-x"]), "free_bytes": 5}))
                    .collect();
                let mut d = json!({"device": dev, "kind": g.pick(&["SSD", "HDD", "SD", "eMMC", "NVMe", "unknown"]),
                                   "size_bytes": *g.pick(&[json!(0), json!(1u64 << 40), json!(null), json!(-1), json!(1.5)]),
                                   "volumes": vols, "smart": {"health": "ok"}});
                if j == 2 {
                    d["volumes"] = json!("x");
                }
                d
            })
            .collect();
        let placements: Vec<Value> = (0..g.below(4))
            .map(|_| json!({"kind": g.pick(&["SD", "eMMC", "SSD"]), "data": g.pick(&["recordings", "archives", "state", "configuration"]),
                            "device": g.pick(&["/dev/sda", "/dev/mmcblk0", "/dev/sdb"])}))
            .collect();
        let inv = if g.chance(1, 15) { json!(null) } else { json!({"disks": disks, "placements": placements}) };
        let mounts = host::parse_mountinfo(
            "1 0 8:1 / /mnt/ssd ro,relatime - ext4 /dev/sda1 rw\n2 0 8:2 / /srv/data rw - ext4 /dev/sdb1 ro\n3 0 179:2 / / rw - ext4 /dev/mmcblk0p2 rw",
        );
        let data: Vec<host::DataPath> = (0..g.below(4))
            .map(|_| {
                let (l, p) = *g.pick(&[("recordings", "enregistrements"), ("archives", "/srv/data/rinex"), ("state", "/var/lib/x"), ("configuration", "/etc/m")]);
                let rel = !p.starts_with('/');
                host::DataPath { label: l, path: PathBuf::from(p), relative: rel, abs: Path::new("/etc/m").join(p) }
            })
            .collect();
        let lines: Vec<kernel::Line> = (0..g.below(6)).map(|_| kernel::Line { at_ms: Some(5), priority: prio(&mut g), text: ligne(&mut g) }).collect();
        let ks = kernel::summarize(&lines);
        let (checks, dout) = host::storage_checks(&inv, &mounts, &usb, &data, &root, &ks);
        let mut i = W::new();
        let mut o = W::new();
        i.x(root.to_str().unwrap().as_bytes()).x(&jo(&inv)).t(data.len());
        for d in &data {
            i.x(d.label.as_bytes()).x(d.path.to_str().unwrap().as_bytes()).b(d.relative).x(d.abs.to_str().unwrap().as_bytes());
        }
        i.t(lines.len());
        for l in &lines {
            line_out(&mut i, l);
        }
        o.x(&jo(&json!(usb))).x(&jo(&json!(checks))).x(&jo(&json!(dout)));
        c.case("sd_dg_storage", &i, &o);
    }
}

/// Chaîne simulée pas à pas : `observe` à chaque pas, `evaluate` souvent.
pub fn recepteur<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xd1ab);
    let states = ["receiving", "receiving", "receiving", "connecting", "silent", "error", "absent", "disabled", "maintenance"];
    let labels = ["série /dev/ttyACM0 à 115200 bauds", "série /dev/null", "tcp 127.0.0.1:5000", "série  à x", "série /dev/ttyUSB0 à 9600 bauds"];
    let n_sc: usize = 120;
    for sc in 0..n_sc {
        let mut now = 1_762_855_200_000i64 + g.below(1 << 30) as i64;
        let ninp = g.below(3) as usize;
        let mut p = PipelineStatus {
            id: format!("ch{}", sc % 3),
            position_declared: false,
            active_input: if g.chance(1, 5) { None } else { Some(g.below(3) as usize) },
            inputs: (0..ninp).map(|k| InputStatus::new(labels[(sc + k) % labels.len()].to_string())).collect(),
            outputs: vec![],
            frames_out: 0,
            filtered: 0,
            rewritten: 0,
            injected: 0,
            standby_frames: 0,
            switches: 0,
            switch_times_ms: vec![],
            types: Default::default(),
            obs: Default::default(),
            sky: vec![],
            sky_position: None,
            autonomous_position: None,
            antenna_group: None,
            complete: None,
        };
        let _ = OutputStatus::new(String::new());
        let mut t = receiver::Track::default();
        let mut jumps: Vec<Event> = vec![];
        let steps = 20 + g.below(200) as usize;
        let mut i = W::new();
        let mut o = W::new();
        i.t(steps);
        let agents_all = json!([
            {"class": "flux.receiver_silent", "chains": [p.id.clone()], "level": "warning", "title": "Muet", "cause": "c1", "actions": ["a1", "a2"]},
            {"class": "signal.sats_low", "chains": ["autre", p.id.clone()], "level": "critical", "title": "Sats", "cause": "", "actions": ["a1"]},
            {"class": "signal.cn0_drop", "chains": [p.id.clone()], "level": "info", "title": "C/N0", "actions": [1, "a3"]},
            {"class": "flux.input_flapping", "chains": [p.id.clone()], "level": "x", "title": "Flap", "cause": "c4", "actions": []},
            {"class": "flux.unplugged_long", "chains": ["autre"], "level": "warning", "title": "Autre"},
            {"class": "signal.sys_missing:R", "chains": [p.id.clone()], "level": "warning"},
        ]);
        for k in 0..steps {
            now += *g.pick(&[5000i64, 5000, 5000, 30_000, 65_000, 900_000, 3_600_000]);
            for inp in p.inputs.iter_mut() {
                if g.chance(1, 20) {
                    inp.state = g.pick(&states);
                }
                if g.chance(3, 4) {
                    let b = g.below(5000);
                    inp.bytes += b;
                    if g.chance(4, 5) {
                        inp.frames += b / 100;
                        let m = if g.chance(1, 10) { 70_000 } else { 3000 };
                        inp.last_frame_ms = Some(now - g.below(m) as i64);
                    }
                    if g.chance(1, 5) {
                        inp.crc_errors += g.below(10);
                    }
                    if g.chance(1, 4) {
                        inp.discarded_bytes += g.below(2000);
                    }
                }
                if g.chance(1, 30) {
                    inp.connections += 1;
                }
                if g.chance(1, 40) {
                    inp.last_error = if g.chance(1, 2) { Some("ntrip://u:secret@h:2101/x refusé".into()) } else { None };
                }
                if g.chance(1, 10) {
                    inp.rx_health = Some(gnss_engine::rxhealth::RxHealth {
                        antenna: *g.pick(&[gnss_engine::rxhealth::Antenna::Ok, gnss_engine::rxhealth::Antenna::Short, gnss_engine::rxhealth::Antenna::Open,
                                           gnss_engine::rxhealth::Antenna::NoCurrent, gnss_engine::rxhealth::Antenna::Unknown]),
                        temperature_c: if g.chance(1, 2) { Some(g.below(900) as f64 / 10.0 - 20.0) } else { None },
                        cpu_load_pct: None,
                        cpu_overload: false,
                        jamming: None,
                        uptime_s: if g.chance(3, 4) { Some(if g.chance(1, 5) { g.below(100) as u32 } else { (k as u32) * 300 + g.below(10) as u32 }) } else { None },
                    });
                    inp.rx_health_ms = Some(now - g.below(200_000) as i64);
                    inp.antenna_seen_ok = g.chance(1, 2);
                }
            }
            if g.chance(1, 5) {
                p.obs.latency_ms = if g.chance(1, 6) { None } else { Some(if g.chance(1, 8) { g.below(20_000) as i64 - 2000 } else { 300 + g.below(300) as i64 }) };
            }
            if g.chance(1, 4) {
                let sys = g.pick(&["G", "R", "E", "C"]).to_string();
                p.obs.satellites.insert(sys, if g.chance(1, 3) { 0 } else { g.below(14) as usize });
            }
            if g.chance(1, 6) {
                p.obs.position_source = *g.pick(&[None, Some("declared"), Some("injected"), Some("receiver")]);
            }
            if g.chance(1, 3) {
                let ty = *g.pick(&[1074u16, 1084, 1094, 1124, 1005, 1006, 1019, 1020, 1045, 1042, 1046, 1230, 1077, 1137]);
                p.types.insert(ty, TypeStat { count: 1, last_ms: now - g.below(1_000_000) as i64 });
            }
            if g.chance(1, 8) {
                p.sky = (0..g.below(9))
                    .map(|j| station_core::sky::SatView {
                        sat: format!("G{j:02}"),
                        sys: "G".into(),
                        az: None,
                        el: if g.chance(1, 5) { None } else { Some(g.below(90) as f64) },
                        cnr: (0..g.below(3)).map(|_| (g.pick(&["1C", "1W", "2W", "5Q", "1X"]).to_string(), if g.chance(1, 10) { 0.0 } else { 20.0 + g.below(300) as f64 / 10.0 })).collect(),
                    })
                    .collect();
            }
            if g.chance(1, 40) {
                jumps.push(Event { at_ms: now - g.below(4_000_000) as i64, kind: "clock_jump", text: "l'heure a sauté de +5 s".into() });
            }
            t.observe(&p, now);
            i.x(&jo(&pipe_json(&p))).t(now);
            let eval = g.chance(1, 5) || k == steps - 1;
            i.b(eval);
            if eval {
                let agents: Vec<Value> = agents_all.as_array().unwrap().iter().filter(|_| g.chance(1, 3)).cloned().collect();
                let usb = match g.below(3) {
                    0 => None,
                    1 => Some(receiver::UsbLink { port: "1-1.2".into(), product: "u-blox ZED".into(), speed_mbps: Some(12) }),
                    _ => Some(receiver::UsbLink { port: "1-1.3".into(), product: String::new(), speed_mbps: None }),
                };
                let kl: Vec<kernel::Line> = (0..g.below(5))
                    .map(|_| kernel::Line {
                        at_ms: if g.chance(1, 4) { None } else { Some(now - g.below(100_000_000) as i64) },
                        priority: prio(&mut g),
                        text: g.pick(&["usb 1-1.2: USB disconnect, device number 5", "usb 1-1.2: device descriptor read/64, error -71",
                                       "usb 1-1.2: reset high-speed USB device number 3", "usb 1-1.3: USB disconnect"]).to_string(),
                    })
                    .collect();
                let checks = receiver::evaluate(&p, &mut t, now, &agents, usb.as_ref(), &kl, &jumps);
                i.x(&jo(&json!(agents))).x(&jo(&json!(usb))).t(kl.len());
                for l in &kl {
                    line_out(&mut i, l);
                }
                i.x(&jo(&json!(jumps)));
                o.x(&jo(&json!(checks)));
                if k == steps - 1 {
                    o.x(&jo(&json!(t.events.iter().collect::<Vec<_>>())));
                } else {
                    o.t(t.events.len());
                }
                match t.receiving_since {
                    Some(x) => o.t(x),
                    None => o.none(),
                };
            }
        }
        c.case("sd_dg_rx", &i, &o);
    }
    // fonctions pures du récepteur
    for l in ["série /dev/ttyACM0 à 115200 bauds", "série ", "série à x", "série /dev/x à y à z", "serie /dev/x", "tcp x", "série  à "] {
        let mut i = W::new();
        let mut o = W::new();
        i.x(l.as_bytes());
        match receiver::serial_device(l) {
            Some(x) => o.x(x.as_bytes()),
            None => o.none(),
        };
        c.case("sd_dg_serial", &i, &o);
    }
    for ty in 1000u16..1240 {
        let mut i = W::new();
        let mut o = W::new();
        i.t(ty);
        o.x(receiver::msm_sys(ty).map(|c| c.to_string()).unwrap_or_default().as_bytes());
        o.x(receiver::eph_sys(ty).map(|c| c.to_string()).unwrap_or_default().as_bytes());
        c.case("sd_dg_msm", &i, &o);
    }
    let _ = (Check::new("a", "b"), VecDeque::<u8>::new(), BTreeMap::<u8, u8>::new());
}

fn pipe_json(p: &PipelineStatus) -> Value {
    json!({
        "id": p.id, "active": p.active_input,
        "inputs": p.inputs.iter().map(|i| json!({
            "label": i.label, "state": i.state, "bytes": i.bytes, "frames": i.frames, "crc": i.crc_errors, "disc": i.discarded_bytes,
            "last": i.last_frame_ms, "conn": i.connections, "err": i.last_error,
            "health": i.rx_health.map(|h| json!({"ant": format!("{:?}", h.antenna), "temp": h.temperature_c, "up": h.uptime_s})),
            "health_ms": i.rx_health_ms, "seen_ok": i.antenna_seen_ok,
        })).collect::<Vec<_>>(),
        "lat": p.obs.latency_ms, "sats": p.obs.satellites, "pos": p.obs.position_source,
        "types": p.types.iter().map(|(k, v)| json!([k, v.last_ms])).collect::<Vec<_>>(),
        "sky": p.sky.iter().map(|s| json!({"el": s.el, "cnr": s.cnr.iter().map(|(k, v)| json!([k, v])).collect::<Vec<_>>()})).collect::<Vec<_>>(),
    })
}

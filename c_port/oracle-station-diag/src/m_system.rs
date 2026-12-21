//! Parité de `system.rs` (journal en mémoire, filtres, texte, demande d'alimentation, page
//! Système, chien de garde, `sd_notify`) et de `crates/storage_inventory.rs` /
//! `storage_control.rs` (inventaire des disques sur des arborescences simulées, SMART, commandes
//! du contrôleur de stockage).
//!
//! `system::logs`, `logs_text`, `request_power`, `info`, `watchdog_info`, `sd_notify`,
//! `storage_inventory::collect`, `storage_control::Command::body`, `safe_reply` sont appelés tels
//! quels. Recopiés : l'entrée gardée par `LogLayer::on_event` (heure donnée, message masqué par
//! `system::redact`), `storage_inventory::smart_health` (privée).

use std::io::Write;
use std::path::{Path, PathBuf};

use serde_json::{json, Value};
use station_core::system;

use crate::tok::{Corpus, Rng, W};

fn push_log(at: &str, level: &str, target: &str, message: &str) {
    let line = json!({ "at_utc": at, "level": level, "target": target, "message": system::redact(message) });
    let mut q = system::LOGS.lock().unwrap();
    if q.len() >= system::LOG_MAX {
        q.pop_front();
    }
    q.push_back(line);
}

const MOTS: &[&str] = &[
    "démarrage", "caster EXA1 coupé", "port absent", "EXA1 relié", "ΣΟΦΟΣ", "ΟΔΟΣ ΣΑΣ", "Σ", "ΑΣ b", "ὈΔΥΣΣΕΎΣ", "İstanbul",
    "code NBV83-8TTQN", "ABCDE-FGHJK.", "XABCDE-FGHJK", "ﬃ ligature", "ǅ titre", "ß straße", "Ꭰ cherokee", "x\u{345}Σ",
    "A\u{307}Σ\u{300}", "a'Σ", "a.Σ.b", "ΣΣΣ", "  ", "", "\u{10400}Σ", "ΑΣ\u{1F600}",
];
const CIBLES: &[&str] = &["station_core::api", "station_core::output", "station_core::hub", "noyau", "SERVICE Σ"];
const NIVEAUX: &[&str] = &["error", "warn", "info", "debug", "trace"];

pub fn logs<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5157e3);
    for sc in 0..60 {
        system::LOGS.lock().unwrap().clear();
        let mut i = W::new();
        let mut o = W::new();
        let n_ev = match sc % 6 {
            0 => 0,
            1 => 2100 + g.below(200) as usize,
            _ => 1 + g.below(60) as usize,
        };
        i.t(n_ev);
        for k in 0..n_ev {
            let at = format!("2026-11-21T10:{:02}:{:02}.{:03}Z", k / 60 % 60, k % 60, k % 1000);
            let lv = *g.pick(NIVEAUX);
            let tg = *g.pick(CIBLES);
            let mut m = String::new();
            for _ in 0..1 + g.below(3) {
                if !m.is_empty() {
                    m.push(' ');
                }
                m.push_str(g.pick(MOTS));
            }
            if n_ev > 1000 {
                m = format!("{m} {k}");
            }
            i.x(at.as_bytes()).t(lv).x(tg.as_bytes()).x(m.as_bytes());
            push_log(&at, lv, tg, &m);
        }
        let nq = 1 + g.below(8);
        i.t(nq);
        for _ in 0..nq {
            let n = match g.below(4) {
                0 => 0,
                1 => 1 + g.below(5) as usize,
                2 => 300,
                _ => system::LOG_MAX,
            };
            let lv = *g.pick(&["error", "warn", "info", "debug", "trace", "", "WARN", "x"]);
            let q = match g.below(5) {
                0 => String::new(),
                1 => g.pick(MOTS).to_string(),
                2 => g.pick(MOTS).to_lowercase(),
                3 => g.pick(&["σ", "ς", "exa1", "ΣΑΣ", "Σ", "api", "service σ", "i̇stanbul", "ss", "•••"]).to_string(),
                _ => g.pick(CIBLES).to_uppercase(),
            };
            i.t(n).x(lv.as_bytes()).x(q.as_bytes());
            o.x(serde_json::to_string(&system::logs(n, lv, &q)).unwrap().as_bytes());
        }
        o.x(system::logs_text().as_bytes());
        c.case("sd_logs", &i, &o);
    }
    // to_lowercase complet (sigma final) sur des textes tirés.
    let pool: Vec<char> = "ΣΑΒΓσςaA .'\u{300}\u{345}\u{307}ǅİ1ΣXx-_\u{10400}\u{1F600}ß\u{3c3}\u{2019}·:".chars().collect();
    for _ in 0..4000 {
        let n = g.below(12) as usize;
        let s: String = (0..n).map(|_| *g.pick(&pool)).collect();
        let mut i = W::new();
        let mut o = W::new();
        i.x(s.as_bytes());
        o.x(s.to_lowercase().as_bytes());
        c.case("sd_lower", &i, &o);
    }
}

pub fn power<O: Write>(c: &mut Corpus<O>) {
    let d = std::env::temp_dir().join(format!("sd-oracle-power-{}", std::process::id()));
    for what in ["reboot", "poweroff", "", "x", "Reboot", "reboot\n", "é", "poweroff ", "halt"] {
        let mut i = W::new();
        let mut o = W::new();
        i.x(what.as_bytes());
        match system::request_power(&d, what) {
            Ok(()) => o.t("ok"),
            Err(e) => o.t("err").x(format!("{e:#}").as_bytes()),
        };
        c.case("sd_power", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&d);
}

pub fn watchdog<O: Write>(c: &mut Corpus<O>) {
    for (sock, usec) in [
        (None, None),
        (Some("/run/x"), None),
        (Some(""), Some("120000000")),
        (None, Some("120000000")),
        (Some("@abstrait"), Some("")),
        (None, Some("abc")),
        (None, Some("+5000000")),
        (None, Some("-1")),
        (None, Some("18446744073709551615")),
        (None, Some("18446744073709551616")),
        (None, Some(" 1")),
        (None, Some("999999")),
    ] {
        let mut i = W::new();
        let mut o = W::new();
        match sock {
            Some(s) => {
                std::env::set_var("NOTIFY_SOCKET", s);
                i.x(s.as_bytes())
            }
            None => {
                std::env::remove_var("NOTIFY_SOCKET");
                i.none()
            }
        };
        match usec {
            Some(s) => {
                std::env::set_var("WATCHDOG_USEC", s);
                i.x(s.as_bytes())
            }
            None => {
                std::env::remove_var("WATCHDOG_USEC");
                i.none()
            }
        };
        o.x(serde_json::to_string(&system::watchdog_info()).unwrap().as_bytes());
        c.case("sd_watchdog", &i, &o);
    }
    std::env::remove_var("NOTIFY_SOCKET");
    std::env::remove_var("WATCHDOG_USEC");
    // sd_notify : datagramme reçu sur un socket nommé ou abstrait.
    for (k, state) in ["READY=1", "WATCHDOG=1", "STATUS=é ok", ""].iter().enumerate() {
        for abstrait in [false, true] {
            let mut i = W::new();
            let mut o = W::new();
            let name = format!("sd-oracle-notify-{}-{k}-{abstrait}", std::process::id());
            let path = std::env::temp_dir().join(&name);
            let _ = std::fs::remove_file(&path);
            use std::os::linux::net::SocketAddrExt;
            let sock = if abstrait {
                let a = std::os::unix::net::SocketAddr::from_abstract_name(name.as_bytes()).unwrap();
                std::os::unix::net::UnixDatagram::bind_addr(&a).unwrap()
            } else {
                std::os::unix::net::UnixDatagram::bind(&path).unwrap()
            };
            sock.set_read_timeout(Some(std::time::Duration::from_secs(2))).unwrap();
            let env = if abstrait { format!("@{name}") } else { path.display().to_string() };
            std::env::set_var("NOTIFY_SOCKET", &env);
            system::sd_notify(state);
            std::env::remove_var("NOTIFY_SOCKET");
            let mut buf = [0u8; 256];
            let r = sock.recv(&mut buf);
            i.b(abstrait).x(state.as_bytes());
            match r {
                Ok(n) => o.x(&buf[..n]),
                Err(_) => o.none(),
            };
            let _ = std::fs::remove_file(&path);
            c.case("sd_notify", &i, &o);
        }
    }
}

/// Champs de `info` propres au processus (masqués) : `pid`, `executable`, `uptime_s`.
pub fn masque_info(v: &mut Value) {
    for k in ["pid", "executable", "uptime_s"] {
        if v.get(k).is_some() {
            v[k] = json!("<masqué>");
        }
    }
}

pub fn info<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x1f0);
    let base = std::env::temp_dir().join(format!("sd-oracle-info-{}", std::process::id()));
    for sc in 0..40 {
        let _ = std::fs::remove_dir_all(&base);
        let state = base.join("etat");
        std::fs::create_dir_all(&state).unwrap();
        let mut i = W::new();
        let mut o = W::new();
        // bin/ : versions (dossiers), liens current/previous, fichiers, history.
        let with_bin = sc % 5 != 0;
        i.b(with_bin);
        if with_bin {
            let bin = state.join("bin");
            std::fs::create_dir_all(&bin).unwrap();
            let names = ["0.9.0", "1.0.0", "history", "zz", "a b", "é", "0.10.0"];
            let mut made = Vec::new();
            for n in names {
                if g.chance(2, 3) {
                    std::fs::create_dir_all(bin.join(n)).unwrap();
                    made.push(n);
                }
            }
            let fich = g.chance(1, 2);
            if fich {
                std::fs::write(bin.join("fichier"), "x").unwrap();
            }
            i.t(made.len());
            for n in &made {
                i.x(n.as_bytes());
            }
            i.b(fich);
            let links: [(&str, String); 3] = [
                ("current", format!("{}/", g.pick(&["0.9.0", "1.0.0", "../bin/1.0.0", "/abs/2.0.0", "x/..", ".", "a/./"]))),
                ("previous", g.pick(&["0.9.0", "1.0.0/.", "inexistant", "..", "/"]).to_string()),
                ("lien-vers-dossier", "1.0.0".to_string()),
            ];
            let mut nl = 0;
            let mut li = W::new();
            for (name, target) in links.iter() {
                if g.chance(3, 4) {
                    let t = target.trim_end_matches('/').to_string();
                    let t = if t.is_empty() { "/".to_string() } else { t };
                    std::os::unix::fs::symlink(&t, bin.join(name)).unwrap();
                    li.x(name.as_bytes()).x(t.as_bytes());
                    nl += 1;
                }
            }
            i.t(nl).raw(li.as_str());
        }
        let started = match sc % 4 {
            0 => 1_793_440_800_123i64,
            1 => -5,
            2 => i64::MAX,
            _ => g.below(1 << 45) as i64,
        };
        let inv = g.chance(1, 3);
        if inv {
            std::env::set_var("INVOCATION_ID", "abc");
        } else {
            std::env::remove_var("INVOCATION_ID");
        }
        let master = g.chance(1, 2);
        let cfgp = PathBuf::from(if g.chance(1, 2) { "/etc/rtkc-station/station.toml" } else { "station é.toml" });
        i.t(started).b(inv).b(master).x(cfgp.display().to_string().as_bytes());
        let ed = if master { station_core::Edition::Master } else { station_core::Edition::Station };
        let mut v = system::info(&state, &cfgp, ed, started);
        masque_info(&mut v);
        // state_dir : chemin propre à chaque programme, remplacé.
        v["state_dir"] = json!("<etat>");
        o.x(serde_json::to_string(&v).unwrap().as_bytes());
        c.case("sd_info", &i, &o);
    }
    std::env::remove_var("INVOCATION_ID");
    let _ = std::fs::remove_dir_all(&base);
}

/// `storage_inventory::smart_health` (recopiée : privée).
fn smart_health(bytes: &[u8], code: i32) -> &'static str {
    let Ok(v) = serde_json::from_slice::<Value>(bytes) else {
        return "unknown";
    };
    if code < 0 || code & 7 != 0 {
        return "unknown";
    }
    match v["smart_status"]["passed"].as_bool() {
        Some(false) => "failed",
        Some(true) if code & 248 != 0 => "warning",
        Some(true) => "passed",
        None => "unknown",
    }
}

/// Capacités relevées par `statvfs` : elles changent d'un instant à l'autre, masquées.
pub fn masque_capacites(v: &mut Value) {
    if let Some(ds) = v["disks"].as_array_mut() {
        for d in ds {
            if let Some(vs) = d["volumes"].as_array_mut() {
                for x in vs {
                    for k in ["total_bytes", "free_bytes", "used_pct"] {
                        if !x[k].is_null() {
                            x[k] = json!("<mesure>");
                        }
                    }
                }
            }
        }
    }
}

fn arbre(d: &Path, spec: &[(String, Vec<u8>)], links: &[(String, String)]) {
    for (p, b) in spec {
        let f = d.join(p);
        if p.ends_with('/') {
            std::fs::create_dir_all(&f).unwrap();
        } else {
            std::fs::create_dir_all(f.parent().unwrap()).unwrap();
            std::fs::write(&f, b).unwrap();
        }
    }
    for (l, t) in links {
        let f = d.join(l);
        std::fs::create_dir_all(f.parent().unwrap()).unwrap();
        std::os::unix::fs::symlink(t, f).unwrap();
    }
}

pub fn storage<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5704);
    // Petit tmpfs neuf monté par station-diag/tests/mesure-fixe.sh : la place libre mesurée et
    // donc l'alerte ne dépendent que de l'arbre de l'essai, pas du disque de la machine.
    let dossier = std::env::var_os("SD_STOCKAGE_DOSSIER")
        .filter(|d| !d.is_empty())
        .expect("sd_storage : SD_STOCKAGE_DOSSIER absent (lancer par station-diag/tests/mesure-fixe.sh)");
    let base = PathBuf::from(dossier).join(format!("sd-oracle-storage-{}", std::process::id()));
    for sc in 0..80 {
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&base).unwrap();
        let mut spec: Vec<(String, Vec<u8>)> = Vec::new();
        let mut links: Vec<(String, String)> = Vec::new();
        let types = ["SD", "MMC", "", "SD \n", "sd", "\u{a0}SD"];
        let disks = [("mmcblk0", "179:0"), ("sda", "8:0"), ("nvme0n1", "259:0"), ("loop0", "7:0"), ("sdb", "8:16"), ("zram0", "252:0"), ("ram1", "1:1")];
        let mut used_devs = Vec::new();
        if sc % 9 != 0 {
            for (k, (name, dev)) in disks.iter().enumerate() {
                if k > 0 && g.chance(1, 3) {
                    continue;
                }
                let p = format!("sys/block/{name}/");
                spec.push((p.clone(), vec![]));
                if g.chance(3, 4) {
                    spec.push((format!("{p}device/type"), g.pick(&types).as_bytes().to_vec()));
                }
                if g.chance(3, 4) {
                    spec.push((format!("{p}queue/rotational"), g.pick(&["0", "1", " 0\n", "2"]).as_bytes().to_vec()));
                }
                if g.chance(1, 2) {
                    spec.push((format!("{p}device/model"), g.pick(&["Samsung SSD 870", "ssd", "USB Disk", "\u{0}"]).as_bytes().to_vec()));
                }
                spec.push((format!("{p}dev"), format!("{dev}\n").into_bytes()));
                let size = match g.below(5) {
                    0 => "".to_string(),
                    1 => "abc".to_string(),
                    2 => "36028797018963968".to_string(),
                    3 => "36028797018963967".to_string(),
                    _ => format!("{}", g.below(1 << 30)),
                };
                spec.push((format!("{p}size"), size.into_bytes()));
                if g.chance(1, 2) {
                    spec.push((format!("{p}diskseq"), format!("{}", g.below(40)).into_bytes()));
                }
                // partitions
                for j in 1..=g.below(3) {
                    let pn = format!("{name}p{j}");
                    spec.push((format!("{p}{pn}/partition"), b"1".to_vec()));
                    let (maj, min) = dev.split_once(':').unwrap();
                    let pd = format!("{maj}:{}", min.parse::<u32>().unwrap() + j as u32);
                    spec.push((format!("{p}{pn}/dev"), pd.clone().into_bytes()));
                    used_devs.push(pd);
                }
                if g.chance(1, 4) {
                    spec.push((format!("{p}pas-partition/dev"), b"9:9".to_vec()));
                }
                used_devs.push(dev.to_string());
            }
        }
        // racine et montages
        spec.push(("root/".into(), vec![]));
        let points = ["/", "/ssd", "/media/a b", "/data", "/ssd/archive", "/boot"];
        let mut mi = String::new();
        let mut made_points = Vec::new();
        for (k, mp) in points.iter().enumerate() {
            if k > 0 && g.chance(1, 3) {
                continue;
            }
            let dev = if !used_devs.is_empty() && g.chance(5, 6) { g.pick(&used_devs).clone() } else { "0:42".into() };
            let esc = mp.replace(' ', "\\040");
            let opts = g.pick(&["rw,relatime", "ro,noatime", "rw", "rwx", "ro"]);
            mi.push_str(&format!("{} 1 {dev} / {esc} {opts} shared:1 - ext4 /dev/x rw\n", 20 + k));
            if g.chance(4, 5) && *mp != "/" {
                spec.push((format!("root{mp}/"), vec![]));
            }
            made_points.push(*mp);
        }
        if g.chance(1, 4) {
            mi.push_str("court 1 2\n\n");
        }
        if g.chance(1, 6) {
            mi = String::from_utf8_lossy(&[0xff, 0xfe]).into_owned();
        }
        spec.push(("mounts".into(), mi.clone().into_bytes()));
        if g.chance(2, 3) {
            spec.push(("root/proc/sys/kernel/random/boot_id".into(), b"0f1e2d3c-aaaa-bbbb-cccc-1234567890ab\n".to_vec()));
        }
        // chemins importants
        spec.push(("root/state/".into(), vec![]));
        if made_points.contains(&"/ssd") {
            spec.push(("root/ssd/archive/".into(), vec![]));
            links.push(("root/archives".into(), "ssd/archive".into()));
        }
        links.push(("root/boucle".into(), "boucle".into()));
        let imp: Vec<(&'static str, PathBuf)> = vec![
            ("state", PathBuf::from("/state")),
            ("archives", PathBuf::from("/archives")),
            ("missing", PathBuf::from("/missing")),
            ("recordings", PathBuf::from("data/rec")),
            ("configuration", PathBuf::from("/")),
            ("boucle", PathBuf::from("/boucle")),
            ("double", PathBuf::from("//ssd//archive/.")),
        ];
        arbre(&base, &spec, &links);
        let mut i = W::new();
        let mut o = W::new();
        i.t(spec.len());
        for (p, b) in &spec {
            i.x(p.as_bytes()).x(b);
        }
        i.t(links.len());
        for (l, t) in &links {
            i.x(l.as_bytes()).x(t.as_bytes());
        }
        let sysd = if sc % 13 == 5 { base.join("absent") } else { base.join("sys") };
        i.b(sc % 13 == 5);
        let mut v = station_core::storage_inventory::collect(&sysd, &base.join("mounts"), &base.join("root"), &imp);
        masque_capacites(&mut v);
        o.x(serde_json::to_string(&v).unwrap().as_bytes());
        c.case("sd_storage", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&base);
    // smart_health
    let mut g = Rng(0x53a7);
    let bodies = [
        r#"{"smart_status":{"passed":true}}"#,
        r#"{"smart_status":{"passed":false}}"#,
        r#"{"smart_status":{}}"#,
        "{}",
        "",
        "pas du json",
        r#"{"smart_status":{"passed":1}}"#,
        r#"{"smart_status":{"passed":true}} x"#,
        "[1]",
    ];
    for _ in 0..400 {
        let b = g.pick(&bodies);
        let code = match g.below(4) {
            0 => -1,
            1 => g.below(8) as i32,
            2 => (g.below(32) as i32) << 3,
            _ => g.below(256) as i32,
        };
        let mut i = W::new();
        let mut o = W::new();
        i.x(b.as_bytes()).t(code);
        o.t(smart_health(b.as_bytes(), code));
        c.case("sd_smart", &i, &o);
    }
    // storage_control : Command (désérialisée), body, safe_reply.
    let tok64 = "a".repeat(64);
    let cmds = [
        json!({"command":"status"}),
        json!({"command":"status","target":"ssd"}),
        json!({"command":"preview","dataset":"archives","target":"ssd-one"}),
        json!({"command":"preview","dataset":"../database","target":"ssd"}),
        json!({"command":"preview","dataset":"","target":"ssd"}),
        json!({"command":"preview","dataset":"a".repeat(65),"target":"ssd"}),
        json!({"command":"preview","dataset":"a".repeat(64),"target":"b"}),
        json!({"command":"preview","dataset":"é","target":"b"}),
        json!({"command":"apply","plan_token":tok64,"confirmed":true}),
        json!({"command":"apply","plan_token":tok64,"confirmed":false}),
        json!({"command":"apply","plan_token":"A".repeat(64),"confirmed":true}),
        json!({"command":"apply","plan_token":"a".repeat(63),"confirmed":true}),
        json!({"command":"apply","plan_token":tok64}),
        json!({"command":"autre"}),
        json!({"command":"status","confirmed":null}),
    ];
    for cmd in cmds {
        let mut i = W::new();
        let mut o = W::new();
        let s = cmd.to_string();
        i.x(s.as_bytes());
        let c2: station_core::storage_control::Command = serde_json::from_value(cmd).unwrap();
        match c2.body() {
            Ok(b) => o.x(b.to_string().as_bytes()),
            Err(_) => o.none(),
        };
        c.case("sd_storage_cmd", &i, &o);
    }
    let replies = [
        ("status", json!({"available":true,"phase":"idle","datasets":[{"id":"archives","path":"PRIVATE"}],"targets":[{"id":"ssd-one","kind":"ssd","free_bytes":500,"path":"P"}]})),
        ("status", json!({"available":"oui","phase":"applied","datasets":[],"targets":[]})),
        ("status", json!({"available":true,"phase":"autre","datasets":[],"targets":[]})),
        ("status", json!({"available":true,"phase":"idle","datasets":[{"id":"a"},{"id":"a"}],"targets":[]})),
        ("status", json!({"available":true,"phase":"idle","datasets":[{"id":"a"}],"targets":[{"id":"t","kind":"hdd","free_bytes":1}]})),
        ("status", json!({"available":true,"phase":"idle","datasets":[{"id":"a"}],"targets":[{"id":"t","kind":"ssd","free_bytes":-1}]})),
        ("status", json!({"available":true,"phase":"idle","datasets":[{"id":"a/b"}],"targets":[]})),
        ("status", json!({"available":true,"phase":"idle","targets":[]})),
        ("status", json!({"available":true,"phase":"idle","datasets":(0..129).map(|k| json!({"id":format!("d{k}")})).collect::<Vec<_>>(),"targets":[]})),
        ("preview", json!({"plan_token":"b".repeat(64),"files":3,"bytes":4096})),
        ("preview", json!({"plan_token":"b".repeat(64),"files":3})),
        ("preview", json!({"plan_token":"xyz","files":3,"bytes":1})),
        ("apply", json!({"phase":"switching","original_retained":true})),
        ("apply", json!({"phase":"switching","original_retained":1})),
        ("apply", json!({"phase":3})),
        ("autre", json!({})),
        ("status", Value::Null),
    ];
    for (cmd, v) in replies {
        let mut i = W::new();
        let mut o = W::new();
        i.x(cmd.as_bytes()).x(v.to_string().as_bytes());
        match station_core::storage_control::safe_reply(cmd, v) {
            Ok(r) => o.x(r.to_string().as_bytes()),
            Err(_) => o.none(),
        };
        c.case("sd_storage_reply", &i, &o);
    }
}

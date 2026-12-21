//! Parité de `firmware_unicore.rs` : `pkg_product`, `load_pkg` sur un vrai dossier,
//! `Version::parse` et `build`, `packet`, `Report` (serde) et la ligne de journal de
//! `rtkc-station --upgrade-firmware` (crates/station/src/lib.rs, reprise ici telle quelle),
//! puis `version` et `upgrade` sur la liaison simulée de m_firmware.rs (fin de script = fin de
//! flux). `upgrade` dort 50 ms avant les paquets et 1 s avant chaque relecture : les cas tournent
//! en même temps (JoinSet), restart_timeout nul.

use std::collections::VecDeque;
use std::io::Write;
use std::time::Duration;

use station_core::firmware::sha256_hex;
use station_core::firmware_unicore::{load_pkg, packet, pkg_product, test_pkg, upgrade, version, Options, PkgFile, Report, Version};

use crate::disque;
use crate::m_firmware::{masque_date, masque_ms, Mock};
use crate::tok::{Corpus, Rng, W};

pub fn journal_line(device: &str, report: &Report) -> serde_json::Value {
    serde_json::json!({
        "at_utc": chrono_now(),
        "device": device, "file": report.file, "size": report.size, "sha256": report.sha256,
        "product": report.product,
        "before": report.before.as_ref().map(|v| v.firmware.clone()),
        "after": report.after.as_ref().map(|v| v.firmware.clone()),
        "packets": report.packets, "resent": report.resent, "bytes_sent": report.bytes_sent,
        "verified": report.verified, "ok": report.ok, "message": report.message,
    })
}

fn chrono_now() -> String {
    // Masquée à la comparaison : la forme suffit.
    "2026-01-01T00:00:00Z".to_string()
}

fn entete(g: &mut Rng) -> Vec<u8> {
    let mut v = vec![0u8; *g.pick(&[0usize, 4, 0xBF, 0xC0, 0xC0, 0xC0, 0x200])];
    if v.len() >= 4 && !g.chance(1, 8) {
        v[..4].copy_from_slice(&[0xA5, 0xA4, 0xA3, 0xA2]);
    }
    if v.len() >= 0xC0 {
        let nom: &[u8] = g.pick(&[
            b"UM980".as_slice(), b"UM982", b"", b"UM 98", b"um980x", b"\xc3\xa9", b"A", b"UM980-", b"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789",
        ]);
        let n = nom.len().min(0xC0 - 0x9C);
        v[0x9C..0x9C + n].copy_from_slice(&nom[..n]);
        if g.chance(1, 6) {
            for b in &mut v[0x9C + n..0xC0] {
                *b = b'Z';
            }
        }
        if g.chance(1, 10) {
            let at = 0x9C + g.below(36) as usize;
            v[at] = g.below(256) as u8;
        }
    }
    v
}

pub fn pures(c: &mut Corpus<impl Write>) {
    let mut g = Rng(0x0c0e_0001);
    for _ in 0..3000 {
        let b = entete(&mut g);
        let mut i = W::new();
        i.x(&b);
        let mut o = W::new();
        match pkg_product(&b) {
            Some(p) => o.b(true).x(p.as_bytes()),
            None => o.b(false),
        };
        c.case("smj_fwu_product", &i, &o);
    }
    const FR: &[&[u8]] = &[
        b"#VERSIONA,COM1,0,97.0,FINE,2290,375490,0,0,18,813;\"UM980\",\"R4.10Build11833\",\"ff3b\",\"2023/01/19\"*a2d9\r\n",
        b"#VERSIONA,COM1;\"UM982\",\"R4.10Build\"\r\n", b"#VERSIONA;UM980,R4.10Build99999999999999999999\n",
        b"#VERSIONA;\" UM980 \",\"\"\"Build7\"\"\"\n", b"#VERSIONA;\"\",\"x\"\r\n", b"#VERSIONA;onlymodel\r\n", b"junk#VERSIONA;a;b,c\n",
        b"#versiona;\"UM980\",\"x\"\n", b"#VERSIONA\n", b"\xff\xfe", b"\r\n", b"$devicename,COM1*67\r\n", b"#VERSIONA;\xc2\xa0m\xc2\xa0,Build+12\n",
        b"#VERSIONA;m,Build0012x\n", b"#VERSIONA;m,BuildBuild5\n", b"#VERSIONA,a;\"UM980\" , \" R4.10Build20739 \" ,z\r\n",
        b"#VERSIONA;m,f", b"#VERSIONA;m,\xe2\x80\x83Build3\xe2\x80\x83\n",
    ];
    for _ in 0..4000 {
        let mut t = Vec::new();
        for _ in 0..g.below(5) {
            t.extend_from_slice(g.pick(FR));
        }
        let s = String::from_utf8_lossy(&t);
        let mut i = W::new();
        i.x(&t);
        let mut o = W::new();
        match Version::parse(&s) {
            Some(v) => o.b(true).x(v.model.as_bytes()).x(v.firmware.as_bytes()).ou(v.build()),
            None => o.b(false),
        };
        c.case("smj_fwu_version", &i, &o);
    }
    for _ in 0..1500 {
        let seq = g.below(256) as u8;
        let l = *g.pick(&[0usize, 1, 10, 1023, 1024, 1025, 1100]);
        let l = if g.chance(1, 3) { g.below(1101) as usize } else { l };
        let data = g.bytes(l);
        let mut i = W::new();
        i.t(seq).x(&data);
        let mut o = W::new();
        o.x(&packet(seq, &data));
        c.case("smj_fwu_packet", &i, &o);
    }
}

fn opt_v(g: &mut Rng) -> Option<Version> {
    if g.chance(1, 3) {
        None
    } else {
        Some(Version {
            model: g.pick(&["UM980", "", "é\"\u{0}"]).to_string(),
            firmware: g.pick(&["R4.10Build11833", "", "\u{2028}"]).to_string(),
        })
    }
}

pub fn rapport(c: &mut Corpus<impl Write>) {
    let mut g = Rng(0x0c0e_0002);
    for _ in 0..1500 {
        let r = Report {
            file: g.pick(&["", "a.pkg", "é\"\\\n\u{1}.pkg"]).to_string(),
            size: g.next() >> g.below(64),
            sha256: g.pick(&["", "00ff", "x\"y"]).to_string(),
            product: g.pick(&["UM980", "", "\u{7f}"]).to_string(),
            before: opt_v(&mut g),
            menu_ms: if g.chance(1, 2) { Some(g.next() >> g.below(64)) } else { None },
            packets: g.next() as u32 >> g.below(32),
            resent: g.next() as u32 >> g.below(32),
            bytes_sent: g.next() >> g.below(64),
            send_ms: g.next() >> g.below(64),
            verified: g.chance(1, 2),
            after: opt_v(&mut g),
            ok: g.chance(1, 2),
            message: g.pick(&["", "firmware 1 → 2", "\u{0}\t"]).to_string(),
        };
        let device = g.pick(&["/dev/ttyUSB0", "127.0.0.1:1", "é\""]).to_string();
        let mut i = W::new();
        i.x(serde_json::to_string(&r).unwrap().as_bytes()).x(device.as_bytes());
        let mut o = W::new();
        o.x(serde_json::to_string(&r).unwrap().as_bytes());
        o.x(masque_date(&journal_line(&device, &r).to_string()).as_bytes());
        c.case("smj_fwu_report", &i, &o);
    }
}

pub fn charger(c: &mut Corpus<impl Write>) {
    let mut g = Rng(0x0c0e_0003);
    const NOMS: &[&str] = &["x.pkg", "X.PKG", "UM980_R4.10Build20739.pkg", "x.suf", "pkg", ".pkg", "é.pKg"];
    let mut n = 0u64;
    fn un(n: &mut u64, script: &str, path: &str, c: &mut Corpus<impl Write>) {
        let root = disque::racine(9_200_000 + *n);
        *n += 1;
        disque::scene(&root, script);
        let full = format!("{}/{}", root.display(), path);
        let r = load_pkg(std::path::Path::new(&full));
        let mut i = W::new();
        i.x(script.as_bytes()).x(path.as_bytes());
        let mut o = W::new();
        match r {
            Ok(s) => o.b(true).x(s.name.as_bytes()).t(s.size).x(s.sha256.as_bytes()).x(s.product.as_bytes()),
            Err(e) => o.b(false).x(format!("{e:#}").replace(&root.display().to_string(), "@").as_bytes()),
        };
        c.case("smj_fwu_pkg", &i, &o);
        let _ = std::fs::remove_dir_all(&root);
    }
    for _ in 0..1200 {
        let nom = *g.pick(NOMS);
        let mut contenu = entete(&mut g);
        let l = g.below(3) as usize * g.below(2000) as usize;
        contenu.extend(g.bytes(l));
        let hx: String = contenu.iter().map(|b| format!("{b:02x}")).collect();
        let (script, path) = match g.below(9) {
            0 => (format!("d {nom} 755"), nom.to_string()),
            1 => (format!("f cible 644 {hx}\nl {nom} cible"), nom.to_string()),
            2 => (format!("l {nom} absent"), nom.to_string()),
            3 => (format!("f {nom} 644 {hx}"), format!("{nom}/")),
            4 => (format!("d d 755\nf d/{nom} 644 {hx}"), format!("d/{nom}/.")),
            5 => (format!("f {nom} 644 {hx}"), format!("absent/{nom}")),
            6 => (format!("f {nom} 644 "), nom.to_string()),
            _ => (format!("f {nom} 644 {hx}"), nom.to_string()),
        };
        un(&mut n, &script, &path, c);
    }
    // Bornes : 64 Mio (en-tête absent : fichier creux de zéros) et un octet de plus.
    un(&mut n, "s gros.pkg 67108864", "gros.pkg", c);
    un(&mut n, "s gros.pkg 67108865", "gros.pkg", c);
}

const FRAG: &[&[u8]] = &[
    b"#VERSIONA,COM1,0,97.0,FINE,2290,375490,0,0,18,813;\"UM980\",\"R4.10Build11833\",\"ff3b\"*a2d9\r\n",
    b"#VERSIONA,COM1;\"UM980\",\"R4.10Build20739\",\"x\"\r\n", b"#VERSIONA;\"UM982\",\"R4.10Build1\"\r\n",
    b"#VERSIONA;\"um980\",\"R5\"\r\n", b"\r\nbooting...\r\n", b"\r\n1. write efuse from uart\r\n2. download to flash\r\n6. exit\r\n> ",
    b"EFUSE FROM UART", b"efuse from", b" uart", b"download to flash, waiting for file\r\n", b"DOWNLOAD TO", b"\x15", b"\x06",
    b"\x18", b"\x15\x15\x15\x15", b"\x06\x06\x06", b"x", b"backup succeed\r\n", b"backup failed, image check error\r\n", b"BACKUP FAIL",
    b"check error", b"resetting the cpu\r\n", b"$devicename,COM1*67\r\n", b"$DEVICENAME", b"\xff\xfe", b"\r\n",
];

fn script(g: &mut Rng) -> VecDeque<Vec<u8>> {
    // Morceaux : souvent un par réponse, dans l'ordre d'une mise à jour (chaque lecture rend la
    // réponse suivante, comme un récepteur qui répond à la commande), parfois fusionnés, coupés
    // ou mêlés de fragments au hasard.
    let mut frags: Vec<Vec<u8>> = Vec::new();
    if g.chance(4, 5) {
        frags.push(FRAG[*g.pick(&[0usize, 1, 1, 2, 3])].to_vec());
        frags.push(b"\r\nbooting...\r\n1. write efuse from uart\r\n2. download to flash\r\n6. exit\r\n> ".to_vec());
        frags.push(b"download to flash, waiting for file\r\n".to_vec());
        frags.push(b"\x15".to_vec());
        for _ in 0..g.below(7) {
            frags.push(g.pick(&[b"\x06".as_slice(), b"\x06", b"\x06", b"\x06", b"\x15", b"\x18", b"z\x06"]).to_vec());
        }
        frags.push(g.pick(&[b"backup succeed\r\n".as_slice(), b"backup succeed\r\n", b"backup failed, image check error\r\n"]).to_vec());
        frags.push(b"\r\n1. write efuse from uart\r\n".to_vec());
        frags.push(b"resetting the cpu\r\n".to_vec());
        frags.push(b"$devicename,COM1*67\r\n".to_vec());
        frags.push(FRAG[*g.pick(&[0usize, 1, 1, 2, 3])].to_vec());
        // Quelques fragments retirés ou ajoutés au hasard.
        for _ in 0..g.below(3) {
            let at = g.below(frags.len() as u64) as usize;
            if g.chance(1, 2) {
                frags.remove(at);
            } else {
                frags.insert(at, g.pick(FRAG).to_vec());
            }
        }
    } else {
        for _ in 0..g.below(10) {
            frags.push(g.pick(FRAG).to_vec());
        }
    }
    let mut chunks = VecDeque::new();
    let mut i = 0;
    while i < frags.len() {
        let mut f = frags[i].clone();
        i += 1;
        while i < frags.len() && g.chance(1, 8) {
            f.extend_from_slice(&frags[i]);
            i += 1;
        }
        if g.chance(1, 6) && f.len() > 1 {
            let cut = 1 + g.below(f.len() as u64 - 1) as usize;
            chunks.push_back(f[..cut].to_vec());
            chunks.push_back(f[cut..].to_vec());
        } else {
            chunks.push_back(f);
        }
    }
    chunks
}

pub fn procedure(c: &mut Corpus<impl Write>) {
    let mut g = Rng(0x0c0e_0004);
    let rt = tokio::runtime::Builder::new_multi_thread().enable_all().build().unwrap();
    let _ctx = rt.enter();
    let mut set = tokio::task::JoinSet::new();
    let mut entrees = Vec::new();
    for k in 0..3000usize {
        let chunks = script(&mut g);
        let fail_at = if g.chance(1, 10) { Some(1 + g.below(8) as u32) } else { None };
        let mut i = W::new();
        i.t(chunks.len());
        for s in &chunks {
            i.x(s);
        }
        i.ou(fail_at.map(u64::from));
        let link = Mock { chunks, written: Vec::new(), writes: 0, fail_at };
        if k % 6 == 0 {
            let to = *g.pick(&[0u64, 3000]);
            i.t(0).t(to);
            set.spawn(async move {
                let mut link = link;
                let r = version(&mut link, Duration::from_millis(to)).await;
                let mut o = W::new();
                match r {
                    Ok(Some(v)) => o.b(true).b(true).x(v.model.as_bytes()).x(v.firmware.as_bytes()),
                    Ok(None) => o.b(true).b(false),
                    Err(e) => o.b(false).x(format!("{e:#}").as_bytes()),
                };
                o.x(&link.written).t(link.chunks.len());
                (k, o)
            });
        } else {
            let prod = *g.pick(&["UM980", "UM980", "UM982", "um980"]);
            let l = *g.pick(&[1usize, 500, 1024 - 0xC0, 1500, 2900]);
            let payload = g.bytes(l);
            let bytes = test_pkg(prod, &payload);
            let pkg = PkgFile {
                name: "UM980_R4.10Build20739.pkg".into(),
                size: bytes.len() as u64,
                sha256: sha256_hex(&bytes),
                product: pkg_product(&bytes).unwrap(),
                bytes,
            };
            let eb = if g.chance(1, 2) { Some(*g.pick(&[20739u64, 11833, 1])) } else { None };
            let o2 = Options {
                version_timeout: Duration::from_millis(*g.pick(&[0u64, 3000, 3000, 3000, 3000])),
                menu_timeout: Duration::from_millis(*g.pick(&[0u64, 15000, 15000, 15000, 15000])),
                ack_timeout: Duration::from_millis(*g.pick(&[0u64, 30000, 30000])),
                verify_timeout: Duration::from_millis(*g.pick(&[0u64, 90000, 90000])),
                restart_timeout: Duration::ZERO,
                expect_build: eb,
            };
            i.t(1)
                .t(o2.version_timeout.as_millis())
                .t(o2.menu_timeout.as_millis())
                .t(o2.ack_timeout.as_millis())
                .t(o2.verify_timeout.as_millis())
                .ou(eb)
                .x(prod.as_bytes())
                .x(&payload);
            set.spawn(async move {
                let mut link = link;
                let r = upgrade(&mut link, &pkg, &o2).await;
                let mut o = W::new();
                match r {
                    Ok(rep) => o.b(true).x(masque_ms(&serde_json::to_string(&rep).unwrap()).as_bytes()),
                    Err(e) => o.b(false).x(format!("{e:#}").as_bytes()),
                };
                o.x(&link.written).t(link.chunks.len());
                (k, o)
            });
        }
        entrees.push(i);
    }
    let mut sorties: Vec<Option<W>> = vec![None; entrees.len()];
    rt.block_on(async {
        while let Some(r) = set.join_next().await {
            let (k, o) = r.unwrap();
            sorties[k] = Some(o);
        }
    });
    for (i, o) in entrees.iter().zip(sorties) {
        c.case("smj_fwu_proc", i, &o.unwrap());
    }
}

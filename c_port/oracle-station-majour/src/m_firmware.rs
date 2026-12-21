//! Parité de `firmware.rs` : `load_suf` sur un vrai dossier, `Identification::parse` (et sa forme
//! serde), `UpgradeReport` (serde) et `journal`, puis `identify` et `upgrade` sur une liaison
//! simulée : chaque lecture rend le morceau suivant d'un script (coupé à la taille demandée),
//! la fin du script est une fin de flux (`None` pour toute attente) ; l'écriture numéro k peut
//! échouer (« Broken pipe »). Sans attente réelle : `restart_timeout` nul (la relecture après
//! redémarrage, qui dort 5 s, est au banc).

use std::collections::VecDeque;
use std::io::Write;
use std::pin::Pin;
use std::task::{Context, Poll};
use std::time::Duration;

use station_core::firmware::{identify, journal, load_suf, upgrade, Identification, SufFile, UpgradeOptions, UpgradeReport};
use station_core::rxlogin::RxLogin;
use tokio::io::{AsyncRead, AsyncWrite, ReadBuf};

use crate::disque;
use crate::tok::{Corpus, Rng, W};

pub struct Mock {
    pub chunks: VecDeque<Vec<u8>>,
    pub written: Vec<u8>,
    pub writes: u32,
    pub fail_at: Option<u32>,
}

impl AsyncRead for Mock {
    fn poll_read(mut self: Pin<&mut Self>, _: &mut Context<'_>, buf: &mut ReadBuf<'_>) -> Poll<std::io::Result<()>> {
        if let Some(mut c) = self.chunks.pop_front() {
            let k = c.len().min(buf.remaining());
            buf.put_slice(&c[..k]);
            if k < c.len() {
                let rest = c.split_off(k);
                self.chunks.push_front(rest);
            }
        }
        Poll::Ready(Ok(()))
    }
}

impl AsyncWrite for Mock {
    fn poll_write(mut self: Pin<&mut Self>, _: &mut Context<'_>, b: &[u8]) -> Poll<std::io::Result<usize>> {
        self.writes += 1;
        if self.fail_at == Some(self.writes) {
            return Poll::Ready(Err(std::io::Error::from_raw_os_error(32)));
        }
        self.written.extend_from_slice(b);
        Poll::Ready(Ok(b.len()))
    }
    fn poll_flush(self: Pin<&mut Self>, _: &mut Context<'_>) -> Poll<std::io::Result<()>> {
        Poll::Ready(Ok(()))
    }
    fn poll_shutdown(self: Pin<&mut Self>, _: &mut Context<'_>) -> Poll<std::io::Result<()>> {
        Poll::Ready(Ok(()))
    }
}

/// Champs mesurés en ms remplacés par `@` (forme vérifiée : nombre ou null).
pub fn masque_ms(s: &str) -> String {
    let mut out = s.to_string();
    for k in ["\"ready_ms\":", "\"send_ms\":", "\"restart_ms\":", "\"menu_ms\":"] {
        let mut from = 0;
        while let Some(p) = out[from..].find(k) {
            let a = from + p + k.len();
            let e = a + out[a..].bytes().take_while(|b| b.is_ascii_digit()).count();
            if e > a {
                out.replace_range(a..e, "@");
            }
            from = a;
        }
    }
    out
}

/// Date `at_utc` d'une ligne de journal remplacée par `@`.
pub fn masque_date(s: &str) -> String {
    let k = "\"at_utc\":\"";
    match s.find(k) {
        Some(p) => {
            let a = p + k.len();
            let e = a + s[a..].find('"').unwrap_or(0);
            format!("{}@{}", &s[..a], &s[e..])
        }
        None => s.to_string(),
    }
}

const FRAG: &[&[u8]] = &[
    b"$R: lif, Identification\r\n", b"$r: LIF, Identification\n", b"$R: lif\r\n", b"  $R: lif, x", b"$R: li",
    b"f, Identification\r\n", b"Product: mosaic-X5\r\n", b"product name : PolaRx5 \r\n", b"hwplatform: mosaic\r\n",
    b"HWPlatform:  X\r\n", b"Firmware version: 4.14.10.1\r\n", b"firmwareversion:4.15\n", b"Serial number: 3081234\r\n",
    b"serial:\r\n", b": vide\r\n", b"a:b:c\r\n", b"Product: second\r\n", "\u{a0}Product\u{2003}: x\u{3000}\r\n".as_bytes(),
    b"\xff\xfe", b"\xd3\x00\x02\x3e\xd0\x11\x22\x33", b"USB1>", b"COM2>\r\n", b"IP10>", b"3>", b"abcdefg>", b"abcdefgh>",
    b"USB 1>", b">", b"Ready for SUF download...>", b"\r", b"\n", b"plain line\r\n", "é: ü\r\n".as_bytes(),
    b"KEY: Value\r\n", b"key: v2\r\n", b"Firmware: \xe2\x82\r\n", b"\xf0\x9f\x98", b"Serial: a\rb\r\n", b"$R: lif, I\r\nUSB1>",
];

fn texte(g: &mut Rng) -> Vec<u8> {
    let mut t = Vec::new();
    for _ in 0..g.below(14) {
        t.extend_from_slice(g.pick(FRAG));
    }
    t
}

fn ident_out(o: &mut W, id: &Option<Identification>) {
    match id {
        Some(i) => o.b(true).x(serde_json::to_string(i).unwrap().as_bytes()),
        None => o.b(false),
    };
}

pub fn parse(c: &mut Corpus<impl Write>) {
    let mut g = Rng(0xf1a5_0001);
    for _ in 0..6000 {
        let t = texte(&mut g);
        let id = Identification::parse(&String::from_utf8_lossy(&t));
        let mut i = W::new();
        i.x(&t);
        let mut o = W::new();
        ident_out(&mut o, &id);
        c.case("smj_fw_parse", &i, &o);
    }
}

fn opt_s(g: &mut Rng, v: &[&str]) -> Option<String> {
    if g.chance(1, 3) {
        None
    } else {
        Some(g.pick(v).to_string())
    }
}

fn ident_alea(g: &mut Rng) -> Identification {
    let mut t = b"$R: lif, Identification\r\n".to_vec();
    t.extend(texte(g));
    t.extend_from_slice(b"\r\nUSB1>");
    Identification::parse(&String::from_utf8_lossy(&t)).unwrap()
}

pub fn rapport(c: &mut Corpus<impl Write>) {
    let mut g = Rng(0xf1a5_0002);
    let base = disque::racine(9_000_001);
    for _ in 0..1500 {
        let r = UpgradeReport {
            file: g.pick(&["", "a.suf", "é\"\\\n\u{1}.suf", "\u{7f}\u{2028}"]).to_string(),
            size: g.next() >> g.below(64),
            sha256: g.pick(&["", "00ff", "x\"y"]).to_string(),
            before: if g.chance(1, 4) { Identification::default() } else { ident_alea(&mut g) },
            ready_ms: if g.chance(1, 2) { Some(g.next() >> g.below(64)) } else { None },
            bytes_sent: g.next() >> g.below(64),
            send_ms: g.next() >> g.below(64),
            after: if g.chance(1, 2) { Some(ident_alea(&mut g)) } else { None },
            restart_ms: if g.chance(1, 2) { Some(g.next() >> g.below(64)) } else { None },
            ok: g.chance(1, 2),
            message: g.pick(&["", "firmware 1 → 2", "\u{0}\t"]).to_string(),
        };
        let device = opt_s(&mut g, &["/dev/ttyACM0", "127.0.0.1:1", "é\""]).unwrap_or_default();
        let _ = std::fs::remove_file(base.join("firmware.jsonl"));
        journal(&base, &device, &r);
        journal(&base, &device, &r);
        let j = std::fs::read_to_string(base.join("firmware.jsonl")).unwrap();
        let mut i = W::new();
        // Entrée : le rapport en JSON (relu par le programme d'essai) et l'appareil.
        i.x(serde_json::to_string(&r).unwrap().as_bytes()).x(device.as_bytes());
        let mut o = W::new();
        o.x(serde_json::to_string(&r).unwrap().as_bytes());
        let js: String = j.lines().map(|l| masque_date(l) + "\n").collect();
        o.x(js.as_bytes());
        c.case("smj_fw_report", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&base);
}

pub fn charger(c: &mut Corpus<impl Write>) {
    let mut g = Rng(0xf1a5_0003);
    const NOMS: &[&str] = &["x.suf", "X.SUF", "a.Suf", "x.bin", "suf", ".suf", "é.suf", "a.suf.bak", "fw.sUf"];
    let mut n = 0u64;
    fn un(n: &mut u64, script: &str, path: &str, c: &mut Corpus<impl Write>) {
        let root = disque::racine(9_100_000 + *n);
        *n += 1;
        disque::scene(&root, script);
        let full = format!("{}/{}", root.display(), path);
        let r = load_suf(std::path::Path::new(&full));
        let mut i = W::new();
        i.x(script.as_bytes()).x(path.as_bytes());
        let mut o = W::new();
        match r {
            Ok(s) => o.b(true).x(s.name.as_bytes()).t(s.size).x(s.sha256.as_bytes()).b(s.bytes.len() as u64 == s.size),
            Err(e) => o.b(false).x(format!("{e:#}").replace(&root.display().to_string(), "@").as_bytes()),
        };
        c.case("smj_fw_suf", &i, &o);
        let _ = std::fs::remove_dir_all(&root);
    }
    for _ in 0..1200 {
        let nom = *g.pick(NOMS);
        let l = g.below(3) as usize * g.below(3000) as usize;
        let contenu: Vec<u8> = g.bytes(l);
        let hx: String = contenu.iter().map(|b| format!("{b:02x}")).collect();
        let (script, path) = match g.below(10) {
            0 => (format!("d {nom} 755"), nom.to_string()),
            1 => (format!("f cible 644 {hx}\nl {nom} cible"), nom.to_string()),
            2 => (format!("l {nom} absent"), nom.to_string()),
            3 => (format!("p {nom}"), nom.to_string()),
            4 => (format!("f {nom} 644 {hx}"), format!("{nom}/")),
            5 => (format!("d d 755\nf d/{nom} 644 {hx}"), format!("d/{nom}/.")),
            6 => (format!("f {nom} 644 {hx}"), format!("absent/{nom}")),
            7 => (format!("d {nom} 755\nf {nom}/y 644 {hx}"), format!("{nom}/..")),
            _ => (format!("f {nom} 644 {hx}"), nom.to_string()),
        };
        un(&mut n, &script, &path, c);
    }
    // Bornes : 128 Mio exactement (accepté), et un octet de plus (fichiers creux).
    un(&mut n, "s gros.suf 134217728", "gros.suf", c);
    un(&mut n, "s gros.suf 134217729", "gros.suf", c);
    un(&mut n, "s gros.SUF 1", "gros.SUF", c);
}

const LOGINS: &[(&str, &str)] = &[("base", "bon-mot"), ("é u", "p@ss é"), ("a", "b")];

fn reponses(g: &mut Rng, pw: &str) -> Vec<u8> {
    let mut t = Vec::new();
    for _ in 0..1 + g.below(6) {
        match g.below(16) {
            0 => t.extend_from_slice(b"$R: login\r\n"),
            1 => t.extend_from_slice(format!("$R? login: Invalid user name or password {pw}!\r\nUSB1>").as_bytes()),
            2 => t.extend_from_slice(b"  $R?  lgi: refus\r\n"),
            3 => t.extend_from_slice(b"$R: exeResetReceiver, Upgrade, none\r\nReady for SUF download...\r\n"),
            4 => t.extend_from_slice(b"READY FOR SUF DOWNLOAD"),
            5 => t.extend_from_slice(b"$R? exeResetReceiver: Not authorized! Please use the \"login\" command\r\n"),
            6 => t.extend_from_slice(b"$R? exeResetReceiver: Invalid argument\r\n"),
            7 => t.extend_from_slice(b"$R? EXERESETRECEIVER"),
            8 => t.extend_from_slice(b"$R? exeResetReceiver: \xff Not Authorized\r\nsuite"),
            9 => t.extend_from_slice(b"\r\n"),
            _ => t.extend(texte(g)),
        }
    }
    t
}

pub fn procedure(c: &mut Corpus<impl Write>) {
    let mut g = Rng(0xf1a5_0004);
    let rt = tokio::runtime::Builder::new_current_thread().enable_all().build().unwrap();
    for k in 0..5000 {
        // Script de lectures : morceaux pris dans des réponses plausibles, parfois longs (> 64 Kio).
        let mut flux = Vec::new();
        for _ in 0..g.below(5) {
            flux.extend(reponses(&mut g, "bon-mot"));
            if g.chance(1, 12) {
                let l = 30_000 + g.below(50_000) as usize;
                let mut bruit = g.bytes(l);
                if g.chance(1, 2) {
                    let at = g.below(bruit.len() as u64 - 30) as usize;
                    bruit[at..at + 23].copy_from_slice(b"$R: lif, Identification");
                }
                flux.extend(bruit);
            }
        }
        let mut chunks = VecDeque::new();
        let mut at = 0;
        while at < flux.len() {
            let l = match g.below(4) {
                0 => 1 + g.below(8) as usize,
                1 => 1 + g.below(200) as usize,
                2 => 1 + g.below(10_000) as usize,
                _ => flux.len(),
            }
            .min(flux.len() - at);
            chunks.push_back(flux[at..at + l].to_vec());
            at += l;
        }
        let script: Vec<Vec<u8>> = chunks.iter().cloned().collect();
        let fail_at = if g.chance(1, 8) { Some(1 + g.below(6) as u32) } else { None };
        let mut link = Mock { chunks, written: Vec::new(), writes: 0, fail_at };
        let mut i = W::new();
        i.t(script.len());
        for s in &script {
            i.x(s);
        }
        i.ou(fail_at.map(u64::from));
        let mut o = W::new();
        if k % 5 == 0 {
            let to = *g.pick(&[0u64, 5000]);
            i.t(0).t(to);
            let r = rt.block_on(identify(&mut link, Duration::from_millis(to)));
            match r {
                Ok(id) => {
                    o.b(true);
                    ident_out(&mut o, &id);
                }
                Err(e) => {
                    o.b(false).x(format!("{e:#}").as_bytes());
                }
            }
        } else {
            let l = g.below(40) as usize;
            let bytes = g.bytes(l);
            let suf = SufFile {
                name: g.pick(&["m.suf", "é\".suf"]).to_string(),
                size: bytes.len() as u64,
                sha256: station_core::firmware::sha256_hex(&bytes),
                bytes,
            };
            let up = if g.chance(1, 3) { Some(*g.pick(LOGINS)) } else { None };
            let login = up.map(|(u, p)| RxLogin::new(u, p).unwrap());
            let ev = opt_s(&mut g, &["4.15.0", "4.14.10.1", "", "x"]);
            let ep = opt_s(&mut g, &["mosaic-X5", " MOSAIC-x5 ", "PolaRx5", "", "x"]);
            let o2 = UpgradeOptions {
                identify_timeout: Duration::from_millis(*g.pick(&[0u64, 5000])),
                ready_timeout: Duration::from_millis(*g.pick(&[0u64, 30000])),
                chunk: g.below(12) as usize,
                restart_timeout: Duration::ZERO,
                expect_version: ev.clone(),
                expect_product: ep.clone(),
                login: login.clone(),
            };
            i.t(1)
                .t(o2.identify_timeout.as_millis())
                .t(o2.ready_timeout.as_millis())
                .t(o2.chunk)
                .x(suf.name.as_bytes())
                .x(&suf.bytes);
            for v in [&ev, &ep] {
                match v {
                    Some(s) => i.b(true).x(s.as_bytes()),
                    None => i.b(false),
                };
            }
            match up {
                Some((u, p)) => i.b(true).x(u.as_bytes()).x(p.as_bytes()),
                None => i.b(false),
            };
            let r = rt.block_on(upgrade(&mut link, &suf, &o2));
            match r {
                Ok(rep) => o.b(true).x(masque_ms(&serde_json::to_string(&rep).unwrap()).as_bytes()),
                Err(e) => o.b(false).x(format!("{e:#}").as_bytes()),
            };
        }
        o.x(&link.written).t(link.chunks.len());
        c.case("smj_fw_proc", &i, &o);
    }
}

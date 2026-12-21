//! Parité de `manualupd.rs` : `extract` (archives `.tar.gz` construites ici bloc par bloc, puis
//! abîmées au niveau TAR ou gzip), `state` sur un vrai dossier, `install` de bout en bout (faux
//! exécutable ELF compilé ici, qui répond à `--version` selon une configuration collée à sa fin),
//! et les tailles de lecture de `read_to_end` et `io::copy` dont dépend une archive tronquée.

use std::io::{Read, Write};

use serde_json::{json, Value};
use station_core::manualupd::{extract, install, state};
use station_core::Edition;

use crate::disque;
use crate::m_update::{cle, signe};
use crate::tok::{Corpus, Rng, W};

fn ed(master: bool) -> Edition {
    if master {
        Edition::Master
    } else {
        Edition::Station
    }
}

// ---- tailles de lecture ---------------------------------------------------------------------
struct Journal<'a> {
    script: &'a [u32],
    i: usize,
    log: Vec<u32>,
}

impl Read for Journal<'_> {
    fn read(&mut self, b: &mut [u8]) -> std::io::Result<usize> {
        self.log.push(b.len().min(u32::MAX as usize) as u32);
        if self.i >= self.script.len() {
            return Ok(0);
        }
        let k = (self.script[self.i] as usize).min(b.len());
        self.i += 1;
        b[..k].fill(b'a');
        Ok(k)
    }
}

pub fn tailles<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x7e11_1e55);
    for _ in 0..3000 {
        let n = g.below(12) as usize;
        let script: Vec<u32> = (0..n)
            .map(|_| match g.below(5) {
                0 => g.below(40) as u32,
                1 => 1 + g.below(9000) as u32,
                2 => 1 << g.below(20),
                3 => 512,
                _ => 32768 + g.below(70000) as u32,
            })
            .collect();
        let mode = g.below(3);
        let cap0 = if mode == 1 { g.below(140_000) as usize } else { 0 };
        let mut j = Journal { script: &script, i: 0, log: Vec::new() };
        match mode {
            0 => {
                let mut v = Vec::new();
                j.read_to_end(&mut v).unwrap();
            }
            1 => {
                let mut v = Vec::with_capacity(cap0);
                j.read_to_end(&mut v).unwrap();
            }
            _ => {
                std::io::copy(&mut j, &mut std::io::sink()).unwrap();
            }
        }
        let mut i = W::new();
        i.t(mode).t(cap0).t(script.len());
        for s in &script {
            i.t(s);
        }
        let mut o = W::new();
        o.t(j.log.len());
        for s in &j.log {
            o.t(s);
        }
        c.case("smj_mu_rte", &i, &o);
    }
}

// ---- construction d'archives ----------------------------------------------------------------
fn octal(v: u64, w: usize) -> Vec<u8> {
    let s = format!("{:0width$o}", v, width = w - 1);
    let mut b = s.into_bytes();
    if b.len() > w - 1 {
        b = b[b.len() - (w - 1)..].to_vec();
    }
    b.push(0);
    b
}

#[derive(Clone)]
struct Ent {
    name: Vec<u8>,
    typ: u8,
    data: Vec<u8>,
    magic: u8, // 0 ancien, 1 ustar, 2 gnu
    prefix: Vec<u8>,
    size_field: Option<Vec<u8>>,
    bad_cksum: bool,
    sparse: Option<(Vec<(u64, u64)>, u64)>, // blocs, taille réelle
}

fn header(e: &Ent, size: u64) -> [u8; 512] {
    let mut h = [0u8; 512];
    let n = e.name.len().min(100);
    h[..n].copy_from_slice(&e.name[..n]);
    h[100..108].copy_from_slice(&octal(0o755, 8));
    h[108..116].copy_from_slice(&octal(0, 8));
    h[116..124].copy_from_slice(&octal(0, 8));
    match &e.size_field {
        Some(f) => h[124..136].copy_from_slice(&f[..12]),
        None => h[124..136].copy_from_slice(&octal(size, 12)),
    }
    h[136..148].copy_from_slice(&octal(1_700_000_000, 12));
    h[156] = e.typ;
    match e.magic {
        1 => {
            h[257..263].copy_from_slice(b"ustar\0");
            h[263..265].copy_from_slice(b"00");
            let p = e.prefix.len().min(155);
            h[345..345 + p].copy_from_slice(&e.prefix[..p]);
        }
        2 => {
            h[257..263].copy_from_slice(b"ustar ");
            h[263..265].copy_from_slice(b" \0");
            h[265..269].copy_from_slice(b"root");
            h[297..302].copy_from_slice(b"wheel");
        }
        _ => {}
    }
    if let Some((blocs, reel)) = &e.sparse {
        for (k, (o, l)) in blocs.iter().take(4).enumerate() {
            h[386 + 24 * k..398 + 24 * k].copy_from_slice(&octal(*o, 12));
            h[398 + 24 * k..410 + 24 * k].copy_from_slice(&octal(*l, 12));
        }
        h[482] = u8::from(blocs.len() > 4);
        h[483..495].copy_from_slice(&octal(*reel, 12));
    }
    let mut sum: u32 = 0;
    for (i, b) in h.iter().enumerate() {
        sum += if (148..156).contains(&i) { 32 } else { *b as u32 };
    }
    let ck = if e.bad_cksum { sum + 1 } else { sum };
    h[148..156].copy_from_slice(&octal(ck as u64, 8));
    h
}

fn tar(ents: &[Ent], fin: usize) -> Vec<u8> {
    let mut t = Vec::new();
    for e in ents {
        t.extend_from_slice(&header(e, e.data.len() as u64));
        if let Some((blocs, _)) = &e.sparse {
            // blocs au-delà des quatre du premier en-tête : en-têtes d'extension
            let reste: Vec<_> = blocs.iter().skip(4).collect();
            for (k, morceau) in reste.chunks(21).enumerate() {
                let mut x = [0u8; 512];
                for (j, (o, l)) in morceau.iter().enumerate() {
                    x[24 * j..24 * j + 12].copy_from_slice(&octal(*o, 12));
                    x[24 * j + 12..24 * j + 24].copy_from_slice(&octal(*l, 12));
                }
                x[504] = u8::from(k + 1 < reste.chunks(21).count());
                t.extend_from_slice(&x);
            }
        }
        t.extend_from_slice(&e.data);
        let pad = (512 - e.data.len() % 512) % 512;
        t.extend(std::iter::repeat_n(0u8, pad));
    }
    t.extend(std::iter::repeat_n(0u8, fin));
    t
}

fn deflate(data: &[u8], level: u32) -> Vec<u8> {
    let mut e = flate2::write::DeflateEncoder::new(Vec::new(), flate2::Compression::new(level));
    e.write_all(data).unwrap();
    e.finish().unwrap()
}

fn crc(data: &[u8]) -> u32 {
    let mut c = flate2::Crc::new();
    c.update(data);
    c.sum()
}

/// Membre gzip construit à la main : drapeaux d'en-tête choisis.
fn gzip(data: &[u8], level: u32, g: &mut Rng) -> Vec<u8> {
    let mut h = vec![0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 3];
    let mut fl = 0u8;
    let mut queue = Vec::new();
    if g.chance(1, 6) {
        fl |= 4;
        let n = if g.chance(1, 8) { 40_000 + g.below(30_000) as usize } else { g.below(30) as usize };
        queue.extend_from_slice(&(n as u16).to_le_bytes());
        queue.extend(g.bytes(n));
    }
    if g.chance(1, 4) {
        fl |= 8;
        let n = if g.chance(1, 20) { 65_535 + g.below(2) as usize } else { g.below(20) as usize };
        queue.extend(std::iter::repeat_n(b'n', n));
        queue.push(0);
    }
    if g.chance(1, 6) {
        fl |= 16;
        queue.extend_from_slice(b"commentaire");
        queue.push(0);
    }
    let hcrc = g.chance(1, 6);
    if hcrc {
        fl |= 2;
    }
    h[3] = fl;
    h.extend(queue);
    if hcrc {
        let c = crc(&h) as u16;
        let c = if g.chance(1, 5) { c ^ 1 } else { c };
        h.extend_from_slice(&c.to_le_bytes());
    }
    h.extend(deflate(data, level));
    h.extend_from_slice(&crc(data).to_le_bytes());
    h.extend_from_slice(&(data.len() as u32).to_le_bytes());
    h
}

fn contenu(g: &mut Rng, elf: bool) -> Vec<u8> {
    let n = match g.below(10) {
        0..=5 => g.below(1500) as usize,
        6 | 7 => g.below(9000) as usize,
        8 => 30_000 + g.below(120_000) as usize,
        _ => 0,
    };
    let mut v = if elf { b"\x7fELF\x02\x01\x01".to_vec() } else { Vec::new() };
    if g.chance(1, 3) {
        v.extend(g.bytes(n));
    } else {
        let motif = { let n = 1 + g.below(64) as usize; g.bytes(n) };
        while v.len() < n {
            v.extend_from_slice(&motif);
            if g.chance(1, 50) {
                v.extend(alea(g, 30));
            }
        }
        v.truncate(n.max(if elf { 7 } else { 0 }));
    }
    v
}

const NOMS: &[&[u8]] = &[
    b"rtkc-station", b"rtkc-station-master", b"a/rtkc-station", b"./rtkc-station",
    b"rtkc-station/", b"rtkc-station/.", b"rtkc-station/..", b"x/../rtkc-station",
    b"/rtkc-station", b"station-aarch64/rtkc-station-master", b"rtkc-station.sig", b"README",
    b"rtkc-statio", b"a//rtkc-station//", b"", b".", b"..", b"rtkc-station\\x",
];

fn ent(g: &mut Rng) -> Ent {
    let name = if g.chance(1, 12) {
        let mut n = b"tres-long/".repeat(12 + g.below(4) as usize);
        n.extend_from_slice(g.pick(&[&b"rtkc-station"[..], b"autre"]));
        n
    } else {
        g.pick(NOMS).to_vec()
    };
    let typ = *g.pick(&[b'0', b'0', b'0', b'0', 0, b'2', b'5', b'1', b'7', b'g', b'S', b'3']);
    let magic = g.below(3) as u8;
    let mut e = Ent { name, typ, data: Vec::new(), magic, prefix: Vec::new(), size_field: None, bad_cksum: false, sparse: None };
    if typ == b'0' || typ == 0 || typ == b'7' || typ == b'g' {
        let elf = g.chance(4, 5);
        e.data = contenu(g, elf);
    }
    if magic == 1 && g.chance(1, 4) {
        e.prefix = g.pick(&[&b"pre"[..], b"a/b", b"", b"rtkc-station"]).to_vec();
        if g.chance(1, 3) {
            e.name = g.pick(&[&b"rtkc-station"[..], b"x\\rtkc-station"]).to_vec();
        }
    }
    if typ == b'S' {
        e.magic = if g.chance(5, 6) { 2 } else { 1 };
        let nb = g.below(30) as usize;
        let mut blocs = Vec::new();
        let mut off = 0u64;
        let mut data = Vec::new();
        for _ in 0..nb {
            off += g.below(3) * 512;
            let l = *g.pick(&[0u64, 512, 1024, 100]);
            blocs.push((if g.chance(1, 30) { off.saturating_sub(600) } else { off }, l));
            off += l;
            data.extend(std::iter::repeat_n(b'z', l as usize));
        }
        let reel = if g.chance(1, 6) { off + 1 } else { off };
        e.sparse = Some((blocs, reel));
        e.data = data;
        if g.chance(1, 6) {
            e.data.truncate(e.data.len().saturating_sub(512));
        }
    }
    if g.chance(1, 25) {
        e.bad_cksum = true;
    }
    if g.chance(1, 25) {
        e.size_field = Some(match g.below(6) {
            0 => b"0000000001\0\0".to_vec(),
            1 => b" 77 \0\0\0\0\0\0\0\0".to_vec(),
            2 => b"+12\0\0\0\0\0\0\0\0\0".to_vec(),
            3 => b"9\0\0\0\0\0\0\0\0\0\0\0".to_vec(),
            4 => b"\xff\xfe\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00".to_vec(),
            _ => vec![0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x40],
        });
    }
    e
}

/// Entrées d'extension (nom long GNU, PAX) devant une entrée.
fn extension(g: &mut Rng, cible: &[u8]) -> Ent {
    match g.below(3) {
        0 => {
            let mut d = cible.to_vec();
            if g.chance(3, 4) {
                d.push(0);
            }
            Ent { name: b"././@LongLink".to_vec(), typ: b'L', data: d, magic: 2, prefix: vec![], size_field: None, bad_cksum: false, sparse: None }
        }
        1 => Ent { name: b"././@LongLink".to_vec(), typ: b'K', data: b"cible\0".to_vec(), magic: 2, prefix: vec![], size_field: None, bad_cksum: false, sparse: None },
        _ => {
            let mut d = Vec::new();
            fn rec(d: &mut Vec<u8>, k: &[u8], v: &[u8], faux: bool) {
                let corps = [b" ".as_ref(), k, b"=", v, b"\n"].concat();
                let mut n = corps.len() + 1;
                loop {
                    let t = corps.len() + n.to_string().len();
                    if t == n {
                        break;
                    }
                    n = t;
                }
                let n = if faux { n + 1 } else { n };
                d.extend(n.to_string().into_bytes());
                d.extend(corps);
            }
            for _ in 0..g.below(4) {
                match g.below(7) {
                    0 => rec(&mut d, b"path", cible, false),
                    1 => {
                        let v = *g.pick(&[&b"0"[..], b"10", b"+3", b"x", b"99999999999999999999"]);
                        rec(&mut d, b"size", v, false)
                    }
                    2 => rec(&mut d, b"path", cible, true),
                    3 => rec(&mut d, b"uid", b"1000", false),
                    4 => d.extend_from_slice(b"\n"),
                    5 => rec(&mut d, b"comment", b"\xff", false),
                    _ => {
                        let f = g.chance(1, 2);
                        rec(&mut d, b"size", b"512", f)
                    }
                }
            }
            Ent { name: b"PaxHeaders/x".to_vec(), typ: b'x', data: d, magic: *g.pick(&[1, 2, 0]), prefix: vec![], size_field: None, bad_cksum: false, sparse: None }
        }
    }
}

fn archive(g: &mut Rng) -> Vec<u8> {
    let mut ents = Vec::new();
    for _ in 0..1 + g.below(5) {
        if g.chance(1, 5) {
            let n = g.pick(NOMS).to_vec();
            ents.push(extension(g, &n));
            if g.chance(1, 6) {
                ents.push(extension(g, b"autre"));
            }
        }
        ents.push(ent(g));
    }
    let fin = *g.pick(&[1024usize, 1024, 512, 0, 10240 - 512, 3]);
    let mut t = tar(&ents, fin);
    // altérations au niveau TAR
    match g.below(8) {
        0 => {
            for _ in 0..1 + g.below(3) {
                if !t.is_empty() {
                    let k = g.below(t.len() as u64) as usize;
                    t[k] ^= 1 << g.below(8);
                }
            }
        }
        1 => {
            let k = g.below(t.len() as u64 + 1) as usize;
            t.truncate(k);
        }
        2 => t.extend(alea(g, 700)),
        _ => {}
    }
    let level = *g.pick(&[0u32, 1, 6, 9, 9]);
    let mut z = gzip(&t, level, g);
    if g.chance(1, 8) {
        let t2 = tar(&[ent(g)], 1024);
        z.extend(gzip(&t2, 6, g));
    }
    // altérations au niveau gzip
    match g.below(10) {
        0 => {
            let k = 2 + g.below(z.len() as u64 - 2) as usize;
            z[k] ^= 1 << g.below(8);
        }
        1 => {
            let k = 2 + g.below(z.len() as u64 - 1) as usize;
            z.truncate(k);
        }
        2 => {
            let n = z.len();
            let k = n - 1 - g.below(12.min(n as u64 - 2)) as usize;
            z[k] ^= 1 << g.below(8);
        }
        3 => z.extend(alea(g, 40)),
        4 => z[2] = *g.pick(&[7u8, 9, 0]),
        5 => z[3] |= *g.pick(&[0x20u8, 0x40, 0x80]),
        _ => {}
    }
    z
}

pub fn extraire<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xe7a2_c7e5);
    for k in 0..9000 {
        let master = g.chance(1, 4);
        let up: Vec<u8> = match g.below(20) {
            0 => contenu(&mut g, true),
            1 => alea(&mut g, 30),
            2 => [&[0x1f, 0x8b][..], &alea(&mut g, 30)].concat(),
            _ => archive(&mut g),
        };
        let mut i = W::new();
        i.b(master).t(0).x(&up);
        let mut o = W::new();
        sortie(&mut o, extract(&up, ed(master)));
        c.case("smj_mu_extract", &i, &o);
        if k % 1000 == 0 {
            eprintln!("smj_mu_extract : {k}");
        }
    }
    // bornes : envoi de 128 Mio + 1 (produit des deux côtés), bombe gzip de 257 Mio et un peu plus
    for (mode, n) in [(1u64, (128u64 << 20) + 1), (1, 128 << 20)] {
        let up = gros(n);
        let mut i = W::new();
        i.b(false).t(mode).t(n);
        let mut o = W::new();
        sortie(&mut o, extract(&up, Edition::Station));
        c.case("smj_mu_extract", &i, &o);
    }
    for n in [(257u64 << 20) + 1, (257 << 20) + 2, 2 << 20] {
        let e = Ent { name: b"rtkc-station".to_vec(), typ: b'0', data: vec![], magic: 2, prefix: vec![], size_field: None, bad_cksum: false, sparse: None };
        let mut t = tar(&[e], 0);
        t.resize(n as usize, 0);
        let mut g2 = Rng(n);
        let mut gz = Vec::new();
        while gz.is_empty() || gz[3] != 0 {
            gz = gzip(&t, 9, &mut g2);
        }
        let mut i = W::new();
        i.b(false).t(0).x(&gz);
        let mut o = W::new();
        sortie(&mut o, extract(&gz, Edition::Station));
        c.case("smj_mu_extract", &i, &o);
    }
}

/// Envoi « ELF » de n octets, refait par le programme d'essai C.
fn gros(n: u64) -> Vec<u8> {
    let mut v = vec![0u8; n as usize];
    v[..4].copy_from_slice(b"\x7fELF");
    v
}

fn sortie(o: &mut W, r: anyhow::Result<Vec<u8>>) {
    match r {
        Ok(b) => {
            let s: String = ring::digest::digest(&ring::digest::SHA256, &b).as_ref().iter().map(|x| format!("{x:02x}")).collect();
            o.b(true).t(b.len()).x(s.as_bytes())
        }
        Err(e) => o.b(false).x(format!("{e:#}").as_bytes()),
    };
}

// ---- state ----------------------------------------------------------------------------------
fn scene_etat(g: &mut Rng) -> String {
    let mut s = vec!["d outside 755".to_string()];
    match g.below(10) {
        0 => return s.join("\n"),
        1 => {
            s.push("d base 755".into());
            s.push("f base/bin 644 00".into());
            return s.join("\n");
        }
        2 => {
            s.push("d base 755".into());
            s.push("l base/bin ../outside".into());
            s.push("d outside/history 755".into());
            return s.join("\n");
        }
        _ => {
            s.push("d base 755".into());
            s.push("d base/bin 755".into());
        }
    }
    if g.chance(1, 2) {
        s.push(format!("l base/bin/current {}", g.pick(&["2.0.0-abcd1234", "system-1", "../x", "é"])));
    }
    if g.chance(1, 2) {
        s.push(format!("l base/bin/previous {}", g.pick(&["1.0.0", "system-2"])));
    }
    if g.chance(1, 3) {
        s.push("f base/bin/pending.json 600 7b226f726967696e223a226d616e75616c227d".into());
    }
    if g.chance(1, 4) {
        s.push("f base/bin/rollback.json 600 5b5d".into());
    }
    match g.below(8) {
        0 => {}
        1 => s.push("f base/bin/history 644 00".into()),
        2 => s.push("l base/bin/history ../outside".into()),
        _ => {
            s.push("d base/bin/history 755".into());
            let n = if g.chance(1, 60) { 4097 + g.below(2) } else { g.below(20) };
            for k in 0..n {
                let nom = match g.below(8) {
                    0 => format!("{k}-pending.txt"),
                    1 => format!("d{k}.json"),
                    _ => format!("{:08x}-{k}.json", g.next() as u32),
                };
                if nom.starts_with('d') && n < 100 {
                    s.push(format!("d base/bin/history/{nom} 755"));
                } else if k % 13 == 5 && n < 100 {
                    s.push(format!("l base/bin/history/{nom} ../../../outside"));
                } else {
                    s.push(format!("f base/bin/history/{nom} 644 7b7d"));
                    s.push(format!("t base/bin/history/{nom} {}", 1_700_000_000 + g.below(if n > 100 { 1000 } else { 5 })));
                }
            }
        }
    }
    s.join("\n")
}

pub fn etat<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x57a7_e000);
    for n in 0..700 {
        let root = disque::racine(n);
        let sc = scene_etat(&mut g);
        disque::scene(&root, &sc);
        let master = g.chance(1, 3);
        let v = state(&root.join("base"), ed(master));
        let mut i = W::new();
        i.x(sc.as_bytes()).b(master);
        let mut o = W::new();
        o.x(serde_json::to_string(&v).unwrap().as_bytes());
        c.case("smj_mu_state", &i, &o);
        let _ = std::fs::remove_dir_all(&root);
    }
}

// ---- install --------------------------------------------------------------------------------
const FAUX_C: &str = r#"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
static char b[1 << 22];
int main(void) {
    FILE *f = fopen("/proc/self/exe", "rb");
    if (!f) return 9;
    size_t n = fread(b, 1, sizeof b, f);
    fclose(f);
    char *p = 0;
    for (size_t i = 0; i + 9 <= n; i++)
        if (!memcmp(b + i, "@@MJCFG@@", 9)) p = b + i + 9;
    if (!p || p + 2 > b + n) return 8;
    char mode = p[0];
    int code = (unsigned char)p[1];
    size_t len = (size_t)(b + n - (p + 2));
    if (mode == 'p') {
        fwrite(p + 2, 1, len, stdout);
        fflush(stdout);
        return code;
    }
    if (mode == 'l')
        for (;;)
            if (fwrite("0123456789", 1, 10, stdout) != 10) return 1;
    if (mode == 's') {
        sleep(30);
        return 0;
    }
    if (mode == 'c') {
        fclose(stdout);
        sleep(30);
        return 0;
    }
    return 7;
}
"#;

/// Faux exécutable : compilé une fois (cc), sans configuration.
pub fn faux() -> Vec<u8> {
    let d = std::env::temp_dir().join(format!("smj-faux-{}", std::process::id()));
    std::fs::create_dir_all(&d).unwrap();
    std::fs::write(d.join("faux.c"), FAUX_C).unwrap();
    let st = std::process::Command::new("cc").arg("-O1").arg("-o").arg(d.join("faux")).arg(d.join("faux.c")).status().unwrap();
    assert!(st.success());
    let b = std::fs::read(d.join("faux")).unwrap();
    let _ = std::fs::remove_dir_all(&d);
    b
}

fn sha(b: &[u8]) -> String {
    ring::digest::digest(&ring::digest::SHA256, b).as_ref().iter().map(|x| format!("{x:02x}")).collect()
}

/// pending.json : date d'application vérifiée puis masquée (`<date>`), réécrit en compact.
pub fn masque_pending(base: &std::path::Path) -> String {
    let p = base.join("bin/pending.json");
    let Ok(b) = std::fs::read(&p) else { return String::new() };
    let Ok(mut v) = serde_json::from_slice::<Value>(&b) else { return String::new() };
    let mut forme = String::new();
    if let Some(s) = v.get("applied_at_utc").and_then(Value::as_str) {
        let ok = s.len() >= 25
            && s.ends_with("+00:00")
            && s.as_bytes()[10] == b'T'
            && s[..19].bytes().enumerate().all(|(i, c)| match i {
                4 | 7 => c == b'-',
                10 => c == b'T',
                13 | 16 => c == b':',
                _ => c.is_ascii_digit(),
            });
        forme = if ok { "date-ok".into() } else { format!("date-fausse:{s}") };
        v["applied_at_utc"] = json!("<date>");
        std::fs::write(&p, serde_json::to_vec(&v).unwrap()).unwrap();
    }
    forme
}

fn envoi(g: &mut Rng, base: &[u8], master: bool) -> (Vec<u8>, String) {
    let mut b = base.to_vec();
    let nom = if master { "Station de RTK Community Master" } else { "Station de RTK Community" };
    let autre = if master { "Station de RTK Community" } else { "Station de RTK Community Master" };
    let v = *g.pick(&["9.9.9", "1.2.3-rc.1+b", "0.1.0"]);
    let (mode, code, texte): (u8, u8, Vec<u8>) = match g.below(16) {
        0..=5 => (b'p', 0, format!("{nom} {v}\n").into_bytes()),
        6 => (b'p', 0, format!("  \u{3000}{nom} {v}\t\r\n").into_bytes()),
        7 => (b'p', 1, format!("{nom} {v}\n").into_bytes()),
        8 => (b'p', 0, format!("{nom} 9.9.8\n").into_bytes()),
        9 => (b'p', 0, format!("{autre} {v}\n").into_bytes()),
        10 => (b'p', 0, g.pick(&[&b"\xffabc"[..], b"Mill\xc3", b"ab\xe0\x80z", b"\xf0\x90\x80", b"\xed\xa0\x80"]).to_vec()),
        11 => (b'p', 0, format!("{nom} 9.9.9 x").into_bytes()),
        12 => (b'p', 0, format!("{nom} 9/9").into_bytes()),
        13 => (b'p', 0, [format!("{nom} ").into_bytes(), vec![b'1'; 1000 + g.below(40) as usize]].concat()),
        14 => (b'l', 0, vec![]),
        _ => (b'p', 0, format!("{nom}").into_bytes()),
    };
    b.extend_from_slice(b"@@MJCFG@@");
    b.push(mode);
    b.push(code);
    b.extend(texte);
    (b, v.to_string())
}

pub fn installer<O: Write>(c: &mut Corpus<O>, base_elf: &[u8]) {
    let mut g = Rng(0x1a57_a11e);
    let rt = tokio::runtime::Builder::new_current_thread().enable_all().build().unwrap();
    let (k, _, pk) = cle(&mut g);
    let total = 520;
    for n in 0..total {
        let master = g.chance(1, 4);
        let (mut bin, mut version) = envoi(&mut g, base_elf, master);
        // deux attentes de 15 s (sans réponse, sortie fermée)
        if n == 7 || n == 8 {
            bin = base_elf.to_vec();
            bin.extend_from_slice(b"@@MJCFG@@");
            bin.push(if n == 7 { b's' } else { b'c' });
            bin.push(0);
            version = "9.9.9".into();
        }
        match g.below(30) {
            0 => bin[18] = 0x28,                  // autre machine (ARM)
            1 => bin[4] = 9,                      // classe invalide : Exec format error
            2 => bin.truncate(19),
            3 => bin[0] = b'#',
            _ => {}
        }
        let (edn, arch) = station_core::update::identity(ed(master));
        let mut m = json!({"version": version, "edition": edn, "arch": arch, "size": bin.len(), "sha256": sha(&bin)});
        let mut up = bin.clone();
        if g.chance(1, 5) {
            // archive de publication : les deux éditions
            let mut ents = Vec::new();
            for (nom, contenu) in [("rtkc-station", if master { b"\x7fELFautre".to_vec() } else { bin.clone() }),
                ("rtkc-station-master", if master { bin.clone() } else { b"\x7fELFautre".to_vec() })] {
                ents.push(Ent { name: format!("station-x86_64/{nom}").into_bytes(), typ: b'0', data: contenu, magic: 1, prefix: vec![], size_field: None, bad_cksum: false, sparse: None });
            }
            up = gzip(&tar(&ents, 1024), 6, &mut g);
        }
        let mut key: Option<String> = Some(pk.clone());
        let mut shaq: Option<String> = None;
        let mut rel_cle = &k;
        let (k2, _, _) = cle(&mut g);
        match g.below(26) {
            0 => key = None,
            1 => key = Some(String::new()),
            2 => rel_cle = &k2,
            3 => m["edition"] = json!(if master { "station" } else { "master" }),
            4 => m["arch"] = json!("aarch64-musl"),
            5 => m["version"] = json!(*g.pick(&["", "a b", "1.0/2", "é"])),
            6 => m["version"] = json!("a".repeat(128 + g.below(2) as usize)),
            7 => m["size"] = json!(bin.len() + 1),
            8 => m["sha256"] = json!(sha(b"x")),
            9 => shaq = Some(sha(&up)),
            10 => shaq = Some(format!(" \u{2003}{}\n", sha(&up).to_uppercase())),
            11 => shaq = Some(sha(b"autre")),
            12 => shaq = Some("abc".into()),
            13 => shaq = Some("  ".into()),
            14 => shaq = Some(format!("{}g", &sha(&up)[..63])),
            15 => m["version"] = json!(7),
            _ => {}
        }
        let sig = signe(rel_cle, &m);
        let mut release = json!({"manifest": m, "signature": sig});
        match g.below(30) {
            0 => release = json!(null),
            1 => release["signature"] = json!(5),
            2 => release.as_object_mut().unwrap().remove("manifest").map(|_| ()).unwrap_or(()),
            3 => release["signature"] = json!(sig.replace("ed25519:", "")),
            _ => {}
        }
        // scène du dossier de base
        let root = disque::racine(10_000 + n);
        let sc = match g.below(12) {
            0 => "f base 644 00".to_string(),
            1 => "d base 755\nl base/bin ../x".to_string(),
            2 => format!("d base 755\nd base/bin 755\nd base/bin/{version}-{} 755", &sha(&bin)[..8]),
            3 => "d base 555".to_string(),
            _ => "d base 755".to_string(),
        };
        disque::scene(&root, &sc);
        let base = root.join("base");
        let r = rt.block_on(install(&base, ed(master), &up, shaq.as_deref(), key.as_deref(), &release));
        let forme = masque_pending(&base);
        let _ = std::fs::set_permissions(&base, std::os::unix::fs::PermissionsExt::from_mode(0o755));
        let mut i = W::new();
        i.x(sc.as_bytes()).b(master).x(&up).b(shaq.is_some()).x(shaq.unwrap_or_default().as_bytes()).b(key.is_some())
            .x(key.unwrap_or_default().as_bytes()).x(serde_json::to_string(&release).unwrap().as_bytes());
        let mut o = W::new();
        match r {
            Ok(v) => o.b(true).x(serde_json::to_string(&v).unwrap().as_bytes()),
            Err(e) => o.b(false).x(format!("{e:#}").as_bytes()),
        };
        o.x(forme.as_bytes()).x(disque::releve(&root).as_bytes());
        c.case("smj_mu_install", &i, &o);
        let _ = std::fs::remove_dir_all(&root);
        if n % 100 == 0 {
            eprintln!("smj_mu_install : {n}");
        }
    }
}
fn alea(g: &mut Rng, max: u64) -> Vec<u8> { let n = g.below(max) as usize; g.bytes(n) }

//! records.rs (copie à l'identique : copie_records.rs, pour `list_bounded` et `read_check_text`
//! privées) sur de vrais dossiers temporaires : configuration aléatoire (sorties `file`, `rinex`,
//! autres ; dossiers relatifs, absolus, absents, liens), jours et fichiers (noms valides ou non,
//! liens, FIFO, sous-dossiers ; contenus texte, non ASCII, hors UTF-8, gzip simples, multiples,
//! tronqués, corrompus, à en-têtes facultatifs, CRINEX valides ou non, 500 000 lignes et plus),
//! puis suite d'opérations : liste bornée, résolution, contrôle, contrôle à limites réduites,
//! suppression ; arborescence finale. Le dossier de base est remplacé par « @ » ; une erreur
//! `std::io::Error` (système, gzip, UTF-8) n'est comparée que par sa classe (« io »).

use crate::copie_records as rec;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;
use std::path::{Path, PathBuf};

use station_core::config::Config;

fn gz(b: &[u8]) -> Vec<u8> {
    let mut e = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::new(6));
    e.write_all(b).unwrap();
    e.finish().unwrap()
}

/// En-tête gzip à champs facultatifs (FEXTRA, FNAME, FCOMMENT, FHCRC) suivi du corps de `gz(b)`.
fn gz_entete(b: &[u8], flags: u8, crc_faux: bool) -> Vec<u8> {
    let simple = gz(b);
    let mut h = vec![0x1f, 0x8b, 8, flags, 0, 0, 0, 0, 0, 3];
    if flags & 4 != 0 {
        h.extend_from_slice(&[3, 0, b'a', b'b', b'c']);
    }
    if flags & 8 != 0 {
        h.extend_from_slice(b"nom.rnx\0");
    }
    if flags & 16 != 0 {
        h.extend_from_slice(b"commentaire\0");
    }
    if flags & 2 != 0 {
        let mut c = flate2::Crc::new();
        c.update(&h);
        let v = (c.sum() as u16) ^ if crc_faux { 1 } else { 0 };
        h.extend_from_slice(&v.to_le_bytes());
    }
    h.extend_from_slice(&simple[10..]);
    h
}

fn crinex() -> (String, String) {
    let t = include_str!("../../../oracle/crates/gnss-engine/tests/data/tlsg-galileo-extrait.rnx");
    // en-tête et une époque
    let mut out = String::new();
    let mut epochs = 0;
    for l in t.split_inclusive('\n') {
        if l.starts_with('>') {
            epochs += 1;
            if epochs == 2 {
                break;
            }
        }
        out.push_str(l);
    }
    let c = gnss_engine::crinex::compress(&out, "oracle", "21-Nov-26 00:00").unwrap();
    (out, c)
}

/// Contenus : (octets, ou nombre de « \n » à produire).
fn banque(g: &mut Rng, crx: &str) -> (Vec<u8>, u64) {
    let texte = b"     3.04           OBSERVATION DATA\nligne 2\r\nfin".to_vec();
    match g.below(26) {
        0 => (Vec::new(), 0),
        1 | 2 => (texte, 0),
        3 => ("été non ASCII\n".as_bytes().to_vec(), 0),
        4 => (b"\xff\xfe\n".to_vec(), 0),
        5 | 6 => (gz(&texte), 0),
        7 => {
            let mut v = gz(b"premier\n");
            v.extend(gz(b"second\n"));
            if g.chance(1, 3) {
                v.extend(gz(b""));
            }
            (v, 0)
        }
        8 => {
            let mut v = gz(&texte);
            v.extend_from_slice(g.pick(&[&b"x"[..], b"\0\0\0\0", b"\x1f\x8b", b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x00\x03"]));
            (v, 0)
        }
        9 => {
            let v = gz(&texte);
            let n = g.below(v.len() as u64) as usize;
            (v[..n].to_vec(), 0)
        }
        10 => {
            let mut v = gz(&texte);
            let n = v.len();
            let k = n - 1 - g.below(8) as usize;
            v[k] ^= 1 << g.below(8);
            (v, 0)
        }
        11 => {
            let flags = *g.pick(&[2u8, 4, 8, 16, 30, 32, 64, 128, 0x1e]);
            (gz_entete(&texte, flags, g.chance(1, 4)), 0)
        }
        12 => (gz(&vec![b'\n'; *g.pick(&[500_000usize, 500_001])]), 0),
        13 => (crx.as_bytes().to_vec(), 0),
        15 => {
            let mut v = crx.as_bytes().to_vec();
            let n = v.len();
            let k = 200 + g.below((n - 200) as u64) as usize;
            v[k] = *g.pick(&[b'&', b' ', b'x', b'\n']);
            (v, 0)
        }
        16 => (gz(crx.as_bytes()), 0),
        17 => (b"3.0 CRINEX VERS / TYPE\nrien\n".to_vec(), 0),
        18 => (gz(b"\xc3\x28\n"), 0),
        19 => (Vec::new(), *g.pick(&[499_999u64, 500_000, 500_001])),
        20 | 21 => {
            // corps deflate abîmé à un endroit quelconque
            let mut v = gz(&g.bytes(300));
            let k = 10 + g.below((v.len() - 10) as u64) as usize;
            v[k] = g.below(256) as u8;
            (v, 0)
        }
        22 => (gz(&g.bytes(64)), 0),
        23 if g.chance(1, 40) => {
            let mut v = gz_entete(b"x", 8, false);
            // nom de 65536 octets : champ trop long pour flate2
            let mut h = vec![0x1f, 0x8b, 8, 8, 0, 0, 0, 0, 0, 3];
            h.extend(vec![b'n'; *g.pick(&[65534usize, 65535, 65536])]);
            h.push(0);
            h.extend_from_slice(&v[10 + 8..]);
            v = h;
            (v, 0)
        }
        24 => (b"3.0".to_vec(), 0),
        _ => {
            let n = g.below(40) as usize;
            (g.bytes(n), 0)
        }
    }
}

const JOURS: [&str; 6] = ["20261107", "20261108", "20261231", "2026110", "abcdefgh", "20261107x"];
const NOMS: [&str; 12] = [
    "a.rnx", "b.crx.gz", "c.gz", ".cache", "x.tmp", "esp ace", "nom.gz", "sub", "lien", "fifo", "e-f_g.26O",
    "nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn",
];
const DOSSIERS: [&str; 9] =
    ["archive", "archive", "archive", "rinex", "absent", "lien-dossier", "@/archive", "@/archive", "archive/../rinex"];

fn config(g: &mut Rng) -> String {
    let mut t = String::new();
    let np = g.range_i(1, 2);
    for p in 0..np {
        t.push_str(&format!("[[pipeline]]\nid = \"p{p}\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:1\"\n"));
        for _ in 0..g.range_i(1, 3) {
            match g.below(7) {
                0 => t.push_str("[[pipeline.output]]\nkind = \"tcp_server\"\nlisten = \"127.0.0.1:2101\"\n"),
                1 | 2 => {
                    t.push_str(&format!("[[pipeline.output]]\nkind = \"file\"\ndir = \"{}\"\n", g.pick(&DOSSIERS)));
                    if g.chance(1, 2) {
                        t.push_str(&format!("keep_days = {}\n", g.below(40)));
                    }
                }
                _ => {
                    t.push_str(&format!("[[pipeline.output]]\nkind = \"rinex\"\ndir = \"{}\"\n", g.pick(&DOSSIERS)));
                    if g.chance(1, 2) {
                        t.push_str("period = \"daily\"\n");
                    }
                }
            }
        }
    }
    t
}

fn fnv(b: &[u8]) -> u64 {
    let mut h: u64 = 0xcbf29ce484222325;
    for &c in b {
        h ^= c as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    h
}

/// Texte rendu : en entier jusqu'à 2048 octets, sinon longueur et empreinte FNV-1a.
fn texte(o: &mut W, t: &str) {
    if t.len() <= 2048 {
        o.x(t.as_bytes());
    } else {
        o.t(t.len()).t(fnv(t.as_bytes()));
    }
}

fn erreur(o: &mut W, e: &anyhow::Error, base: &str) {
    if let Some(io) = e.downcast_ref::<std::io::Error>() {
        if io.to_string() == e.to_string() {
            o.t("E").t("io");
            return;
        }
    }
    o.t("E").x(e.to_string().replace(base, "@").as_bytes());
}

fn arbre(base: &Path) -> String {
    fn visite(base: &Path, d: &Path, out: &mut Vec<String>) {
        let Ok(rd) = std::fs::read_dir(d) else { return };
        for e in rd.flatten() {
            let p = e.path();
            let rel = p.strip_prefix(base).unwrap().to_string_lossy().to_string();
            let m = std::fs::symlink_metadata(&p).unwrap();
            let t = m.file_type();
            if t.is_symlink() {
                out.push(format!("{rel} l"));
            } else if t.is_dir() {
                out.push(format!("{rel} d"));
                visite(base, &p, out);
            } else if t.is_file() {
                out.push(format!("{rel} f {}", m.len()));
            } else {
                out.push(format!("{rel} o"));
            }
        }
    }
    let mut out = Vec::new();
    visite(base, base, &mut out);
    out.sort();
    out.join("\n")
}

pub fn records<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x2EC0);
    let (_, crx) = crinex();
    for k in 0..3000 {
        let base = PathBuf::from(format!("/tmp/essai-0/station-oracle-rec-{}-{k}", std::process::id()));
        let bs = base.display().to_string();
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&base).unwrap();
        let mut i = W::new();
        let mut o = W::new();
        let toml = config(&mut g);
        i.x(toml.as_bytes());
        // arborescence : (0 dossier, 1 fichier, 2 lien, 3 FIFO)
        let n = g.range_i(2, 20);
        let mut faits: Vec<String> = Vec::new();
        i.t(n);
        for _ in 0..n {
            let d = *g.pick(&["archive", "rinex", "archive", "archive", "autre"]);
            let j = if g.chance(4, 5) { *g.pick(&JOURS[..3]) } else { *g.pick(&JOURS) };
            let nom = *g.pick(&NOMS);
            let kind = match nom {
                "sub" => 0,
                "lien" => 2,
                "fifo" => 3,
                _ => 1,
            };
            let p = base.join(d).join(j);
            let _ = std::fs::create_dir_all(&p);
            let f = p.join(nom);
            faits.push(format!("{j}/{nom}"));
            faits.push(format!("{j}/{nom}"));
            faits.push(j.to_string());
            i.x(d.as_bytes()).x(j.as_bytes()).x(nom.as_bytes()).t(kind);
            match kind {
                0 => {
                    let _ = std::fs::create_dir_all(f.join("x"));
                    let _ = std::fs::write(f.join("x/y"), b"abc");
                }
                1 => {
                    let (b, nl) = banque(&mut g, &crx);
                    let s = 1_700_000_000 + g.below(100_000_000) as i64;
                    let ns = g.below(1_000_000_000) as i64;
                    i.x(&b).t(nl).t(s).t(ns);
                    if !f.exists() || std::fs::symlink_metadata(&f).is_ok_and(|m| m.is_file()) {
                        let mut v = b;
                        if nl > 0 {
                            v = vec![b'\n'; nl as usize];
                        }
                        let _ = std::fs::write(&f, &v);
                        let cs = std::ffi::CString::new(f.as_os_str().as_encoded_bytes()).unwrap();
                        let ts = [libc::timespec { tv_sec: s, tv_nsec: ns }, libc::timespec { tv_sec: s, tv_nsec: ns }];
                        unsafe { libc::utimensat(libc::AT_FDCWD, cs.as_ptr(), ts.as_ptr(), 0) };
                    }
                }
                2 => {
                    let t = *g.pick(&["a.rnx", "../20261108", "/etc/hostname", "sub"]);
                    i.x(t.as_bytes());
                    let _ = std::os::unix::fs::symlink(t, &f);
                }
                _ => {
                    let cs = std::ffi::CString::new(f.as_os_str().as_encoded_bytes()).unwrap();
                    unsafe { libc::mkfifo(cs.as_ptr(), 0o600) };
                }
            }
        }
        if g.chance(1, 4) {
            i.t(1);
            let _ = std::os::unix::fs::symlink("archive", base.join("lien-dossier"));
        } else {
            i.t(0);
        }
        let cfg = Config::parse(&toml.replace('@', &bs));
        let Ok(cfg) = cfg else {
            panic!("config refusée : {toml}");
        };
        let nops = g.range_i(1, 9);
        i.t(nops);
        for _ in 0..nops {
            let op = g.below(4);
            i.t(op);
            if op == 0 {
                let (e, f, d, n) = if g.chance(1, 3) {
                    (16_384, 4_096, 366, 64)
                } else {
                    (g.below(30) as usize, g.below(12) as usize, g.below(5) as usize, g.below(4) as usize)
                };
                i.t(e).t(f).t(d).t(n);
                let v = rec::list_bounded(&cfg, &base, e, f, d, n);
                o.x(serde_json::to_string(&v).unwrap().replace(&bs, "@").as_bytes());
                continue;
            }
            let p = *g.pick(&["p0", "p0", "p0", "p0", "p1", "p9"]);
            let idx = if g.chance(4, 5) { g.below(2) } else { g.below(4) } as usize;
            let rel = if !faits.is_empty() && g.chance(3, 5) {
                g.pick(&faits).clone()
            } else if g.chance(1, 6) {
                g.pick(&["", "20261107/", "20261107/a.rnx/x", "2026110/a.rnx", "20261107/.cache", "../x", "20261107/esp ace"])
                    .to_string()
            } else if g.chance(1, 3) {
                g.pick(&JOURS).to_string()
            } else {
                format!("{}/{}", g.pick(&JOURS[..3]), g.pick(&NOMS))
            };
            i.x(p.as_bytes()).t(idx).x(rel.as_bytes());
            let r = match rec::resolve(&cfg, &base, p, idx, &rel) {
                Ok(r) => r,
                Err(e) => {
                    erreur(&mut o, &e, &bs);
                    continue;
                }
            };
            o.t("ok");
            match op {
                1 => match rec::check_text(&r) {
                    Ok(t) => texte(&mut o, &t),
                    Err(e) => erreur(&mut o, &e, &bs),
                },
                2 => {
                    let raw = *g.pick(&[0u64, 3, 20, 47, 100, 4096, 1 << 20]);
                    let txt = *g.pick(&[0u64, 3, 20, 47, 100, 4096, 600_000]);
                    i.t(raw).t(txt);
                    match rec::read_check_text(&r, raw, txt) {
                        Ok(t) => texte(&mut o, &t),
                        Err(e) => erreur(&mut o, &e, &bs),
                    }
                }
                _ => match rec::delete(&r) {
                    Ok(n) => {
                        o.t(n);
                    }
                    Err(e) => erreur(&mut o, &e, &bs),
                },
            }
        }
        o.x(arbre(&base).as_bytes());
        c.case("st_records", &i, &o);
        let _ = std::fs::remove_dir_all(&base);
    }
}

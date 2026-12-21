//! archive_dir.rs et config_file.rs (copies à l'identique, essais retirés : copie_*.rs) sur de
//! vrais dossiers temporaires : suites d'opérations (liens symboliques et durs, FIFO, dossiers
//! remplacés, droits, verrous des instantanés, éditions extérieures), résultat de chaque
//! opération et arborescence finale (types, droits, contenus ; UUID et horodatages normalisés).

use crate::copie_archive_dir as ad;
use crate::copie_config_file as cf;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};

const NOMS: [&str; 14] = [
    "station.toml", "f", "d", "d/e", "d/e/f", "secrets", "secrets/pw", "secrets/x", "lien", "d/lien", "fifo", "dur",
    "jour", "jour/a",
];

/// Arborescence : chemins relatifs triés, type, droits, contenu ou cible ; UUID et dates normalisés.
pub fn arbre(base: &Path) -> String {
    fn visite(base: &Path, d: &Path, out: &mut Vec<String>) {
        let Ok(rd) = std::fs::read_dir(d) else { return };
        let mut v: Vec<_> = rd.filter_map(|e| e.ok()).map(|e| e.path()).collect();
        v.sort();
        for p in v {
            let rel = p.strip_prefix(base).unwrap().to_string_lossy().to_string();
            let m = std::fs::symlink_metadata(&p).unwrap();
            let mode = m.permissions().mode() & 0o777;
            let t = m.file_type();
            if t.is_symlink() {
                out.push(format!("{rel} l {}", std::fs::read_link(&p).unwrap().display()));
            } else if t.is_dir() {
                out.push(format!("{rel} d {mode:o}"));
                visite(base, &p, out);
            } else if t.is_file() {
                out.push(format!("{rel} f {mode:o} {}", String::from_utf8_lossy(&std::fs::read(&p).unwrap_or_default())));
            } else {
                out.push(format!("{rel} o {mode:o}"));
            }
        }
    }
    let mut out = Vec::new();
    visite(base, base, &mut out);
    let mut l: Vec<String> = out.into_iter().map(|s| normalise(&s)).collect();
    l.sort();
    l.join("\n")
}

/// UUID → U, horodatage AAAAMMJJTHHMMSSZ → S.
pub fn normalise(s: &str) -> String {
    let b = s.as_bytes();
    let mut o = String::new();
    let mut i = 0;
    let hex = |c: u8| c.is_ascii_hexdigit() && !c.is_ascii_uppercase();
    while i < b.len() {
        if i + 36 <= b.len()
            && (0..36).all(|k| if [8, 13, 18, 23].contains(&k) { b[i + k] == b'-' } else { hex(b[i + k]) })
        {
            o.push('U');
            i += 36;
            continue;
        }
        if i + 16 <= b.len() && (0..16).all(|k| match k { 8 => b[i + k] == b'T', 15 => b[i + k] == b'Z', _ => b[i + k].is_ascii_digit() }) {
            o.push('S');
            i += 16;
            continue;
        }
        let ch = s[i..].chars().next().unwrap();
        o.push(ch);
        i += ch.len_utf8();
    }
    o
}

fn mise_en_place(g: &mut Rng, base: &Path, i: &mut W) {
    let n = g.below(8);
    i.t(n);
    for _ in 0..n {
        let r = *g.pick(&NOMS);
        let p = base.join(r);
        match g.below(6) {
            0 => {
                let mode = *g.pick(&[0o700u32, 0o755, 0o750]);
                i.t(0).x(r.as_bytes()).t(mode);
                let _ = std::fs::create_dir_all(&p);
                let _ = std::fs::set_permissions(&p, std::fs::Permissions::from_mode(mode));
            }
            1 | 2 => {
                let c = format!("contenu {}\n", g.below(100));
                let mode = *g.pick(&[0o600u32, 0o644, 0o640]);
                i.t(1).x(r.as_bytes()).x(c.as_bytes()).t(mode);
                if let Some(pa) = p.parent() {
                    let _ = std::fs::create_dir_all(pa);
                }
                if !fifo(&p) && std::fs::write(&p, &c).is_ok() {
                    let _ = std::fs::set_permissions(&p, std::fs::Permissions::from_mode(mode));
                }
            }
            3 => {
                let t = *g.pick(&["station.toml", "d", "..", "absent", "f"]);
                i.t(2).x(r.as_bytes()).x(t.as_bytes());
                let _ = std::os::unix::fs::symlink(t, &p);
            }
            4 => {
                let t = *g.pick(&["station.toml", "f"]);
                i.t(3).x(r.as_bytes()).x(t.as_bytes());
                let _ = std::fs::hard_link(base.join(t), &p);
            }
            _ => {
                i.t(4).x(r.as_bytes());
                let c = std::ffi::CString::new(p.as_os_str().as_encoded_bytes()).unwrap();
                unsafe { libc::mkfifo(c.as_ptr(), 0o600) };
            }
        }
    }
}

/// Une FIFO bloquerait l'écriture des essais : jamais écrite (des deux côtés).
fn fifo(p: &Path) -> bool {
    use std::os::unix::fs::FileTypeExt;
    std::fs::metadata(p).is_ok_and(|m| m.file_type().is_fifo())
}

fn ecrire(f: &mut std::fs::File, c: &[u8]) -> anyhow::Result<()> {
    f.write_all(c)?;
    Ok(())
}

pub fn files<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xF11E5);
    for k in 0..2500 {
        let base = PathBuf::from(format!("/tmp/essai-0/station-oracle-fs-{}-{k}", std::process::id()));
        let _ = std::fs::remove_dir_all(&base);
        std::fs::create_dir_all(&base).unwrap();
        let mut i = W::new();
        let mut o = W::new();
        mise_en_place(&mut g, &base, &mut i);
        let mut snaps: Vec<Option<cf::Snapshot>> = vec![None, None];
        let n = g.range_i(1, 10);
        i.t(n);
        for _ in 0..n {
            let r = *g.pick(&NOMS);
            let p = base.join(r);
            let op = g.below(20);
            i.t(op).x(r.as_bytes());
            match op {
                0 => {
                    let ok = ad::append(&p).and_then(|mut f| f.write_all(b"+ajout")).is_ok();
                    o.b(ok);
                }
                1 => {
                    o.b(ad::append_read(&p).is_ok());
                }
                2 => match ad::read(&p) {
                    Ok(mut f) => {
                        let mut s = Vec::new();
                        let _ = std::io::Read::read_to_end(&mut f, &mut s);
                        o.x(&s);
                    }
                    Err(_) => {
                        o.t("E");
                    }
                },
                3 => {
                    o.b(ad::open(&p).is_ok());
                }
                4 => {
                    o.b(ad::create(&p).is_ok());
                }
                5 => {
                    let echec = g.chance(1, 4);
                    i.b(echec);
                    let res = ad::publish(&p, |f| if echec { anyhow::bail!("interruption") } else { ecrire(f, b"publie") });
                    match res {
                        Ok(s) => o.t(s),
                        Err(_) => o.t("E"),
                    };
                }
                6 => {
                    let max = g.below(4) as usize;
                    i.t(max);
                    let ok = ad::open(&base).and_then(|d| ad::remove_flat_day(&d, std::ffi::OsStr::new(r), max)).is_ok();
                    o.b(ok);
                }
                7 => {
                    let lim = *g.pick(&[0u64, 5, 1024, 4 * 1024 * 1024, 4 * 1024 * 1024 + 1]);
                    i.t(lim);
                    match cf::read_secret(&p, lim) {
                        Ok(t) => o.x(t.as_bytes()),
                        Err(_) => o.t("E"),
                    };
                }
                8 => {
                    o.b(cf::replace_secret(&p, b"secret").is_ok());
                }
                9 => {
                    o.b(cf::create_secret(&p, b"secret2").is_ok());
                }
                10 => {
                    match cf::remove_secret(&p) {
                        Ok(b) => o.b(b),
                        Err(_) => o.t("E"),
                    };
                }
                11 => {
                    match cf::read_external(&p) {
                        Ok(t) => o.x(t.as_bytes()),
                        Err(_) => o.t("E"),
                    };
                }
                12 | 13 => {
                    let s = g.below(2) as usize;
                    i.t(s);
                    snaps[s] = None;
                    match cf::Snapshot::open(&p) {
                        Ok(sn) => {
                            o.x(sn.text.as_bytes());
                            snaps[s] = Some(sn);
                        }
                        Err(_) => {
                            o.t("E");
                        }
                    }
                }
                14 | 15 => {
                    let s = g.below(2) as usize;
                    let kind = *g.pick(&["reglage", "conseil", "correction", "autre"]);
                    i.t(s).x(kind.as_bytes());
                    match snaps[s].as_ref().map(|sn| sn.commit("nouveau = 1\n", kind)) {
                        None => o.t("N"),
                        Some(Ok(b)) => o.x(normalise(&b.strip_prefix(&base).map(|x| x.to_string_lossy().to_string()).unwrap_or_else(|_| b.display().to_string())).as_bytes()),
                        Some(Err(_)) => o.t("E"),
                    };
                }
                16 => {
                    let s = g.below(2) as usize;
                    let name = *g.pick(&["station.toml.avant-1", "f.x", "station.toml.tmp", "station.toml.a/b", "autre"]);
                    i.t(s).x(name.as_bytes());
                    match snaps[s].as_ref().map(|sn| sn.read_copy(name)) {
                        None => o.t("N"),
                        Some(Ok(t)) => o.x(t.as_bytes()),
                        Some(Err(_)) => o.t("E"),
                    };
                }
                17 => {
                    let s = g.below(2) as usize;
                    i.t(s);
                    match snaps[s].as_ref().map(|sn| sn.require_private()) {
                        None => o.t("N"),
                        Some(Ok(())) => o.t(1),
                        Some(Err(_)) => o.t(0),
                    };
                }
                18 => {
                    // édition extérieure
                    if !fifo(&p) {
                        let _ = std::fs::write(&p, "edite = 2\n");
                    }
                }
                _ => {
                    let s = g.below(2) as usize;
                    i.t(s);
                    snaps[s] = None;
                }
            }
        }
        drop(snaps);
        o.x(arbre(&base).as_bytes());
        c.case("st_files", &i, &o);
        let _ = std::fs::remove_dir_all(&base);
    }
}

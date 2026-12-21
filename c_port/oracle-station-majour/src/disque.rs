//! Scènes sur un vrai dossier, décrites par un script que le programme d'essai C refait à
//! l'identique (station-majour/tests/mj_th.h), puis relevé de l'arbre obtenu.
//!
//! Script : une ligne par opération, chemins relatifs à la racine de la scène :
//!   `d <chemin> <mode octal>`   dossier
//!   `f <chemin> <mode octal> <contenu hex>` fichier (contenu `@exe` : l'exécutable en cours)
//!   `l <chemin> <cible>`        lien symbolique
//!   `h <chemin> <existant>`     lien physique vers un chemin de la scène
//!   `p <chemin>`                tube nommé (FIFO)
//!   `s <chemin> <taille>`       fichier creux de cette taille (0644 & ~umask)
//!   `t <chemin> <secondes>`     date de modification
//! Relevé : entrées triées (après masquage), une par ligne : `d nom mode`, `f nom mode contenu`
//! (contenu en hex, ou `@exe` s'il est identique à l'exécutable en cours), `l nom cible`, `p nom`.
//! Les UUID (8-4-4-4-12 chiffres hexadécimaux minuscules) sont remplacés par `*`.

use std::os::unix::fs::{MetadataExt, PermissionsExt};
use std::path::Path;

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

fn unhex(s: &str) -> Vec<u8> {
    (0..s.len() / 2).map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).unwrap()).collect()
}

pub fn exe() -> Vec<u8> {
    std::fs::read(std::env::current_exe().unwrap()).unwrap()
}

/// Refait le script sous `root` (dossier existant, vide).
pub fn scene(root: &Path, script: &str) {
    for l in script.lines() {
        let v: Vec<&str> = l.splitn(4, ' ').collect();
        let p = root.join(v[1]);
        match v[0] {
            "d" => {
                std::fs::create_dir(&p).unwrap();
                std::fs::set_permissions(&p, std::fs::Permissions::from_mode(u32::from_str_radix(v[2], 8).unwrap())).unwrap();
            }
            "f" => {
                let b = if v[3] == "@exe" { exe() } else { unhex(v[3]) };
                std::fs::write(&p, b).unwrap();
                std::fs::set_permissions(&p, std::fs::Permissions::from_mode(u32::from_str_radix(v[2], 8).unwrap())).unwrap();
            }
            "l" => std::os::unix::fs::symlink(v[2], &p).unwrap(),
            "h" => std::fs::hard_link(root.join(v[2]), &p).unwrap(),
            "s" => std::fs::File::create(&p).unwrap().set_len(v[2].parse().unwrap()).unwrap(),
            "p" => {
                let c = std::ffi::CString::new(p.to_str().unwrap()).unwrap();
                assert_eq!(unsafe { libc::mkfifo(c.as_ptr(), 0o600) }, 0);
            }
            "t" => {
                let f = std::fs::File::options().write(true).open(&p).unwrap();
                f.set_modified(std::time::UNIX_EPOCH + std::time::Duration::from_secs(v[2].parse().unwrap())).unwrap();
            }
            _ => unreachable!(),
        }
    }
}

/// Remplace les UUID par `*`.
pub fn masque(s: &str) -> String {
    let b = s.as_bytes();
    let forme = |i: usize| -> bool {
        if i + 36 > b.len() {
            return false;
        }
        (0..36).all(|k| match k {
            8 | 13 | 18 | 23 => b[i + k] == b'-',
            _ => matches!(b[i + k], b'0'..=b'9' | b'a'..=b'f'),
        })
    };
    let mut out = Vec::new();
    let mut i = 0;
    while i < b.len() {
        if forme(i) {
            out.push(b'*');
            i += 36;
        } else {
            out.push(b[i]);
            i += 1;
        }
    }
    String::from_utf8(out).unwrap()
}

fn walk(root: &Path, rel: &str, exe: &[u8], out: &mut Vec<String>) {
    let dir = if rel.is_empty() { root.to_path_buf() } else { root.join(rel) };
    let mut names: Vec<String> = std::fs::read_dir(&dir).unwrap().map(|e| e.unwrap().file_name().into_string().unwrap()).collect();
    names.sort();
    for n in names {
        let r = if rel.is_empty() { n.clone() } else { format!("{rel}/{n}") };
        let p = root.join(&r);
        let m = std::fs::symlink_metadata(&p).unwrap();
        let mode = m.mode() & 0o7777;
        let ft = m.file_type();
        use std::os::unix::fs::FileTypeExt;
        if ft.is_symlink() {
            out.push(format!("l {} {}", masque(&r), masque(std::fs::read_link(&p).unwrap().to_str().unwrap())));
        } else if ft.is_dir() {
            out.push(format!("d {} {mode:o}", masque(&r)));
            walk(root, &r, exe, out);
        } else if ft.is_fifo() {
            out.push(format!("p {}", masque(&r)));
        } else {
            let b = std::fs::read(&p).unwrap();
            let c = if b == exe { "@exe".to_string() } else { hex(&b) };
            out.push(format!("f {} {mode:o} {c}", masque(&r)));
        }
    }
}

/// Relevé de l'arbre sous `root`.
pub fn releve(root: &Path) -> String {
    let exe = exe();
    let mut v = Vec::new();
    walk(root, "", &exe, &mut v);
    v.sort();
    v.join("\n")
}

/// Dossier de scène vide, propre au processus.
pub fn racine(n: u64) -> std::path::PathBuf {
    let p = std::env::temp_dir().join(format!("smj-oracle-{}-{n}", std::process::id()));
    let _ = std::fs::remove_dir_all(&p);
    std::fs::create_dir_all(&p).unwrap();
    p
}

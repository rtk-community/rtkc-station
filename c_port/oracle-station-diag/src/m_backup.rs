//! Parité de `backup.rs` : `slug`, `ours` (privée, recopiée), `recipients`, `collect` sur des
//! arborescences simulées (dates et droits fixés), `write_archive` (archive Rust déchiffrée par le
//! C : même tar au bit près ; tar refait par le C à la même date : même tar), `list` et `restore`
//! (archives intactes, tronquées, altérées, autre clé, fichier de clé invalide), `run_once`
//! (doublure de rclone : copie locale, dépôt, conservation, échecs ; état, journal, dossiers).
//! Les fonctions de backup.rs sont appelées telles quelles, sauf `ours` (privée).

use std::io::{Read, Write};
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};

use station_core::backup;

use crate::tok::{Corpus, Rng, W};

/// `backup::ours` (recopiée : privée).
fn ours(names: impl Iterator<Item = String>, slug: &str) -> Vec<String> {
    let p = format!("{}{slug}-", backup::PREFIX);
    let mut v: Vec<String> = names.filter(|n| n.starts_with(&p) && n.ends_with(backup::EXT)).collect();
    v.sort();
    v
}

fn base(nom: &str) -> PathBuf {
    std::env::temp_dir().join(format!("sd-oracle-{nom}-{}", std::process::id()))
}

/// Masque le dossier temporaire dans un texte.
fn masque(s: &str, b: &Path) -> String {
    s.replace(&b.display().to_string(), "<base>")
}

/// Classe d'erreur de lecture d'une archive : texte comparé tel quel pour les erreurs de clé,
/// de mauvaise clé et de restauration ; classe seule pour un en-tête ou un flux abîmé (textes de
/// nom, de flate2 et de tar non reproduits).
fn classe(e: &str) -> (String, Option<String>) {
    if e.starts_with("archive illisible") {
        ("E-entete".into(), None)
    } else if e.starts_with("déchiffrement : No matching keys") || e.starts_with("déchiffrement : Header MAC") {
        ("E-cle".into(), Some(e.to_string()))
    } else if e.starts_with("déchiffrement") {
        ("E-dechiffrement".into(), None)
    } else if e.starts_with("clé ")
        || e.starts_with("identity file")
        || e.contains("n'est pas vide")
        || e.starts_with("archive ")
        || e.contains("SHA-256 différent")
        || e.contains("chemin refusé")
    {
        ("E-texte".into(), Some(e.to_string()))
    } else {
        ("E-flux".into(), None)
    }
}

fn err_out(o: &mut W, e: &str, b: &Path) {
    let (c, t) = classe(&masque(e, b));
    o.t(c);
    if let Some(t) = t {
        o.x(t.as_bytes());
    }
}

pub fn simples<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xbac0);
    let noms = ["Base de l'Église n°2", "  ", "", "BASE", "a--b", "ÉÉÉ", "x".repeat(60).as_str().to_owned().leak(), "Station B (.2)", "a b c", "日本", "-", "z9"];
    for n in noms {
        let mut i = W::new();
        let mut o = W::new();
        i.x(n.as_bytes());
        o.x(backup::slug(n).as_bytes());
        c.case("sd_bk_slug", &i, &o);
    }
    for _ in 0..300 {
        let pool = ["é", "a", "B", "1", " ", "-", "_", "ß", "\u{1F600}", "Z"];
        let n = g.below(50) as usize;
        let s: String = (0..n).map(|_| *g.pick(&pool)).collect();
        let mut i = W::new();
        let mut o = W::new();
        i.x(s.as_bytes());
        o.x(backup::slug(&s).as_bytes());
        c.case("sd_bk_slug", &i, &o);
    }
    for _ in 0..200 {
        let slug = *g.pick(&["a", "ab", "station", "base-de-l-glise"]);
        let pool = [
            "rtkc-station-a-20261104T010000Z.tar.gz.age",
            "rtkc-station-ab-20261101T010000Z.tar.gz.age",
            "rtkc-station-a-20261103T010000Z.tar.gz.age",
            "autre.tar.gz.age",
            "rtkc-station-a-20261105T010000Z.tar.gz.age.part",
            "rtkc-station-station-x.tar.gz.age",
            "rtkc-station-a-.tar.gz.age",
            "RTKC-station-a-1.tar.gz.age",
            "rtkc-station-base-de-l-glise-2026.tar.gz.age",
        ];
        let n = g.below(8) as usize;
        let v: Vec<String> = (0..n).map(|_| g.pick(&pool).to_string()).collect();
        let mut i = W::new();
        let mut o = W::new();
        i.x(slug.as_bytes()).t(v.len());
        for x in &v {
            i.x(x.as_bytes());
        }
        let r = ours(v.into_iter(), slug);
        o.t(r.len());
        for x in &r {
            o.x(x.as_bytes());
        }
        c.case("sd_bk_ours", &i, &o);
    }
    // recipients
    let good = "age1t7rxyev2z3rw82stdlrrepyc39nvn86l5078zqkf5uasdy86jp6svpy7pa";
    let cas: Vec<Vec<String>> = vec![
        vec![],
        vec![good.into()],
        vec![format!("  {good}\n")],
        vec![good.to_uppercase()],
        vec!["age1pasunecle".into()],
        vec![good.replace("age1", "agf1")],
        vec![format!("{good}x")],
        vec!["AGE-SECRET-KEY-1GQ9778VQXMMJVE8SK7J6VT8UJ4HDQAJUVSFCWCM02D8GEWQ72PVQ2Y5J33".into()],
        vec![good.into(), "".into()],
        vec!["age1Abc".into()],
        vec!["é1qqqqqq".into()],
        vec!["age1qqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqq".into()],
    ];
    for l in cas {
        let mut i = W::new();
        let mut o = W::new();
        i.t(l.len());
        for x in &l {
            i.x(x.as_bytes());
        }
        match backup::recipients(&l) {
            Ok(v) => {
                o.t("ok").t(v.len());
                for r in v {
                    o.x(r.to_string().as_bytes());
                }
            }
            Err(e) => {
                o.t("err").x(format!("{e:#}").as_bytes());
            }
        }
        c.case("sd_bk_recipients", &i, &o);
    }
}

/// Une arborescence : (chemin relatif, contenu, droits, date) ; liens (chemin, cible) ; dossiers.
struct Arbre {
    files: Vec<(String, Vec<u8>, u32, i64)>,
    dirs: Vec<String>,
    links: Vec<(String, String)>,
}

fn poser(b: &Path, a: &Arbre) {
    for d in &a.dirs {
        std::fs::create_dir_all(b.join(d)).unwrap();
    }
    for (p, data, mode, mtime) in &a.files {
        let f = b.join(p);
        std::fs::create_dir_all(f.parent().unwrap()).unwrap();
        std::fs::write(&f, data).unwrap();
        std::fs::set_permissions(&f, std::fs::Permissions::from_mode(*mode)).unwrap();
        let c = std::ffi::CString::new(f.as_os_str().as_encoded_bytes()).unwrap();
        let ts = [libc::timespec { tv_sec: *mtime, tv_nsec: 0 }, libc::timespec { tv_sec: *mtime, tv_nsec: 0 }];
        unsafe { libc::utimensat(libc::AT_FDCWD, c.as_ptr(), ts.as_ptr(), 0) };
    }
    for (l, t) in &a.links {
        let f = b.join(l);
        std::fs::create_dir_all(f.parent().unwrap()).unwrap();
        std::os::unix::fs::symlink(t, f).unwrap();
    }
}

fn ecrire_arbre(i: &mut W, a: &Arbre) {
    i.t(a.dirs.len());
    for d in &a.dirs {
        i.x(d.as_bytes());
    }
    i.t(a.files.len());
    for (p, d, m, t) in &a.files {
        i.x(p.as_bytes()).x(d).t(m).t(t);
    }
    i.t(a.links.len());
    for (l, t) in &a.links {
        i.x(l.as_bytes()).x(t.as_bytes());
    }
}

fn arbre(g: &mut Rng, k: usize) -> Arbre {
    let mut a = Arbre { files: vec![], dirs: vec![], links: vec![] };
    let noms_haut = ["station.toml", "station.toml.avant-correction-20261104", "corrections.jsonl", "etat.json", "ca.pem", "autre.txt", "x.toml.bak", "notes", "vieille.tar.gz.age", "envoi.part", "b.jsonl.tmp", ".cache.json"];
    for n in noms_haut {
        if g.chance(2, 3) {
            let len = g.below(300) as usize;
            a.files.push((format!("conf/{n}"), g.bytes(len), *g.pick(&[0o600, 0o644, 0o640, 0o755]), 1_700_000_000 + g.below(1 << 24) as i64));
        }
    }
    for d in ["secrets", "receiver", "bin/history", "sauvegardes", ".git", "secrets/.cache", "receiver/a/b/c/d", "rtcm"] {
        if g.chance(2, 3) {
            a.dirs.push(format!("conf/{d}"));
            for j in 0..g.below(3) {
                let len = if g.chance(1, 12) { (4 << 20) + 1 } else { g.below(2000) as usize };
                let name = *g.pick(&["jeton", "um980.pkg", "x", "é.txt", "long-".repeat(30).as_str().to_owned().leak(), "f.tar.gz.age", "g.part"]);
                a.files.push((format!("conf/{d}/{name}{j}"), g.bytes(len), *g.pick(&[0o600, 0o400, 0o644]), 1_600_000_000 + g.below(1 << 20) as i64));
            }
        }
    }
    if g.chance(1, 3) {
        a.links.push(("conf/lien.toml".into(), "station.toml".into()));
    }
    if g.chance(1, 4) {
        a.links.push(("conf/secrets/lien".into(), "/etc/passwd".into()));
    }
    if g.chance(1, 4) {
        a.links.push(("conf/receiver".into(), "secrets".into()));
        a.dirs.retain(|d| d != "conf/receiver" && !d.starts_with("conf/receiver/"));
        a.files.retain(|f| !f.0.starts_with("conf/receiver/"));
    }
    // dossier d'état séparé (rangé sous etat/)
    if k % 3 == 1 {
        a.dirs.push("etat/secrets".into());
        a.files.push(("etat/backups.jsonl".into(), b"{}\n".to_vec(), 0o644, 1_700_000_000));
        a.files.push(("etat/secrets/k".into(), b"k".to_vec(), 0o600, 1_700_000_000));
    }
    if k % 11 == 5 {
        // plus de 64 Mio au total
        for j in 0..17 {
            a.files.push((format!("conf/secrets/gros{j}"), vec![7u8; 4 << 20], 0o600, 1_700_000_000));
        }
    }
    a.dirs.push("conf".into());
    a
}

fn collected_out(o: &mut W, c: &backup::Collected) {
    o.t(c.files.len());
    for (_, r) in &c.files {
        o.x(r.as_bytes());
    }
    o.t(c.skipped.len());
    for (r, w) in &c.skipped {
        o.x(r.as_bytes()).x(w.as_bytes());
    }
    o.t(c.total);
}

fn tar_de(arch: &[u8], key: &Path, b: &Path) -> Vec<u8> {
    let tmp = b.join("arch.tmp");
    std::fs::write(&tmp, arch).unwrap();
    // tar en clair : l'archive age + gzip relue comme `open_archive`
    let ids = age::IdentityFile::from_buffer(std::io::BufReader::new(std::fs::File::open(key).unwrap())).unwrap().into_identities().unwrap();
    let d = age::Decryptor::new(std::io::BufReader::new(std::fs::File::open(&tmp).unwrap())).unwrap();
    let r = d.decrypt(ids.iter().map(|i| i.as_ref() as &dyn age::Identity)).unwrap();
    let mut gz = flate2::read::GzDecoder::new(r);
    let mut v = Vec::new();
    gz.read_to_end(&mut v).unwrap();
    v
}

fn liste(b: &Path) -> Vec<(String, u32, Vec<u8>)> {
    let mut v = Vec::new();
    fn walk(d: &Path, rel: &str, v: &mut Vec<(String, u32, Vec<u8>)>) {
        let mut e: Vec<_> = std::fs::read_dir(d).unwrap().flatten().collect();
        e.sort_by_key(|x| x.file_name());
        for x in e {
            let n = x.file_name().to_string_lossy().to_string();
            let m = std::fs::symlink_metadata(x.path()).unwrap();
            let r = format!("{rel}{n}");
            if m.is_dir() {
                v.push((format!("{r}/"), m.permissions().mode() & 0o7777, vec![]));
                walk(&x.path(), &format!("{r}/"), v);
            } else {
                v.push((r, m.permissions().mode() & 0o7777, std::fs::read(x.path()).unwrap_or_default()));
            }
        }
    }
    walk(b, "", &mut v);
    v
}

pub fn archives<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xa2c1);
    let b = base("bk");
    let n_sc: usize = std::env::var("ST_BACKUP_SCENARIOS").ok().and_then(|v| v.parse().ok()).unwrap_or(40);
    for k in 0..n_sc {
        let _ = std::fs::remove_dir_all(&b);
        std::fs::create_dir_all(&b).unwrap();
        let a = arbre(&mut g, k);
        poser(&b, &a);
        let mut i = W::new();
        let mut o = W::new();
        ecrire_arbre(&mut i, &a);
        let state_sep = k % 3 == 1;
        let ex = ["conf/sauvegardes", "conf/rtcm"];
        i.b(state_sep);
        let cd = b.join("conf");
        let sd = if state_sep { b.join("etat") } else { b.join("conf") };
        let exv: Vec<PathBuf> = ex.iter().map(|e| b.join(e)).collect();
        match backup::collect(&cd, &sd, &exv) {
            Err(e) => {
                o.t("err").x(masque(&format!("{e:#}"), &b).as_bytes());
                c.case("sd_bk_archive", &i, &o);
                continue;
            }
            Ok(col) => {
                o.t("ok");
                collected_out(&mut o, &col);
                // clés : deux paires, l'archive pour la première (et parfois les deux)
                let k1 = b.join("cle1.txt");
                let k2 = b.join("cle2.txt");
                let p1 = backup::keygen(&k1).unwrap();
                let p2 = backup::keygen(&k2).unwrap();
                let both = g.chance(1, 3);
                let mut rl = vec![p1.clone()];
                if both {
                    rl.push(p2.clone());
                }
                let r = backup::recipients(&rl).unwrap();
                let station = *g.pick(&["Base é", "x", "", "\"guillemets\" \\ et \n ligne"]);
                let (n, buf) = backup::write_archive(&col, &r, station, Vec::new()).unwrap();
                let tar = tar_de(&buf, &k1, &b);
                o.t(n).x(&tar);
                i.x(station.as_bytes())
                    .x(std::fs::read(&k1).unwrap().as_slice())
                    .x(std::fs::read(&k2).unwrap().as_slice())
                    .b(both)
                    .x(&buf);
                // altérations : intacte, tronquée, octet changé, rien, autre clé, clé invalide
                let arch = b.join("a.tar.gz.age");
                let alter = k % 7;
                let mut abuf = buf.clone();
                match alter {
                    1 => abuf.truncate(g.below(abuf.len() as u64) as usize),
                    2 => {
                        let p = g.below(abuf.len() as u64) as usize;
                        abuf[p] ^= 1 << g.below(8);
                    }
                    3 => abuf.truncate(abuf.len() - 1),
                    _ => {}
                }
                std::fs::write(&arch, &abuf).unwrap();
                let key = match alter {
                    4 if !both => k2.clone(),
                    5 => {
                        let kb = b.join("cle-invalide.txt");
                        std::fs::write(&kb, "# commentaire\n\nAGE-SECRET-KEY-PASBON\n").unwrap();
                        kb
                    }
                    6 => b.join("cle-absente.txt"),
                    _ => k1.clone(),
                };
                i.t(alter).x(&abuf).t(match alter {
                    4 if !both => 2,
                    5 => 3,
                    6 => 4,
                    _ => 1,
                });
                i.b(k % 5 == 4);
                match backup::list(&arch, &key) {
                    Ok(l) => {
                        o.t("ok").t(l.len());
                        for (p, s) in l {
                            o.x(p.as_bytes()).t(s);
                        }
                    }
                    Err(e) => err_out(&mut o, &format!("{e:#}"), &b),
                }
                let to = b.join(if k % 5 == 4 { "conf" } else { "restaure" });
                match backup::restore(&arch, &key, &to) {
                    Ok(n) => {
                        o.t("ok").t(n);
                        for (p, m, d) in liste(&to) {
                            o.x(p.as_bytes()).t(m).x(&d);
                        }
                    }
                    Err(e) => err_out(&mut o, &format!("{e:#}"), &b),
                }
            }
        }
        c.case("sd_bk_archive", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&b);
}

/// `run_once` avec la doublure de rclone ; noms d'archive datés masqués.
fn masque_nom(s: &str) -> String {
    let mut out: Vec<u8> = Vec::new();
    let b = s.as_bytes();
    let mut i = 0;
    while i < b.len() {
        if i + 16 <= b.len()
            && b[i..i + 8].iter().all(|c| c.is_ascii_digit())
            && b[i + 8] == b'T'
            && b[i + 9..i + 15].iter().all(|c| c.is_ascii_digit())
            && b[i + 15] == b'Z'
        {
            out.extend_from_slice(b"<date>");
            i += 16;
        } else {
            out.push(b[i]);
            i += 1;
        }
    }
    String::from_utf8_lossy(&out).into_owned()
}

pub fn run_once<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x2b0);
    let b = base("bkrun");
    let rclone = std::env::var("ST_FAUX_RCLONE_SAUVEGARDE").unwrap_or_default();
    if rclone.is_empty() {
        return;
    }
    let rt = tokio::runtime::Builder::new_current_thread().enable_all().build().unwrap();
    for k in 0..30 {
        let _ = std::fs::remove_dir_all(&b);
        std::fs::create_dir_all(b.join("conf/secrets")).unwrap();
        std::fs::write(b.join("conf/station.toml"), "[station]\nname = \"x\"\n").unwrap();
        std::fs::write(b.join("conf/secrets/jeton"), "J").unwrap();
        let rc = b.join("rclone");
        std::fs::create_dir_all(&rc).unwrap();
        let k1 = b.join("cle.txt");
        let p1 = backup::keygen(&k1).unwrap();
        let mut i = W::new();
        let mut o = W::new();
        let with_dir = k % 4 != 1;
        let with_remote = k % 4 != 0;
        let keep = 1 + g.below(3) as usize;
        let recips = if k % 9 == 7 { vec!["age1mauvaise".to_string()] } else { vec![p1.clone()] };
        let station = *g.pick(&["Base", "Base é", ""]);
        let slug = backup::slug(station);
        let dir = b.join(if k % 10 == 3 { "conf/secrets/jeton/x" } else { "usb" });
        // archives anciennes, locales et distantes
        let n_old = g.below(4);
        let mut olds = Vec::new();
        for j in 0..n_old {
            olds.push(format!("rtkc-station-{slug}-2020010{}T000000Z.tar.gz.age", j + 1));
        }
        olds.push("autre.txt".into());
        if with_dir && k % 10 != 3 {
            std::fs::create_dir_all(&dir).unwrap();
            for o in &olds {
                std::fs::write(dir.join(o), "x").unwrap();
            }
        }
        // Audit ST-14 : « .part » des 10 prochaines secondes posés comme liens vers « victime ».
        let piege = with_dir && k % 10 == 8;
        if piege {
            std::fs::write(b.join("victime"), "V").unwrap();
            let t0 = chrono::Utc::now().timestamp();
            for s in 0..10 {
                let d = chrono::DateTime::from_timestamp(t0 + s, 0).unwrap().format("%Y%m%dT%H%M%SZ");
                let n = format!("{}{slug}-{d}{}.part", backup::PREFIX, backup::EXT);
                std::os::unix::fs::symlink("../victime", dir.join(n)).unwrap();
            }
        }
        if with_remote {
            std::fs::create_dir_all(rc.join("depot/chemin")).unwrap();
            for o in &olds {
                std::fs::write(rc.join("depot/chemin").join(o), "x").unwrap();
            }
        }
        let ctl = match k % 6 {
            2 => "failcopy\n",
            3 => "faillsf\n",
            4 => "faildelete\nextra rtkc-station-zz.tar.gz.age\n",
            5 => "silent\n",
            _ => "",
        };
        std::fs::write(rc.join("ctl"), ctl).unwrap();
        let remote = if k % 8 == 6 { "depot:chemin///".to_string() } else { "depot:chemin".to_string() };
        let cfg = backup::BackupConfig {
            dir: with_dir.then(|| dir.clone()),
            remote: with_remote.then(|| remote.clone()),
            recipients: recips.clone(),
            every_h: 24,
            keep,
        };
        i.b(with_dir).b(with_remote).t(keep).x(station.as_bytes()).x(std::fs::read(&k1).unwrap().as_slice());
        i.t(recips.len());
        for r in &recips {
            i.x(r.as_bytes());
        }
        i.b(k % 10 == 3).x(remote.as_bytes()).t(olds.len());
        for o in &olds {
            i.x(o.as_bytes());
        }
        i.x(ctl.as_bytes()).b(piege);
        std::env::set_var("STATION_RCLONE", &rclone);
        std::env::set_var("FAUX_RCLONE_DIR", &rc);
        let st = rt.block_on(backup::run_once(&cfg, station, &b.join("conf"), &b.join("conf"), vec![]));
        let mut line = serde_json::to_value(&st).unwrap();
        line["at_utc"] = serde_json::json!("<date>");
        if line["size"].as_u64().unwrap_or(0) > 0 {
            line["size"] = serde_json::json!("<taille>");
        }
        o.x(masque_nom(&masque(&serde_json::to_string(&line).unwrap(), &b)).as_bytes());
        // journal (dates masquées)
        let j = std::fs::read_to_string(b.join("conf/backups.jsonl")).unwrap_or_default();
        let mut jl = Vec::new();
        for l in j.lines() {
            let mut v: serde_json::Value = serde_json::from_str(l).unwrap();
            v["at_utc"] = serde_json::json!("<date>");
            if v["size"].as_u64().unwrap_or(0) > 0 {
                v["size"] = serde_json::json!("<taille>");
            }
            jl.push(masque_nom(&masque(&serde_json::to_string(&v).unwrap(), &b)));
        }
        o.t(jl.len());
        for l in jl {
            o.x(l.as_bytes());
        }
        // dossiers : local, distant, envoi
        for d in [dir.clone(), rc.join("depot/chemin"), b.join("conf/sauvegardes-envoi")] {
            let mut names: Vec<String> = std::fs::read_dir(&d).map(|r| r.flatten().map(|e| masque_nom(&e.file_name().to_string_lossy())).collect()).unwrap_or_default();
            names.sort();
            o.t(names.len());
            for n in names {
                o.x(n.as_bytes());
            }
        }
        let log = std::fs::read_to_string(rc.join("rclone.log")).unwrap_or_default();
        o.x(masque_nom(&masque(&log, &b)).as_bytes());
        o.x(&std::fs::read(b.join("victime")).unwrap_or_default());
        c.case("sd_bk_run", &i, &o);
    }
    std::env::remove_var("STATION_RCLONE");
    std::env::remove_var("FAUX_RCLONE_DIR");
    let _ = std::fs::remove_dir_all(&b);
}

/// Sous-commande du banc : `dechiffrer <archive> <clé> <dossier>` (restauration Rust).
pub fn dechiffrer(args: &[String]) -> i32 {
    let (a, k, d) = (Path::new(&args[0]), Path::new(&args[1]), Path::new(&args[2]));
    match backup::restore(a, k, d) {
        Ok(n) => {
            println!("{n}");
            0
        }
        Err(e) => {
            println!("erreur : {e:#}");
            1
        }
    }
}

/// Sous-commande du banc : `lister <archive> <clé>`.
pub fn lister(args: &[String]) -> i32 {
    match backup::list(Path::new(&args[0]), Path::new(&args[1])) {
        Ok(l) => {
            for (p, s) in l {
                println!("{s} {p}");
            }
            0
        }
        Err(e) => {
            println!("erreur : {e:#}");
            1
        }
    }
}

/// Sous-commande : `cle <fichier>` (paire de clés, clé publique écrite).
pub fn cle(args: &[String]) -> i32 {
    match backup::keygen(Path::new(&args[0])) {
        Ok(p) => {
            println!("{p}");
            0
        }
        Err(e) => {
            println!("erreur : {e:#}");
            1
        }
    }
}

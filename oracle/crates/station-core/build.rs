//! Liste des bibliothèques incluses dans Station de RTK Community, pour la page « À propos ».
//!
//! Lue dans le `Cargo.lock` du dépôt au moment de la compilation : la liste suit donc toujours les
//! versions réellement compilées, sans fichier à tenir à jour à la main. Pour chaque bibliothèque
//! venue de crates.io, la licence est lue dans son `Cargo.toml` (déjà téléchargé par Cargo pour la
//! compilation). Aucun accès réseau, aucun appel à `cargo`.
//!
//! On part du programme `rtkc-station` (ou, à défaut, de `station-core`) et on suit les
//! dépendances. Les bibliothèques propres à d'autres systèmes (Windows, WebAssembly…) sont écartées :
//! elles ne sont pas compilées pour la station.

use std::collections::{BTreeMap, BTreeSet};
use std::env;
use std::fs;
use std::path::{Path, PathBuf};

#[derive(Default)]
struct Paquet {
    nom: String,
    version: String,
    source: Option<String>,
    deps: Vec<String>,
}

fn lire_lock(texte: &str) -> Vec<Paquet> {
    let mut paquets = Vec::new();
    let mut courant: Option<Paquet> = None;
    let mut dans_deps = false;
    for ligne in texte.lines() {
        let l = ligne.trim();
        if l == "[[package]]" {
            if let Some(p) = courant.take() {
                paquets.push(p);
            }
            courant = Some(Paquet::default());
            dans_deps = false;
            continue;
        }
        let Some(p) = courant.as_mut() else { continue };
        if dans_deps {
            if l.starts_with(']') {
                dans_deps = false;
            } else if let Some(d) = l.trim_end_matches(',').strip_prefix('"') {
                p.deps.push(d.trim_end_matches('"').to_string());
            }
            continue;
        }
        if let Some(v) = valeur(l, "name") {
            p.nom = v;
        } else if let Some(v) = valeur(l, "version") {
            p.version = v;
        } else if let Some(v) = valeur(l, "source") {
            p.source = Some(v);
        } else if l.starts_with("dependencies = [") {
            dans_deps = !l.ends_with(']');
        }
    }
    if let Some(p) = courant {
        paquets.push(p);
    }
    paquets
}

fn valeur(ligne: &str, cle: &str) -> Option<String> {
    let reste = ligne
        .strip_prefix(cle)?
        .trim_start()
        .strip_prefix('=')?
        .trim();
    Some(reste.trim_matches('"').to_string())
}

/// Bibliothèques qui ne servent que sur d'autres systèmes que Linux.
fn autre_systeme(nom: &str) -> bool {
    [
        "windows", "winapi", "wasm", "web-sys", "js-sys", "wasi", "redox", "hermit",
    ]
    .iter()
    .any(|p| nom.starts_with(p))
}

fn licence(depot: &Option<PathBuf>, nom: &str, version: &str) -> String {
    let Some(src) = depot else {
        return String::new();
    };
    let Ok(index) = fs::read_dir(src) else {
        return String::new();
    };
    for entree in index.flatten() {
        let toml = entree
            .path()
            .join(format!("{nom}-{version}"))
            .join("Cargo.toml");
        if let Ok(t) = fs::read_to_string(&toml) {
            // Le Cargo.toml publié est normalisé : `license = "..."` sur une ligne de [package].
            for l in t.lines() {
                if let Some(v) = valeur(l.trim(), "license") {
                    return v;
                }
            }
            return String::new();
        }
    }
    String::new()
}

fn json(s: &str) -> String {
    let mut o = String::from("\"");
    for c in s.chars() {
        match c {
            '"' => o.push_str("\\\""),
            '\\' => o.push_str("\\\\"),
            c if (c as u32) < 0x20 => o.push(' '),
            c => o.push(c),
        }
    }
    o.push('"');
    o
}

fn main() {
    let manifeste = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let lock = manifeste.join("../../Cargo.lock");
    println!("cargo:rerun-if-changed={}", lock.display());
    println!("cargo:rerun-if-changed=build.rs");
    let sortie = Path::new(&env::var("OUT_DIR").unwrap()).join("bibliotheques.json");

    let paquets = fs::read_to_string(&lock)
        .map(|t| lire_lock(&t))
        .unwrap_or_default();
    // Index : « nom » et « nom version » vers le paquet.
    let mut par_nom: BTreeMap<String, Vec<usize>> = BTreeMap::new();
    for (i, p) in paquets.iter().enumerate() {
        par_nom.entry(p.nom.clone()).or_default().push(i);
    }
    let trouver = |dep: &str| -> Option<usize> {
        let mut it = dep.split_whitespace();
        let nom = it.next()?;
        let version = it.next();
        let cands = par_nom.get(nom)?;
        match version {
            Some(v) => cands.iter().copied().find(|&i| paquets[i].version == v),
            None => cands.first().copied(),
        }
    };
    let racine = trouver("rtkc-station").or_else(|| trouver("station-core"));
    let mut vus = BTreeSet::new();
    let mut pile: Vec<usize> = racine.into_iter().collect();
    while let Some(i) = pile.pop() {
        if !vus.insert(i) {
            continue;
        }
        for d in &paquets[i].deps {
            if let Some(j) = trouver(d) {
                if !autre_systeme(&paquets[j].nom) {
                    pile.push(j);
                }
            }
        }
    }

    let cargo_home = env::var_os("CARGO_HOME")
        .map(PathBuf::from)
        .or_else(|| env::var_os("HOME").map(|h| PathBuf::from(h).join(".cargo")));
    let depot = cargo_home.map(|h| h.join("registry/src"));

    let mut lignes: Vec<(String, String, String)> = vus
        .iter()
        .map(|&i| &paquets[i])
        .filter(|p| p.source.is_some()) // les bibliothèques du dépôt font partie de RTK Community
        .map(|p| {
            (
                p.nom.clone(),
                p.version.clone(),
                licence(&depot, &p.nom, &p.version),
            )
        })
        .collect();
    lignes.sort();
    let corps: Vec<String> = lignes
        .iter()
        .map(|(n, v, l)| format!("[{},{},{}]", json(n), json(v), json(l)))
        .collect();
    fs::write(sortie, format!("[{}]", corps.join(","))).unwrap();
}

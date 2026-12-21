//! config.rs : `Secret::load`, `tls_ca`, `Config::load` sur un vrai dossier temporaire (fichiers
//! présents, absents, dossiers, fins de ligne, hors UTF-8 ; variables d'environnement HOME et une
//! absente, identiques pour l'oracle et le banc C).

use crate::tok::{Corpus, Rng, W};
use std::io::Write;

use station_core::config::{tls_ca, Config, Secret};

pub fn secret<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5EC7);
    let base = std::path::PathBuf::from(format!("/tmp/essai-0/station-oracle-secret-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&base);
    std::fs::create_dir_all(base.join("secrets/dossier")).unwrap();
    let fichiers: [(&str, &[u8]); 5] = [
        ("secrets/pw", b"mot-de-passe\r\n\n"),
        ("secrets/vide", b""),
        ("secrets/bin", b"\xff\xfe"),
        ("station.toml", b"[[pipeline]]\nid = \"a\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"x\"\n"),
        ("mauvais.toml", b"x = = 1"),
    ];
    for (n, b) in fichiers {
        std::fs::write(base.join(n), b).unwrap();
    }
    let noms = ["secrets/pw", "secrets/vide", "secrets/bin", "secrets/dossier", "absent", "station.toml", "mauvais.toml"];
    for _ in 0..600 {
        let f = if g.chance(1, 3) { None } else { Some(g.pick(&noms).to_string()) };
        let f = f.map(|x| if g.chance(1, 3) { base.join(&x).display().to_string() } else { x });
        let e = if g.chance(1, 2) { None } else { Some((*g.pick(&["HOME", "ST_ABSENT_VAR_42"])).to_string()) };
        let s = Secret { password_file: f.clone().map(Into::into), password_env: e.clone() };
        let mut i = W::new();
        match &f {
            Some(x) => i.x(x.as_bytes()),
            None => i.none(),
        };
        match &e {
            Some(x) => i.x(x.as_bytes()),
            None => i.none(),
        };
        let mut o = W::new();
        match s.load(&base) {
            Ok(Some(v)) => o.x(v.as_bytes()),
            Ok(None) => o.none(),
            Err(er) => o.t("E").x(er.to_string().replace(&base.display().to_string(), "@").as_bytes()),
        };
        match tls_ca(&base, &f.clone().map(Into::into)) {
            Ok(Some(v)) => o.x(&v),
            Ok(None) => o.none(),
            Err(er) => o.t("E").x(er.to_string().replace(&base.display().to_string(), "@").as_bytes()),
        };
        let p = base.join(f.unwrap_or_else(|| "absent".into()));
        match Config::load(&p) {
            Ok(cfg) => o.x(serde_json::to_string(&cfg).unwrap().as_bytes()),
            Err(er) => o.t("E").x(er.to_string().replace(&base.display().to_string(), "@").as_bytes()),
        };
        c.case("st_secret", &i, &o);
    }
    let _ = std::fs::remove_dir_all(&base);
}

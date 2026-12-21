//! pairing.rs, partie pure : `normalize_address` (adresse du hub saisie : https, hôte, port,
//! sans identifiant ni chemin ; analyse WHATWG de reqwest::Url).

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;
use station_core::pairing::normalize_address;

const ADRESSES: [&str; 30] = [
    "192.0.2.8:8443", "https://192.0.2.8:8443", "https://192.0.2.8:8443/", "http://hub.local", "hub.local",
    "https://hub.example:443", "https://u:p@hub/x", "https://hub/chemin", "https://hub?x=1", "https://hub#f",
    "  https://HUB.Example.  ", "", "   ", "https://", "ftp://hub", "https://[::1]:8443", "[fe80::1]:8443",
    "https://xn--bcher-kva.example", "https://bücher.example", "https://300.1.1.1", "https://1.2.3.4:99999",
    "https://hub:0", "hub.local:8443/", "https://hub/%2e", "https://0x7f.1", "HTTPS://hub", "https://hub:8443/./",
    "https://a b", "https://ex%41mple.org", "file:///etc/x",
];

pub fn pairing<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x9A1_12);
    for _ in 0..6000 {
        let s = match g.below(4) {
            0 => gen::chaine(&mut g, 16),
            1 => format!("{}{}", g.pick(&ADRESSES), g.pick(&["", "/", ":1", "x", "?", "#"])),
            _ => (*g.pick(&ADRESSES)).to_string(),
        };
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        match normalize_address(&s) {
            Ok(v) => o.t(1).x(v.as_bytes()),
            Err(e) => o.t(0).x(e.as_bytes()),
        };
        c.case("st_pair_norm", &i, &o);
    }
}

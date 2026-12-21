//! Contrôle croisé d'un enregistrement RTCM SSR : tramage, types, décodage SSR.
//! Usage : cargo run -p gnss-codec --example ssr_corpus -- fichier.rtcm3 [taille_morceau]
use std::collections::BTreeMap;

use gnss_codec::frame::Framer;
use gnss_codec::ssr::decode_ssr;

fn main() {
    let mut args = std::env::args().skip(1);
    let path = args.next().expect("fichier RTCM attendu");
    let chunk: usize = args.next().and_then(|s| s.parse().ok()).unwrap_or(4096);
    let data = std::fs::read(&path).expect("lecture");
    let mut fr = Framer::new();
    let mut frames = Vec::new();
    for c in data.chunks(chunk.max(1)) {
        fr.push(c);
        frames.extend(fr.drain_frames());
    }
    let mut types: BTreeMap<u16, (usize, usize)> = BTreeMap::new();
    let mut providers: BTreeMap<(u16, u8), usize> = BTreeMap::new();
    // IOD SSR vus par (fournisseur, solution, sorte de message) : un même jeu de corrections
    // doit partager un IOD SSR (orbites, horloges, biais).
    let mut iods: BTreeMap<(u16, u8, String), BTreeMap<u8, usize>> = BTreeMap::new();
    let mut bytes = 0usize;
    for f in &frames {
        bytes += f.len();
        let e = types.entry(f.msg_type()).or_default();
        e.0 += 1;
        if let Some(m) = decode_ssr(f.payload()) {
            e.1 += 1;
            *providers
                .entry((m.header.provider_id, m.header.solution_id))
                .or_default() += 1;
            *iods
                .entry((
                    m.header.provider_id,
                    m.header.solution_id,
                    format!("{:?}", m.header.kind),
                ))
                .or_default()
                .entry(m.header.iod_ssr)
                .or_default() += 1;
        }
    }
    println!(
        "octets {} ; trames {} ({} octets) ; CRC rejetés {} ; octets écartés {}",
        data.len(),
        frames.len(),
        bytes,
        fr.crc_errors,
        fr.discarded
    );
    for (t, (n, ok)) in &types {
        println!("type {t:5} : {n:5} trames, {ok:5} décodées SSR");
    }
    for ((p, s), n) in &providers {
        println!("fournisseur {p} solution {s} : {n}");
    }
    for ((p, s, k), m) in &iods {
        let v: Vec<String> = m.iter().map(|(i, n)| format!("{i}×{n}")).collect();
        println!("IOD SSR {p}/{s} {k:12} : {}", v.join(" "));
    }
}

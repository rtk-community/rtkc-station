//! position.rs : `view(cfg, status, precise)` sur des configurations (m_valid) et des états tirés
//! (contrôles de position du hub : PPP, réseau, lignes de base RTK), relus depuis leur texte.

use crate::tok::{Corpus, Rng, W};
use std::io::Write;

use station_core::config::Config;

fn enu(g: &mut Rng) -> String {
    match g.below(6) {
        0 => "[0.004, 0.003, -0.011]".into(),
        1 => "[1, 2]".into(),
        2 => "[\"a\", 0, 0]".into(),
        _ => format!("[{}, {}, {}]", g.range_i(-500, 500) as f64 / 1000.0, g.range_i(-500, 500) as f64 / 1000.0, g.range_i(-900, 900) as f64 / 1000.0),
    }
}

fn methode(g: &mut Rng) -> String {
    let mut f = vec![format!("\"offset_enu_m\": {}", enu(g))];
    if g.chance(1, 2) {
        f.push(format!("\"status\": {}", g.pick(&["\"fixed\"", "\"float\"", "3"])));
    }
    if g.chance(1, 2) {
        f.push(format!("\"verdict\": \"{}\"", g.pick(&["ok", "moved"])));
    }
    if g.chance(1, 2) {
        f.push(format!("\"sigma_u_m\": {}", g.range_i(0, 100) as f64 / 1000.0));
    }
    if g.chance(1, 4) {
        f.push(format!("\"reference\": \"{}\"", g.pick(&["MLVL", "é"])));
    }
    format!("{{{}}}", f.join(", "))
}

fn status(g: &mut Rng, ids: &[String]) -> String {
    let mut hubs = Vec::new();
    for _ in 0..g.below(3) {
        let id = if ids.is_empty() || g.chance(1, 5) { "autre".to_string() } else { ids[g.below(ids.len() as u64) as usize].clone() };
        let mut m = Vec::new();
        if g.chance(2, 3) {
            m.push(format!("\"ppp\": {}", methode(g)));
        }
        if g.chance(1, 2) {
            m.push(format!("\"network\": {}", if g.chance(1, 5) { "1".to_string() } else { methode(g) }));
        }
        if g.chance(1, 2) {
            let n = g.below(3);
            m.push(format!("\"rtk_links\": [{}]", (0..n).map(|_| methode(g)).collect::<Vec<_>>().join(", ")));
        }
        let body = if g.chance(1, 6) {
            "\"x\"".to_string()
        } else {
            format!(
                "{{\"verdict\": \"stable\", \"observed_at_utc\": \"2026-11-21T00:00:00Z\", \"methods\": {{{}}}{}}}",
                m.join(", "),
                if g.chance(1, 2) { format!(", \"suggested_delta_enu_m\": {}", enu(g)) } else { String::new() }
            )
        };
        hubs.push(format!("{{\"pipeline\": \"{id}\", \"resources\": {{\"position_check\": {{\"body\": {body}}}}}}}"));
    }
    let pipes: Vec<String> = ids.iter().map(|id| format!("{{\"id\": \"{id}\", \"autonomous_position\": {}}}", if g.chance(1, 2) { "{\"median_enu_m\": [0.3, -0.4, 1.1]}" } else { "null" })).collect();
    format!("{{\"hubs\": [{}], \"pipelines\": [{}]}}", hubs.join(", "), pipes.join(", "))
}

pub fn position<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x9051);
    let mut n = 0;
    while n < 6000 {
        let t = crate::m_valid::document(&mut g);
        let Ok(cfg) = Config::parse(&t) else { continue };
        let ids: Vec<String> = cfg.pipelines.iter().map(|p| p.id.clone()).collect();
        let st = status(&mut g, &ids);
        let sv: serde_json::Value = serde_json::from_str(&st).unwrap();
        let precise = g.chance(1, 2);
        let mut i = W::new();
        i.x(t.as_bytes()).x(st.as_bytes()).b(precise);
        let mut o = W::new();
        o.x(serde_json::to_string(&station_core::position::view(&cfg, &sv, precise)).unwrap().as_bytes());
        c.case("st_position_view", &i, &o);
        n += 1;
    }
}

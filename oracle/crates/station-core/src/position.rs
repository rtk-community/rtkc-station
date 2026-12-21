//! Position déclarée et position calculée par le hub (11/11/2026, point 5) : `GET /api/position`.
//!
//! Pour chaque récepteur : la position déclarée (latitude, longitude, hauteur ellipsoïdale et
//! ECEF), son repère et son origine si le propriétaire les a donnés, la convention d'antenne ; et,
//! quand la Station est reliée au hub, ce que le hub en dit (contrôle de position : écart PPP,
//! réseau, lignes de base RTK, en est/nord/haut), la position que cela donne et l'écart en mm.
//!
//! Les coordonnées précises ne sont rendues qu'à un utilisateur connecté (la page se lit sans
//! connexion) ; sinon seulement ce qui existe, le repère, l'origine et les écarts.

use serde_json::{json, Value};

use crate::config::{Config, StationRewrite};

/// Ce qu'est le point déclaré, d'après l'antenne déclarée.
fn convention(st: &StationRewrite) -> (&'static str, String) {
    let ant = st.antenna.as_deref().unwrap_or("").trim();
    if ant.is_empty() {
        return ("unknown", "Antenne non déclarée : la position est diffusée telle quelle dans la 1005 ; déclarez l'antenne (Réglages, « Position et antenne ») pour que le hub sache si c'est l'ARP ou un centre de phase.".into());
    }
    if ant.to_uppercase().contains("ADVNULLANTENNA") {
        return ("phase_center", "Convention ADVNULLANTENNA (réseau Centipède) : la position déclarée est un centre de phase moyen, sans décalage d'antenne ; la 1005 la porte telle quelle.".into());
    }
    ("arp", format!("Position de l'ARP (point de référence de l'antenne {ant}) : la 1005 porte l'ARP, la 1006 la hauteur d'antenne, les rovers appliquent le modèle d'antenne."))
}

fn llh_of(e: [f64; 3]) -> [f64; 3] {
    let l = gnss_codec::geo::ecef_to_llh(gnss_codec::geo::Ecef {
        x: e[0],
        y: e[1],
        z: e[2],
    });
    [l.lat, l.lon, l.h]
}

/// ECEF + écart est/nord/haut (m).
fn add_enu(e: [f64; 3], d: [f64; 3]) -> [f64; 3] {
    let l = llh_of(e);
    let (la, lo) = (l[0].to_radians(), l[1].to_radians());
    let (sa, ca, so, co) = (la.sin(), la.cos(), lo.sin(), lo.cos());
    [
        e[0] - so * d[0] - sa * co * d[1] + ca * co * d[2],
        e[1] + co * d[0] - sa * so * d[1] + ca * so * d[2],
        e[2] + ca * d[1] + sa * d[2],
    ]
}

fn enu3(v: &Value) -> Option<[f64; 3]> {
    let a = v.as_array()?;
    if a.len() != 3 {
        return None;
    }
    Some([a[0].as_f64()?, a[1].as_f64()?, a[2].as_f64()?])
}

fn mm(d: [f64; 3]) -> Value {
    json!(d.map(|v| (v * 10_000.0).round() / 10.0))
}

/// Méthodes du contrôle de position du hub, avec la position qu'elles donnent (connecté).
fn hub_view(pc: &Value, declared: Option<[f64; 3]>, precise: bool) -> Value {
    let mut methods = Vec::new();
    let m = &pc["methods"];
    let mut push = |name: &str, label: &str, v: &Value| {
        let Some(d) = enu3(&v["offset_enu_m"]) else {
            return;
        };
        let pos = declared.map(|e| add_enu(e, d));
        methods.push(json!({
            "method": name,
            "label": label,
            "status": v["status"].as_str().or_else(|| v["verdict"].as_str()),
            "offset_enu_mm": mm(d),
            "sigma_u_mm": v["sigma_u_m"].as_f64().map(|s| (s * 10_000.0).round() / 10.0),
            "ecef": if precise { pos.map(|p| json!(p)) } else { None },
            "llh": if precise { pos.map(|p| json!(llh_of(p))) } else { None },
        }));
    };
    if m["ppp"].is_object() {
        push("ppp", "PPP calculé par le hub", &m["ppp"]);
    }
    if m["network"].is_object() {
        push("network", "réseau de stations voisines", &m["network"]);
    }
    for l in m["rtk_links"].as_array().into_iter().flatten() {
        let label = format!(
            "ligne de base RTK depuis {}",
            l["reference"].as_str().unwrap_or("?")
        );
        push("rtk", &label, l);
    }
    json!({
        "verdict": pc["verdict"],
        "observed_at_utc": pc["observed_at_utc"],
        "methods": methods,
        "suggested_delta_enu_mm": enu3(&pc["suggested_delta_enu_m"]).map(mm),
    })
}

/// Vue de `GET /api/position`.
pub fn view(cfg: &Config, status: &Value, precise: bool) -> Value {
    let pipes = cfg
        .pipelines
        .iter()
        .map(|p| {
            let st = p.station.clone().unwrap_or_default();
            let ecef = st.position_ecef();
            let (point, text) = convention(&st);
            let hub = status["hubs"]
                .as_array()
                .into_iter()
                .flatten()
                .find(|h| h["pipeline"].as_str() == Some(p.id.as_str()))
                .map(|h| &h["resources"]["position_check"]["body"])
                .filter(|b| b.is_object())
                .map(|pc| hub_view(pc, ecef, precise));
            let auto = status["pipelines"]
                .as_array()
                .into_iter()
                .flatten()
                .find(|q| q["id"].as_str() == Some(p.id.as_str()))
                .map(|q| q["autonomous_position"].clone())
                .unwrap_or(Value::Null);
            json!({
                "id": p.id,
                "declared": ecef.is_some(),
                "form": if st.ecef.is_some() { "ecef" } else if st.llh.is_some() { "llh" } else { "none" },
                "frame": st.frame,
                "origin": st.origin,
                "antenna": st.antenna,
                "antenna_height_m": st.antenna_height_m,
                "point": point,
                "convention": text,
                "ecef": if precise { ecef.map(|e| json!(e.map(|v| (v * 1e4).round() / 1e4))) } else { None },
                "llh": if precise { ecef.map(|e| { let l = llh_of(e); json!([(l[0] * 1e9).round() / 1e9, (l[1] * 1e9).round() / 1e9, (l[2] * 1e4).round() / 1e4]) }) } else { None },
                "hub": hub,
                "autonomous": auto,
            })
        })
        .collect::<Vec<_>>();
    json!({ "precise": precise, "pipelines": pipes })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn position_declaree_et_ecart_du_hub_reserves_au_connecte() {
        let cfg = Config::parse(
            r#"
[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:1"
[pipeline.station]
ecef = [4218241.0011, 218780.6086, 4763242.5719]
frame = "RGF93"
origin = "calcul IGN du 02/11/2025"
antenna = "ADVNULLANTENNA"
"#,
        )
        .unwrap();
        let status = json!({
            "hubs": [{ "pipeline": "base", "resources": { "position_check": { "body": {
                "verdict": "stable",
                "methods": { "ppp": { "status": "fixed", "offset_enu_m": [0.004, 0.003, -0.011], "sigma_u_m": 0.015 } }
            }}}}],
            "pipelines": [{ "id": "base", "autonomous_position": { "median_enu_m": [0.3, -0.4, 1.1] } }],
        });
        let v = view(&cfg, &status, true);
        let b = &v["pipelines"][0];
        assert_eq!(b["frame"], "RGF93");
        assert_eq!(b["point"], "phase_center");
        let l = b["llh"].as_array().unwrap();
        assert!((l[0].as_f64().unwrap() - 48.625242623).abs() < 1e-8, "{b}");
        let ppp = &b["hub"]["methods"][0];
        assert_eq!(ppp["offset_enu_mm"], json!([4.0, 3.0, -11.0]));
        // Position du hub = déclarée + écart : on retrouve l'écart en repassant en local.
        let e = ppp["ecef"].as_array().unwrap();
        let hubp = gnss_codec::geo::Ecef {
            x: e[0].as_f64().unwrap(),
            y: e[1].as_f64().unwrap(),
            z: e[2].as_f64().unwrap(),
        };
        let decl = gnss_codec::geo::Ecef {
            x: 4218241.0011,
            y: 218780.6086,
            z: 4763242.5719,
        };
        let (de, dn, du) = gnss_codec::geo::enu_delta(decl, hubp);
        assert!(
            (de - 0.004).abs() < 1e-6 && (dn - 0.003).abs() < 1e-6 && (du + 0.011).abs() < 1e-6
        );
        // Sans connexion : ni la position déclarée ni celle du hub, mais l'écart et l'origine.
        let v = view(&cfg, &status, false);
        let b = &v["pipelines"][0];
        assert!(
            b["llh"].is_null() && b["ecef"].is_null() && b["hub"]["methods"][0]["ecef"].is_null()
        );
        assert_eq!(
            b["hub"]["methods"][0]["offset_enu_mm"],
            json!([4.0, 3.0, -11.0])
        );
        assert_eq!(b["origin"], "calcul IGN du 02/11/2025");
        assert!(!v.to_string().contains("4218241"));
    }
}

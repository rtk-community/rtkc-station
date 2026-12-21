//! Diagnostic : parties fractionnaires des simples différences d'ambiguïtés (entre satellites,
//! par constellation et par bande) au fil d'un PPP sur fichiers RINEX.
//!
//!   cargo run --release -p gnss-engine --example diag_ar -- OBS NAV SP3 CLK BIA ATX [pas]
//!
//! `pas` : une époque sur `pas` est affichée. Variables : SYS=G ou SYS=E (une constellation),
//! BANDS2=1 (deux bandes par constellation), TOL, MAXVAR, MINARC (réglages ArConfig), ANT="TYPE RADOME" (antenne récepteur imposée), NOPB=1 (sans biais de phase), NOAR=1 (sans résolution).
//! Une ambiguïté suivie de `*` n'a pas de biais de phase entier (non éligible). Outil écrit pour le
//! banc gnss-engine / MRTKLIB (docs/validation/moteur-vs-mrtklib.md).
use gnss_engine::ar::ArConfig;
use gnss_engine::eph::NavStore;
use gnss_engine::ppp::{Ppp, PppConfig};
use gnss_engine::products::*;
use gnss_engine::provider::SatProvider;
use gnss_engine::sat::Sys;
use std::collections::BTreeMap;

/// Par (constellation, bande) : (satellite, ambiguïté en cycles, élévation, biais de phase entier).
type Groups = BTreeMap<(String, u8), Vec<(String, f64, f64, bool)>>;

type Res<T> = Result<T, Box<dyn std::error::Error>>;

fn rd(p: &str) -> Res<String> {
    Ok(String::from_utf8_lossy(&std::fs::read(p).map_err(|e| format!("{p} : {e}"))?).into_owned())
}

/// Réglage numérique facultatif lu dans l'environnement.
fn env_f64(k: &str) -> Res<Option<f64>> {
    match std::env::var(k) {
        Ok(v) => Ok(Some(v.parse().map_err(|e| format!("{k} : {e}"))?)),
        Err(_) => Ok(None),
    }
}

fn main() -> Res<()> {
    let a: Vec<String> = std::env::args().collect();
    if a.len() < 7 {
        return Err("usage : diag_ar OBS NAV SP3 CLK BIA ATX [pas]".into());
    }
    let step: usize = match a.get(7) {
        Some(s) => s.parse()?,
        None => 30,
    };
    let obs = parse_rinex_obs(&rd(&a[1])?).map_err(|e| e.to_string())?;
    let mut nav = NavStore::new();
    parse_rinex_nav(&rd(&a[2])?, &mut nav).map_err(|e| e.to_string())?;
    let sp3 = parse_sp3(&rd(&a[3])?).map_err(|e| e.to_string())?;
    let clk = parse_clk(&rd(&a[4])?).map_err(|e| e.to_string())?;
    let bia = parse_bia(&rd(&a[5])?).map_err(|e| e.to_string())?;
    let atx = parse_antex(&rd(&a[6])?).map_err(|e| e.to_string())?;
    let prov = PreciseProvider {
        sp3: &sp3,
        clk: Some(&clk),
        bia: Some(&bia),
        antex: Some(&atx),
        nav: Some(&nav),
        n_points: 10,
    };
    let only: Vec<Sys> = match std::env::var("SYS").as_deref() {
        Ok("G") => vec![Sys::Gps],
        Ok("E") => vec![Sys::Galileo],
        _ => vec![Sys::Gps, Sys::Galileo],
    };
    let cfg = PppConfig {
        systems: only,
        elevation_mask_deg: 15.0,
        rcv_antenna: match std::env::var("ANT") {
            Ok(name) => atx.receiver(&name, "").cloned(),
            Err(_) => receiver_antenna(&atx, &obs.header),
        },
        use_code_bias: true,
        use_phase_bias: std::env::var("NOPB").is_err(),
        ar: if std::env::var("NOAR").is_ok() {
            None
        } else {
            let mut ar = ArConfig::default();
            if let Some(v) = env_f64("TOL")? {
                ar.consistency_tolerance_cycles = v;
            }
            if let Some(v) = env_f64("MAXVAR")? {
                ar.max_var_cycles2 = v;
            }
            if let Some(v) = env_f64("MINARC")? {
                ar.min_arc_epochs = v as u32;
            }
            Some(ar)
        },
        ..Default::default()
    };
    let mut cfg = cfg;
    if std::env::var("BANDS2").is_ok() {
        cfg.bands = vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])];
    }
    let mut ppp = Ppp::new(cfg);
    for (k, e) in obs.epochs.iter().enumerate() {
        let r = ppp.process(e, &prov as &dyn SatProvider);
        if k % step != step - 1 {
            continue;
        }
        let Ok(s) = r else {
            println!("époque {k} : erreur");
            continue;
        };
        // Regroupe par (sys, bande) ; référence = ambiguïté de plus haute élévation éligible.
        let infos = ppp.amb_infos();
        let ambs = ppp.ambiguities();
        let mut g: Groups = BTreeMap::new();
        for i in &infos {
            let Some(v) = ambs.iter().find(|x| x.3 == i.idx).map(|x| x.2) else {
                continue;
            };
            g.entry((format!("{:?}", i.sat.sys), i.band))
                .or_default()
                .push((format!("{}", i.sat), v, i.el_deg, i.bias_ok));
        }
        println!(
            "--- époque {k} fixed={} ratio={:.2} n_sat={} pos={:.4},{:.4},{:.4}",
            s.fixed, s.ratio, s.n_sat, s.pos[0], s.pos[1], s.pos[2]
        );
        for sys in [Sys::Gps, Sys::Galileo] {
            let v: Vec<f64> = s
                .sats
                .iter()
                .filter(|x| x.sat.sys == sys && !x.rejected)
                .flat_map(|x| x.residuals.iter().filter_map(|r| r.2))
                .collect();
            if !v.is_empty() {
                let rms = (v.iter().map(|x| x * x).sum::<f64>() / v.len() as f64).sqrt();
                println!(
                    "résidus phase {sys:?} : rms {:.1} mm sur {}",
                    rms * 1000.0,
                    v.len()
                );
            }
        }
        if let Some(ar) = &s.ar {
            println!(
                "AR cand={} fix={} sr={:.3} cons={:.2} excl={:?} raison={:?}",
                ar.n_candidates,
                ar.n_fixed,
                ar.success_rate,
                ar.consistency,
                ar.excluded
                    .iter()
                    .map(|(s, r)| format!("{s} {r}"))
                    .collect::<Vec<_>>(),
                ar.reason
            );
        }
        for ((sys, b), mut v) in g {
            v.sort_by(|x, y| y.2.total_cmp(&x.2));
            let (rname, rv) = (v[0].0.clone(), v[0].1);
            let fr: Vec<String> = v
                .iter()
                .skip(1)
                .map(|(n, x, el, ok)| {
                    let d = x - rv;
                    let f = d - d.round();
                    format!("{n}{}{:+.2}", if *ok { "" } else { "*" }, f) + &format!("@{el:.0}")
                })
                .collect();
            println!("{sys} B{b} réf {rname} : {}", fr.join(" "));
        }
    }
    Ok(())
}

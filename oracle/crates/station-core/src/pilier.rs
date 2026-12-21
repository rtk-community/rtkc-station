//! Contrôle de position de l'antenne par la station elle-même, sans hub (comme le « Site Monitor »
//! des serveurs de référence Leica et le moteur de mouvement rapide de Trimble Pivot).
//!
//! `[pipeline.monitor] reference = "<chaîne>"` : la station calcule chaque seconde la ligne de
//! base RTK (`gnss_engine::baseline`, ambiguïtés fixées) entre le récepteur d'une autre chaîne (une
//! base voisine reçue en NTRIP, ou un second récepteur sur une autre antenne du site) et le
//! récepteur de cette chaîne, puis compare la position obtenue à la position déclarée :
//!
//! - **mouvement brusque** : trois solutions fixées d'affilée à plus de 3 cm de la médiane de la
//!   minute précédente (choc, glissement, support desserré) → alerte critique ;
//! - **écart durable** : médiane des 10 dernières minutes à plus de 1,5 cm en plan ou 2,5 cm en
//!   hauteur de la position déclarée → avertissement (antenne déplacée, coordonnée fausse).
//!
//! La position de la référence est celle déclarée par sa chaîne, sinon sa 1005. Rien n'est coupé :
//! les alertes passent par la surveillance (notifications), l'état par `GET /api/pilier`.

use crate::sync::Recover;
use std::collections::{HashMap, VecDeque};
use std::sync::{LazyLock, Mutex};

use gnss_engine::baseline::{Baseline, BaselineConfig};
use gnss_engine::eph::NavStore;
use gnss_engine::models::Geodetic;
use gnss_engine::obs::EpochObs;
use gnss_engine::ppp::PosMode;
use gnss_engine::stream::Feeder;
use gnss_engine::time::Epoch;
use serde_json::{json, Value};
use tokio::sync::broadcast::error::RecvError;

use crate::config::Pipeline;
use crate::state::now_ms;

#[cfg(test)]
use gnss_engine::motion::JUMP_HOLD_MS;
pub use gnss_engine::motion::{Track, DRIFT_H_M, DRIFT_V_M, JUMP_M};

fn window_ms() -> i64 {
    std::env::var("STATION_PILIER_WINDOW_S")
        .ok()
        .and_then(|v| v.parse::<i64>().ok())
        .unwrap_or(600)
        .max(10)
        * 1000
}

struct Entry {
    reference: String,
    track: Track,
    last: Option<Value>,
    note: Option<String>,
}

static STATE: LazyLock<Mutex<HashMap<String, Entry>>> = LazyLock::new(Default::default);

fn fmt_cm(v: f64) -> String {
    format!("{:+.1}", v * 100.0).replace('.', ",")
}

/// Conditions d'alerte pour la surveillance : (clé, niveau, message).
pub fn conditions() -> Vec<(String, &'static str, String)> {
    let now = now_ms();
    let s = STATE.recover();
    let mut v = Vec::new();
    for (id, e) in s.iter() {
        match e.track.state(now) {
            "moved" => {
                let j = e.track.jump.unwrap_or_default();
                v.push((
                    format!("pilier:{id}"),
                    "critical",
                    format!(
                        "chaîne {id} : mouvement brusque de l'antenne mesuré depuis {} (est {} cm, nord {} cm, haut {} cm) : vérifier le support",
                        e.reference, fmt_cm(j[0]), fmt_cm(j[1]), fmt_cm(j[2])
                    ),
                ));
            }
            "drift" => {
                let m = e.track.median().unwrap_or_default();
                v.push((
                    format!("pilier:{id}"),
                    "warning",
                    format!(
                        "chaîne {id} : la position mesurée depuis {} s'écarte de la position déclarée (est {} cm, nord {} cm, haut {} cm, médiane sur {} min) : antenne déplacée ou coordonnée à corriger",
                        e.reference, fmt_cm(m[0]), fmt_cm(m[1]), fmt_cm(m[2]), window_ms() / 60_000
                    ),
                ));
            }
            _ => {}
        }
    }
    v
}

/// `GET /api/pilier` : contrôle de position de chaque chaîne qui en a un.
pub fn status() -> Value {
    let now = now_ms();
    let s = STATE.recover();
    let mut v: Vec<Value> = s
        .iter()
        .map(|(id, e)| {
            json!({
                "id": id, "reference": e.reference, "state": e.track.state(now),
                "fixed_pct": e.track.fixed_pct(), "median_enu_m": e.track.median(),
                "jump_enu_m": e.track.jump, "jump_at_ms": e.track.jump_at,
                "last": e.last, "note": e.note, "window_s": window_ms() / 1000,
            })
        })
        .collect();
    v.sort_by(|a, b| a["id"].as_str().cmp(&b["id"].as_str()));
    json!({ "chains": v })
}

fn set_note(id: &str, note: Option<String>) {
    if let Some(e) = STATE.recover().get_mut(id) {
        e.note = note;
    }
}

fn epoch_now() -> Epoch {
    Epoch::from_unix_utc(now_ms() as f64 / 1000.0)
}

/// Fait vivre le contrôle de position de la chaîne `p` (référence : `reference`).
pub async fn run(p: Pipeline, reference: String, reference_pos: Option<[f64; 3]>) {
    let Some(expected) = p.station.as_ref().and_then(|s| s.position_ecef()) else {
        return;
    };
    STATE.recover().insert(
        p.id.clone(),
        Entry {
            reference: reference.clone(),
            track: Track::new(window_ms()),
            last: None,
            note: Some("en attente des deux flux".into()),
        },
    );
    let geo = Geodetic::from_ecef(&expected);
    let mut rx_ref = crate::raw_tx(&reference).subscribe();
    let mut rx_rov = crate::raw_tx(&p.id).subscribe();
    let mut fa = Feeder::new();
    let mut fb = Feeder::new();
    fa.keep_fresh = true;
    fb.keep_fresh = true;
    let mut nav = NavStore::new();
    let mut ref_pos = reference_pos;
    let mut bl: Option<Baseline> = None;
    // Époques de la référence (a) et de cette chaîne (b), appariées à la même seconde (50 ms),
    // quel que soit le flux qui arrive en premier.
    let mut qa: VecDeque<EpochObs> = VecDeque::new();
    let mut qb: VecDeque<EpochObs> = VecDeque::new();
    loop {
        tokio::select! {
            m = rx_ref.recv() => {
                let f = match m { Ok(f) => f, Err(RecvError::Lagged(_)) => continue, Err(RecvError::Closed) => return };
                // Position de la référence : déclarée, sinon sa 1005.
                if ref_pos.is_none() {
                    if let Some(sp) = gnss_codec::station::decode_1005(f.payload()) {
                        if (sp.x * sp.x + sp.y * sp.y + sp.z * sp.z).sqrt() > 1.0e6 {
                            ref_pos = Some([sp.x, sp.y, sp.z]);
                        }
                    }
                }
                qa.extend(fa.push(&f.raw, epoch_now()));
                for e in fa.take_new_ephemerides() {
                    nav.insert(e);
                }
            }
            m = rx_rov.recv() => {
                let f = match m { Ok(f) => f, Err(RecvError::Lagged(_)) => continue, Err(RecvError::Closed) => return };
                qb.extend(fb.push(&f.raw, epoch_now()));
                for e in fb.take_new_ephemerides() {
                    nav.insert(e);
                }
            }
        }
        while qa.len() > 10 {
            qa.pop_front();
        }
        while qb.len() > 10 {
            qb.pop_front();
        }
        // Paires disponibles, dans l'ordre du temps.
        while let Some((ia, ib)) = qb.iter().enumerate().find_map(|(ib, r)| {
            qa.iter()
                .position(|a| a.t.diff(r.t).abs() <= 0.05)
                .map(|ia| (ia, ib))
        }) {
            let (Some(a), Some(r)) = (qa.remove(ia), qb.remove(ib)) else {
                break;
            };
            qa.retain(|x| x.t.diff(r.t) > 0.0);
            qb.retain(|x| x.t.diff(r.t) > 0.0);
            let Some(rp) = ref_pos else {
                set_note(
                    &p.id,
                    Some(format!(
                        "position de {reference} inconnue : déclarez-la ou attendez sa 1005"
                    )),
                );
                continue;
            };
            let b = bl.get_or_insert_with(|| {
                let mut c = BaselineConfig::default();
                c.ppp.mode = PosMode::Kinematic { q: 1e-4 };
                Baseline::new(c, rp)
            });
            let t = now_ms();
            match b.process_pair(&a, &r, &nav) {
                Ok(s) => {
                    let d = [
                        s.pos[0] - expected[0],
                        s.pos[1] - expected[1],
                        s.pos[2] - expected[2],
                    ];
                    let enu = geo.to_enu(&d);
                    let mut st = STATE.recover();
                    if let Some(e) = st.get_mut(&p.id) {
                        e.track.push(t, s.fixed.then_some(enu));
                        e.note = None;
                        e.last = Some(json!({
                            "at_ms": t, "fixed": s.fixed, "n_sat": s.n_sat, "ratio": s.ratio,
                            "enu_m": enu, "sigma_enu_m": s.sigma_enu,
                        }));
                    }
                }
                Err(err) => {
                    let mut st = STATE.recover();
                    if let Some(e) = st.get_mut(&p.id) {
                        e.track.push(t, None);
                        e.note = Some(format!("ligne de base : {err}"));
                    }
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mouvement_brusque_puis_ecart_durable() {
        let mut t = Track::default();
        let t0 = now_ms() - 124_000;
        // 2 min stables à quelques mm.
        for k in 0..120 {
            let n = (k % 5) as f64 * 0.001;
            t.push(t0 + k * 1000, Some([n, -n, 2.0 * n]));
        }
        assert_eq!(t.state(t0 + 120_000), "ok");
        assert!(t.fixed_pct() > 99.0);
        // Le support glisse de 5 cm vers l'est.
        for k in 120..124 {
            t.push(t0 + k * 1000, Some([0.05, 0.0, 0.0]));
        }
        assert_eq!(t.state(t0 + 124_000), "moved");
        let j = t.jump.unwrap();
        assert!((j[0] - 0.05).abs() < 0.005, "{j:?}");
        let c = {
            let mut s = STATE.lock().unwrap();
            s.insert(
                "base".into(),
                Entry {
                    reference: "voisine".into(),
                    track: std::mem::take(&mut t),
                    last: None,
                    note: None,
                },
            );
            drop(s);
            conditions()
        };
        assert!(
            c.iter().any(|(k, l, m)| k == "pilier:base"
                && *l == "critical"
                && m.contains("mouvement brusque")
                && m.contains("est +4,")),
            "{c:?}"
        );
        // Plus tard (alerte du mouvement retombée), la médiane reste décalée : écart durable.
        let mut s = STATE.lock().unwrap();
        let tr = &mut s.get_mut("base").unwrap().track;
        for k in 124..900 {
            tr.push(t0 + k * 1000, Some([0.05, 0.0, 0.0]));
        }
        assert_eq!(tr.state(t0 + 900_000 + JUMP_HOLD_MS), "drift");
        s.remove("base");
    }

    #[test]
    fn solutions_flottantes_seules_en_convergence() {
        let mut t = Track::default();
        for k in 0..50 {
            t.push(k * 1000, None);
        }
        assert_eq!(t.state(50_000), "converging");
        assert_eq!(t.fixed_pct(), 0.0);
    }
}

//! Qualité du signal, chaîne par chaîne, comme un contrôle RINEX de type teqc (et le hub,
//! `gnss_engine::sigqc`) : multitrajet de code par bande (code moins phase), sauts de cycle pour
//! 1 000 observations de phase, complétude au-dessus de 10°, verdict selon les seuils IGS
//! (multitrajet sous 0,30 m, moins d'un saut pour 1 000, complétude au-dessus de 95 %).
//!
//! Fenêtres de 15 min, 24 h gardées ; lit les trames brutes du récepteur actif de chaque chaîne
//! ([`crate::raw_tx`]). L'élévation vient des éphémérides du flux et de la position déclarée.

use crate::sync::Recover;
use std::collections::{HashMap, VecDeque};
use std::sync::{LazyLock, Mutex};
use std::time::Duration;

use gnss_engine::models::{azimuth_elevation, Geodetic};
use gnss_engine::sigqc::{SigQcWindow, SignalQc};
use gnss_engine::stream::Feeder;
use gnss_engine::time::Epoch;
use serde_json::{json, Value};
use tokio::sync::broadcast::error::RecvError;

use crate::state::now_ms;

const WINDOW_MS: i64 = 900_000;
const KEEP: usize = 96;

/// Fenêtres closes d'une chaîne : (instant de clôture, résultat).
type Windows = VecDeque<(i64, SigQcWindow)>;

static WINDOWS: LazyLock<Mutex<HashMap<String, Windows>>> = LazyLock::new(Default::default);

fn window_ms() -> i64 {
    std::env::var("STATION_SIGQC_WINDOW_S")
        .ok()
        .and_then(|v| v.parse::<i64>().ok())
        .map(|s| s.max(10) * 1000)
        .unwrap_or(WINDOW_MS)
}

/// Fenêtres d'une chaîne depuis `since_ms` (la plus récente en dernier).
pub fn of(id: &str, since_ms: i64) -> Value {
    let w = WINDOWS.recover();
    let Some(v) = w.get(id) else {
        return json!(null);
    };
    let sel: Vec<&(i64, SigQcWindow)> = v.iter().filter(|(t, _)| *t >= since_ms).collect();
    let Some((t, last)) = sel.last() else {
        return json!(null);
    };
    let ok = sel.iter().filter(|(_, w)| w.igs_ok == Some(true)).count();
    let judged = sel.iter().filter(|(_, w)| w.igs_ok.is_some()).count();
    json!({ "at_ms": t, "last": last, "windows": sel.len(), "igs_ok_windows": ok, "judged_windows": judged })
}

/// Fait vivre le contrôle de la chaîne `id` (position déclarée pour les élévations).
pub async fn run(id: String, ecef: Option<[f64; 3]>) {
    let mut rx = crate::raw_tx(&id).subscribe();
    let mut feeder = Feeder::new();
    let mut qc = SignalQc::new();
    let mut started = now_ms();
    let mut last_epoch: Option<Epoch> = None;
    let mut pos = ecef;
    let mut tick = tokio::time::interval(Duration::from_secs(5));
    loop {
        tokio::select! {
            m = rx.recv() => {
                let f = match m { Ok(f) => f, Err(RecvError::Lagged(_)) => continue, Err(RecvError::Closed) => return };
                // Sans position déclarée : celle de la 1005 du récepteur.
                if pos.is_none() {
                    if let Some(sp) = gnss_codec::station::decode_1005(f.payload()) {
                        if (sp.x * sp.x + sp.y * sp.y + sp.z * sp.z).sqrt() > 1.0e6 {
                            pos = Some([sp.x, sp.y, sp.z]);
                        }
                    }
                }
                for e in feeder.push(&f.raw, Epoch::from_unix_utc(now_ms() as f64 / 1000.0)) {
                    last_epoch = Some(e.t);
                    qc.push(&e);
                }
            }
            _ = tick.tick() => {
                let now = now_ms();
                if now - started < window_ms() {
                    continue;
                }
                started = now;
                let (Some(p), Some(t)) = (pos, last_epoch) else {
                    qc = SignalQc::new();
                    continue;
                };
                let geo = Geodetic::from_ecef(&p);
                let nav = &feeder.nav;
                let w = qc.close(&|s| {
                    nav.select(s, t).map(|e| azimuth_elevation(&geo, &p, &e.state(t).pos).1.to_degrees())
                });
                qc = SignalQc::new();
                if w.epochs == 0 {
                    continue;
                }
                let mut g = WINDOWS.recover();
                let q = g.entry(id.clone()).or_default();
                q.push_back((now, w));
                while q.len() > KEEP {
                    q.pop_front();
                }
            }
        }
    }
}

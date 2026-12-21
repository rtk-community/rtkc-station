//! Parité de `pilier.rs` : la boucle de `run` (après chaque `recv`), `status` et `conditions`,
//! recopiés avec l'heure injectée (le Rust lit `now_ms()` et tient l'état dans un `static`
//! privé). `Track`, `Feeder`, `NavStore`, `Baseline` et `Geodetic` sont ceux de gnss-engine,
//! appelés tels quels. Flux : deux mondes simulés (SimWorld) qui partagent leurs satellites
//! (même graine, graine de récepteur propre), MSM7 et éphémérides, 1005 de la référence,
//! trames tronquées et octets parasites, époques perdues, mouvement brusque (`Motion::Step`).

use std::collections::{HashMap, VecDeque};
use std::io::Write;

use gnss_engine::baseline::{Baseline, BaselineConfig};
use gnss_engine::eph::{Ephemeris, NavStore};
use gnss_engine::models::Geodetic;
use gnss_engine::motion::Track;
use gnss_engine::obs::EpochObs;
use gnss_engine::ppp::PosMode;
use gnss_engine::sim::{Motion, SimConfig, SimWorld};
use gnss_engine::stream::Feeder;
use gnss_engine::time::Epoch;
use serde_json::{json, Value};

use crate::tok::{Corpus, Rng, W};

struct Entry {
    reference: String,
    track: Track,
    last: Option<Value>,
    note: Option<String>,
}

fn fmt_cm(v: f64) -> String {
    format!("{:+.1}", v * 100.0).replace('.', ",")
}

/// `conditions()` (recopiée ; `now_ms()` et `window_ms()` injectés).
fn conditions(s: &HashMap<String, Entry>, now: i64, window_ms: i64) -> Vec<(String, &'static str, String)> {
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
                        e.reference, fmt_cm(m[0]), fmt_cm(m[1]), fmt_cm(m[2]), window_ms / 60_000
                    ),
                ));
            }
            _ => {}
        }
    }
    v
}

/// `status()` (recopiée).
fn status(s: &HashMap<String, Entry>, now: i64, window_ms: i64) -> Value {
    let mut v: Vec<Value> = s
        .iter()
        .map(|(id, e)| {
            json!({
                "id": id, "reference": e.reference, "state": e.track.state(now),
                "fixed_pct": e.track.fixed_pct(), "median_enu_m": e.track.median(),
                "jump_enu_m": e.track.jump, "jump_at_ms": e.track.jump_at,
                "last": e.last, "note": e.note, "window_s": window_ms / 1000,
            })
        })
        .collect();
    v.sort_by(|a, b| a["id"].as_str().cmp(&b["id"].as_str()));
    json!({ "chains": v })
}

/// L'état d'une tâche `run` (variables locales de la boucle).
struct Task {
    id: String,
    reference: String,
    expected: [f64; 3],
    geo: Geodetic,
    fa: Feeder,
    fb: Feeder,
    nav: NavStore,
    ref_pos: Option<[f64; 3]>,
    bl: Option<Baseline>,
    qa: VecDeque<EpochObs>,
    qb: VecDeque<EpochObs>,
}

fn set_note(st: &mut HashMap<String, Entry>, id: &str, note: Option<String>) {
    if let Some(e) = st.get_mut(id) {
        e.note = note;
    }
}

impl Task {
    /// Début de `run` : rien sans position déclarée, sinon l'entrée de la chaîne.
    fn new(
        st: &mut HashMap<String, Entry>,
        id: &str,
        reference: &str,
        expected: Option<[f64; 3]>,
        reference_pos: Option<[f64; 3]>,
        window_ms: i64,
    ) -> Option<Task> {
        let expected = expected?;
        st.insert(
            id.to_string(),
            Entry { reference: reference.to_string(), track: Track::new(window_ms), last: None, note: Some("en attente des deux flux".into()) },
        );
        let mut fa = Feeder::new();
        let mut fb = Feeder::new();
        fa.keep_fresh = true;
        fb.keep_fresh = true;
        Some(Task {
            id: id.to_string(),
            reference: reference.to_string(),
            expected,
            geo: Geodetic::from_ecef(&expected),
            fa,
            fb,
            nav: NavStore::new(),
            ref_pos: reference_pos,
            bl: None,
            qa: VecDeque::new(),
            qb: VecDeque::new(),
        })
    }

    /// Un tour de la boucle de `run` après un `recv` réussi (corps recopié, heure injectée).
    fn frame(&mut self, st: &mut HashMap<String, Entry>, from_ref: bool, raw: &[u8], now: i64) {
        let epoch_now = || Epoch::from_unix_utc(now as f64 / 1000.0);
        if from_ref {
            if self.ref_pos.is_none() {
                let f = gnss_codec::frame::Frame { raw: raw.to_vec().into() };
                if let Some(sp) = gnss_codec::station::decode_1005(f.payload()) {
                    if (sp.x * sp.x + sp.y * sp.y + sp.z * sp.z).sqrt() > 1.0e6 {
                        self.ref_pos = Some([sp.x, sp.y, sp.z]);
                    }
                }
            }
            self.qa.extend(self.fa.push(raw, epoch_now()));
            for e in self.fa.take_new_ephemerides() {
                self.nav.insert(e);
            }
        } else {
            self.qb.extend(self.fb.push(raw, epoch_now()));
            for e in self.fb.take_new_ephemerides() {
                self.nav.insert(e);
            }
        }
        let (qa, qb) = (&mut self.qa, &mut self.qb);
        while qa.len() > 10 {
            qa.pop_front();
        }
        while qb.len() > 10 {
            qb.pop_front();
        }
        while let Some((ia, ib)) = qb
            .iter()
            .enumerate()
            .find_map(|(ib, r)| qa.iter().position(|a| a.t.diff(r.t).abs() <= 0.05).map(|ia| (ia, ib)))
        {
            let (Some(a), Some(r)) = (qa.remove(ia), qb.remove(ib)) else {
                break;
            };
            qa.retain(|x| x.t.diff(r.t) > 0.0);
            qb.retain(|x| x.t.diff(r.t) > 0.0);
            let Some(rp) = self.ref_pos else {
                set_note(st, &self.id, Some(format!("position de {} inconnue : déclarez-la ou attendez sa 1005", self.reference)));
                continue;
            };
            let b = self.bl.get_or_insert_with(|| {
                let mut c = BaselineConfig::default();
                c.ppp.mode = PosMode::Kinematic { q: 1e-4 };
                Baseline::new(c, rp)
            });
            let t = now;
            match b.process_pair(&a, &r, &self.nav) {
                Ok(s) => {
                    let d = [s.pos[0] - self.expected[0], s.pos[1] - self.expected[1], s.pos[2] - self.expected[2]];
                    let enu = self.geo.to_enu(&d);
                    if let Some(e) = st.get_mut(&self.id) {
                        e.track.push(t, s.fixed.then_some(enu));
                        e.note = None;
                        e.last = Some(json!({
                            "at_ms": t, "fixed": s.fixed, "n_sat": s.n_sat, "ratio": s.ratio,
                            "enu_m": enu, "sigma_enu_m": s.sigma_enu,
                        }));
                    }
                }
                Err(err) => {
                    if let Some(e) = st.get_mut(&self.id) {
                        e.track.push(t, None);
                        e.note = Some(format!("ligne de base : {err}"));
                    }
                }
            }
        }
    }
}

/// `window_ms()` recopiée, la variable étant donnée.
fn window_of(v: Option<&str>) -> i64 {
    v.and_then(|v| v.parse::<i64>().ok()).unwrap_or(600).max(10).wrapping_mul(1000)
}

fn frames_of(world: &mut SimWorld, t: Epoch, eph: bool, g: &mut Rng) -> Vec<Vec<u8>> {
    let mut out = Vec::new();
    if eph {
        for sat in world.nav.sats() {
            for e in world.nav.all(sat) {
                if let Ephemeris::Kepler(kp) = e {
                    if let Some(p) = gnss_engine::eph::to_rtcm(kp) {
                        out.push(gnss_codec::frame::encode_frame(&p));
                    }
                }
            }
        }
    }
    for p in gnss_engine::obs::encode_msm7(&world.next_epoch(t), 7) {
        let mut f = gnss_codec::frame::encode_frame(&p);
        if g.chance(1, 400) {
            f.truncate(f.len() / 2);
        }
        out.push(f);
    }
    if g.chance(1, 200) {
        let nb = 1 + g.below(30) as usize;
        out.push(g.bytes(nb));
    }
    out
}

/// Sous-commande du banc `flux-pilier <dossier> <début, s Unix>` : deux flux RTCM (référence
/// `ref.rtcm`, chaîne surveillée `rov.rtcm`) à 1 Hz, éphémérides en tête, sans 1005, pour le
/// contrôle de position de l'exécutable (`pilier::run` branché sur `raw_tx`). Écrit sur la sortie
/// les positions ECEF des deux antennes (`x y z` par ligne).
pub fn flux(args: &[String]) -> i32 {
    let (Some(dir), Some(t0)) = (args.first(), args.get(1).and_then(|s| s.parse::<i64>().ok())) else {
        eprintln!("usage : flux-pilier <dossier> <début>");
        return 2;
    };
    let m_ref = Geodetic { lat: 43.6f64.to_radians(), lon: 4.4f64.to_radians(), h: 90.0 };
    let m_rov = Geodetic { lat: m_ref.lat + 0.3 / 6371.0, lon: m_ref.lon, h: 92.0 };
    let start = Epoch::from_unix_utc(t0 as f64);
    let n_ep = 240usize;
    let mk = |marker: Geodetic, rs: u64| {
        SimWorld::new(SimConfig {
            seed: 7,
            receiver_seed: rs,
            start,
            marker,
            motion: Motion::Static,
            interval_s: 1.0,
            duration_s: n_ep as f64 + 10.0,
            ..Default::default()
        })
    };
    let mut g = Rng(1);
    for (nom, marker, rs) in [("ref.rtcm", m_ref, 11u64), ("rov.rtcm", m_rov, 912)] {
        let mut w = mk(marker, rs);
        let mut out = Vec::new();
        for k in 0..n_ep {
            let t = start + k as f64;
            for mut f in frames_of(&mut w, t, k % 30 == 0, &mut g) {
                out.append(&mut f);
            }
        }
        if std::fs::write(std::path::Path::new(dir).join(nom), out).is_err() {
            return 1;
        }
    }
    for p in [m_ref.to_ecef(), m_rov.to_ecef()] {
        println!("{} {} {}", p[0], p[1], p[2]);
    }
    0
}

fn sortie(o: &mut W, st: &HashMap<String, Entry>, now: i64, window_ms: i64) {
    o.x(serde_json::to_string(&status(st, now, window_ms)).unwrap().as_bytes());
    let mut c = conditions(st, now, window_ms);
    // L'ordre du Rust est celui d'une table de hachage : comparé trié.
    c.sort();
    o.t(c.len());
    for (k, l, m) in c {
        o.x(k.as_bytes()).t(l).x(m.as_bytes());
    }
}

pub fn pilier<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x9111e5);
    // window_ms() : valeurs de la variable d'environnement.
    for v in ["", "600", "+42", "-5", "9", "10", "11", "abc", " 60", "60 ", "9223372036854775807", "9223372036854776", "-9223372036854775808", "1e3", "0x10", "٣"] {
        let mut i = W::new();
        let mut o = W::new();
        let env = if v.is_empty() { None } else { Some(v) };
        match env {
            Some(s) => i.x(s.as_bytes()),
            None => i.none(),
        };
        o.t(window_of(env));
        c.case("sd_pilier_window", &i, &o);
    }
    let n_sc: usize = std::env::var("ST_PILIER_SCENARIOS").ok().and_then(|v| v.parse().ok()).unwrap_or(24);
    for sc in 0..n_sc {
        let t0_s: i64 = 1_793_440_800 + g.below(86_400) as i64;
        let seed = 1 + g.below(1000);
        let lat0 = (43.0 + g.below(1000) as f64 / 1000.0).to_radians();
        let lon0 = (4.0 + g.below(1000) as f64 / 1000.0).to_radians();
        let m_ref = Geodetic { lat: lat0, lon: lon0, h: 80.0 + g.below(100) as f64 };
        let km = 0.2 + g.below(50) as f64 / 10.0;
        let m_rov = Geodetic { lat: lat0 + km / 6371.0 * 0.6, lon: lon0 + km / 6371.0 * 0.8 / lat0.cos(), h: 60.0 + g.below(100) as f64 };
        let n_ep = match sc % 4 {
            0 => 12 + g.below(30) as usize,
            1 => 150 + g.below(100) as usize,
            _ => 200 + g.below(220) as usize,
        };
        let motion = if sc % 3 == 2 {
            Motion::Step { at_s: (n_ep as f64 * 0.55).floor(), enu: [0.02 + g.below(8) as f64 / 100.0, -0.01 * g.below(4) as f64, 0.01 * g.below(5) as f64] }
        } else {
            Motion::Static
        };
        let start = Epoch::from_unix_utc(t0_s as f64);
        let mk = |marker: Geodetic, rs: u64, motion: Motion| {
            SimWorld::new(SimConfig { seed, receiver_seed: rs, start, marker, motion, interval_s: 1.0, duration_s: n_ep as f64 + 10.0, ..Default::default() })
        };
        let mut wa = mk(m_ref, 11 + sc as u64, Motion::Static);
        let mut wb = mk(m_rov, 900 + sc as u64, motion);
        let window_ms = if g.chance(1, 2) { window_of(Some(&(10 + g.below(110)).to_string())) } else { 600_000 };
        let declared_ref = g.chance(1, 2);
        let with_1005 = g.chance(2, 3);
        let expected = if g.chance(1, 10) {
            None
        } else {
            let mut p = m_rov.to_ecef();
            if sc % 3 == 1 {
                p[0] += 0.03 + g.below(4) as f64 / 100.0;
                p[2] -= 0.02;
            }
            Some(p)
        };
        let ref_pos = declared_ref.then(|| m_ref.to_ecef());
        let id = if g.chance(1, 2) { "base" } else { "chaîne é" };
        let reference = if g.chance(1, 2) { "voisine" } else { "B2" };
        let mut i = W::new();
        let mut o = W::new();
        i.x(id.as_bytes()).x(reference.as_bytes());
        match expected {
            Some(p) => i.f(p[0]).f(p[1]).f(p[2]),
            None => i.none(),
        };
        match ref_pos {
            Some(p) => i.f(p[0]).f(p[1]).f(p[2]),
            None => i.none(),
        };
        i.t(window_ms);
        let mut st: HashMap<String, Entry> = HashMap::new();
        // Une autre chaîne déjà suivie (ordre de `status`, conditions de plusieurs chaînes).
        let other = g.chance(1, 3);
        i.b(other);
        if other {
            // Créée comme une tâche, puis son suivi rempli directement.
            let t_o = t0_s * 1000 - 200_000;
            i.t(t_o);
            let _ = Task::new(&mut st, "autre", "x", Some([0.0; 3]), None, window_ms);
            if let Some(e) = st.get_mut("autre") {
                for k in 0..150 {
                    e.track.push(t_o + k * 1000, Some([0.05 * (k >= 120) as i64 as f64, 0.0, 0.0]));
                }
            }
        }
        let mut task = Task::new(&mut st, id, reference, expected, ref_pos, window_ms);
        let mut evs: Vec<(bool, Vec<u8>, i64)> = Vec::new();
        let lag_b = g.below(3) as i64;
        for e in 0..n_ep {
            let t = start + e as f64;
            let now = (t0_s + e as i64) * 1000 + 150 + g.below(400) as i64;
            let eph = e % 30 == 0;
            let mut fa = frames_of(&mut wa, t, eph, &mut g);
            let fbv = frames_of(&mut wb, t, eph && g.chance(1, 3), &mut g);
            if with_1005 && e % 10 == 3 {
                let p = m_ref.to_ecef();
                let small = g.chance(1, 8);
                let sp = gnss_codec::station::StationPosition {
                    msg_type: 1005,
                    station_id: 7,
                    itrf_year: 0,
                    gps: true,
                    glonass: false,
                    galileo: true,
                    non_physical: false,
                    single_oscillator: false,
                    quarter_cycle: 0,
                    x: if small { 1000.0 } else { p[0] },
                    y: if small { 2000.0 } else { p[1] },
                    z: if small { -3000.0 } else { p[2] },
                    antenna_height: None,
                };
                fa.insert(0, gnss_codec::frame::encode_frame(&gnss_codec::station::encode_1005(&sp)));
            }
            let lose_a = g.chance(1, 40);
            let lose_b = g.chance(1, 40);
            let mut ea: Vec<(bool, Vec<u8>, i64)> = if lose_a { vec![] } else { fa.into_iter().map(|f| (true, f, now)).collect() };
            let eb: Vec<(bool, Vec<u8>, i64)> = if lose_b { vec![] } else { fbv.into_iter().map(|f| (false, f, now + lag_b * 1000)).collect() };
            if g.chance(1, 2) {
                ea.extend(eb);
            } else {
                let mut x = eb;
                x.extend(ea);
                ea = x;
            }
            evs.extend(ea);
        }
        i.t(evs.len());
        let every = 1 + evs.len() / 12;
        for (k, (r, f, now)) in evs.iter().enumerate() {
            i.b(*r).x(f).t(now);
            if let Some(t) = task.as_mut() {
                t.frame(&mut st, *r, f, *now);
            }
            if k % every == every - 1 {
                sortie(&mut o, &st, *now, window_ms);
            }
        }
        let fin = evs.last().map(|e| e.2).unwrap_or(t0_s * 1000) + 700_000;
        i.t(fin);
        sortie(&mut o, &st, fin, window_ms);
        c.case("sd_pilier", &i, &o);
    }
}

//! rinex.rs dans le temps : la vraie tâche `rinex::run` (tokio) reçoit un flux RTCM simulé
//! (SimWorld : MSM7 et éphémérides) découpé en morceaux, avec des tampons laissés par un arrêt
//! brutal, des envois par la doublure de rclone (`station-rinex/banc/faux-rclone`, consignes
//! d'échec, d'attente, de sortie trop longue…) et des purges. Après chaque attente : l'état de
//! la sortie ; à la fin : arborescence du dossier RINEX (fichiers gzip décompressés, date des
//! lignes de programme masquée, tampons par leur taille), dépôt de la doublure, journal de la
//! doublure, `push.jsonl` (horodatage masqué).
//!
//! Le programme C rejoue chaque scénario avec son horloge calée sur celle de l'oracle
//! (`t0` du scénario) ; ses attentes vont jusqu'au calme de sa boucle (aucune publication ni
//! envoi en cours), ce qui le garde juste sous valgrind.

use crate::tok::{Corpus, Rng, W};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

use gnss_engine::eph::Ephemeris;
use gnss_engine::sim::{SimConfig, SimWorld};
use gnss_engine::time::Epoch;
use station_core::config::{RinexPeriod, StationRewrite};
use station_core::rinex::Settings;
use station_core::state::{OutputStatus, PipelineStatus};

/// Date des lignes de programme masquée (horloge du système).
pub fn masque(t: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(t.len());
    for (k, l) in t.split(|&b| b == b'\n').enumerate() {
        if k > 0 {
            out.push(b'\n');
        }
        let mut l = l.to_vec();
        if l.len() >= 60 && (l.ends_with(b"PGM / RUN BY / DATE") || l.ends_with(b"CRINEX PROG / DATE")) {
            for b in &mut l[40..60] {
                *b = b'#';
            }
        }
        out.extend_from_slice(&l);
    }
    out
}

/// `push.jsonl` : champ `at_utc` masqué (horloge du système).
pub fn masque_journal(t: &[u8]) -> Vec<u8> {
    let mut out = Vec::new();
    for l in t.split_inclusive(|&b| b == b'\n') {
        let s = String::from_utf8_lossy(l);
        if let Some(a) = s.find("\"at_utc\":\"") {
            let b = a + 10;
            if let Some(e) = s[b..].find('"') {
                out.extend_from_slice(s[..b].as_bytes());
                out.extend_from_slice(b"#");
                out.extend_from_slice(s[b + e..].as_bytes());
                continue;
            }
        }
        out.extend_from_slice(l);
    }
    out
}

/// Arborescence (triée) sous `dir` : noms relatifs, puis contenu (gzip décompressé, tampons
/// par leur taille, journal des envois masqué).
pub fn arbre(o: &mut W, dir: &Path) {
    let mut v = Vec::new();
    fn walk(d: &Path, rel: &str, v: &mut Vec<(String, PathBuf)>) {
        let Ok(rd) = std::fs::read_dir(d) else { return };
        for e in rd.flatten() {
            let n = e.file_name().to_string_lossy().into_owned();
            let r = if rel.is_empty() { n.clone() } else { format!("{rel}/{n}") };
            let p = e.path();
            if p.symlink_metadata().map(|m| m.is_dir()).unwrap_or(false) {
                v.push((format!("{r}/"), p.clone()));
                walk(&p, &r, v);
            } else {
                v.push((r, p));
            }
        }
    }
    walk(dir, "", &mut v);
    v.sort();
    o.t(v.len());
    for (r, p) in &v {
        o.x(r.as_bytes());
        if r.ends_with('/') {
            continue;
        }
        let b = std::fs::read(p).unwrap_or_default();
        if r.ends_with(".gz") {
            let mut d = flate2::read::MultiGzDecoder::new(&b[..]);
            let mut s = Vec::new();
            if d.read_to_end(&mut s).is_ok() {
                o.t("gz").x(&masque(&s));
            } else {
                o.t("gzbad");
            }
        } else if r.ends_with(".rtcm") {
            o.t(b.len());
        } else if r.ends_with("push.jsonl") {
            o.x(&masque_journal(&b));
        } else {
            o.x(&masque(&b));
        }
    }
}

/// Flux RTCM simulé de `n` époques à partir de `start`.
pub fn flux(g: &mut Rng, seed: u64, start: Epoch, n: usize, pas: f64) -> Vec<Vec<u8>> {
    flux_idx(g, seed, start, n, pas).0
}

/// Idem, avec pour chaque époque l'indice de sa première trame.
pub fn flux_idx(g: &mut Rng, seed: u64, start: Epoch, n: usize, pas: f64) -> (Vec<Vec<u8>>, Vec<usize>) {
    let cfg = SimConfig { seed, start, ..Default::default() };
    let mut world = SimWorld::new(cfg);
    let mut out = Vec::new();
    let mut idx = Vec::new();
    for e in 0..n {
        idx.push(out.len());
        let t = start + e as f64 * pas;
        if e % 20 == 0 {
            for sat in world.nav.sats() {
                for eph in world.nav.all(sat) {
                    if let Ephemeris::Kepler(kp) = eph {
                        if let Some(p) = gnss_engine::eph::to_rtcm(kp) {
                            out.push(gnss_codec::frame::encode_frame(&p));
                        }
                    }
                }
            }
        }
        for p in gnss_engine::obs::encode_msm7(&world.next_epoch(t), 7) {
            let mut f = gnss_codec::frame::encode_frame(&p);
            if g.chance(1, 300) {
                f.truncate(f.len() / 2);
            }
            out.push(f);
        }
        if g.chance(1, 150) {
            let nb = 1 + g.below(40) as usize;
            out.push(g.bytes(nb));
        }
    }
    (out, idx)
}

fn put_settings(i: &mut W, c: &Settings) {
    i.f(c.version).t(matches!(c.period, RinexPeriod::Daily) as u8).f(c.interval_s).t(c.keep_days).b(c.gzip).b(c.hatanaka);
    match &c.push {
        Some(p) => i.x(p.as_bytes()),
        None => i.none(),
    };
    i.x(c.marker.as_bytes());
    match &c.station {
        None => {
            i.none();
        }
        Some(s) => {
            i.t("st");
            for v in [&s.receiver, &s.antenna, &s.antenna_serial] {
                match v {
                    Some(x) => i.x(x.as_bytes()),
                    None => i.none(),
                };
            }
            i.of(s.antenna_height_m);
            match s.ecef {
                Some(e) => i.f(e[0]).f(e[1]).f(e[2]),
                None => i.none(),
            };
        }
    }
}

fn station(g: &mut Rng) -> Option<StationRewrite> {
    if !g.chance(1, 2) {
        return None;
    }
    let mut s = StationRewrite::default();
    if g.chance(1, 2) {
        s.receiver = Some("SEPT MOSAIC-X5".into());
    }
    if g.chance(1, 2) {
        s.antenna = Some("TRM59800.00     NONE".into());
    }
    if g.chance(1, 2) {
        s.antenna_height_m = Some(1.5);
    }
    if g.chance(1, 2) {
        s.ecef = Some([4_201_000.123, 177_000.456, 4_779_000.789]);
    }
    Some(s)
}

fn status_out(o: &mut W, s: &OutputStatus, gzip: bool) {
    o.t("st").x(s.state.as_bytes());
    match &s.last_error {
        Some(e) => o.x(e.as_bytes()),
        None => o.none(),
    };
    if gzip {
        o.b(s.bytes_sent > 0);
    } else {
        o.t(s.bytes_sent);
    }
    o.t(s.frames_sent).t(s.lagged_frames);
}

/// Attend le calme de la tâche : toutes les trames reçues, aucune tâche de publication en vie
/// (seule `run` reste), deux fois de suite à 40 ms d'écart.
fn calme(rt: &tokio::runtime::Runtime, tx: &tokio::sync::broadcast::Sender<bytes::Bytes>) {
    let mut ok = 0;
    while ok < 2 {
        std::thread::sleep(std::time::Duration::from_millis(40));
        if tx.len() == 0 && rt.metrics().num_alive_tasks() <= 1 {
            ok += 1;
        } else {
            ok = 0;
        }
    }
}

/// Chaîne d'une seule sortie RINEX (comme `test_pipeline` des essais de rinex.rs).
pub fn pipeline() -> PipelineStatus {
    PipelineStatus {
        id: "base".into(),
        position_declared: false,
        active_input: None,
        inputs: vec![],
        outputs: vec![OutputStatus::new("rinex".into())],
        frames_out: 0,
        filtered: 0,
        rewritten: 0,
        injected: 0,
        standby_frames: 0,
        switches: 0,
        switch_times_ms: vec![],
        types: Default::default(),
        obs: Default::default(),
        sky: vec![],
        sky_position: None,
        autonomous_position: None,
        antenna_group: None,
        complete: None,
    }
}

enum Step {
    /// Trames [a, b).
    Frames(usize, usize),
    /// Attente : ms côté Rust ; minimum côté C (en plus du calme de la boucle).
    Wait(u64, u64),
    /// Attente fixe (sans calme), sans relevé.
    WaitNoIdle(u64),
    /// Consignes de la doublure remplacées.
    Ctl(String),
}

pub fn run<O: Write>(c: &mut Corpus<O>) {
    let faux = std::env::var("ST_FAUX_RCLONE").expect("ST_FAUX_RCLONE : chemin de station-rinex/banc/faux-rclone");
    let rt = tokio::runtime::Builder::new_multi_thread().worker_threads(2).enable_all().build().unwrap();
    let racine = PathBuf::from(format!("/tmp/essai-0/srx-oracle-run-{}", std::process::id()));
    let mut g = Rng(0x5258_0001);
    let n = std::env::var("ST_RINEX_SCENARIOS").ok().and_then(|v| v.parse().ok()).unwrap_or(24usize);
    let long = std::env::var("ST_RINEX_LONG").map(|v| v != "0").unwrap_or(true);
    for k in 0..n + long as usize {
        let est_long = k == n;
        let _ = std::fs::remove_dir_all(&racine);
        std::fs::create_dir_all(&racine).unwrap();
        let dir = racine.join("rinex");
        let depot = racine.join("faux");
        std::fs::create_dir_all(&depot).unwrap();
        let t0 = chrono::Utc::now().timestamp();
        let hour0 = t0 - t0.rem_euclid(3600);
        let day0 = t0 - t0.rem_euclid(86_400);
        let daily = !est_long && g.chance(1, 5);
        let period = if daily { RinexPeriod::Daily } else { RinexPeriod::Hourly };
        let pas = *g.pick(&[30.0, 30.0, 10.0, 15.0]);
        // Début du flux : avant une frontière de période passée.
        let (start_s, n_ep) = if est_long {
            // Période ouverte pendant le tic (60 s) : époques de l'heure précédente.
            (hour0 - 3600 + 600, 40usize)
        } else if daily {
            let mut d = day0;
            if t0 - day0 < 1800 {
                d -= 86_400;
            }
            (d - 600, (1200.0 / pas) as usize)
        } else {
            let back = 1 + g.below(2) as i64;
            let off = 3600 - 60 * (1 + g.below(10) as i64);
            let span = 1800 + g.below(3600 * back as u64) as i64;
            (hour0 - back * 3600 - 3600 + off, (span as f64 / pas) as usize)
        };
        // Temps GPS aligné (18 s de secondes intercalaires) : les époques tombent sur l'intervalle.
        let st = Epoch::from_unix_utc((start_s - 18) as f64);
        let n_ep = n_ep.max(4);
        let (frames, idx) = flux_idx(&mut g, 7000 + k as u64, st, n_ep, pas);
        let push = match g.below(10) {
            0 | 1 => None,
            2 => Some("depot:".to_string()),
            3 if !est_long => Some("-mauvais:x".to_string()),
            _ => Some("depot:rinex/".to_string()),
        };
        let cfg = Settings {
            dir: dir.clone(),
            version: *g.pick(&[3.04, 3.05, 4.02]),
            period,
            interval_s: *g.pick(&[0.0, 1.0, 30.0, 60.0]),
            // keep_days = 0 exclu : la purge du jour fermé court contre sa publication (README, défauts).
            // Même course quand le jour fermé est plus vieux que keep_days : c'est le cas du scénario
            // journalier lancé moins de 30 min après minuit UTC (jour fermé = avant-hier), où
            // keep_days = 1 le purge pendant sa publication ; il garde alors au moins 2 jours. Le
            // tirage reste le même (même suite de nombres pour les autres champs).
            keep_days: {
                let k = *g.pick(&[30u32, 30, 30, 1, 2]);
                if daily && t0 - day0 < 1800 { k.max(2) } else { k }
            },
            gzip: g.chance(1, 2),
            hatanaka: g.chance(1, 3),
            push,
            marker: station_core::rinex::marker_from(*g.pick(&["base", "maba", "x9"])),
            station: station(&mut g),
        };
        let rclone = if g.chance(1, 12) { "/nonexistent/rclone".to_string() } else { "faux".to_string() };
        // Tampons laissés par un arrêt brutal (périodes passées, d'autres jours, nom refusé).
        let mut restes: Vec<(String, String, Vec<u8>)> = Vec::new();
        if g.chance(1, 3) {
            let step = if daily { 86_400 } else { 3600 };
            let base_p = if daily { day0 - 3 * 86_400 } else { hour0 - 6 * 3600 };
            let nr = 1 + g.below(3);
            for r in 0..nr {
                let s = base_p + r as i64 * step;
                let ne = 6 + g.below(10) as usize;
                let fl = flux(&mut g, 9000 + k as u64 * 7 + r, Epoch::from_unix_utc((s + 30 - 18) as f64), ne, 30.0);
                let bytes: Vec<u8> = if g.chance(1, 6) { Vec::new() } else { fl.concat() };
                let day = station_core::rinex::spool_path(&cfg, s);
                let day = day.parent().unwrap().file_name().unwrap().to_string_lossy().into_owned();
                restes.push((day, format!(".spool-{s}.rtcm"), bytes));
            }
            if g.chance(1, 3) {
                let day = chrono::DateTime::from_timestamp(base_p, 0).unwrap().format("%Y%m%d").to_string();
                restes.push((day, "autre.txt".into(), b"garde".to_vec()));
            }
        }
        let ctl0 = match g.below(12) {
            0 => "fail _MN\n".to_string(),
            1 => "fail _MO\n".to_string(),
            2 => "failnl rnx\n".to_string(),
            3 => "silent _MN\n".to_string(),
            4 => "latin _MO\n".to_string(),
            5 => "big\n".to_string(),
            6 => "bigerr\n".to_string(),
            7 => "out bonjour\n".to_string(),
            _ => String::new(),
        };
        // Étapes : morceaux de trames séparés par des attentes.
        let mut steps = Vec::new();
        let busy = !est_long && cfg.push.as_deref().is_some_and(|p| p.starts_with("depot")) && rclone == "faux" && g.chance(1, 5);
        if est_long {
            let a = frames.len() / 2;
            steps.push(Step::Frames(0, a));
            steps.push(Step::Wait(61_500, 61_500));
            steps.push(Step::Frames(a, frames.len()));
            steps.push(Step::Wait(0, 0));
        } else if busy {
            // Envoi lent : la période suivante se ferme pendant la publication de la première.
            steps.push(Step::Ctl("sleep 3\n".into()));
            steps.push(Step::Frames(0, frames.len()));
            steps.push(Step::WaitNoIdle(100));
            steps.push(Step::Wait(0, 0));
        } else {
            // Un seul changement de période par morceau (sinon l'issue dépend de la vitesse de
            // la publication en cours) : coupure quelques époques après chaque frontière.
            let step = if daily { 86_400.0 } else { 3600.0 };
            let mut pos = Vec::new();
            for e in 1..n_ep {
                let a = ((start_s - 18) as f64 + (e - 1) as f64 * pas).div_euclid(step);
                let b = ((start_s - 18) as f64 + e as f64 * pas).div_euclid(step);
                if a != b {
                    let d = (e + 1 + g.below(4) as usize).min(n_ep - 1);
                    pos.push(idx[d]);
                }
            }
            if g.chance(1, 2) {
                pos.push(g.below(frames.len() as u64) as usize);
            }
            pos.sort();
            pos.dedup();
            // Deux coupures doivent encadrer au plus une frontière : on garde l'ordre seulement.
            pos.push(frames.len());
            let mut a = 0;
            for (q, b) in pos.into_iter().enumerate() {
                if q == 1 && g.chance(1, 4) {
                    steps.push(Step::Ctl(String::new()));
                }
                steps.push(Step::Frames(a, b));
                steps.push(Step::Wait(0, 0));
                a = b;
            }
        }
        // Entrée.
        let mut i = W::new();
        i.t(t0);
        put_settings(&mut i, &cfg);
        i.x(rclone.as_bytes()).x(ctl0.as_bytes());
        i.t(restes.len());
        for (d, nm, b) in &restes {
            i.x(d.as_bytes()).x(nm.as_bytes()).x(b);
        }
        i.t(frames.len());
        for f in &frames {
            i.x(f);
        }
        i.t(steps.len());
        for s in &steps {
            match s {
                Step::Frames(a, b) => i.t("f").t(a).t(b),
                Step::Wait(r, cm) => i.t("w").t(r).t(cm),
                Step::WaitNoIdle(ms) => i.t("wn").t(ms),
                Step::Ctl(t) => i.t("c").x(t.as_bytes()),
            };
        }
        // Jeu.
        for (d, nm, b) in &restes {
            std::fs::create_dir_all(dir.join(d)).unwrap();
            std::fs::write(dir.join(d).join(nm), b).unwrap();
        }
        std::fs::write(depot.join("ctl"), &ctl0).unwrap();
        std::env::set_var("FAUX_RCLONE_DIR", &depot);
        std::env::set_var("STATION_RCLONE", if rclone == "faux" { faux.clone() } else { rclone.clone() });
        let st: Arc<Mutex<PipelineStatus>> = Arc::new(Mutex::new(pipeline()));
        let mut o = W::new();
        let (tx, _) = tokio::sync::broadcast::channel::<bytes::Bytes>(1 << 16);
        let handle = {
            let _g = rt.enter();
            rt.spawn(station_core::rinex::run(0, cfg.clone(), tx.clone(), st.clone()))
        };
        // `run` s'abonne au début de la tâche : rien n'est envoyé avant (une trame envoyée sans
        // abonné serait perdue ; le C, lui, garde tout en file).
        while tx.receiver_count() == 0 {
            std::thread::sleep(std::time::Duration::from_millis(1));
        }
        for s in &steps {
            match s {
                Step::Frames(a, b) => {
                    for f in &frames[*a..*b] {
                        let _ = tx.send(bytes::Bytes::from(f.clone()));
                    }
                }
                Step::Wait(ms, _) => {
                    std::thread::sleep(std::time::Duration::from_millis(*ms));
                    calme(&rt, &tx);
                    status_out(&mut o, &st.lock().unwrap().outputs[0], cfg.gzip);
                }
                Step::WaitNoIdle(ms) => std::thread::sleep(std::time::Duration::from_millis(*ms)),
                Step::Ctl(t) => std::fs::write(depot.join("ctl"), t).unwrap(),
            }
        }
        drop(tx);
        rt.block_on(handle).unwrap();
        status_out(&mut o, &st.lock().unwrap().outputs[0], cfg.gzip);
        let _ = std::fs::remove_file(depot.join("ctl"));
        o.t("rinex");
        arbre(&mut o, &dir);
        o.t("depot");
        arbre(&mut o, &depot);
        c.case(if est_long { "srx_run_long" } else { "srx_run" }, &i, &o);
    }
    let _ = std::fs::remove_dir_all(&racine);
}

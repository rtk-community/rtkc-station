//! Diagnostic d'une ligne de base (nulle ou courte) entre deux enregistrements RTCM 3 : par
//! époque, écart ENU de la solution publiée et du flottant à la position attendue, écarts-types,
//! bilan de la résolution des ambiguïtés, et erreur des ambiguïtés flottantes en doubles
//! différences par rapport aux entiers de fin de passage.
//!
//!   cargo run --release -p gnss-engine --example diag_base_nulle -- BASE.rtcm ROVER.rtcm x,y,z unix
//!
//! `x,y,z` : position ECEF de la base, qui est aussi la position attendue du rover (ligne de base
//! nulle) sauf si VRAI=x,y,z la donne. `unix` : instant approximatif du début (semaine GPS des MSM).
//!
//! Variables :
//! - SYS=G, E ou GE (défaut GE) ; Q (m²/s, 0 = statique, défaut 0) ;
//! - N (époques affichées, défaut 120), DEBUT (première époque affichée), AMB=1 (détail des
//!   ambiguïtés flottantes), T_REF (époque de référence des entiers, défaut 1800) ;
//! - REPRISE=n : le filtre repart de zéro toutes les n époques (autant de démarrages à froid que
//!   de tranches) ; le bilan par tranche est affiché (première fixation, fausses fixations), et le
//!   détail par époque seulement si N est donné ;
//! - pour mesurer l'effet d'un réglage, jamais pour le banc : MINARC, MAXVAR, RATIO, PMIN,
//!   RAPPORT (`ArConfig` ; RAPPORT=0 : sans le contrôle « position déterminée », RAPPORT=1e12 :
//!   rapport calculé mais jamais refusé), CORR (temps de corrélation du bruit, s), SIGMA_CODE (m),
//!   ZTD_MIN (écart-type a priori de la troposphère relative d'une ligne de base nulle, m ;
//!   ZTD_MIN=0.05 : l'ancien réglage).
//!
//! Par époque : état (FIXE ou float), FAUX si fausse fixation, écart E N U et écarts-types (mm),
//! écart du flottant, satellites, observations, rejets, facteurs de variance (code/phase), puis la
//! résolution : simples différences candidates, combinaisons fixées, taux de réussite, ratio,
//! cohérence, pire résidu, rapport de variance de position (`var`), satellites écartés, refus.
//!
//! Fausse fixation : époque déclarée fixée à plus de 5 cm en plan ou 10 cm en hauteur de la
//! position attendue (définition du banc `bench/mrtklib/base_nulle_resume.py`).
//! Outil écrit pour le banc de ligne de base nulle du poste d’essai (bench/mrtklib/jeux/base-nulle-54.sh) :
//! les mesures citées dans `ar.rs` et `baseline.rs` se refont avec lui.
use gnss_engine::baseline::{Baseline, BaselineConfig};
use gnss_engine::eph::NavStore;
use gnss_engine::models::{self, Geodetic};
use gnss_engine::obs::EpochObs;
use gnss_engine::ppp::PosMode;
use gnss_engine::sat::{sys_letter, Sat, Sys};
use gnss_engine::stream::Feeder;
use gnss_engine::time::Epoch;
use std::collections::HashMap;

type Res<T> = Result<T, Box<dyn std::error::Error>>;

fn env_f64(k: &str) -> Res<Option<f64>> {
    match std::env::var(k) {
        Ok(v) => Ok(Some(v.parse().map_err(|e| format!("{k} : {e}"))?)),
        Err(_) => Ok(None),
    }
}

fn xyz(s: &str) -> Res<[f64; 3]> {
    let v: Vec<f64> = s
        .split(',')
        .map(|x| x.trim().parse::<f64>())
        .collect::<Result<_, _>>()?;
    if v.len() != 3 {
        return Err("position attendue : x,y,z".into());
    }
    Ok([v[0], v[1], v[2]])
}

/// Époques d'observation (constellations de `keep` seulement) et éphémérides d'un fichier RTCM 3.
fn decode(path: &str, near: Epoch, keep: &str) -> Res<(Vec<EpochObs>, NavStore)> {
    let bytes = std::fs::read(path).map_err(|e| format!("{path} : {e}"))?;
    let mut feeder = Feeder::replay();
    let mut now = near;
    let mut epochs: Vec<EpochObs> = Vec::new();
    let add = |mut e: EpochObs, epochs: &mut Vec<EpochObs>| {
        e.sats.retain(|s| keep.contains(sys_letter(s.sat.sys)));
        if epochs.last().is_none_or(|l| e.t.diff(l.t) > 1e-3) {
            epochs.push(e);
        }
    };
    for chunk in bytes.chunks(4096) {
        for e in feeder.push(chunk, now) {
            now = e.t;
            add(e, &mut epochs);
        }
    }
    while let Some(e) = feeder.flush() {
        add(e, &mut epochs);
    }
    Ok((epochs, feeder.nav))
}

/// Ambiguïtés flottantes d'une époque : (satellite, bande) → (valeur, variance, numéro d'arc).
type Ambs = HashMap<(Sat, u8), (f64, f64, u32)>;
/// Par (constellation, bande) : (satellite, écart à la valeur de référence, variance).
type Groups = HashMap<(Sys, u8), Vec<(Sat, f64, f64)>>;

struct Line {
    text: String,
    ambs: Ambs,
    el: HashMap<Sat, f64>,
}

/// Bilan d'une tranche (un démarrage à froid).
#[derive(Default, Clone, Copy)]
struct Segment {
    start: usize,
    epochs: usize,
    fixed: usize,
    false_fixes: usize,
    first_fix: Option<usize>,
    /// Plus grand écart (plan, hauteur) d'une époque fixée (m).
    worst_h: f64,
    worst_u: f64,
    /// Somme des écarts E, N, U des époques fixées (m), et plus grand écart-type vertical.
    sum_enu: [f64; 3],
    worst_sigma_u: f64,
}

fn config() -> Res<BaselineConfig> {
    let mut cfg = BaselineConfig::default();
    let q = env_f64("Q")?.unwrap_or(0.0);
    cfg.ppp.mode = if q > 0.0 {
        PosMode::Kinematic { q }
    } else {
        PosMode::Static
    };
    cfg.ppp.systems = vec![Sys::Gps, Sys::Galileo];
    if let Some(v) = env_f64("CORR")? {
        cfg.ppp.noise_correlation_s = v;
    }
    if let Some(v) = env_f64("SIGMA_CODE")? {
        cfg.ppp.sigma_code = v;
    }
    if let Some(v) = env_f64("ZTD_MIN")? {
        cfg.ztd_min_m = v;
    }
    if let Some(ar) = cfg.ppp.ar.as_mut() {
        // Comme `rtkc_hub::ppk::run` à 1 Hz : 10 s d'arc, variance flottante ≤ 1 cycle².
        ar.min_arc_epochs = 10;
        ar.max_var_cycles2 = 1.0;
        if let Some(v) = env_f64("MINARC")? {
            ar.min_arc_epochs = v as u32;
        }
        if let Some(v) = env_f64("MAXVAR")? {
            ar.max_var_cycles2 = v;
        }
        if let Some(v) = env_f64("RATIO")? {
            ar.ratio_threshold = v;
        }
        if let Some(v) = env_f64("PMIN")? {
            ar.min_success_rate = v;
        }
        if let Some(v) = env_f64("RAPPORT")? {
            ar.max_pos_var_ratio = v;
        }
    }
    Ok(cfg)
}

fn main() -> Res<()> {
    let a: Vec<String> = std::env::args().collect();
    if a.len() < 5 {
        return Err("usage : diag_base_nulle BASE.rtcm ROVER.rtcm x,y,z unix".into());
    }
    let base_pos = xyz(&a[3])?;
    let truth = match std::env::var("VRAI") {
        Ok(v) => xyz(&v)?,
        Err(_) => base_pos,
    };
    let near = Epoch::from_unix_utc(a[4].parse()?);
    let keep = std::env::var("SYS").unwrap_or_else(|_| "GE".into());
    let (be, bnav) = decode(&a[1], near, &keep)?;
    let (re, rnav) = decode(&a[2], near, &keep)?;
    let mut nav = bnav;
    nav.merge(&rnav);
    let n_arg = env_f64("N")?.map(|v| v as usize);
    let first = env_f64("DEBUT")?.unwrap_or(0.0) as usize;
    let t_ref = env_f64("T_REF")?.unwrap_or(1800.0) as usize;
    let restart = env_f64("REPRISE")?.map(|v| (v as usize).max(1));
    // Avec REPRISE, le détail par époque n'est affiché que si N est donné.
    let n_show = n_arg.unwrap_or(if restart.is_some() { 0 } else { 120 });
    let show_amb = std::env::var("AMB").is_ok();
    let geo = Geodetic::from_ecef(&truth);
    let mut bl = Baseline::new(config()?, base_pos);
    let mut lines: Vec<Line> = Vec::new();
    let mut ref_ambs: Option<Ambs> = None;
    let mut segments: Vec<Segment> = vec![Segment::default()];
    let (mut i, mut k) = (0usize, 0usize);
    let mut n_solved = 0usize;
    for r in &re {
        while i < be.len() && r.t.diff(be[i].t) > 0.05 {
            i += 1;
        }
        let Some(b) = be.get(i) else { break };
        if b.t.diff(r.t).abs() > 0.05 {
            continue;
        }
        if restart.is_some_and(|n| k > 0 && k % n == 0) {
            bl.reset();
            segments.push(Segment {
                start: k,
                ..Default::default()
            });
        }
        let res = bl.process_pair(b, r, &nav);
        let ambs: Ambs = if show_amb {
            let infos = bl.ppp.amb_infos();
            let p = bl.ppp.covariance();
            bl.ppp
                .ambiguities()
                .iter()
                .filter_map(|(s, band, v, idx)| {
                    let arc = infos.iter().find(|x| x.idx == *idx)?.arc_id;
                    Some(((*s, *band), (*v, p[(*idx, *idx)], arc)))
                })
                .collect()
        } else {
            Ambs::new()
        };
        if k == t_ref {
            ref_ambs = Some(ambs.clone());
        }
        let Some(seg) = segments.last_mut() else {
            break;
        };
        seg.epochs += 1;
        let (text, el) = match res {
            Ok(s) => {
                n_solved += 1;
                let e = geo.to_enu(&models::sub(&s.pos, &truth));
                let fl = bl
                    .ppp
                    .position()
                    .map(|p| geo.to_enu(&models::sub(&p, &truth)))
                    .unwrap_or([f64::NAN; 3]);
                let (eh, eu) = (e[0].hypot(e[1]), e[2].abs());
                let bad = s.fixed && (eh > 0.05 || eu > 0.10);
                if s.fixed {
                    seg.fixed += 1;
                    seg.first_fix.get_or_insert(k - seg.start);
                    seg.worst_h = seg.worst_h.max(eh);
                    seg.worst_u = seg.worst_u.max(eu);
                    seg.worst_sigma_u = seg.worst_sigma_u.max(s.sigma_enu[2]);
                    for (sum, v) in seg.sum_enu.iter_mut().zip(e) {
                        *sum += v;
                    }
                }
                seg.false_fixes += bad as usize;
                let vf = bl.ppp.variance_factors();
                let ar = s.ar.clone().unwrap_or_default();
                let text = format!(
                    "{k:5} {} {} E {:8.1} N {:8.1} U {:8.1} mm σ {:6.1} {:6.1} {:6.1} | flottant {:8.1} {:8.1} {:8.1} | sats {:2} obs {:3} rej {:2} vf {:.2}/{:.2} | cand {:2} fix {:2} P {:.5} ratio {:7.1} coh {:.2} rés {:.1} var {:.2} excl {:?} {}",
                    if s.fixed { "FIXE " } else { "float" },
                    if bad { "FAUX" } else { "    " },
                    e[0] * 1e3,
                    e[1] * 1e3,
                    e[2] * 1e3,
                    s.sigma_enu[0] * 1e3,
                    s.sigma_enu[1] * 1e3,
                    s.sigma_enu[2] * 1e3,
                    fl[0] * 1e3,
                    fl[1] * 1e3,
                    fl[2] * 1e3,
                    s.n_sat,
                    s.n_obs,
                    s.n_rejected,
                    vf.0,
                    vf.1,
                    ar.n_candidates,
                    ar.n_fixed,
                    ar.success_rate,
                    ar.ratio,
                    ar.consistency,
                    ar.max_resid_sigma,
                    ar.pos_var_ratio,
                    ar.excluded
                        .iter()
                        .map(|(x, z)| format!("{x} ({z})"))
                        .collect::<Vec<_>>(),
                    ar.reason.unwrap_or_default()
                );
                (text, s.sats.iter().map(|x| (x.sat, x.el_deg)).collect())
            }
            Err(e) => (format!("{k:5} erreur : {e}"), HashMap::new()),
        };
        if k >= first && lines.len() < n_show {
            lines.push(Line { text, ambs, el });
        }
        k += 1;
    }
    let total = |f: fn(&Segment) -> usize| segments.iter().map(f).sum::<usize>();
    println!(
        "signaux : {} ; {k} paires, {n_solved} résolues, {} fixées, {} fausses",
        bl.signal_codes(),
        total(|s| s.fixed),
        total(|s| s.false_fixes)
    );
    {
        let n = total(|s| s.fixed).max(1) as f64;
        let mean = |a: usize| segments.iter().map(|s| s.sum_enu[a]).sum::<f64>() / n * 1e3;
        let worst = |f: fn(&Segment) -> f64| segments.iter().map(f).fold(0.0, f64::max) * 1e3;
        println!(
            "époques fixées : écart moyen E {:.1} N {:.1} U {:.1} mm ; pire écart {:.1} mm en plan, {:.1} mm en hauteur ; pire σ haut {:.1} mm ; première fixation {}",
            mean(0),
            mean(1),
            mean(2),
            worst(|s| s.worst_h),
            worst(|s| s.worst_u),
            worst(|s| s.worst_sigma_u),
            segments
                .first()
                .and_then(|s| s.first_fix)
                .map_or("aucune".to_string(), |v| format!("à {v} s"))
        );
    }
    if restart.is_some() {
        for s in &segments {
            println!(
                "tranche {:5} : {:4} époques, {:4} fixées, première fixation {}, {} fausses, pire écart fixé {:.1} mm en plan, {:.1} mm en hauteur",
                s.start,
                s.epochs,
                s.fixed,
                s.first_fix.map_or("aucune".to_string(), |v| format!("à {v} s")),
                s.false_fixes,
                s.worst_h * 1e3,
                s.worst_u * 1e3
            );
        }
        let mut ff: Vec<usize> = segments.iter().filter_map(|s| s.first_fix).collect();
        ff.sort_unstable();
        let pct = |p: f64| {
            ff.get(((ff.len() as f64 - 1.0) * p).round() as usize)
                .copied()
        };
        println!(
            "bilan : {} tranches, {} sans fixation, {} avec fausse fixation ; première fixation médiane {:?} s, 90 % {:?} s, max {:?} s",
            segments.len(),
            segments.iter().filter(|s| s.first_fix.is_none()).count(),
            segments.iter().filter(|s| s.false_fixes > 0).count(),
            pct(0.5),
            pct(0.9),
            ff.last()
        );
    }
    for l in &lines {
        println!("{}", l.text);
        let Some(refs) = ref_ambs.as_ref().filter(|_| show_amb) else {
            continue;
        };
        // Par (constellation, bande) : pivot = satellite le plus haut dont l'arc est celui de la
        // référence ; erreur de la double différence flottante par rapport à l'entier final.
        let mut groups = Groups::new();
        for ((s, band), (v, var, arc)) in &l.ambs {
            let Some((rv, _, rarc)) = refs.get(&(*s, *band)) else {
                continue;
            };
            if rarc != arc {
                continue;
            }
            groups
                .entry((s.sys, *band))
                .or_default()
                .push((*s, v - rv, *var));
        }
        let mut keys: Vec<_> = groups.keys().copied().collect();
        keys.sort_by_key(|(s, b)| (sys_letter(*s), *b));
        for key in keys {
            let mut g = groups.remove(&key).unwrap_or_default();
            g.sort_by(|x, y| {
                let ex = l.el.get(&x.0).copied().unwrap_or(0.0);
                let ey = l.el.get(&y.0).copied().unwrap_or(0.0);
                ey.total_cmp(&ex)
            });
            let Some(&(pivot, pv, _)) = g.first() else {
                continue;
            };
            let txt: Vec<String> = g
                .iter()
                .skip(1)
                .map(|(s, d, var)| {
                    let dd = d - pv;
                    format!(
                        "{s} {:+.2} (σ {:.2}, entier {:+})",
                        dd - dd.round(),
                        var.sqrt(),
                        dd.round() as i64
                    )
                })
                .collect();
            println!(
                "        {}{} pivot {pivot} : {}",
                sys_letter(key.0),
                key.1,
                txt.join(" ; ")
            );
        }
    }
    Ok(())
}

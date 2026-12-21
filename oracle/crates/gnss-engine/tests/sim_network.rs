//! Essais d'acceptation du simulateur de réseau (chantier C-4, étape 2, `docs/rtk-reseau.md`).
//!
//! Ils disent ce que le futur cœur réseau pourra exiger du simulateur :
//! - les mesures sont exactement la somme des termes écrits dans la vérité ;
//! - l'ionosphère entre deux bases, tirée des seules mesures, est celle de la vérité ;
//! - un champ plan se retrouve exactement en tout point à partir de trois bases ;
//! - deux bases au même endroit voient la même atmosphère ;
//! - les mêmes graines redonnent le même réseau, au bit près.
//!
//! « Exactement » : au micromètre, la limite de l'arithmétique sur des distances de 20 000 km
//! (une pseudodistance en double précision est connue à 4 nm près, une double différence de
//! combinaisons en cumule une dizaine).

use gnss_engine::models::{iono_delay_m, Geodetic};
use gnss_engine::sat::{frequency, Sat, Signal, Sys, C};
use gnss_engine::sim::{Motion, SimConfig};
use gnss_engine::simatmo::{IonoBump, IonoRays, IonoWave};
use gnss_engine::simnet::{
    self, distance_km, plane_weights, NetReceiver, NetworkConfig, NetworkRun, NetworkTruth,
    ReceiverRun,
};
use std::collections::HashMap;

/// Tolérance de « exactement » sur une grandeur tirée des mesures (m).
const EXACT_M: f64 = 1e-6;

/// Réseau d'essai : trois bases en triangle de 60 km à des hauteurs différentes, un rover fixe
/// dans le triangle, un rover qui le traverse à 90 km/h, un rover fixe en dehors. Un quart
/// d'heure à 30 s, sans bruit de mesure (tout le reste est là : biais, ambiguïtés, horloges,
/// marées, enroulement de phase, erreurs d'orbite).
fn reseau(rays: IonoRays) -> NetworkConfig {
    let world = SimConfig {
        duration_s: 900.0,
        interval_s: 30.0,
        seed: 5,
        noise_code: 0.0,
        noise_phase: 0.0,
        ..Default::default()
    };
    let centre = Geodetic {
        lat: 43.6f64.to_radians(),
        lon: 1.4f64.to_radians(),
        h: 150.0,
    };
    let mut cfg = NetworkConfig::new(centre, world);
    cfg.atmosphere.iono.rays = rays;
    let a = cfg.atmosphere;
    for (k, (e, n)) in simnet::triangle(60.0).into_iter().enumerate() {
        let h = [120.0, 310.0, 45.0][k];
        cfg.receivers.push(NetReceiver::base(
            &format!("B{:03}", k + 1),
            a.geodetic_at(e, n, h),
        ));
    }
    cfg.receivers.push(NetReceiver::rover(
        "RFIX",
        a.geodetic_at(4.0, -7.0, 200.0),
        Motion::Static,
    ));
    cfg.receivers.push(NetReceiver::rover(
        "RMOB",
        a.geodetic_at(-12.0, -10.0, 180.0),
        Motion::Line {
            speed_mps: 25.0,
            azimuth: 50f64.to_radians(),
            length_m: 0.0,
        },
    ));
    cfg.receivers.push(NetReceiver::rover(
        "REXT",
        a.geodetic_at(45.0, 30.0, 260.0),
        Motion::Static,
    ));
    cfg
}

/// Signaux simulés d'une constellation (ceux de `SimConfig::default`).
fn signaux(cfg: &NetworkConfig, sys: Sys) -> Vec<Signal> {
    cfg.world
        .signals
        .iter()
        .find(|(s, _)| *s == sys)
        .map(|(_, v)| v.clone())
        .unwrap_or_default()
}

/// Retard ionosphérique (m) d'un TECU sur un signal.
fn k_iono(sat: Sat, sig: Signal) -> f64 {
    iono_delay_m(1.0, frequency(sat.sys, sig.band, None).unwrap())
}

/// Code (m) et phase (m, ambiguïté entière et enroulement vrais retirés) d'un signal à l'époque
/// de rang `k`, et le contenu oblique vrai (TECU).
fn mesure(r: &ReceiverRun, k: usize, sat: Sat, sig: Signal) -> Option<(f64, f64, f64)> {
    let o = r.obs[k]
        .sats
        .iter()
        .find(|s| s.sat == sat)?
        .signals
        .iter()
        .find(|x| x.sig == sig)?;
    let t = r.truth[k].sats.iter().find(|s| s.sat == sat)?;
    let n = t.ambiguities.iter().find(|(s, _)| *s == sig)?.1;
    let lambda = C / frequency(sat.sys, sig.band, None)?;
    Some((o.code?, lambda * (o.phase? - n as f64 - t.windup), t.stec))
}

/// Satellites d'une constellation vus par tous les récepteurs donnés à l'époque `k`, le plus haut
/// (vu du premier) en tête : il sert de référence aux doubles différences.
fn satellites_communs(rs: &[&ReceiverRun], k: usize, sys: Sys) -> Vec<Sat> {
    let mut v: Vec<(Sat, f64)> = rs[0].truth[k]
        .sats
        .iter()
        .filter(|s| s.sat.sys == sys)
        .filter(|s| {
            rs.iter()
                .all(|r| r.truth[k].sats.iter().any(|x| x.sat == s.sat))
        })
        .map(|s| (s.sat, s.el))
        .collect();
    v.sort_by(|a, b| b.1.total_cmp(&a.1));
    v.into_iter().map(|(s, _)| s).collect()
}

/// Ionosphère en double différence entre deux récepteurs, tirée des mesures de trois façons
/// (code moins phase sur chaque fréquence, code sans géométrie, phase sans géométrie) et comparée
/// à la vérité. Rend le nombre de comparaisons, le pire écart (m) et la plus grande double
/// différence vraie rencontrée (m sur la première fréquence).
fn ionosphere_en_double_difference(
    cfg: &NetworkConfig,
    a: &ReceiverRun,
    b: &ReceiverRun,
) -> (usize, f64, f64) {
    let (mut n, mut pire, mut plus_grande) = (0usize, 0.0f64, 0.0f64);
    for k in 0..a.obs.len().min(b.obs.len()) {
        for sys in [Sys::Gps, Sys::Galileo] {
            let sats = satellites_communs(&[a, b], k, sys);
            let sigs = signaux(cfg, sys);
            let Some((&reference, autres)) = sats.split_first() else {
                continue;
            };
            for &sat in autres {
                // Double différence d'une grandeur par récepteur et par satellite.
                let dd = |f: &dyn Fn(&ReceiverRun, Sat) -> f64| {
                    (f(b, sat) - f(b, reference)) - (f(a, sat) - f(a, reference))
                };
                let m = |r: &ReceiverRun, s: Sat, sig: Signal| mesure(r, k, s, sig).unwrap();
                let stec = dd(&|r, s| m(r, s, sigs[0]).2);
                plus_grande = plus_grande.max((stec * k_iono(sat, sigs[0])).abs());
                for (i, &sig) in sigs.iter().enumerate() {
                    // Code moins phase : deux fois le retard de cette fréquence (le code est
                    // retardé, la phase avancée d'autant).
                    let cmp = dd(&|r, s| {
                        let (p, l, _) = m(r, s, sig);
                        p - l
                    });
                    pire = pire.max((cmp - 2.0 * k_iono(sat, sig) * stec).abs());
                    n += 1;
                    if i == 0 {
                        continue;
                    }
                    // Sans géométrie, entre cette fréquence et la première : le retard croît
                    // comme l'inverse du carré de la fréquence.
                    let dk = k_iono(sat, sig) - k_iono(sat, sigs[0]);
                    let code = dd(&|r, s| m(r, s, sig).0 - m(r, s, sigs[0]).0);
                    let phase = dd(&|r, s| m(r, s, sigs[0]).1 - m(r, s, sig).1);
                    pire = pire
                        .max((code - dk * stec).abs())
                        .max((phase - dk * stec).abs());
                    n += 2;
                }
            }
        }
    }
    (n, pire, plus_grande)
}

/// Interpolation par le plan des trois bases, au point d'un rover, époque par époque. Rend le
/// nombre de comparaisons et les pires écarts : sur le contenu oblique de la vérité (TECU), sur
/// l'ionosphère en double différence tirée des mesures (m sur la première fréquence), et sur
/// l'humidité au zénith ramenée à la hauteur du centre (m).
fn interpolation(cfg: &NetworkConfig, run: &NetworkRun, rover: &str) -> (usize, f64, f64, f64) {
    let r = |name: &str| run.receiver(name).unwrap();
    let (a, b, c, p) = (r("B001"), r("B002"), r("B003"), r(rover));
    let atm = &cfg.atmosphere;
    let plan = |x: &ReceiverRun, k: usize| {
        let g = Geodetic::from_ecef(&x.truth[k].pos);
        (atm.plane_km(g.lat, g.lon), g.h)
    };
    let (mut n, mut pire_stec, mut pire_mesure, mut pire_zwd) = (0usize, 0.0f64, 0.0f64, 0.0f64);
    for k in 0..p.obs.len() {
        let ((pa, ha), (pb, hb), (pc, hc), (pp, hp)) =
            (plan(a, k), plan(b, k), plan(c, k), plan(p, k));
        let w = plane_weights(pa, pb, pc, pp).unwrap();
        // Humidité : plane une fois ramenée à la hauteur du centre.
        let z = |x: &ReceiverRun, h: f64| x.truth[k].zwd / atm.wet_height_factor(h);
        let interp = w[0] * z(a, ha) + w[1] * z(b, hb) + w[2] * z(c, hc);
        pire_zwd = pire_zwd.max((z(p, hp) - interp).abs());
        for sys in [Sys::Gps, Sys::Galileo] {
            let sats = satellites_communs(&[a, b, c, p], k, sys);
            let sigs = signaux(cfg, sys);
            let stec = |x: &ReceiverRun, s: Sat| mesure(x, k, s, sigs[0]).unwrap().2;
            for &sat in &sats {
                let interp = w[0] * stec(a, sat) + w[1] * stec(b, sat) + w[2] * stec(c, sat);
                pire_stec = pire_stec.max((stec(p, sat) - interp).abs());
                n += 1;
            }
            // Des mesures seules : ionosphère en double différence de chaque récepteur par
            // rapport à la base A (code sans géométrie), interpolée par les mêmes poids.
            let Some((&reference, autres)) = sats.split_first() else {
                continue;
            };
            let (k1, k2) = (k_iono(reference, sigs[0]), k_iono(reference, sigs[1]));
            for &sat in autres {
                let gf = |x: &ReceiverRun, s: Sat| {
                    mesure(x, k, s, sigs[1]).unwrap().0 - mesure(x, k, s, sigs[0]).unwrap().0
                };
                let dd = |x: &ReceiverRun| {
                    ((gf(x, sat) - gf(x, reference)) - (gf(a, sat) - gf(a, reference))) * k1
                        / (k2 - k1)
                };
                pire_mesure = pire_mesure.max((dd(p) - (w[1] * dd(b) + w[2] * dd(c))).abs());
                n += 1;
            }
        }
    }
    (n, pire_stec, pire_mesure, pire_zwd)
}

/// Les mesures sont exactement la somme des termes de la vérité : distance, horloges,
/// troposphère, ionosphère (ajoutée au code, retranchée à la phase, selon la fréquence),
/// ambiguïté entière et enroulement. Il ne reste qu'un biais constant par satellite et par
/// signal (celui du satellite plus celui du récepteur), et les biais des satellites sont les
/// mêmes pour tous les récepteurs.
#[test]
fn mesures_egales_a_la_somme_des_termes_de_la_verite() {
    let cfg = reseau(IonoRays::Shell);
    let run = simnet::simulate(&cfg);
    assert_eq!(run.receivers.len(), 6);
    // Biais restant par récepteur, satellite et signal : (code, phase), min et max sur l'arc.
    let mut biais: Vec<HashMap<(Sat, Signal), [f64; 4]>> = Vec::new();
    let mut n = 0usize;
    for r in &run.receivers {
        assert_eq!(r.obs.len(), 31);
        assert_eq!(r.truth.len(), 31);
        let mut par_signal: HashMap<(Sat, Signal), [f64; 4]> = HashMap::new();
        for (k, (o, t)) in r.obs.iter().zip(&r.truth).enumerate() {
            assert_eq!(o.t, t.t);
            assert_eq!(o.sats.len(), t.sats.len());
            assert!(o.sats.len() >= 12, "{} satellites", o.sats.len());
            for (so, st) in o.sats.iter().zip(&t.sats) {
                assert_eq!(so.sat, st.sat);
                for x in &so.signals {
                    let (p, l, stec) = mesure(r, k, so.sat, x.sig).unwrap();
                    let commun = st.range + C * t.clock_s - st.sat_clock + st.tropo;
                    let i = k_iono(so.sat, x.sig) * stec;
                    let (bc, bp) = (p - (commun + i), l - (commun - i));
                    let e = par_signal
                        .entry((so.sat, x.sig))
                        .or_insert([bc, bc, bp, bp]);
                    *e = [e[0].min(bc), e[1].max(bc), e[2].min(bp), e[3].max(bp)];
                    n += 1;
                }
            }
        }
        for ((sat, sig), e) in &par_signal {
            assert!(
                e[1] - e[0] < EXACT_M && e[3] - e[2] < EXACT_M,
                "{} {sat} {sig} : biais de code {:.3e} m, de phase {:.3e} m sur l'arc",
                r.receiver.name,
                e[1] - e[0],
                e[3] - e[2]
            );
            // Biais plausibles : jusqu'à 5 m sur le code, 15 cm sur la phase.
            assert!(e[0].abs() <= 5.0 && e[2].abs() <= 0.15, "{e:?}");
        }
        biais.push(par_signal);
    }
    assert!(n > 6 * 31 * 12 * 3, "{n} mesures");
    // Entre deux récepteurs, la différence des biais ne dépend que de la constellation et de la
    // bande : les biais des satellites sont communs.
    let mut ecarts: HashMap<(Sys, Signal), [f64; 2]> = HashMap::new();
    for (cle, e) in &biais[0] {
        if let Some(autre) = biais[1].get(cle) {
            let d = e[0] - autre[0];
            let x = ecarts.entry((cle.0.sys, cle.1)).or_insert([d, d]);
            *x = [x[0].min(d), x[1].max(d)];
        }
    }
    assert_eq!(ecarts.len(), 6, "trois signaux GPS et trois Galileo");
    for (cle, x) in &ecarts {
        assert!(x[1] - x[0] < 2.0 * EXACT_M, "{cle:?} : {x:?}");
    }
}

/// Champ plan, rayons parallèles : l'ionosphère en double différence tirée des mesures est celle
/// de la vérité, et le plan des trois bases redonne exactement la valeur de chaque rover (fixe
/// dans le triangle, mobile, et même en dehors du triangle), pour chaque satellite. L'humidité au
/// zénith est retrouvée de la même façon.
#[test]
fn champ_plan_retrouve_exactement() {
    let cfg = reseau(IonoRays::Parallel);
    let run = simnet::simulate(&cfg);
    let r = |name: &str| run.receiver(name).unwrap();
    let d_ab = distance_km(&r("B001").receiver.marker, &r("B002").receiver.marker);
    assert!((d_ab - 60.0).abs() < 0.2, "{d_ab} km");

    // Entre deux bases : trois façons de tirer l'ionosphère des mesures, toutes égales à la
    // vérité, et la différence n'est pas nulle (jusqu'à plusieurs décimètres à 60 km).
    for (x, y) in [("B001", "B002"), ("B002", "B003"), ("B001", "RMOB")] {
        let (n, pire, plus_grande) = ionosphere_en_double_difference(&cfg, r(x), r(y));
        eprintln!(
            "{x}-{y} : {n} doubles différences, pire écart {pire:.2e} m, \
             ionosphère jusqu'à {plus_grande:.3} m"
        );
        assert!(n > 1500, "{n}");
        assert!(pire < EXACT_M, "{x}-{y} : {pire:.3e} m");
        assert!(plus_grande > 0.02, "{x}-{y} : {plus_grande} m");
    }

    // Interpolation au point de chaque rover.
    for rover in ["RFIX", "RMOB", "REXT"] {
        let (n, stec, mesure, zwd) = interpolation(&cfg, &run, rover);
        eprintln!(
            "{rover} : {n} comparaisons, écart {stec:.2e} TECU sur la vérité, \
             {mesure:.2e} m sur les mesures, {zwd:.2e} m sur l'humidité"
        );
        assert!(n > 500, "{n}");
        assert!(stec < 1e-9, "{rover} : {stec:.3e} TECU");
        assert!(mesure < EXACT_M, "{rover} : {mesure:.3e} m");
        assert!(zwd < 1e-12, "{rover} : {zwd:.3e} m");
    }
    // Le rover mobile a bien traversé le réseau (25 m/s pendant un quart d'heure : 22,5 km), à
    // hauteur constante.
    let mobile = r("RMOB");
    let (debut, fin) = (
        Geodetic::from_ecef(&mobile.truth[0].pos),
        Geodetic::from_ecef(&mobile.truth[30].pos),
    );
    assert!((distance_km(&debut, &fin) - 22.5).abs() < 0.05);
    assert!((fin.h - 180.0).abs() < 1e-6 && (debut.h - 180.0).abs() < 1e-6);
}

/// Même champ plan, vraie couche mince : l'ionosphère entre deux bases est toujours celle de la
/// vérité (cela ne dépend pas de la forme du champ), mais le plan des trois bases ne redonne plus
/// le rover qu'à une fraction de millimètre près, car l'obliquité change d'un récepteur à
/// l'autre. C'est la limite physique de l'interpolation par plan, à 60 km entre bases. Une bosse
/// de quelques TECU sur le réseau, elle, n'est pas retrouvée par un plan : écart de plusieurs
/// centimètres.
#[test]
fn couche_mince_et_champ_courbe() {
    let cfg = reseau(IonoRays::Shell);
    let run = simnet::simulate(&cfg);
    let r = |name: &str| run.receiver(name).unwrap();
    let (n, pire, _) = ionosphere_en_double_difference(&cfg, r("B001"), r("B003"));
    assert!(n > 1500 && pire < EXACT_M, "{n} {pire:.3e}");
    let (_, stec, mesure, zwd) = interpolation(&cfg, &run, "RFIX");
    eprintln!("couche mince, champ plan : {stec:.2e} TECU, {mesure:.2e} m sur les mesures");
    assert!(zwd < 1e-12, "{zwd:.3e}");
    assert!(
        mesure > 10.0 * EXACT_M,
        "la couche mince devrait s'écarter du plan"
    );
    assert!(mesure < 1e-3, "{mesure:.3e} m");

    // Champ courbe : bosse de 4 TECU, rayon 40 km, au-dessus du réseau, plus une onde.
    let mut courbe = reseau(IonoRays::Parallel);
    courbe.atmosphere.iono.bump = Some(IonoBump {
        amplitude_tecu: 4.0,
        east_km: 5.0,
        north_km: -5.0,
        radius_km: 40.0,
        speed_east_kmh: 100.0,
        speed_north_kmh: 0.0,
    });
    courbe.atmosphere.iono.wave = Some(IonoWave {
        amplitude_tecu: 0.3,
        wavelength_km: 150.0,
        period_s: 900.0,
        azimuth_deg: 135.0,
    });
    let run = simnet::simulate(&courbe);
    let r = |name: &str| run.receiver(name).unwrap();
    // Les mesures portent toujours exactement l'ionosphère de la vérité…
    let (n, pire, _) = ionosphere_en_double_difference(&courbe, r("B001"), r("B002"));
    assert!(n > 1500 && pire < EXACT_M, "{n} {pire:.3e}");
    // … mais un plan ne suffit plus.
    let (_, stec, mesure, _) = interpolation(&courbe, &run, "RFIX");
    eprintln!("champ courbe : {stec:.3} TECU, {mesure:.3} m sur les mesures");
    assert!(mesure > 0.02, "{mesure} m");
}

/// Deux bases au même endroit voient la même atmosphère. Avec la même horloge, tout est
/// identique au bit près dans la vérité, et les mesures ne diffèrent que par ce qui appartient au
/// récepteur : la double différence des codes est nulle, celle des phases est un entier, celui
/// de la vérité. Avec des horloges différentes (le cas ordinaire), les retards zénithaux restent
/// identiques au bit près et les retards obliques à mieux que 10 micromètres (les deux
/// récepteurs ne mesurent pas tout à fait au même instant). Une base à 50 km voit, elle, une
/// autre atmosphère.
#[test]
fn deux_bases_au_meme_endroit_voient_la_meme_atmosphere() {
    let mut cfg = reseau(IonoRays::Shell);
    // Atmosphère agitée : bosse, onde, pentes troposphériques, pression.
    cfg.atmosphere.iono.bump = Some(IonoBump {
        amplitude_tecu: 6.0,
        east_km: -20.0,
        north_km: 10.0,
        radius_km: 50.0,
        speed_east_kmh: 200.0,
        speed_north_kmh: -80.0,
    });
    cfg.atmosphere.iono.wave = Some(IonoWave {
        amplitude_tecu: 0.5,
        wavelength_km: 120.0,
        period_s: 600.0,
        azimuth_deg: 30.0,
    });
    cfg.atmosphere.tropo.gradient_north_m = 0.002;
    cfg.atmosphere.tropo.gradient_east_m = -0.001;
    cfg.atmosphere.tropo.pressure_hpa = -8.0;
    cfg.atmosphere.tropo.pressure_east = 2.0;
    let ici = cfg.atmosphere.geodetic_at(-15.0, 20.0, 230.0);
    let ailleurs = cfg.atmosphere.geodetic_at(30.0, 0.0, 230.0);
    cfg.receivers = vec![
        // Même endroit, même horloge, récepteurs différents (biais, ambiguïtés).
        NetReceiver {
            clock_s: Some(7.0e-5),
            ..NetReceiver::base("JUM1", ici)
        },
        NetReceiver {
            clock_s: Some(7.0e-5),
            ..NetReceiver::base("JUM2", ici)
        },
        // Même endroit, horloge propre.
        NetReceiver::base("JUM3", ici),
        NetReceiver::base("LOIN", ailleurs),
    ];
    let run = simnet::simulate(&cfg);
    let r = |name: &str| run.receiver(name).unwrap();
    let (a, b, c, loin) = (r("JUM1"), r("JUM2"), r("JUM3"), r("LOIN"));
    assert!((distance_km(&ici, &ailleurs) - 49.2).abs() < 0.3);

    // Même horloge : vérité identique au bit près, sauf les ambiguïtés (propres au récepteur).
    let mut entiers_differents = 0;
    for (ta, tb) in a.truth.iter().zip(&b.truth) {
        assert_eq!((ta.zhd, ta.zwd, ta.pos), (tb.zhd, tb.zwd, tb.pos));
        assert_eq!(ta.sats.len(), tb.sats.len());
        for (sa, sb) in ta.sats.iter().zip(&tb.sats) {
            assert_eq!(
                (sa.sat, sa.az, sa.el, sa.stec, sa.vtec, sa.tropo),
                (sb.sat, sb.az, sb.el, sb.stec, sb.vtec, sb.tropo)
            );
            assert_eq!(
                (sa.range, sa.sat_clock, sa.orbit, sa.windup),
                (sb.range, sb.sat_clock, sb.orbit, sb.windup)
            );
            entiers_differents += (sa.ambiguities != sb.ambiguities) as usize;
        }
    }
    assert!(entiers_differents > 300, "{entiers_differents}");
    // Mesures : double différence des codes nulle, double différence des phases entière.
    let (mut n, mut pire_code, mut pire_phase) = (0usize, 0.0f64, 0.0f64);
    for k in 0..a.obs.len() {
        for sys in [Sys::Gps, Sys::Galileo] {
            let sats = satellites_communs(&[a, b], k, sys);
            let (&reference, autres) = sats.split_first().unwrap();
            for &sat in autres {
                for sig in signaux(&cfg, sys) {
                    let brut = |r: &ReceiverRun, s: Sat| {
                        let o = r.obs[k].sats.iter().find(|x| x.sat == s).unwrap();
                        let x = o.signals.iter().find(|x| x.sig == sig).unwrap();
                        let t = r.truth[k].sats.iter().find(|x| x.sat == s).unwrap();
                        let n = t.ambiguities.iter().find(|(g, _)| *g == sig).unwrap().1;
                        (x.code.unwrap(), x.phase.unwrap(), n)
                    };
                    let dd = |f: &dyn Fn(&ReceiverRun, Sat) -> f64| {
                        (f(b, sat) - f(b, reference)) - (f(a, sat) - f(a, reference))
                    };
                    pire_code = pire_code.max(dd(&|r, s| brut(r, s).0).abs());
                    let phase = dd(&|r, s| brut(r, s).1);
                    let entier = dd(&|r, s| brut(r, s).2 as f64);
                    pire_phase = pire_phase.max((phase - entier).abs());
                    n += 1;
                }
            }
        }
    }
    eprintln!(
        "même endroit, même horloge : {n} doubles différences, code {pire_code:.2e} m, \
         phase à {pire_phase:.2e} cycle de l'entier vrai"
    );
    assert!(n > 800, "{n}");
    assert!(pire_code < EXACT_M, "{pire_code:.3e} m");
    assert!(pire_phase < 1e-5, "{pire_phase:.3e} cycle");

    // Horloges différentes : retards zénithaux identiques, retards obliques à 10 µm près.
    let (mut pire_iono, mut pire_tropo, mut ecart_loin) = (0.0f64, 0.0f64, 0.0f64);
    for ((ta, tc), tl) in a.truth.iter().zip(&c.truth).zip(&loin.truth) {
        assert!(ta.clock_s != tc.clock_s);
        assert_eq!((ta.zhd, ta.zwd), (tc.zhd, tc.zwd));
        assert!(ta.zwd != tl.zwd && ta.zhd != tl.zhd);
        for sa in &ta.sats {
            let k1 = k_iono(sa.sat, Signal::new(1, 'C'));
            if let Some(sc) = tc.sats.iter().find(|x| x.sat == sa.sat) {
                pire_iono = pire_iono.max((sa.stec - sc.stec).abs() * k1);
                pire_tropo = pire_tropo.max((sa.tropo - sc.tropo).abs());
            }
            if let Some(sl) = tl.sats.iter().find(|x| x.sat == sa.sat) {
                ecart_loin = ecart_loin.max((sa.stec - sl.stec).abs() * k1);
            }
        }
    }
    eprintln!(
        "même endroit, horloges différentes : ionosphère {pire_iono:.2e} m, troposphère \
         {pire_tropo:.2e} m ; à 49 km : ionosphère jusqu'à {ecart_loin:.3} m"
    );
    assert!(pire_iono < 1e-5 && pire_tropo < 1e-5);
    assert!(ecart_loin > 0.05, "{ecart_loin}");
}

/// Erreurs d'orbite radiodiffusée : communes à tous les récepteurs, elles ne pèsent entre deux
/// bases que par le rapport de leur distance à celle du satellite (quelques millimètres à 60 km
/// pour des erreurs de quelques mètres), et disparaissent quand on les coupe.
#[test]
fn erreurs_d_orbite_communes() {
    let mut cfg = reseau(IonoRays::Shell);
    cfg.world.duration_s = 60.0;
    cfg.receivers.truncate(2);
    let run = simnet::simulate(&cfg);
    let (a, b) = (&run.receivers[0], &run.receivers[1]);
    let (mut plus_grande, mut pire_difference) = (0.0f64, 0.0f64);
    for (ta, tb) in a.truth.iter().zip(&b.truth) {
        for sa in &ta.sats {
            plus_grande = plus_grande.max(sa.orbit.abs());
            if let Some(sb) = tb.sats.iter().find(|x| x.sat == sa.sat) {
                pire_difference = pire_difference.max((sa.orbit - sb.orbit).abs());
            }
        }
    }
    eprintln!("erreur d'orbite jusqu'à {plus_grande:.2} m, {pire_difference:.4} m entre bases");
    assert!(plus_grande > 1.0 && plus_grande < 5.0, "{plus_grande}");
    assert!(
        pire_difference > 1e-4 && pire_difference < 0.02,
        "{pire_difference}"
    );
    cfg.world.ssr_offsets = false;
    let run = simnet::simulate(&cfg);
    for t in &run.receivers[0].truth {
        assert!(t.sats.iter().all(|s| s.orbit == 0.0));
    }
}

/// Deux documents JSON de même forme dont les nombres sont égaux à la précision de la machine
/// (la lecture d'un nombre décimal peut différer du nombre écrit par son dernier bit).
fn memes_valeurs(a: &serde_json::Value, b: &serde_json::Value) -> bool {
    use serde_json::Value::{Array, Number, Object};
    match (a, b) {
        (Number(x), Number(y)) => match (x.as_f64(), y.as_f64()) {
            (Some(x), Some(y)) => (x - y).abs() <= 1e-14 * x.abs().max(y.abs()),
            _ => x == y,
        },
        (Array(x), Array(y)) => {
            x.len() == y.len() && x.iter().zip(y).all(|(u, v)| memes_valeurs(u, v))
        }
        (Object(x), Object(y)) => {
            x.len() == y.len()
                && x.iter()
                    .all(|(k, u)| y.get(k).is_some_and(|v| memes_valeurs(u, v)))
        }
        _ => a == b,
    }
}

/// Les mêmes graines redonnent le même réseau : mêmes mesures, même vérité, même fichier de
/// vérité octet pour octet, qui se relit sans perte. Une autre graine change tout ; une autre
/// atmosphère change les mesures sans changer les satellites.
#[test]
fn memes_graines_meme_reseau() {
    let mut cfg = reseau(IonoRays::Shell);
    // Avec bruit de mesure et sauts de cycle : tous les tirages sont en jeu.
    cfg.world.noise_code = 0.3;
    cfg.world.noise_phase = 0.002;
    cfg.world.slip_every_s = Some(200.0);
    cfg.world.duration_s = 600.0;
    let lancer = |cfg: &NetworkConfig| {
        let run = simnet::simulate(cfg);
        let json = NetworkTruth::from_run(cfg, &run).to_json().unwrap();
        (run, json)
    };
    let (premier, json) = lancer(&cfg);
    for _ in 0..3 {
        let (autre, json2) = lancer(&cfg);
        for (x, y) in premier.receivers.iter().zip(&autre.receivers) {
            assert!(x.obs == y.obs, "{} : mesures différentes", x.receiver.name);
            assert!(
                x.truth == y.truth,
                "{} : vérité différente",
                x.receiver.name
            );
        }
        assert!(json == json2, "fichiers de vérité différents");
    }
    // Le fichier se relit (chaque nombre à la précision de la machine), et dit ce qu'il faut.
    let relu = NetworkTruth::from_json(&json).unwrap();
    let ecrit = serde_json::to_value(NetworkTruth::from_run(&cfg, &premier)).unwrap();
    assert!(memes_valeurs(&serde_json::to_value(&relu).unwrap(), &ecrit));
    assert_eq!(relu.format, simnet::TRUTH_FORMAT);
    assert_eq!(relu.start_utc, "2026-10-31T10:00:00.000Z");
    assert_eq!(
        (relu.interval_s, relu.seed, relu.orbit_errors),
        (30.0, 5, true)
    );
    assert_eq!(relu.receivers.len(), 6);
    let b1 = relu.receiver("B001").unwrap();
    assert_eq!(
        (b1.obs.as_str(), b1.moving, b1.receiver_seed),
        ("B001.obs", false, 1)
    );
    assert!((b1.h_m - 120.0).abs() < 1e-9 && b1.east_km.abs() < 1e-9);
    assert!((b1.north_km - 60.0 / 3f64.sqrt()).abs() < 1e-9);
    assert_eq!(b1.epochs.len(), 21);
    assert!(relu.receiver("RMOB").unwrap().moving);
    let s = &b1.epochs[3].sats[0];
    assert_eq!(b1.epochs[3].t_s, 90.0);
    assert_eq!(s.amb.len(), 3);
    assert!(s.el_deg >= 5.0 && s.stec_tecu > 5.0 && s.tropo_m > 2.0);
    let f1 = 1_575.42e6;
    assert!((s.iono_m(f1) - 0.1624 * s.stec_tecu).abs() < 1e-3 * s.stec_tecu);
    assert_eq!(b1.epochs[3].sat(&s.sat).unwrap(), s);

    // Autre graine : autres satellites, autres mesures.
    let mut autre_graine = cfg.clone();
    autre_graine.world.seed = 6;
    let (autre, json_autre) = lancer(&autre_graine);
    assert!(autre.receivers[0].obs != premier.receivers[0].obs);
    assert!(json_autre != json);
    // Autre atmosphère : mêmes satellites (mêmes éphémérides), autres mesures.
    let mut autre_ciel = cfg.clone();
    autre_ciel.atmosphere.iono.vtec_tecu += 1.0;
    let (autre, _) = lancer(&autre_ciel);
    assert!(autre.receivers[0].obs != premier.receivers[0].obs);
    let sats = |run: &NetworkRun| {
        run.receivers[0].obs[0]
            .sats
            .iter()
            .map(|s| s.sat)
            .collect::<Vec<_>>()
    };
    assert_eq!(sats(&autre), sats(&premier));
    assert_eq!(autre.nav.sats(), premier.nav.sats());
}

//! Essais d'acceptation du cœur réseau hors ligne (chantier C-4, étape 3, `docs/rtk-reseau.md`)
//! sur le simulateur de réseau : aucun entier faux, des triangles qui ferment tous, et des
//! corrections (ionosphère, troposphère et orbite) égales à la vérité écrite par le simulateur,
//! pour plusieurs tailles de réseau et plusieurs atmosphères.
//!
//! Tolérances des corrections, en double différence et époque par époque (aucun lissage) :
//! - l'écart à la vérité ne dépasse jamais 4,5 fois l'écart-type **annoncé** avec la correction,
//!   et la moyenne des carrés des écarts rapportés à cet écart-type reste sous 1,5 (l'annonce
//!   n'est pas optimiste) ;
//! - en moyenne quadratique : 15 mm sur l'ionosphère (première fréquence), 20 mm sur la part non
//!   dispersive (troposphère et orbite), tous satellites au-dessus de 10°.
//!
//! Ces écarts sont le bruit de phase simulé (2 mm au zénith, 8 mm à 10°), amplifié par les
//! combinaisons (× 2,2 sans géométrie, × 3 sans ionosphère) et par la double différence (× 2).
//! Un entier faux, lui, déplace la correction d'un bloc : 10,7 cm (non dispersive) ou 14 cm et
//! plus (ionosphère) ; il est compté à part, et il n'y en a aucun.

use gnss_engine::models::Geodetic;
use gnss_engine::netrtk::{
    L2Code, L2Tracked, NetConfig, NetCore, NetEpoch, NetStation, Stage, TruthStats,
};
use gnss_engine::obs::EpochObs;
use gnss_engine::sat::{Sat, Signal, Sys};
use gnss_engine::sim::SimConfig;
use gnss_engine::simatmo::{IonoBump, IonoWave};
use gnss_engine::simnet::{self, NetReceiver, NetworkConfig, NetworkRun, NetworkTruth};

const MAX_SIGMA: f64 = 4.5;
const MAX_CHI2: f64 = 1.5;
const IONO_RMS_M: f64 = 0.015;
const NONDISP_RMS_M: f64 = 0.020;

/// Réseau de bases aux positions planes données (km), hauteurs variées, autour de Toulouse.
fn reseau(points: &[(f64, f64)], duree_s: f64, pas_s: f64, graine: u64) -> NetworkConfig {
    let world = SimConfig {
        duration_s: duree_s,
        interval_s: pas_s,
        seed: graine,
        ..Default::default()
    };
    let centre = Geodetic {
        lat: 43.6f64.to_radians(),
        lon: 1.4f64.to_radians(),
        h: 150.0,
    };
    let mut cfg = NetworkConfig::new(centre, world);
    let a = cfg.atmosphere;
    for (k, (e, n)) in points.iter().enumerate() {
        let h = [120.0, 310.0, 45.0, 220.0, 80.0][k % 5];
        cfg.receivers.push(NetReceiver::base(
            &format!("B{:03}", k + 1),
            a.geodetic_at(*e, *n, h),
        ));
    }
    cfg
}

fn stations(cfg: &NetworkConfig) -> Vec<NetStation> {
    cfg.receivers
        .iter()
        .map(|r| NetStation::new(&r.name, r.marker.to_ecef()))
        .collect()
}

/// Bilan d'un passage du cœur réseau sur un réseau simulé.
struct Bilan {
    core: NetCore,
    verite: TruthStats,
    /// Fermetures non nulles constatées (toutes époques).
    non_fermes: usize,
    /// Dernière époque.
    fin: NetEpoch,
}

/// Passe le cœur réseau sur le réseau simulé ; `avant(k, core, précédente)` est appelé avant
/// chaque époque (pour injecter une panne), avec le résultat de l'époque précédente.
fn passer(
    cfg: &NetworkConfig,
    run: &NetworkRun,
    net: NetConfig,
    avant: impl FnMut(usize, &mut NetCore, &NetEpoch),
) -> Bilan {
    passer_avec(cfg, run, net, stations(cfg), avant, |_| {})
}

/// Comme [`passer`], avec des stations données et `apres(core)` appelé après chaque époque.
fn passer_avec(
    cfg: &NetworkConfig,
    run: &NetworkRun,
    net: NetConfig,
    bases: Vec<NetStation>,
    mut avant: impl FnMut(usize, &mut NetCore, &NetEpoch),
    mut apres: impl FnMut(&NetCore),
) -> Bilan {
    let truth = NetworkTruth::from_run(cfg, run);
    let mut core = NetCore::new(net, bases);
    let mut verite = TruthStats::default();
    let mut non_fermes = 0;
    let mut fin = NetEpoch::default();
    let n = run.receivers[0].truth.len();
    for k in 0..n {
        avant(k, &mut core, &fin);
        // Une base muette n'a pas d'époque à cet instant.
        let t = run.receivers[0].truth[k].t;
        let obs: Vec<Option<&EpochObs>> = run
            .receivers
            .iter()
            .map(|r| r.obs.iter().find(|o| o.t.diff(t).abs() < 1e-3))
            .collect();
        let e = core.process(t, &obs, &run.nav);
        non_fermes += e.failures.len();
        verite.compare(&core, &e, &truth, k);
        apres(&core);
        fin = e;
    }
    Bilan {
        core,
        verite,
        non_fermes,
        fin,
    }
}

fn resume(nom: &str, b: &Bilan) {
    let (mut se, mut wl, mut nl, mut cl) = (0, 0, 0, 0);
    for l in &b.core.links {
        se += l.stats.sat_epochs;
        wl += l.stats.wl_sat_epochs;
        nl += l.stats.nl_sat_epochs;
        cl += l.stats.closed_sat_epochs;
    }
    let (mut cw, mut cn) = (0, 0);
    for c in &b.core.closures {
        cw += c.wl_checked;
        cn += c.nl_checked;
    }
    let v = &b.verite;
    println!(
        "{nom} : {} liaisons, {} triangles ; voie large {:.0} %, voie étroite {:.0} %, fermés {:.0} % \
         des satellites × époques ; fermetures contrôlées {cw} / {cn}, non nulles {} ; entiers \
         comparés {} / {}, faux {} / {} ; ionosphère {:.1} mm (max {:.1}, {:.1} σ, χ² {:.2}) pour \
         {:.0} mm vrais ; non dispersif {:.1} mm (max {:.1}, {:.1} σ, χ² {:.2}) pour {:.0} mm vrais",
        b.core.links.len(),
        b.core.triangles.len(),
        100.0 * wl as f64 / se.max(1) as f64,
        100.0 * nl as f64 / se.max(1) as f64,
        100.0 * cl as f64 / se.max(1) as f64,
        b.non_fermes,
        v.wl_checked,
        v.nl_checked,
        v.wl_wrong,
        v.nl_wrong,
        1e3 * v.iono_rms_m,
        1e3 * v.iono_max_m,
        v.iono_max_sigma,
        v.iono_chi2,
        1e3 * v.iono_truth_rms_m,
        1e3 * v.nondisp_rms_m,
        1e3 * v.nondisp_max_m,
        v.nondisp_max_sigma,
        v.nondisp_chi2,
        1e3 * v.nondisp_truth_rms_m,
    );
    for l in &b.core.links {
        println!(
            "  {}-{} {:.0} km [{}] : première voie large {:?} s, étroite {:?} s, sauts {}, relâchés {}/{}, refus {:?}",
            b.core.stations[l.a].name,
            b.core.stations[l.b].name,
            l.len_m / 1e3,
            l.signals(),
            l.stats.first_wl_s,
            l.stats.first_nl_s,
            l.stats.slips,
            l.stats.wl_released,
            l.stats.nl_released,
            l.stats.nl_refusals,
        );
    }
}

/// Les critères d'acceptation du simulateur : zéro entier faux, fermetures toutes nulles,
/// corrections dans les tolérances ; et le cœur a réellement travaillé (`part_min` des
/// satellites × époques avec la voie étroite maintenue).
fn accepter(nom: &str, b: &Bilan, part_min: f64) {
    resume(nom, b);
    let v = &b.verite;
    assert_eq!((v.wl_wrong, v.nl_wrong), (0, 0), "{nom} : entiers faux");
    assert_eq!(b.non_fermes, 0, "{nom} : fermetures non nulles");
    assert!(v.corrections > 500, "{nom} : {} corrections", v.corrections);
    assert!(
        v.iono_max_sigma < MAX_SIGMA && v.iono_chi2 < MAX_CHI2 && v.iono_rms_m < IONO_RMS_M,
        "{nom} : ionosphère"
    );
    assert!(
        v.nondisp_max_sigma < MAX_SIGMA
            && v.nondisp_chi2 < MAX_CHI2
            && v.nondisp_rms_m < NONDISP_RMS_M,
        "{nom} : non dispersif"
    );
    let (se, nl): (u64, u64) = b.core.links.iter().fold((0, 0), |a, l| {
        (a.0 + l.stats.sat_epochs, a.1 + l.stats.nl_sat_epochs)
    });
    assert!(
        nl as f64 >= part_min * se as f64,
        "{nom} : voie étroite maintenue sur {nl} satellites × époques sur {se}"
    );
    for l in &b.core.links {
        assert!(l.stats.first_nl_s.is_some(), "{nom} : liaison jamais fixée");
    }
}

/// Triangle de 30 km, journée calme : une heure à 30 s.
#[test]
fn triangle_30_km_journee_calme() {
    let cfg = reseau(&simnet::triangle(30.0), 3600.0, 30.0, 11);
    let run = simnet::simulate(&cfg);
    let b = passer(&cfg, &run, NetConfig::default(), |_, _, _| {});
    assert_eq!((b.core.links.len(), b.core.triangles.len()), (3, 1));
    accepter("triangle 30 km", &b, 0.5);
    let c = &b.core.closures[0];
    assert!(c.wl_checked > 500 && c.nl_checked > 500);
}

/// Maillage de 60 km (3 × 3 bases), journée calme : une heure à 30 s.
#[test]
fn maillage_60_km_journee_calme() {
    let cfg = reseau(&simnet::grid(3, 3, 60.0), 3600.0, 30.0, 12);
    let run = simnet::simulate(&cfg);
    let b = passer(&cfg, &run, NetConfig::default(), |_, _, _| {});
    assert_eq!(b.core.triangles.len(), 8);
    assert_eq!(b.core.links.len(), 16);
    accepter("maillage 60 km", &b, 0.4);
}

/// Maillage irrégulier avec des trous (pas de 50 km, bases déplacées, une sur cinq absente).
#[test]
fn maillage_a_trous() {
    let cfg = reseau(&simnet::sparse(4, 3, 50.0, 7), 3600.0, 30.0, 13);
    let run = simnet::simulate(&cfg);
    let b = passer(&cfg, &run, NetConfig::default(), |_, _, _| {});
    assert!(b.core.triangles.len() >= 6, "{}", b.core.triangles.len());
    accepter("maillage à trous", &b, 0.4);
}

/// Ionosphère agitée sur un maillage de 60 km : forte pente, une bosse de 4 TECU qui traverse le
/// réseau et une onde de 1 TECU ; l'ionosphère entre deux bases dépasse le décimètre.
#[test]
fn maillage_60_km_ionosphere_agitee() {
    let mut cfg = reseau(&simnet::grid(3, 2, 60.0), 3600.0, 30.0, 14);
    cfg.atmosphere.iono.vtec_tecu = 40.0;
    cfg.atmosphere.iono.grad_east = 3.0;
    cfg.atmosphere.iono.grad_north = -5.0;
    cfg.atmosphere.iono.bump = Some(IonoBump {
        amplitude_tecu: 4.0,
        east_km: -80.0,
        north_km: 0.0,
        radius_km: 30.0,
        speed_east_kmh: 120.0,
        speed_north_kmh: 0.0,
    });
    cfg.atmosphere.iono.wave = Some(IonoWave {
        amplitude_tecu: 1.0,
        wavelength_km: 200.0,
        period_s: 1800.0,
        azimuth_deg: 30.0,
    });
    let run = simnet::simulate(&cfg);
    let b = passer(&cfg, &run, NetConfig::default(), |_, _, _| {});
    accepter("ionosphère agitée", &b, 0.4);
    assert!(
        b.verite.iono_truth_rms_m > 0.10,
        "ionosphère trop calme pour l'essai"
    );
}

/// Troposphère contrastée sur un triangle de 30 km : humidité forte et en pente, pression en
/// pente, pentes en azimut.
#[test]
fn triangle_30_km_troposphere_contrastee() {
    let mut cfg = reseau(&simnet::triangle(30.0), 3600.0, 30.0, 15);
    cfg.atmosphere.tropo.zwd_m = 0.25;
    cfg.atmosphere.tropo.grad_east = 0.040;
    cfg.atmosphere.tropo.grad_north = -0.030;
    cfg.atmosphere.tropo.pressure_hpa = -12.0;
    cfg.atmosphere.tropo.pressure_east = 2.0;
    cfg.atmosphere.tropo.gradient_north_m = 0.002;
    cfg.atmosphere.tropo.gradient_east_m = -0.001;
    let run = simnet::simulate(&cfg);
    let b = passer(&cfg, &run, NetConfig::default(), |_, _, _| {});
    accepter("troposphère contrastée", &b, 0.4);
}

/// Sauts de cycle : un par récepteur toutes les cinq minutes. Ils coûtent des époques, jamais un
/// entier faux.
#[test]
fn sauts_de_cycle() {
    let mut cfg = reseau(&simnet::triangle(30.0), 3600.0, 30.0, 16);
    cfg.world.slip_every_s = Some(300.0);
    let run = simnet::simulate(&cfg);
    let b = passer(&cfg, &run, NetConfig::default(), |_, _, _| {});
    accepter("sauts de cycle", &b, 0.3);
    let sauts: u64 = b.core.links.iter().map(|l| l.stats.slips).sum();
    assert!(sauts >= 20, "{sauts} sauts vus");
}

/// Un saut d'un cycle sur les deux fréquences à la fois, que le récepteur ne signale pas : la
/// phase sans géométrie ne bouge que de 5 cm et la voie large pas du tout. Le filtre de voie
/// étroite le voit (10,7 cm d'un coup) et reprend le satellite.
#[test]
fn saut_d_un_cycle_non_signale() {
    let cfg = reseau(&simnet::triangle(30.0), 3600.0, 30.0, 17);
    let mut run = simnet::simulate(&cfg);
    let k0 = 70;
    let haut = run.receivers[1].truth[k0]
        .sats
        .iter()
        .max_by(|a, b| a.el.total_cmp(&b.el))
        .unwrap()
        .sat;
    for e in run.receivers[1].obs.iter_mut().skip(k0) {
        for s in e.sats.iter_mut().filter(|s| s.sat == haut) {
            for x in &mut s.signals {
                x.phase = x.phase.map(|p| p + 1.0);
            }
        }
    }
    // La vérité suit : l'ambiguïté vraie a changé d'un cycle.
    for e in run.receivers[1].truth.iter_mut().skip(k0) {
        for s in e.sats.iter_mut().filter(|s| s.sat == haut) {
            for a in &mut s.ambiguities {
                a.1 += 1;
            }
        }
    }
    let b = passer(&cfg, &run, NetConfig::default(), |_, _, _| {});
    accepter("saut non signalé", &b, 0.5);
    let sauts: u64 = b.core.links.iter().map(|l| l.stats.slips).sum();
    assert!(
        sauts >= 2,
        "le saut devait être vu sur les deux liaisons de la base"
    );
    // Le satellite a été repris et fixé de nouveau avant la fin.
    let (l, _) = b.core.link_between(0, 1).unwrap();
    assert!(b.fin.links[l].sats.iter().any(|s| s.sat == haut));
}

/// Une base muette cinq minutes : ses liaisons repartent de zéro, les autres continuent.
#[test]
fn base_muette() {
    let cfg = reseau(&simnet::grid(2, 2, 40.0), 3600.0, 30.0, 18);
    let mut run = simnet::simulate(&cfg);
    run.receivers[3].obs.drain(60..70);
    let b = passer(&cfg, &run, NetConfig::default(), |_, _, _| {});
    accepter("base muette", &b, 0.4);
    let muette = b.core.station("B004").unwrap();
    for l in &b.core.links {
        let touche = l.a == muette || l.b == muette;
        assert_eq!(l.stats.epochs, if touche { 111 } else { 121 });
    }
}

/// « Trop peu de satellites » : au départ d'un triangle, une constellation n'a d'abord qu'un ou
/// deux satellites fixés sur les trois côtés. Ils ne sont pas contrôlés (pas de majorité possible)
/// et sont comptés à part, par constellation. Le compte est refait hors du cœur, époque par
/// époque : tout satellite dont les trois côtés ont un entier est soit contrôlé, soit « trop peu ».
#[test]
fn groupe_de_moins_de_trois_satellites_compte_a_part() {
    let cfg = reseau(&simnet::triangle(30.0), 3600.0, 30.0, 11);
    let run = simnet::simulate(&cfg);
    // [étage][0 : trop peu, 1 : contrôlés], par constellation.
    let mut attendu: std::collections::BTreeMap<Sys, [[u64; 2]; 2]> = Default::default();
    let sats = run.nav.sats();
    let b = passer_avec(
        &cfg,
        &run,
        NetConfig::default(),
        stations(&cfg),
        |_, _, _| {},
        |core| {
            for sys in [Sys::Gps, Sys::Galileo] {
                for (i, stage) in [Stage::WideLane, Stage::NarrowLane].into_iter().enumerate() {
                    let n = sats
                        .iter()
                        .filter(|s| {
                            s.sys == sys && (0..3).all(|l| core.links[l].held(**s, stage).is_some())
                        })
                        .count() as u64;
                    attendu.entry(sys).or_default()[i][usize::from(n >= 3)] += n;
                }
            }
        },
    );
    let c = &b.core.closures[0];
    println!(
        "trop peu de satellites : {:?} ; attendu {attendu:?}",
        c.too_few
    );
    assert_eq!(b.non_fermes, 0);
    assert!(c.no_majority.is_empty());
    for (sys, a) in &attendu {
        let vu = c.too_few.get(sys).copied().unwrap_or_default();
        assert_eq!(vu, [a[0][0], a[1][0]], "{sys:?}");
    }
    let controles = |i: usize| attendu.values().map(|a| a[i][1]).sum::<u64>();
    assert_eq!((c.wl_checked, c.nl_checked), (controles(0), controles(1)));
    assert_eq!(
        c.too_few_total(Stage::WideLane),
        attendu.values().map(|a| a[0][0]).sum::<u64>()
    );
    assert!(
        c.too_few_total(Stage::WideLane) + c.too_few_total(Stage::NarrowLane) > 0,
        "aucun groupe de moins de trois satellites dans cet essai"
    );
}

/// Groupe « sans majorité » : dans un triangle, les entiers de voie étroite GPS d'une liaison sont
/// faussés chacun d'une valeur différente (comme le font trois côtés qui ne suivent pas le même
/// code L2, banc réel du 12/11/2026). Aucune somme n'est majoritaire : le groupe entier est mis
/// en doute, et il est compté à part, par constellation, ni dans les contrôlés ni dans les non
/// fermés.
#[test]
fn groupe_sans_majorite_compte_a_part() {
    let cfg = reseau(&simnet::triangle(30.0), 3600.0, 30.0, 19);
    let run = simnet::simulate(&cfg);
    let net = NetConfig {
        wl_monitor: false,
        ..NetConfig::default()
    };
    let mut injectes = 0usize;
    let mut vus: Vec<(usize, Sat, Stage)> = Vec::new();
    let b = passer(&cfg, &run, net, |k, core, prec| {
        for f in &prec.failures {
            vus.push((k - 1, f.sat, f.stage));
        }
        if k == 60 {
            let gps: Vec<Sat> = run
                .nav
                .sats()
                .into_iter()
                .filter(|s| {
                    s.sys == Sys::Gps
                        && (0..3).all(|l| core.links[l].held(*s, Stage::NarrowLane).is_some())
                })
                .collect();
            assert!(gps.len() >= 4, "{gps:?}");
            for (i, sat) in gps.iter().enumerate().skip(1) {
                assert!(core.inject_integer_error(0, *sat, Stage::NarrowLane, i as i64));
            }
            injectes = gps.len();
        }
        if k == 61 {
            assert!(
                !prec.failures.is_empty(),
                "le groupe douteux n'a pas été signalé"
            );
        }
    });
    resume("groupe sans majorité", &b);
    let c = &b.core.closures[0];
    let signales = vus
        .iter()
        .filter(|v| v.0 == 60 && v.1.sys == Sys::Gps && v.2 == Stage::NarrowLane)
        .count();
    println!(
        "sans majorité : {:?} ; injectés {injectes}, signalés {signales}",
        c.no_majority
    );
    assert!(signales >= 3 && signales <= injectes);
    assert_eq!(c.no_majority.get(&Sys::Gps), Some(&[0, signales as u64]));
    assert_eq!(c.no_majority.get(&Sys::Galileo), None);
    assert_eq!(c.no_majority_total(Stage::WideLane), 0);
    assert_eq!(c.no_majority_total(Stage::NarrowLane), signales as u64);
    // Ni non fermés, ni corrections fausses : le groupe a été repris, puis fixé de nouveau.
    assert_eq!((c.wl_failed, c.nl_failed), (0, 0));
    assert_eq!(vus.len(), signales, "{vus:?}");
    assert_eq!((b.verite.wl_wrong, b.verite.nl_wrong), (0, 0));
}

/// Un entier faux injecté dans une liaison : la fermeture du triangle le voit à l'époque même,
/// ses corrections ne sortent pas, et le satellite est repris puis fixé de nouveau, juste.
#[test]
fn entier_faux_injecte_vu_par_la_fermeture() {
    let cfg = reseau(&simnet::triangle(30.0), 3600.0, 30.0, 19);
    let run = simnet::simulate(&cfg);
    // Sans la surveillance de la voie large, pour que la fermeture soit seule à juger.
    let net = NetConfig {
        wl_monitor: false,
        ..NetConfig::default()
    };
    let mut injectes: Vec<(usize, Sat, Stage)> = Vec::new();
    let mut vus: Vec<(usize, Sat, Stage, i64)> = Vec::new();
    let mut large_avant: Vec<(usize, Sat)> = Vec::new();
    let b = passer(&cfg, &run, net, |k, core, prec| {
        for f in &prec.failures {
            vus.push((k - 1, f.sat, f.stage, f.misclosure));
        }
        // Voie étroite : un satellite fermé de la liaison 1, ni le plus haut ni le plus bas.
        if k == 60 {
            let mut c: Vec<_> = prec.links[1].sats.iter().filter(|s| s.closed).collect();
            c.sort_by(|a, b| a.el_deg.total_cmp(&b.el_deg));
            let sat = c[c.len() / 2].sat;
            assert!(core.inject_integer_error(1, sat, Stage::NarrowLane, 1));
            injectes.push((k, sat, Stage::NarrowLane));
        }
        // Voie large : un satellite dont la voie large vient d'être fixée sur une liaison (les
        // deux autres l'ont déjà) et qui n'y a pas encore de voie étroite. Plus tard, le filtre
        // de voie étroite verrait lui-même le changement (38 cm dans la phase sans ionosphère).
        let large: Vec<(usize, Sat)> = (0..3)
            .flat_map(|l| run.nav.sats().into_iter().map(move |s| (l, s)))
            .filter(|(l, s)| core.links[*l].integers(*s).0.is_some())
            .collect();
        let nouveau = large.iter().copied().find(|(l, s)| {
            !large_avant.contains(&(*l, *s))
                && core.links[*l].integers(*s).1.is_none()
                && (0..3).all(|x| core.links[x].integers(*s).0.is_some())
        });
        if let Some((l, sat)) = nouveau.filter(|_| k > 40 && injectes.len() == 1) {
            assert!(core.inject_integer_error(l, sat, Stage::WideLane, -1));
            injectes.push((k, sat, Stage::WideLane));
        }
        large_avant = large;
    });
    resume("entier faux injecté", &b);
    assert_eq!(injectes.len(), 2);
    for (k, sat, etage) in &injectes {
        assert!(
            vus.iter()
                .any(|v| v.0 == *k && v.1 == *sat && v.2 == *etage && v.3.abs() == 1),
            "entier faux de {sat} ({etage:?}) à l'époque {k} non vu : {vus:?}"
        );
    }
    // Le premier a été repris et fixé de nouveau, juste, avant la fin.
    let repris = injectes[0].1;
    assert!(b.fin.links[1]
        .sats
        .iter()
        .any(|s| s.sat == repris && s.closed));
    // Rien d'autre n'a été signalé, et aucune correction fausse n'est sortie.
    assert_eq!(vus.len(), 2, "{vus:?}");
    assert_eq!((b.verite.wl_wrong, b.verite.nl_wrong), (0, 0));
    let reprises: u64 = b.core.links.iter().map(|l| l.stats.closure_resets).sum();
    assert_eq!(
        reprises, 6,
        "un seul triangle : ses trois liaisons sont reprises, deux fois"
    );
    let c = &b.core.closures[0];
    assert_eq!((c.wl_failed, c.nl_failed), (1, 1));
}

/// Corrections par base rapportées à une base maîtresse, à travers le maillage : la somme des
/// liaisons d'un chemin est ce que la vérité met entre les deux bases, même à deux liaisons.
#[test]
fn corrections_par_base_depuis_une_base_maitresse() {
    let cfg = reseau(&simnet::grid(3, 2, 50.0), 2700.0, 30.0, 20);
    let run = simnet::simulate(&cfg);
    let b = passer(&cfg, &run, NetConfig::default(), |_, _, _| {});
    let truth = NetworkTruth::from_run(&cfg, &run);
    let k = run.receivers[0].truth.len() - 1;
    let maitre = 0;
    let bases = b.core.corrections_from(maitre, &b.fin, true);
    assert_eq!(bases.len(), 5, "toutes les bases sont atteintes");
    assert!(bases.iter().any(|x| x.hops == 2));
    let f1 = 1_575.42e6;
    let mut compares = 0;
    for base in &bases {
        let (tm, tb) = (
            &truth.receivers[maitre].epochs[k],
            &truth.receivers[base.station].epochs[k],
        );
        for sys in ['G', 'E'] {
            let g: Vec<_> = base.sats.iter().filter(|s| s.sat.letter() == sys).collect();
            let Some(r) = g.iter().max_by(|a, b| a.el_deg.total_cmp(&b.el_deg)) else {
                continue;
            };
            let vrai = |sat: Sat| {
                let id = sat.to_string();
                let (m, x) = (tm.sat(&id).unwrap(), tb.sat(&id).unwrap());
                (
                    x.iono_m(f1) - m.iono_m(f1),
                    x.tropo_m + x.orbit_m - m.tropo_m - m.orbit_m,
                )
            };
            let vr = vrai(r.sat);
            for s in g.iter().filter(|s| s.sat != r.sat) {
                let vs = vrai(s.sat);
                let d_iono = (s.iono_m - r.iono_m) - (vs.0 - vr.0);
                let d_nd =
                    (s.nondisp_m + s.tropo_model_m - r.nondisp_m - r.tropo_model_m) - (vs.1 - vr.1);
                let (si, sn) = (
                    s.sigma_iono_m.hypot(r.sigma_iono_m),
                    s.sigma_nondisp_m.hypot(r.sigma_nondisp_m),
                );
                assert!(
                    d_iono.abs() < MAX_SIGMA * si,
                    "{} {} : {d_iono}",
                    base.station,
                    s.sat
                );
                assert!(
                    d_nd.abs() < MAX_SIGMA * sn,
                    "{} {} : {d_nd}",
                    base.station,
                    s.sat
                );
                compares += 1;
            }
        }
    }
    assert!(compares > 40, "{compares} corrections comparées");
}

/// À 1 Hz, sur un triangle de 30 km : un quart d'heure. Les moyennes ne vont pas plus vite qu'à
/// 30 s (les erreurs de code sont tenues pour corrélées sur 30 s), mais rien ne se fixe faux.
#[test]
fn triangle_30_km_a_1_hz() {
    let cfg = reseau(&simnet::triangle(30.0), 900.0, 1.0, 21);
    let run = simnet::simulate(&cfg);
    let b = passer(&cfg, &run, NetConfig::default(), |_, _, _| {});
    accepter("triangle 30 km à 1 Hz", &b, 0.2);
}

/// Retire d'un récepteur simulé les signaux Galileo d'une bande (une base sans E5a, ou sans E5b).
fn sans_bande_galileo(run: &mut NetworkRun, nom: &str, bande: u8) {
    let Some(r) = run.receivers.iter_mut().find(|r| r.receiver.name == nom) else {
        panic!("{nom} absent du réseau");
    };
    for o in &mut r.obs {
        for s in o.sats.iter_mut().filter(|s| s.sat.sys == Sys::Galileo) {
            s.signals.retain(|x| x.sig.band != bande);
        }
    }
}

/// Stations avec les bandes de phase réellement enregistrées (ce que `gnss-net` lit dans
/// l'en-tête RINEX).
fn stations_et_bandes(cfg: &NetworkConfig, run: &NetworkRun) -> Vec<NetStation> {
    let mut v = stations(cfg);
    for st in &mut v {
        if let Some(r) = run.receiver(&st.name) {
            for o in &r.obs {
                for s in &o.sats {
                    for x in s.signals.iter().filter(|x| x.phase.is_some()) {
                        st.bands.entry(s.sat.sys).or_default().insert(x.sig.band);
                        st.phase_codes
                            .entry((s.sat.sys, x.sig.band))
                            .or_default()
                            .insert(x.sig.attr);
                    }
                }
            }
        }
    }
    v
}

/// Non-comparables recomptés hors du cœur : satellites Galileo dont les trois côtés d'un triangle
/// ont un entier à l'étage voulu, côtés formés de paires de fréquences différentes.
fn recompter(core: &NetCore, compte: &mut [u64; 2]) {
    for tri in &core.triangles {
        let paires: Vec<_> = tri
            .links
            .iter()
            .map(|(l, _)| core.links[*l].band_pair(Sys::Galileo))
            .collect();
        if paires.iter().all(|p| *p == paires[0]) {
            continue;
        }
        for (i, stage) in [Stage::WideLane, Stage::NarrowLane].into_iter().enumerate() {
            for sat in (1..=36).map(|prn| Sat::new(Sys::Galileo, prn)) {
                if tri
                    .links
                    .iter()
                    .all(|(l, _)| core.links[*l].held(sat, stage).is_some())
                {
                    compte[i] += 1;
                }
            }
        }
    }
}

/// Une base n'enregistre que E1 et E5b (pas E5a) : tout le réseau forme sa voie large Galileo sur
/// E1 + E5b. Avant, ses liaisons prenaient E1 + E5b et les autres E1 + E5a, et la fermeture
/// additionnait des entiers de longueurs d'onde différentes (réseau réel du RGP, 11/11/2026).
#[test]
fn une_base_sans_e5a() {
    let cfg = reseau(&simnet::grid(3, 3, 40.0), 3600.0, 30.0, 31);
    let mut run = simnet::simulate(&cfg);
    sans_bande_galileo(&mut run, "B005", 5);
    let bases = stations_et_bandes(&cfg, &run);
    let mut compte = [0u64; 2];
    let b = passer_avec(
        &cfg,
        &run,
        NetConfig::default(),
        bases,
        |_, _, _| {},
        |core| recompter(core, &mut compte),
    );
    assert_eq!(b.core.band_plan.get(&Sys::Galileo), Some(&(1, 7)));
    assert_eq!(b.core.band_plan.get(&Sys::Gps), Some(&(1, 2)));
    for l in &b.core.links {
        assert_eq!(l.band_pair(Sys::Galileo), Some((1, 7)), "{}", l.signals());
    }
    accepter("une base sans E5a", &b, 0.4);
    let incomparables: u64 = b
        .core
        .closures
        .iter()
        .map(|c| c.wl_incomparable + c.nl_incomparable)
        .sum();
    assert_eq!((incomparables, compte), (0, [0, 0]));
}

/// Pas de paire commune : une base sans E5a, une autre sans E5b. Chaque liaison prend la sienne ;
/// les triangles aux côtés différents sont « non comparables » : comptés à part, jamais additionnés,
/// donc aucune fausse non-fermeture. Le compte est vérifié hors du cœur.
#[test]
fn pas_de_paire_commune_triangles_non_comparables() {
    let cfg = reseau(&simnet::grid(3, 3, 40.0), 3600.0, 30.0, 32);
    let mut run = simnet::simulate(&cfg);
    sans_bande_galileo(&mut run, "B005", 5);
    sans_bande_galileo(&mut run, "B001", 7);
    let bases = stations_et_bandes(&cfg, &run);
    let mut compte = [0u64; 2];
    let b = passer_avec(
        &cfg,
        &run,
        NetConfig::default(),
        bases,
        |_, _, _| {},
        |core| recompter(core, &mut compte),
    );
    assert_eq!(b.core.band_plan.get(&Sys::Galileo), None);
    accepter("pas de paire commune", &b, 0.4);
    let (wl, nl): (u64, u64) = b.core.closures.iter().fold((0, 0), |a, c| {
        (a.0 + c.wl_incomparable, a.1 + c.nl_incomparable)
    });
    println!("non comparables : voie large {wl}, voie étroite {nl} ; recomptés {compte:?}");
    assert!(wl > 100 && nl > 100, "{wl} {nl}");
    assert_eq!([wl, nl], compte);
}

/// Ajoute à un récepteur simulé le signal GPS L2C (`L2X`) à côté de L2 P(Y) (`L2W`) : même
/// mesure, mais phase décalée d'un nombre entier de cycles propre à chaque satellite et à chaque
/// station, comme le font deux boucles de poursuite distinctes. `garder_l2w(prn)` : faux pour les
/// satellites que ce récepteur ne suit qu'en L2C.
fn avec_l2c(run: &mut NetworkRun, nom: &str, garder_l2w: impl Fn(u8) -> bool) {
    let Some(r) = run.receivers.iter_mut().find(|r| r.receiver.name == nom) else {
        panic!("{nom} absent du réseau");
    };
    let graine = nom.bytes().map(u64::from).sum::<u64>();
    for o in &mut r.obs {
        for s in o.sats.iter_mut().filter(|s| s.sat.sys == Sys::Gps) {
            let Some(w) = s
                .signals
                .iter()
                .find(|x| x.sig == Signal::new(2, 'W'))
                .cloned()
            else {
                continue;
            };
            let cycles = ((graine + 7 * u64::from(s.sat.prn)) % 11) as f64 - 5.0;
            let mut x = w;
            x.sig = Signal::new(2, 'X');
            x.phase = x.phase.map(|p| p + cycles);
            s.signals.push(x);
            if !garder_l2w(s.sat.prn) {
                s.signals.retain(|x| x.sig != Signal::new(2, 'W'));
            }
        }
    }
}

/// Réseau de neuf bases qui enregistrent toutes L2W et L2C ; B005 ne suit qu'en L2C un satellite
/// GPS sur trois (récepteur réglé « L2C de préférence », cas d'EXL2 sur le RGP).
fn reseau_l2_melange(graine: u64) -> (NetworkConfig, NetworkRun) {
    reseau_l2_melange_avec(graine, |prn| prn % 3 != 0)
}

/// Comme [`reseau_l2_melange`] ; `l2w_b005(prn)` : B005 suit ce satellite en L2W.
fn reseau_l2_melange_avec(
    graine: u64,
    l2w_b005: impl Fn(u8) -> bool,
) -> (NetworkConfig, NetworkRun) {
    let cfg = reseau(&simnet::grid(3, 3, 40.0), 3600.0, 30.0, graine);
    let mut run = simnet::simulate(&cfg);
    let noms: Vec<String> = run
        .receivers
        .iter()
        .map(|r| r.receiver.name.clone())
        .collect();
    for nom in &noms {
        avec_l2c(&mut run, nom, |prn| nom != "B005" || l2w_b005(prn));
    }
    (cfg, run)
}

/// Sommes « sans majorité » et « non comparables » du réseau : (voie large, voie étroite).
fn hors_controle(core: &NetCore) -> ([u64; 2], [u64; 2]) {
    core.closures.iter().fold(([0; 2], [0; 2]), |(m, i), c| {
        (
            [
                m[0] + c.no_majority_total(Stage::WideLane),
                m[1] + c.no_majority_total(Stage::NarrowLane),
            ],
            [i[0] + c.wl_incomparable, i[1] + c.nl_incomparable],
        )
    })
}

/// Un seul code GPS L2 pour tout le réseau : toutes les bases déclarent L2W, le réseau prend L2W
/// partout, y compris sur les liaisons de B005 où L2C couvre plus de satellites. Tous les
/// triangles ferment, rien n'est « sans majorité » ni « non comparable ».
#[test]
fn un_seul_code_l2_par_reseau() {
    let (cfg, run) = reseau_l2_melange(41);
    let bases = stations_et_bandes(&cfg, &run);
    let b = passer_avec(
        &cfg,
        &run,
        NetConfig::default(),
        bases,
        |_, _, _| {},
        |_| {},
    );
    assert_eq!(b.core.l2_plan, Some(L2Code::Py));
    for l in &b.core.links {
        let s = l.signals();
        assert!(s.contains("G 1C+2W") && !s.contains("2X"), "{s}");
    }
    accepter("un seul code L2", &b, 0.4);
    assert_eq!(hors_controle(&b.core), ([0, 0], [0, 0]));
}

/// Les mêmes mesures, codes des stations inconnus (pas de plan) : chaque liaison prend le code vu
/// sur le plus de satellites, L2C autour de B005, L2W ailleurs. Dans les triangles de B005, ses
/// voisines entrent par L2C d'un côté et par L2W de l'autre : leurs sommes n'ont pas de sens.
/// Elles sont « non comparables », comptées à part, et ne déclenchent ni non-fermeture, ni groupe
/// sans majorité, ni reprise.
#[test]
fn codes_l2_inconnus_triangles_non_comparables() {
    let (cfg, run) = reseau_l2_melange(41);
    let b = passer(&cfg, &run, NetConfig::default(), |_, _, _| {});
    resume("codes L2 inconnus", &b);
    assert_eq!(b.core.l2_plan, None);
    let b005 = b.core.station("B005").unwrap();
    let (mut l2c, mut l2w) = (0, 0);
    for l in &b.core.links {
        let s = l.signals();
        if l.a == b005 || l.b == b005 {
            assert!(s.contains("G 1C+2X"), "{s}");
            l2c += 1;
        } else {
            assert!(s.contains("G 1C+2W"), "{s}");
            l2w += 1;
        }
    }
    assert!(l2c >= 4 && l2w >= 4, "{l2c} {l2w}");
    let (sans_majorite, non_comparables) = hors_controle(&b.core);
    println!("non comparables : {non_comparables:?} ; sans majorité : {sans_majorite:?}");
    assert!(non_comparables[0] > 100 && non_comparables[1] > 100);
    assert_eq!(sans_majorite, [0, 0]);
    assert_eq!(b.non_fermes, 0);
    let reprises: u64 = b.core.links.iter().map(|l| l.stats.closure_resets).sum();
    assert_eq!(reprises, 0);
    assert_eq!((b.verite.wl_wrong, b.verite.nl_wrong), (0, 0));
}

/// Pas de code commun : B005 n'enregistre que L2C, les autres que L2W. Pas de plan ; les liaisons
/// de B005 combinent L2C et L2W, mais chaque base entre dans tous ses côtés par le même signal :
/// les triangles restent comparables et ferment.
#[test]
fn pas_de_code_l2_commun() {
    let cfg = reseau(&simnet::grid(3, 3, 40.0), 3600.0, 30.0, 42);
    let mut run = simnet::simulate(&cfg);
    avec_l2c(&mut run, "B005", |_| false);
    let bases = stations_et_bandes(&cfg, &run);
    let b = passer_avec(
        &cfg,
        &run,
        NetConfig::default(),
        bases,
        |_, _, _| {},
        |_| {},
    );
    resume("pas de code L2 commun", &b);
    assert_eq!(b.core.l2_plan, None);
    let b005 = b.core.station("B005").unwrap();
    for l in b.core.links.iter().filter(|l| l.a == b005 || l.b == b005) {
        let s = l.signals();
        assert!(s.contains("2X") && s.contains("2W"), "{s}");
    }
    let (sans_majorite, non_comparables) = hors_controle(&b.core);
    assert_eq!((sans_majorite, non_comparables), ([0, 0], [0, 0]));
    assert_eq!(b.non_fermes, 0);
    let controles: u64 = b.core.closures.iter().map(|c| c.wl_checked).sum();
    assert!(controles > 5000, "{controles}");
    assert_eq!((b.verite.wl_wrong, b.verite.nl_wrong), (0, 0));
}

/// Choix du code : L2W si toutes les bases l'ont et qu'aucun récepteur n'y est douteux, sinon
/// L2C si toutes l'ont, sinon aucun ; codes inconnus ou GPS hors L1 + L2 : aucun.
#[test]
fn plan_du_code_l2() {
    use gnss_engine::netrtk::l2_plan;
    let base = |nom: &str, codes: &str, recepteur: &str| {
        let mut s = NetStation::new(nom, [4.6e6, 1.0e5, 4.4e6]);
        s.receiver = recepteur.to_string();
        for a in codes.chars() {
            s.phase_codes.entry((Sys::Gps, 2)).or_default().insert(a);
            s.phase_codes.entry((Sys::Gps, 1)).or_default().insert('C');
        }
        s
    };
    let l1l2 = [(Sys::Gps, (1, 2))].into_iter().collect();
    let plan = |v: &[NetStation]| l2_plan(v, &l1l2);
    let (w, wx, x) = (base("A", "W", ""), base("B", "WX", ""), base("C", "X", ""));
    assert_eq!(plan(&[w.clone(), wx.clone()]), Some(L2Code::Py));
    assert_eq!(plan(&[wx.clone(), x.clone()]), Some(L2Code::Civil));
    assert_eq!(plan(&[wx.clone(), base("D", "L", "")]), Some(L2Code::Civil));
    assert_eq!(plan(&[w.clone(), x.clone()]), None);
    // UM980 : L2 P(Y) douteux, le réseau passe à L2C si tout le monde l'a.
    let um = base("U", "WX", "UNICORE UM980");
    assert_eq!(plan(&[wx.clone(), um.clone()]), Some(L2Code::Civil));
    assert_eq!(plan(&[w.clone(), um]), None);
    // Codes inconnus (flux sans en-tête) : supposés tout avoir ; tous inconnus : pas de plan.
    assert_eq!(plan(&[wx.clone(), base("I", "", "")]), Some(L2Code::Py));
    assert_eq!(plan(&[base("I", "", ""), base("J", "", "")]), None);
    // GPS sur L1 + L5 : pas de L2 dans le réseau.
    let l1l5 = [(Sys::Gps, (1, 5))].into_iter().collect();
    assert_eq!(l2_plan(&[w.clone(), wx.clone()], &l1l5), None);

    // Version fine : une base qui suit l'autre code sur 1,5 fois plus de satellites le prend.
    use gnss_engine::netrtk::l2_station_plan;
    let suivi = |mut s: NetStation, py: u64, civil: u64| {
        s.l2_tracked = Some(L2Tracked { l1: 100, py, civil });
        s
    };
    let (pleine, exl2) = (suivi(wx.clone(), 98, 86), suivi(wx.clone(), 35, 86));
    let (py, civil) = (Some(L2Code::Py), Some(L2Code::Civil));
    let reseau = [pleine.clone(), exl2.clone(), suivi(w.clone(), 99, 0)];
    assert_eq!(l2_station_plan(&reseau, &l1l2, false), vec![py; 3]);
    assert_eq!(l2_station_plan(&reseau, &l1l2, true), vec![py, civil, py]);
    // Écart trop faible (97 % contre 99 %, 60 % contre 89 %) : le code du réseau. De même une
    // base non mesurée, ou aux codes inconnus.
    let v = [
        suivi(wx.clone(), 97, 99),
        suivi(wx.clone(), 60, 89),
        wx.clone(),
    ];
    assert_eq!(l2_station_plan(&v, &l1l2, true), vec![py; 3]);
    let v = [pleine.clone(), suivi(base("I", "", ""), 0, 90)];
    assert_eq!(l2_station_plan(&v, &l1l2, true), vec![py; 2]);
    // UM980 : jamais L2W, même s'il le suit partout ; le réseau est en L2C et les autres y
    // restent (L2W n'y est pas suivi sur 1,5 fois plus de satellites).
    let um = suivi(base("U", "WX", "UNICORE UM980"), 100, 80);
    assert_eq!(
        l2_station_plan(&[um, pleine.clone()], &l1l2, true),
        vec![civil; 2]
    );
    // Pas de code commun (règle simple : aucun plan) : la version fine donne à chacune le sien.
    let v = [suivi(w, 99, 0), suivi(x, 0, 86)];
    assert_eq!(l2_station_plan(&v, &l1l2, false), vec![None; 2]);
    assert_eq!(l2_station_plan(&v, &l1l2, true), vec![py, civil]);
    // GPS sur L1 + L5 : rien.
    assert_eq!(l2_station_plan(&[pleine, exl2], &l1l5, true), vec![None; 2]);
}

/// Mesure, comme `gnss-net`, ce que chaque base simulée suit réellement en GPS L2.
fn stations_bandes_et_suivi(cfg: &NetworkConfig, run: &NetworkRun) -> Vec<NetStation> {
    let mut bases = stations_et_bandes(cfg, run);
    for st in &mut bases {
        let mut t = L2Tracked::default();
        if let Some(r) = run.receiver(&st.name) {
            for o in &r.obs {
                t.add(o);
            }
        }
        st.l2_tracked = Some(t);
    }
    bases
}

/// Version fine sur le réseau simulé : toutes les bases enregistrent L2W et L2C, B005 ne suit
/// en L2W qu'un satellite GPS sur trois (cas d'EXL2 sur le RGP). B005 prend L2C sur toutes ses
/// liaisons, les autres gardent L2W ; les liaisons de B005 combinent les deux codes. Tout ferme,
/// rien n'est « sans majorité » ni « non comparable », aucun entier faux, et la fermeture
/// contrôle plus de satellites qu'avec la règle simple (L2W partout).
#[test]
fn code_l2_par_base_d_apres_les_satellites_suivis() {
    let (cfg, run) = reseau_l2_melange_avec(41, |prn| prn % 3 == 0);
    let bases = stations_bandes_et_suivi(&cfg, &run);
    let Some(t) = bases
        .iter()
        .find(|s| s.name == "B005")
        .and_then(|s| s.l2_tracked)
    else {
        panic!("B005 non mesurée");
    };
    assert!(t.py * 2 < t.l1 && t.civil * 2 >= t.py * 3, "{t:?}");
    let controles = |b: &Bilan| b.core.closures.iter().map(|c| c.wl_checked).sum::<u64>();
    let regle_simple = NetConfig {
        l2_by_tracking: false,
        ..NetConfig::default()
    };
    let simple = passer_avec(
        &cfg,
        &run,
        regle_simple,
        bases.clone(),
        |_, _, _| {},
        |_| {},
    );
    let b = passer_avec(
        &cfg,
        &run,
        NetConfig::default(),
        bases,
        |_, _, _| {},
        |_| {},
    );
    resume("code L2 par base", &b);
    let b005 = b.core.station("B005");
    assert_eq!(simple.core.l2_stations, vec![Some(L2Code::Py); 9]);
    assert_eq!(b.core.l2_plan, Some(L2Code::Py));
    for (k, c) in b.core.l2_stations.iter().enumerate() {
        let attendu = if Some(k) == b005 {
            L2Code::Civil
        } else {
            L2Code::Py
        };
        assert_eq!(*c, Some(attendu), "base {k}");
    }
    let mut melangees = 0;
    for l in &b.core.links {
        for st in [l.a, l.b] {
            let Some(sig) = l.station_signals(Sys::Gps, st) else {
                panic!("liaison sans signaux GPS : {}", l.signals());
            };
            let attendu = if Some(st) == b005 { 'X' } else { 'W' };
            assert_eq!(sig[1].attr, attendu, "{}", l.signals());
        }
        melangees += usize::from(Some(l.a) == b005 || Some(l.b) == b005);
    }
    assert!(melangees >= 4, "{melangees} liaison(s) sur B005");
    accepter("code L2 par base", &b, 0.4);
    assert_eq!(hors_controle(&b.core), ([0, 0], [0, 0]));
    println!(
        "contrôles de voie large : règle simple {}, version fine {}",
        controles(&simple),
        controles(&b)
    );
    assert!(controles(&b) > controles(&simple));
}

/// Version fine sans code commun : B005 n'a que L2C, les autres que L2W. Chaque base a son code,
/// les liaisons de B005 combinent les deux ; tout reste comparable et ferme.
#[test]
fn code_l2_par_base_sans_code_commun() {
    let cfg = reseau(&simnet::grid(3, 3, 40.0), 3600.0, 30.0, 43);
    let mut run = simnet::simulate(&cfg);
    avec_l2c(&mut run, "B005", |_| false);
    let bases = stations_bandes_et_suivi(&cfg, &run);
    let b = passer_avec(
        &cfg,
        &run,
        NetConfig::default(),
        bases,
        |_, _, _| {},
        |_| {},
    );
    assert_eq!(b.core.l2_plan, None);
    let civils = b
        .core
        .l2_stations
        .iter()
        .filter(|c| **c == Some(L2Code::Civil))
        .count();
    assert_eq!(civils, 1);
    accepter("code L2 par base, sans code commun", &b, 0.4);
    assert_eq!(hors_controle(&b.core), ([0, 0], [0, 0]));
}

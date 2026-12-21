//! Galileo avec les seules éphémérides radiodiffusées, sur de vraies données publiques.
//!
//! `data/galileo-brdc-extrait.rnx` : 38 enregistrements Galileo (I/NAV et F/NAV, du 25/10/2026
//! 23:50 au 26/10 00:10) du fichier de diffusion BKG `BRDC00WRD_S_20262990000_01D_MN`, pour les
//! satellites suivis à Toulouse (huit sur neuf : E30 n'a pas d'enregistrement dans ce créneau).
//! `data/tlsg-galileo-extrait.rnx` : les quatre premières époques de TLSG ce jour-là (EUREF),
//! lignes Galileo seules.
//!
//! Le défaut d'origine : le magasin ne gardait que douze éphémérides par satellite et par message,
//! soit deux heures en Galileo (une toutes les dix minutes). D'un fichier du jour, il ne restait
//! que la fin : aucun satellite Galileo utilisable avant 20 h.

use gnss_engine::{
    eph::{EphSource, Ephemeris, KeplerEph, NavStore, RETENTION_FLUX_S},
    products::{parse_rinex_nav, parse_rinex_obs},
    sat::{Sat, Sys},
    spp,
    stream::Feeder,
    time::Epoch,
};

const NAV: &str = include_str!("data/galileo-brdc-extrait.rnx");
const OBS: &str = include_str!("data/tlsg-galileo-extrait.rnx");

/// 26/10/2026 00:00:00 en temps GPS : semaine 2442, lundi.
const SEMAINE: i64 = 2442;
const MINUIT: f64 = 86_400.0;

fn magasin() -> NavStore {
    let mut nav = NavStore::new();
    assert_eq!(parse_rinex_nav(NAV, &mut nav).unwrap(), 38);
    nav
}

fn kepler(e: &Ephemeris) -> &KeplerEph {
    match e {
        Ephemeris::Kepler(k) => k,
        Ephemeris::Glonass(_) => panic!("éphéméride képlérienne attendue"),
    }
}

#[test]
fn inav_et_fnav_distingues() {
    let nav = magasin();
    assert_eq!(nav.sats().len(), 8);
    let e15 = Sat::new(Sys::Galileo, 15);
    let e13 = Sat::new(Sys::Galileo, 13);
    let n = |src| nav.all(e13).filter(|e| e.source() == src).count();
    assert_eq!(n(EphSource::GalInav), 3, "sources 517 : I/NAV E1-B/E5b");
    assert_eq!(n(EphSource::GalFnav), 3, "sources 258 : F/NAV E5a");
    // Semaine en numérotation GPS (2442), pas en GST (1418) : toe à minuit pile.
    let e = nav
        .select(e15, Epoch::from_gps(SEMAINE, MINUIT + 60.0))
        .unwrap();
    assert_eq!(e.source(), EphSource::GalInav);
    assert_eq!(e.iode(), 17);
    assert_eq!(e.toe(), Epoch::from_gps(SEMAINE, MINUIT));
    assert!(e.healthy());
    // BGD E1/E5a et E1/E5b tous deux lus en I/NAV.
    assert!(kepler(e).tgd.iter().all(|b| *b != 0.0));
}

/// Positions ECEF (m) à 00:01:00 calculées hors du moteur, par un script Python qui applique le
/// tableau 58 de l'OS-SIS-ICD Galileo aux mêmes enregistrements (I/NAV, IODnav 17).
#[test]
fn positions_contre_calcul_independant() {
    let nav = magasin();
    let t = Epoch::from_gps(SEMAINE, MINUIT + 60.0);
    for (prn, attendu) in [
        (27, [27098111.3737, -5736052.8381, 10459329.0056]),
        (32, [17557882.4984, 22372193.7150, -8220766.2130]),
        (15, [16466267.8677, 3676906.3837, 24333640.7383]),
    ] {
        let e = nav.select(Sat::new(Sys::Galileo, prn), t).unwrap();
        assert_eq!(e.iode(), 17);
        let (pos, _) = kepler(e).position(t);
        for k in 0..3 {
            assert!(
                (pos[k] - attendu[k]).abs() < 1e-3,
                "E{prn} axe {k} : {} contre {}",
                pos[k],
                attendu[k]
            );
        }
    }
}

/// La vérification qui ne dépend d'aucune formule : la position de TLSG tirée des pseudo-distances
/// Galileo réelles retombe sur les coordonnées connues de la station.
#[test]
fn position_autonome_tlsg_en_galileo_seul() {
    let nav = magasin();
    let obs = parse_rinex_obs(OBS).unwrap();
    let connue = obs.header.approx_xyz.unwrap();
    assert_eq!(obs.epochs.len(), 4);
    for e in &obs.epochs {
        assert!(e.sats.iter().all(|s| s.sat.sys == Sys::Galileo));
        let sol = spp::solve(e, &nav, None).expect("position Galileo seul");
        assert!(sol.iono_free);
        assert!(sol.n_sats >= 5, "{} satellites", sol.n_sats);
        let ecart = (0..3)
            .map(|k| (sol.pos[k] - connue[k]).powi(2))
            .sum::<f64>()
            .sqrt();
        assert!(ecart < 10.0, "écart {ecart:.2} m, rms {:.2} m", sol.rms_m);
    }
}

fn jour(nav: &mut NavStore, modele: &KeplerEph, n: u32) {
    for k in 0..n {
        let mut e = modele.clone();
        e.toe = modele.toe.add_secs(600.0 * k as f64);
        e.toc = e.toe;
        e.iode = (modele.iode + k) % 1024;
        nav.insert(Ephemeris::Kepler(e));
    }
}

fn modele_e15() -> (Sat, Epoch, KeplerEph) {
    let e15 = Sat::new(Sys::Galileo, 15);
    let t = Epoch::from_gps(SEMAINE, MINUIT + 60.0);
    let modele = kepler(magasin().select(e15, t).unwrap()).clone();
    (e15, t, modele)
}

/// Le défaut lui-même : un jour entier d'éphémérides à dix minutes, lu d'un fichier de diffusion
/// ou d'un enregistrement rejoué, doit laisser utilisable le début du jour.
#[test]
fn un_jour_galileo_rejoue_garde_le_debut() {
    let (e15, t, modele) = modele_e15();
    // Rejeu d'un enregistrement RTCM (`post --rtcm`, `ppk`, archives).
    let mut nav = Feeder::replay().nav;
    jour(&mut nav, &modele, 3 * 144);
    assert_eq!(nav.len(), 3 * 144);
    let e = nav.select(e15, t).expect("éphéméride du début du jour");
    assert_eq!((e.iode(), e.toe()), (17, modele.toe));
    // Lecture d'un fichier, même dans un magasin créé pour un flux.
    let mut nav = NavStore::new();
    parse_rinex_nav(NAV, &mut nav).unwrap();
    jour(&mut nav, &modele, 3 * 144);
    assert_eq!(nav.select(e15, t).unwrap().iode(), 17);
    // Réunir un rejeu dans un magasin neuf ne le tronque pas.
    let mut reuni = NavStore::new();
    reuni.merge(&nav);
    assert_eq!(reuni.len(), nav.len());
}

/// Flux temps réel : la mémoire ne croît pas au-delà de la fenêtre, si longtemps que dure le
/// flux, et les éphémérides récentes restent utilisables.
#[test]
fn flux_temps_reel_memoire_bornee() {
    let (e15, _, modele) = modele_e15();
    let fenetre = (RETENTION_FLUX_S / 600.0) as usize + 1;
    let mut nav = Feeder::new().nav;
    assert_eq!(nav.retention_s, RETENTION_FLUX_S);
    let mut max = 0;
    for k in 0..30 * 144u32 {
        let mut e = modele.clone();
        e.toe = modele.toe.add_secs(600.0 * k as f64);
        e.toc = e.toe;
        e.iode = k % 1024;
        nav.insert(Ephemeris::Kepler(e.clone()));
        max = max.max(nav.len());
        // L'éphéméride qui vient d'arriver sert tout de suite, et celle d'il y a 3 h encore.
        assert_eq!(nav.select(e15, e.toe).unwrap().toe(), e.toe);
        if k >= 18 {
            let avant = e.toe.add_secs(-10_800.0);
            assert_eq!(nav.select(e15, avant).unwrap().toe(), avant);
        }
    }
    assert_eq!(max, fenetre, "30 jours de flux : {max} jeux au plus");
    assert_eq!(nav.len(), fenetre);
    // Cadence lente (GPS, 2 h) : douze jeux gardés, comme avant.
    let mut nav = NavStore::new();
    for k in 0..100u32 {
        let mut e = modele.clone();
        e.toe = modele.toe.add_secs(7200.0 * k as f64);
        e.iode = k;
        nav.insert(Ephemeris::Kepler(e));
    }
    assert_eq!(nav.len(), 12);
}

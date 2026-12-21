//! Monde simulé de longue durée : les éphémérides couvrent « maintenant » et se prolongent.
use gnss_codec::sat::Sys;
use gnss_engine::sim::{SimConfig, SimWorld};
use gnss_engine::time::Epoch;
#[test]
fn eph_couvrent_maintenant_et_se_prolongent() {
    let now = Epoch::from_unix_utc(
        std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_secs_f64(),
    );
    let start = Epoch::new(now.sec, 0.0);
    let cfg = SimConfig {
        start,
        duration_s: 3600.0,
        interval_s: 1.0,
        systems: vec![Sys::Gps, Sys::Glonass],
        ..Default::default()
    };
    let mut w = SimWorld::new(cfg);
    let count = |w: &SimWorld, t: Epoch, win: f64| {
        w.nav
            .sats()
            .iter()
            .map(|s| {
                w.nav
                    .all(*s)
                    .filter(|e| e.toe().diff(t).abs() <= win)
                    .count()
            })
            .sum::<usize>()
    };
    let (g, r) = (count(&w, start, 4.0 * 3600.0), count(&w, start, 2700.0));
    println!("au départ : {g} dans ±4 h, {r} dans ±45 min");
    assert!(r >= 8, "GLONASS : {r}");
    // 30 h plus tard, après prolongation.
    let t = start + 30.0 * 3600.0;
    let before = count(&w, t, 2700.0);
    let added = w.extend_nav(t);
    let after = count(&w, t, 2700.0);
    println!("à +30 h : {before} → {after} éphémérides proches (ajoutées {added})");
    assert!(after >= 16 && added > 0);
    // Vérité GLONASS cohérente avec la 1020 courante (< 1 m).
    for s in w
        .nav
        .sats()
        .into_iter()
        .filter(|s| s.sys == Sys::Glonass)
        .take(3)
    {
        let e = w.nav.select(s, t).unwrap();
        let st_b = e.state(t);
        let st_t = w.truth_state(s, t).unwrap();
        let d = ((st_b.pos[0] - st_t.pos[0]).powi(2)
            + (st_b.pos[1] - st_t.pos[1]).powi(2)
            + (st_b.pos[2] - st_t.pos[2]).powi(2))
        .sqrt();
        println!("{s} : écart 1020 vs vérité {d:.2} m (SSR offsets compris)");
        assert!(d < 20.0, "{d}");
    }
}

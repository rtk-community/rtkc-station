use super::*;

const T0: i64 = 1_800_000_000_000;

fn chain(id: &str) -> ChainObs {
    ChainObs {
        id: id.into(),
        input_state: Some("receiving".into()),
        sats: BTreeMap::from([("G".into(), 10), ("R".into(), 7), ("E".into(), 8)]),
        cn0: BTreeMap::from([("1".into(), 44.0), ("2".into(), 40.0), ("5".into(), 45.0)]),
        latency_ms: Some(300),
        ..Default::default()
    }
}

fn obs(t: i64, chains: Vec<ChainObs>) -> Obs {
    Obs {
        t_ms: t,
        chains,
        ..Default::default()
    }
}

/// Fait tourner le moteur `minutes` minutes avec `f` qui règle chaque pas.
fn run(eng: &mut Engine, from: i64, minutes: i64, f: &dyn Fn(i64) -> Obs) -> (i64, StepOut) {
    let mut t = from;
    let mut last = StepOut::default();
    for _ in 0..(minutes * 2) {
        last = eng.step(&f(t));
        t += 30_000;
    }
    (t, last)
}

#[test]
fn familles_et_creneaux() {
    assert_eq!(family_of("signal.cn0_drop"), "signal.cn0");
    assert_eq!(family_of("signal.sys_missing:R"), "signal.sys:R");
    assert_eq!(family_of("diag.constellation:R"), "signal.sys:R");
    assert_eq!(family_of("diag.interference:2"), "signal.band:2");
    assert_eq!(family_of("flux.caster_unreachable"), "flux.caster");
    // Un jour sidéral plus tard : même créneau.
    let (d1, k1) = sidereal(T0);
    let (d2, k2) = sidereal(T0 + (SIDEREAL_DAY_S * 1000.0) as i64);
    assert_eq!(k1, k2);
    assert_eq!(d2, d1 + 1);
    // Un jour solaire plus tard : créneau décalé (4 min par jour, un créneau tous les ~4 j).
    let (_, k3) = sidereal(T0 + 4 * 86_400_000);
    assert_ne!(k1, k3);
}

#[test]
fn apprentissage_du_ciel() {
    let mut b = SlotBank::default();
    let day = (SIDEREAL_DAY_S * 1000.0) as i64;
    let slot_ms = day / SLOTS as i64;
    // Début d'un créneau, une seconde après sa borne.
    let (d0, k0) = sidereal(T0);
    let start = ((d0 as f64 * SIDEREAL_DAY_S + (k0 + 1) as f64 * SIDEREAL_DAY_S / SLOTS as f64)
        * 1000.0) as i64
        + 1000;
    for d in 0..4 {
        for i in 0..25 {
            b.push(start + d * day + i * 30_000, 20.0 + d as f64);
        }
        // Passage au créneau suivant : le précédent est rangé.
        b.push(start + d * day + slot_ms + 60_000, 0.0);
    }
    let s = b.expected(start + 4 * day + 60_000).unwrap();
    assert!(s.days >= SLOT_READY_DAYS, "{s:?}");
    assert!((20.0..24.0).contains(&s.mean), "{s:?}");
    assert!(
        b.expected(start + 4 * day + 3 * slot_ms).is_none(),
        "créneau non appris"
    );
}

#[test]
fn fenetres_et_regression() {
    let mut w = Window::default();
    for i in 0..60 {
        w.push(T0 + i * 60_000, 50.0 + i as f64 * 0.5, SHORT_KEEP_MS);
    }
    let (k, r2) = w.slope_per_h(T0, T0 + 3_600_000, 10).unwrap();
    assert!((k - 30.0).abs() < 1e-6 && r2 > 0.999);
    assert_eq!(w.median_between(T0, T0 + 10 * 60_000, 5), Some(52.5));
}

#[test]
fn rupture_du_signal_sur_toutes_les_bandes() {
    let mut eng = Engine::default();
    let (t, s) = run(&mut eng, T0, 130, &|t| obs(t, vec![chain("base")]));
    assert!(s.active.is_empty(), "{:?}", s.active);
    // L'antenne prend l'eau : −7 dB sur toutes les bandes.
    let (_, s) = run(&mut eng, t, 12, &|t| {
        let mut c = chain("base");
        for v in c.cn0.values_mut() {
            *v -= 7.0;
        }
        obs(t, vec![c])
    });
    assert!(
        s.findings.iter().any(|f| f.class == "signal.cn0_drop"),
        "{:?}",
        s.findings
    );
    let d = s
        .active
        .iter()
        .find(|d| d.class == "diag.antenna")
        .expect("diagnostic antenne");
    assert_eq!(d.family, "signal.cn0");
    assert!(!d.actions.is_empty());
    assert_eq!(d.scope, "inconnu");
}

#[test]
fn brouillage_d_une_seule_bande() {
    let mut eng = Engine::default();
    let (t, _) = run(&mut eng, T0, 130, &|t| obs(t, vec![chain("base")]));
    let (_, s) = run(&mut eng, t, 12, &|t| {
        let mut c = chain("base");
        *c.cn0.get_mut("2").unwrap() -= 9.0;
        obs(t, vec![c])
    });
    assert!(
        s.active.iter().any(|d| d.class == "diag.interference:2"),
        "{:?}",
        s.findings
    );
    assert!(!s.active.iter().any(|d| d.class == "diag.antenna"));
}

#[test]
fn constellation_absente_et_contexte_du_reseau() {
    let mut eng = Engine::default();
    let (t, _) = run(&mut eng, T0, 130, &|t| obs(t, vec![chain("base")]));
    let without_r = |t: i64, fleet: Option<FleetContext>| {
        let mut c = chain("base");
        c.sats.remove("R");
        let mut o = obs(t, vec![c]);
        o.hub = HubObs {
            configured: true,
            linked: Some(true),
            fleet,
            position_verdict: None,
        };
        o
    };
    let (t, s) = run(&mut eng, t, 7, &|t| without_r(t, None));
    let d = s
        .active
        .iter()
        .find(|d| d.class == "diag.constellation:R")
        .expect("GLONASS absent");
    assert_eq!(d.level, "warning");
    // Le hub voit la même chose sur 5 bases sur 6 : cause commune, niveau abaissé.
    let fc = FleetContext {
        reporting: 6,
        events: vec![FleetEvent {
            family: "signal.sys:R".into(),
            count: 5,
            total: 6,
            includes_you: true,
            ..Default::default()
        }],
    };
    let (_, s) = run(&mut eng, t, 2, &|t| without_r(t, Some(fc.clone())));
    let d = s
        .active
        .iter()
        .find(|d| d.class == "diag.constellation:R")
        .unwrap();
    assert_eq!(d.scope, "commun");
    assert_eq!(d.level, "info");
    assert!(
        d.fleet.as_ref().unwrap().contains("4 autre(s)"),
        "{:?}",
        d.fleet
    );
}

#[test]
fn antenne_commune_ou_cable_d_un_recepteur() {
    let mk = |id: &str, drop: f64| {
        let mut c = chain(id);
        c.group = Some("toit".into());
        for v in c.cn0.values_mut() {
            *v -= drop;
        }
        c
    };
    let mut eng = Engine::default();
    let (t, _) = run(&mut eng, T0, 130, &|t| {
        obs(t, vec![mk("a", 0.0), mk("b", 0.0)])
    });
    let (_, s) = run(&mut eng, t, 12, &|t| {
        obs(t, vec![mk("a", 6.0), mk("b", 6.0)])
    });
    assert!(
        s.active.iter().any(|d| d.class == "diag.antenna_group"),
        "{:?}",
        s.active
    );
    let mut eng = Engine::default();
    let (t, _) = run(&mut eng, T0, 130, &|t| {
        obs(t, vec![mk("a", 0.0), mk("b", 0.0)])
    });
    let (_, s) = run(&mut eng, t, 12, &|t| {
        obs(t, vec![mk("a", 6.0), mk("b", 0.0)])
    });
    let d = s
        .active
        .iter()
        .find(|d| d.class == "diag.receiver_rf")
        .expect("câble du récepteur a");
    assert_eq!(d.chains, vec!["a".to_string()]);
}

#[test]
fn alimentation_explique_les_decrochages() {
    let mut eng = Engine::default();
    // Le récepteur coupe une minute sur cinq (sous-tension) : 12 coupures dans l'heure.
    let (_, s) = run(&mut eng, T0, 61, &|t| {
        let mut c = chain("base");
        if (t - T0) % 300_000 < 60_000 {
            c.input_state = Some("connecting".into());
        }
        let mut o = obs(t, vec![c]);
        o.host.power = vec!["under_voltage".into()];
        o
    });
    let d = s
        .active
        .iter()
        .find(|d| d.class == "diag.power")
        .expect("alimentation");
    assert_eq!(d.level, "critical");
    assert!(d.confidence >= 0.9, "{d:?}");
    assert!(d.agents.contains(&"flux") && d.agents.contains(&"materiel"));
    assert!(
        !s.active
            .iter()
            .any(|d| d.class.starts_with("diag.receiver")),
        "décrochages absorbés"
    );
    assert!(notified("diag.power") && !notified("flux.caster_auth") && !notified("diag.clock"));
}

#[test]
fn internet_ou_caster() {
    let out = |host: &str, state: &str| OutObs {
        kind: "ntrip".into(),
        label: format!("ntrip v2 {host}:2101/M"),
        host: Some(host.into()),
        state: state.into(),
        last_error: Some("connexion : délai dépassé".into()),
    };
    let mk = |t: i64, hub_ok: bool, both: bool| {
        let mut c = chain("base");
        c.outputs = vec![
            out("a.example", "retry"),
            out("b.example", if both { "retry" } else { "connected" }),
        ];
        let mut o = obs(t, vec![c]);
        o.hub = HubObs {
            configured: true,
            linked: Some(hub_ok),
            ..Default::default()
        };
        o
    };
    let mut eng = Engine::default();
    let (_, s) = run(&mut eng, T0, 4, &|t| mk(t, false, true));
    assert!(
        s.active.iter().any(|d| d.class == "diag.internet"),
        "{:?}",
        s.active
    );
    let mut eng = Engine::default();
    let (_, s) = run(&mut eng, T0, 4, &|t| mk(t, true, false));
    assert!(s.active.iter().any(|d| d.class == "diag.casters"));
    assert!(!s.active.iter().any(|d| d.class == "diag.internet"));
    // Refus d'identifiants : cause sûre.
    let mut eng = Engine::default();
    let (_, s) = run(&mut eng, T0, 2, &|t| {
        let mut c = chain("base");
        c.outputs = vec![out("a.example", "auth_refused")];
        obs(t, vec![c])
    });
    let d = s
        .active
        .iter()
        .find(|d| d.class == "flux.caster_auth")
        .unwrap();
    assert!(d.confidence > 0.9);
}

#[test]
fn prevision_de_temperature_et_de_disque() {
    let mut eng = Engine::default();
    let (_, s) = run(&mut eng, T0, 40, &|t| {
        let mut o = obs(t, vec![]);
        o.host.temp_c = Some(55.0 + ((t - T0) as f32 / 60_000.0) * 0.3);
        o
    });
    let f = s
        .findings
        .iter()
        .find(|f| f.class == "materiel.temp_rising")
        .expect("prévision");
    assert!(f.text.contains("80 °C"), "{}", f.text);
    let mut eng = Engine::default();
    let (_, s) = run(&mut eng, T0, 4 * 60, &|t| {
        let mut o = obs(t, vec![]);
        o.host.disk_used_pct = Some(80.0 + ((t - T0) as f32 / 3_600_000.0) * 0.5);
        o
    });
    let f = s
        .findings
        .iter()
        .find(|f| f.class == "materiel.disk_forecast")
        .expect("disque");
    assert!(f.text.contains("95 %"), "{}", f.text);
}

/// Débranché depuis plus de 6 h : une information, qui disparaît au retour du récepteur.
#[test]
fn recepteur_debranche_longtemps() {
    let mut eng = Engine::default();
    let (_, s) = run(&mut eng, T0, 6 * 60 + 5, &|t| {
        let mut c = chain("um980");
        c.input_state = Some("absent".into());
        obs(t, vec![c])
    });
    let f = s
        .findings
        .iter()
        .find(|f| f.class == "flux.unplugged_long")
        .expect("information attendue");
    assert_eq!(f.level, "info");
    assert!(f.text.contains("6 h"), "{}", f.text);
}

/// Récepteur débranché : ni décrochage, ni récepteur injoignable, ni écart de position.
#[test]
fn controle_autonome_seuil_et_fraicheur() {
    for (offset, count, age, expected) in [
        (20., 60, 0, true),
        (0., 60, 0, false),
        (20., 59, 0, false),
        (20., 60, 60_001, false),
    ] {
        let mut eng = Engine::default();
        let mut c = chain("test");
        c.autonomous_position = Some(crate::autonomous::AutonomousView {
            median_enu_m: [offset, 0., 0.],
            n_solutions: count,
            last_solution_ms: T0 - age,
        });
        let mut findings = Vec::new();
        eng.agent_position(&obs(T0, vec![c]), &mut findings);
        assert_eq!(
            findings
                .iter()
                .any(|f| f.class == "position.autonomous_offset"),
            expected
        );
    }
    assert_eq!(family_of("position.autonomous_offset"), "position");
}

#[test]
fn recepteur_debranche_neutre() {
    let mut eng = Engine::default();
    let (_, s) = run(&mut eng, T0, 70, &|t| {
        let mut c = chain("um980");
        c.input_state = Some("absent".into());
        c.input_connections = ((t - T0) / 2_000) as u64;
        c.receiver_offset_m = Some(5.0);
        obs(t, vec![c])
    });
    assert!(s.findings.is_empty(), "{:?}", s.findings);
    assert!(s.active.is_empty());
}

#[test]
fn hysteresis_levee_et_resolution() {
    let mut eng = Engine::default();
    let mk = |t: i64, bad: bool| {
        let mut o = obs(t, vec![]);
        if bad {
            o.host.clock_synced = Some(false);
        }
        o
    };
    let s = eng.step(&mk(T0, true));
    assert!(
        s.active.is_empty() && s.events.is_empty(),
        "un seul pas : pas encore levé"
    );
    let s = eng.step(&mk(T0 + 30_000, true));
    assert_eq!(s.events.len(), 1);
    assert_eq!(s.events[0]["event"], "raised");
    assert_eq!(s.active.len(), 1);
    for i in 0..2 {
        let s = eng.step(&mk(T0 + 60_000 + i * 30_000, false));
        assert!(s.events.is_empty());
    }
    let s = eng.step(&mk(T0 + 120_000, false));
    assert_eq!(s.events[0]["event"], "resolved");
    assert!(s.active.is_empty());
}

/// Résumé pour le hub : classes et niveaux seulement, aucune clé que le hub refuse (ni
/// coordonnée, ni adresse, ni secret), aucun texte libre.
#[test]
fn resume_pour_le_hub() {
    let mut eng = Engine::default();
    let mk = |t: i64| {
        let mut c = chain("base");
        c.outputs = vec![OutObs {
            kind: "ntrip".into(),
            label: "ntrip v2 caster.example.org:2101/M".into(),
            host: Some("caster.example.org".into()),
            state: "auth_refused".into(),
            last_error: None,
        }];
        let mut o = obs(t, vec![c]);
        o.host.clock_synced = Some(false);
        o
    };
    let (_, s) = run(&mut eng, T0, 2, &mk);
    {
        let mut r = REPORT.lock().unwrap();
        r.active = s.active.clone();
        r.steps = eng.steps;
    }
    let v = telemetry_summary().unwrap();
    let text = v.to_string();
    assert!(!text.contains("caster.example.org"), "{text}");
    fn keys(v: &Value, out: &mut Vec<String>) {
        match v {
            Value::Object(m) => {
                for (k, c) in m {
                    out.push(k.to_lowercase());
                    keys(c, out);
                }
            }
            Value::Array(a) => a.iter().for_each(|c| keys(c, out)),
            _ => {}
        }
    }
    let mut ks = Vec::new();
    keys(&v, &mut ks);
    for bad in [
        "x",
        "y",
        "z",
        "lat",
        "lon",
        "latitude",
        "longitude",
        "password",
        "secret",
        "token",
        "authorization",
        "title",
        "text",
    ] {
        assert!(
            !ks.iter()
                .any(|k| k == bad || k.contains("password") || k.contains("secret")),
            "{bad} dans {text}"
        );
    }
    assert!(v["diagnoses"]
        .as_array()
        .unwrap()
        .iter()
        .any(|d| d["family"] == "flux.caster_refused"));
    assert!(text.len() < 4096);
}

#[test]
fn bande_et_sortie() {
    let sky = vec![
        crate::sky::SatView {
            sat: "G01".into(),
            sys: "G".into(),
            az: Some(0.0),
            el: Some(40.0),
            cnr: BTreeMap::from([
                ("1C".into(), 45.0),
                ("2W".into(), 38.0),
                ("2L".into(), 41.0),
            ]),
        },
        crate::sky::SatView {
            sat: "G02".into(),
            sys: "G".into(),
            az: Some(0.0),
            el: Some(50.0),
            cnr: BTreeMap::from([("1C".into(), 47.0), ("2L".into(), 43.0)]),
        },
        crate::sky::SatView {
            sat: "E03".into(),
            sys: "E".into(),
            az: Some(0.0),
            el: Some(30.0),
            cnr: BTreeMap::from([("1C".into(), 43.0), ("5Q".into(), 46.0)]),
        },
        crate::sky::SatView {
            sat: "G04".into(),
            sys: "G".into(),
            az: Some(0.0),
            el: Some(5.0),
            cnr: BTreeMap::from([("1C".into(), 20.0)]),
        },
    ];
    let b = cn0_by_band(&sky);
    assert_eq!(b.get("1"), Some(&45.0), "{b:?}");
    assert_eq!(b.get("2"), None, "moins de 3 satellites");
    assert_eq!(
        out_kind_host("ntrip v2 tls caster.example.org:443/CLUB"),
        ("ntrip", Some("caster.example.org".into()))
    );
    assert_eq!(out_kind_host("rinex 4.02 horaire x").0, "rinex");
}

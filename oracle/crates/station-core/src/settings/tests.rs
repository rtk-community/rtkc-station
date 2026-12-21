use super::*;

#[test]
fn mutation_exclusive_liberee_ou_gardee_pour_relance() {
    let gate = AtomicBool::new(false);
    let permit = WritePermit::acquire_on(&gate).unwrap();
    assert!(WritePermit::acquire_on(&gate).is_none());
    drop(permit);
    WritePermit::acquire_on(&gate).unwrap().commit();
    assert!(WritePermit::acquire_on(&gate).is_none());
}

#[tokio::test]
async fn mutation_annulee_libere_la_garde() {
    let gate = std::sync::Arc::new(AtomicBool::new(false));
    let other = gate.clone();
    let (ready, started) = tokio::sync::oneshot::channel();
    let task = tokio::spawn(async move {
        let _permit = WritePermit::acquire_on(&other).unwrap();
        ready.send(()).unwrap();
        std::future::pending::<()>().await;
    });
    started.await.unwrap();
    assert!(WritePermit::acquire_on(&gate).is_none());
    task.abort();
    assert!(task.await.unwrap_err().is_cancelled());
    assert!(WritePermit::acquire_on(&gate).is_some());
}

const TOML: &str = r#"# Station du club
[station]
name = "Base du club"

[[pipeline]]
id = "base"
[pipeline.station]
station_id = 7 # identifiant RTCM
llh = [45.0, 3.0, 400.0]
[[pipeline.input]]
kind = "serial"
device = "/dev/ttyUSB0"
baud = 115200
[[pipeline.output]]
kind = "ntrip"
host = "caster.example.org"
mountpoint = "CLUB"
user = "CLUB"
password_file = "secrets/caster" # mot de passe à part

[hub]
url = "http://127.0.0.1:8443"
token_file = "secrets/hub"
"#;

fn parse(s: &str) -> DocumentMut {
    s.parse().unwrap()
}

fn write_fixture(dir: &Path) -> PathBuf {
    let p = dir.join("station.toml");
    std::fs::write(&p, TOML).unwrap();
    std::fs::create_dir_all(dir.join("secrets")).unwrap();
    std::fs::write(dir.join("secrets/caster"), "ancien\n").unwrap();
    std::fs::write(dir.join("secrets/hub"), "st1.x\n").unwrap();
    p
}

/// Ajout d'un deuxième caster : commentaires gardés, mot de passe dans secrets/ en 0600,
/// jamais dans le fichier ni dans la description ; copie d'avant faite.
#[test]
fn ajouter_un_caster_garde_les_commentaires_et_cache_le_mot_de_passe() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    let w = rewrite(
        &p,
        Edition::Station,
        &Change::CasterSet {
            pipeline: "base".into(),
            index: None,
            host: " caster2.example.org ".into(),
            port: 2101,
            mountpoint: "CLUB".into(),
            version: 2,
            user: Some("CLUB".into()),
            password: Some("tres-secret".into()),
            name: Some("secours".into()),
            tls: false,
            drop_types: vec![],
            keep_types: vec![],
            antenna: None,
        },
    )
    .unwrap();
    let text = std::fs::read_to_string(&p).unwrap();
    assert!(text.contains("# Station du club"), "{text}");
    assert!(text.contains("# identifiant RTCM"), "{text}");
    assert!(!text.contains("tres-secret"));
    assert!(!w.what.contains("tres-secret"));
    assert!(text.contains("password_file = \"secrets/caster-base-caster2_example_org-club\""));
    let cfg = Config::parse(&text).unwrap();
    cfg.validate(Edition::Station).unwrap();
    assert_eq!(cfg.pipelines[0].outputs.len(), 2);
    let sp = d
        .path()
        .join("secrets/caster-base-caster2_example_org-club");
    assert_eq!(std::fs::read_to_string(&sp).unwrap(), "tres-secret\n");
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        assert_eq!(
            std::fs::metadata(&sp).unwrap().permissions().mode() & 0o777,
            0o600
        );
    }
    assert!(w.backup.exists());
    assert_eq!(std::fs::read_to_string(&w.backup).unwrap(), TOML);
    // Même caster, même point de montage : refusé.
    let e = rewrite(
        &p,
        Edition::Station,
        &Change::CasterSet {
            pipeline: "base".into(),
            index: None,
            host: "caster2.example.org".into(),
            port: 2101,
            mountpoint: "CLUB".into(),
            version: 2,
            user: None,
            password: Some("x".into()),
            name: None,
            tls: false,
            drop_types: vec![],
            keep_types: vec![],
            antenna: None,
        },
    )
    .unwrap_err();
    assert!(e.to_string().contains("déjà alimenté"), "{e:#}");
}

/// Modification sans mot de passe : le secret en place est gardé ; avec : nouveau fichier.
#[test]
fn modifier_un_caster_garde_le_secret_sauf_si_remplace() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    let set = |pw: Option<&str>, tls: bool| Change::CasterSet {
        pipeline: "base".into(),
        index: Some(0),
        host: "caster.example.org".into(),
        port: 443,
        mountpoint: "CLUB".into(),
        version: 2,
        user: None,
        password: pw.map(String::from),
        name: None,
        tls,
        drop_types: vec![],
        keep_types: vec![],
        antenna: None,
    };
    rewrite(&p, Edition::Station, &set(None, true)).unwrap();
    let cfg = Config::load(&p).unwrap();
    let o = &cfg.pipelines[0].outputs[0];
    assert_eq!(
        secret_of(o).unwrap().password_file.unwrap(),
        PathBuf::from("secrets/caster")
    );
    assert!(matches!(
        o,
        Output::Ntrip {
            tls: true,
            port: 443,
            user: None,
            ..
        }
    ));
    let text = std::fs::read_to_string(&p).unwrap();
    assert!(text.contains("# mot de passe à part"), "{text}");
    rewrite(&p, Edition::Station, &set(Some("neuf"), false)).unwrap();
    let cfg = Config::load(&p).unwrap();
    let o = &cfg.pipelines[0].outputs[0];
    assert_eq!(
        secret_of(o).unwrap().password_file.unwrap(),
        PathBuf::from("secrets/caster-base-caster_example_org-club")
    );
    assert!(matches!(o, Output::Ntrip { tls: false, .. }));
    assert_eq!(
        std::fs::read_to_string(d.path().join("secrets/caster")).unwrap(),
        "ancien\n"
    );
}

/// Édition Station : quatrième caster refusé, rien n'est écrit.
#[test]
fn quatrieme_caster_refuse_en_edition_station() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    for n in 2..=4 {
        let r = rewrite(
            &p,
            Edition::Station,
            &Change::CasterSet {
                pipeline: "base".into(),
                index: None,
                host: format!("c{n}.example.org"),
                port: 2101,
                mountpoint: "CLUB".into(),
                version: 2,
                user: None,
                password: Some("x".into()),
                name: None,
                tls: false,
                drop_types: vec![],
                keep_types: vec![],
                antenna: None,
            },
        );
        if n <= 3 {
            r.unwrap();
        } else {
            let e = r.unwrap_err();
            assert!(format!("{e:#}").contains("3 casters"), "{e:#}");
            assert!(!d
                .path()
                .join("secrets/caster-base-c4_example_org-club")
                .exists());
        }
    }
    assert_eq!(Config::load(&p).unwrap().pipelines[0].outputs.len(), 3);
}

/// Ajout d'un récepteur (identifiant libre), retrait de la chaîne avec sa liaison hub ;
/// port déjà pris et dernière chaîne refusés.
#[test]
fn ajouter_puis_retirer_un_recepteur() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    let add = |dev: &str, id: Option<&str>| Change::ReceiverAdd {
        id: id.map(String::from),
        input: SetupInput::Serial {
            device: dev.into(),
            baud: Some(460_800),
        },
        station_id: Some(8),
        antenna: Some("ANN-MB-00".into()),
    };
    let e = rewrite(&p, Edition::Station, &add("/dev/ttyUSB0", None)).unwrap_err();
    assert!(e.to_string().contains("déjà le port"), "{e:#}");
    let w = rewrite(&p, Edition::Station, &add("/dev/ttyUSB1", None)).unwrap();
    assert!(w.what.contains("base2"), "{}", w.what);
    let cfg = Config::load(&p).unwrap();
    assert_eq!(cfg.pipelines[1].id, "base2");
    assert!(matches!(
        &cfg.pipelines[1].inputs[0],
        Input::Serial { baud: 460_800, .. }
    ));
    assert_eq!(cfg.pipelines[1].station.as_ref().unwrap().station_id, 8);
    let e = rewrite(&p, Edition::Station, &add("/dev/ttyUSB2", Some("pas bon!"))).unwrap_err();
    assert!(e.to_string().contains("identifiant"), "{e:#}");
    // Retrait de la première chaîne, qui porte la liaison [hub] (sans `pipeline`) : la
    // liaison reste et vise la nouvelle première ; retrait de la dernière : refusé.
    rewrite(
        &p,
        Edition::Station,
        &Change::ReceiverRemove { id: "base".into() },
    )
    .unwrap();
    let cfg = Config::load(&p).unwrap();
    assert_eq!(cfg.pipelines.len(), 1);
    assert_eq!(cfg.hub.len(), 1);
    let e = rewrite(
        &p,
        Edition::Station,
        &Change::ReceiverRemove { id: "base2".into() },
    )
    .unwrap_err();
    assert!(e.to_string().contains("dernière chaîne"), "{e:#}");
}

/// Enregistrement RINEX 4.02 ajouté puis modifié en 3.04 quotidien ; permis en édition
/// Station (comme les fichiers de RTKBase) ; quatrième caster toujours refusé.
#[test]
fn enregistrement_rinex_depuis_la_page() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    let rec = |index: Option<usize>, version: &str, period: &str| Change::RecordingSet {
        pipeline: "base".into(),
        index,
        kind: "rinex".into(),
        version: version.into(),
        period: period.into(),
        interval_s: 1.0,
        keep_days: 15,
        gzip: true,
        hatanaka: false,
        marker: Some("CLUB00FRA".into()),
        dir: None,
        push: None,
    };
    let w = rewrite(&p, Edition::Station, &rec(None, "4.02", "hourly")).unwrap();
    assert!(w.what.contains("enregistrements/base"), "{}", w.what);
    let cfg = Config::load(&p).unwrap();
    assert!(
        matches!(&cfg.pipelines[0].outputs[1], Output::Rinex { version, period: crate::config::RinexPeriod::Hourly, keep_days: 15, gzip: true, .. } if version == "4.02")
    );
    rewrite(&p, Edition::Station, &rec(Some(1), "3.04", "daily")).unwrap();
    let cfg = Config::load(&p).unwrap();
    assert_eq!(cfg.pipelines[0].outputs.len(), 2);
    assert!(
        matches!(&cfg.pipelines[0].outputs[1], Output::Rinex { version, period: crate::config::RinexPeriod::Daily, .. } if version == "3.04")
    );
    let e = rewrite(&p, Edition::Station, &rec(Some(0), "4.02", "hourly")).unwrap_err();
    assert!(e.to_string().contains("pas un enregistrement"), "{e:#}");
    let e = rewrite(&p, Edition::Station, &rec(None, "2.11", "hourly")).unwrap_err();
    assert!(e.to_string().contains("3.05 ou 4.02"), "{e:#}");
    let v = view(&cfg, Edition::Station, d.path());
    assert_eq!(v["pipelines"][0]["outputs"][1]["kind"], "rinex");
    assert_eq!(v["pipelines"][0]["outputs"][1]["period"], "daily");
}

/// Position mesurée enregistrée (ecef remplacé par llh arrondi), vitesse du port changée.
#[test]
fn position_et_vitesse_depuis_la_maintenance() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    let w = rewrite(
        &p,
        Edition::Station,
        &Change::PositionSet {
            pipeline: "base".into(),
            lat: Some(47.123456789123),
            lon: Some(1.5),
            h: Some(123.45678),
            ecef: None,
            antenna_height_m: Some(1.2345),
            frame: Some("RGF93".into()),
            origin: Some("calcul IGN du 02/11/2025, Bernese 5.2".into()),
        },
    )
    .unwrap();
    assert!(!w.what.contains("47.12"), "{}", w.what);
    let cfg = Config::load(&p).unwrap();
    let st = cfg.pipelines[0].station.as_ref().unwrap();
    assert_eq!(st.llh, Some([47.123456789, 1.5, 123.4568]));
    assert!(st.ecef.is_none());
    assert_eq!(st.antenna_height_m, Some(1.2345));
    assert_eq!(st.frame.as_deref(), Some("RGF93"));
    assert_eq!(
        st.origin.as_deref(),
        Some("calcul IGN du 02/11/2025, Bernese 5.2")
    );
    // Rapport IGN en coordonnées cartésiennes : ecef remplace llh ; origine vidée = retirée.
    rewrite(
        &p,
        Edition::Station,
        &Change::PositionSet {
            pipeline: "base".into(),
            lat: None,
            lon: None,
            h: None,
            ecef: Some([4218241.0011, 218780.6086, 4763242.5719]),
            antenna_height_m: None,
            frame: None,
            origin: Some(" ".into()),
        },
    )
    .unwrap();
    let cfg = Config::load(&p).unwrap();
    let st = cfg.pipelines[0].station.as_ref().unwrap();
    assert_eq!(st.ecef, Some([4218241.0011, 218780.6086, 4763242.5719]));
    assert!(st.llh.is_none() && st.origin.is_none());
    assert_eq!(
        st.frame.as_deref(),
        Some("RGF93"),
        "repère gardé s'il n'est pas donné"
    );
    assert_eq!(st.station_id, 7);
    rewrite(
        &p,
        Edition::Station,
        &Change::InputBaud {
            pipeline: "base".into(),
            index: 0,
            baud: 460_800,
        },
    )
    .unwrap();
    let cfg = Config::load(&p).unwrap();
    assert!(matches!(
        &cfg.pipelines[0].inputs[0],
        Input::Serial { baud: 460_800, .. }
    ));
    let e = rewrite(
        &p,
        Edition::Station,
        &Change::PositionSet {
            pipeline: "base".into(),
            lat: Some(95.0),
            lon: Some(0.0),
            h: Some(0.0),
            ecef: None,
            antenna_height_m: None,
            frame: None,
            origin: None,
        },
    )
    .unwrap_err();
    assert!(e.to_string().contains("hors limites"));
}

/// Sorties locales depuis la page (édition Station) : caster local avec mot de passe à part,
/// serveur TCP, port série ; port en double refusé.
#[test]
fn sorties_locales_depuis_la_page() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    let local = |kind: &str, listen: Option<&str>, dev: Option<&str>| Change::LocalSet {
        pipeline: "base".into(),
        index: None,
        kind: kind.into(),
        listen: listen.map(String::from),
        mountpoint: Some("LOCAL".into()),
        user: (kind == "ntrip_caster").then(|| "rover".to_string()),
        password: (kind == "ntrip_caster").then(|| "mdp-rover".to_string()),
        max_clients: Some(4),
        device: dev.map(String::from),
        baud: Some(38_400),
    };
    let w = rewrite(
        &p,
        Edition::Station,
        &local("ntrip_caster", Some("0.0.0.0:2101"), None),
    )
    .unwrap();
    assert!(
        w.what.contains("caster local 0.0.0.0:2101/LOCAL"),
        "{}",
        w.what
    );
    rewrite(
        &p,
        Edition::Station,
        &local("tcp_server", Some("0.0.0.0:5016"), None),
    )
    .unwrap();
    rewrite(
        &p,
        Edition::Station,
        &local("serial", None, Some("/dev/ttyAMA0")),
    )
    .unwrap();
    let text = std::fs::read_to_string(&p).unwrap();
    assert!(!text.contains("mdp-rover"));
    assert_eq!(
        std::fs::read_to_string(d.path().join("secrets/local-base-local")).unwrap(),
        "mdp-rover\n"
    );
    let cfg = Config::load(&p).unwrap();
    cfg.validate(Edition::Station).unwrap();
    assert_eq!(cfg.pipelines[0].outputs.len(), 4);
    let e = rewrite(
        &p,
        Edition::Station,
        &local("tcp_server", Some("127.0.0.1:2101"), None),
    )
    .unwrap_err();
    assert!(format!("{e:#}").contains("deux fois"), "{e:#}");
    let e = rewrite(
        &p,
        Edition::Station,
        &local("serial", None, Some("/dev/ttyUSB0")),
    )
    .unwrap_err();
    assert!(format!("{e:#}").contains("déjà le port"), "{e:#}");
    let v = view(&cfg, Edition::Station, d.path());
    assert_eq!(v["pipelines"][0]["outputs"][1]["kind"], "ntrip_caster");
    assert_eq!(v["pipelines"][0]["outputs"][1]["has_password"], true);
    assert!(!v.to_string().contains("secrets/"));
}

/// Sortie et chaîne suspendues puis reprises ; la dernière chaîne en service ne se suspend pas.
#[test]
fn suspendre_et_reprendre() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    let out = |enabled| Change::OutputEnable {
        pipeline: "base".into(),
        index: 0,
        enabled,
    };
    let w = rewrite(&p, Edition::Station, &out(false)).unwrap();
    assert!(
        w.what
            .contains("ntrip caster.example.org/CLUB de la chaîne base suspendue"),
        "{}",
        w.what
    );
    let cfg = Config::load(&p).unwrap();
    assert!(!cfg.pipelines[0].outputs[0].enabled());
    assert!(std::fs::read_to_string(&p)
        .unwrap()
        .contains("enabled = false"));
    rewrite(&p, Edition::Station, &out(true)).unwrap();
    let text = std::fs::read_to_string(&p).unwrap();
    assert!(!text.contains("enabled"), "{text}");
    assert!(Config::load(&p).unwrap().pipelines[0].outputs[0].enabled());
    let e = rewrite(
        &p,
        Edition::Station,
        &Change::PipelineEnable {
            id: "base".into(),
            enabled: false,
        },
    )
    .unwrap_err();
    assert!(e.to_string().contains("dernière chaîne"), "{e:#}");
}

/// Deux récepteurs sur une même antenne (Master) : antenne réglée depuis la page, caster en
/// ADVNULLANTENNA, sortie déplacée, secours par l'autre chaîne, complément de constellations
/// et chaîne expérimentale ; refus quand le groupe d'antenne manque ou en édition Station.
#[test]
fn antenne_secours_complement_et_deplacement() {
    const TWO: &str = r#"
[[pipeline]]
id = "a"
[pipeline.station]
station_id = 7
llh = [45.0, 3.0, 400.0]
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:1"
[[pipeline.output]]
kind = "ntrip"
host = "caster.example.org"
mountpoint = "CLUB"
password_file = "secrets/club"
[[pipeline]]
id = "b"
[pipeline.station]
station_id = 8
llh = [45.0, 3.0, 400.0]
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:2"
"#;
    let step = |doc: &mut DocumentMut, c: Change, ed: Edition| -> Result<String> {
        let cur = Config::parse(&doc.to_string())?;
        let a = apply(doc, &c, &cur)?;
        Config::parse(&doc.to_string())?.validate(ed)?;
        Ok(a.what)
    };
    let mut doc = parse(TWO);
    // Antenne et groupe, des deux côtés.
    for id in ["a", "b"] {
        step(
            &mut doc,
            Change::AntennaSet {
                pipeline: id.into(),
                antenna: Some(" twivsp6037l none ".into()),
                antenna_serial: Some("12345".into()),
                antenna_height_m: Some(0.1),
                antenna_group: Some("toit".into()),
                pco_l1_neu_mm: Some([1.2, -0.4, 66.3]),
            },
            Edition::Master,
        )
        .unwrap();
    }
    let cfg = Config::parse(&doc.to_string()).unwrap();
    let st = cfg.pipelines[0].station.as_ref().unwrap();
    assert_eq!(st.antenna.as_deref(), Some("TWIVSP6037L NONE"));
    assert_eq!(st.antenna_pco_l1_neu_mm, Some([1.2, -0.4, 66.3]));
    assert_eq!(st.llh, Some([45.0, 3.0, 400.0]), "la position reste");
    // Caster présenté en ADVNULLANTENNA (le PCO est déclaré : accepté).
    let w = step(
        &mut doc,
        Change::CasterSet {
            pipeline: "a".into(),
            index: Some(0),
            host: "caster.example.org".into(),
            port: 2101,
            mountpoint: "CLUB".into(),
            version: 2,
            user: None,
            password: None,
            name: None,
            tls: false,
            drop_types: vec![],
            keep_types: vec![],
            antenna: Some("null".into()),
        },
        Edition::Master,
    )
    .unwrap();
    assert!(w.contains("modifié"));
    assert!(doc.to_string().contains("antenna = \"null\""));
    // Le caster passe sur le récepteur b.
    let w = step(
        &mut doc,
        Change::OutputMove {
            pipeline: "a".into(),
            index: 0,
            to: "b".into(),
        },
        Edition::Master,
    )
    .unwrap();
    assert!(w.contains("vers la chaîne b"), "{w}");
    let cfg = Config::parse(&doc.to_string()).unwrap();
    assert!(cfg.pipelines[0].outputs.is_empty());
    assert_eq!(cfg.pipelines[1].outputs.len(), 1);
    // b secourue par a ; a complétée par b.
    step(
        &mut doc,
        Change::SecoursSet {
            pipeline: "b".into(),
            from: vec!["a".into()],
        },
        Edition::Master,
    )
    .unwrap();
    step(
        &mut doc,
        Change::CompleteSet {
            pipeline: "a".into(),
            from: vec!["b".into()],
        },
        Edition::Master,
    )
    .unwrap();
    let cfg = Config::parse(&doc.to_string()).unwrap();
    assert!(matches!(&cfg.pipelines[1].inputs[1], Input::Chain { id } if id == "a"));
    assert_eq!(
        cfg.pipelines[0].complete.as_ref().unwrap().from,
        vec!["b".to_string()]
    );
    // Secours croisé accepté (a secourt b, b secourt a) : seules les trames du récepteur
    // propre d'une chaîne servent ailleurs, rien ne boucle.
    step(
        &mut doc.clone(),
        Change::SecoursSet {
            pipeline: "a".into(),
            from: vec!["b".into()],
        },
        Edition::Station,
    )
    .unwrap();
    // Deux récepteurs : accepté aussi en édition Station (un secours, un complément).
    Config::parse(&doc.to_string())
        .unwrap()
        .validate(Edition::Station)
        .unwrap();
    // Chaîne expérimentale : récepteur de a, même station, complétée par b.
    step(
        &mut doc,
        Change::CompleteSet {
            pipeline: "a".into(),
            from: vec![],
        },
        Edition::Master,
    )
    .unwrap();
    let w = step(
        &mut doc,
        Change::ExperimentalAdd {
            id: "exp".into(),
            source: "a".into(),
        },
        Edition::Master,
    )
    .unwrap();
    assert!(!w.contains("45"), "pas de coordonnée dans le journal : {w}");
    step(
        &mut doc,
        Change::CompleteSet {
            pipeline: "exp".into(),
            from: vec!["b".into()],
        },
        Edition::Master,
    )
    .unwrap();
    let cfg = Config::parse(&doc.to_string()).unwrap();
    let exp = cfg.pipelines.iter().find(|p| p.id == "exp").unwrap();
    assert!(matches!(&exp.inputs[0], Input::Chain { id } if id == "a"));
    assert_eq!(exp.station.as_ref().unwrap().station_id, 7);
    // Groupe d'antenne retiré de b : le complément de exp est refusé.
    let e = step(
        &mut doc.clone(),
        Change::AntennaSet {
            pipeline: "b".into(),
            antenna: Some("TWIVSP6037L NONE".into()),
            antenna_serial: None,
            antenna_height_m: None,
            antenna_group: None,
            pco_l1_neu_mm: Some([1.2, -0.4, 66.3]),
        },
        Edition::Master,
    )
    .unwrap_err();
    assert!(format!("{e:#}").contains("même antenne"), "{e:#}");
    // PCO retiré alors que b a un caster en ADVNULLANTENNA : refusé aussi.
    let e = step(
        &mut doc,
        Change::AntennaSet {
            pipeline: "b".into(),
            antenna: Some("TWIVSP6037L NONE".into()),
            antenna_serial: None,
            antenna_height_m: None,
            antenna_group: Some("toit".into()),
            pco_l1_neu_mm: None,
        },
        Edition::Master,
    )
    .unwrap_err();
    assert!(format!("{e:#}").contains("antenna_pco_l1_neu_mm"), "{e:#}");
}

/// Modèles d'un coup : « correction en temps réel » (groupe d'antenne, secours, complément)
/// en édition Station avec deux récepteurs ; un troisième récepteur est refusé en Station.
#[test]
fn modeles_multi_recepteurs() {
    let three = r#"
[[pipeline]]
id = "a"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:1"
[[pipeline]]
id = "b"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:2"
[[pipeline]]
id = "c"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:3"
"#;
    let mut doc = parse(three);
    let cur = Config::parse(&doc.to_string()).unwrap();
    let m = |model: &str, a: &str, b: &str| Change::Model {
        model: model.into(),
        a: a.into(),
        b: b.into(),
        group: None,
        id: None,
        priority: None,
    };
    let w = apply(&mut doc, &m("temps_reel", "a", "b"), &cur).unwrap();
    assert!(w.what.contains("groupe antenne-a"), "{}", w.what);
    let cfg = Config::parse(&doc.to_string()).unwrap();
    cfg.validate(Edition::Station).unwrap();
    let a = &cfg.pipelines[0];
    assert!(matches!(&a.inputs[1], Input::Chain { id } if id == "b"));
    assert_eq!(a.complete.as_ref().unwrap().from, vec!["b".to_string()]);
    // Troisième récepteur en complément : Master seulement.
    let cur = cfg.clone();
    apply(
        &mut doc,
        &Change::AntennaGroupSet {
            pipelines: vec!["c".into()],
            group: Some("antenne-a".into()),
        },
        &cur,
    )
    .unwrap();
    let cur = Config::parse(&doc.to_string()).unwrap();
    apply(
        &mut doc,
        &Change::CompleteSet {
            pipeline: "a".into(),
            from: vec!["b".into(), "c".into()],
        },
        &cur,
    )
    .unwrap();
    let cfg = Config::parse(&doc.to_string()).unwrap();
    let e = cfg.validate(Edition::Station).unwrap_err();
    assert!(
        format!("{e:#}").contains("jusqu'à 4 en Station Master"),
        "{e:#}"
    );
    cfg.validate(Edition::Master).unwrap();
    // Base expérimentale SSR, priorité Centipède : b reprend a, jamais l'inverse ; RINEX
    // sur b ; accepté en édition Station.
    let mut d2 = parse(three);
    let cur2 = Config::parse(&d2.to_string()).unwrap();
    let w = apply(&mut d2, &m("ssr", "a", "b"), &cur2).unwrap();
    assert!(
        w.what.contains("RINEX") || w.what.contains("enregistrement"),
        "{}",
        w.what
    );
    assert!(
        w.what.contains("pour Ginan, reste à faire")
            && w.what.contains("aucune sortie NTRIP de la chaîne b")
            && w.what.contains("antenne de la chaîne b non déclarée"),
        "{}",
        w.what
    );
    let c2 = Config::parse(&d2.to_string()).unwrap();
    c2.validate(Edition::Station).unwrap();
    assert!(matches!(&c2.pipelines[0].inputs[1], Input::Chain { id } if id == "b"));
    assert_eq!(
        c2.pipelines[1].inputs.len(),
        1,
        "pas de secours pour la fonction non prioritaire"
    );
    // Priorité SSR : l'inverse, et l'ancien secours de a est retiré.
    let cur2 = c2.clone();
    let ssr_first = Change::Model {
        model: "ssr".into(),
        a: "a".into(),
        b: "b".into(),
        group: None,
        id: None,
        priority: Some("ssr".into()),
    };
    let mut d3 = d2.clone();
    apply(&mut d3, &ssr_first, &cur2).unwrap();
    let c3 = Config::parse(&d3.to_string()).unwrap();
    assert_eq!(c3.pipelines[0].inputs.len(), 1);
    assert!(matches!(&c3.pipelines[1].inputs[1], Input::Chain { id } if id == "a"));
    // Un point de montage expérimental n'a pas de récepteur à offrir en secours.
    let cur2 = c2.clone();
    apply(
        &mut d2,
        &Change::ExperimentalAdd {
            id: "exp".into(),
            source: "c".into(),
        },
        &cur2,
    )
    .unwrap();
    let cur2 = Config::parse(&d2.to_string()).unwrap();
    apply(
        &mut d2,
        &Change::SecoursSet {
            pipeline: "c".into(),
            from: vec!["exp".into()],
        },
        &cur2,
    )
    .unwrap();
    let e = Config::parse(&d2.to_string())
        .unwrap()
        .validate(Edition::Master)
        .unwrap_err();
    assert!(
        format!("{e:#}").contains("pas de récepteur à elle"),
        "{e:#}"
    );
    // RINEX sur le second récepteur.
    let cur = cfg.clone();
    let w = apply(&mut doc, &m("rinex", "a", "c"), &cur).unwrap();
    assert!(w.what.contains("chaîne c"), "{}", w.what);
    assert!(apply(&mut doc, &m("rien", "a", "c"), &cur).is_err());
    assert!(apply(&mut doc, &m("secours", "a", "a"), &cur).is_err());
}

/// Base SSR : la sortie hub de b est contrôlée (filtres, ADVNULLANTENNA, antenne réelle).
#[test]
fn base_ssr_sortie_hub_controlee() {
    let cfg = |filtre: &str, antenne: &str, profil: &str| {
        Config::parse(&format!(
            r#"
[[pipeline]]
id = "b"
{filtre}
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:2"
[pipeline.station]
station_id = 9
{antenne}
[[pipeline.output]]
kind = "ntrip"
host = "hub.example.org"
port = 2101
mountpoint = "BASEB"
password_file = "secrets/b"
{profil}
[[hub]]
url = "https://[2001:db8::1]:8443"
token_file = "secrets/hub"
pipeline = "b"
"#
        ))
        .unwrap()
    };
    // Sortie reconnue à son hôte que rien ne nomme : pas de liaison sur cette adresse, donc
    // introuvable ; nommée « hub », elle est contrôlée.
    let c = cfg("", r#"antenna = "ANTENNE_REELLE  NONE""#, "");
    let w = ssr_hub_checks(&c, "b");
    assert!(w.iter().any(|x| x.contains("aucune sortie NTRIP")), "{w:?}");
    let c = cfg(
        "[pipeline.filter]\nkeep_types = [1077, 1087]",
        r#"antenna = "ADVNULLANTENNA""#,
        "name = \"hub\"\ndrop_types = [1033]\nantenna = \"null\"",
    );
    let w = ssr_hub_checks(&c, "b").join(" | ");
    for attendu in [
        "ne garde que les types 1077, 1087",
        "retire 1033",
        "ADVNULLANTENNA : vers le hub",
        "déclarée « ADVNULLANTENNA »",
    ] {
        assert!(w.contains(attendu), "{attendu} absent : {w}");
    }
    let c = cfg("", r#"antenna = "ANTENNE_REELLE  NONE""#, "name = \"Hub\"");
    assert!(ssr_hub_checks(&c, "b").is_empty());
    assert_eq!(url_host("https://[2001:db8::1]:8443/x"), "2001:db8::1");
    assert_eq!(url_host("https://hub.example.org:8443"), "hub.example.org");
    assert_eq!(url_host("http://127.0.0.1"), "127.0.0.1");
}

/// Contrôle de position : base voisine en NTRIP (mot de passe dans secrets/), référence
/// choisie ; refusé sans position déclarée.
#[test]
fn controle_de_position_depuis_une_voisine() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    let w = rewrite(
        &p,
        Edition::Station,
        &Change::NeighborAdd {
            id: "voisine".into(),
            host: "caster.example.org".into(),
            port: 2101,
            mountpoint: "VOIS".into(),
            user: Some("moi".into()),
            password: Some("secret-voisine".into()),
            tls: false,
        },
    )
    .unwrap();
    assert!(w.what.contains("voisine"));
    let text = std::fs::read_to_string(&p).unwrap();
    assert!(!text.contains("secret-voisine"));
    rewrite(
        &p,
        Edition::Station,
        &Change::MonitorSet {
            pipeline: "base".into(),
            reference: Some("voisine".into()),
        },
    )
    .unwrap();
    let cfg = Config::load(&p).unwrap();
    assert_eq!(
        cfg.pipelines[0].monitor.as_ref().unwrap().reference,
        "voisine"
    );
    assert_eq!(
        view(&cfg, Edition::Station, d.path())["pipelines"][0]["monitor"],
        "voisine"
    );
    // La voisine n'a pas de position déclarée : son propre contrôle est refusé.
    assert!(rewrite(
        &p,
        Edition::Station,
        &Change::MonitorSet {
            pipeline: "voisine".into(),
            reference: Some("base".into())
        }
    )
    .is_err());
    rewrite(
        &p,
        Edition::Station,
        &Change::MonitorSet {
            pipeline: "base".into(),
            reference: None,
        },
    )
    .unwrap();
    assert!(Config::load(&p).unwrap().pipelines[0].monitor.is_none());
}

/// Liaison au hub depuis la page : jeton et AC dans secrets/, jamais dans station.toml ;
/// ancienne forme [hub] convertie ; modification sans redonner le jeton ; retrait.
#[test]
fn liaison_hub_depuis_la_page() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    let set = |token: Option<&str>, ca: Option<&str>, url: &str| Change::HubSet {
        pipeline: "base".into(),
        url: url.into(),
        token: token.map(String::from),
        ca_pem: ca.map(String::from),
        telemetry: true,
        receiver_updates: false,
    };
    // La liaison [hub] de l'exemple est retirée ; une nouvelle sans jeton est refusée, en
    // HTTPS sans AC aussi.
    rewrite(
        &p,
        Edition::Station,
        &Change::HubRemove {
            pipeline: "base".into(),
        },
    )
    .unwrap();
    assert!(rewrite(
        &p,
        Edition::Station,
        &set(None, None, "http://127.0.0.1:18080")
    )
    .is_err());
    assert!(rewrite(
        &p,
        Edition::Station,
        &set(Some("st1.abc"), None, "https://192.0.2.8:8443")
    )
    .is_err());
    let pem = "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n";
    let w = rewrite(
        &p,
        Edition::Station,
        &set(
            Some("st1.jeton-secret"),
            Some(pem),
            "https://192.0.2.8:8443/",
        ),
    )
    .unwrap();
    assert!(w.what.contains("jeton changé"));
    let text = std::fs::read_to_string(&p).unwrap();
    assert!(!text.contains("jeton-secret"), "{text}");
    assert!(text.contains("token_file = \"secrets/hub-base-"), "{text}");
    assert!(text.contains("telemetry = true"));
    let original_token_file = Config::load(&p).unwrap().hub[0].token_file.clone();
    assert_eq!(
        std::fs::read_to_string(d.path().join(&original_token_file)).unwrap(),
        "st1.jeton-secret\n"
    );
    let cfg = Config::load(&p).unwrap();
    assert_eq!(cfg.hub[0].url, "https://192.0.2.8:8443");
    // Modification : le jeton en place reste.
    rewrite(
        &p,
        Edition::Station,
        &set(None, None, "https://192.168.1.9:8443"),
    )
    .unwrap();
    let cfg = Config::load(&p).unwrap();
    assert_eq!(cfg.hub.len(), 1);
    assert_eq!(cfg.hub[0].url, "https://192.168.1.9:8443");
    assert_eq!(cfg.hub[0].token_file, original_token_file);
    let v = view(&cfg, Edition::Station, d.path());
    assert_eq!(
        v["pipelines"][0]["hub_link"]["url"],
        "https://192.168.1.9:8443"
    );
    assert!(!v.to_string().contains("st1."));
    rewrite(
        &p,
        Edition::Station,
        &Change::HubRemove {
            pipeline: "base".into(),
        },
    )
    .unwrap();
    assert!(Config::load(&p).unwrap().hub.is_empty());
    assert!(rewrite(
        &p,
        Edition::Station,
        &Change::HubRemove {
            pipeline: "base".into()
        }
    )
    .is_err());
}

#[test]
fn hub_renewal_preserves_old_credentials_before_failed_commit() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    let change = |secret: &str| Change::HubSet {
        pipeline: "base".into(),
        url: "http://127.0.0.1:18080".into(),
        token: Some(secret.into()),
        ca_pem: None,
        telemetry: false,
        receiver_updates: false,
    };
    rewrite(&p, Edition::Station, &change("st1.fixture.old")).unwrap();
    let before = Config::load(&p).unwrap();
    let old_path = d.path().join(&before.hub[0].token_file);
    let snapshot = crate::config_file::Snapshot::open(&p).unwrap();
    let mut doc: DocumentMut = snapshot.text.parse().unwrap();
    let applied = apply(&mut doc, &change("st1.fixture.new"), &before).unwrap();
    for (rel, secret) in &applied.secrets {
        write_secret(&d.path().join(rel), secret).unwrap();
    }
    assert_eq!(
        std::fs::read_to_string(&old_path).unwrap(),
        "st1.fixture.old\n"
    );
    std::fs::write(&p, format!("{}\n# concurrent edit\n", snapshot.text)).unwrap();
    assert!(snapshot.commit(&doc.to_string(), "test").is_err());
    assert_eq!(
        Config::load(&p).unwrap().hub[0].token_file,
        before.hub[0].token_file
    );
    assert_eq!(
        std::fs::read_to_string(old_path).unwrap(),
        "st1.fixture.old\n"
    );
}

#[test]
fn hub_renewal_and_recreation_leave_backup_credentials_intact() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    let change = |secret: &str| Change::HubSet {
        pipeline: "base".into(),
        url: "http://127.0.0.1:18080".into(),
        token: Some(secret.into()),
        ca_pem: Some("-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----".into()),
        telemetry: false,
        receiver_updates: false,
    };
    rewrite(&p, Edition::Station, &change("st1.fixture.old")).unwrap();
    let before = Config::load(&p).unwrap();
    let written = rewrite(&p, Edition::Station, &change("st1.fixture.new")).unwrap();
    let after = Config::load(&p).unwrap();
    assert_ne!(before.hub[0].token_file, after.hub[0].token_file);
    assert_ne!(before.hub[0].ca_file, after.hub[0].ca_file);
    assert_eq!(
        Config::load(&written.backup).unwrap().hub[0].token_file,
        before.hub[0].token_file
    );
    rewrite(
        &p,
        Edition::Station,
        &Change::HubRemove {
            pipeline: "base".into(),
        },
    )
    .unwrap();
    rewrite(&p, Edition::Station, &change("st1.fixture.third")).unwrap();
    let third = Config::load(&p).unwrap();
    assert_ne!(third.hub[0].token_file, before.hub[0].token_file);
    for (link, expected) in [
        (&before.hub[0], "st1.fixture.old\n"),
        (&after.hub[0], "st1.fixture.new\n"),
    ] {
        assert_eq!(
            std::fs::read_to_string(d.path().join(&link.token_file)).unwrap(),
            expected
        );
    }
}

/// Liaisons [[hub]] nommées : celle de la chaîne retirée part avec elle.
#[test]
fn retirer_une_chaine_retire_sa_liaison_hub_nommee() {
    let mut doc = parse(
        r#"
[[pipeline]]
id = "a"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:1"
[[pipeline]]
id = "b"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:2"
[[hub]]
url = "http://127.0.0.1:8443"
token_file = "secrets/a"
pipeline = "a"
[[hub]]
url = "http://127.0.0.1:8443"
token_file = "secrets/b"
pipeline = "b"
"#,
    );
    let cur = Config::parse(&doc.to_string()).unwrap();
    let a = apply(&mut doc, &Change::ReceiverRemove { id: "b".into() }, &cur).unwrap();
    assert!(a.what.contains("liaison hub"));
    let cfg = Config::parse(&doc.to_string()).unwrap();
    cfg.validate(Edition::Master).unwrap();
    assert_eq!(cfg.hub.len(), 1);
    assert_eq!(cfg.hub[0].pipeline.as_deref(), Some("a"));
}

/// Retrait d'une sortie par rang, nom de la station, vue sans secret.
#[test]
fn retirer_une_sortie_nommer_la_station_et_voir() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    rewrite(
        &p,
        Edition::Station,
        &Change::StationName {
            name: "  Base de la ferme ".into(),
            tagline: Some(" La source du village ".into()),
        },
    )
    .unwrap();
    let w = rewrite(
        &p,
        Edition::Station,
        &Change::CasterRemove {
            pipeline: "base".into(),
            index: 0,
        },
    )
    .unwrap();
    assert!(w.what.contains("caster.example.org"), "{}", w.what);
    let cfg = Config::load(&p).unwrap();
    assert_eq!(cfg.station.name, "Base de la ferme");
    assert_eq!(cfg.station.tagline(), "La source du village");
    // Sous-titre vidé : retour au défaut.
    rewrite(
        &p,
        Edition::Station,
        &Change::StationName {
            name: "Base de la ferme".into(),
            tagline: Some("  ".into()),
        },
    )
    .unwrap();
    let cfg2 = Config::load(&p).unwrap();
    assert_eq!(cfg2.station.tagline, None);
    assert_eq!(cfg2.station.tagline(), crate::config::DEFAULT_TAGLINE);
    assert!(cfg.pipelines[0].outputs.is_empty());
    journal(d.path(), &w.what, &w.backup);
    let v = view(&cfg, Edition::Station, d.path());
    assert_eq!(v["station"]["name"], "Base de la ferme");
    assert_eq!(v["max_outputs"], 3);
    assert_eq!(v["pipelines"][0]["hub"], true);
    assert_eq!(v["journal"].as_array().unwrap().len(), 1);
    assert!(!v.to_string().contains("secrets/"), "{v}");
    let e = rewrite(
        &p,
        Edition::Station,
        &Change::CasterRemove {
            pipeline: "base".into(),
            index: 3,
        },
    )
    .unwrap_err();
    assert!(e.to_string().contains("aucune sortie"), "{e:#}");
}

/// Audit concurrence : alertes envoyées (jetons en secrets/, gardés si non redonnés),
/// connexion à l'interface (hachée), retour à une copie, filtres et envoi RINEX.
#[test]
fn alertes_connexion_copies_filtres_et_envoi() {
    let d = tempfile::tempdir().unwrap();
    let p = write_fixture(d.path());
    let notify = |tok: Option<&str>, chat: Option<&str>| Change::NotifySet {
        ntfy: Some("https://ntfy.sh/club-base".into()),
        ntfy_token: tok.map(String::from),
        webhook: None,
        webhook_token: None,
        telegram_chat_id: chat.map(String::from),
        telegram_token: chat.map(|_| "123:ABC".to_string()),
        email_to: None,
        email_smtp: None,
        email_user: None,
        email_password: None,
        email_from: None,
        min_level: "warning".into(),
        quiet_s: 300,
        resolved: true,
    };
    let w = rewrite(&p, Edition::Station, &notify(Some("tk_secret"), None)).unwrap();
    assert!(w.what.contains("ntfy"), "{}", w.what);
    let text = std::fs::read_to_string(&p).unwrap();
    assert!(!text.contains("tk_secret"));
    assert!(
        text.contains("ntfy_token_file = \"secrets/notify-ntfy\""),
        "{text}"
    );
    assert_eq!(
        std::fs::read_to_string(d.path().join("secrets/notify-ntfy"))
            .unwrap()
            .trim(),
        "tk_secret"
    );
    // Sans jeton redonné : celui en place est gardé ; Telegram ajouté avec le sien.
    rewrite(&p, Edition::Station, &notify(None, Some("-100123"))).unwrap();
    let cfg = Config::load(&p).unwrap();
    let n = cfg.notify.unwrap();
    assert_eq!(
        n.ntfy_token_file,
        Some(PathBuf::from("secrets/notify-ntfy"))
    );
    assert_eq!(
        n.telegram_token_file,
        Some(PathBuf::from("secrets/notify-telegram"))
    );
    assert!(
        rewrite(
            &p,
            Edition::Station,
            &Change::NotifySet {
                ntfy: None,
                ntfy_token: None,
                webhook: None,
                webhook_token: None,
                telegram_chat_id: None,
                telegram_token: None,
                email_to: None,
                email_smtp: None,
                email_user: None,
                email_password: None,
                email_from: None,
                min_level: "warning".into(),
                quiet_s: 300,
                resolved: true,
            }
        )
        .is_err(),
        "aucun canal"
    );
    // Courriel : mot de passe écrit dans secrets/notify-smtp, jamais dans station.toml ; gardé
    // s'il n'est pas redonné ; retiré avec le compte.
    let mail = |pass: Option<&str>, user: Option<&str>| Change::NotifySet {
        ntfy: None,
        ntfy_token: None,
        webhook: None,
        webhook_token: None,
        telegram_chat_id: None,
        telegram_token: None,
        email_to: Some("proprio@exemple.fr".into()),
        email_smtp: Some("smtps://smtp.exemple.fr".into()),
        email_user: user.map(String::from),
        email_password: pass.map(String::from),
        email_from: Some("base@exemple.fr".into()),
        min_level: "warning".into(),
        quiet_s: 300,
        resolved: true,
    };
    let w = rewrite(
        &p,
        Edition::Station,
        &mail(Some("mdp-application"), Some("base@exemple.fr")),
    )
    .unwrap();
    assert!(w.what.contains("courriel"), "{}", w.what);
    let text = std::fs::read_to_string(&p).unwrap();
    assert!(!text.contains("mdp-application"), "{text}");
    assert!(
        text.contains("email_password_file = \"secrets/notify-smtp\""),
        "{text}"
    );
    assert_eq!(
        std::fs::read_to_string(d.path().join("secrets/notify-smtp"))
            .unwrap()
            .trim(),
        "mdp-application"
    );
    rewrite(&p, Edition::Station, &mail(None, Some("base@exemple.fr"))).unwrap();
    let n = Config::load(&p).unwrap().notify.unwrap();
    assert_eq!(
        n.email_password_file,
        Some(PathBuf::from("secrets/notify-smtp"))
    );
    let v = view(&Config::load(&p).unwrap(), Edition::Station, d.path());
    assert!(!v.to_string().contains("mdp-application"));
    rewrite(&p, Edition::Station, &mail(None, None)).unwrap();
    let n = Config::load(&p).unwrap().notify.unwrap();
    assert!(n.email_user.is_none() && n.email_password_file.is_none());
    rewrite(&p, Edition::Station, &Change::NotifyRemove).unwrap();
    assert!(Config::load(&p).unwrap().notify.is_none());

    // Connexion : le mot de passe ne passe pas par station.toml ; lecture protégée ou libre,
    // anciens réglages du code d'action retirés au passage.
    assert!(rewrite(
        &p,
        Edition::Station,
        &Change::UiPasswordSet {
            password: "un mot de passe".into(),
            current: String::new(),
        }
    )
    .is_err());
    let t = std::fs::read_to_string(&p).unwrap();
    std::fs::write(
        &p,
        if t.contains("[api]") {
            t.replace(
                "[api]",
                "[api]\nadmin_without_code = true\nlocal_without_code = true",
            )
        } else {
            format!("{t}\n[api]\nadmin_without_code = true\nlocal_without_code = true\n")
        },
    )
    .unwrap();
    assert!(
        Config::load(&p).unwrap().api.admin_without_code,
        "ancien réglage accepté"
    );
    rewrite(
        &p,
        Edition::Station,
        &Change::UiReadProtect { enabled: true },
    )
    .unwrap();
    let cfg = Config::load(&p).unwrap();
    assert!(cfg.api.user.is_some() && !cfg.api.admin_without_code && !cfg.api.local_without_code);
    assert_eq!(
        view(&cfg, Edition::Station, d.path())["login"]["read_protected"],
        true
    );
    rewrite(
        &p,
        Edition::Station,
        &Change::UiReadProtect { enabled: false },
    )
    .unwrap();
    assert!(Config::load(&p).unwrap().api.user.is_none());
    assert!(rewrite(
        &p,
        Edition::Station,
        &Change::UiReadProtect { enabled: false }
    )
    .is_err());

    // Filtres par caster.
    let caster = |drop: Vec<u16>, keep: Vec<u16>| Change::CasterSet {
        pipeline: "base".into(),
        index: Some(0),
        host: "caster.example.org".into(),
        port: 2101,
        mountpoint: "CLUB".into(),
        version: 2,
        user: None,
        password: None,
        name: None,
        tls: false,
        drop_types: drop,
        keep_types: keep,
        antenna: None,
    };
    rewrite(&p, Edition::Station, &caster(vec![1230], vec![])).unwrap();
    let v = view(&Config::load(&p).unwrap(), Edition::Station, d.path());
    assert_eq!(v["pipelines"][0]["outputs"][0]["drop_types"], json!([1230]));
    assert!(rewrite(&p, Edition::Station, &caster(vec![1230], vec![1230])).is_err());
    assert!(rewrite(&p, Edition::Station, &caster(vec![5000], vec![])).is_err());
    rewrite(&p, Edition::Station, &caster(vec![], vec![])).unwrap();
    assert!(!std::fs::read_to_string(&p).unwrap().contains("drop_types"));

    // Envoi RINEX : dépôt rclone sans identifiant.
    let rec = |push: &str| Change::RecordingSet {
        pipeline: "base".into(),
        index: None,
        kind: "rinex".into(),
        version: "3.05".into(),
        period: "hourly".into(),
        interval_s: 30.0,
        keep_days: 7,
        gzip: true,
        hatanaka: false,
        marker: None,
        dir: None,
        push: Some(push.into()),
    };
    assert!(
        rewrite(&p, Edition::Station, &rec(":sftp,pass=x:dir")).is_err(),
        "identifiants refusés"
    );
    rewrite(&p, Edition::Station, &rec("rgp:depot/CLUB")).unwrap();
    let v = view(&Config::load(&p).unwrap(), Edition::Station, d.path());
    let o = v["pipelines"][0]["outputs"]
        .as_array()
        .unwrap()
        .iter()
        .find(|o| o["kind"] == "rinex")
        .cloned()
        .unwrap();
    assert_eq!(o["push"], "rgp:depot/CLUB");

    // Copies : listées, remises (la copie est vérifiée ; la configuration du moment copiée).
    let copies = copies(&p);
    assert!(copies.len() >= 8, "{copies:?}");
    let oldest = copies.last().unwrap()["name"].as_str().unwrap().to_string();
    assert!(rewrite(
        &p,
        Edition::Station,
        &Change::ConfigRestore {
            name: "../etc/passwd".into()
        }
    )
    .is_err());
    assert!(rewrite(
        &p,
        Edition::Station,
        &Change::ConfigRestore {
            name: "station.toml.tmp".into()
        }
    )
    .is_err());
    let w = rewrite(
        &p,
        Edition::Station,
        &Change::ConfigRestore {
            name: oldest.clone(),
        },
    )
    .unwrap();
    assert!(w.what.contains(&oldest));
    assert_eq!(
        std::fs::read_to_string(&p).unwrap(),
        TOML,
        "copie d'origine remise"
    );
    std::fs::write(d.path().join("station.toml.cassee"), "pas du toml [").unwrap();
    assert!(rewrite(
        &p,
        Edition::Station,
        &Change::ConfigRestore {
            name: "station.toml.cassee".into()
        }
    )
    .is_err());
}

/// Mode base SSR (règle du propriétaire, 11/11) : le caster de Centipède rangé sur B (mosaic-X5)
/// passe sur A (UM980/UM982) ; la sortie vers le hub reste sur B.
#[test]
fn modele_ssr_range_centipede_sur_a_et_garde_le_hub_sur_b() {
    let text = "[station]\nname = \"x\"\n\
        [[pipeline]]\nid = \"septentrio-mosaic-x5\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:1\"\n\
        [[pipeline.output]]\nkind = \"ntrip\"\nhost = \"caster.centipede.fr\"\nmountpoint = \"EXA\"\npassword_file = \"secrets/c\"\nname = \"centipede\"\n\
        [[pipeline.output]]\nkind = \"ntrip\"\nhost = \"192.0.2.8\"\nmountpoint = \"EXA\"\npassword_file = \"secrets/h\"\nname = \"Hub de RTK Community\"\n\
        [[pipeline]]\nid = \"exa3-um980\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:2\"\n";
    let mut doc: DocumentMut = text.parse().unwrap();
    let cur = Config::parse(text).unwrap();
    apply(
        &mut doc,
        &Change::Model {
            model: "ssr".into(),
            a: "exa3-um980".into(),
            b: "septentrio-mosaic-x5".into(),
            group: None,
            id: None,
            priority: None,
        },
        &cur,
    )
    .unwrap();
    let c = Config::parse(&doc.to_string()).unwrap();
    let hosts = |i: usize| -> Vec<String> {
        c.pipelines[i]
            .outputs
            .iter()
            .filter_map(|o| match o {
                Output::Ntrip { host, .. } => Some(host.clone()),
                _ => None,
            })
            .collect()
    };
    assert_eq!(hosts(0), ["192.0.2.8"], "B garde la sortie vers le hub");
    assert_eq!(hosts(1), ["caster.centipede.fr"], "Centipède passe sur A");
    assert!(c.pipelines[0]
        .outputs
        .iter()
        .any(|o| matches!(o, Output::Rinex { .. })));
}

/// « Remettre » une copie : la confirmation montre les lignes qui partent et celles qui reviennent.
#[test]
fn differences_d_une_copie() {
    let d = tempfile::tempdir().unwrap();
    let p = d.path().join("station.toml");
    std::fs::write(&p, "[station]\nname = \"neuf\"\n[api]\n").unwrap();
    std::fs::write(
        d.path().join("station.toml.avant-1"),
        "[station]\nname = \"ancien\"\n[api]\n",
    )
    .unwrap();
    let diff = crate::settings::copy_diff(&p, "station.toml.avant-1").unwrap();
    assert_eq!(
        diff,
        vec![
            ('+', "name = \"ancien\"".to_string()),
            ('-', "name = \"neuf\"".to_string())
        ]
    );
    assert!(crate::settings::copy_diff(&p, "../etc/passwd").is_err());
}

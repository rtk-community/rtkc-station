#[test]
fn diagnostic_metadata_cannot_bypass_body_budget() {
    let large = "x".repeat(100_000);
    note_exchange(
        &large,
        "synthetic-token",
        &large,
        "/fixture-bounded-diagnostic",
        0,
        std::time::Instant::now(),
        Some(400),
        Some(&large),
        "{}",
    );
    let line = exchanges(400)
        .into_iter()
        .find(|v| v["path"] == "/fixture-bounded-diagnostic")
        .unwrap();
    assert!(line.to_string().len() < 1024);
    assert_eq!(line["code"], "champ omis : trop long");
    assert_eq!(exchange_metadata("éé", 3), "champ omis : trop long");
    assert_eq!(exchange_metadata("éé", 4), "éé");
    assert_eq!(exchange_metadata(&large, 2048), "champ omis : trop long");
}

#[test]
fn diagnostic_exchange_masks_echoed_authentication() {
    let token = "st1.fixture.synthetic-secret";
    let input = json!({"error":format!("Bearer {token}"), "nested":[{"access_token":"other-private-value", "password":"private-password", "url":"https://user:password@example.invalid/path"}], "count":42});
    let original = input.clone();
    let body = exchange_body(&input.to_string(), token);
    let text = body.to_string();
    for secret in [
        token,
        "other-private-value",
        "private-password",
        "user:password",
    ] {
        assert!(!text.contains(secret));
    }
    assert_eq!(body["count"], 42);
    assert_eq!(input, original); // le document opérationnel n'est pas modifié
    let mut key_echo = json!({(token): token});
    redact_exchange(&mut key_echo, token);
    assert!(!key_echo.to_string().contains(token));
    note_exchange(
        "http://127.0.0.1",
        token,
        "GET",
        "/fixture-redaction",
        0,
        std::time::Instant::now(),
        Some(401),
        Some(token),
        &input.to_string(),
    );
    let line = exchanges(400)
        .into_iter()
        .find(|v| v["path"] == "/fixture-redaction")
        .unwrap();
    assert!(!line.to_string().contains(token));
    let escaped = r#"{"error":"st1.fixture.synthetic-\u0073ecret"}"#;
    assert!(!exchange_body(escaped, token)
        .to_string()
        .contains("synthetic-secret"));
    assert!(!exchange_body(&format!("not json {token}"), token)
        .to_string()
        .contains(token));
    assert!(
        !exchange_body(&format!("{} {token}", "x".repeat(4096)), token)
            .to_string()
            .contains(token)
    );
}

#[test]
fn telemetrie_des_recepteurs_sans_adresse() {
    use crate::state::{InputStatus, PipelineStatus, Shared};
    use std::sync::{Arc, Mutex};
    let now = crate::state::now_ms();
    let mut p = PipelineStatus {
        id: "base".into(),
        position_declared: false,
        active_input: Some(1),
        inputs: vec![
            InputStatus::new("série /dev/ttyACM0 à 115200 bauds".into()),
            InputStatus::new("tcp 192.0.2.54:5019".into()),
        ],
        outputs: vec![],
        frames_out: 0,
        filtered: 0,
        rewritten: 0,
        injected: 0,
        standby_frames: 0,
        switches: 0,
        switch_times_ms: Vec::new(),
        types: Default::default(),
        obs: Default::default(),
        sky: vec![],
        sky_position: None,
        autonomous_position: None,
        antenna_group: None,
        complete: None,
    };
    p.note_switch(now - 2 * crate::state::SWITCH_WINDOW_MS);
    p.note_switch(now - 1_000);
    p.note_switch(now);
    let shared = Shared {
        edition: crate::Edition::Master,
        name: "essai".into(),
        started_ms: now,
        pipelines: vec![Arc::new(Mutex::new(p))],
        hub: vec![],
        corrections: vec![],
        advice_applied: vec![],
    };
    let body = super::telemetry_body(&shared, 0, "00000000-0000-0000-0000-000000000000");
    let r = &body["receiver"];
    assert_eq!(r["active_input"], 1);
    assert_eq!(r["active_kind"], "tcp");
    assert_eq!(r["inputs"], 2);
    assert_eq!(r["switches"], 3);
    assert_eq!(r["switches_last_hour"], 2);
    assert_eq!(r["crosscheck"], serde_json::json!([]));
    let text = body.to_string();
    assert!(
        !text.contains("192.168") && !text.contains("ttyACM"),
        "{text}"
    );
}

use super::*;

#[test]
fn metadonnees_de_l_antenne_reelle() {
    let mut c = crate::config::Config::parse(
        "[station]\nname = \"x\"\n[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:1\"\n[pipeline.station]\nantenna = \"AS-ANT3BCAL01 NONE\"\nantenna_height_m = 0.065\nreceiver = \"UM980\"\n",
    )
    .unwrap();
    let d = metadata_doc(&c.pipelines[0]).unwrap();
    assert_eq!(d["antenna"]["igs_type"], "AS-ANT3BCAL01");
    assert_eq!(d["antenna"]["radome"], "NONE");
    assert_eq!(d["antenna"]["arp_height_m"], 0.065);
    assert_eq!(d["receiver"]["model"], "UM980");
    c.pipelines[0].station.as_mut().unwrap().antenna = Some("ADVNULLANTENNA".into());
    assert!(metadata_doc(&c.pipelines[0]).is_none());
    c.pipelines[0].station.as_mut().unwrap().antenna = Some("TWIVSP6037L".into());
    assert_eq!(
        metadata_doc(&c.pipelines[0]).unwrap()["antenna"]["radome"],
        "NONE"
    );
}

#[test]
fn adresses_du_hub() {
    assert!(check_url("https://192.0.2.8:8443").unwrap().0);
    assert!(!check_url("http://127.0.0.1:18080").unwrap().0);
    assert!(
        check_url("http://192.0.2.8:8080").is_err(),
        "HTTP hors boucle locale"
    );
    assert!(check_url("https://hub.example.org:8443").unwrap().0);
    for bad in [
        "http://hub.example.org",
        "https://localhost",
        "https://hub.example.org.",
        "https://bad_label.example.org",
        "https://hub.example.org:0",
    ] {
        assert!(check_url(bad).is_err(), "unsafe DNS origin admitted");
    }
    assert!(check_url("https://[::1]:8443").unwrap().0);
    assert!(check_url("ftp://127.0.0.1").is_err());
}

#[test]
fn dns_origin_does_not_enable_implicit_trust() {
    let dir = tempfile::tempdir().unwrap();
    std::fs::write(dir.path().join("token"), "st1.synthetic.fixture").unwrap();
    let mut cfg: HubConfig = serde_json::from_value(json!({
        "url":"https://hub.example.org:8443", "token_file":"token"
    }))
    .unwrap();
    assert!(
        Client::new(&cfg, dir.path()).is_err(),
        "DNS does not waive the pinned CA"
    );
    cfg.ca_file = Some("invalid-ca.pem".into());
    std::fs::write(dir.path().join("invalid-ca.pem"), "not a certificate").unwrap();
    assert!(
        Client::new(&cfg, dir.path()).is_err(),
        "invalid CA must not fall back to system roots"
    );
}

#[test]
fn hub_authority_cannot_differ_from_http_parser() {
    for bad in [
        "http://[::1]@example.invalid",
        "https://[::1]@example.invalid:8443",
        "http://127.0.0.1:80@192.0.2.1",
        "https://user:password@192.0.2.1",
        "https://192.0.2.1/path",
        "https://192.0.2.1?token=fixture",
        "https://192.0.2.1#fragment",
        "http://127.0.0.1\\@example.invalid",
        "http://127.0.0.1\n",
    ] {
        assert!(check_url(bad).is_err(), "ambiguous Hub URL admitted: {bad}");
    }
}

fn err(http: u16, retryable: bool, after: Option<u64>) -> CallError {
    CallError {
        http: Some(http),
        code: "x".into(),
        message: String::new(),
        retryable,
        retry_after_s: after,
        body: Value::Null,
    }
}

#[test]
fn reculs_du_document_7() {
    assert_eq!(
        retry_delay(&err(401, false, None), 0, 1.0),
        Some(Duration::from_secs(600))
    );
    assert_eq!(retry_delay(&err(422, false, None), 0, 1.0), None);
    assert_eq!(
        retry_delay(&err(503, true, None), 0, 1.0),
        Some(Duration::from_secs(2))
    );
    assert_eq!(
        retry_delay(&err(503, true, None), 3, 1.0),
        Some(Duration::from_secs(16))
    );
    assert_eq!(
        retry_delay(&err(503, true, None), 20, 1.0),
        Some(Duration::from_secs(300))
    );
    // Retry-After prime sur la gigue.
    assert_eq!(
        retry_delay(&err(429, true, Some(40)), 0, 0.5),
        Some(Duration::from_secs(40))
    );
}

/// Erreur enveloppante, comme celles de reqwest et d'hyper autour de l'erreur d'entrée-sortie.
#[derive(Debug)]
struct Transport(std::io::Error);

impl std::fmt::Display for Transport {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str("error sending request")
    }
}

impl std::error::Error for Transport {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        Some(&self.0)
    }
}

#[test]
fn certificat_refuse_distingue_d_une_panne_de_reseau() {
    use rustls::CertificateError as C;
    // rustls arrive enveloppé dans deux io::Error (tokio-rustls puis hyper-rustls), elles-mêmes
    // sous les erreurs d'hyper et de reqwest.
    let tls = |why: C| {
        Transport(std::io::Error::other(std::io::Error::new(
            std::io::ErrorKind::InvalidData,
            rustls::Error::InvalidCertificate(why),
        )))
    };
    assert!(certificate_refusal(&std::io::Error::new(
        std::io::ErrorKind::InvalidData,
        rustls::Error::InvalidCertificate(C::UnknownIssuer),
    ))
    .is_some());
    for (why, expected) in [
        (C::UnknownIssuer, "autorité de certification enregistrée"),
        (C::BadSignature, "autorité de certification enregistrée"),
        (C::NotValidForName, "adresse utilisée"),
        (C::Expired, "expiré"),
        (C::NotValidYet, "pas encore valable"),
        (C::Revoked, "invalide"),
    ] {
        let reason = certificate_refusal(&tls(why)).expect("certificat refusé reconnu");
        assert!(reason.contains(expected), "{reason}");
        assert!(reason.starts_with("certificat du hub refusé"), "{reason}");
    }
    // Hub injoignable, tunnel coupé, délai dépassé, autre alerte TLS : pas un refus de certificat.
    for other in [
        std::io::Error::new(std::io::ErrorKind::ConnectionRefused, "connexion refusée"),
        std::io::Error::new(std::io::ErrorKind::TimedOut, "délai dépassé"),
        std::io::Error::new(
            std::io::ErrorKind::InvalidData,
            rustls::Error::HandshakeNotComplete,
        ),
    ] {
        assert!(certificate_refusal(&Transport(other)).is_none());
    }
}

#[test]
fn etat_de_la_liaison_selon_la_cause() {
    let call = |http: Option<u16>, code: &str| CallError {
        http,
        code: code.into(),
        message: String::new(),
        retryable: true,
        retry_after_s: None,
        body: Value::Null,
    };
    // Tunnel coupé ou hub arrêté : reprise automatique, pas une erreur à traiter.
    assert_eq!(link_state(&call(None, "network")), "retry");
    assert_eq!(link_state(&call(Some(503), "unavailable")), "retry");
    // Certificat étranger à l'AC enregistrée : signalé comme une erreur, essais poursuivis.
    assert_eq!(link_state(&call(None, "certificate")), "error");
    // Le hub répond et accepte le jeton, mais n'a pas encore analysé le flux de la base (base
    // tout juste appairée, QC pas encore passé) : la liaison marche, ce n'est pas « injoignable ».
    assert_eq!(link_state(&call(Some(409), "no_observation")), "ok");
    assert_eq!(link_state(&call(Some(409), "generation_mismatch")), "retry");
    // Jeton révoqué ou expiré.
    assert_eq!(link_state(&call(Some(401), "token_revoked")), "refused");
    assert_eq!(link_state(&call(Some(403), "scope_missing")), "refused");
    // Certificat refusé : nouvel essai avec recul (2 s à 5 min), comme une panne de réseau.
    let d = retry_delay(&call(None, "certificate"), 0, 1.0).unwrap();
    assert_eq!(d, Duration::from_secs(2));
    assert_eq!(
        retry_delay(&call(None, "network"), 30, 1.0).unwrap(),
        Duration::from_secs(300)
    );
}

/// Mode base SSR : déclaré seulement pour le récepteur B (groupe d'antenne partagé, RINEX), et
/// seulement à un hub qui l'annonce.
#[test]
fn ssr_mode_declare_pour_le_recepteur_b_et_seulement_si_annonce() {
    let c = crate::config::Config::parse(
        "[station]\nname = \"x\"\n\
         [[pipeline]]\nid = \"a\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:1\"\n[pipeline.station]\nantenna_group = \"toit\"\n\
         [[pipeline]]\nid = \"b\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:2\"\n[pipeline.station]\nantenna_group = \"toit\"\nantenna = \"TRM59800.00 SCIS\"\n[[pipeline.output]]\nkind = \"rinex\"\ndir = \"rinex\"\n",
    )
    .unwrap();
    assert!(!ssr_mode(&c, &c.pipelines[0]), "A : pas de RINEX");
    assert!(ssr_mode(&c, &c.pipelines[1]));
    let st: HubHandle = Default::default();
    let doc = serde_json::json!({"antenna": {}, "ssr_mode": true});
    assert!(
        gate_metadata(&doc, &st).get("ssr_mode").is_none(),
        "hub d'avant : rien"
    );
    st.recover().resources.insert(
        "meta",
        Resource {
            fetched_ms: 0,
            stale_after_s: None,
            body: serde_json::json!({"station_features": ["ssr_mode"]}),
        },
    );
    assert_eq!(gate_metadata(&doc, &st)["ssr_mode"], true);
}

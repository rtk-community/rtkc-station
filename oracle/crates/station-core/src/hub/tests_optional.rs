use super::*;

#[tokio::test]
async fn malformed_resource_paths_never_open_a_connection() {
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let base = format!("http://{}", listener.local_addr().unwrap());
    let client = Client {
        http: reqwest::Client::new(),
        base: base.clone(),
        token: "st1.synthetic.fixture".into(),
    };
    for path in [
        "@example.invalid/file",
        "//example.invalid/file",
        "http://example.invalid/file",
        "\\example.invalid/file",
        "/path#fragment",
        "/path\n",
    ] {
        assert_eq!(
            client.get(path).await.unwrap_err().code,
            "invalid_resource_url"
        );
        assert!(client.get_bytes(path, 0, 1).await.is_err());
    }
    let parsed = client
        .resource_url("/api/v1/station/events?after=12")
        .unwrap();
    assert_eq!(
        parsed.as_str(),
        format!("{base}/api/v1/station/events?after=12")
    );
    assert!(
        tokio::time::timeout(Duration::from_millis(30), listener.accept())
            .await
            .is_err()
    );
}

#[tokio::test]
async fn erreurs_expurgees_mais_succes_intact() {
    let token = "st1.fixture-sensitive-token";
    let body = json!({"code":"scope_missing", "error":format!("Bearer {token}"),
        "nested":{"station_token":"nested-sensitive", "smtp_password":"smtp-sensitive"}});
    for status in [200, 403] {
        let text = body.to_string();
        let reply = format!(
            "HTTP/1.1 {status} Test\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{text}",
            text.len()
        );
        let (base, task) = reply_server(reply.into_bytes()).await;
        let client = Client {
            http: reqwest::Client::new(),
            base,
            token: token.into(),
        };
        let result = client.get("/fixture").await;
        task.await.unwrap();
        if status == 200 {
            assert_eq!(result.unwrap(), body);
        } else {
            let e = result.unwrap_err();
            for rendered in [
                e.to_string(),
                e.body.to_string(),
                optional_unavailable("update", &e).unwrap().to_string(),
            ] {
                for secret in [token, "nested-sensitive", "smtp-sensitive"] {
                    assert!(!rendered.contains(secret));
                }
            }
        }
    }
}

async fn reply_server(reply: Vec<u8>) -> (String, tokio::task::JoinHandle<()>) {
    use tokio::io::{AsyncReadExt, AsyncWriteExt};
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let address = format!("http://{}", listener.local_addr().unwrap());
    let task = tokio::spawn(async move {
        let (mut stream, _) = listener.accept().await.unwrap();
        let mut request = Vec::new();
        while !request.ends_with(b"\r\n\r\n") && request.len() < 4096 {
            let mut byte = [0];
            if stream.read(&mut byte).await.unwrap() == 0 {
                return;
            }
            request.extend_from_slice(&byte);
        }
        let _ = stream.write_all(&reply).await;
    });
    (address, task)
}

#[tokio::test]
async fn binary_replies_obey_size_and_range_before_accumulation() {
    for (reply, from, expected, ok) in [
        ("HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\nabc", 0, 3, true),
        ("HTTP/1.1 200 OK\r\nContent-Length: 999999999\r\n\r\n", 0, 3, false),
        ("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\nabcd\r\n0\r\n\r\n", 0, 3, false),
        ("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 3-5/6\r\nContent-Length: 3\r\n\r\ndef", 3, 6, true),
        ("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-2/6\r\nContent-Length: 3\r\n\r\nabc", 3, 6, false),
        ("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 3-5/7\r\nContent-Length: 3\r\n\r\ndef", 3, 6, false),
        ("HTTP/1.1 206 Partial Content\r\nContent-Length: 3\r\n\r\ndef", 3, 6, false),
        ("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 3-5/6\r\nContent-Length: 2\r\n\r\nde", 3, 6, false),
        ("HTTP/1.1 204 No Content\r\nContent-Length: 0\r\n\r\n", 0, 3, false),
    ] {
        let (base, task) = reply_server(reply.as_bytes().to_vec()).await;
        let client = Client {http:reqwest::Client::new(), base, token:"st1.synthetic.fixture".into()};
        assert_eq!(client.get_bytes("/binary", from, expected).await.is_ok(), ok, "{reply}");
        task.await.unwrap();
    }
}

#[tokio::test]
async fn binary_download_resumes_correctly_and_incomplete_successes_are_finite() {
    use tokio::io::{AsyncReadExt, AsyncWriteExt};
    for resume in [true, false] {
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let base = format!("http://{}", listener.local_addr().unwrap());
        let server = tokio::spawn(async move {
            let count = if resume { 2 } else { 5 };
            for n in 0..count {
                let (mut stream, _) = listener.accept().await.unwrap();
                let mut request = Vec::new();
                while !request.ends_with(b"\r\n\r\n") {
                    let mut b = [0];
                    assert_eq!(stream.read(&mut b).await.unwrap(), 1);
                    request.push(b[0]);
                    assert!(request.len() < 4096);
                }
                if n > 0 {
                    assert!(String::from_utf8_lossy(&request)
                        .to_ascii_lowercase()
                        .contains("range: bytes=3-"));
                }
                let reply = if resume && n == 1 {
                    b"HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 3-7/8\r\nContent-Length: 5\r\nConnection: close\r\n\r\ndefgh".as_slice()
                } else {
                    b"HTTP/1.1 200 OK\r\nContent-Length: 3\r\nConnection: close\r\n\r\nabc"
                        .as_slice()
                };
                stream.write_all(reply).await.unwrap();
            }
            count
        });
        let client = Client {
            http: reqwest::Client::new(),
            base,
            token: "st1.synthetic.fixture".into(),
        };
        let result = tokio::time::timeout(
            Duration::from_secs(3),
            crate::update::download(&client, "/binary", 8),
        )
        .await
        .unwrap();
        if resume {
            assert_eq!(result.unwrap(), b"abcdefgh");
        } else {
            assert!(result.unwrap_err().contains("cinq réponses"));
        }
        assert_eq!(server.await.unwrap(), if resume { 2 } else { 5 });
    }
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let client = Client {
        http: reqwest::Client::new(),
        base: format!("http://{}", listener.local_addr().unwrap()),
        token: "st1.synthetic.fixture".into(),
    };
    for size in [0, crate::update::MAX_BINARY_BYTES + 1, u64::MAX] {
        assert!(crate::update::download(&client, "/binary", size)
            .await
            .is_err());
    }
    assert!(
        tokio::time::timeout(Duration::from_millis(30), listener.accept())
            .await
            .is_err()
    );
}

#[tokio::test]
async fn reponses_json_bornees_meme_sans_content_length() {
    for (reply, limit, expected) in [
        (b"HTTP/1.1 200 OK\r\nContent-Length: 7\r\n\r\n{\"a\":1}".to_vec(), 7, None),
        (b"HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\n".to_vec(), 8, Some("response_too_large")),
        (b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\n12345\r\n4\r\n6789\r\n0\r\n\r\n".to_vec(), 8, Some("response_too_large")),
        (b"HTTP/1.1 200 OK\r\nContent-Length: 7\r\n\r\n{}".to_vec(), 8, Some("response_incomplete")),
    ] {
        let (base, server) = reply_server(reply).await;
        let response = reqwest::Client::new().get(base).timeout(Duration::from_secs(2)).send().await.unwrap();
        let result = bounded_response(response, limit).await;
        assert_eq!(result.as_ref().err().copied(), expected);
        if expected.is_none() { assert_eq!(result.unwrap(), b"{\"a\":1}"); }
        server.await.unwrap();
    }
}

#[tokio::test]
async fn succes_http_sans_json_refuse() {
    let (base, server) =
        reply_server(b"HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nhtml".to_vec()).await;
    let client = Client {
        http: reqwest::Client::new(),
        base,
        token: "st1.test.synthetic".into(),
    };
    assert_eq!(
        client.get("/api/v1/station/status").await.unwrap_err().code,
        "invalid_json"
    );
    server.await.unwrap();
}

#[test]
fn curseur_evenements_avance_seulement_sans_trou() {
    let page = json!({"hub_instance_id":"test-instance", "oldest_available_seq":1,
        "last_seq":4, "next_after":3, "events":[{"seq":2,"type":"state_changed"},{"seq":3,"type":"advice_changed"}]});
    assert_eq!(validate_event_page(&page, 1), Ok(3));
    for (key, value) in [
        ("next_after", json!(4)),
        ("next_after", json!(0)),
        ("last_seq", json!(2)),
        ("oldest_available_seq", json!(3)),
        ("hub_instance_id", Value::Null),
        ("hub_instance_id", json!("")),
        ("events", json!([])),
        ("events", json!([{"seq":3,"type":"gap"}])),
        (
            "events",
            json!([{"seq":2,"type":"duplicate"},{"seq":2,"type":"duplicate"}]),
        ),
    ] {
        let mut bad = page.clone();
        bad[key] = value;
        assert!(validate_event_page(&bad, 1).is_err(), "{bad}");
    }
    let empty = json!({"hub_instance_id":"test-instance", "oldest_available_seq":1,
        "last_seq":0, "next_after":0, "events":[]});
    assert_eq!(validate_event_page(&empty, 0), Ok(0));
    assert!(validate_event_page(&empty, -1).is_err());
    let maximum = json!({"hub_instance_id":"test-instance", "oldest_available_seq":1,
        "last_seq":i64::MAX, "next_after":i64::MAX, "events":[]});
    assert_eq!(validate_event_page(&maximum, i64::MAX), Ok(i64::MAX));
}

#[test]
fn resynchronisation_exige_des_bornes_et_une_instance() {
    let valid = json!({"oldest_available_seq":12, "last_seq":20, "hub_instance_id":"instance"});
    assert_eq!(resync_cursor(&valid).unwrap().after, 11);
    for (key, value) in [
        ("oldest_available_seq", json!(i64::MIN)),
        ("oldest_available_seq", json!(0)),
        ("oldest_available_seq", json!(22)),
        ("last_seq", json!(-1)),
        ("last_seq", Value::Null),
        ("hub_instance_id", Value::Null),
        ("hub_instance_id", json!("")),
    ] {
        let mut bad = valid.clone();
        bad[key] = value;
        assert!(resync_cursor(&bad).is_none(), "{bad}");
    }
    let empty = json!({"oldest_available_seq":1,"last_seq":0,"hub_instance_id":"instance"});
    assert_eq!(resync_cursor(&empty).unwrap().after, 0);
}

#[test]
fn curseur_local_borne_et_identifie() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("cursor.json");
    assert_eq!(load_cursor(&path).after, 0);
    for text in [
        r#"{"after":-1,"hub_instance_id":"h"}"#,
        r#"{"after":12,"hub_instance_id":null}"#,
        r#"{"after":12,"hub_instance_id":""}"#,
        "not json",
    ] {
        std::fs::write(&path, text).unwrap();
        assert!(load_cursor_checked(&path).is_none());
    }
    std::fs::write(&path, vec![b' '; 1025]).unwrap();
    assert!(load_cursor_checked(&path).is_none());
    std::fs::write(&path, r#"{"after":12,"hub_instance_id":"h"}"#).unwrap();
    assert_eq!(load_cursor(&path).after, 12);
    #[cfg(unix)]
    {
        use std::os::unix::fs::symlink;
        let link = dir.path().join("link");
        symlink(&path, &link).unwrap();
        assert!(load_cursor_checked(&link).is_none());
        let fifo = dir.path().join("fifo");
        let cpath = std::ffi::CString::new(fifo.as_os_str().as_encoded_bytes()).unwrap();
        assert_eq!(unsafe { libc::mkfifo(cpath.as_ptr(), 0o600) }, 0);
        assert!(load_cursor_checked(&fifo).is_none());
    }
    assert!(load_cursor_checked(dir.path()).is_none());
}

#[tokio::test]
async fn curseur_avance_seulement_apres_enregistrement() {
    let dir = tempfile::tempdir().unwrap();
    let path = dir.path().join("cursor.json");
    let state = Arc::new(Mutex::new(HubStatus::default()));
    let mut cur = Cursor {
        after: 4,
        hub_instance_id: Some("h".into()),
    };
    save_cursor(&path, &cur).unwrap();
    let next = || Cursor {
        after: 5,
        hub_instance_id: Some("h".into()),
    };
    // Rename over a directory fails; the old in-memory cursor stays usable.
    let obstacle = dir.path().join("obstacle");
    std::fs::create_dir(&obstacle).unwrap();
    assert!(!persist_cursor(&obstacle, &mut cur, next(), &state).await);
    assert_eq!(cur.after, 4);
    assert_eq!(load_cursor(&path).after, 4);
    assert_eq!(state.lock().unwrap().events_state, "error");
    assert!(state.lock().unwrap().resync);
    assert!(persist_cursor(&path, &mut cur, next(), &state).await);
    assert_eq!(cur.after, 5);
    assert_eq!(load_cursor(&path).after, 5);
    assert_eq!(std::fs::read_dir(dir.path()).unwrap().count(), 2);
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        assert_eq!(
            std::fs::metadata(&path).unwrap().permissions().mode() & 0o777,
            0o600
        );
    }
}

fn err(http: u16, code: &str) -> CallError {
    CallError {
        http: Some(http),
        code: code.into(),
        message: "refusé".into(),
        retryable: false,
        retry_after_s: None,
        body: Value::Null,
    }
}

#[test]
fn ressource_facultative_refusee_sans_couper_la_liaison() {
    let v = optional_unavailable("update", &err(403, "vpn_required")).unwrap();
    assert_eq!(v["unavailable"], "vpn_required");
    assert!(optional_unavailable("receiver_update", &err(403, "scope_missing")).is_some());
    // Ailleurs, ou pour une autre raison : erreur ordinaire (jeton révoqué, etc.).
    assert!(optional_unavailable("status", &err(403, "vpn_required")).is_none());
    assert!(optional_unavailable("update", &err(403, "token_revoked")).is_none());
    assert!(optional_unavailable("update", &err(500, "vpn_required")).is_none());
    // Contexte du réseau : un hub qui ne le connaît pas (404) ne gêne pas la liaison.
    assert!(optional_unavailable("fleet_context", &err(404, "not_found")).is_some());
    assert!(optional_unavailable("status", &err(404, "not_found")).is_none());
}

//! NTRIP sur TLS : un petit caster TLS local (AC d'essai) sert un abonnement et accepte une source.

use std::sync::Arc;

use ntrip::{Client, Endpoint, NtripError, Source, Version};
use rcgen::{BasicConstraints, CertificateParams, IsCa, Issuer, KeyPair};
use rustls::pki_types::{CertificateDer, PrivateKeyDer, PrivatePkcs8KeyDer};
use tokio::io::{AsyncReadExt, AsyncWriteExt};

/// AC d'essai et certificat serveur pour `localhost` ; rend (AC en PEM, accepteur TLS).
fn pki() -> (String, tokio_rustls::TlsAcceptor) {
    let ca_key = KeyPair::generate().unwrap();
    let mut ca = CertificateParams::new(Vec::<String>::new()).unwrap();
    ca.is_ca = IsCa::Ca(BasicConstraints::Unconstrained);
    let ca_cert = ca.self_signed(&ca_key).unwrap();
    let key = KeyPair::generate().unwrap();
    let p = CertificateParams::new(vec!["localhost".to_string()]).unwrap();
    let issuer = Issuer::from_ca_cert_pem(&ca_cert.pem(), &ca_key).unwrap();
    let cert = p.signed_by(&key, &issuer).unwrap();
    #[expect(deprecated, reason = "même moteur que le client essayé (ring)")]
    let fournisseur = rustls::crypto::ring::default_provider();
    let cfg = rustls::ServerConfig::builder_with_provider(Arc::new(fournisseur))
        .with_safe_default_protocol_versions()
        .unwrap()
        .with_no_client_auth()
        .with_single_cert(
            vec![CertificateDer::from(cert.der().to_vec())],
            PrivateKeyDer::Pkcs8(PrivatePkcs8KeyDer::from(key.serialize_der())),
        )
        .unwrap();
    (
        ca_cert.pem(),
        tokio_rustls::TlsAcceptor::from(Arc::new(cfg)),
    )
}

/// Caster TLS d'une connexion : lit l'en-tête, répond 200, puis sert `send` ou lit ce qu'on lui pousse.
async fn caster(send: &'static [u8]) -> (u16, String, tokio::task::JoinHandle<(String, Vec<u8>)>) {
    let (ca, acc) = pki();
    let l = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let port = l.local_addr().unwrap().port();
    let h = tokio::spawn(async move {
        let (s, _) = l.accept().await.unwrap();
        let Ok(mut t) = acc.accept(s).await else {
            return (String::new(), vec![]);
        };
        let mut head = Vec::new();
        let mut b = [0u8; 1];
        while !head.ends_with(b"\r\n\r\n") {
            if t.read(&mut b).await.unwrap_or(0) == 0 {
                break;
            }
            head.push(b[0]);
        }
        t.write_all(b"HTTP/1.1 200 OK\r\nContent-Type: gnss/data\r\n\r\n")
            .await
            .unwrap();
        t.write_all(send).await.unwrap();
        t.flush().await.unwrap();
        let mut got = vec![0u8; 64];
        let n = if send.is_empty() {
            t.read(&mut got).await.unwrap_or(0)
        } else {
            0
        };
        let _ = t.shutdown().await;
        (
            String::from_utf8_lossy(&head).to_string(),
            got[..n].to_vec(),
        )
    });
    (port, ca, h)
}

#[tokio::test]
async fn abonnement_tls_avec_ac_privee() {
    let (port, ca, h) = caster(b"\xd3\x00\x00RTCM").await;
    let ep = Endpoint::new("localhost", port)
        .with_auth("u", "p")
        .with_tls(Some(ca.into_bytes()));
    let mut c = Client::connect(&ep, "IGS03", Version::V2, None)
        .await
        .unwrap();
    let mut buf = [0u8; 16];
    let n = c.read(&mut buf).await.unwrap();
    assert_eq!(&buf[..n], b"\xd3\x00\x00RTCM");
    let (head, _) = h.await.unwrap();
    assert!(head.starts_with("GET /IGS03 HTTP/1.1"), "{head}");
    assert!(head.contains("Authorization: Basic"), "{head}");
}

#[tokio::test]
async fn certificat_non_reconnu_refuse() {
    let (port, _ca, _h) = caster(b"").await;
    // Autorités publiques seulement : l'AC d'essai n'en fait pas partie.
    let ep = Endpoint::new("localhost", port).with_tls(None);
    match Client::connect(&ep, "IGS03", Version::V2, None).await {
        Err(NtripError::Tls(m)) => assert!(m.to_lowercase().contains("cert"), "{m}"),
        Err(e) => panic!("erreur inattendue : {e}"),
        Ok(_) => panic!("certificat inconnu accepté"),
    }
}

#[tokio::test]
async fn source_tls() {
    let (port, ca, h) = caster(b"").await;
    let ep = Endpoint::new("localhost", port)
        .with_auth("STA", "secret")
        .with_tls(Some(ca.into_bytes()));
    let mut s = Source::connect(&ep, "STA", Version::V2).await.unwrap();
    s.send(b"flux").await.unwrap();
    drop(s);
    let (head, got) = h.await.unwrap();
    assert!(head.starts_with("POST /STA HTTP/1.1"), "{head}");
    assert!(head.contains("Transfer-Encoding: chunked"), "{head}");
    // NTRIP 2 : corps par blocs.
    assert_eq!(got, b"4\r\nflux\r\n");
}

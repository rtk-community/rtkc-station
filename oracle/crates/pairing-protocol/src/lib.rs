//! Contrat 20 : primitives de preuve uniquement, sans route ni émission de jeton.
//! Proof primitives only; no HTTP route or token issuance is enabled.
use axum::http::HeaderMap;
use base64::Engine;
const B64: base64::engine::GeneralPurpose = base64::engine::general_purpose::STANDARD;

fn sha256(b: &[u8]) -> [u8; 32] {
    let d = ring::digest::digest(&ring::digest::SHA256, b);
    let mut o = [0u8; 32];
    o.copy_from_slice(d.as_ref());
    o
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

/// Base 32 de Crockford (sans I, L, O, U).
const CROCKFORD: &[u8; 32] = b"0123456789ABCDEFGHJKMNPQRSTVWXYZ";

/// Code du § 20.2 : 40 premiers bits de l'empreinte, deux groupes de 4.
pub fn code(
    ca_fp: &str,
    station_pub: &str,
    station_nonce: &str,
    hub_nonce: &str,
) -> Result<String, &'static str> {
    // Accept exactly the existing Hub AA:BB format or contract hex, never arbitrary filtering.
    let fingerprint = if ca_fp.len() == 95
        && ca_fp
            .split(':')
            .all(|b| b.len() == 2 && b.bytes().all(|c| c.is_ascii_hexdigit()))
    {
        ca_fp.replace(':', "")
    } else if ca_fp.len() == 64 && ca_fp.bytes().all(|c| c.is_ascii_hexdigit()) {
        ca_fp.to_owned()
    } else {
        return Err("invalid CA fingerprint");
    };
    parse_pub(station_pub).ok_or("invalid station public key")?;
    for nonce in [station_nonce, hub_nonce] {
        let decoded = B64.decode(nonce).map_err(|_| "invalid nonce")?;
        if decoded.len() != 16 || B64.encode(&decoded) != nonce {
            return Err("invalid nonce");
        }
    }
    let fp = fingerprint.to_ascii_lowercase();
    let h = sha256(
        format!("rtkc-pairing-v1\n{fp}\n{station_pub}\n{station_nonce}\n{hub_nonce}").as_bytes(),
    );
    let mut bits: u64 = 0;
    for b in &h[..5] {
        bits = (bits << 8) | *b as u64;
    }
    let s: String = (0..8)
        .rev()
        .map(|i| CROCKFORD[((bits >> (i * 5)) & 31) as usize] as char)
        .collect();
    Ok(format!("{}-{}", &s[..4], &s[4..]))
}

/// Clé publique `ed25519:<base64>` (32 octets).
pub fn parse_pub(s: &str) -> Option<Vec<u8>> {
    let b = B64.decode(s.strip_prefix("ed25519:")?).ok()?;
    (b.len() == 32).then_some(b)
}

/// Vérifie la signature d'une requête de la Station (§ 20.4).
pub fn verify_request(
    pubkey: &[u8],
    method: &str,
    path: &str,
    body: &[u8],
    h: &HeaderMap,
    now: i64,
) -> Result<(), &'static str> {
    let t: i64 = h
        .get("x-pairing-time")
        .and_then(|v| v.to_str().ok())
        .and_then(|v| v.trim().parse().ok())
        .ok_or("X-Pairing-Time absent")?;
    if now.abs_diff(t) > 120 {
        return Err("horloge de la Station décalée de plus de 2 min");
    }
    let sig = h
        .get("x-pairing-signature")
        .and_then(|v| v.to_str().ok())
        .and_then(|v| B64.decode(v.trim()).ok())
        .ok_or("X-Pairing-Signature absente")?;
    let msg = format!("rtkc-pairing-v1 {method} {path} {t} {}", hex(&sha256(body)));
    ring::signature::UnparsedPublicKey::new(&ring::signature::ED25519, pubkey)
        .verify(msg.as_bytes(), &sig)
        .map_err(|_| "signature invalide")
}

#[cfg(test)]
mod tests {
    use super::*;
    use ring::signature::{Ed25519KeyPair, KeyPair};

    fn signed(t: i64) -> (Vec<u8>, HeaderMap) {
        let key = Ed25519KeyPair::from_seed_unchecked(&[42; 32]).unwrap();
        let body = b"{}";
        let msg = format!(
            "rtkc-pairing-v1 POST /api/v1/pairing/pr1.test/confirm {t} {}",
            hex(&sha256(body))
        );
        let mut h = HeaderMap::new();
        h.insert("x-pairing-time", t.to_string().parse().unwrap());
        h.insert(
            "x-pairing-signature",
            B64.encode(key.sign(msg.as_bytes()).as_ref())
                .parse()
                .unwrap(),
        );
        (key.public_key().as_ref().to_vec(), h)
    }

    #[test]
    fn code_refuses_malformed_identity_instead_of_silently_filtering() {
        let fp = "ab".repeat(32);
        let key = format!("ed25519:{}", B64.encode([42; 32]));
        let nonce = B64.encode([1; 16]);
        let good = code(&fp, &key, &nonce, &nonce).unwrap();
        assert_eq!(
            code(&vec!["AB"; 32].join(":"), &key, &nonce, &nonce).unwrap(),
            good
        );
        assert_eq!(good, "G704-5RRN"); // Independent Python hashlib/Crockford vector.
        assert_eq!(
            code(&fp.to_uppercase(), &key, &nonce, &nonce).unwrap(),
            good
        );
        for bad in ["".to_owned(), format!("{fp}!"), "z".repeat(64)] {
            assert!(code(&bad, &key, &nonce, &nonce).is_err());
        }
        assert!(code(&fp, "ed25519:AA==", &nonce, &nonce).is_err());
        assert!(code(&fp, &key, "AA==", &nonce).is_err());
    }

    /// Une machine intercalée change au moins un élément (son AC, sa clé ou un aléa) : le code
    /// affiché d'un côté n'est plus celui de l'autre.
    #[test]
    fn code_depends_on_every_bound_element() {
        let fp = "ab".repeat(32);
        let key = |b: u8| format!("ed25519:{}", B64.encode([b; 32]));
        let nonce = |b: u8| B64.encode([b; 16]);
        let good = code(&fp, &key(42), &nonce(1), &nonce(2)).unwrap();
        for other in [
            code(&"cd".repeat(32), &key(42), &nonce(1), &nonce(2)), // autre AC
            code(&fp, &key(43), &nonce(1), &nonce(2)),              // autre clé de Station
            code(&fp, &key(42), &nonce(3), &nonce(2)),              // autre aléa de la Station
            code(&fp, &key(42), &nonce(1), &nonce(3)),              // autre aléa du hub
            code(&fp, &key(42), &nonce(2), &nonce(1)),              // aléas échangés
        ] {
            assert_ne!(other.unwrap(), good);
        }
        // Forme affichée : deux groupes de quatre, alphabet de Crockford (ni I, L, O, U).
        assert_eq!(good.len(), 9);
        assert!(good.bytes().enumerate().all(|(i, c)| if i == 4 {
            c == b'-'
        } else {
            CROCKFORD.contains(&c)
        }));
    }

    #[test]
    fn clock_window_inclusive_and_overflow_safe() {
        for now in [i64::MIN, 0, 1_800_000_000, i64::MAX] {
            for delta in [-121i64, -120, 0, 120, 121] {
                if let Some(t) = now.checked_add(delta) {
                    let (key, h) = signed(t);
                    let result = verify_request(
                        &key,
                        "POST",
                        "/api/v1/pairing/pr1.test/confirm",
                        b"{}",
                        &h,
                        now,
                    );
                    assert_eq!(result.is_ok(), delta.unsigned_abs() <= 120);
                }
            }
        }
        for (now, t) in [(i64::MIN, i64::MAX), (i64::MAX, i64::MIN), (0, i64::MIN)] {
            let (key, h) = signed(t);
            assert!(verify_request(
                &key,
                "POST",
                "/api/v1/pairing/pr1.test/confirm",
                b"{}",
                &h,
                now
            )
            .is_err());
        }
    }

    #[test]
    fn signature_binds_method_path_body_and_time() {
        let (key, h) = signed(1000);
        for (method, path, body) in [
            ("GET", "/api/v1/pairing/pr1.test/confirm", b"{}".as_slice()),
            (
                "POST",
                "/api/v1/pairing/pr1.other/confirm",
                b"{}".as_slice(),
            ),
            (
                "POST",
                "/api/v1/pairing/pr1.test/confirm",
                b"{ }".as_slice(),
            ),
        ] {
            assert!(verify_request(&key, method, path, body, &h, 1000).is_err());
        }
        let mut changed = h.clone();
        changed.insert("x-pairing-time", "1001".parse().unwrap());
        assert!(verify_request(
            &key,
            "POST",
            "/api/v1/pairing/pr1.test/confirm",
            b"{}",
            &changed,
            1000
        )
        .is_err());
        assert!(verify_request(
            &[0; 32],
            "POST",
            "/api/v1/pairing/pr1.test/confirm",
            b"{}",
            &h,
            1000
        )
        .is_err());
        assert!(verify_request(
            &key,
            "POST",
            "/api/v1/pairing/pr1.test/confirm",
            b"{}",
            &HeaderMap::new(),
            1000
        )
        .is_err());
    }
}

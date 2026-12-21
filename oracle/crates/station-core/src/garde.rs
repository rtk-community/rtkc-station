//! Sécurité par défaut de l'interface de la station (audit extérieur de novembre 2026, même
//! regard que pour le hub) :
//!
//! - **`Host` attendu** (contre la réassociation DNS) : adresse IP, nom sans point, nom en
//!   `.local`, ou nom déclaré dans `STATION_ALLOWED_HOSTS` (virgules) ;
//! - **`Origin` de la station elle-même** pour toute écriture (en plus du cookie
//!   `SameSite=Strict`) : une page d'un autre site ouverte sur un poste du réseau local ne peut
//!   rien changer ;
//! - **verrouillage progressif par adresse** des connexions (le compteur global de `uiauth`
//!   reste en place), avec une note dans Diagnostics et une alerte sur les canaux réglés ;
//! - **mot de passe oublié par courriel** (si le courriel des alertes est réglé) : lien à usage
//!   unique, 30 min, envoyé à l'adresse des alertes seulement, empreinte seule gardée.

use crate::sync::Recover;
use std::collections::HashMap;
use std::net::IpAddr;
use std::sync::Mutex;
use std::time::{Duration, Instant};

/// Nom d'hôte de l'en-tête `Host` (sans port ni crochets), en minuscules.
pub fn host_name(host: &str) -> String {
    let h = host.trim();
    let name = if let Some(rest) = h.strip_prefix('[') {
        rest.split(']').next().unwrap_or("")
    } else if h.matches(':').count() > 1 {
        h
    } else {
        h.split(':').next().unwrap_or("")
    };
    name.trim_end_matches('.').to_ascii_lowercase()
}

fn declared_hosts() -> Vec<String> {
    std::env::var("STATION_ALLOWED_HOSTS")
        .unwrap_or_default()
        .split(',')
        .map(|s| s.trim().trim_end_matches('.').to_ascii_lowercase())
        .filter(|s| !s.is_empty())
        .collect()
}

/// `Host` attendu : IP, nom sans point, `.local`, ou déclaré.
pub fn host_allowed(host: &str, declared: &[String]) -> bool {
    let name = host_name(host);
    if name.is_empty() {
        return false;
    }
    name.parse::<IpAddr>().is_ok()
        || !name.contains('.')
        || name.ends_with(".local")
        || declared.contains(&name)
}

/// Écriture (ou ouverture de WebSocket) : `Origin` de la station, ou pas de navigateur.
pub fn origin_allowed(headers: &axum::http::HeaderMap) -> bool {
    let get = |k: &str| headers.get(k).and_then(|v| v.to_str().ok());
    match get("origin") {
        Some(o) => {
            let Some((scheme, rest)) = o.trim().split_once("://") else {
                return false;
            };
            let auth = rest.split('/').next().unwrap_or("").to_ascii_lowercase();
            let default = match scheme {
                "http" => ":80",
                "https" => ":443",
                _ => return false,
            };
            let auth = auth.strip_suffix(default).unwrap_or(&auth).to_string();
            let host = get("host").unwrap_or("").trim().to_ascii_lowercase();
            let host = host
                .strip_suffix(":80")
                .or_else(|| host.strip_suffix(":443"))
                .unwrap_or(&host)
                .to_string();
            auth == host
        }
        None => !matches!(get("sec-fetch-site"), Some(s) if !matches!(s, "same-origin" | "none")),
    }
}

fn is_write(req: &axum::extract::Request) -> bool {
    !matches!(
        *req.method(),
        axum::http::Method::GET | axum::http::Method::HEAD | axum::http::Method::OPTIONS
    ) || req
        .headers()
        .get(axum::http::header::UPGRADE)
        .is_some_and(|v| v.as_bytes().eq_ignore_ascii_case(b"websocket"))
}

/// Couche du routeur de la station : `Host` puis `Origin` des écritures.
pub async fn layer(
    req: axum::extract::Request,
    next: axum::middleware::Next,
) -> axum::response::Response {
    use axum::response::IntoResponse;
    let refuse = |code: &str, msg: &str| {
        (
            axum::http::StatusCode::FORBIDDEN,
            axum::Json(serde_json::json!({ "error": msg, "code": code, "retryable": false })),
        )
            .into_response()
    };
    if let Some(h) = req
        .headers()
        .get(axum::http::header::HOST)
        .and_then(|v| v.to_str().ok())
    {
        if !host_allowed(h, &declared_hosts()) {
            tracing::warn!(
                "requête refusée : nom d'hôte « {} » inattendu (STATION_ALLOWED_HOSTS s'il est à vous)",
                host_name(h)
            );
            return refuse(
                "host_refused",
                "nom d'hôte inattendu : à déclarer dans STATION_ALLOWED_HOSTS s'il désigne bien cette station",
            );
        }
    }
    if is_write(&req) && !origin_allowed(req.headers()) {
        return refuse(
            "origin_refused",
            "écriture refusée : la demande vient d'une page d'un autre site",
        );
    }
    next.run(req).await
}

/// Échecs permis par adresse avant la première attente.
pub const FREE_FAILURES: u32 = 5;
const FIRST_LOCK_S: u64 = 30;
const MAX_LOCK_S: u64 = 15 * 60;

/// Compteur d'une adresse : échecs, dernier échec, fin du verrou.
type Compteur = (u32, Instant, Option<Instant>);

/// Verrouillage progressif par adresse : 5 échecs permis, puis 30 s, 1 min, 2 min… 15 min.
#[derive(Default)]
pub struct PerAddress {
    map: Mutex<HashMap<String, Compteur>>,
}

impl PerAddress {
    pub fn locked(&self, key: &str, now: Instant) -> Option<u64> {
        let g = self.map.recover();
        let until = g.get(key)?.2?;
        (until > now).then(|| until.duration_since(now).as_secs().max(1))
    }

    /// Note un échec ; rend la durée du verrou s'il en commence un.
    pub fn fail(&self, key: &str, now: Instant) -> Option<u64> {
        let mut g = self.map.recover();
        if g.len() > 5_000 {
            g.retain(|_, e| now.duration_since(e.1) < Duration::from_secs(3600));
        }
        let e = g.entry(key.to_string()).or_insert((0, now, None));
        if now.duration_since(e.1) > Duration::from_secs(3600) {
            e.0 = 0;
        }
        e.0 += 1;
        e.1 = now;
        if e.0 <= FREE_FAILURES {
            return None;
        }
        let secs = (FIRST_LOCK_S << (e.0 - FREE_FAILURES - 1).min(10)).min(MAX_LOCK_S);
        e.2 = Some(now + Duration::from_secs(secs));
        Some(secs)
    }

    pub fn success(&self, key: &str) {
        self.map.recover().remove(key);
    }
}

/// Lien « mot de passe oublié » en cours (un seul : la station a un seul mot de passe).
#[derive(Default)]
pub struct Oubli {
    pending: Mutex<Option<(String, Instant)>>,
}

/// Validité d'un lien.
pub const RESET_TTL: Duration = Duration::from_secs(30 * 60);

/// Empreinte SHA-256 d'un jeton.
pub fn token_hash(token: &str) -> String {
    ring::digest::digest(&ring::digest::SHA256, token.trim().as_bytes())
        .as_ref()
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

impl Oubli {
    /// Nouveau jeton (le précédent ne vaut plus) ; seule son empreinte est gardée.
    pub fn issue(&self, now: Instant) -> String {
        let mut b = [0u8; 24];
        let _ = ring::rand::SecureRandom::fill(&ring::rand::SystemRandom::new(), &mut b);
        let token: String = b.iter().map(|x| format!("{x:02x}")).collect();
        *self.pending.recover() = Some((token_hash(&token), now + RESET_TTL));
        token
    }

    /// Consomme le jeton s'il est le bon et pas expiré (usage unique).
    pub fn consume(&self, token: &str, now: Instant) -> bool {
        let mut g = self.pending.recover();
        let ok = match g.as_ref() {
            Some((h, until)) => *until > now && *h == token_hash(token),
            None => false,
        };
        if ok {
            *g = None;
        }
        ok
    }

    /// Annule le lien en cours (mot de passe changé autrement).
    pub fn cancel(&self) {
        *self.pending.recover() = None;
    }
}

/// Note de sécurité : Diagnostics › Journaux (journal des états) et canaux d'alerte réglés.
pub fn note(base: &std::path::Path, title: &str, reason: &str, cause: &str, todo: &str) {
    crate::etats::record_event(base, "securite", "warn", title, reason, cause, todo);
    crate::notify::publish(
        "raised",
        "securite",
        "warning",
        format!("{title} : {reason}. Cause probable : {cause}. Que faire : {todo}"),
    );
}

#[cfg(test)]
mod tests {
    use super::*;
    use axum::http::HeaderMap;

    fn h(pairs: &[(&'static str, &str)]) -> HeaderMap {
        let mut m = HeaderMap::new();
        for (k, v) in pairs {
            m.insert(*k, v.parse().unwrap());
        }
        m
    }

    #[test]
    fn host_et_origine() {
        for ok in [
            "192.0.2.54:8080",
            "station",
            "rtkc-station.local",
            "[fe80::1]:8080",
            "10.88.0.2:8080",
        ] {
            assert!(host_allowed(ok, &[]), "{ok}");
        }
        assert!(!host_allowed("attaquant.example", &[]));
        assert!(host_allowed(
            "station.maison.lan",
            &["station.maison.lan".into()]
        ));
        assert!(origin_allowed(&h(&[
            ("origin", "http://192.0.2.54:8080"),
            ("host", "192.0.2.54:8080")
        ])));
        assert!(origin_allowed(&h(&[("host", "192.0.2.54:8080")])));
        assert!(!origin_allowed(&h(&[
            ("origin", "https://site.example"),
            ("host", "192.0.2.54:8080")
        ])));
        assert!(!origin_allowed(&h(&[
            ("origin", "null"),
            ("host", "192.0.2.54:8080")
        ])));
        assert!(!origin_allowed(&h(&[
            ("sec-fetch-site", "cross-site"),
            ("host", "192.0.2.54:8080")
        ])));
    }

    #[test]
    fn verrou_par_adresse_progressif() {
        let p = PerAddress::default();
        let t = Instant::now();
        for _ in 0..FREE_FAILURES {
            assert_eq!(p.fail("ip:a", t), None);
        }
        assert_eq!(p.fail("ip:a", t), Some(30));
        assert_eq!(p.fail("ip:a", t), Some(60));
        assert!(p.locked("ip:a", t).is_some());
        assert!(p.locked("ip:b", t).is_none());
        p.success("ip:a");
        assert!(p.locked("ip:a", t).is_none());
    }

    #[test]
    fn lien_unique_et_expire() {
        let o = Oubli::default();
        let t = Instant::now();
        let a = o.issue(t);
        assert!(!o.consume("faux", t));
        assert!(o.consume(&a, t));
        assert!(!o.consume(&a, t), "rejoué");
        let b = o.issue(t);
        assert!(
            !o.consume(&b, t + RESET_TTL + Duration::from_secs(1)),
            "expiré"
        );
        let c = o.issue(t);
        let d = o.issue(t);
        assert!(!o.consume(&c, t), "remplacé par un lien plus récent");
        assert!(o.consume(&d, t));
    }
}

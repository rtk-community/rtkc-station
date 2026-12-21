//! Session de connexion (décision du propriétaire, 11/11/2026, choix A) : après le mot de passe de
//! la station, donné **une** fois, le navigateur reçoit une session qui dure jusqu'à « Se
//! déconnecter » : pas d'expiration au bout de trente minutes, elle survit à la fermeture de
//! l'onglet comme au redémarrage de la station. Plus de code d'action ni de code TOTP par geste.
//!
//! - Jeton aléatoire de 32 octets tiré par la station, remis dans un cookie `HttpOnly`,
//!   `SameSite=Strict` (et `Secure` en HTTPS) : la page ne peut pas le lire, un autre site ne peut
//!   pas le faire envoyer.
//! - La station ne garde que l'empreinte SHA-256 du jeton, dans `secrets/sessions.json` (0600) :
//!   lire ce fichier ne donne aucune session.
//! - Toutes les sessions tombent quand le mot de passe change (empreinte de sa ligne hachée,
//!   comparée au démarrage et au changement).
//! - Valable depuis le réseau local comme par le tunnel du hub ou un relais HTTPS : c'est la même
//!   connexion partout.

use crate::sync::Recover;
use anyhow::{Context, Result};
use base64::Engine;
use ring::{digest, rand::SecureRandom};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::path::{Path, PathBuf};
use std::sync::Mutex;

pub const FILE: &str = "secrets/sessions.json";
pub const COOKIE: &str = "rtkc_session";
/// Appareils gardés au plus ; au-delà, le plus anciennement vu est déconnecté.
const MAX_SESSIONS: usize = 16;
/// Durée demandée au navigateur pour garder le cookie (les navigateurs plafonnent vers 400 jours) ;
/// elle est renouvelée à chaque visite. La station, elle, ne fait expirer aucune session.
const COOKIE_MAX_AGE_S: u64 = 400 * 86_400;
/// « Vu pour la dernière fois » n'est réécrit sur le disque qu'une fois par heure (carte SD).
const SEEN_WRITE_EVERY_S: i64 = 3600;

/// État de la requête en cours, posé par `api::mark_session`.
#[derive(Clone, Default)]
pub struct Request {
    /// Identifiant de la session valable présentée par le navigateur (`basic` pour un script qui
    /// donne le mot de passe en HTTP Basic).
    pub session: Option<String>,
}

tokio::task_local! {
    pub static REQUEST: Request;
}

/// La requête en cours vient d'un utilisateur connecté.
pub fn active() -> bool {
    REQUEST.try_with(|r| r.session.is_some()).unwrap_or(false)
}

/// Identifiant de la session de la requête en cours.
pub fn current() -> Option<String> {
    REQUEST.try_with(|r| r.session.clone()).ok().flatten()
}

#[derive(Clone, Serialize, Deserialize)]
struct Entry {
    id: String,
    token_sha256: String,
    created_utc: String,
    last_seen_utc: String,
    #[serde(default)]
    peer: String,
    #[serde(default)]
    agent: String,
}

#[derive(Default, Serialize, Deserialize)]
struct Stored {
    #[serde(default)]
    fingerprint: String,
    #[serde(default)]
    sessions: Vec<Entry>,
}

pub struct Sessions {
    path: PathBuf,
    fingerprint: Mutex<String>,
    inner: Mutex<Vec<Entry>>,
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

fn sha256_hex(data: &[u8]) -> String {
    hex(digest::digest(&digest::SHA256, data).as_ref())
}

fn now_utc() -> String {
    horodate::Horodate::now().to_rfc3339_secs()
}

fn same(a: &str, b: &str) -> bool {
    a.len() == b.len()
        && a.bytes()
            .zip(b.bytes())
            .fold(0u8, |acc, (x, y)| acc | (x ^ y))
            == 0
}

/// Empreinte du mot de passe (sa ligne hachée) dont dépendent les sessions : s'il change, elles
/// tombent toutes.
pub fn fingerprint(password_line: Option<&str>) -> String {
    let mut ctx = digest::Context::new(&digest::SHA256);
    ctx.update(b"rtkc-session-v2\0");
    ctx.update(password_line.unwrap_or_default().trim().as_bytes());
    hex(ctx.finish().as_ref())
}

impl Sessions {
    /// Sessions en mémoire seulement (essais).
    pub fn in_memory(fingerprint: String) -> Self {
        Self {
            path: PathBuf::new(),
            fingerprint: Mutex::new(fingerprint),
            inner: Mutex::new(Vec::new()),
        }
    }

    /// Relit `secrets/sessions.json`. Un fichier absent, illisible ou écrit pour un autre mot de
    /// passe donne une liste vide : tout le monde se reconnecte.
    pub fn load(base: &Path, fingerprint: String) -> Self {
        let path = base.join(FILE);
        let mut sessions = Vec::new();
        let mut rewrite = false;
        match crate::config_file::read_secret(&path, 256 * 1024) {
            Ok(text) => match serde_json::from_str::<Stored>(&text) {
                Ok(s) if same(&s.fingerprint, &fingerprint) => sessions = s.sessions,
                Ok(s) => {
                    if !s.sessions.is_empty() {
                        tracing::info!(
                            "connexion : {} appareil(s) déconnecté(s), le mot de passe a changé",
                            s.sessions.len()
                        );
                    }
                    rewrite = true;
                }
                Err(e) => {
                    tracing::warn!("connexion : {FILE} illisible ({e}) ; tous les appareils devront se reconnecter");
                    rewrite = true;
                }
            },
            Err(e)
                if e.downcast_ref::<std::io::Error>()
                    .is_some_and(|e| e.kind() == std::io::ErrorKind::NotFound) => {}
            Err(e) => {
                tracing::warn!("connexion : {FILE} illisible ({e:#}) ; tous les appareils devront se reconnecter");
            }
        }
        sessions.truncate(MAX_SESSIONS);
        let me = Self {
            path,
            fingerprint: Mutex::new(fingerprint),
            inner: Mutex::new(sessions),
        };
        if rewrite {
            if let Err(e) = me.persist(&me.inner.recover()) {
                tracing::warn!("sessions d'action : {FILE} non réécrit ({e:#})");
            }
        }
        me
    }

    fn persist(&self, sessions: &[Entry]) -> Result<()> {
        if self.path.as_os_str().is_empty() {
            return Ok(());
        }
        let fingerprint = self.fingerprint.recover().clone();
        let text = serde_json::to_string_pretty(&json!({
            "fingerprint": fingerprint,
            "sessions": sessions,
        }))
        .context("sessions : écriture")?;
        crate::config_file::replace_secret(&self.path, format!("{text}\n").as_bytes())
            .with_context(|| format!("{} : écriture refusée", self.path.display()))
    }

    /// Ouvre une session : rend le jeton à remettre au navigateur (jamais gardé en clair ici) et
    /// l'identifiant public de la session.
    pub fn create(&self, peer: &str, agent: &str) -> Result<(String, String)> {
        let mut raw = [0u8; 32];
        ring::rand::SystemRandom::new()
            .fill(&mut raw)
            .map_err(|_| anyhow::anyhow!("générateur aléatoire indisponible"))?;
        let token = base64::engine::general_purpose::URL_SAFE_NO_PAD.encode(raw);
        let mut idb = [0u8; 6];
        ring::rand::SystemRandom::new()
            .fill(&mut idb)
            .map_err(|_| anyhow::anyhow!("générateur aléatoire indisponible"))?;
        let id = hex(&idb);
        let now = now_utc();
        let entry = Entry {
            id: id.clone(),
            token_sha256: sha256_hex(token.as_bytes()),
            created_utc: now.clone(),
            last_seen_utc: now,
            peer: peer.chars().take(64).collect(),
            agent: agent
                .chars()
                .filter(|c| !c.is_control())
                .take(160)
                .collect(),
        };
        let mut all = self.inner.recover();
        let mut next = all.clone();
        next.push(entry);
        while next.len() > MAX_SESSIONS {
            // Le plus anciennement vu cède sa place.
            let oldest = next
                .iter()
                .enumerate()
                .min_by(|a, b| a.1.last_seen_utc.cmp(&b.1.last_seen_utc))
                .map(|(i, _)| i)
                .unwrap_or(0);
            next.remove(oldest);
        }
        // Écrite avant d'être rendue : une session ne vit jamais en mémoire seulement.
        self.persist(&next)?;
        *all = next;
        Ok((token, id))
    }

    /// Identifiant de la session si le jeton est valable ; note la visite.
    pub fn validate(&self, token: &str) -> Option<String> {
        if token.len() < 20 || token.len() > 128 {
            return None;
        }
        let h = sha256_hex(token.as_bytes());
        let mut all = self.inner.recover();
        let pos = all.iter().position(|e| same(&e.token_sha256, &h))?;
        let now = horodate::Horodate::now();
        let stale = horodate::Horodate::parse_from_rfc3339(&all[pos].last_seen_utc)
            .map(|t| (now - t).whole_seconds() >= SEEN_WRITE_EVERY_S)
            .unwrap_or(true);
        if stale {
            all[pos].last_seen_utc = now.to_rfc3339_secs();
            if let Err(e) = self.persist(&all) {
                tracing::debug!("connexion : dernière visite non notée ({e:#})");
            }
        }
        Some(all[pos].id.clone())
    }

    fn remove_where(&self, keep: impl Fn(&Entry) -> bool) -> usize {
        let mut all = self.inner.recover();
        let before = all.len();
        all.retain(|e| keep(e));
        let n = before - all.len();
        if n > 0 {
            if let Err(e) = self.persist(&all) {
                tracing::warn!("connexion : déconnexion non écrite sur le disque ({e:#})");
            }
        }
        n
    }

    /// Déconnecte le navigateur qui présente ce jeton.
    pub fn revoke_token(&self, token: &str) -> bool {
        let h = sha256_hex(token.as_bytes());
        self.remove_where(|e| !same(&e.token_sha256, &h)) > 0
    }

    /// Déconnecte un appareil par son identifiant (liste des appareils connectés).
    pub fn revoke_id(&self, id: &str) -> bool {
        self.remove_where(|e| e.id != id) > 0
    }

    /// Déconnecte tous les appareils.
    pub fn revoke_all(&self) -> usize {
        self.remove_where(|_| false)
    }

    /// Le mot de passe a changé (ou vient d'être créé) : toutes les sessions tombent, et celles
    /// ouvertes ensuite sont écrites pour le nouveau mot de passe.
    pub fn rekey(&self, fingerprint: String) -> usize {
        let mut all = self.inner.recover();
        let n = all.len();
        all.clear();
        *self.fingerprint.recover() = fingerprint;
        if let Err(e) = self.persist(&all) {
            tracing::warn!("connexion : déconnexion non écrite sur le disque ({e:#})");
        }
        n
    }

    pub fn len(&self) -> usize {
        self.inner.recover().len()
    }

    pub fn is_empty(&self) -> bool {
        self.len() == 0
    }

    /// Appareils connectés, le plus récemment vu d'abord ; jamais le jeton ni son empreinte.
    pub fn list(&self, current: Option<&str>) -> Vec<Value> {
        let mut all = self.inner.recover().clone();
        all.sort_by(|a, b| b.last_seen_utc.cmp(&a.last_seen_utc));
        all.iter()
            .map(|e| {
                json!({
                    "id": e.id,
                    "created_utc": e.created_utc,
                    "last_seen_utc": e.last_seen_utc,
                    "peer": e.peer,
                    "agent": e.agent,
                    "current": current == Some(e.id.as_str()),
                })
            })
            .collect()
    }
}

/// Valeur du cookie de session dans l'en-tête `Cookie`.
pub fn cookie_token(header: Option<&str>) -> Option<String> {
    header?.split(';').find_map(|part| {
        let (k, v) = part.trim().split_once('=')?;
        (k == COOKIE && !v.is_empty()).then(|| v.to_string())
    })
}

/// En-tête `Set-Cookie` qui remet (ou renouvelle) le jeton.
pub fn set_cookie(token: &str, https: bool) -> String {
    format!(
        "{COOKIE}={token}; Path=/; Max-Age={COOKIE_MAX_AGE_S}; HttpOnly; SameSite=Strict{}",
        if https { "; Secure" } else { "" }
    )
}

/// En-tête `Set-Cookie` qui efface le jeton du navigateur.
pub fn clear_cookie(https: bool) -> String {
    format!(
        "{COOKIE}=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict{}",
        if https { "; Secure" } else { "" }
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn session_creee_gardee_au_redemarrage_et_refusee_apres_deconnexion() {
        let root = tempfile::tempdir().unwrap();
        let base = root.path().to_path_buf();
        let fp = fingerprint(Some("pbkdf2-sha256$100000$a$b"));
        let s = Sessions::load(&base, fp.clone());
        assert!(s.is_empty());
        let (token, id) = s.create("192.168.1.20", "Navigateur d'essai").unwrap();
        assert_eq!(s.validate(&token).as_deref(), Some(id.as_str()));
        assert!(s
            .validate("un-autre-jeton-de-plus-de-vingt-caracteres")
            .is_none());
        // Le fichier est privé et ne contient pas le jeton.
        let file = base.join(FILE);
        let text = std::fs::read_to_string(&file).unwrap();
        assert!(!text.contains(&token));
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            assert_eq!(
                std::fs::metadata(&file).unwrap().permissions().mode() & 0o777,
                0o600
            );
        }
        // Redémarrage de la station : la session est toujours là.
        let again = Sessions::load(&base, fp.clone());
        assert_eq!(again.validate(&token).as_deref(), Some(id.as_str()));
        // « Se déconnecter » : refusée aussitôt, et encore après un redémarrage.
        assert!(again.revoke_token(&token));
        assert!(again.validate(&token).is_none());
        assert!(Sessions::load(&base, fp).validate(&token).is_none());
    }

    #[test]
    fn toutes_les_sessions_tombent_quand_le_mot_de_passe_change() {
        let root = tempfile::tempdir().unwrap();
        let base = root.path().to_path_buf();
        let fp = fingerprint(Some("pbkdf2-sha256$100000$a$b"));
        let s = Sessions::load(&base, fp);
        let (t1, _) = s.create("192.168.1.20", "A").unwrap();
        let (t2, _) = s.create("192.168.1.21", "B").unwrap();
        // Nouveau mot de passe, vu au démarrage.
        let s = Sessions::load(&base, fingerprint(Some("pbkdf2-sha256$100000$c$d")));
        assert!(s.validate(&t1).is_none() && s.validate(&t2).is_none());
        assert!(s.is_empty());
        // Nouveau mot de passe en marche (Réglages) : tout tombe, et le reste au redémarrage.
        let (t3, _) = s.create("192.168.1.20", "A").unwrap();
        assert_eq!(s.rekey(fingerprint(Some("pbkdf2-sha256$100000$e$f"))), 1);
        assert!(s.validate(&t3).is_none());
        let (t4, _) = s.create("192.168.1.20", "A").unwrap();
        let again = Sessions::load(&base, fingerprint(Some("pbkdf2-sha256$100000$e$f")));
        assert!(again.validate(&t4).is_some() && again.validate(&t3).is_none());
        assert_ne!(fingerprint(None), fingerprint(Some("x")));
        // Le fichier est vidé sur le disque, pas seulement en mémoire.
        let s = Sessions::load(&base, fingerprint(None));
        assert!(s.is_empty());
        assert!(!std::fs::read_to_string(base.join(FILE))
            .unwrap()
            .contains("token_sha256"));
    }

    #[test]
    fn appareils_listes_et_deconnectes_a_distance() {
        let s = Sessions::in_memory("x".into());
        let (t1, id1) = s.create("192.168.1.20", "Téléphone").unwrap();
        let (t2, id2) = s.create("192.168.1.21", "Ordinateur").unwrap();
        let list = s.list(Some(&id2));
        assert_eq!(list.len(), 2);
        assert!(list
            .iter()
            .any(|e| e["id"] == id2.as_str() && e["current"] == true));
        assert!(list.iter().all(|e| e.get("token_sha256").is_none()));
        assert!(s.revoke_id(&id1));
        assert!(s.validate(&t1).is_none());
        assert!(s.validate(&t2).is_some());
        assert!(!s.revoke_id("inconnu"));
        // Seize appareils au plus : le plus ancien cède sa place.
        for i in 0..MAX_SESSIONS {
            s.create("192.168.1.30", &format!("n{i}")).unwrap();
        }
        assert_eq!(s.len(), MAX_SESSIONS);
        assert_eq!(s.revoke_all(), MAX_SESSIONS);
    }

    #[test]
    fn cookie_prive_strict_et_sur_en_https() {
        let c = set_cookie("abc", false);
        assert!(c.contains("HttpOnly") && c.contains("SameSite=Strict") && !c.contains("Secure"));
        assert!(c.contains("Max-Age=34560000") && c.contains("Path=/"));
        assert!(set_cookie("abc", true).ends_with("; Secure"));
        assert!(clear_cookie(false).contains("Max-Age=0"));
        assert_eq!(
            cookie_token(Some("theme=dark; rtkc_session=JETON; x=1")).as_deref(),
            Some("JETON")
        );
        assert_eq!(cookie_token(Some("rtkc_session=")), None);
        assert_eq!(cookie_token(Some("autre=1")), None);
        assert_eq!(cookie_token(None), None);
    }
}

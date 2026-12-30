//! Connexion à la station (décision du propriétaire, 11/11/2026, choix A) : un seul mot de passe,
//! haché dans `secrets/ui-password` (ou `[api] password_file`), demandé une fois ; le navigateur
//! reçoit alors une session (`actionsession`) qui dure jusqu'à « Se déconnecter ». Plus de code
//! d'action ni de code TOTP geste par geste. Toute modification exige d'être connecté ; sans mot
//! de passe encore réglé, la première visite depuis le réseau local le fait créer. Avec l'ancien
//! réglage `[api] user`, la lecture demande aussi la connexion. Un script peut encore s'annoncer
//! en HTTP Basic (le nom est ignoré, seul le mot de passe compte).
//!
//! Hachage PBKDF2-HMAC-SHA256 (`ring`), 100 000 tours, sel de 16 octets :
//! `pbkdf2-sha256$100000$<sel base64>$<empreinte base64>`. Un mot de passe vérifié est gardé en
//! mémoire (empreinte SHA-256 de l'identifiant complet) pour que les appels suivants de la page
//! ne refassent pas les 100 000 tours ; après `LOCK_AFTER` échecs en une minute, tout refus
//! pendant `LOCK_S` secondes (le Pi ne doit pas être occupé par un voisin qui essaie).

use crate::sync::Recover;
use std::collections::HashSet;
use std::num::NonZeroU32;
use std::sync::Mutex;
use std::time::{Duration, Instant};

use anyhow::{bail, Context, Result};
use base64::Engine;
use ring::{digest, pbkdf2, rand::SecureRandom};

pub const SECRET_FILE: &str = "secrets/ui-password";
const ALG: &str = "pbkdf2-sha256";
const ITERATIONS: u32 = 100_000;
const ITERATIONS_NZ: NonZeroU32 = match NonZeroU32::new(ITERATIONS) {
    Some(n) => n,
    None => panic!("ITERATIONS > 0"),
};
const LOCK_AFTER: u32 = 10;
const LOCK_S: u64 = 60;

fn b64() -> base64::engine::GeneralPurpose {
    base64::engine::general_purpose::STANDARD
}

/// Hache un mot de passe (8 caractères au moins) pour `secrets/ui-password`.
pub fn hash_password(password: &str) -> Result<String> {
    if password.chars().count() < 8 {
        bail!("mot de passe de l'interface : 8 caractères au moins");
    }
    let mut salt = [0u8; 16];
    ring::rand::SystemRandom::new()
        .fill(&mut salt)
        .map_err(|_| anyhow::anyhow!("générateur aléatoire indisponible"))?;
    let mut out = [0u8; 32];
    pbkdf2::derive(
        pbkdf2::PBKDF2_HMAC_SHA256,
        ITERATIONS_NZ,
        &salt,
        password.as_bytes(),
        &mut out,
    );
    Ok(format!(
        "{ALG}${ITERATIONS}${}${}",
        b64().encode(salt),
        b64().encode(out)
    ))
}

/// Vérifie un mot de passe contre une ligne de `secrets/ui-password` (temps constant sur
/// l'empreinte).
pub fn verify_hash(stored: &str, password: &str) -> Result<bool> {
    if stored.len() > 1024 {
        bail!("secrets/ui-password : empreinte trop longue");
    }
    let mut it = stored.trim().split('$');
    let (Some(alg), Some(iters), Some(salt), Some(hash)) =
        (it.next(), it.next(), it.next(), it.next())
    else {
        bail!("secrets/ui-password : forme inattendue");
    };
    if it.next().is_some() {
        bail!("secrets/ui-password : champs supplémentaires");
    }
    if alg != ALG {
        bail!("secrets/ui-password : algorithme {alg} inconnu");
    }
    let iters: u32 = iters.parse().context("secrets/ui-password : tours")?;
    if !(1_000..=10_000_000).contains(&iters) {
        bail!("secrets/ui-password : tours hors limites");
    }
    let salt = crate::texte64::decoder(salt).context("secrets/ui-password : sel")?;
    let hash = crate::texte64::decoder(hash).context("secrets/ui-password : empreinte")?;
    if !(8..=64).contains(&salt.len()) || hash.len() != 32 {
        bail!("secrets/ui-password : taille de sel ou empreinte invalide");
    }
    Ok(pbkdf2::verify(
        pbkdf2::PBKDF2_HMAC_SHA256,
        NonZeroU32::new(iters).context("secrets/ui-password : tours nuls")?,
        &salt,
        password.as_bytes(),
        &hash,
    )
    .is_ok())
}

/// `Authorization: Basic …` → (utilisateur, mot de passe).
pub fn parse_basic(header: &str) -> Option<(String, String)> {
    let b = header
        .strip_prefix("Basic ")
        .or_else(|| header.strip_prefix("basic "))?;
    let raw = b64().decode(b.trim()).ok()?;
    let s = String::from_utf8(raw).ok()?;
    let (u, p) = s.split_once(':')?;
    Some((u.to_string(), p.to_string()))
}

/// Mot de passe de la station en service : empreinte (absente tant qu'il n'est pas créé), cache
/// des mots de passe admis, compteur d'échecs.
pub struct Login {
    file: std::path::PathBuf,
    stored: std::sync::RwLock<Option<String>>,
    read_protected: bool,
    inner: Mutex<Inner>,
}

struct Inner {
    /// SHA-256 des mots de passe admis (vidé quand le mot de passe change).
    admitted: HashSet<[u8; 32]>,
    failures: Vec<Instant>,
    locked_until: Option<Instant>,
}

/// Issue d'une vérification.
#[derive(Debug, PartialEq, Eq)]
pub enum Verdict {
    Ok,
    Refused,
    /// Trop d'échecs : refus sans calcul pendant `LOCK_S`.
    Locked,
}

impl Login {
    /// Mot de passe déjà connu (essais), ou `None` : à créer.
    pub fn new(file: std::path::PathBuf, stored: Option<String>, read_protected: bool) -> Self {
        Self {
            file,
            stored: std::sync::RwLock::new(stored),
            read_protected,
            inner: Mutex::new(Inner {
                admitted: HashSet::new(),
                failures: Vec::new(),
                locked_until: None,
            }),
        }
    }

    /// Chemin du fichier du mot de passe (relatif au dossier de `station.toml`).
    pub fn path(api: &crate::config::ApiConfig, base: &std::path::Path) -> std::path::PathBuf {
        let f = api
            .password_file
            .clone()
            .unwrap_or_else(|| std::path::PathBuf::from(SECRET_FILE));
        if f.is_absolute() {
            f
        } else {
            base.join(f)
        }
    }

    /// Charge depuis la configuration. Fichier absent : mot de passe à créer (première visite).
    /// Fichier illisible ou mal formé : tout est refusé (jamais ouvert à tous par erreur).
    pub fn from_config(api: &crate::config::ApiConfig, base: &std::path::Path) -> Self {
        let file = Self::path(api, base);
        let stored = match crate::config_file::read_secret(&file, 1024) {
            Ok(line) => {
                if let Err(e) = verify_hash(&line, "") {
                    tracing::error!("connexion : {} illisible ({e:#}) : toute modification refusée ; refaire le mot de passe sur la machine (supprimer le fichier, puis le recréer à la première visite)", file.display());
                    Some(String::new())
                } else {
                    Some(line.trim().to_string())
                }
            }
            Err(e)
                if e.downcast_ref::<std::io::Error>()
                    .is_some_and(|e| e.kind() == std::io::ErrorKind::NotFound) =>
            {
                None
            }
            Err(e) => {
                tracing::error!(
                    "connexion : {} illisible ({e:#}) : toute modification refusée",
                    file.display()
                );
                Some(String::new())
            }
        };
        Self::new(file, stored, api.user.is_some())
    }

    /// Un mot de passe est réglé.
    pub fn configured(&self) -> bool {
        self.stored.read().map(|s| s.is_some()).unwrap_or(true)
    }

    /// La lecture aussi demande la connexion (ancien réglage `[api] user`).
    pub fn read_protected(&self) -> bool {
        self.read_protected
    }

    /// Ligne hachée en service (empreinte des sessions).
    pub fn line(&self) -> Option<String> {
        self.stored.read().ok().and_then(|s| s.clone())
    }

    /// Crée le mot de passe (première visite) : refusé s'il existe déjà, sur le disque comme ici.
    pub fn create(&self, password: &str) -> Result<String> {
        let line = hash_password(password)?;
        let mut g = self
            .stored
            .write()
            .map_err(|_| anyhow::anyhow!("connexion indisponible"))?;
        if g.is_some() {
            bail!("un mot de passe existe déjà : connectez-vous");
        }
        crate::config_file::create_secret(&self.file, format!("{line}\n").as_bytes())
            .with_context(|| format!("{} : écriture refusée", self.file.display()))?;
        *g = Some(line.clone());
        self.inner.recover().admitted.clear();
        Ok(line)
    }

    /// Nouveau mot de passe (Réglages) : écrit sur le disque, l'ancien ne vaut plus.
    pub fn change(&self, password: &str) -> Result<String> {
        let line = hash_password(password)?;
        let mut g = self
            .stored
            .write()
            .map_err(|_| anyhow::anyhow!("connexion indisponible"))?;
        crate::config_file::replace_secret(&self.file, format!("{line}\n").as_bytes())
            .with_context(|| format!("{} : écriture refusée", self.file.display()))?;
        *g = Some(line.clone());
        self.inner.recover().admitted.clear();
        Ok(line)
    }

    /// `Authorization: Basic …` (scripts) : seul le mot de passe compte.
    pub fn check_basic(&self, header: Option<&str>) -> Verdict {
        match header.and_then(parse_basic) {
            Some((_, p)) => self.check(&p),
            None => Verdict::Refused,
        }
    }

    pub fn check(&self, password: &str) -> Verdict {
        self.check_at(password, Instant::now())
    }

    pub fn check_at(&self, password: &str, now: Instant) -> Verdict {
        let Some(stored) = self.line() else {
            return Verdict::Refused;
        };
        let Ok(key) =
            <[u8; 32]>::try_from(digest::digest(&digest::SHA256, password.as_bytes()).as_ref())
        else {
            return Verdict::Refused;
        };
        let mut g = self.inner.recover();
        if g.admitted.contains(&key) {
            return Verdict::Ok;
        }
        if let Some(t) = g.locked_until {
            if now < t {
                return Verdict::Locked;
            }
            g.locked_until = None;
            g.failures.clear();
        }
        if !stored.is_empty() && verify_hash(&stored, password).unwrap_or(false) {
            if g.admitted.len() >= 16 {
                g.admitted.clear();
            }
            g.admitted.insert(key);
            g.failures.clear();
            return Verdict::Ok;
        }
        g.failures
            .retain(|t| now.duration_since(*t) < Duration::from_secs(60));
        g.failures.push(now);
        if g.failures.len() as u32 >= LOCK_AFTER {
            g.locked_until = Some(now + Duration::from_secs(LOCK_S));
            tracing::warn!(
                "[connexion] {LOCK_AFTER} échecs en une minute : connexion refusée {LOCK_S} s"
            );
            return Verdict::Locked;
        }
        Verdict::Refused
    }
}

/// Réinitialisation sur la machine (`rtkc-station --reset-password`, preuve qu'on possède le
/// matériel) : nouveau mot de passe écrit (haché), sessions retirées (tous les appareils sont
/// déconnectés au redémarrage du service), action inscrite dans Diagnostics. Rend le mot de
/// passe s'il a été généré (à afficher une seule fois).
pub fn reset_local(
    api: &crate::config::ApiConfig,
    base: &std::path::Path,
    chosen: Option<&str>,
) -> Result<Option<String>> {
    let generated = chosen.is_none().then(|| {
        let mut b = [0u8; 15];
        let _ = ring::rand::SystemRandom::new().fill(&mut b);
        b64().encode(b).replace(['+', '/'], "x")
    });
    let password = chosen.or(generated.as_deref()).unwrap_or_default();
    let line = hash_password(password)?;
    let file = Login::path(api, base);
    crate::config_file::replace_secret(&file, format!("{line}\n").as_bytes())
        .with_context(|| format!("{} : écriture refusée", file.display()))?;
    crate::config_file::remove_secret(&base.join(crate::actionsession::FILE))?;
    tracing::warn!(
        "connexion : mot de passe réinitialisé sur la machine, tous les appareils déconnectés"
    );
    crate::etats::record_event(
        base,
        "securite",
        "warn",
        "Mot de passe réinitialisé sur la machine",
        "commande rtkc-station --reset-password ; tous les appareils sont déconnectés",
        "mot de passe oublié",
        "si personne ne l'a fait, quelqu'un a la main sur la machine elle-même (SSH, console) : changez ses accès",
    );
    Ok(generated)
}

/// Saisie sans écho sur le terminal ; `None` sans terminal (le mot de passe est alors généré).
pub fn read_masked(prompt: &str) -> Result<Option<String>> {
    use std::io::{BufRead, IsTerminal, Write};
    let stdin = std::io::stdin();
    if !stdin.is_terminal() {
        return Ok(None);
    }
    eprint!("{prompt}");
    std::io::stderr().flush()?;
    let fd = libc::STDIN_FILENO;
    // SAFETY : structure C simple, remplie par `tcgetattr` avant usage.
    let mut old: libc::termios = unsafe { std::mem::zeroed() };
    // SAFETY : descripteur ouvert (terminal vérifié), pointeur valide.
    let saved = unsafe { libc::tcgetattr(fd, &mut old) } == 0;
    if saved {
        let mut quiet = old;
        quiet.c_lflag &= !libc::ECHO;
        // SAFETY : mêmes arguments, structure copiée.
        unsafe { libc::tcsetattr(fd, libc::TCSANOW, &quiet) };
    }
    let mut line = String::new();
    let r = stdin.lock().read_line(&mut line);
    if saved {
        // SAFETY : rétablit l'état lu plus haut.
        unsafe { libc::tcsetattr(fd, libc::TCSANOW, &old) };
    }
    eprintln!();
    r?;
    let p = line.trim_end_matches(['\r', '\n']).to_string();
    Ok((!p.is_empty()).then_some(p))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn empreinte_mal_formee_refusee_avant_calcul() {
        let salt = b64().encode([0u8; 16]);
        let hash = b64().encode([0u8; 32]);
        for line in [
            format!("{ALG}$100000${salt}${hash}$extra"),
            format!("{ALG}$100000$${hash}"),
            format!("{ALG}$100000${salt}$"),
            format!("{ALG}$100000${salt}${}", b64().encode([0u8; 31])),
            "x".repeat(1025),
        ] {
            assert!(verify_hash(&line, "synthetic").is_err());
        }
    }

    #[test]
    fn reinitialisation_locale_remplace_et_deconnecte() {
        let d = tempfile::tempdir().unwrap();
        let api = crate::config::ApiConfig::default();
        let l = Login::from_config(&api, d.path());
        l.create("ancien mot de passe").unwrap();
        std::fs::write(d.path().join(crate::actionsession::FILE), "{}").unwrap();
        assert!(reset_local(&api, d.path(), Some("court")).is_err());
        assert_eq!(
            reset_local(&api, d.path(), Some("choisi sur la machine")).unwrap(),
            None
        );
        assert!(
            !d.path().join(crate::actionsession::FILE).exists(),
            "sessions retirées"
        );
        let again = Login::from_config(&api, d.path());
        assert_eq!(again.check("ancien mot de passe"), Verdict::Refused);
        assert_eq!(again.check("choisi sur la machine"), Verdict::Ok);
        let shown = reset_local(&api, d.path(), None).unwrap().expect("généré");
        assert!(shown.len() >= 16);
        assert_eq!(
            Login::from_config(&api, d.path()).check(&shown),
            Verdict::Ok
        );
        let journal = std::fs::read_to_string(d.path().join("journal-etats.jsonl")).unwrap();
        assert!(journal.contains("réinitialisé sur la machine"));
    }

    #[test]
    fn hachage_et_verification() {
        assert!(hash_password("court").is_err());
        let h = hash_password("mot de passe long").unwrap();
        assert!(h.starts_with("pbkdf2-sha256$100000$"));
        assert!(verify_hash(&h, "mot de passe long").unwrap());
        assert!(!verify_hash(&h, "mot de passe faux").unwrap());
        assert!(verify_hash("md5$1$x$y", "a").is_err());
        let h2 = hash_password("mot de passe long").unwrap();
        assert_ne!(h, h2, "sel différent");
    }

    #[test]
    fn mot_de_passe_cree_une_fois_cache_et_verrou() {
        let d = tempfile::tempdir().unwrap();
        let api = crate::config::ApiConfig::default();
        let l = Login::from_config(&api, d.path());
        assert!(!l.configured() && !l.read_protected());
        assert_eq!(l.check("sésame-ouvre-toi"), Verdict::Refused);
        assert!(l.create("court").is_err());
        l.create("sésame-ouvre-toi").unwrap();
        assert!(l.configured());
        // Une seule création : la seconde est refusée (même par un autre démarrage).
        assert!(l.create("autre mot de passe").is_err());
        let again = Login::from_config(&api, d.path());
        assert!(again.configured());
        assert!(again.create("autre mot de passe").is_err());
        let t0 = Instant::now();
        assert_eq!(again.check_at("sésame-ouvre-toi", t0), Verdict::Ok);
        assert_eq!(again.check_at("faux", t0), Verdict::Refused);
        let hdr = format!("Basic {}", b64().encode("nimporte:sésame-ouvre-toi"));
        assert_eq!(again.check_basic(Some(&hdr)), Verdict::Ok);
        assert_eq!(again.check_basic(Some("Bearer x")), Verdict::Refused);
        for _ in 0..LOCK_AFTER {
            assert_ne!(again.check_at("nope", t0), Verdict::Ok);
        }
        assert_eq!(again.check_at("nope", t0), Verdict::Locked);
        // Déjà admis : passe ; un mot de passe non encore admis attend.
        assert_eq!(again.check_at("sésame-ouvre-toi", t0), Verdict::Ok);
        let later = t0 + Duration::from_secs(LOCK_S + 1);
        assert_eq!(again.check_at("nope", later), Verdict::Refused);
        // Changement : l'ancien ne vaut plus, même s'il était en cache.
        again.change("nouveau mot de passe").unwrap();
        assert_eq!(again.check_at("sésame-ouvre-toi", later), Verdict::Refused);
        assert_eq!(again.check_at("nouveau mot de passe", later), Verdict::Ok);
        // Ancien réglage [api] user : la lecture aussi est protégée.
        let api = crate::config::ApiConfig {
            user: Some("admin".into()),
            ..Default::default()
        };
        assert!(Login::from_config(&api, d.path()).read_protected());
        // Fichier mal formé : configuré, mais tout est refusé.
        std::fs::write(d.path().join(SECRET_FILE), "abîmé\n").unwrap();
        let broken = Login::from_config(&crate::config::ApiConfig::default(), d.path());
        assert!(broken.configured());
        assert_eq!(broken.check("nouveau mot de passe"), Verdict::Refused);
    }
}

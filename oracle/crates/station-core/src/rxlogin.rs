//! Identifiant du récepteur Septentrio (firmware 4.15 et suivants).
//!
//! Depuis le firmware 4.15, un mosaic refuse certaines commandes (copie de configuration, remise
//! à zéro, mise à jour…) tant qu'aucun utilisateur n'est connecté : `login, <utilisateur>,
//! <mot de passe>` (la première fois, avec en plus l'identifiant d'usine, pour créer
//! l'utilisateur). RTKBase crée cet utilisateur en réglant le récepteur : la ligne `login` est dans
//! son fichier `receiver_cfg/Septentrio_Mosaic-X5_4.15.cfg`, pas dans `settings.conf`.
//!
//! La station garde l'identifiant dans `secrets/septentrio-login` (deux lignes : utilisateur, mot
//! de passe ; mode 0600), l'envoie avant ses commandes (profil, firmware) et ne l'écrit jamais
//! ailleurs : l'affichage, le journal et les messages d'erreur montrent `********`. La lecture du
//! SBF n'en a pas besoin.

use std::path::{Path, PathBuf};

use anyhow::{bail, Context, Result};

/// Fichier de l'identifiant, dans `secrets/`.
pub const FILE: &str = "septentrio-login";
const MASK: &str = "********";

#[derive(Clone, PartialEq, Eq)]
pub struct RxLogin {
    pub user: String,
    password: String,
}

impl std::fmt::Debug for RxLogin {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        write!(f, "RxLogin {{ user: {:?}, password: {MASK} }}", self.user)
    }
}

/// Un champ de commande Septentrio : ni virgule, ni espace en bord, ni fin de ligne.
fn field_ok(s: &str) -> bool {
    !s.is_empty()
        && s.len() <= 64
        && s.trim() == s
        && !s.chars().any(|c| c == ',' || c.is_control())
}

impl RxLogin {
    pub fn new(user: &str, password: &str) -> Result<Self> {
        if !field_ok(user) || !field_ok(password) {
            bail!("identifiant du récepteur invalide (vide, trop long, virgule ou fin de ligne)");
        }
        Ok(Self {
            user: user.to_string(),
            password: password.to_string(),
        })
    }

    /// Ligne de commande à envoyer (sans CR LF).
    pub fn command_line(&self) -> String {
        format!("login, {}, {}", self.user, self.password)
    }

    /// Ligne affichable.
    pub fn label(&self) -> String {
        format!("login, {}, {MASK}", self.user)
    }

    /// Retire le mot de passe d'un texte (réponse du récepteur, message d'erreur).
    pub fn mask(&self, text: &str) -> String {
        text.replace(&self.password, MASK)
    }

    /// Contenu du fichier `secrets/septentrio-login`.
    pub fn file_text(&self) -> String {
        format!("{}\n{}\n", self.user, self.password)
    }

    /// Lit le contenu du fichier : deux lignes, ou une ligne `login, utilisateur, mot de passe`
    /// (celle de RTKBase).
    pub fn parse(text: &str) -> Result<Self> {
        if let Some(l) = Self::from_command_file(text) {
            return Ok(l);
        }
        let mut lines = text.lines().map(str::trim_end).filter(|l| !l.is_empty());
        match (lines.next(), lines.next(), lines.next()) {
            (Some(u), Some(p), None) => Self::new(u.trim(), p),
            _ => bail!(
                "identifiant du récepteur : deux lignes attendues (utilisateur, mot de passe)"
            ),
        }
    }

    /// La ligne `login, utilisateur, mot de passe[, utilisateur d'usine, mot de passe d'usine]`
    /// d'un fichier de commandes (réglage du mosaic par RTKBase) : l'utilisateur créé.
    pub fn from_command_file(text: &str) -> Option<Self> {
        text.lines().find_map(|l| {
            let mut f = l.trim().split(',').map(str::trim);
            let cmd = f.next()?;
            if !cmd.eq_ignore_ascii_case("login") && !cmd.eq_ignore_ascii_case("lgi") {
                return None;
            }
            Self::new(f.next()?, f.next()?).ok()
        })
    }

    pub fn path(config_dir: &Path) -> PathBuf {
        config_dir.join("secrets").join(FILE)
    }

    /// Identifiant enregistré pour cette station, s'il y en a un.
    pub fn load(config_dir: &Path) -> Result<Option<Self>> {
        let p = Self::path(config_dir);
        if !p.exists() {
            return Ok(None);
        }
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            let mode = std::fs::metadata(&p)?.permissions().mode() & 0o777;
            if mode & 0o077 != 0 {
                bail!(
                    "{} est lisible par d'autres comptes (mode {mode:o}) : chmod 600",
                    p.display()
                );
            }
        }
        let text =
            std::fs::read_to_string(&p).with_context(|| format!("lecture de {}", p.display()))?;
        Ok(Some(
            Self::parse(&text).with_context(|| p.display().to_string())?,
        ))
    }

    /// Enregistre l'identifiant (mode 0600, dossier `secrets/` en 0700).
    pub fn save(&self, config_dir: &Path) -> Result<PathBuf> {
        let dir = config_dir.join("secrets");
        std::fs::create_dir_all(&dir)?;
        let p = dir.join(FILE);
        let tmp = dir.join(format!(".{FILE}.tmp"));
        #[cfg(unix)]
        {
            use std::io::Write;
            use std::os::unix::fs::{OpenOptionsExt, PermissionsExt};
            std::fs::set_permissions(&dir, std::fs::Permissions::from_mode(0o700))?;
            let mut f = std::fs::OpenOptions::new()
                .write(true)
                .create(true)
                .truncate(true)
                .mode(0o600)
                .open(&tmp)?;
            f.write_all(self.file_text().as_bytes())?;
        }
        #[cfg(not(unix))]
        std::fs::write(&tmp, self.file_text())?;
        std::fs::rename(&tmp, &p)?;
        Ok(p)
    }
}

/// Réponse du récepteur à `login` : `Ok(())` accepté, `Err(texte masqué)` refusé, `None` pas
/// encore de réponse.
pub fn login_reply(l: &RxLogin, rx: &str) -> Option<std::result::Result<(), String>> {
    for line in rx.split('\n') {
        let Some(at) = line.find("$R") else {
            continue;
        };
        let t = line[at..].trim();
        let low = t.to_ascii_lowercase();
        if let Some(rest) = low.strip_prefix("$r:") {
            if rest.trim_start().starts_with("login") || rest.trim_start().starts_with("lgi") {
                return Some(Ok(()));
            }
        } else if let Some(rest) = low.strip_prefix("$r?") {
            if rest.trim_start().starts_with("login") || rest.trim_start().starts_with("lgi") {
                return Some(Err(l.mask(t)));
            }
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lecture_masque_et_fichier() {
        let cfg = "# réglage\nsetSBFOutput, Stream1, USB1\nlogin, base, motdepasse-1, Usine, usine-2\n#END\n";
        let l = RxLogin::from_command_file(cfg).unwrap();
        assert_eq!(l.user, "base");
        assert_eq!(l.command_line(), "login, base, motdepasse-1");
        assert!(!l.label().contains("motdepasse"));
        assert!(!format!("{l:?}").contains("motdepasse"));
        assert_eq!(RxLogin::parse(&l.file_text()).unwrap(), l);
        assert_eq!(RxLogin::parse(cfg).unwrap(), l);
        assert!(RxLogin::new("a,b", "x").is_err());
        assert!(RxLogin::new("a", "x\ny").is_err());
        assert!(RxLogin::parse("seul\n").is_err());
        assert_eq!(
            login_reply(&l, "USB1> $R: login, base, motdepasse-1\r\n"),
            Some(Ok(()))
        );
        let refus = login_reply(&l, "$R? login, base, motdepasse-1: Invalid password\r\n")
            .unwrap()
            .unwrap_err();
        assert!(!refus.contains("motdepasse") && refus.contains("Invalid"));
        assert_eq!(login_reply(&l, "$R: setPVTMode, Static\r\n"), None);

        let d = std::env::temp_dir().join(format!("rxlogin-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        assert_eq!(RxLogin::load(&d).unwrap(), None);
        let p = l.save(&d).unwrap();
        assert_eq!(RxLogin::load(&d).unwrap(), Some(l.clone()));
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            assert_eq!(
                std::fs::metadata(&p).unwrap().permissions().mode() & 0o777,
                0o600
            );
            std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o644)).unwrap();
            assert!(RxLogin::load(&d).is_err());
        }
        let _ = std::fs::remove_dir_all(&d);
    }
}

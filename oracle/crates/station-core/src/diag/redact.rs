//! Masquage des secrets dans tout ce que le diagnostic livre (journaux, rapport) : codes d'action
//! (`system::redact`), mots de passe et jetons écrits `nom=valeur` ou `"nom": "valeur"`, en-têtes
//! `Authorization`, identifiants dans une adresse (`ntrip://utilisateur:motdepasse@hôte`), et,
//! dans la configuration, toute clé dont le nom évoque un secret.

use serde_json::Value;

const MASK: &str = "•••";

/// Noms qui annoncent un secret (comparés en minuscules).
const SECRET_NAMES: [&str; 12] = [
    "password",
    "passwd",
    "pwd",
    "pass",
    "token",
    "secret",
    "api_key",
    "apikey",
    "auth",
    "community",
    "cookie",
    "credential",
];

fn secret_name(name: &str) -> bool {
    let n = name.to_ascii_lowercase();
    let n = n.trim_matches(|c: char| c == '"' || c == '\'');
    SECRET_NAMES.iter().any(|s| {
        n == *s
            || n.ends_with(&format!("_{s}"))
            || n.ends_with(&format!("-{s}"))
            || n.starts_with(&format!("{s}_"))
            || (s.len() > 4 && n.contains(s))
    })
}

/// Masque les secrets d'une ligne de texte.
pub fn text(s: &str) -> String {
    let s = crate::system::redact(s);
    let s = url_credentials(&s);
    let s = authorization(&s);
    assignments(&s)
}

/// `scheme://user:pass@host` → `scheme://user:•••@host`.
fn url_credentials(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    let mut rest = s;
    while let Some(i) = rest.find("://") {
        out.push_str(&rest[..i + 3]);
        rest = &rest[i + 3..];
        let end = rest
            .find(|c: char| c.is_whitespace() || c == '/' || c == '"' || c == '\'')
            .unwrap_or(rest.len());
        let auth = &rest[..end];
        if let Some(at) = auth.rfind('@') {
            let cred = &auth[..at];
            match cred.split_once(':') {
                Some((user, _)) => {
                    out.push_str(user);
                    out.push(':');
                    out.push_str(MASK);
                }
                None => out.push_str(MASK),
            }
            out.push_str(&auth[at..]);
            rest = &rest[end..];
        }
    }
    out.push_str(rest);
    out
}

/// `Authorization: Basic xxx` / `Bearer xxx` → masqué.
fn authorization(s: &str) -> String {
    let lower = s.to_ascii_lowercase();
    for key in ["authorization:", "basic ", "bearer "] {
        if let Some(i) = lower.find(key) {
            let start = i + key.len();
            let tail = &s[start..];
            let skip = tail.len() - tail.trim_start().len();
            let tok_end = tail[skip..]
                .find(|c: char| c.is_whitespace() || c == '"' || c == ',')
                .map(|e| skip + e)
                .unwrap_or(tail.len());
            // « Authorization: Basic xxx » : le mot du schéma est gardé, la suite masquée.
            let word = &tail[skip..tok_end];
            if key == "authorization:"
                && matches!(word.to_ascii_lowercase().as_str(), "basic" | "bearer")
            {
                continue;
            }
            if word.len() >= 6 && word != MASK {
                let mut out = String::with_capacity(s.len());
                out.push_str(&s[..start + skip]);
                out.push_str(MASK);
                out.push_str(&authorization(&s[start + tok_end..]));
                return out;
            }
        }
    }
    s.to_string()
}

/// `password=xxx`, `token: xxx`, `"secret":"xxx"` → valeur masquée.
fn assignments(s: &str) -> String {
    let b = s.as_bytes();
    let mut out = String::with_capacity(s.len());
    let mut i = 0;
    let mut last = 0;
    while i < b.len() {
        let c = b[i];
        if c == b'=' || c == b':' {
            // Nom qui précède (lettres, chiffres, _ - ").
            let mut j = i;
            while j > 0
                && (b[j - 1].is_ascii_alphanumeric()
                    || matches!(b[j - 1], b'_' | b'-' | b'"' | b'\''))
            {
                j -= 1;
            }
            let name = &s[j..i];
            if !name.is_empty() && secret_name(name) {
                // Valeur : espaces et guillemet ouvrant sautés, jusqu'au séparateur.
                let mut k = i + 1;
                while k < b.len() && b[k] == b' ' {
                    k += 1;
                }
                let quote = (k < b.len() && matches!(b[k], b'"' | b'\'')).then(|| b[k]);
                if quote.is_some() {
                    k += 1;
                }
                let start = k;
                while k < b.len() {
                    let ch = b[k];
                    let stop = match quote {
                        Some(q) => ch == q,
                        None => {
                            ch.is_ascii_whitespace()
                                || matches!(ch, b',' | b';' | b'&' | b'}' | b')')
                        }
                    };
                    if stop {
                        break;
                    }
                    k += 1;
                }
                if k > start && &s[start..k] != MASK {
                    out.push_str(&s[last..start]);
                    out.push_str(MASK);
                    last = k;
                    i = k;
                    continue;
                }
            }
        }
        i += 1;
    }
    out.push_str(&s[last..]);
    out
}

/// Configuration (JSON) : toute valeur sous une clé de secret est masquée, et chaque texte passe
/// par [`text`].
pub fn json(v: &mut Value) {
    match v {
        Value::Object(m) => {
            for (k, x) in m.iter_mut() {
                if secret_name(k) && !x.is_null() && !x.is_boolean() {
                    *x = Value::String(MASK.into());
                } else {
                    json(x);
                }
            }
        }
        Value::Array(a) => a.iter_mut().for_each(json),
        Value::String(s) => *s = text(s),
        _ => {}
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json as j;

    #[test]
    fn secrets_masques_dans_le_texte() {
        assert_eq!(
            text("connexion ntrip://base:Tr3sS3cret@caster.example:2101/MP"),
            "connexion ntrip://base:•••@caster.example:2101/MP"
        );
        assert_eq!(text("password=abc123 suite"), "password=••• suite");
        assert_eq!(
            text("smtp_password: \"x y z\" fin"),
            "smtp_password: \"•••\" fin"
        );
        assert_eq!(
            text(r#"{"token":"eyJhbGciOi","user":"moi"}"#),
            r#"{"token":"•••","user":"moi"}"#
        );
        assert_eq!(
            text("Authorization: Basic YmFzZTpzZWNyZXQ="),
            "Authorization: Basic •••"
        );
        assert_eq!(text("Bearer abcdefghijkl"), "Bearer •••");
        assert_eq!(text("code ABCDE-FGHJK"), "code •••••-•••••");
        // Rien à masquer.
        assert_eq!(
            text("caster caster.example.org:2101 relié, 12 satellites, key=temp"),
            "caster caster.example.org:2101 relié, 12 satellites, key=temp"
        );
        assert_eq!(text("http://exemple.fr/a@b"), "http://exemple.fr/a@b");
        assert_eq!(text("é password=é suite"), "é password=••• suite");
    }

    #[test]
    fn secrets_masques_dans_la_configuration() {
        let mut v = j!({
            "hub": {"url": "https://u:p@hub.example", "token_file": "/etc/x", "enabled": true},
            "notify": {"smtp_password": "abc", "webhook_url": "https://hooks/x?token=zz"},
            "pipeline": [{"outputs": [{"host": "caster.example.org", "password_file": "(fichier)", "user": "base"}]}],
            "snmp": {"community": "public"},
            "auth_required": true
        });
        json(&mut v);
        assert_eq!(v["hub"]["url"], "https://u:•••@hub.example");
        assert_eq!(v["hub"]["token_file"], "•••");
        assert_eq!(v["notify"]["smtp_password"], "•••");
        assert_eq!(v["notify"]["webhook_url"], "https://hooks/x?token=•••");
        assert_eq!(v["pipeline"][0]["outputs"][0]["password_file"], "•••");
        assert_eq!(v["pipeline"][0]["outputs"][0]["host"], "caster.example.org");
        assert_eq!(v["snmp"]["community"], "•••");
        assert_eq!(v["auth_required"], true);
    }
}

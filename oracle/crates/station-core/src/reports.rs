//! Rapports d'erreur de la station vers le Hub de RTK Community (document 15).
//!
//! Les avertissements et erreurs du cœur de la station (entrées, sorties, chaînes) sont captés par
//! une couche de journalisation, expurgés (jetons, mots de passe, phrases NMEA), regroupés par
//! heure et envoyés au hub avec le jeton de la station, au plus [`MAX_PER_HOUR`] par heure. Les
//! erreurs du client du hub lui-même ne sont pas renvoyées au hub (pas de boucle). Sans hub
//! configuré, ou avec `reports = false`, rien ne part.

use crate::sync::Recover;
use std::collections::HashMap;
use std::sync::{Mutex, OnceLock};

use serde_json::{json, Value};
use tokio::sync::mpsc;

/// Rapports au plus par heure (le hub en accepte 120 par station).
pub const MAX_PER_HOUR: usize = 30;

#[derive(Debug, Clone)]
pub struct Report {
    pub level: &'static str,
    pub code: String,
    pub message: String,
}

fn sender() -> &'static Mutex<Option<mpsc::Sender<Report>>> {
    static S: OnceLock<Mutex<Option<mpsc::Sender<Report>>>> = OnceLock::new();
    S.get_or_init(|| Mutex::new(None))
}

/// Ouvre le canal des rapports ; rend le récepteur (tâche d'envoi du client du hub).
pub fn channel() -> mpsc::Receiver<Report> {
    let (tx, rx) = mpsc::channel(64);
    *sender().recover() = Some(tx);
    rx
}

/// Expurge un message : jetons du hub, valeurs de mots de passe et de jetons, phrases NMEA.
pub fn scrub(s: &str) -> String {
    let mut out = Vec::new();
    let mut mask_next = false;
    for w in s.split_whitespace() {
        let lower = w.to_ascii_lowercase();
        if mask_next && (lower == "basic" || lower == "bearer") {
            out.push(w.to_string());
        } else if mask_next {
            out.push("[masqué]".to_string());
            mask_next = false;
        } else if w.split_once("://").is_some_and(|(_, rest)| {
            rest.split(['/', '?', '#'])
                .next()
                .is_some_and(|authority| authority.contains('@'))
        }) {
            // Masquer toute l'URL : ne pas conserver un identifiant utilisateur
            // ou une paire user:password, y compris entre parenthèses.
            out.push("[URL masquée]".to_string());
        } else if ["st1.", "rv1.", "ra1."].iter().any(|p| w.contains(p)) {
            out.push("[jeton masqué]".to_string());
        } else if w.starts_with('$')
            && w.len() > 6
            && w.get(1..6)
                .is_some_and(|t| t.bytes().all(|b| b.is_ascii_uppercase()))
        {
            // Phrase NMEA (porte une position) : réduite à son type. `get` : un caractère
            // multi-octet juste après ne doit pas faire paniquer la tâche qui journalise.
            out.push(format!("{}…", &w[..6]));
        } else if let Some((k, _)) = w.split_once('=').or_else(|| w.split_once(':')) {
            let k = k.to_ascii_lowercase();
            if [
                "password",
                "passwd",
                "pass",
                "token",
                "secret",
                "authorization",
            ]
            .iter()
            .any(|p| k.ends_with(p))
            {
                let sep = if w.contains('=') { '=' } else { ':' };
                if w.len() > k.len() + 1 {
                    out.push(format!("{k}{sep}[masqué]"));
                } else {
                    out.push(w.to_string());
                    mask_next = true;
                }
            } else {
                out.push(w.to_string());
            }
        } else if lower == "basic" || lower == "bearer" {
            out.push(w.to_string());
            mask_next = true;
        } else {
            out.push(w.to_string());
        }
    }
    out.join(" ").chars().take(2000).collect()
}

/// Empreinte de regroupement : code et message aux nombres près.
pub fn fingerprint(code: &str, message: &str) -> String {
    let mut m = String::with_capacity(message.len());
    let mut in_num = false;
    for c in message.chars() {
        if c.is_ascii_digit() {
            if !in_num {
                m.push('#');
            }
            in_num = true;
        } else {
            in_num = false;
            m.push(c);
        }
    }
    format!("{code}|{m}")
}

/// Filtre de l'heure en cours : une fois par empreinte, au plus `MAX_PER_HOUR` en tout.
#[derive(Default)]
pub struct HourFilter {
    hour: i64,
    seen: HashMap<String, ()>,
}

impl HourFilter {
    pub fn admit(&mut self, now_ms: i64, fp: &str) -> bool {
        let h = now_ms / 3_600_000;
        if h != self.hour {
            self.hour = h;
            self.seen.clear();
        }
        if self.seen.len() >= MAX_PER_HOUR || self.seen.contains_key(fp) {
            return false;
        }
        self.seen.insert(fp.to_string(), ());
        true
    }
}

/// Corps du rapport (document 15).
pub fn body(r: &Report, software: &str) -> Value {
    json!({
        "report_id": uuid::Uuid::new_v4().to_string(),
        "software": software,
        "version": env!("CARGO_PKG_VERSION"),
        "platform": format!("{}-{}", std::env::consts::OS, std::env::consts::ARCH),
        "level": r.level,
        "code": r.code,
        "message": r.message,
        "occurred_at_utc": horodate::Horodate::now().format("%Y-%m-%dT%H:%M:%S%.3fZ"),
    })
}

/// Couche de journalisation : avertissements et erreurs du cœur → canal des rapports.
pub struct ReportLayer;

struct MsgVisitor(String);

impl tracing::field::Visit for MsgVisitor {
    fn record_debug(&mut self, field: &tracing::field::Field, value: &dyn std::fmt::Debug) {
        if field.name() == "message" {
            self.0 = format!("{value:?}");
        } else {
            self.0.push_str(&format!(" {}={value:?}", field.name()));
        }
    }
    fn record_str(&mut self, field: &tracing::field::Field, value: &str) {
        if field.name() == "message" {
            self.0 = value.to_string();
        } else {
            self.0.push_str(&format!(" {}={value}", field.name()));
        }
    }
}

impl<S: tracing::Subscriber> tracing_subscriber::Layer<S> for ReportLayer {
    fn on_event(
        &self,
        event: &tracing::Event<'_>,
        _ctx: tracing_subscriber::layer::Context<'_, S>,
    ) {
        let meta = event.metadata();
        let level = match *meta.level() {
            tracing::Level::ERROR => "error",
            tracing::Level::WARN => "warning",
            _ => return,
        };
        let target = meta.target();
        // Le client du hub ne se signale pas au hub ; seules les erreurs de la station partent.
        if !(target.starts_with("station_core") || target.starts_with("ntrip"))
            || target.starts_with("station_core::hub")
            || target.starts_with("station_core::reports")
        {
            return;
        }
        let Some(tx) = sender().recover().clone() else {
            return;
        };
        let mut v = MsgVisitor(String::new());
        event.record(&mut v);
        let _ = tx.try_send(Report {
            level,
            code: target.to_string(),
            message: scrub(&v.0),
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn secrets_separes_par_blancs_et_identifiants_url() {
        for message in [
            "Authorization:\tBearer\tfixture-secret",
            "Authorization:\r\nBasic\tdXNlcjpwdw==",
            "password:\tfixture-secret",
            "source ntrip://fixture-user:fixture-secret@127.0.0.1:2101/TEST",
            "erreur (https://fixture-user:fixture-secret@example.invalid/stream)",
        ] {
            let cleaned = scrub(message);
            assert!(!cleaned.contains("fixture-secret"), "{cleaned}");
            assert!(!cleaned.contains("fixture-user"), "{cleaned}");
            assert!(!cleaned.contains("dXNlcjpwdw=="), "{cleaned}");
        }
        assert_eq!(
            scrub("HTTP 503 sur https://example.invalid/TEST"),
            "HTTP 503 sur https://example.invalid/TEST"
        );
    }

    #[test]
    fn expurgation() {
        let m = scrub("refus pour st1.abcdefghijkl.XYZ password=hunter2 Authorization: Basic dXNlcjpwdw== $GPGGA,1,2,3");
        assert!(
            !m.contains("XYZ") && !m.contains("hunter2") && !m.contains("dXNlcjpwdw"),
            "{m}"
        );
        assert!(m.contains("$GPGGA…") && !m.contains(",1,2,3"), "{m}");
        assert!(scrub("token: abc").ends_with("[masqué]"));
        // Caractère multi-octet juste après un « $ABCD » : pas de panique.
        for w in ["$ABCDé", "$éABCDE", "$AB€", "$ABCDEé,1,2"] {
            let _ = scrub(&format!("réponse du caster : {w}"));
        }
        assert!(scrub("$GNGGAé,4807.038").contains("$GNGGA…"));
    }

    #[test]
    fn une_fois_par_heure() {
        let mut f = HourFilter::default();
        let fp = fingerprint("c", "sortie STA refusée après 12 s");
        assert!(f.admit(0, &fp));
        assert!(!f.admit(1000, &fingerprint("c", "sortie STA refusée après 30 s")));
        assert!(f.admit(3_600_000, &fp));
        for i in 0..MAX_PER_HOUR {
            f.admit(3_600_001, &format!("x{i}"));
        }
        assert!(!f.admit(3_600_002, "nouveau"));
    }
}

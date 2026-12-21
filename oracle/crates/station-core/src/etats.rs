//! Journal des changements d'état visibles (liaison au hub, mode base SSR) : chaque passage
//! vert → orange → rouge, ou retour au vert, avec l'heure, la raison brute, la cause probable et
//! quoi faire, en mots simples (retour du propriétaire, 11/11/2026). Lu par Diagnostics ›
//! Journaux ; les cartes orange ou rouges y renvoient (« Voir dans Diagnostics »).
//!
//! Fichier `journal-etats.jsonl` dans le dossier de la station, 500 lignes au plus.
//!
//! Liaison au hub (retours du propriétaire du 30/11/2026, point 12) : une coupure courte qui se
//! rétablit seule n'est pas une alerte. Elle tient une seule ligne, écrite à son retour
//! ([`record_brief`]) ; seule une coupure qui dure ([`BRIEF_MS`]) ou qui ne se réglera pas en
//! réessayant devient un incident, avec sa cause probable et quoi faire.

use serde_json::{json, Value};
use std::path::Path;
use std::sync::Arc;

const FILE: &str = "journal-etats.jsonl";
const MAX: usize = 500;

/// Lit les `n` dernières entrées, la plus récente en dernier.
pub fn read(base: &Path, n: usize) -> Vec<Value> {
    let text = std::fs::read_to_string(base.join(FILE)).unwrap_or_default();
    let all: Vec<Value> = text
        .lines()
        .filter_map(|l| serde_json::from_str(l).ok())
        .collect();
    all[all.len().saturating_sub(n)..].to_vec()
}

/// Dernier niveau connu d'un sujet (`hub`, `ssr`).
fn last_level(base: &Path, subject: &str) -> Option<String> {
    read(base, MAX)
        .into_iter()
        .rev()
        .find(|e| e["subject"] == subject)
        .and_then(|e| e["level"].as_str().map(str::to_owned))
}

/// Inscrit un état s'il change (niveau `good`, `info`, `warn`, `crit`). Rend vrai si inscrit.
#[allow(clippy::too_many_arguments)]
pub fn record(
    base: &Path,
    subject: &str,
    level: &str,
    title: &str,
    reason: &str,
    cause: &str,
    todo: &str,
    link: Option<&str>,
) -> bool {
    record_since(base, subject, level, title, reason, cause, todo, link, None)
}

/// Comme [`record`], avec le vrai début de l'état quand il est connu (`since_utc`) : un incident
/// inscrit après le délai de grâce garde l'heure où la coupure a commencé.
#[allow(clippy::too_many_arguments)]
pub fn record_since(
    base: &Path,
    subject: &str,
    level: &str,
    title: &str,
    reason: &str,
    cause: &str,
    todo: &str,
    link: Option<&str>,
    since_ms: Option<i64>,
) -> bool {
    let before = last_level(base, subject);
    if before.as_deref() == Some(level) {
        return false;
    }
    // Premier état « vert » d'un sujet jamais vu : rien à raconter.
    if before.is_none() && level == "good" {
        return false;
    }
    let mut lines: Vec<String> = std::fs::read_to_string(base.join(FILE))
        .unwrap_or_default()
        .lines()
        .map(str::to_owned)
        .collect();
    let id = format!("{subject}-{}", horodate::Horodate::now().timestamp_millis());
    let mut line = json!({
        "id": id, "at_utc": horodate::Horodate::now().to_rfc3339(), "subject": subject,
        "from": before, "level": level, "title": title,
        "reason": reason.chars().take(400).collect::<String>(),
        "cause": cause, "todo": todo, "link": link,
    });
    if let Some(since) = since_ms.and_then(utc_ms) {
        line["since_utc"] = json!(since);
    }
    lines.push(line.to_string());
    let start = lines.len().saturating_sub(MAX);
    let text = lines[start..].join("\n") + "\n";
    if let Err(e) = std::fs::write(base.join(FILE), text) {
        tracing::debug!("journal des états non écrit : {e}");
        return false;
    }
    true
}

fn utc_ms(ms: i64) -> Option<String> {
    horodate::Horodate::from_timestamp_millis(ms).map(|t| t.to_rfc3339())
}

/// Coupure courte, rétablie seule : une seule ligne, écrite au retour, de niveau `good` (ce
/// n'est pas une alerte), avec son début (`since_utc`), sa durée et le message brut du début.
pub fn record_brief(
    base: &Path,
    subject: &str,
    title: &str,
    reason: &str,
    cause: &str,
    since_ms: i64,
    now_ms: i64,
) -> bool {
    let before = last_level(base, subject);
    let mut lines: Vec<String> = std::fs::read_to_string(base.join(FILE))
        .unwrap_or_default()
        .lines()
        .map(str::to_owned)
        .collect();
    lines.push(
        json!({
            "id": format!("{subject}-{now_ms}"), "at_utc": utc_ms(now_ms), "subject": subject,
            "from": before, "level": "good", "title": title,
            "reason": reason.chars().take(400).collect::<String>(),
            "cause": cause, "todo": "", "link": Value::Null,
            "since_utc": utc_ms(since_ms),
            "duration_s": now_ms.saturating_sub(since_ms).max(0).saturating_add(500) / 1000,
        })
        .to_string(),
    );
    let start = lines.len().saturating_sub(MAX);
    if let Err(e) = std::fs::write(base.join(FILE), lines[start..].join("\n") + "\n") {
        tracing::debug!("journal des états non écrit : {e}");
        return false;
    }
    true
}

/// Inscrit un événement à chaque fois (sécurité : verrou de connexion, mot de passe
/// réinitialisé), sans le filtre « l'état a changé » de [`record`].
pub fn record_event(
    base: &Path,
    subject: &str,
    level: &str,
    title: &str,
    reason: &str,
    cause: &str,
    todo: &str,
) {
    let mut lines: Vec<String> = std::fs::read_to_string(base.join(FILE))
        .unwrap_or_default()
        .lines()
        .map(str::to_owned)
        .collect();
    let id = format!("{subject}-{}", horodate::Horodate::now().timestamp_millis());
    lines.push(
        json!({
            "id": id, "at_utc": horodate::Horodate::now().to_rfc3339(), "subject": subject,
            "from": Value::Null, "level": level, "title": title,
            "reason": reason.chars().take(400).collect::<String>(),
            "cause": cause, "todo": todo, "link": Value::Null,
        })
        .to_string(),
    );
    let start = lines.len().saturating_sub(MAX);
    if let Err(e) = std::fs::write(base.join(FILE), lines[start..].join("\n") + "\n") {
        tracing::debug!("journal des états non écrit : {e}");
    }
}

/// Titre de la ligne d'une coupure courte de la liaison au hub.
pub const BRIEF_TITLE: &str = "Coupure courte de la liaison au hub, rétablie seule";

/// En dessous de cette durée, une coupure de la liaison au hub qui se rétablit seule n'est pas
/// une alerte (sauvegarde ou redémarrage du hub, microcoupure du réseau).
pub const BRIEF_MS: i64 = 120_000;

/// Le réseau de la station marche-t-il, d'après ses flux sortants ? `Some(true)` : un flux au
/// moins est branché sur son caster ; `Some(false)` : aucun, et un au moins réessaie ; `None` :
/// rien ne permet de le dire (pas de sortie vers un caster, ou pas de données à envoyer).
pub fn network_evidence(snap: &Value) -> Option<bool> {
    let states: Vec<&str> = snap["pipelines"]
        .as_array()
        .into_iter()
        .flatten()
        .flat_map(|p| p["outputs"].as_array().into_iter().flatten())
        .filter(|o| o["kind"] == "ntrip")
        .filter_map(|o| o["state"].as_str())
        .collect();
    if states.contains(&"connected") {
        Some(true)
    } else if states.contains(&"retry") {
        Some(false)
    } else {
        None
    }
}

/// Ce que dit l'état de la liaison au hub (toutes les liaisons de la station réunies) :
/// (niveau, titre, cause probable, que faire, lien). `network` : voir [`network_evidence`] ; il
/// départage « le hub ne répond pas » de « le réseau de la station est coupé ».
pub fn hub_meaning(
    states: &[&str],
    error: Option<&str>,
    network: Option<bool>,
) -> Option<(&'static str, &'static str, String, String, &'static str)> {
    if states.is_empty() {
        return None;
    }
    let err = error.unwrap_or("").to_lowercase();
    let link = "#reglages/station";
    if states.iter().all(|s| *s == "ok") {
        return Some(("good", "Relié au hub", String::new(), String::new(), link));
    }
    if states.contains(&"refused") {
        return Some(("crit", "Liaison au hub interrompue",
            "le hub a révoqué le jeton de la station (station retirée ou validation annulée par l'administrateur)".into(),
            "refaire l'appairage dans Réglages › Station › Hub, ou demander à l'administrateur du hub".into(), link));
    }
    if states.contains(&"error") {
        let cause = if err.contains("certificat") {
            "le certificat du hub a changé ou ne correspond plus à son adresse"
        } else {
            "le hub répond par une erreur qui ne se règle pas en réessayant"
        };
        return Some(("crit", "Liaison au hub interrompue", cause.into(),
            "vérifier l'adresse du hub et, si son certificat a été refait, refaire l'appairage (Réglages › Station › Hub)".into(), link));
    }
    // Aucune réponse du hub (délai dépassé, connexion refusée ou fermée) : cela ne dit pas, à soi
    // seul, que le réseau de la station est en cause.
    let transport = err.contains("injoignable")
        || err.contains("network")
        || err.contains("réseau")
        || err.contains("timed out");
    let (cause, todo) = match (transport, network) {
        (false, _) => (
            "le hub ne répond pas encore ou répond lentement",
            "rien à faire si cela se rétablit seul : la station réessaie ; si cela dure, vérifier que le hub est allumé",
        ),
        (true, Some(true)) => (
            "le hub n'a pas répondu à temps, alors que les flux de la station partent normalement : son réseau marche, c'est le hub qui est occupé ou qui redémarre",
            "rien à faire si cela se rétablit seul : la station réessaie ; si cela dure, vérifier que le hub est allumé",
        ),
        (true, Some(false)) => (
            "le réseau de la station semble coupé : ses flux ne partent plus non plus (câble, box, Wi-Fi)",
            "vérifier le réseau de la station (Diagnostics › Réseau) ; la station réessaie seule",
        ),
        (true, None) => (
            "le hub n'a pas répondu à temps : hub occupé, en redémarrage ou éteint, ou réseau coupé entre la station et le hub",
            "vérifier que le hub est allumé, puis le réseau de la station (Diagnostics › Réseau) ; la station réessaie seule",
        ),
    };
    Some((
        "warn",
        "Liaison au hub en cours de rétablissement",
        cause.into(),
        todo.into(),
        link,
    ))
}

/// Ce que la boucle retient d'un passage à l'autre.
#[derive(Debug, Default, Clone, PartialEq, Eq)]
pub struct Memory {
    /// Début de la coupure en cours (premier passage où la liaison n'était plus bonne).
    pub since_ms: Option<i64>,
    /// Message brut et cause probable relevés à ce moment-là.
    pub reason: String,
    pub cause: String,
    /// La coupure est inscrite comme incident : elle a duré, ou elle ne se réglera pas seule.
    pub open: bool,
}

/// Un passage de la boucle : inscrit ce qui doit l'être d'après l'instantané de l'état partagé.
/// Rend vrai si une ligne a été écrite.
pub fn tick(base: &Path, snap: &Value, now_ms: i64, mem: &mut Memory) -> bool {
    let hubs = snap["hubs"].as_array().cloned().unwrap_or_default();
    // `starting` : la liaison n'a pas encore fait son premier essai (démarrage ou mise à jour
    // lents). Ce n'est pas une coupure : on n'en tient pas compte, comme d'une liaison coupée
    // dans les réglages.
    let states: Vec<&str> = hubs
        .iter()
        .filter_map(|h| h["state"].as_str())
        .filter(|s| !matches!(*s, "disabled" | "starting"))
        .collect();
    let error = hubs.iter().find_map(|h| h["last_error"].as_str());
    let Some((level, title, cause, todo, link)) =
        hub_meaning(&states, error, network_evidence(snap))
    else {
        return false;
    };
    let reason = error.unwrap_or("");
    match level {
        "good" => {
            let was = std::mem::take(mem);
            // Un incident déjà inscrit (par ce passage ou avant un redémarrage) se ferme par un
            // retour au vert ordinaire ; sinon la coupure, courte, tient une seule ligne.
            let incident = matches!(last_level(base, "hub").as_deref(), Some("warn" | "crit"));
            match was.since_ms {
                Some(since) if !was.open && !incident => record_brief(
                    base,
                    "hub",
                    BRIEF_TITLE,
                    &was.reason,
                    &was.cause,
                    since,
                    now_ms,
                ),
                _ => record(base, "hub", level, title, reason, &cause, &todo, Some(link)),
            }
        }
        "warn" => {
            if mem.since_ms.is_none() {
                mem.since_ms = Some(now_ms);
                mem.reason = reason.to_owned();
                mem.cause = cause.clone();
            }
            let since = mem.since_ms.unwrap_or(now_ms);
            if !mem.open && now_ms.saturating_sub(since) < BRIEF_MS {
                return false;
            }
            mem.open = true;
            record_since(
                base,
                "hub",
                level,
                title,
                reason,
                &cause,
                &todo,
                Some(link),
                Some(since),
            )
        }
        _ => {
            // Jeton révoqué, certificat refusé : réessayer n'y changera rien, on le dit aussitôt.
            let since = *mem.since_ms.get_or_insert(now_ms);
            mem.open = true;
            record_since(
                base,
                "hub",
                level,
                title,
                reason,
                &cause,
                &todo,
                Some(link),
                Some(since),
            )
        }
    }
}

/// Pas de la boucle : assez court pour dater une coupure à 10 s près.
pub const STEP_MS: u64 = 10_000;

/// Toutes les 10 s : inscrit les changements de la liaison au hub.
pub async fn run(shared: Arc<crate::state::Shared>, base: std::path::PathBuf) {
    let mut mem = Memory::default();
    loop {
        tokio::time::sleep(std::time::Duration::from_millis(STEP_MS)).await;
        tick(&base, &shared.snapshot(), crate::state::now_ms(), &mut mem);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn seuls_les_changements_sont_inscrits_avec_cause_et_que_faire() {
        let d = tempfile::tempdir().unwrap();
        // Vert d'emblée : rien.
        assert!(!record(
            d.path(),
            "hub",
            "good",
            "Relié au hub",
            "",
            "",
            "",
            None
        ));
        let (lv, t, c, q, l) = hub_meaning(
            &["retry"],
            Some("hub injoignable : connexion refusée"),
            None,
        )
        .unwrap();
        assert_eq!(
            (lv, t),
            ("warn", "Liaison au hub en cours de rétablissement")
        );
        assert!(c.contains("réseau") && q.contains("Diagnostics › Réseau"));
        assert!(record(
            d.path(),
            "hub",
            lv,
            t,
            "hub injoignable",
            &c,
            &q,
            Some(l)
        ));
        // Même niveau : pas de doublon.
        assert!(!record(
            d.path(),
            "hub",
            lv,
            t,
            "hub injoignable",
            &c,
            &q,
            Some(l)
        ));
        let (lv, t, c, q, _) = hub_meaning(&["refused", "ok"], None, None).unwrap();
        assert_eq!(lv, "crit");
        assert!(c.contains("révoqué") && q.contains("refaire l'appairage"));
        assert!(record(d.path(), "hub", lv, t, "401", &c, &q, None));
        // Retour au vert : inscrit.
        assert!(record(
            d.path(),
            "hub",
            "good",
            "Relié au hub",
            "",
            "",
            "",
            None
        ));
        let e = read(d.path(), 10);
        assert_eq!(e.len(), 3);
        assert_eq!(e[1]["from"], "warn");
        assert_eq!(e[2]["level"], "good");
        assert!(hub_meaning(&[], None, None).is_none());
        // Bornes : 500 lignes au plus.
        for i in 0..600 {
            record(
                d.path(),
                "ssr",
                if i % 2 == 0 { "warn" } else { "good" },
                "x",
                "",
                "",
                "",
                None,
            );
        }
        assert_eq!(read(d.path(), 10_000).len(), 500);
    }

    fn snap(hub: &str, error: Option<&str>, output: Option<&str>) -> Value {
        let outputs: Vec<Value> = output
            .iter()
            .map(|s| json!({"kind": "ntrip", "state": s}))
            .chain([json!({"kind": "file", "state": "writing"})])
            .collect();
        json!({
            "hubs": [{"state": hub, "last_error": error}],
            "pipelines": [{"id": "A", "outputs": outputs}],
        })
    }

    const NET: &str = "network : error sending request";

    /// Retours du propriétaire du 30/11/2026, point 12 : la coupure de 02:30 (30 s à 1 min,
    /// rétablie seule) n'est pas une alerte et tient une seule ligne, sans « câble, box, Wi-Fi ».
    #[test]
    fn une_coupure_courte_retablie_seule_tient_une_ligne_sans_alerte() {
        let d = tempfile::tempdir().unwrap();
        let mut mem = Memory::default();
        let t0 = 1_796_175_102_000; // 2026-12-02T01:31:42Z
        assert!(!tick(
            d.path(),
            &snap("ok", None, Some("connected")),
            t0 - 10_000,
            &mut mem
        ));
        // 40 s de coupure, les flux de la station partent toujours : rien n'est inscrit.
        for k in 0..4 {
            assert!(!tick(
                d.path(),
                &snap("retry", Some(NET), Some("connected")),
                t0 + k * 10_000,
                &mut mem
            ));
        }
        assert!(
            read(d.path(), 10).is_empty(),
            "aucune alerte pendant la coupure"
        );
        // Retour : une seule ligne, datée du début, avec la durée.
        assert!(tick(
            d.path(),
            &snap("ok", None, Some("connected")),
            t0 + 40_000,
            &mut mem
        ));
        let e = read(d.path(), 10);
        assert_eq!(e.len(), 1);
        assert_eq!(e[0]["level"], "good");
        assert_eq!(e[0]["title"], BRIEF_TITLE);
        assert_eq!(e[0]["since_utc"], "2026-12-02T01:31:42+00:00");
        assert_eq!(e[0]["at_utc"], "2026-12-02T01:32:22+00:00");
        assert_eq!(e[0]["duration_s"], 40);
        assert_eq!(e[0]["reason"], NET);
        assert_eq!(e[0]["todo"], "");
        let cause = e[0]["cause"].as_str().unwrap();
        assert!(cause.contains("c'est le hub qui est occupé"), "{cause}");
        assert!(
            !cause.contains("câble") && !cause.contains("box"),
            "{cause}"
        );
        assert_eq!(mem, Memory::default());
        // Vert ensuite : rien de plus (pas de « Relié au hub » en double).
        assert!(!tick(
            d.path(),
            &snap("ok", None, Some("connected")),
            t0 + 50_000,
            &mut mem
        ));
        assert_eq!(read(d.path(), 10).len(), 1);
    }

    #[test]
    fn une_coupure_qui_dure_devient_un_incident_date_de_son_debut() {
        let d = tempfile::tempdir().unwrap();
        let mut mem = Memory::default();
        let t0 = 1_796_175_102_000;
        let bad = snap("retry", Some(NET), Some("retry"));
        for k in 0..12 {
            assert!(
                !tick(d.path(), &bad, t0 + k * 10_000, &mut mem),
                "passage {k}"
            );
        }
        // Deux minutes : incident, avec cause et quoi faire ; ici le réseau est en cause (les
        // flux ne partent plus non plus).
        assert!(tick(d.path(), &bad, t0 + BRIEF_MS, &mut mem));
        assert!(
            !tick(d.path(), &bad, t0 + BRIEF_MS + 10_000, &mut mem),
            "pas de doublon"
        );
        let e = read(d.path(), 10);
        assert_eq!(e.len(), 1);
        assert_eq!(e[0]["level"], "warn");
        assert_eq!(e[0]["since_utc"], "2026-12-02T01:31:42+00:00");
        assert!(e[0]["cause"]
            .as_str()
            .unwrap()
            .contains("câble, box, Wi-Fi"));
        assert!(e[0]["todo"]
            .as_str()
            .unwrap()
            .contains("Diagnostics › Réseau"));
        // Retour au vert : l'incident se ferme par une ligne ordinaire.
        assert!(tick(
            d.path(),
            &snap("ok", None, Some("connected")),
            t0 + 300_000,
            &mut mem
        ));
        let e = read(d.path(), 10);
        assert_eq!(
            (e.len(), e[1]["level"].as_str(), e[1]["title"].as_str()),
            (2, Some("good"), Some("Relié au hub"))
        );
        assert!(e[1].get("since_utc").is_none());
    }

    #[test]
    fn un_refus_est_dit_aussitot_et_un_incident_d_avant_redemarrage_se_ferme() {
        let d = tempfile::tempdir().unwrap();
        let mut mem = Memory::default();
        // Jeton révoqué : pas de délai de grâce.
        assert!(tick(
            d.path(),
            &snap("refused", Some("401 token_revoked"), None),
            1_000,
            &mut mem
        ));
        assert_eq!(read(d.path(), 10)[0]["level"], "crit");
        // La station redémarre (mémoire neuve) pendant l'incident, puis une coupure courte : le
        // retour ferme l'incident ouvert, il n'est pas pris pour une coupure courte.
        let mut mem = Memory::default();
        assert!(!tick(
            d.path(),
            &snap("retry", Some(NET), None),
            20_000,
            &mut mem
        ));
        assert!(tick(d.path(), &snap("ok", None, None), 30_000, &mut mem));
        let e = read(d.path(), 10);
        assert_eq!((e.len(), e[1]["title"].as_str()), (2, Some("Relié au hub")));
    }

    /// Relecture de la PR #73 : l'état initial `starting` de la liaison (avant le premier essai)
    /// n'est pas une coupure. Un démarrage ou une mise à jour lents ne laissent aucune ligne ;
    /// une vraie coupure après un premier `ok` reste une coupure courte.
    #[test]
    fn le_demarrage_de_la_liaison_n_est_pas_une_coupure() {
        let d = tempfile::tempdir().unwrap();
        let mut mem = Memory::default();
        let t0 = 1_796_175_102_000;
        // Premiers passages : la liaison démarre encore (journal vide, puis vert).
        for k in 0..3 {
            assert!(!tick(
                d.path(),
                &snap("starting", None, Some("connected")),
                t0 + k * 10_000,
                &mut mem
            ));
            assert_eq!(mem, Memory::default(), "passage {k}");
        }
        assert!(!tick(
            d.path(),
            &snap("ok", None, Some("connected")),
            t0 + 30_000,
            &mut mem
        ));
        assert!(read(d.path(), 10).is_empty(), "rien au démarrage");
        // Même chose avec un journal déjà rempli (mise à jour lente après un retour au vert).
        assert!(record(d.path(), "hub", "warn", "x", "", "", "", None));
        assert!(record(
            d.path(),
            "hub",
            "good",
            "Relié au hub",
            "",
            "",
            "",
            None
        ));
        let mut mem = Memory::default();
        assert!(!tick(
            d.path(),
            &snap("starting", None, None),
            t0 + 300_000,
            &mut mem
        ));
        assert!(!tick(
            d.path(),
            &snap("ok", None, None),
            t0 + 310_000,
            &mut mem
        ));
        assert_eq!(read(d.path(), 10).len(), 2, "aucune ligne en plus");
        // Une vraie coupure ensuite reste une coupure courte, comme avant.
        for k in 0..4 {
            assert!(!tick(
                d.path(),
                &snap("retry", Some(NET), Some("connected")),
                t0 + 320_000 + k * 10_000,
                &mut mem
            ));
        }
        assert!(tick(
            d.path(),
            &snap("ok", None, Some("connected")),
            t0 + 360_000,
            &mut mem
        ));
        let e = read(d.path(), 10);
        assert_eq!((e.len(), e[2]["title"].as_str()), (3, Some(BRIEF_TITLE)));
        assert_eq!(e[2]["duration_s"], 40);
    }

    #[test]
    fn la_cause_depend_de_ce_que_la_station_sait_de_son_reseau() {
        let cause =
            |err: &str, net: Option<bool>| hub_meaning(&["retry"], Some(err), net).unwrap().2;
        // Délai dépassé alors que les flux partent : ce n'est pas le câble.
        assert!(cause(NET, Some(true)).contains("son réseau marche"));
        assert!(!cause(NET, Some(true)).contains("câble"));
        // Les flux ne partent plus non plus : le réseau de la station.
        assert!(cause(NET, Some(false)).contains("câble, box, Wi-Fi"));
        // Rien pour en juger : on ne désigne ni l'un ni l'autre.
        assert!(cause(NET, None).contains("hub occupé, en redémarrage ou éteint, ou réseau coupé"));
        // Le hub a répondu par une erreur : le réseau n'est pas en cause, quoi qu'il arrive.
        let busy = "503 unavailable : service momentanément indisponible";
        assert_eq!(
            cause(busy, Some(false)),
            "le hub ne répond pas encore ou répond lentement"
        );
        // Indice du réseau : un flux branché suffit ; sans sortie vers un caster, aucun indice.
        assert_eq!(
            network_evidence(&snap("ok", None, Some("connected"))),
            Some(true)
        );
        assert_eq!(
            network_evidence(&snap("ok", None, Some("retry"))),
            Some(false)
        );
        assert_eq!(
            network_evidence(&snap("ok", None, Some("waiting_data"))),
            None
        );
        assert_eq!(network_evidence(&snap("ok", None, None)), None);
        assert_eq!(network_evidence(&json!({})), None);
    }
}

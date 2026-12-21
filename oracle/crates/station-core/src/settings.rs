//! Réglages depuis la page de la station en service (lot S1 de l'audit RTKBase) : casters,
//! récepteurs, nom de la station.
//!
//! Chaque changement est une opération nommée ([`Change`]), appliquée au document TOML en
//! **gardant les commentaires** (toml_edit), vérifiée (`Config::validate`) avant toute écriture,
//! puis écrite après copie `station.toml.avant-reglage-<date>`. Le mot de passe d'un caster va
//! dans `secrets/caster-<chaîne>-<hôte>-<point de montage>` (0600), jamais dans `station.toml`,
//! jamais dans le journal (`reglages.jsonl`) ni dans une réponse. L'écriture demande le code
//! d'action (ou le code TOTP) du propriétaire ; la station redémarre ensuite d'elle-même
//! (code 76, `Restart=always`).

use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};

use anyhow::{bail, Context, Result};
use serde::Deserialize;
use serde_json::{json, Value};
use toml_edit::{value, ArrayOfTables, DocumentMut, Item, Table};

use crate::config::{Config, Input, Output};
use crate::setup::SetupInput;
use crate::Edition;

/// Journal des réglages appliqués (une ligne JSON par changement, sans secret).
pub const JOURNAL_FILE: &str = "reglages.jsonl";

/// Sortie d'un récepteur vers le caster du hub, remise par l'appairage (jamais saisie à la main).
#[derive(Clone)]
pub struct HubCaster {
    pub pipeline: String,
    pub host: String,
    pub port: u16,
    pub mountpoint: String,
    pub user: String,
    pub password: String,
}

/// Un changement demandé depuis la page. Pas de `Debug` ni de `Serialize` : le mot de passe ne
/// doit apparaître nulle part.
#[derive(Clone, Deserialize)]
#[serde(tag = "op", rename_all = "snake_case", deny_unknown_fields)]
pub enum Change {
    /// Ajoute (`index` absent) ou modifie (`index` = rang dans les sorties de la chaîne) un caster.
    /// À la modification, un mot de passe absent garde celui en place.
    CasterSet {
        pipeline: String,
        #[serde(default)]
        index: Option<usize>,
        host: String,
        #[serde(default = "ntrip_port")]
        port: u16,
        mountpoint: String,
        #[serde(default = "two")]
        version: u8,
        #[serde(default)]
        user: Option<String>,
        #[serde(default)]
        password: Option<String>,
        #[serde(default)]
        name: Option<String>,
        #[serde(default)]
        tls: bool,
        /// Types RTCM retirés pour ce caster seulement (ex. `[1230]`).
        #[serde(default)]
        drop_types: Vec<u16>,
        /// Ne garde que ces types pour ce caster (vide : tous).
        #[serde(default)]
        keep_types: Vec<u16>,
        /// Antenne présentée à ce caster : `declared` (antenne réelle) ou `null`
        /// (ADVNULLANTENNA, convention Centipède) ; absent : inchangée.
        #[serde(default)]
        antenna: Option<String>,
    },
    /// Retire une sortie (caster, serveur TCP ou fichiers) par son rang.
    CasterRemove { pipeline: String, index: usize },
    /// Ajoute une chaîne (un récepteur) ; `id` libre (`base2`, `base3`… sinon).
    ReceiverAdd {
        #[serde(default)]
        id: Option<String>,
        input: SetupInput,
        #[serde(default)]
        station_id: Option<u16>,
        #[serde(default)]
        antenna: Option<String>,
    },
    /// Retire une chaîne et sa liaison hub éventuelle. Les fichiers de secrets sont gardés.
    ReceiverRemove { id: String },
    /// Nom affiché de la station.
    StationName {
        name: String,
        /// Sous-titre des pages ; vide : retour au sous-titre par défaut. Absent : inchangé.
        #[serde(default)]
        tagline: Option<String>,
    },
    /// Position déclarée de la chaîne (ARP, RGF93/ETRS89 ou WGS84 selon le récepteur) en
    /// latitude, longitude (degrés) et hauteur ellipsoïdale (m) ; remplace `ecef` s'il y en avait.
    PositionSet {
        pipeline: String,
        /// Latitude, longitude (degrés), hauteur ellipsoïdale (m) ; ou `ecef`.
        #[serde(default)]
        lat: Option<f64>,
        #[serde(default)]
        lon: Option<f64>,
        #[serde(default)]
        h: Option<f64>,
        /// Position ECEF (m), à la place de latitude, longitude, hauteur.
        #[serde(default)]
        ecef: Option<[f64; 3]>,
        #[serde(default)]
        antenna_height_m: Option<f64>,
        /// Repère (`RGF93`, `ETRS89`, `WGS84`…) ; vide : retiré.
        #[serde(default)]
        frame: Option<String>,
        /// Origine (texte libre, 160 caractères au plus) ; vide : retirée.
        #[serde(default)]
        origin: Option<String>,
    },
    /// Ajoute (`index` absent) ou modifie une sortie locale : caster NTRIP local
    /// (`ntrip_caster` : `listen`, `mountpoint`, utilisateur et mot de passe facultatifs), serveur
    /// TCP (`tcp_server` : `listen`) ou port série (`serial` : `device`, `baud`).
    LocalSet {
        pipeline: String,
        #[serde(default)]
        index: Option<usize>,
        kind: String,
        #[serde(default)]
        listen: Option<String>,
        #[serde(default)]
        mountpoint: Option<String>,
        #[serde(default)]
        user: Option<String>,
        #[serde(default)]
        password: Option<String>,
        #[serde(default)]
        max_clients: Option<usize>,
        #[serde(default)]
        device: Option<String>,
        #[serde(default)]
        baud: Option<u32>,
    },
    /// Suspend (`enabled = false`) ou reprend une sortie, sans la retirer.
    OutputEnable {
        pipeline: String,
        index: usize,
        enabled: bool,
    },
    /// Suspend ou reprend une chaîne entière (récepteur non lu, aucune sortie).
    PipelineEnable { id: String, enabled: bool },
    /// Vitesse du port série d'une entrée (après « Configurer mon récepteur » qui l'a changée).
    InputBaud {
        pipeline: String,
        #[serde(default)]
        index: usize,
        baud: u32,
    },
    /// Ajoute (`index` absent) ou modifie un enregistrement : RINEX natif (`kind = "rinex"`,
    /// 3.04 ou 4.02, horaire ou quotidien, gzip) ou RTCM brut (`kind = "rtcm"`). Dossier par
    /// défaut : `enregistrements/<chaîne>` à côté de `station.toml`.
    RecordingSet {
        pipeline: String,
        #[serde(default)]
        index: Option<usize>,
        #[serde(default = "rinex")]
        kind: String,
        #[serde(default = "v402")]
        version: String,
        #[serde(default = "hourly")]
        period: String,
        #[serde(default = "one")]
        interval_s: f64,
        #[serde(default = "thirty")]
        keep_days: u32,
        #[serde(default = "yes")]
        gzip: bool,
        /// Observations en Hatanaka (`…_MO.crx`), RINEX seulement.
        #[serde(default)]
        hatanaka: bool,
        #[serde(default)]
        marker: Option<String>,
        #[serde(default)]
        dir: Option<String>,
        /// Envoi de chaque fichier RINEX fermé vers un dépôt rclone (`"dépôt:chemin"`).
        #[serde(default)]
        push: Option<String>,
    },
    /// Alertes envoyées (`[notify]`) : canaux, niveau, silence. Un jeton absent garde celui en
    /// place ; un canal vide est retiré (son jeton aussi).
    NotifySet {
        #[serde(default)]
        ntfy: Option<String>,
        #[serde(default)]
        ntfy_token: Option<String>,
        #[serde(default)]
        webhook: Option<String>,
        #[serde(default)]
        webhook_token: Option<String>,
        #[serde(default)]
        telegram_chat_id: Option<String>,
        #[serde(default)]
        telegram_token: Option<String>,
        /// Courriel : destinataires, serveur SMTP, compte, mot de passe (écrit dans
        /// `secrets/notify-smtp`), expéditeur.
        #[serde(default)]
        email_to: Option<String>,
        #[serde(default)]
        email_smtp: Option<String>,
        #[serde(default)]
        email_user: Option<String>,
        #[serde(default)]
        email_password: Option<String>,
        #[serde(default)]
        email_from: Option<String>,
        #[serde(default = "warning")]
        min_level: String,
        #[serde(default = "quiet")]
        quiet_s: u64,
        #[serde(default = "yes")]
        resolved: bool,
    },
    /// Retire `[notify]` (les fichiers de jetons sont gardés).
    NotifyRemove,
    /// Nouveau mot de passe de la station (haché dans `secrets/ui-password`) : appliqué par l'API
    /// sans redémarrage (`uiauth::Login::change`), tous les appareils sont déconnectés.
    UiPasswordSet {
        password: String,
        /// Mot de passe actuel, exigé par l'API pour changer (demande du propriétaire, 12/11/2026).
        #[serde(default)]
        current: String,
    },
    /// La lecture aussi demande la connexion (`[api] user`), ou redevient libre.
    UiReadProtect { enabled: bool },
    /// Antenne de la chaîne : type IGS et radôme (`TWIVSP6037L NONE`), numéro de série, hauteur
    /// d'ARP, groupe d'antenne (récepteurs sur la même antenne), décalage du centre de phase L1
    /// [nord, est, haut] en mm (nécessaire aux casters en ADVNULLANTENNA). Vide : retiré.
    AntennaSet {
        pipeline: String,
        #[serde(default)]
        antenna: Option<String>,
        #[serde(default)]
        antenna_serial: Option<String>,
        #[serde(default)]
        antenna_height_m: Option<f64>,
        #[serde(default)]
        antenna_group: Option<String>,
        #[serde(default)]
        pco_l1_neu_mm: Option<[f64; 3]>,
    },
    /// Déplace une sortie (caster, caster local, TCP, série, enregistrement) vers une autre chaîne.
    OutputMove {
        pipeline: String,
        index: usize,
        to: String,
    },
    /// Secours d'une chaîne par les récepteurs d'autres chaînes (Master), dans l'ordre ; vide :
    /// plus de secours par une autre chaîne (les entrées propres de la chaîne restent).
    SecoursSet { pipeline: String, from: Vec<String> },
    /// Complément de constellations par des chaînes de la même antenne (Master) ; vide : retiré.
    CompleteSet { pipeline: String, from: Vec<String> },
    /// Chaîne expérimentale : prend le récepteur de `source` (même position, même antenne) pour un
    /// point de montage à part, à compléter ensuite (`complete_set`) sans toucher à `source`.
    ExperimentalAdd { id: String, source: String },
    /// Contrôle de position de l'antenne de la chaîne depuis une autre chaîne (`None` : retiré).
    MonitorSet {
        pipeline: String,
        #[serde(default)]
        reference: Option<String>,
    },
    /// Base voisine reçue en NTRIP (chaîne sans sortie), pour le contrôle de position.
    NeighborAdd {
        id: String,
        host: String,
        #[serde(default = "ntrip_port")]
        port: u16,
        mountpoint: String,
        #[serde(default)]
        user: Option<String>,
        #[serde(default)]
        password: Option<String>,
        #[serde(default)]
        tls: bool,
    },
    /// Même groupe d'antenne pour plusieurs chaînes (récepteurs sur une même antenne), sans
    /// toucher au reste de leur déclaration ; `None` : groupe retiré.
    AntennaGroupSet {
        pipelines: Vec<String>,
        #[serde(default)]
        group: Option<String>,
    },
    /// Modèle multi-récepteurs mis en place d'un coup (récepteurs `a` et `b`) : `temps_reel`
    /// (b complète a et prend son relais, même antenne : tous les casters de a), `secours` (b
    /// prend le relais de a), `complement` (point de montage expérimental : a complété par b),
    /// `rinex` (enregistrement RINEX quotidien à 1 s sur b, pour le levé), `ssr` (base
    /// expérimentale : a pour Centipède, b pour le hub et le RINEX, même antenne ; seule la
    /// fonction prioritaire, `priority`, est reprise par l'autre récepteur).
    Model {
        model: String,
        a: String,
        b: String,
        /// Groupe d'antenne commun (complément) ; défaut : celui de a, sinon « antenne-<a> ».
        #[serde(default)]
        group: Option<String>,
        /// Identifiant de la chaîne expérimentale (complément) ; défaut : « <a>-exp ».
        #[serde(default)]
        id: Option<String>,
        /// Base SSR : fonction gardée si un récepteur tombe, `centipede` (défaut) ou `ssr`.
        #[serde(default)]
        priority: Option<String>,
    },
    /// Liaison de la chaîne avec un Hub de RTK Community : adresse, jeton (`st1.…`, absent : celui en
    /// place), AC du hub en PEM (absente : celle en place), télémétrie, mises à jour du récepteur.
    HubSet {
        pipeline: String,
        url: String,
        #[serde(default)]
        token: Option<String>,
        #[serde(default)]
        ca_pem: Option<String>,
        #[serde(default)]
        telemetry: bool,
        #[serde(default)]
        receiver_updates: bool,
    },
    /// Internal result of a code-confirmed pairing, never accepted as a raw UI settings action.
    #[serde(skip)]
    HubPaired {
        pipeline: String,
        url: String,
        token: String,
        ca_pem: String,
        signing_key: String,
        replace: bool,
        expected_config: String,
        /// Autres récepteurs reliés par la même démarche (11/11) : (récepteur, jeton).
        more: Vec<(String, String)>,
        /// Sorties vers le caster du hub, identifiants de source générés par le hub (11/11).
        casters: Vec<HubCaster>,
    },
    #[serde(skip)]
    HubRotate {
        pipeline: Option<String>,
        expected_config: String,
        chain: serde_json::Value,
    },
    /// Retire la liaison hub de la chaîne (jeton et AC gardés dans `secrets/`).
    HubRemove { pipeline: String },
    /// Autorise ou non le hub à mettre à jour la Station (contrat 17), pour toute la liaison.
    HubStationUpdates { enabled: bool },
    /// Remet en service une copie de `station.toml` (`station.toml.avant-…`) : la copie est
    /// vérifiée pour l'édition, la configuration du moment est copiée à son tour.
    ConfigRestore { name: String },
}

fn warning() -> String {
    "warning".into()
}
fn quiet() -> u64 {
    300
}

fn rinex() -> String {
    "rinex".into()
}
fn v402() -> String {
    "4.02".into()
}
fn hourly() -> String {
    "hourly".into()
}
fn one() -> f64 {
    1.0
}
fn thirty() -> u32 {
    30
}
fn yes() -> bool {
    true
}

fn ntrip_port() -> u16 {
    2101
}
fn two() -> u8 {
    2
}

/// Ce que l'application a produit : description sans secret, et secret à écrire (chemin relatif
/// au dossier de configuration, valeur) avant la mise en place de la configuration.
pub struct Applied {
    pub what: String,
    pub secrets: Vec<(PathBuf, String)>,
}

impl Applied {
    fn new(what: String, secret: Option<(PathBuf, String)>) -> Self {
        Self {
            what,
            secrets: secret.into_iter().collect(),
        }
    }
}

fn pipelines_mut(doc: &mut DocumentMut) -> Result<&mut ArrayOfTables> {
    doc.get_mut("pipeline")
        .and_then(|p| p.as_array_of_tables_mut())
        .context("station.toml : pas de table [[pipeline]]")
}

fn pipeline_mut<'a>(doc: &'a mut DocumentMut, id: &str) -> Result<&'a mut Table> {
    pipelines_mut(doc)?
        .iter_mut()
        .find(|t| t.get("id").and_then(|v| v.as_str()) == Some(id))
        .with_context(|| format!("chaîne {id} introuvable"))
}

fn clean(s: &str) -> String {
    s.trim().to_string()
}

/// Partie de nom de fichier tirée d'un hôte ou d'un point de montage.
fn slug(s: &str) -> String {
    let t: String = s
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() || c == '-' || c == '_' {
                c.to_ascii_lowercase()
            } else {
                '_'
            }
        })
        .collect();
    t.chars().take(40).collect()
}

fn check_id(id: &str) -> Result<()> {
    if id.is_empty()
        || id.len() > 32
        || !id
            .chars()
            .all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_')
    {
        bail!("identifiant de chaîne invalide : lettres, chiffres, « - » et « _ » (32 au plus)");
    }
    Ok(())
}

/// Hôte d'une adresse `https://hôte:port/…` (crochets IPv6 retirés).
fn url_host(url: &str) -> &str {
    let rest = url.split_once("://").map_or(url, |(_, r)| r);
    let rest = rest.split('/').next().unwrap_or("");
    let rest = rest.rsplit_once('@').map_or(rest, |(_, h)| h);
    if let Some(v6) = rest.strip_prefix('[') {
        return v6.split(']').next().unwrap_or("");
    }
    rest.split(':').next().unwrap_or("")
}

/// Modèle « base SSR » : ce que Ginan, sur le serveur du hub, attend du flux de la chaîne `b`
/// (MSM7 complet, éphémérides, 1005/1006 et 1033 de l'antenne réelle). Rien n'est modifié : la
/// liste dit ce qui manque. La sortie vers le hub est la sortie NTRIP nommée « hub » ou dont
/// l'hôte est celui d'une liaison `[[hub]]`.
pub fn ssr_hub_checks(cfg: &Config, b: &str) -> Vec<String> {
    use crate::config::AntennaProfile;
    let mut w = Vec::new();
    let Some(p) = cfg.pipelines.iter().find(|p| p.id == b) else {
        return vec![format!("chaîne {b} introuvable")];
    };
    let types = |v: &[u16]| {
        v.iter()
            .map(|t| t.to_string())
            .collect::<Vec<_>>()
            .join(", ")
    };
    if !p.filter.keep_types.is_empty() {
        w.push(format!(
            "la chaîne {b} ne garde que les types {} : retirez ce filtre",
            types(&p.filter.keep_types)
        ));
    }
    if !p.filter.drop_types.is_empty() {
        w.push(format!(
            "la chaîne {b} retire les types {} : retirez ce filtre",
            types(&p.filter.drop_types)
        ));
    }
    let hub_hosts: Vec<&str> = cfg
        .hub
        .iter()
        .map(|h| url_host(&h.url))
        .filter(|h| !h.is_empty())
        .collect();
    let to_hub: Vec<&Output> = p
        .outputs
        .iter()
        .filter(|o| match o {
            Output::Ntrip { name, host, .. } => {
                name.as_deref()
                    .is_some_and(|n| n.trim().eq_ignore_ascii_case("hub"))
                    || hub_hosts.iter().any(|h| h.eq_ignore_ascii_case(host))
            }
            _ => false,
        })
        .collect();
    if to_hub.is_empty() {
        w.push(format!(
            "aucune sortie NTRIP de la chaîne {b} vers le hub (nommez-la « hub », ou liaison hub sur la même adresse)"
        ));
    }
    for o in to_hub {
        let Output::Ntrip {
            enabled,
            drop_types,
            keep_types,
            antenna,
            ..
        } = o
        else {
            continue;
        };
        let l = o.label();
        if !enabled {
            w.push(format!("sortie {l} suspendue"));
        }
        if !keep_types.is_empty() {
            w.push(format!(
                "sortie {l} : ne garde que {} ; le hub doit recevoir tout le flux",
                types(keep_types)
            ));
        }
        if !drop_types.is_empty() {
            w.push(format!(
                "sortie {l} : retire {} ; le hub doit recevoir tout le flux",
                types(drop_types)
            ));
        }
        if *antenna == AntennaProfile::Null {
            w.push(format!(
                "sortie {l} en ADVNULLANTENNA : vers le hub, la 1033 doit porter l'antenne réelle"
            ));
        }
    }
    match p.station.as_ref().and_then(|s| s.antenna.as_deref()) {
        None => w.push(format!(
            "antenne de la chaîne {b} non déclarée : la 1033 serait celle réglée dans le récepteur ; déclarez le modèle IGS de l'antenne réelle"
        )),
        Some(a) if a.trim().is_empty() || a.to_ascii_uppercase().contains("NULLANTENNA") => {
            w.push(format!(
                "antenne de la chaîne {b} déclarée « {a} » : déclarez le modèle IGS de l'antenne réelle"
            ))
        }
        Some(_) => {}
    }
    w
}

mod apply;
pub use apply::apply;

/// Liste de types RTCM (`[1005, 1077]`) ; retirée si vide.
fn set_types(t: &mut Table, key: &str, types: &[u16]) {
    if types.is_empty() {
        t.remove(key);
    } else {
        let mut a = toml_edit::Array::new();
        for x in types {
            a.push(i64::from(*x));
        }
        t.insert(key, value(a));
    }
}

/// Nom d'une copie de `station.toml` : `station.toml.<suffixe>` (lettres, chiffres, `.`, `-`,
/// `_`), jamais un chemin.
pub fn copy_name_ok(config_file: &str, name: &str) -> bool {
    let Some(rest) = name.strip_prefix(config_file) else {
        return false;
    };
    let Some(suffix) = rest.strip_prefix('.') else {
        return false;
    };
    !suffix.is_empty()
        && suffix != "tmp"
        && suffix.len() <= 80
        && suffix
            .chars()
            .all(|c| c.is_ascii_alphanumeric() || "._-".contains(c))
}

/// Copies de `station.toml` à côté de lui (les plus récentes en premier, 30 au plus).
/// Différences entre une copie de la configuration et la configuration du moment, ligne à ligne
/// (`-` : ligne du moment qui partira, `+` : ligne de la copie qui reviendra), pour la confirmation
/// de « Remettre ». Les secrets ne sont jamais dans station.toml (fichiers à part).
pub fn copy_diff(path: &Path, name: &str) -> Result<Vec<(char, String)>> {
    let file = path
        .file_name()
        .and_then(|n| n.to_str())
        .unwrap_or("station.toml");
    if !copy_name_ok(file, name) {
        bail!("nom de copie invalide");
    }
    let dir = path.parent().context("dossier de la configuration")?;
    let now = std::fs::read_to_string(path)?;
    let old = std::fs::read_to_string(dir.join(name))?;
    let a: Vec<&str> = now.lines().take(3000).collect();
    let b: Vec<&str> = old.lines().take(3000).collect();
    // Plus longue sous-suite commune (fichiers de quelques centaines de lignes).
    let (n, m) = (a.len(), b.len());
    let mut l = vec![vec![0u16; m + 1]; n + 1];
    for i in (0..n).rev() {
        for j in (0..m).rev() {
            l[i][j] = if a[i] == b[j] {
                l[i + 1][j + 1] + 1
            } else {
                l[i + 1][j].max(l[i][j + 1])
            };
        }
    }
    let (mut i, mut j, mut out) = (0, 0, Vec::new());
    while i < n || j < m {
        if i < n && j < m && a[i] == b[j] {
            i += 1;
            j += 1;
        } else if j < m && (i == n || l[i][j + 1] >= l[i + 1][j]) {
            out.push(('+', b[j].to_string()));
            j += 1;
        } else {
            out.push(('-', a[i].to_string()));
            i += 1;
        }
    }
    Ok(out)
}

pub fn copies(path: &Path) -> Vec<Value> {
    let Some(dir) = path.parent() else {
        return Vec::new();
    };
    let file = path
        .file_name()
        .and_then(|n| n.to_str())
        .unwrap_or("station.toml");
    let mut v: Vec<(u128, Value)> = std::fs::read_dir(dir)
        .map(|rd| {
            rd.flatten()
                .filter_map(|e| {
                    let name = e.file_name().to_string_lossy().into_owned();
                    if !copy_name_ok(file, &name) {
                        return None;
                    }
                    let m = std::fs::symlink_metadata(e.path()).ok()?;
                    if !m.is_file() {
                        return None;
                    }
                    let at = m
                        .modified()
                        .ok()
                        .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
                        .map(|d| d.as_nanos())
                        .unwrap_or(0);
                    Some((
                        at,
                        json!({
                            "name": name,
                            "size": m.len(),
                            "modified_utc": horodate::Horodate::from_timestamp((at / 1_000_000_000) as i64, (at % 1_000_000_000) as u32)
                                .map(|t| t.to_rfc3339_secs()),
                        }),
                    ))
                })
                .collect()
        })
        .unwrap_or_default();
    v.sort_by(|a, b| {
        b.0.cmp(&a.0)
            .then_with(|| b.1["name"].as_str().cmp(&a.1["name"].as_str()))
    });
    v.into_iter().take(30).map(|(_, j)| j).collect()
}

/// Copie d'une table sans sa position dans le fichier (toml_edit écrit une table à sa position
/// d'origine : une table déplacée ou copiée doit en être libérée).
fn fresh(t: &Table) -> Table {
    let mut n = Table::new();
    for (k, v) in t.iter() {
        match v {
            Item::Table(sub) => {
                n.insert(k, Item::Table(fresh(sub)));
            }
            _ => {
                n.insert(k, v.clone());
            }
        }
    }
    n
}

fn set_or_remove(t: &mut Table, key: &str, v: Option<&str>) {
    match v {
        Some(s) => {
            t.insert(key, value(s));
        }
        None => {
            t.remove(key);
        }
    }
}

/// Résultat d'une écriture : copie faite, description.
#[derive(Debug)]
pub struct Written {
    pub backup: PathBuf,
    pub what: String,
}

/// Applique, vérifie, écrit le secret puis la configuration (copie d'avant gardée).
pub fn rewrite(path: &Path, edition: Edition, change: &Change) -> Result<Written> {
    let snapshot = crate::config_file::Snapshot::open(path)?;
    let text = &snapshot.text;
    let current = Config::parse(text)?;
    let mut doc: DocumentMut = text
        .parse()
        .with_context(|| format!("{} : TOML illisible", path.display()))?;
    let applied = match change {
        Change::ConfigRestore { name } => {
            let file = path
                .file_name()
                .and_then(|n| n.to_str())
                .unwrap_or("station.toml");
            if !copy_name_ok(file, name) {
                bail!("nom de copie invalide");
            }
            let ctext = snapshot
                .read_copy(name)
                .with_context(|| format!("lecture de la copie {name}"))?;
            doc = ctext
                .parse()
                .with_context(|| format!("copie {name} : TOML illisible"))?;
            Applied::new(format!("configuration remise depuis la copie {name}"), None)
        }
        _ => apply(&mut doc, change, &current)?,
    };
    let new = doc.to_string();
    // Vérifiée avant d'écrire : une configuration refusée au démarrage arrêterait la station.
    let cfg = Config::parse(&new).context("configuration modifiée illisible")?;
    cfg.validate(edition)
        .context("configuration modifiée refusée")?;
    let base = path.parent().map(Path::to_path_buf).unwrap_or_default();
    for (rel, secret) in &applied.secrets {
        write_secret(&base.join(rel), secret)?;
    }
    let backup = snapshot.commit(&new, "reglage")?;
    Ok(Written {
        backup,
        what: applied.what,
    })
}

/// Écrit (ou remplace) un fichier de secret en 0600, dans `secrets/` en 0700, sans qu'il soit
/// jamais lisible par d'autres comptes, même un instant.
fn write_secret(path: &Path, secret: &str) -> Result<()> {
    crate::config_file::replace_secret(path, format!("{secret}\n").as_bytes())
}

/// Une ligne de journal (sans secret).
pub fn journal(base: &Path, what: &str, backup: &Path) {
    let line = json!({
        "at_utc": horodate::Horodate::now().to_rfc3339_secs(),
        "what": what,
        "backup": backup.file_name().and_then(|n| n.to_str()),
    });
    use std::io::Write;
    if let Ok(mut f) = std::fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(base.join(JOURNAL_FILE))
    {
        let _ = writeln!(f, "{line}");
    }
}

/// Dernières lignes du journal (au plus `n`), la plus récente en dernier.
pub fn read_journal(base: &Path, n: usize) -> Vec<Value> {
    let Ok(text) = std::fs::read_to_string(base.join(JOURNAL_FILE)) else {
        return Vec::new();
    };
    let all: Vec<Value> = text
        .lines()
        .filter_map(|l| serde_json::from_str(l).ok())
        .collect();
    all.into_iter().rev().take(n).rev().collect()
}

mod view;
pub use view::view;

/// Un redémarrage est programmé : plus aucun changement n'est accepté d'ici là.
pub static RESTART_PENDING: AtomicBool = AtomicBool::new(false);

/// Prend le droit d'écrire ; `false` si un redémarrage est déjà programmé.
pub fn begin_write() -> bool {
    RESTART_PENDING
        .compare_exchange(false, true, Ordering::SeqCst, Ordering::SeqCst)
        .is_ok()
}

/// Rend le droit d'écrire (changement refusé avant écriture).
pub fn cancel_write() {
    RESTART_PENDING.store(false, Ordering::SeqCst);
}

/// Exclusive configuration mutation, released on refusal or task cancellation.
/// A successful write keeps the existing restart gate closed until process exit.
pub struct WritePermit<'a> {
    pending: &'a AtomicBool,
    committed: bool,
}

impl WritePermit<'static> {
    pub fn acquire() -> Option<Self> {
        Self::acquire_on(&RESTART_PENDING)
    }
}

impl<'a> WritePermit<'a> {
    fn acquire_on(pending: &'a AtomicBool) -> Option<Self> {
        pending
            .compare_exchange(false, true, Ordering::SeqCst, Ordering::SeqCst)
            .ok()
            .map(|_| Self {
                pending,
                committed: false,
            })
    }

    pub fn commit(mut self) {
        self.committed = true;
    }
}

impl Drop for WritePermit<'_> {
    fn drop(&mut self) {
        if !self.committed {
            self.pending.store(false, Ordering::SeqCst);
        }
    }
}

/// Secret d'une sortie : fichier ou variable, pour les tests.
#[cfg(test)]
fn secret_of(o: &Output) -> Option<crate::config::Secret> {
    match o {
        Output::Ntrip { secret, .. } => Some(secret.clone()),
        _ => None,
    }
}

#[cfg(test)]
mod tests;

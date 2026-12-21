//! Configuration `station.toml`, commune aux deux éditions.
//!
//! Les secrets (mots de passe NTRIP, jeton du hub) ne figurent jamais dans ce fichier : il ne
//! contient que le **chemin** d'un fichier de secret (mode 0600 conseillé) ou le nom d'une variable
//! d'environnement. Aucun secret n'est écrit dans un journal ni rendu par l'API locale.

use anyhow::{bail, Context, Result};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};

use crate::Edition;

/// Version du format de `station.toml`.
pub const CONFIG_VERSION: u32 = 1;

#[derive(Debug, Clone, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Config {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub mode: Option<crate::mode::Mode>,
    #[serde(default = "default_version")]
    pub version: u32,
    #[serde(default)]
    pub station: StationInfo,
    #[serde(default)]
    pub api: ApiConfig,
    #[serde(default, rename = "pipeline")]
    pub pipelines: Vec<Pipeline>,
    /// Liaisons avec un Hub de RTK Community par l'API des stations v1 (facultatives) : une par récepteur
    /// (`pipeline`), chacune avec son jeton. Accepte `[hub]` (une liaison) ou `[[hub]]`.
    #[serde(
        default,
        deserialize_with = "one_or_many",
        skip_serializing_if = "Vec::is_empty"
    )]
    pub hub: Vec<crate::hub::HubConfig>,
    /// Sauvegarde automatique chiffrée (jalon 10), locale et/ou distante.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub backup: Option<crate::backup::BackupConfig>,
    /// Alertes envoyées (ntfy, webhook, Telegram) : levée, changement et résolution des alertes
    /// de surveillance, redémarrages, essai depuis la page.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub notify: Option<crate::notify::NotifyConfig>,
    /// Agent SNMP en lecture seule (v1/v2c) pour Zabbix, Nagios, LibreNMS.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub snmp: Option<crate::snmp::SnmpConfig>,
}

/// `[hub]` (table) ou `[[hub]]` (liste de tables).
fn one_or_many<'de, D>(d: D) -> Result<Vec<crate::hub::HubConfig>, D::Error>
where
    D: serde::Deserializer<'de>,
{
    #[derive(Deserialize)]
    #[serde(untagged)]
    enum OneOrMany {
        One(Box<crate::hub::HubConfig>),
        Many(Vec<crate::hub::HubConfig>),
    }
    Ok(match OneOrMany::deserialize(d)? {
        OneOrMany::One(h) => vec![*h],
        OneOrMany::Many(v) => v,
    })
}

fn default_version() -> u32 {
    CONFIG_VERSION
}

/// Sous-titre par défaut des pages de la station.
pub const DEFAULT_TAGLINE: &str = "La Source Ntrip de Centipède RTK";

impl StationInfo {
    /// Sous-titre affiché : celui du propriétaire, sinon [`DEFAULT_TAGLINE`].
    pub fn tagline(&self) -> &str {
        match self.tagline.as_deref().map(str::trim) {
            Some(t) if !t.is_empty() => t,
            _ => DEFAULT_TAGLINE,
        }
    }
}

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct StationInfo {
    /// Nom affiché.
    #[serde(default)]
    pub name: String,
    /// Sous-titre affiché sous « Station de RTK Community » en haut des pages (défaut :
    /// [`DEFAULT_TAGLINE`]). Réglable par le propriétaire dans Réglages.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub tagline: Option<String>,
    /// Récepteur branché à chaud ou à froid : une chaîne est ajoutée d'elle-même s'il émet des
    /// observations GNSS (défaut : oui). `false` : détecté et montré dans Réglages seulement.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub auto_receivers: Option<bool>,
    /// Clé publique Ed25519 de publication, épinglée hors bande pour les mises à jour manuelles.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub update_signing_key: Option<String>,
}

#[derive(Debug, Clone, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct ApiConfig {
    /// Adresse d'écoute de l'API locale et de l'interface.
    #[serde(default = "default_listen")]
    pub listen: String,
    /// Connexion (décision du propriétaire, 11/11/2026, choix A) : un seul mot de passe, haché
    /// dans `password_file` (`secrets/ui-password` par défaut, créé à la première visite) ; il est
    /// demandé une fois, la session dure jusqu'à « Se déconnecter ». Toute modification exige d'être
    /// connecté. `user` (ancien réglage « exiger un mot de passe ») : la lecture aussi demande alors
    /// la connexion ; sa valeur n'est plus qu'un nom affiché.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub user: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub password_file: Option<PathBuf>,
    /// Ancien réglage (code d'action supprimé le 11/11/2026) : accepté pour que les anciens
    /// station.toml se chargent encore, sans effet, jamais réécrit.
    #[serde(default, skip_serializing)]
    pub admin_without_code: bool,
    /// Ancien réglage (code d'action supprimé le 11/11/2026) : accepté, sans effet, jamais réécrit.
    #[serde(default, skip_serializing)]
    pub local_without_code: bool,
}

impl Default for ApiConfig {
    fn default() -> Self {
        Self {
            listen: default_listen(),
            user: None,
            password_file: None,
            admin_without_code: false,
            local_without_code: false,
        }
    }
}

fn default_listen() -> String {
    "0.0.0.0:8080".into()
}

/// Une chaîne : une ou plusieurs entrées (la première vivante est utilisée, les suivantes servent
/// de secours, Master seulement) vers une ou plusieurs sorties.
#[derive(Debug, Clone, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Pipeline {
    /// Identifiant court, unique (lettres, chiffres, `-`, `_`).
    pub id: String,
    /// `false` : chaîne suspendue (récepteur non lu, rien n'est envoyé), gardée dans la
    /// configuration et reprise d'un clic (page Réglages).
    #[serde(default = "yes", skip_serializing_if = "is_true")]
    pub enabled: bool,
    #[serde(rename = "input")]
    pub inputs: Vec<Input>,
    /// Bascule vers l'entrée suivante après ce silence d'observations (s) ; retour vers une
    /// entrée prioritaire après autant de vie continue, en fin d'époque. Une entrée de secours
    /// émet sous l'identifiant de station décalé de son rang (+1, +2…) : le rover voit qu'il a
    /// changé de récepteur et ne garde pas des ambiguïtés qui ne valent plus.
    #[serde(default = "default_failover")]
    pub failover_after_s: u64,
    #[serde(default)]
    pub station: Option<StationRewrite>,
    #[serde(default)]
    pub filter: Filter,
    #[serde(default, rename = "output")]
    pub outputs: Vec<Output>,
    /// Complément de constellations (Master) : les MSM d'une constellation que le récepteur de
    /// cette chaîne n'émet pas (depuis 5 s) sont pris chez un récepteur de la même antenne
    /// (`antenna_group` commun), à la même époque, et fondus dans un seul flux.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub complete: Option<Complete>,
    /// Contrôle de position de l'antenne par la station (ligne de base RTK chaque seconde depuis
    /// le récepteur d'une autre chaîne : base voisine en NTRIP, ou second récepteur du site).
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub monitor: Option<MonitorCfg>,
}

/// `[pipeline.monitor]` : chaîne de référence du contrôle de position.
#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct MonitorCfg {
    pub reference: String,
}

/// `[pipeline.complete]` : chaînes (récepteurs de la même antenne) qui complètent celle-ci.
#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Complete {
    pub from: Vec<String>,
}

fn default_failover() -> u64 {
    10
}

/// Ce que la station déclare d'elle-même dans le flux.
#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct StationRewrite {
    /// Identifiant de station RTCM (0–4095) des 1005/1006/1033 produites.
    #[serde(default)]
    pub station_id: u16,
    /// Position de l'ARP, ECEF (m). Remplace celle du récepteur dans les 1005/1006.
    #[serde(default)]
    pub ecef: Option<[f64; 3]>,
    /// Position de l'ARP en latitude, longitude (degrés) et hauteur ellipsoïdale (m).
    #[serde(default)]
    pub llh: Option<[f64; 3]>,
    /// Repère de la position déclarée (`RGF93`, `ETRS89`, `WGS84`, `ITRF2020`…), facultatif.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub frame: Option<String>,
    /// Origine de la position, texte libre (« calcul IGN du 02/11/2025, Bernese 5.2 »), facultatif.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub origin: Option<String>,
    /// Hauteur d'antenne (m), émise en 1006.
    #[serde(default)]
    pub antenna_height_m: Option<f64>,
    /// Matériel déclaré en 1033.
    #[serde(default)]
    pub antenna: Option<String>,
    #[serde(default)]
    pub antenna_serial: Option<String>,
    #[serde(default)]
    pub receiver: Option<String>,
    #[serde(default)]
    pub firmware: Option<String>,
    #[serde(default)]
    pub receiver_serial: Option<String>,
    /// Émet 1005/1006 et 1033 toutes les N secondes si le récepteur ne le fait pas (défaut 10).
    #[serde(default = "default_inject")]
    pub inject_every_s: u64,
    /// Biais code-phase GLONASS (1230) à émettre si le récepteur n'en émet pas : `"aligned"`
    /// (observations alignées par le récepteur, aucun biais : u-blox F9/X20, Unicore, Septentrio
    /// réglés ainsi), ou rien (défaut : la 1230 n'est jamais fabriquée ; une 1230 fausse dégrade le
    /// RTK GLONASS des rovers de marque différente).
    #[serde(default)]
    pub glonass_biases: Option<GlonassBiases>,
    /// Décalage du centre de phase L1 de l'antenne réelle par rapport à l'ARP, [nord, est, haut]
    /// en mm (ANTEX, fréquence G01). Sert aux sorties `antenna = "null"` (convention
    /// ADVNULLANTENNA de Centipède : la 1005 porte alors le centre de phase L1, pas l'ARP).
    #[serde(default)]
    pub antenna_pco_l1_neu_mm: Option<[f64; 3]>,
    /// Groupe d'antenne : les chaînes qui portent le même nom sont des récepteurs branchés sur une
    /// même antenne (séparateur) ; la station les compare (même récepteur lu deux fois, bande
    /// affaiblie, satellites manquants) et le signale, sans rien couper ni basculer.
    #[serde(default)]
    pub antenna_group: Option<String>,
}

/// Biais code-phase GLONASS déclarés pour la 1230 injectée.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum GlonassBiases {
    /// Pseudodistances et phases alignées par le récepteur, sans biais résiduel connu.
    Aligned,
}

/// Antenne présentée à un caster.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum AntennaProfile {
    /// L'antenne déclarée de la chaîne (1033 réelle, 1005 à l'ARP) : Hub de RTK Community, calculs PPP.
    #[default]
    Declared,
    /// Convention ADVNULLANTENNA (réseau Centipède) : 1033 « ADVNULLANTENNA », 1005 au centre de
    /// phase L1 (ARP + décalage L1 de l'antenne), hauteur 1006 nulle.
    Null,
}

fn default_inject() -> u64 {
    10
}

impl StationRewrite {
    /// Position ECEF déclarée, quelle que soit la forme choisie.
    pub fn position_ecef(&self) -> Option<[f64; 3]> {
        if let Some(p) = self.ecef {
            return Some(p);
        }
        let [lat, lon, h] = self.llh?;
        let e = gnss_codec::geo::llh_to_ecef(gnss_codec::geo::Llh { lat, lon, h });
        Some([e.x, e.y, e.z])
    }

    pub fn declares_hardware(&self) -> bool {
        self.antenna.is_some() || self.receiver.is_some()
    }
}

#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Filter {
    /// Types de messages retirés du flux (ex. `[1230]`).
    #[serde(default)]
    pub drop_types: Vec<u16>,
    /// Ne garde que ces types (vide : tous).
    #[serde(default)]
    pub keep_types: Vec<u16>,
}

impl Filter {
    pub fn passes(&self, t: u16) -> bool {
        if self.drop_types.contains(&t) {
            return false;
        }
        self.keep_types.is_empty() || self.keep_types.contains(&t)
    }
}

/// Source d'un secret : fichier (conseillé, mode 0600) ou variable d'environnement.
#[derive(Debug, Clone, Default, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct Secret {
    #[serde(default)]
    pub password_file: Option<PathBuf>,
    #[serde(default)]
    pub password_env: Option<String>,
}

impl Secret {
    pub fn is_set(&self) -> bool {
        self.password_file.is_some() || self.password_env.is_some()
    }

    /// Lit le secret. L'erreur ne contient jamais sa valeur.
    pub fn load(&self, base: &Path) -> Result<Option<String>> {
        if let Some(f) = &self.password_file {
            let p = if f.is_absolute() {
                f.clone()
            } else {
                base.join(f)
            };
            warn_if_readable_by_others(&p);
            let s = std::fs::read_to_string(&p)
                .with_context(|| format!("lecture du fichier de secret {}", p.display()))?;
            return Ok(Some(s.trim_end_matches(['\r', '\n']).to_string()));
        }
        if let Some(v) = &self.password_env {
            let s = std::env::var(v).with_context(|| format!("variable {v} absente"))?;
            return Ok(Some(s));
        }
        Ok(None)
    }
}

fn warn_if_readable_by_others(p: &Path) {
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        if let Ok(m) = std::fs::metadata(p) {
            if m.permissions().mode() & 0o077 != 0 {
                tracing::warn!(
                    "le fichier de secret {} est lisible par d'autres comptes (chmod 600 conseillé)",
                    p.display()
                );
            }
        }
    }
}

#[derive(Debug, Clone, Deserialize, Serialize)]
#[serde(tag = "kind", rename_all = "snake_case", deny_unknown_fields)]
pub enum Input {
    /// Port série du récepteur (lecture seule : aucune commande n'est envoyée).
    Serial {
        device: String,
        #[serde(default = "default_baud")]
        baud: u32,
        #[serde(default)]
        role: InputRole,
    },
    /// Récepteur ou passerelle joignable en TCP (client).
    Tcp {
        address: String,
        #[serde(default)]
        role: InputRole,
    },
    /// Rejeu d'un enregistrement RTCM ; `realtime` cadence par époque (1 s).
    File {
        path: PathBuf,
        #[serde(default = "yes")]
        realtime: bool,
        #[serde(default = "yes")]
        repeat: bool,
        #[serde(default)]
        role: InputRole,
    },
    /// Relais d'un flux NTRIP (autre caster, autre station).
    Ntrip {
        host: String,
        #[serde(default = "default_ntrip_port")]
        port: u16,
        mountpoint: String,
        #[serde(default)]
        user: Option<String>,
        #[serde(default, flatten)]
        secret: Secret,
        /// NTRIP sur TLS (certificat du caster vérifié).
        #[serde(default)]
        tls: bool,
        /// Autorité de certification privée (PEM), en plus des autorités publiques.
        #[serde(default)]
        ca_file: Option<PathBuf>,
        #[serde(default)]
        role: InputRole,
    },
    /// Secours par le récepteur d'une autre chaîne de la station (Master) : ses trames brutes,
    /// telles qu'il les émet, avec sa propre position (1005) s'il est sur une autre antenne.
    Chain { id: String },
}

/// Rôle d'une entrée dans la chaîne.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum InputRole {
    /// Le récepteur (ou son secours) : observations, position, tout le flux.
    #[default]
    Receiver,
    /// Complément d'éphémérides (flux `EPH` du hub, autre base) pour un récepteur qui n'en
    /// sort pas en RTCM (u-blox X20P) : seules ses éphémérides (1019, 1020, 1041–1046) sont
    /// mêlées à la sortie, tant que le récepteur émet ; il ne participe pas à la bascule, et
    /// une éphéméride que le récepteur vient d'émettre n'est pas doublée.
    Ephemeris,
}

/// Paramètres TLS d'un caster : autorité privée lue relativement au dossier de configuration.
pub fn tls_ca(base: &Path, ca_file: &Option<PathBuf>) -> Result<Option<Vec<u8>>> {
    match ca_file {
        None => Ok(None),
        Some(f) => {
            let p = if f.is_absolute() {
                f.clone()
            } else {
                base.join(f)
            };
            Ok(Some(std::fs::read(&p).with_context(|| {
                format!("lecture de l'autorité de certification {}", p.display())
            })?))
        }
    }
}

fn default_baud() -> u32 {
    115_200
}
fn default_ntrip_port() -> u16 {
    2101
}
fn yes() -> bool {
    true
}
fn is_true(b: &bool) -> bool {
    *b
}

impl Input {
    /// Libellé sans secret, pour l'interface et les journaux.
    pub fn label(&self) -> String {
        let l = match self {
            Input::Serial { device, baud, .. } => format!("série {device} à {baud} bauds"),
            Input::Tcp { address, .. } => format!("tcp {address}"),
            Input::File { path, .. } => format!("fichier {}", path.display()),
            Input::Ntrip {
                host,
                port,
                mountpoint,
                tls,
                ..
            } => format!(
                "ntrip{} {host}:{port}/{mountpoint}",
                if *tls { " tls" } else { "" }
            ),
            Input::Chain { id } => format!("récepteur de la chaîne {id}"),
        };
        match self.role() {
            InputRole::Receiver => l,
            InputRole::Ephemeris => format!("{l} (éphémérides)"),
        }
    }

    pub fn role(&self) -> InputRole {
        match self {
            Input::Serial { role, .. }
            | Input::Tcp { role, .. }
            | Input::File { role, .. }
            | Input::Ntrip { role, .. } => *role,
            Input::Chain { .. } => InputRole::Receiver,
        }
    }
}

#[derive(Debug, Clone, Deserialize, Serialize)]
#[serde(tag = "kind", rename_all = "snake_case", deny_unknown_fields)]
pub enum Output {
    /// Source NTRIP vers un caster (Hub de RTK Community ou tout autre caster).
    Ntrip {
        /// `false` : sortie suspendue (gardée, reprise d'un clic).
        #[serde(default = "yes", skip_serializing_if = "is_true")]
        enabled: bool,
        host: String,
        #[serde(default = "default_ntrip_port")]
        port: u16,
        mountpoint: String,
        /// 1 ou 2 (défaut 2).
        #[serde(default = "default_ntrip_version")]
        version: u8,
        #[serde(default)]
        user: Option<String>,
        #[serde(flatten)]
        secret: Secret,
        /// Nom court de la sortie (« centipede », « hub »…), affiché et remonté au hub.
        #[serde(default)]
        name: Option<String>,
        /// Types retirés pour ce caster seulement (après le filtre de la chaîne).
        #[serde(default)]
        drop_types: Vec<u16>,
        /// Ne garde que ces types pour ce caster (vide : tous).
        #[serde(default)]
        keep_types: Vec<u16>,
        /// Antenne présentée à ce caster (défaut : l'antenne déclarée).
        #[serde(default)]
        antenna: AntennaProfile,
        /// NTRIP sur TLS (certificat du caster vérifié ; port 443 en général).
        #[serde(default)]
        tls: bool,
        /// Autorité de certification privée (PEM), en plus des autorités publiques.
        #[serde(default)]
        ca_file: Option<PathBuf>,
    },
    /// Caster NTRIP local : les rovers du site se connectent directement à la station (NTRIP v1
    /// et v2, table des sources), sans Internet ; utilisateur et mot de passe facultatifs.
    NtripCaster {
        #[serde(default = "yes", skip_serializing_if = "is_true")]
        enabled: bool,
        /// Adresse d'écoute (`0.0.0.0:2101`).
        listen: String,
        mountpoint: String,
        #[serde(default)]
        user: Option<String>,
        #[serde(default, flatten)]
        secret: Secret,
        #[serde(default = "default_max_clients")]
        max_clients: usize,
    },
    /// Sortie RTCM sur un port série (radio UHF, câble vers un rover).
    Serial {
        #[serde(default = "yes", skip_serializing_if = "is_true")]
        enabled: bool,
        device: String,
        #[serde(default = "default_baud")]
        baud: u32,
    },
    /// Serveur TCP pour les rovers ou logiciels du site.
    TcpServer {
        #[serde(default = "yes", skip_serializing_if = "is_true")]
        enabled: bool,
        listen: String,
        #[serde(default = "default_max_clients")]
        max_clients: usize,
    },
    /// Enregistrement RTCM en fichiers horaires.
    File {
        #[serde(default = "yes", skip_serializing_if = "is_true")]
        enabled: bool,
        dir: PathBuf,
        #[serde(default = "default_keep_days")]
        keep_days: u32,
    },
    /// RINEX natif (observations et navigation) écrit par la station à partir du flux, sans
    /// convertisseur extérieur : version 3.04, 3.05 ou 4.02, fichiers horaires ou quotidiens, nom long
    /// IGS (`MARK00FRA_R_AAAADDDHHMM_01H_01S_MO.rnx`), gzip.
    Rinex {
        #[serde(default = "yes", skip_serializing_if = "is_true")]
        enabled: bool,
        dir: PathBuf,
        /// `"3.04"`, `"3.05"` ou `"4.02"` (défaut).
        #[serde(default = "default_rinex_version")]
        version: String,
        #[serde(default)]
        period: RinexPeriod,
        /// Pas d'échantillonnage (s), 1 par défaut ; 0 : tout.
        #[serde(default = "one")]
        interval_s: f64,
        #[serde(default = "default_keep_days")]
        keep_days: u32,
        #[serde(default = "yes")]
        gzip: bool,
        /// Observations en Hatanaka (Compact RINEX, `…_MO.crx`, `.crx.gz` avec gzip), format de
        /// diffusion de l'IGS : environ 2,5 fois plus petit que le `.rnx.gz`.
        #[serde(default, skip_serializing_if = "std::ops::Not::not")]
        hatanaka: bool,
        /// Nom du marqueur (4 à 9 caractères, p. ex. `MABA00FRA`) ; sinon tiré du nom de la chaîne.
        #[serde(default)]
        marker: Option<String>,
        /// Envoi de chaque fichier fermé vers un dépôt rclone (`"dépôt:chemin"`, identifiants dans
        /// `rclone.conf` seulement), rangé dans `chemin/AAAAMMJJ/` : centre de données, serveur
        /// SFTP ou FTP, S3… Journal `push.jsonl` dans le dossier d'enregistrement.
        #[serde(default, skip_serializing_if = "Option::is_none")]
        push: Option<String>,
    },
}

/// Découpage des fichiers RINEX.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, Deserialize, Serialize)]
#[serde(rename_all = "snake_case")]
pub enum RinexPeriod {
    #[default]
    Hourly,
    Daily,
}

fn default_rinex_version() -> String {
    "4.02".into()
}
fn one() -> f64 {
    1.0
}

/// Casters NTRIP d'une chaîne dans l'édition Station (comme RTKBase : principal, secondaire, hub) ;
/// les enregistrements (RTCM, RINEX) ne comptent pas.
pub const MAX_STATION_OUTPUTS: usize = 3;

fn default_ntrip_version() -> u8 {
    2
}
fn default_max_clients() -> usize {
    8
}
fn default_keep_days() -> u32 {
    30
}

impl Output {
    /// Sortie en service (pas suspendue).
    pub fn enabled(&self) -> bool {
        match self {
            Output::Ntrip { enabled, .. }
            | Output::NtripCaster { enabled, .. }
            | Output::Serial { enabled, .. }
            | Output::TcpServer { enabled, .. }
            | Output::File { enabled, .. }
            | Output::Rinex { enabled, .. } => *enabled,
        }
    }

    /// Nom court déclaré et antenne présentée (sorties NTRIP).
    /// Genre de la sortie, montré dans `/api/status` : `ntrip` (vers un caster), `ntrip_caster`
    /// (caster local), `serial`, `tcp_server`, `file`, `rinex`.
    pub fn kind(&self) -> &'static str {
        match self {
            Output::Ntrip { .. } => "ntrip",
            Output::NtripCaster { .. } => "ntrip_caster",
            Output::Serial { .. } => "serial",
            Output::TcpServer { .. } => "tcp_server",
            Output::File { .. } => "file",
            Output::Rinex { .. } => "rinex",
        }
    }

    pub fn name_and_antenna(&self) -> (Option<String>, &'static str) {
        match self {
            Output::Ntrip { name, antenna, .. } => (
                name.clone(),
                match antenna {
                    AntennaProfile::Declared => "declared",
                    AntennaProfile::Null => "null",
                },
            ),
            _ => (None, "declared"),
        }
    }

    pub fn label(&self) -> String {
        match self {
            Output::Ntrip {
                host,
                port,
                mountpoint,
                version,
                tls,
                ..
            } => format!(
                "ntrip v{version}{} {host}:{port}/{mountpoint}",
                if *tls { " tls" } else { "" }
            ),
            Output::TcpServer { listen, .. } => format!("serveur tcp {listen}"),
            Output::NtripCaster {
                listen, mountpoint, ..
            } => format!("caster local {listen}/{mountpoint}"),
            Output::Serial { device, baud, .. } => format!("série {device} à {baud} bauds"),
            Output::File { dir, .. } => format!("fichiers {}", dir.display()),
            Output::Rinex {
                dir,
                version,
                period,
                ..
            } => format!(
                "rinex {version} {} {}",
                match period {
                    RinexPeriod::Hourly => "horaire",
                    RinexPeriod::Daily => "quotidien",
                },
                dir.display()
            ),
        }
    }
}

impl Config {
    /// Dossiers des sorties en fichiers (exclus des sauvegardes).
    pub fn file_output_dirs(&self) -> Vec<PathBuf> {
        self.pipelines
            .iter()
            .flat_map(|p| p.outputs.iter())
            .filter_map(|o| match o {
                Output::File { dir, .. } | Output::Rinex { dir, .. } => Some(dir.clone()),
                _ => None,
            })
            .collect()
    }

    pub fn load(path: &Path) -> Result<Self> {
        let text = std::fs::read_to_string(path)
            .with_context(|| format!("lecture de {}", path.display()))?;
        Self::parse(&text)
    }

    pub fn parse(text: &str) -> Result<Self> {
        let c: Config = toml::from_str(text).context("station.toml invalide")?;
        Ok(c)
    }

    /// Vérifie la configuration pour une édition. les limites de l'édition conviviale sont là pour la
    /// garder simple, pas pour brider : la même configuration, étendue, sert au Master.
    pub fn mode(&self, edition: Edition) -> crate::mode::Mode {
        self.mode.unwrap_or_else(|| edition.into())
    }

    pub fn validate(&self, edition: Edition) -> Result<()> {
        self.validate_mode(self.mode(edition))
    }

    pub(crate) fn validate_mode(&self, mode: crate::mode::Mode) -> Result<()> {
        use crate::mode::Mode;
        if let Some(key) = &self.station.update_signing_key {
            anyhow::ensure!(
                crate::update::public_key_valid(key),
                "station.update_signing_key : clé Ed25519 invalide"
            );
        }
        if self.version != CONFIG_VERSION {
            bail!(
                "station.toml version {} non prise en charge (attendu {CONFIG_VERSION})",
                self.version
            );
        }
        if self.pipelines.is_empty() {
            bail!("aucune chaîne [[pipeline]] déclarée");
        }
        let mut ids = std::collections::HashSet::new();
        for p in &self.pipelines {
            if p.id.is_empty()
                || !p
                    .id
                    .chars()
                    .all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_')
            {
                bail!("identifiant de chaîne invalide : {:?}", p.id);
            }
            if !ids.insert(&p.id) {
                bail!("identifiant de chaîne en double : {}", p.id);
            }
            if p.inputs.is_empty() {
                bail!("chaîne {} : aucune entrée", p.id);
            }
            if let Some(s) = &p.station {
                if s.ecef.is_some() && s.llh.is_some() {
                    bail!("chaîne {} : donner `ecef` ou `llh`, pas les deux", p.id);
                }
                if s.station_id > 4095 {
                    bail!("chaîne {} : station_id au-delà de 4095", p.id);
                }
                if let Some([lat, lon, h]) = s.llh {
                    if !(-90.0..=90.0).contains(&lat) || !(-180.0..=180.0).contains(&lon) {
                        bail!("chaîne {} : latitude ou longitude hors domaine", p.id);
                    }
                    if !h.is_finite() || !(-500.0..=9_000.0).contains(&h) {
                        bail!(
                            "chaîne {} : hauteur ellipsoïdale hors domaine ({h} m)",
                            p.id
                        );
                    }
                }
                if let Some(e) = s.ecef {
                    let r = (e[0] * e[0] + e[1] * e[1] + e[2] * e[2]).sqrt();
                    // Même borne que les profils de récepteurs : un ECEF faux (NaN, unités, signe)
                    // donnerait une 1005 nulle ou repliée sur 38 bits.
                    if !r.is_finite() || !(6.3e6..6.4e6).contains(&r) {
                        bail!("chaîne {} : `ecef` hors de la surface terrestre", p.id);
                    }
                }
                if let Some(h) = s.antenna_height_m {
                    let max = gnss_codec::station::MAX_ANTENNA_HEIGHT_M;
                    if !h.is_finite() || !(0.0..=max).contains(&h) {
                        bail!(
                            "chaîne {} : antenna_height_m doit être entre 0 et {max} m (champ RTCM DF028)",
                            p.id
                        );
                    }
                }
            }
            for o in &p.outputs {
                if let Output::NtripCaster {
                    listen,
                    mountpoint,
                    user,
                    secret,
                    ..
                } = o
                {
                    if listen.parse::<std::net::SocketAddr>().is_err() {
                        bail!("chaîne {} : caster local : adresse d'écoute {listen} invalide (0.0.0.0:2101)", p.id);
                    }
                    if mountpoint.is_empty() || mountpoint.contains(['/', ' ']) {
                        bail!("chaîne {} : caster local : point de montage invalide", p.id);
                    }
                    if user.is_some() != secret.is_set() {
                        bail!(
                            "chaîne {} : caster local : utilisateur et mot de passe vont ensemble",
                            p.id
                        );
                    }
                }
                if let Output::Serial { device, .. } = o {
                    if device.is_empty() {
                        bail!("chaîne {} : sortie série sans port", p.id);
                    }
                    let read = self.pipelines.iter().any(|q| {
                        q.inputs
                            .iter()
                            .any(|i| matches!(i, Input::Serial { device: d, .. } if d == device))
                    });
                    if read {
                        bail!("chaîne {} : {device} est déjà le port d'un récepteur lu par la station", p.id);
                    }
                }
                if let Output::Rinex {
                    version,
                    interval_s,
                    marker,
                    push,
                    ..
                } = o
                {
                    if let Some(r) = push {
                        crate::backup::check_remote(r)
                            .with_context(|| format!("chaîne {} : push (envoi RINEX)", p.id))?;
                    }
                    if !matches!(version.as_str(), "3.04" | "3.05" | "4.02") {
                        bail!(
                            "chaîne {} : version RINEX {version} inconnue (3.04, 3.05 ou 4.02)",
                            p.id
                        );
                    }
                    if !interval_s.is_finite() || *interval_s < 0.0 || *interval_s > 3600.0 {
                        bail!("chaîne {} : interval_s RINEX entre 0 et 3600", p.id);
                    }
                    if let Some(m) = marker {
                        if !(4..=9).contains(&m.len())
                            || !m.chars().all(|c| c.is_ascii_alphanumeric())
                        {
                            bail!("chaîne {} : marqueur RINEX de 4 à 9 lettres ou chiffres (p. ex. MABA00FRA)", p.id);
                        }
                    }
                }
                if let Output::Ntrip {
                    antenna: AntennaProfile::Null,
                    ..
                } = o
                {
                    let declared_pos = p
                        .station
                        .as_ref()
                        .is_some_and(|s| s.ecef.is_some() || s.llh.is_some());
                    let pco = p.station.as_ref().and_then(|s| s.antenna_pco_l1_neu_mm);
                    if declared_pos && pco.is_none() {
                        bail!(
                            "chaîne {} : sortie {} en ADVNULLANTENNA avec une position déclarée : antenna_pco_l1_neu_mm requis (sinon la 1005 serait à l'ARP, plusieurs centimètres sous le centre de phase)",
                            p.id,
                            o.label()
                        );
                    }
                    if let Some(v) = pco {
                        if v.iter().any(|x| !x.is_finite() || x.abs() > 300.0) {
                            bail!("chaîne {} : antenna_pco_l1_neu_mm hors de ±300 mm", p.id);
                        }
                    }
                }
                if let Output::Ntrip {
                    version,
                    mountpoint,
                    secret,
                    ..
                } = o
                {
                    if *version != 1 && *version != 2 {
                        bail!("chaîne {} : version NTRIP {version} inconnue", p.id);
                    }
                    if mountpoint.is_empty() || mountpoint.contains('/') {
                        bail!("chaîne {} : point de montage invalide", p.id);
                    }
                    if !secret.is_set() {
                        bail!(
                            "chaîne {} : sortie {} sans mot de passe (password_file ou password_env)",
                            p.id,
                            o.label()
                        );
                    }
                }
            }
            let receivers = p
                .inputs
                .iter()
                .filter(|i| i.role() == InputRole::Receiver)
                .count();
            if receivers == 0 {
                bail!(
                    "chaîne {} : aucune entrée de récepteur (les entrées « ephemeris » ne font que compléter)",
                    p.id
                );
            }
            for i in &p.inputs {
                if let Input::Chain { id } = i {
                    let Some(other) = self.pipelines.iter().find(|q| q.id == *id) else {
                        bail!("chaîne {} : secours par la chaîne {id}, inconnue", p.id);
                    };
                    if other.id == p.id {
                        bail!("chaîne {} : une chaîne ne se secourt pas elle-même", p.id);
                    }
                    // Seules les trames du récepteur propre d'une chaîne lui servent de secours
                    // ailleurs (jamais celles qu'elle reçoit elle-même d'une autre) : le secours
                    // croisé (A secourt B, B secourt A) ne boucle pas. Une chaîne sans récepteur à
                    // elle (point de montage expérimental) n'a rien à offrir.
                    if !other.inputs.iter().any(|j| {
                        !matches!(j, Input::Chain { .. }) && j.role() == InputRole::Receiver
                    }) {
                        bail!(
                            "chaîne {} : la chaîne {id} n'a pas de récepteur à elle ; prenez celui qu'elle lit",
                            p.id
                        );
                    }
                    if p.inputs
                        .iter()
                        .filter(|j| matches!(j, Input::Chain { id: x } if x == id))
                        .count()
                        > 1
                    {
                        bail!("chaîne {} : la chaîne {id} est deux fois en secours", p.id);
                    }
                }
            }
            if let Some(m) = &p.monitor {
                if m.reference == p.id {
                    bail!(
                        "chaîne {} : le contrôle de position se fait depuis une autre chaîne",
                        p.id
                    );
                }
                let Some(r) = self.pipelines.iter().find(|q| q.id == m.reference) else {
                    bail!(
                        "chaîne {} : contrôle de position depuis la chaîne {}, inconnue",
                        p.id,
                        m.reference
                    );
                };
                if !r.inputs.iter().any(|j| !matches!(j, Input::Chain { .. })) {
                    bail!(
                        "chaîne {} : la chaîne {} n'a pas de récepteur à elle",
                        p.id,
                        m.reference
                    );
                }
                if p.station.as_ref().and_then(|s| s.position_ecef()).is_none() {
                    bail!(
                        "chaîne {} : le contrôle de position compare à la position déclarée ; déclarez-la d'abord",
                        p.id
                    );
                }
            }
            if let Some(c) = &p.complete {
                // Deux récepteurs en édition Station, jusqu'à quatre en Master.
                let max = match mode {
                    Mode::Simple => 1,
                    Mode::Pro => 3,
                };
                if c.from.len() > max {
                    bail!(
                        "chaîne {} : complément par {} récepteurs ; {} au plus dans cette édition ({} récepteurs en tout{})",
                        p.id,
                        c.from.len(),
                        max,
                        max + 1,
                        if mode == Mode::Simple { ", jusqu'à 4 en Station Master" } else { "" }
                    );
                }
                if c.from.is_empty() {
                    bail!("chaîne {} : [pipeline.complete] sans chaîne (from)", p.id);
                }
                let group = p.station.as_ref().and_then(|s| s.antenna_group.as_deref());
                for id in &c.from {
                    let Some(other) = self.pipelines.iter().find(|q| q.id == *id) else {
                        bail!("chaîne {} : complément par la chaîne {id}, inconnue", p.id);
                    };
                    if other.id == p.id {
                        bail!("chaîne {} : une chaîne ne se complète pas elle-même", p.id);
                    }
                    let og = other
                        .station
                        .as_ref()
                        .and_then(|s| s.antenna_group.as_deref());
                    if group.is_none() || group != og {
                        bail!(
                            "chaîne {} : le complément vient d'un récepteur de la même antenne ; donnez aux chaînes {} et {id} le même groupe d'antenne (antenna_group)",
                            p.id, p.id
                        );
                    }
                }
            }
            // Secours : en édition Station, un seul, par le récepteur d'une autre chaîne (deux
            // récepteurs en tout) ; en Master, jusqu'à quatre récepteurs par chaîne.
            let chained = p
                .inputs
                .iter()
                .filter(|i| matches!(i, Input::Chain { .. }))
                .count();
            if mode == Mode::Pro && receivers > 4 {
                bail!("chaîne {} : {receivers} récepteurs ; quatre au plus", p.id);
            }
            if mode == Mode::Simple {
                if receivers > 2 || (receivers == 2 && chained != 1) {
                    bail!(
                        "chaîne {} : l'édition Station prend un récepteur, et un second en secours (celui d'une autre chaîne) ; plus de récepteurs ou des entrées de secours directes sont une fonction de Station Master",
                        p.id
                    );
                }
                let casters = p
                    .outputs
                    .iter()
                    .filter(|o| matches!(o, Output::Ntrip { .. }))
                    .count();
                if casters > MAX_STATION_OUTPUTS {
                    bail!(
                        "chaîne {} : l'édition Station accepte {MAX_STATION_OUTPUTS} casters au plus ; au-delà, Station Master",
                        p.id
                    );
                }
                // Enregistrements (RTCM, RINEX), caster local, serveur TCP et sortie série : comme
                // RTKBase, dans les deux éditions (décision du propriétaire, 5/11) ; les entrées
                // de secours restent Master.
            }
        }
        // Une adresse d'écoute (port) par sortie locale, distincte de l'interface de la station.
        let port_of = |l: &str| l.rsplit(':').next().unwrap_or("").to_string();
        let mut ports = std::collections::HashSet::new();
        ports.insert(port_of(&self.api.listen));
        for o in self.pipelines.iter().flat_map(|p| p.outputs.iter()) {
            if let Output::TcpServer { listen, .. } | Output::NtripCaster { listen, .. } = o {
                if !ports.insert(port_of(listen)) {
                    bail!("port de {listen} pris deux fois (sortie locale ou interface de la station)");
                }
            }
        }
        let mut links = std::collections::HashSet::new();
        let mut tokens = std::collections::HashSet::new();
        for h in &self.hub {
            crate::key_rotation_state::validate(h, horodate::Horodate::now())?;
            if let Some(key) = &h.update_signing_key {
                anyhow::ensure!(
                    crate::update::public_key_valid(key),
                    "hub.update_signing_key : clé Ed25519 invalide"
                );
            }
            crate::hub::check_url(&h.url)?;
            if h.url.starts_with("https://") && h.ca_file.is_none() {
                bail!("[hub] : ca_file (AC du hub) obligatoire en HTTPS");
            }
            if self.hub.len() > 1 && h.pipeline.is_none() {
                bail!("plusieurs liaisons [[hub]] : chacune nomme son récepteur (`pipeline`)");
            }
            if let Some(id) = &h.pipeline {
                if !self.pipelines.iter().any(|p| &p.id == id) {
                    bail!("[hub] : chaîne {id} inconnue");
                }
            }
            if !links.insert(h.pipeline.clone()) {
                bail!("deux liaisons [hub] pour le même récepteur");
            }
            if !tokens.insert(h.token_file.clone()) {
                bail!("deux liaisons [hub] avec le même fichier de jeton : un jeton par récepteur");
            }
        }
        if let Some(b) = &self.backup {
            b.validate()?;
        }
        if let Some(n) = &self.notify {
            n.validate()?;
        }
        if let Some(n) = &self.snmp {
            n.validate()?;
        }
        if let Some(u) = &self.api.user {
            if u.is_empty() || u.contains(':') {
                bail!("[api] user : nom sans deux-points, non vide");
            }
        }
        // Plusieurs récepteurs : les deux éditions (une chaîne par récepteur). L'édition Station
        // garde une entrée par chaîne et jusqu'à trois casters (comme RTKBase) ; entrées de
        // secours, serveur TCP et fichiers restent Master.
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const SIMPLE: &str = r#"
[station]
name = "Base du club"

[[pipeline]]
id = "base"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:5015"
[pipeline.station]
station_id = 12
llh = [45.0, 3.0, 400.0]
antenna = "ANN-MB-00"
[[pipeline.output]]
kind = "ntrip"
host = "caster.example"
mountpoint = "CLUB"
password_file = "secrets/club"
"#;

    /// NTRIP sur TLS : sortie et entrée, autorité privée lue relativement à la configuration.
    #[test]
    fn ntrip_sur_tls() {
        let text = SIMPLE.replace(
            "password_file = \"secrets/club\"\n",
            "password_file = \"secrets/club\"\ntls = true\nca_file = \"hub-ca.pem\"\n",
        );
        let c = Config::parse(&text).unwrap();
        c.validate(Edition::Station).unwrap();
        let o = &c.pipelines[0].outputs[0];
        assert_eq!(o.label(), "ntrip v2 tls caster.example:2101/CLUB");
        let Output::Ntrip { tls, ca_file, .. } = o else {
            panic!()
        };
        assert!(*tls);
        let dir = tempfile::tempdir().unwrap();
        std::fs::write(
            dir.path().join("hub-ca.pem"),
            b"-----BEGIN CERTIFICATE-----\n",
        )
        .unwrap();
        assert_eq!(tls_ca(dir.path(), ca_file).unwrap().unwrap().len(), 28);
        assert!(tls_ca(dir.path(), &Some("absent.pem".into())).is_err());
        assert_eq!(tls_ca(dir.path(), &None).unwrap(), None);
        // Entrée NTRIP sur TLS (relais d'un caster chiffré).
        let i: Input = toml::from_str(
            "kind = \"ntrip\"\nhost = \"caster.example.org\"\nport = 443\nmountpoint = \"NEAR\"\ntls = true\n",
        )
        .unwrap();
        assert_eq!(i.label(), "ntrip tls caster.example.org:443/NEAR");
    }

    #[test]
    fn configuration_simple_acceptee_par_les_deux_editions() {
        let c = Config::parse(SIMPLE).unwrap();
        c.validate(Edition::Station).unwrap();
        c.validate(Edition::Master).unwrap();
        let p = &c.pipelines[0];
        assert_eq!(p.failover_after_s, 10);
        let e = p.station.as_ref().unwrap().position_ecef().unwrap();
        assert!((e[0] * e[0] + e[1] * e[1] + e[2] * e[2]).sqrt() > 6.3e6);
        match &p.outputs[0] {
            Output::Ntrip { port, version, .. } => assert_eq!((*port, *version), (2101, 2)),
            _ => panic!(),
        }
    }

    #[test]
    fn fonctions_master_refusees_par_l_edition_station() {
        let mut c = Config::parse(SIMPLE).unwrap();
        // Sorties locales : les deux éditions (comme RTKBase).
        c.pipelines[0].outputs.push(Output::TcpServer {
            enabled: true,
            listen: "0.0.0.0:5016".into(),
            max_clients: 4,
        });
        c.pipelines[0].outputs.push(Output::NtripCaster {
            enabled: true,
            listen: "0.0.0.0:2101".into(),
            mountpoint: "LOCAL".into(),
            user: None,
            secret: Secret::default(),
            max_clients: 4,
        });
        c.pipelines[0].outputs.push(Output::Serial {
            enabled: true,
            device: "/dev/ttyAMA0".into(),
            baud: 38_400,
        });
        c.validate(Edition::Station).unwrap();
        // Même port deux fois : refusé.
        let mut d = c.clone();
        d.pipelines[0].outputs.push(Output::TcpServer {
            enabled: true,
            listen: "127.0.0.1:2101".into(),
            max_clients: 1,
        });
        assert!(d
            .validate(Edition::Master)
            .unwrap_err()
            .to_string()
            .contains("deux fois"));
        // Entrée de secours : Master seulement.
        let mut c = Config::parse(SIMPLE).unwrap();
        let second = c.pipelines[0].inputs[0].clone();
        c.pipelines[0].inputs.push(second);
        c.validate(Edition::Master).unwrap();
        let e = c.validate(Edition::Station).unwrap_err().to_string();
        assert!(e.contains("Station Master"), "{e}");
    }

    #[test]
    fn sortie_sans_secret_refusee() {
        let t = SIMPLE.replace("password_file = \"secrets/club\"", "");
        let e = Config::parse(&t)
            .unwrap()
            .validate(Edition::Master)
            .unwrap_err()
            .to_string();
        assert!(e.contains("sans mot de passe"), "{e}");
    }

    /// Valeurs de station hors domaine refusées plutôt que repliées dans la 1005/1006.
    #[test]
    fn station_hors_domaine_refusee() {
        let base = Config::parse(SIMPLE).unwrap();
        let err = |f: &dyn Fn(&mut StationRewrite)| {
            let mut c = base.clone();
            f(c.pipelines[0].station.as_mut().unwrap());
            c.validate(Edition::Master).unwrap_err().to_string()
        };
        assert!(err(&|s| s.antenna_height_m = Some(7.0)).contains("antenna_height_m"));
        assert!(err(&|s| s.antenna_height_m = Some(f64::NAN)).contains("antenna_height_m"));
        let ecef = |e: [f64; 3]| {
            move |s: &mut StationRewrite| {
                s.llh = None;
                s.ecef = Some(e);
            }
        };
        assert!(err(&ecef([f64::NAN, 0.0, 0.0])).contains("ecef"));
        assert!(err(&ecef([4_597.0, 403.0, 4_381.0])).contains("ecef")); // kilomètres
        let mut ok = base.clone();
        let s = ok.pipelines[0].station.as_mut().unwrap();
        s.antenna_height_m = Some(1.5);
        ok.validate(Edition::Master).unwrap();
    }

    /// Entrée « ephemeris » : acceptée par l'édition Station à côté du récepteur (elle ne
    /// compte pas comme entrée de secours) ; seule, refusée.
    #[test]
    fn entree_complement_d_ephemerides() {
        let t = SIMPLE.replace(
            "[pipeline.station]",
            "[[pipeline.input]]\nkind = \"ntrip\"\nhost = \"192.0.2.8\"\nmountpoint = \"EPH\"\nrole = \"ephemeris\"\n[pipeline.station]",
        );
        let c = Config::parse(&t).unwrap();
        c.validate(Edition::Station).unwrap();
        assert_eq!(c.pipelines[0].inputs[1].role(), InputRole::Ephemeris);
        assert_eq!(
            c.pipelines[0].inputs[1].label(),
            "ntrip 192.0.2.8:2101/EPH (éphémérides)"
        );
        let seule = SIMPLE.replace(
            "address = \"127.0.0.1:5015\"",
            "address = \"127.0.0.1:5015\"\nrole = \"ephemeris\"",
        );
        let e = Config::parse(&seule)
            .unwrap()
            .validate(Edition::Master)
            .unwrap_err()
            .to_string();
        assert!(e.contains("aucune entrée de récepteur"), "{e}");
    }

    #[test]
    fn champ_inconnu_refuse() {
        let t = SIMPLE.replace("name = \"Base du club\"", "nom = \"x\"");
        assert!(Config::parse(&t).is_err());
    }

    #[test]
    fn filtre() {
        let f = Filter {
            drop_types: vec![1230],
            keep_types: vec![],
        };
        assert!(f.passes(1077) && !f.passes(1230));
        let f = Filter {
            drop_types: vec![],
            keep_types: vec![1005, 1077],
        };
        assert!(f.passes(1077) && !f.passes(1087));
    }

    /// Trois casters comme RTKBase : Centipède en ADVNULLANTENNA (centre de phase L1), le hub avec
    /// l'antenne réelle, un troisième filtré ; un quatrième relève de Station Master.
    #[test]
    fn plusieurs_casters_par_chaine() {
        let t = SIMPLE.replace(
            "antenna = \"ANN-MB-00\"",
            "antenna = \"AS-ANT3BCAL01 NONE\"\nantenna_pco_l1_neu_mm = [2.56, 1.97, 61.74]",
        ) + r#"
[[pipeline.output]]
kind = "ntrip"
name = "centipede"
host = "caster.centipede.example"
mountpoint = "CLUBC"
password_file = "secrets/centipede"
antenna = "null"
drop_types = [1230]
[[pipeline.output]]
kind = "ntrip"
name = "secours"
host = "autre.example"
mountpoint = "CLUBS"
password_file = "secrets/autre"
keep_types = [1005, 1077, 1087, 1097]
"#;
        let c = Config::parse(&t).unwrap();
        c.validate(Edition::Station).unwrap();
        assert_eq!(c.pipelines[0].outputs.len(), 3);
        assert_eq!(
            c.pipelines[0].outputs[1].name_and_antenna(),
            (Some("centipede".into()), "null")
        );
        let four = format!("{t}[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"x.example\"\nmountpoint = \"X\"\npassword_file = \"s\"\n");
        let e = Config::parse(&four)
            .unwrap()
            .validate(Edition::Station)
            .unwrap_err()
            .to_string();
        assert!(e.contains("3 casters au plus"), "{e}");
        Config::parse(&four)
            .unwrap()
            .validate(Edition::Master)
            .unwrap();
        // ADVNULLANTENNA avec une position déclarée : le décalage L1 est obligatoire.
        let no_pco = t.replace("antenna_pco_l1_neu_mm = [2.56, 1.97, 61.74]", "");
        let e = Config::parse(&no_pco)
            .unwrap()
            .validate(Edition::Station)
            .unwrap_err()
            .to_string();
        assert!(e.contains("antenna_pco_l1_neu_mm"), "{e}");
    }

    const SECOND: &str = r#"
[[pipeline]]
id = "base2"
[[pipeline.input]]
kind = "tcp"
address = "127.0.0.1:5016"
[[pipeline.output]]
kind = "ntrip"
host = "caster.example"
mountpoint = "CLUB2"
password_file = "secrets/club2"
"#;

    /// Plusieurs récepteurs dans l'édition conviviale ; une liaison hub par récepteur.
    #[test]
    fn plusieurs_recepteurs_et_liaisons() {
        let two = format!("{SIMPLE}{SECOND}");
        let c = Config::parse(&two).unwrap();
        c.validate(Edition::Station).unwrap();
        // Une seule liaison `[hub]` (table) : forme historique toujours lue.
        let one =
            format!("{two}\n[hub]\nurl = \"http://127.0.0.1:18080\"\ntoken_file = \"jeton\"\n");
        let c = Config::parse(&one).unwrap();
        assert_eq!(c.hub.len(), 1);
        c.validate(Edition::Station).unwrap();
        // Deux liaisons : chacune nomme son récepteur, avec son jeton.
        let links = format!(
            "{two}\n[[hub]]\nurl = \"http://127.0.0.1:18080\"\ntoken_file = \"jeton1\"\npipeline = \"base\"\n[[hub]]\nurl = \"http://127.0.0.1:18080\"\ntoken_file = \"jeton2\"\npipeline = \"base2\"\n"
        );
        let c = Config::parse(&links).unwrap();
        assert_eq!(c.hub.len(), 2);
        c.validate(Edition::Station).unwrap();
        // Relue après écriture (assistant) : même contenu.
        let back = Config::parse(&toml::to_string_pretty(&c).unwrap()).unwrap();
        assert_eq!(back.hub.len(), 2);
        let bad = links.replace("pipeline = \"base2\"", "");
        let e = Config::parse(&bad)
            .unwrap()
            .validate(Edition::Station)
            .unwrap_err()
            .to_string();
        assert!(e.contains("nomme son récepteur"), "{e}");
        let same = links.replace("jeton2", "jeton1");
        let e = Config::parse(&same)
            .unwrap()
            .validate(Edition::Station)
            .unwrap_err()
            .to_string();
        assert!(e.contains("même fichier de jeton"), "{e}");
    }
}

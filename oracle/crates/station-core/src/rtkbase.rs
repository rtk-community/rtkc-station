//! Reprise d'une base RTKBase : lit son `settings.conf` et écrit la configuration équivalente de
//! Station de RTK Community (`station.toml` et les mots de passe dans `secrets/`, mode 0600).
//!
//! Ce qui est repris : port série et débit du récepteur, position de la base (latitude, longitude,
//! hauteur ellipsoïdale), antenne et récepteur déclarés, casters NTRIP (adresse, port, point de
//! montage, mot de passe ; NTRIP 1 comme `str2str`), serveur RTCM local et enregistrement
//! (édition Master). Ce qui ne l'est pas est signalé : la station n'invente rien.
//!
//! **RTKBase à plusieurs récepteurs** (fork du réseau, relevé du poste d’essai le 3/11) : sections
//! `[receiver_stream_<identité>]` (périphérique, format, débit, libellé) et sorties `ntrip_A` à
//! `ntrip_F`, chacune avec sa source (`ntrip_x_source`, `main` par défaut). Chaque récepteur
//! devient une chaîne, avec les sorties qu'il alimente ; tous sont placés dans un même groupe
//! d'antenne (le fork annonce la position et l'antenne du récepteur principal sur toutes les
//! sorties, ce qui suppose une antenne commune), ce qui active le contrôle croisé de la station.
//!
//! **Formats des récepteurs** : RTKBase lit souvent le format propre du récepteur et le convertit
//! en RTCM avec `str2str`. Station de RTK Community lit le RTCM 3, et convertit elle-même les données
//! brutes u-blox (UBX : RXM-RAWX, RXM-SFRBX) et Septentrio (SBF : MeasEpoch et trames de
//! navigation brutes), telles que RTKBase règle ces récepteurs : rien à changer au récepteur. Les
//! autres formats (Unicore brut…) sont bloquants : passer d'abord le récepteur en sortie RTCM 3
//! (profil `--print-profile`), puis relancer avec `--rtcm-ready`, ou forcer.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;

use anyhow::{bail, Result};

/// `settings.conf` lu : section → clé → valeur (guillemets retirés).
pub type Settings = BTreeMap<String, BTreeMap<String, String>>;

/// Lit le format de RTKBase (sections `[x]`, `clé=valeur`, valeurs entre `'…'` ou `"…"`).
pub fn parse_settings(text: &str) -> Settings {
    let mut s: Settings = BTreeMap::new();
    let mut section = String::from("general");
    for line in text.lines() {
        let l = line.trim();
        if l.is_empty() || l.starts_with('#') || l.starts_with(';') {
            continue;
        }
        if let Some(name) = l.strip_prefix('[').and_then(|x| x.strip_suffix(']')) {
            section = name.trim().to_string();
            continue;
        }
        if let Some((k, v)) = l.split_once('=') {
            let v = v.trim();
            let v = v
                .strip_prefix('\'')
                .and_then(|x| x.strip_suffix('\''))
                .or_else(|| v.strip_prefix('"').and_then(|x| x.strip_suffix('"')))
                .unwrap_or(v);
            s.entry(section.clone())
                .or_default()
                .insert(k.trim().to_string(), v.to_string());
        }
    }
    s
}

/// Lettres des sorties NTRIP de RTKBase (A et B d'origine, C à F dans le fork).
pub const CHANNELS: [char; 6] = ['A', 'B', 'C', 'D', 'E', 'F'];

/// Services RTKBase en marche, tels que l'installateur les trouve (`systemctl is-enabled`).
#[derive(Debug, Clone, Default)]
pub struct Enabled {
    /// Sorties `str2str_ntrip_A` à `str2str_ntrip_F`.
    pub ntrip: [bool; 6],
    pub local_caster: bool,
    pub rtcm_server: bool,
    pub file: bool,
}

impl Enabled {
    /// `ntrip_a,…,ntrip_f,local_caster,rtcm_server,file` (noms des services sans `str2str_`).
    pub fn parse(list: &str) -> Result<Self> {
        let mut e = Self::default();
        for w in list.split(',').map(str::trim).filter(|w| !w.is_empty()) {
            let w = w.to_ascii_lowercase();
            if let Some(l) = w.strip_prefix("ntrip_") {
                let mut c = l.chars();
                match (c.next(), c.next()) {
                    (Some(x @ 'a'..='f'), None) => {
                        e.ntrip[(x as u8 - b'a') as usize] = true;
                        continue;
                    }
                    _ => bail!("service RTKBase inconnu : {w}"),
                }
            }
            match w.as_str() {
                "local_caster" | "local_ntrip_caster" => e.local_caster = true,
                "rtcm_server" | "rtcm_svr" => e.rtcm_server = true,
                "file" => e.file = true,
                o => bail!("service RTKBase inconnu : {o}"),
            }
        }
        Ok(e)
    }
}

/// Réglages de la reprise.
#[derive(Debug, Clone, Default)]
pub struct Options {
    /// Services en marche (sinon : toute sortie complète est reprise).
    pub enabled: Option<Enabled>,
    /// Chemin de chaque récepteur : identité (`main` ou `usb_…`) → `/dev/serial/by-id/…`.
    pub devices: BTreeMap<String, String>,
    /// Récepteurs passés en sortie RTCM 3 depuis la configuration de RTKBase (profil appliqué par
    /// le propriétaire) ; `all` : tous.
    pub rtcm_ready: BTreeSet<String>,
    pub master: bool,
    /// Fichier de réglage du Septentrio par RTKBase (`receiver_cfg/Septentrio_Mosaic-X5_4.15.cfg`) :
    /// sa ligne `login` donne l'utilisateur créé dans le récepteur (firmware ≥ 4.15).
    pub receiver_cfg: Option<String>,
}

/// Résultat d'un import.
#[derive(Debug, Default)]
pub struct Import {
    pub toml: String,
    /// (nom de fichier dans `secrets/`, contenu) : mots de passe NTRIP.
    pub secrets: Vec<(String, String)>,
    /// À relire, sans empêcher la reprise.
    pub warnings: Vec<String>,
    /// Empêchent la reprise telle quelle (la base cesserait d'émettre).
    pub blocking: Vec<String>,
}

fn esc(s: &str) -> String {
    s.replace('\\', "\\\\").replace('"', "\\\"")
}

/// Formats que la station lit tels quels.
fn rtcm_format(f: &str) -> bool {
    matches!(
        f.trim().to_ascii_lowercase().as_str(),
        "rtcm3" | "rtcm" | "rtcm3.3"
    )
}

/// Données brutes que la station convertit elle-même en RTCM 3.
fn raw_format(f: &str) -> Option<&'static str> {
    match f.trim().to_ascii_lowercase().as_str() {
        "ubx" => Some("UBX u-blox"),
        "sbf" => Some("SBF Septentrio"),
        _ => None,
    }
}

/// Profil qui met ce récepteur en sortie RTCM 3, d'après son modèle et son format.
fn profile_hint(model: &str, format: &str) -> &'static str {
    let m = model.to_ascii_lowercase();
    let f = format.to_ascii_lowercase();
    if m.contains("septentrio") || m.contains("mosaic") || f == "sbf" {
        "--print-profile septentrio_mosaic --port usb2, puis --device <identité>=/dev/serial/by-id/…-if04 (second port USB)"
    } else if m.contains("x20p") || m.contains("blox") || m.contains("f9p") || f == "ubx" {
        "--print-profile ublox_x20p --port usb"
    } else if m.contains("um98") || m.contains("unicore") || f == "unicore" {
        "--print-profile unicore_um980 (ou unicore_um982)"
    } else {
        "--print-profile ublox_x20p | unicore_um980 | septentrio_mosaic"
    }
}

/// Version de firmware au moins égale à `major.minor` (« 4.15.1 », « 4.14.10.1 »).
fn firmware_at_least(v: &str, major: u32, minor: u32) -> bool {
    let mut it = v.trim().split('.').map(|x| x.trim().parse::<u32>().ok());
    match (it.next().flatten(), it.next().flatten()) {
        (Some(a), Some(b)) => (a, b) >= (major, minor),
        _ => false,
    }
}

/// Identifiant de chaîne tiré d'un libellé (lettres, chiffres, `-`, `_`).
fn slug(s: &str) -> String {
    let mut out = String::new();
    for c in s.trim().chars() {
        if c.is_ascii_alphanumeric() {
            out.push(c.to_ascii_lowercase());
        } else if (c == '-' || c == '_' || c == ' ' || c == '.') && !out.ends_with('-') {
            out.push('-');
        }
    }
    out.trim_matches('-').to_string()
}

/// Un récepteur de la base.
struct Rx {
    /// `main` ou l'identité de `receiver_stream_<identité>`.
    id: String,
    label: String,
    device: String,
    baud: u32,
    format: String,
    model: String,
    firmware: String,
}

/// Une sortie NTRIP reprise.
struct Caster {
    letter: char,
    host: String,
    port: u16,
    mount: String,
    pwd: String,
    source: String,
}

/// Construit la configuration.
pub fn import(s: &Settings, o: &Options) -> Result<Import> {
    let get = |sec: &str, k: &str| -> String {
        s.get(sec)
            .and_then(|m| m.get(k))
            .cloned()
            .unwrap_or_default()
    };
    let mut out = Import::default();
    let main = |k: &str| get("main", k);
    let streams: Vec<String> = s
        .keys()
        .filter_map(|k| k.strip_prefix("receiver_stream_").map(str::to_string))
        .collect();
    let multi = !streams.is_empty();

    // Récepteurs : le principal, puis les flux du fork.
    let mut rxs: Vec<Rx> = Vec::new();
    let com = main("com_port");
    let main_dev = match (o.devices.get("main"), com.trim()) {
        (Some(d), _) => Some(d.clone()),
        (None, "") => None,
        (None, c) if c.starts_with("/dev/") => Some(c.to_string()),
        (None, c) => Some(format!("/dev/{c}")),
    };
    match main_dev {
        Some(device) => rxs.push(Rx {
            id: "main".into(),
            label: Some(main("receiver").trim().to_string())
                .filter(|m| !m.is_empty() && m != "unknown")
                .unwrap_or_else(|| "principal".into()),
            device,
            baud: main("com_port_settings")
                .split(':')
                .next()
                .and_then(|b| b.trim().parse().ok())
                .unwrap_or(115_200),
            format: main("receiver_format"),
            model: main("receiver").trim().to_string(),
            firmware: main("receiver_firmware").trim().to_string(),
        }),
        None if !multi => {
            bail!("settings.conf : com_port vide (aucun récepteur configuré dans RTKBase)")
        }
        None => out
            .warnings
            .push("récepteur principal sans port (com_port vide) : non repris".into()),
    }
    for id in &streams {
        let sec = format!("receiver_stream_{id}");
        let k = |f: &str| get(&sec, &format!("stream_{id}_{f}"));
        let label = Some(k("label"))
            .filter(|l| !l.trim().is_empty())
            .unwrap_or_else(|| id.clone());
        let Some(device) = o
            .devices
            .get(id)
            .cloned()
            .or_else(|| Some(k("device")).filter(|d| !d.trim().is_empty()))
        else {
            out.warnings.push(format!(
                "récepteur « {label} » sans périphérique : non repris"
            ));
            continue;
        };
        rxs.push(Rx {
            id: id.clone(),
            label: label.trim().to_string(),
            device,
            baud: k("baudrate").trim().parse().unwrap_or(115_200),
            format: k("format"),
            model: label.trim().to_string(),
            firmware: String::new(),
        });
    }
    for r in &rxs {
        if !r.device.starts_with("/dev/serial/by-id/")
            && !r.device.starts_with("/dev/serial/by-path/")
        {
            out.warnings.push(format!(
                "récepteur « {} » désigné par {} : ce nom peut changer après un redémarrage USB ; préférer /dev/serial/by-id/… (l'installateur le cherche)",
                r.label, r.device
            ));
        }
    }

    // Position et antenne : celles du récepteur principal (le fork les annonce sur toutes les
    // sorties).
    let pos: Vec<f64> = main("position")
        .split_whitespace()
        .filter_map(|x| x.parse().ok())
        .collect();
    let llh = (pos.len() == 3
        && (-90.0..=90.0).contains(&pos[0])
        && (-180.0..=180.0).contains(&pos[1])
        && !(pos[0] == 0.0 && pos[1] == 0.0))
        .then(|| [pos[0], pos[1], pos[2]]);
    if llh.is_none() {
        out.warnings.push(
            "position de la base absente ou illisible dans settings.conf : la 1005 du récepteur passera telle quelle".into(),
        );
    }
    let antenna = main("antenna_info").trim().to_string();

    // Sorties NTRIP.
    let mut casters: Vec<Caster> = Vec::new();
    for (i, letter) in CHANNELS.iter().enumerate() {
        let sec = format!("ntrip_{letter}");
        if !s.contains_key(&sec) {
            continue;
        }
        let suf = letter.to_ascii_lowercase();
        let c = Caster {
            letter: *letter,
            host: get(&sec, &format!("svr_addr_{suf}")).trim().to_string(),
            port: get(&sec, &format!("svr_port_{suf}"))
                .parse()
                .unwrap_or(2101),
            mount: get(&sec, &format!("mnt_name_{suf}")).trim().to_string(),
            pwd: get(&sec, &format!("svr_pwd_{suf}")),
            source: Some(get(&sec, &format!("ntrip_{suf}_source")))
                .map(|v| v.trim().to_string())
                .filter(|v| !v.is_empty())
                .unwrap_or_else(|| "main".into()),
        };
        let configured = !c.host.is_empty()
            && !c.mount.is_empty()
            && c.mount != "Your_mount_name"
            && !c.pwd.is_empty();
        match o.enabled.as_ref().map(|e| e.ntrip[i]) {
            Some(false) => continue,
            Some(true) if !configured => {
                out.warnings.push(format!(
                    "caster NTRIP {letter} en service dans RTKBase mais incomplet dans settings.conf : non repris"
                ));
                continue;
            }
            _ if !configured => continue,
            _ => {}
        }
        if !get(&sec, &format!("ntrip_{suf}_receiver_options"))
            .trim()
            .is_empty()
        {
            out.warnings.push(format!(
                "sortie {letter} : options de récepteur de str2str non reprises (la station relaie le RTCM du récepteur tel quel)"
            ));
        }
        if !rxs.iter().any(|r| r.id == c.source) {
            out.warnings.push(format!(
                "sortie {letter} ({}) : récepteur « {} » inconnu ou non repris : sortie non reprise",
                c.mount, c.source
            ));
            continue;
        }
        casters.push(c);
    }
    if casters.is_empty() {
        out.warnings.push(
            "aucun caster repris : la station démarrera sans sortie (à compléter dans station.toml ou l'interface)".into(),
        );
    }
    // Deux sorties sur un même récepteur : deux points de montage portant les mêmes observations.
    for (i, a) in casters.iter().enumerate() {
        for b in &casters[i + 1..] {
            if a.source == b.source && multi {
                let lab = rxs
                    .iter()
                    .find(|r| r.id == a.source)
                    .map(|r| r.label.clone());
                out.warnings.push(format!(
                    "DOUBLON : les sorties {} ({}) et {} ({}) publient le même récepteur « {} » : deux points de montage aux mêmes observations",
                    a.letter, a.mount, b.letter, b.mount, lab.unwrap_or_default()
                ));
            }
        }
    }

    // Récepteurs repris : tous en base simple ; dans le fork, ceux qui alimentent une sortie, et
    // les autres s'ils sont déjà en RTCM 3 (contrôle croisé du groupe d'antenne).
    let ready = |r: &Rx| {
        rtcm_format(&r.format)
            || raw_format(&r.format).is_some()
            || o.rtcm_ready.contains(&r.id)
            || o.rtcm_ready.contains("all")
    };
    let mut kept: Vec<&Rx> = Vec::new();
    for r in &rxs {
        let n = casters.iter().filter(|c| c.source == r.id).count();
        if let (Some(raw), false) = (raw_format(&r.format), o.rtcm_ready.contains(&r.id)) {
            out.warnings.push(format!(
                "le récepteur « {} » envoie des données brutes {raw} : la station les convertit elle-même en RTCM 3 (MSM7 et éphémérides), comme str2str ; rien à changer au récepteur",
                r.label
            ));
        }
        if !ready(r) {
            let what = if r.format.trim().is_empty() {
                "format inconnu"
            } else {
                r.format.trim()
            };
            if n > 0 || !multi {
                out.blocking.push(format!(
                    "le récepteur « {} » envoie du « {what} » converti en RTCM par str2str ; Station de RTK Community lit du RTCM 3 : passer d'abord le récepteur en sortie RTCM 3 (rtkc-station {}), puis relancer l'import avec --rtcm-ready {}",
                    r.label,
                    profile_hint(&r.model, &r.format).replace("<identité>", &r.id),
                    r.id
                ));
            } else {
                out.warnings.push(format!(
                    "récepteur « {} » en « {what} », sans sortie : non repris",
                    r.label
                ));
                continue;
            }
        } else if n == 0 && multi {
            out.warnings.push(format!(
                "récepteur « {} » sans sortie active : lu pour le contrôle croisé seulement",
                r.label
            ));
        }
        if !o.master && n > crate::config::MAX_STATION_OUTPUTS {
            out.blocking.push(format!(
                "le récepteur « {} » alimente {n} casters : l'édition Station en accepte {} ; Station Master",
                r.label,
                crate::config::MAX_STATION_OUTPUTS
            ));
        }
        kept.push(r);
    }
    // Septentrio en firmware ≥ 4.15 : utilisateur exigé pour les commandes (profil, firmware).
    if let Some(r) = kept.iter().find(|r| {
        let m = r.model.to_ascii_lowercase();
        m.contains("septentrio")
            || m.contains("mosaic")
            || r.format.trim().eq_ignore_ascii_case("sbf")
    }) {
        let login = o
            .receiver_cfg
            .as_deref()
            .and_then(crate::rxlogin::RxLogin::from_command_file);
        match login {
            Some(l) => {
                out.secrets
                    .push((crate::rxlogin::FILE.to_string(), l.file_text()));
                out.warnings.push(format!(
                    "utilisateur du récepteur « {} » repris du réglage de RTKBase (receiver_cfg) dans secrets/{} : la station se connecte avec avant ses commandes (profil, firmware) ; la lecture du SBF n'en a pas besoin",
                    r.label,
                    crate::rxlogin::FILE
                ));
            }
            None if firmware_at_least(&r.firmware, 4, 15) => out.warnings.push(format!(
                "le récepteur « {} » (firmware {}) refuse ses commandes sans utilisateur : aucun trouvé dans le réglage de RTKBase ; l'enregistrer avec --septentrio-login avant d'envoyer un profil ou un firmware (la lecture du SBF n'en a pas besoin)",
                r.label,
                r.firmware.trim()
            )),
            None => {}
        }
    }
    let e = o.enabled.clone().unwrap_or_default();
    if e.file {
        out.warnings.push(
            "enregistrement de RTKBase repris en fichiers RTCM horaires (/var/lib/rtkc-station/rtcm, 30 jours) ; le RINEX natif s'ajoute dans Réglages (« Ajouter un enregistrement »)".into(),
        );
    }
    let group = kept.len() > 1;
    if group {
        out.warnings.push(
            "toutes les chaînes reprennent la position et l'antenne du récepteur principal, comme le fork de RTKBase : juste seulement si les récepteurs partagent une antenne (séparateur) ; elles forment un groupe d'antenne, que la station contrôle (récepteur lu deux fois, bande affaiblie)".into(),
        );
    }

    // Écriture.
    let mount_name = casters
        .iter()
        .find(|c| c.source == "main")
        .or_else(|| casters.first())
        .map(|c| c.mount.clone())
        .unwrap_or_else(|| "base".into());
    let mut t = String::new();
    let _ = writeln!(
        t,
        "# Station de RTK Community — repris de RTKBase (settings.conf)."
    );
    let _ = writeln!(t, "# Vérifier : rtkc-station --check");
    let _ = writeln!(t, "version = 1\n");
    let _ = writeln!(t, "[station]\nname = \"{}\"\n", esc(&mount_name));
    let mut ids = BTreeSet::new();
    for r in &kept {
        let id = if !multi {
            "base".to_string()
        } else {
            let mut id = if r.id == "main" {
                Some(slug(&r.model))
                    .filter(|x| !x.is_empty())
                    .unwrap_or_else(|| "principal".into())
            } else {
                Some(slug(&r.label))
                    .filter(|x| !x.is_empty())
                    .unwrap_or_else(|| slug(&r.id))
            };
            if ids.contains(&id) {
                id = format!("{id}-{}", slug(&r.id));
            }
            id
        };
        ids.insert(id.clone());
        let _ = writeln!(t, "[[pipeline]]\nid = \"{id}\"\n");
        let _ = writeln!(
            t,
            "[[pipeline.input]]\nkind = \"serial\"\ndevice = \"{}\"\nbaud = {}\n",
            esc(&r.device),
            r.baud
        );
        let _ = writeln!(t, "[pipeline.station]\nstation_id = 0");
        if let Some([la, lo, h]) = llh {
            let _ = writeln!(t, "llh = [{la:.9}, {lo:.9}, {h:.4}]");
        }
        if !antenna.is_empty() {
            let _ = writeln!(t, "antenna = \"{}\"", esc(&antenna));
        }
        if !r.model.is_empty() && r.model != "unknown" {
            let _ = writeln!(t, "receiver = \"{}\"", esc(&r.model));
        }
        if !r.firmware.is_empty() {
            let _ = writeln!(t, "firmware = \"{}\"", esc(&r.firmware));
        }
        if group {
            let _ = writeln!(t, "antenna_group = \"{}\"", esc(&mount_name));
        }
        // 1230 : RTKBase l'envoie quand sa liste de messages la porte (liste par défaut) ; la
        // station ne la fabrique que sur demande. Reprise à l'identique pour ne rien changer aux
        // rovers qui utilisent déjà cette base.
        let with_1230 = casters.iter().filter(|c| c.source == r.id).any(|c| {
            let l = c.letter.to_ascii_lowercase();
            get(&format!("ntrip_{}", c.letter), &format!("rtcm_msg_{l}"))
                .split(',')
                .any(|m| m.trim().starts_with("1230"))
        });
        if with_1230 {
            let _ = writeln!(t, "glonass_biases = \"aligned\"");
            out.warnings.push(format!(
                "« {} » : la 1230 (biais GLONASS « alignés, nuls ») reste émise comme RTKBase le faisait ; à retirer (glonass_biases) si des rovers d'une autre marque perdent GLONASS",
                r.label
            ));
        }
        t.push('\n');
        for c in casters.iter().filter(|c| c.source == r.id) {
            let file = format!("ntrip_{}", c.letter.to_ascii_lowercase());
            let _ = writeln!(
                t,
                "[[pipeline.output]]\nkind = \"ntrip\"\nname = \"{}\"\nhost = \"{}\"\nport = {}\nmountpoint = \"{}\"\n# NTRIP 1, comme str2str dans RTKBase.\nversion = 1\npassword_file = \"secrets/{file}\"\n",
                esc(&format!("{} {}", c.letter, c.host)),
                esc(&c.host),
                c.port,
                esc(&c.mount),
            );
            out.secrets.push((file, c.pwd.clone()));
        }
        if r.id == "main" && e.local_caster {
            let port = get("local_ntrip_caster", "local_ntripc_port")
                .parse::<u16>()
                .unwrap_or(2101);
            let mnt = get("local_ntrip_caster", "local_ntripc_mnt_name");
            let mnt = if mnt.trim().is_empty() || mnt == "Your_mount_name" {
                "LOCAL".to_string()
            } else {
                mnt.trim().to_string()
            };
            let user = get("local_ntrip_caster", "local_ntripc_user");
            let pwd = get("local_ntrip_caster", "local_ntripc_pwd");
            let _ = writeln!(
                t,
                "[[pipeline.output]]\n# Caster NTRIP local de RTKBase, repris.\nkind = \"ntrip_caster\"\nlisten = \"0.0.0.0:{port}\"\nmountpoint = \"{}\"",
                esc(&mnt)
            );
            if !user.trim().is_empty() && !pwd.is_empty() {
                let file = "local-caster".to_string();
                let _ = writeln!(
                    t,
                    "user = \"{}\"\npassword_file = \"secrets/{file}\"",
                    esc(user.trim())
                );
                out.secrets.push((file, pwd.clone()));
            }
            let _ = writeln!(t);
        }
        if r.id == "main" && e.rtcm_server {
            let port = get("rtcm_svr", "rtcm_svr_port")
                .parse::<u16>()
                .unwrap_or(5016);
            let _ = writeln!(
                t,
                "[[pipeline.output]]\nkind = \"tcp_server\"\nlisten = \"0.0.0.0:{port}\"\n"
            );
        }
        if r.id == "main" && e.file {
            let _ = writeln!(
                t,
                "[[pipeline.output]]\nkind = \"file\"\ndir = \"/var/lib/rtkc-station/rtcm\"\nkeep_days = 30\n"
            );
        }
    }
    if kept.is_empty() {
        bail!("aucun récepteur à reprendre");
    }
    out.toml = t;
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::config::Config;
    use crate::Edition;

    const RTKBASE: &str = r#"
# settings for run_cast.sh
[general]
version=2.7.0
web_port=80
[main]
#base coordinates: lat long height
position='47.0983869 -1.2655108 36.40'
com_port='ttyUSB0'
com_port_settings='115200:8:n:1'
receiver='Unicore_UM980'
receiver_format='rtcm3'
receiver_firmware='R4.10Build11833'
antenna_info='ADVNULLANTENNA'
tcp_port='5015'
[ntrip_A]
svr_addr_a='caster.centipede.fr'
svr_port_a='2101'
svr_pwd_a='mot-de-passe-a'
mnt_name_a='MABASE'
rtcm_msg_a='1004,1005(10),1006,1033(10),1077,1087,1097,1127,1230'
[ntrip_B]
svr_addr_b='192.0.2.8'
svr_port_b='2101'
svr_pwd_b='mot-de-passe-b'
mnt_name_b='MABASE'
[rtcm_svr]
rtcm_svr_port='5016'
"#;

    fn opts(
        enabled: Option<Enabled>,
        devices: &[(&str, &str)],
        ready: &[&str],
        master: bool,
    ) -> Options {
        Options {
            enabled,
            devices: devices
                .iter()
                .map(|(a, b)| (a.to_string(), b.to_string()))
                .collect(),
            rtcm_ready: ready.iter().map(|x| x.to_string()).collect(),
            master,
            receiver_cfg: None,
        }
    }

    fn check(toml: &str, edition: Edition) {
        let c = Config::parse(toml).unwrap_or_else(|e| panic!("{e:#}\n{toml}"));
        c.validate(edition)
            .unwrap_or_else(|e| panic!("{e:#}\n{toml}"));
    }

    #[test]
    fn reprise_complete_en_rtcm() {
        let s = parse_settings(RTKBASE);
        assert_eq!(s["main"]["position"], "47.0983869 -1.2655108 36.40");
        let e = Enabled::parse("ntrip_a,ntrip_b").unwrap();
        let i = import(
            &s,
            &opts(
                Some(e),
                &[("main", "/dev/serial/by-id/usb-FTDI_X-if00-port0")],
                &[],
                false,
            ),
        )
        .unwrap();
        assert!(i.blocking.is_empty(), "{:?}", i.blocking);
        assert!(i
            .toml
            .contains("device = \"/dev/serial/by-id/usb-FTDI_X-if00-port0\""));
        assert!(i.toml.contains("baud = 115200"));
        assert!(
            i.toml
                .contains("llh = [47.098386900, -1.265510800, 36.4000]"),
            "{}",
            i.toml
        );
        assert!(i.toml.contains("antenna = \"ADVNULLANTENNA\""));
        assert!(i.toml.contains("receiver = \"Unicore_UM980\""));
        // A envoyait la 1230 (rtcm_msg_a) : reprise ; la station seule ne la fabrique pas.
        assert!(
            i.toml.contains("glonass_biases = \"aligned\""),
            "{}",
            i.toml
        );
        let sans = import(
            &parse_settings(&RTKBASE.replace(",1230'", "'")),
            &opts(
                Some(Enabled::parse("ntrip_a,ntrip_b").unwrap()),
                &[],
                &[],
                false,
            ),
        )
        .unwrap();
        assert!(!sans.toml.contains("glonass_biases"), "{}", sans.toml);
        assert_eq!(i.secrets.len(), 2);
        assert_eq!(i.secrets[0], ("ntrip_a".into(), "mot-de-passe-a".into()));
        // Aucun mot de passe dans station.toml.
        assert!(!i.toml.contains("mot-de-passe"), "{}", i.toml);
        check(&i.toml, Edition::Station);
    }

    #[test]
    fn format_propre_au_recepteur_bloquant() {
        // UBX et SBF bruts : convertis par la station, signalés sans bloquer.
        for f in ["ubx", "sbf"] {
            let text =
                RTKBASE.replace("receiver_format='rtcm3'", &format!("receiver_format='{f}'"));
            let i = import(&parse_settings(&text), &Options::default()).unwrap();
            assert!(i.blocking.is_empty(), "{f} : {:?}", i.blocking);
            assert!(i.warnings.iter().any(|w| w.contains("convertit elle-même")));
        }
        let text = RTKBASE.replace("receiver_format='rtcm3'", "receiver_format='unicore'");
        let i = import(&parse_settings(&text), &Options::default()).unwrap();
        assert_eq!(i.blocking.len(), 1);
        assert!(i.blocking[0].contains("« unicore »"), "{}", i.blocking[0]);
        // Port désigné par ttyUSB0 : averti.
        assert!(i.toml.contains("device = \"/dev/ttyUSB0\""));
        assert!(i.warnings.iter().any(|w| w.contains("by-id")));
    }

    #[test]
    fn services_arretes_non_repris_et_master() {
        let s = parse_settings(RTKBASE);
        // B arrêté dans RTKBase : non repris. Serveur RTCM et fichiers : Master.
        let e = Enabled::parse("ntrip_a,rtcm_svr,file").unwrap();
        let st = import(&s, &opts(Some(e.clone()), &[], &[], false)).unwrap();
        assert_eq!(st.secrets.len(), 1);
        // Serveur RTCM et fichiers : repris dans les deux éditions (5/11).
        assert!(st.toml.contains("kind = \"tcp_server\"") && st.toml.contains("0.0.0.0:5016"));
        assert!(st.toml.contains("kind = \"file\""));
        check(&st.toml, Edition::Station);
        // Caster NTRIP local de RTKBase : repris, mot de passe à part.
        let s2 = parse_settings(&format!(
            "{RTKBASE}\n[local_ntrip_caster]\nlocal_ntripc_user='rtkbase'\nlocal_ntripc_pwd='mdp-local'\nlocal_ntripc_port='2102'\nlocal_ntripc_mnt_name='Your_mount_name'\n"
        ));
        let lc = import(
            &s2,
            &opts(
                Some(Enabled::parse("ntrip_a,local_caster").unwrap()),
                &[],
                &[],
                false,
            ),
        )
        .unwrap();
        assert!(
            lc.toml.contains("kind = \"ntrip_caster\"")
                && lc.toml.contains("0.0.0.0:2102")
                && lc.toml.contains("mountpoint = \"LOCAL\""),
            "{}",
            lc.toml
        );
        assert!(
            lc.toml.contains("password_file = \"secrets/local-caster\"")
                && !lc.toml.contains("mdp-local")
        );
        assert!(lc
            .secrets
            .iter()
            .any(|(f, p)| f == "local-caster" && p == "mdp-local"));
        check(&lc.toml, Edition::Station);
        let m = import(&s, &opts(Some(e), &[], &[], true)).unwrap();
        assert!(m.toml.contains("kind = \"tcp_server\"") && m.toml.contains("0.0.0.0:5016"));
        assert!(m.toml.contains("kind = \"file\""));
        check(&m.toml, Edition::Master);
        // Valeurs par défaut de RTKBase (« Your_mount_name ») : rien de repris.
        let vide = parse_settings(
            "[main]\ncom_port='ttyACM0'\nreceiver_format='rtcm3'\n[ntrip_A]\nsvr_addr_a='caster.centipede.fr'\nmnt_name_a='Your_mount_name'\nsvr_pwd_a=''\n",
        );
        let v = import(&vide, &Options::default()).unwrap();
        assert!(v.secrets.is_empty());
        assert!(v.warnings.iter().any(|w| w.contains("aucun caster")));
        assert!(Enabled::parse("ntrip_g").is_err());
        assert!(
            Enabled::parse("ntrip_C,ntrip_f").unwrap().ntrip
                == [false, false, true, false, false, true]
        );
    }

    /// Fork de RTKBase à plusieurs récepteurs, tel que relevé sur le poste d’essai le 3/11 (mots de passe
    /// et position remplacés).
    const FORK: &str = r#"
[general]
version=2.7.0
ntrip_ex_binary='/home/basegnss/rtklib-ex251/str2str'
[main]
position='45.1234567 5.7654321 312.40'
com_port='ttyGNSS'
com_port_settings='115200:8:n:1'
receiver='Septentrio_Mosaic-X5'
receiver_format='sbf'
receiver_firmware='4.15.1'
antenna_info='ADVNULLANTENNA'
tcp_port='5015'
[ntrip_A]
ntrip_a_source='main'
svr_addr_a='caster.example.org'
svr_port_a='2101'
svr_pwd_a='pa'
mnt_name_a='EXA'
ntrip_a_receiver_options=''
[ntrip_B]
ntrip_b_source='usb_00000000000000b2'
svr_addr_b='caster.example.org'
svr_port_b='2101'
svr_pwd_b='pb'
mnt_name_b='EXA2'
[ntrip_C]
svr_addr_c='caster.example.org'
svr_port_c='2101'
svr_pwd_c='pc'
mnt_name_c='EXA4'
ntrip_c_source='usb_00000000000000c3'
[ntrip_D]
svr_addr_d='caster.example.org'
svr_port_d='2101'
svr_pwd_d='pd'
mnt_name_d='EXA3'
ntrip_d_source='usb_00000000000000b2'
[ntrip_E]
svr_addr_e='192.168.1.35'
svr_port_e='2101'
svr_pwd_e='pe'
mnt_name_e='BASE01'
ntrip_e_source='usb_00000000000000b2'
[ntrip_F]
svr_addr_f=''
svr_port_f='2101'
svr_pwd_f='pf'
mnt_name_f=''
ntrip_f_source='main'
[receiver_stream_usb_00000000000000a1]
stream_usb_00000000000000a1_label='UM980'
stream_usb_00000000000000a1_device='/dev/serial/by-id/usb-FTDI_FT230X_Basic_UART_FX000001-if00-port0'
stream_usb_00000000000000a1_format='rtcm3'
stream_usb_00000000000000a1_port='5017'
stream_usb_00000000000000a1_baudrate='115200'
[receiver_stream_usb_00000000000000c3]
stream_usb_00000000000000c3_label='X20P'
stream_usb_00000000000000c3_device='/dev/serial/by-id/usb-u-blox_AG_-_www.u-blox.com_u-blox_GNSS_receiver-if00'
stream_usb_00000000000000c3_format='ubx'
stream_usb_00000000000000c3_port='5018'
stream_usb_00000000000000c3_baudrate='115200'
[receiver_stream_usb_00000000000000b2]
stream_usb_00000000000000b2_label=EXA3 UM980
stream_usb_00000000000000b2_device=/dev/serial/by-id/usb-FTDI_FT230X_Basic_UART_FX000002-if00-port0
stream_usb_00000000000000b2_format=rtcm3
stream_usb_00000000000000b2_port=5019
stream_usb_00000000000000b2_baudrate=115200
"#;

    #[test]
    fn fork_formats_bruts_convertis_et_doublon_signale() {
        let s = parse_settings(FORK);
        // État du 3/11 avant 11 h : A, B, C, D en service.
        let e = Enabled::parse("ntrip_a,ntrip_b,ntrip_c,ntrip_d").unwrap();
        let i = import(&s, &opts(Some(e), &[], &[], false)).unwrap();
        // Le mosaic (SBF) et le X20P (UBX) : convertis par la station, nommés, sans blocage.
        assert!(i.blocking.is_empty(), "{:?}", i.blocking);
        assert!(i
            .warnings
            .iter()
            .any(|w| w.contains("« X20P »") && w.contains("UBX")));
        assert!(i
            .warnings
            .iter()
            .any(|w| w.contains("Septentrio") && w.contains("SBF")));
        // EXA2 et EXA3 sur le même UM980 : signalé.
        assert!(
            i.warnings
                .iter()
                .any(|w| w.starts_with("DOUBLON") && w.contains("EXA2") && w.contains("EXA3")),
            "{:?}",
            i.warnings
        );
    }

    /// Mosaic en firmware 4.15.1 : l'utilisateur créé par RTKBase (ligne `login` de son réglage
    /// du récepteur) est repris dans secrets/, jamais dans station.toml ni dans les messages.
    #[test]
    fn utilisateur_septentrio_repris_du_reglage_rtkbase() {
        let s = parse_settings(FORK);
        let e = Enabled::parse("ntrip_a").unwrap();
        let mut o = opts(Some(e), &[], &[], false);
        let sans = import(&s, &o).unwrap();
        assert!(sans
            .warnings
            .iter()
            .any(|w| w.contains("4.15.1") && w.contains("--septentrio-login")));
        assert!(!sans.secrets.iter().any(|(n, _)| n == crate::rxlogin::FILE));
        o.receiver_cfg = Some(
            "setSBFOutput, Stream1, USB1\nlogin, base-rx, mot-rx-1, Usine, usine-2\n#END\n".into(),
        );
        let i = import(&s, &o).unwrap();
        let (_, v) = i
            .secrets
            .iter()
            .find(|(n, _)| n == crate::rxlogin::FILE)
            .unwrap();
        let l = crate::rxlogin::RxLogin::parse(v).unwrap();
        assert_eq!(l.command_line(), "login, base-rx, mot-rx-1");
        assert!(!i.toml.contains("mot-rx-1") && !i.toml.contains("usine"));
        assert!(i.warnings.iter().all(|w| !w.contains("mot-rx-1")));
        assert!(i
            .warnings
            .iter()
            .any(|w| w.contains("secrets/septentrio-login")));
        assert!(firmware_at_least("4.15.1", 4, 15) && !firmware_at_least("4.14.10.1", 4, 15));
    }

    #[test]
    fn fork_quatre_recepteurs_en_groupe_d_antenne() {
        let s = parse_settings(FORK);
        // État visé : EXA2 sur le second UM980, EXA3 sur le sien, profils RTCM appliqués au
        // mosaic (second port USB) et au X20P.
        let text = FORK.replace(
            "ntrip_b_source='usb_00000000000000b2'",
            "ntrip_b_source='usb_00000000000000a1'",
        );
        let s2 = parse_settings(&text);
        assert_eq!(s.len(), s2.len());
        let e = Enabled::parse("ntrip_a,ntrip_b,ntrip_c,ntrip_d").unwrap();
        let mosaic = "/dev/serial/by-id/usb-Septentrio_Septentrio_USB_Device_3000001-if04";
        let i = import(
            &s2,
            &opts(
                Some(e),
                &[("main", mosaic)],
                &["main", "usb_00000000000000c3"],
                false,
            ),
        )
        .unwrap();
        assert!(i.blocking.is_empty(), "{:?}", i.blocking);
        assert!(
            !i.warnings.iter().any(|w| w.starts_with("DOUBLON")),
            "{:?}",
            i.warnings
        );
        let c = Config::parse(&i.toml).unwrap_or_else(|e| panic!("{e:#}\n{}", i.toml));
        c.validate(Edition::Station).unwrap();
        let ids: Vec<&str> = c.pipelines.iter().map(|p| p.id.as_str()).collect();
        assert_eq!(
            ids,
            ["septentrio-mosaic-x5", "um980", "exa3-um980", "x20p"],
            "{}",
            i.toml
        );
        let mounts = |id: &str| -> Vec<String> {
            c.pipelines
                .iter()
                .find(|p| p.id == id)
                .unwrap()
                .outputs
                .iter()
                .map(|o| match o {
                    crate::config::Output::Ntrip { mountpoint, .. } => mountpoint.clone(),
                    _ => String::new(),
                })
                .collect()
        };
        assert_eq!(mounts("septentrio-mosaic-x5"), ["EXA"]);
        assert_eq!(mounts("um980"), ["EXA2"]);
        assert_eq!(mounts("x20p"), ["EXA4"]);
        assert_eq!(mounts("exa3-um980"), ["EXA3"]);
        assert!(i.toml.contains(mosaic));
        // Même position, même antenne, un groupe : le contrôle croisé de la station s'applique.
        assert!(c.pipelines.iter().all(|p| {
            let st = p.station.as_ref().unwrap();
            st.antenna_group.as_deref() == Some("EXA")
                && st.antenna.as_deref() == Some("ADVNULLANTENNA")
                && st.llh.is_some()
        }));
        // Mots de passe : un fichier par sortie, aucun dans station.toml ; E et F non repris.
        let names: Vec<&str> = i.secrets.iter().map(|(n, _)| n.as_str()).collect();
        assert_eq!(names, ["ntrip_a", "ntrip_b", "ntrip_d", "ntrip_c"]);
        for p in ["pa", "pb", "pc", "pd", "pe"] {
            assert!(!i.toml.contains(&format!("\"{p}\"")), "{}", i.toml);
        }
        // Sans liste des services : toute sortie complète est reprise, y compris E (BASE01),
        // alors signalée en doublon avec EXA3.
        let tout = import(&s2, &opts(None, &[("main", mosaic)], &["all"], false)).unwrap();
        assert!(tout.toml.contains("mountpoint = \"BASE01\""));
        assert!(tout
            .warnings
            .iter()
            .any(|w| w.starts_with("DOUBLON") && w.contains("BASE01")));
    }
}

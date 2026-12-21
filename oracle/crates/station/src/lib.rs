//! Lanceur commun des deux éditions.
// Hors essais, pas d'`unwrap()` : une donnée inattendue devient une erreur, pas une panique.
#![cfg_attr(not(test), deny(clippy::unwrap_used))]

use std::path::PathBuf;

use station_core::{config::Config, Edition};

const USAGE: &str = "usage : {bin} [--config <station.toml>] [--check | --add-receiver | --print-profile <récepteur> [--port <port>] [--persist] | --apply-profile <récepteur> [--device <chemin> | --tcp <hôte:port>] [--baud <débit>] [--port <port>] [--persist] [--yes] [--force] | --diff-profile <récepteur> [--device <chemin> | --tcp <hôte:port>] [--baud <débit>] [--port <port>] | --restore-profile <ubx-config-avant-….json> [--device <chemin> | --tcp <hôte:port>] [--baud <débit>] [--persist] [--yes] [--force] | --simulate-ublox <adresse:port> | --upgrade-firmware <fichier.suf|.pkg> [--device <chemin> | --tcp <hôte:port>] [--baud <débit>] [--expect-version <version>] [--yes] [--force] | --simulate-septentrio <adresse:port> <fichier.suf> [<version avant> <version après>] | --simulate-unicore <adresse:port> <fichier.pkg> [<version avant> <version après>] | --import-rtkbase <settings.conf> [--device [<identité>=]<chemin>]… [--enabled <services>] [--rtcm-ready <identités>] [--replace] [--force] | --reset-password | --backup-now | --backup-keygen <clé.txt> | --list-backup <archive> --identity <clé.txt> | --restore-backup <archive> --identity <clé.txt> [--to <dossier>] | --septentrio-login <fichier|->]
  --config        fichier de configuration (défaut : $STATION_CONFIG, sinon /etc/rtkc-station/station.toml)
  --enroll-invitation fichier.json : appairage automatique initial hors service, invitation privée et AC épinglée ; relancer la même commande pour reprendre
  --enroll-attempts N : avec --enroll-invitation, 1 à 6 tentatives des seules erreurs temporaires (défaut 1)
  --check         vérifie la configuration pour cette édition et s'arrête
  --add-receiver  assistant d'ajout d'un récepteur (la configuration existante est complétée)
  --print-profile ublox_x20p | ublox_brut | unicore_um980 | unicore_um982 | septentrio_mosaic :
                  affiche, sans rien envoyer, les commandes de mise en base du récepteur pour la
                  première chaîne (position déclarée, MSM7, 1 Hz) ; ublox_brut : u-blox (ZED-F9P
                  neuf) en données brutes comme RTKBase (RXM-RAWX, RXM-SFRBX, NAV-PVT), converties
                  par la station ; relecture avant tout essai sur un vrai récepteur ; --port uart1 | uart2 (défaut) | usb | usb2 (second port USB du
                  mosaic, essai à côté d'un logiciel qui lit USB1) ; --persist : graver la
                  configuration (sans lui, rien n'est gravé : couper l'alimentation défait l'essai)
  --apply-profile  envoie ce profil au récepteur (jalon 5), après affichage et confirmation
                  (« oui », ou --yes) : commande par commande, chacune attend son accusé ; arrêt au
                  premier refus ; puis vérification de la sortie RTCM 3 (ublox_brut : des
                  mesures RXM-RAWX). --device : port du
                  récepteur (défaut : entrée série de la première chaîne) ; --baud (défaut 115200) ;
                  refus si un autre programme tient le port (--force pour passer outre)
  --diff-profile  u-blox : relit dans le récepteur (UBX-CFG-VALGET, couche RAM) les clés du
                  profil et montre, clé par clé, ce qui changerait ; rien n'est écrit. Code de
                  sortie 3 si des clés diffèrent. --apply-profile montre le même aperçu avant de
                  demander « oui », et garde les valeurs en vigueur dans
                  ubx-config-avant-<date>.json (à côté de station.toml) avant l'envoi.
  --restore-profile  u-blox : renvoie les valeurs d'une sauvegarde (VALSET, couche RAM, ou
                  gravées avec --persist) après aperçu et « oui », puis les relit (VALGET).
                  --simulate-ublox : doublure u-blox en TCP (essais).
  --upgrade-firmware  met à jour le firmware d'un récepteur sans logiciel du constructeur :
                  .suf → Septentrio (mosaic, PolaRx : identification, « exeResetReceiver, Upgrade,
                  none », envoi tel quel, version relue) ; .pkg → Unicore UM980/UM982 (VERSIONA,
                  RESET et chargeur série, paquets XMODEM-1K, « backup succeed », version relue ;
                  protocole repris de Decipede, à confirmer sur le banc). Journal firmware.jsonl.
                  Confirmation « oui » (ou --yes) ; refus si un autre programme tient le port
                  (--force) ; la chaîne de la station doit être arrêtée. --expect-version :
                  version attendue (Unicore : « R4.10Build20739 » ou « 20739 ») ; sinon la
                  version doit avoir changé. Codes de sortie : 6 rien envoyé (récepteur muet,
                  autre produit, mode refusé), 7 envoyé mais version non confirmée.
  --simulate-septentrio, --simulate-unicore  doublures de récepteurs en TCP (essais) : elles
                  n'« installent » que le fichier donné, octet pour octet.
  --import-rtkbase  écrit station.toml (et secrets/, 0600) d'après le settings.conf d'une base
                  RTKBase, y compris le fork à plusieurs récepteurs (receiver_stream_*, sorties A
                  à F) ; --device : chemin stable du récepteur principal (/dev/serial/by-id/…), ou
                  <identité>=<chemin> pour un autre (répétable) ; --enabled : services RTKBase en
                  marche (ntrip_a…ntrip_f,rtcm_svr,file,local_caster) ; --rtcm-ready : récepteurs
                  passés en sortie RTCM 3 par profil (main,usb_…, ou all) ; --replace : remplace un
                  station.toml existant (sauvegardé en .bak) ; --force : écrit même si un
                  récepteur n'envoie ni RTCM 3 ni données brutes UBX ou SBF (que la station
                  convertit elle-même)
  --reset-password  mot de passe de la station oublié : le remplace (saisie masquée, ou généré
                  et affiché une seule fois), déconnecte tous les appareils, l'inscrit dans
                  Diagnostics et relance le service (sudo rtkc-station --reset-password)
  --backup-now    sauvegarde chiffrée immédiate selon [backup] de station.toml (dir, remote,
                  recipients, keep) ; le service en fait une toutes les every_h heures
  --backup-keygen  crée une paire de clés age : clé privée dans le fichier donné (0600), clé
                  publique affichée (à mettre dans [backup] recipients). À faire sur l'ordinateur
                  du propriétaire de préférence ; la clé privée ne doit pas rester sur la station
  --list-backup, --restore-backup  contenu d'une archive, ou extraction vérifiée (SHA-256 du
                  manifeste) vers un dossier neuf (--to, défaut restauration-<date> à côté de
                  l'archive), avec la clé privée (--identity) ; rien n'est remplacé
  --septentrio-login  enregistre l'utilisateur d'un Septentrio en firmware 4.15 ou plus (ses
                  commandes, profil ou firmware, sont refusées sans connexion) : fichier de deux
                  lignes (utilisateur, mot de passe), ou fichier de réglage de RTKBase portant
                  la ligne « login, … » (receiver_cfg/Septentrio_Mosaic-X5_4.15.cfg) ; « - » :
                  entrée standard. Gardé dans secrets/septentrio-login (0600), jamais affiché ;
                  la lecture du SBF n'en a pas besoin";

pub fn main(edition: Edition, bin: &str) -> anyhow::Result<()> {
    let _storage_leases = station_core::storage_lease::ProducerLeases::from_environment()?;
    if std::env::args_os().nth(1).as_deref() == Some(std::ffi::OsStr::new("--launcher-guard")) {
        return station_core::update::launcher_guard(
            &std::env::args_os().skip(2).collect::<Vec<_>>(),
        );
    }
    use tracing_subscriber::layer::SubscriberExt;
    use tracing_subscriber::util::SubscriberInitExt;
    // Journal habituel, plus les rapports d'erreur vers le hub (document 15) quand il est configuré.
    tracing_subscriber::registry()
        .with(
            tracing_subscriber::EnvFilter::try_from_default_env().unwrap_or_else(|_| "info".into()),
        )
        .with(tracing_subscriber::fmt::layer())
        .with(station_core::reports::ReportLayer)
        .with(station_core::system::LogLayer)
        .init();
    let mut config = std::env::var_os("STATION_CONFIG")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("/etc/rtkc-station/station.toml"));
    let mut enrollment: Option<PathBuf> = None;
    let mut enrollment_attempts: Option<u8> = None;
    let mut check = false;
    let mut add = std::env::var("STATION_ADD_RECEIVER").is_ok_and(|v| v == "1");
    let mut profile: Option<String> = None;
    let mut apply_model: Option<String> = None;
    let mut diff_model: Option<String> = None;
    let mut restore: Option<PathBuf> = None;
    let mut baud: u32 = 115_200;
    let mut yes = false;
    let mut port: Option<String> = None;
    let mut persist = false;
    let mut import: Option<PathBuf> = None;
    let mut upgrade: Option<PathBuf> = None;
    let mut tcp: Option<String> = None;
    let mut expect_version: Option<String> = None;
    let mut simulate: Option<Vec<String>> = None;
    let mut devices: Vec<String> = Vec::new();
    let mut rtcm_ready: Option<String> = None;
    let mut enabled: Option<String> = None;
    let (mut replace, mut force) = (false, false);
    let mut reset_password = false;
    let mut backup_now = false;
    let mut backup_keygen: Option<PathBuf> = None;
    let mut septentrio_login: Option<String> = None;
    let mut backup_read: Option<(bool, PathBuf)> = None;
    let mut identity: Option<PathBuf> = None;
    let mut restore_to: Option<PathBuf> = None;
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match a.as_str() {
            "--config" | "-c" => {
                config = args
                    .next()
                    .map(PathBuf::from)
                    .ok_or_else(|| anyhow::anyhow!("--config attend un chemin"))?
            }
            "--check" => check = true,
            "--enroll-attempts" => {
                let count: u8 = args
                    .next()
                    .ok_or_else(|| anyhow::anyhow!("nombre de tentatives attendu"))?
                    .parse()?;
                anyhow::ensure!((1..=6).contains(&count), "1 à 6 tentatives requises");
                enrollment_attempts = Some(count);
            }
            "--enroll-invitation" => {
                enrollment = Some(
                    args.next()
                        .map(PathBuf::from)
                        .ok_or_else(|| anyhow::anyhow!("fichier invitation attendu"))?,
                )
            }
            "--add-receiver" => add = true,
            "--print-profile" => {
                profile = Some(
                    args.next()
                        .ok_or_else(|| anyhow::anyhow!("--print-profile attend un récepteur"))?,
                );
            }
            "--port" => {
                port =
                    Some(args.next().ok_or_else(|| {
                        anyhow::anyhow!("--port attend uart1, uart2, usb ou usb2")
                    })?)
            }
            "--persist" => persist = true,
            "--apply-profile" => {
                apply_model = Some(
                    args.next()
                        .ok_or_else(|| anyhow::anyhow!("--apply-profile attend un récepteur"))?,
                );
            }
            "--diff-profile" => {
                diff_model = Some(
                    args.next()
                        .ok_or_else(|| anyhow::anyhow!("--diff-profile attend un récepteur"))?,
                );
            }
            "--restore-profile" => {
                restore = Some(args.next().map(PathBuf::from).ok_or_else(|| {
                    anyhow::anyhow!("--restore-profile attend le chemin d'une sauvegarde")
                })?)
            }
            "--simulate-ublox" => {
                let addr = args
                    .next()
                    .ok_or_else(|| anyhow::anyhow!("--simulate-ublox attend <adresse:port>"))?;
                simulate = Some(vec!["--simulate-ublox".into(), addr]);
            }
            "--baud" => {
                baud = args
                    .next()
                    .and_then(|b| b.parse().ok())
                    .ok_or_else(|| anyhow::anyhow!("--baud attend un débit"))?
            }
            "--yes" | "-y" => yes = true,
            "--import-rtkbase" => {
                import = Some(args.next().map(PathBuf::from).ok_or_else(|| {
                    anyhow::anyhow!("--import-rtkbase attend le chemin de settings.conf")
                })?)
            }
            "--upgrade-firmware" => {
                upgrade = Some(args.next().map(PathBuf::from).ok_or_else(|| {
                    anyhow::anyhow!("--upgrade-firmware attend le chemin du fichier .suf")
                })?)
            }
            "--tcp" => {
                tcp = Some(
                    args.next()
                        .ok_or_else(|| anyhow::anyhow!("--tcp attend hôte:port"))?,
                )
            }
            "--expect-version" => {
                expect_version = Some(
                    args.next()
                        .ok_or_else(|| anyhow::anyhow!("--expect-version attend une version"))?,
                )
            }
            "--simulate-septentrio" | "--simulate-unicore" => {
                let mut rest: Vec<String> = vec![a.clone()];
                rest.extend(args.by_ref());
                if rest.len() < 3 {
                    anyhow::bail!("{a} attend <adresse:port> <fichier> [avant après]");
                }
                simulate = Some(rest);
            }
            "--device" => devices.push(
                args.next()
                    .ok_or_else(|| anyhow::anyhow!("--device attend un chemin"))?,
            ),
            "--rtcm-ready" => {
                rtcm_ready = Some(
                    args.next()
                        .ok_or_else(|| anyhow::anyhow!("--rtcm-ready attend une liste"))?,
                )
            }
            "--enabled" => {
                enabled = Some(
                    args.next()
                        .ok_or_else(|| anyhow::anyhow!("--enabled attend une liste"))?,
                )
            }
            "--backup-now" => backup_now = true,
            "--septentrio-login" => {
                septentrio_login = Some(args.next().ok_or_else(|| {
                    anyhow::anyhow!("--septentrio-login attend un fichier (ou -)")
                })?)
            }
            "--backup-keygen" => {
                backup_keygen = Some(
                    args.next()
                        .map(PathBuf::from)
                        .ok_or_else(|| anyhow::anyhow!("--backup-keygen attend un fichier"))?,
                )
            }
            "--list-backup" | "--restore-backup" => {
                backup_read = Some((
                    a == "--restore-backup",
                    args.next()
                        .map(PathBuf::from)
                        .ok_or_else(|| anyhow::anyhow!("{a} attend une archive"))?,
                ))
            }
            "--identity" => {
                identity = Some(
                    args.next()
                        .map(PathBuf::from)
                        .ok_or_else(|| anyhow::anyhow!("--identity attend la clé privée"))?,
                )
            }
            "--to" => {
                restore_to = Some(
                    args.next()
                        .map(PathBuf::from)
                        .ok_or_else(|| anyhow::anyhow!("--to attend un dossier"))?,
                )
            }
            "--reset-password" => reset_password = true,
            "--replace" => replace = true,
            "--force" => force = true,
            "--version" | "-V" => {
                println!("{} {}", edition.name(), env!("CARGO_PKG_VERSION"));
                return Ok(());
            }
            _ => {
                eprintln!("{}", USAGE.replace("{bin}", bin));
                std::process::exit(2);
            }
        }
    }
    anyhow::ensure!(
        enrollment_attempts.is_none() || enrollment.is_some(),
        "--enroll-attempts requiert --enroll-invitation"
    );
    if enrollment.is_some() {
        let mut arguments = std::env::args().skip(1);
        while let Some(argument) = arguments.next() {
            anyhow::ensure!(
                matches!(
                    argument.as_str(),
                    "--config" | "-c" | "--enroll-invitation" | "--enroll-attempts"
                ),
                "l'appairage initial ne peut pas être combiné à une autre action"
            );
            arguments.next(); // The main parser already validated each required value.
        }
    }
    if let Some(a) = simulate {
        return simulate_receiver(&a);
    }
    if reset_password {
        return reset_password_cli(&config);
    }
    if let Some(src) = septentrio_login {
        let text = if src == "-" {
            let mut t = String::new();
            std::io::Read::read_to_string(&mut std::io::stdin(), &mut t)?;
            t
        } else {
            std::fs::read_to_string(&src).map_err(|e| anyhow::anyhow!("lecture de {src} : {e}"))?
        };
        let l = station_core::rxlogin::RxLogin::parse(&text)?;
        let dir = config.parent().unwrap_or(std::path::Path::new("."));
        let p = l.save(dir)?;
        println!(
            "utilisateur du récepteur enregistré dans {} (0600) ; envoyé avant les commandes Septentrio (profil, firmware)",
            p.display()
        );
        return Ok(());
    }
    if let Some(path) = backup_keygen {
        let public = station_core::backup::keygen(&path)?;
        println!("clé privée : {} (0600) — à garder hors de la station (gestionnaire de mots de passe, clé USB rangée) ; sans elle, aucune sauvegarde ne se relit", path.display());
        println!("clé publique, pour [backup] recipients de station.toml :\n  {public}");
        return Ok(());
    }
    if let Some((write, archive)) = backup_read {
        let id = identity.ok_or_else(|| anyhow::anyhow!("--identity <clé privée age> requis"))?;
        if !write {
            let l = station_core::backup::list(&archive, &id)?;
            for (p, n) in &l {
                println!("{n:>10}  {p}");
            }
            return Ok(());
        }
        let to = restore_to.unwrap_or_else(|| {
            archive
                .parent()
                .map(std::path::Path::to_path_buf)
                .unwrap_or_else(|| PathBuf::from("."))
                .join(format!(
                    "restauration-{}",
                    horodate::Horodate::now().format("%Y%m%dT%H%M%SZ")
                ))
        });
        let n = station_core::backup::restore(&archive, &id, &to)?;
        println!(
            "{n} fichiers restaurés et vérifiés dans {} (0700) : comparer puis recopier à la main (station arrêtée)",
            to.display()
        );
        return Ok(());
    }
    if backup_now {
        let cfg = station_core::config::Config::load(&config)?;
        cfg.validate(edition)?;
        let b = cfg
            .backup
            .clone()
            .ok_or_else(|| anyhow::anyhow!("pas de section [backup] dans {}", config.display()))?;
        let base = config
            .parent()
            .map(std::path::Path::to_path_buf)
            .unwrap_or_else(|| PathBuf::from("."));
        let base = if base.as_os_str().is_empty() {
            PathBuf::from(".")
        } else {
            base
        };
        let state = station_core::receiver_job::state_dir(&base);
        let exclude = cfg
            .file_output_dirs()
            .into_iter()
            .map(|d| if d.is_absolute() { d } else { base.join(d) })
            .collect();
        let rt = tokio::runtime::Builder::new_current_thread()
            .enable_all()
            .build()?;
        let st = rt.block_on(station_core::backup::run_once(
            &b,
            &cfg.station.name,
            &base,
            &state,
            exclude,
        ));
        println!("{}", serde_json::to_string_pretty(&st)?);
        if !st.ok {
            std::process::exit(1);
        }
        return Ok(());
    }
    if let Some(file) = upgrade {
        let device = match devices.as_slice() {
            [] => None,
            [d] if d.starts_with('/') => Some(d.clone()),
            _ => anyhow::bail!("--upgrade-firmware : un seul --device, chemin /dev/…"),
        };
        return upgrade_firmware(
            &config,
            &file,
            device,
            tcp,
            baud,
            expect_version,
            yes,
            force,
        );
    }
    if let Some(settings) = import {
        return import_rtkbase(
            edition,
            &config,
            &settings,
            &devices,
            enabled.as_deref(),
            rtcm_ready.as_deref(),
            replace,
            force,
        );
    }
    if let Some(m) = profile {
        return print_profile(&config, &m, port.as_deref(), persist);
    }
    if let Some(file) = restore {
        let device = match devices.as_slice() {
            [] => None,
            [d] if d.starts_with('/') => Some(d.clone()),
            _ => anyhow::bail!("--restore-profile : un seul --device, chemin /dev/…"),
        };
        return restore_profile(&config, &file, device, tcp, baud, persist, yes, force);
    }
    if let Some(m) = apply_model.clone().or(diff_model.clone()) {
        let device = match devices.as_slice() {
            [] => None,
            [d] if d.starts_with('/') => Some(d.clone()),
            _ => anyhow::bail!("--apply-profile : un seul --device, chemin /dev/…"),
        };
        return apply_profile(
            &config,
            &m,
            port.as_deref(),
            persist,
            device,
            tcp,
            baud,
            yes,
            force,
            apply_model.is_none(),
        );
    }
    if let Some(invitation) = enrollment {
        return tokio::runtime::Runtime::new()?.block_on(
            station_core::enrollment::run_with_attempts(
                &config,
                &invitation,
                edition,
                enrollment_attempts.unwrap_or(1),
            ),
        );
    }
    if check {
        let c = Config::load(&config)?;
        c.validate(edition)?;
        println!(
            "{} : configuration valide pour {}",
            config.display(),
            edition.name()
        );
        for p in &c.pipelines {
            println!("  chaîne {}", p.id);
            for i in &p.inputs {
                println!("    entrée  {}", i.label());
            }
            for o in &p.outputs {
                println!("    sortie  {}", o.label());
            }
        }
        return Ok(());
    }
    if add {
        let listen = std::env::var("STATION_LISTEN").unwrap_or_else(|_| "0.0.0.0:8080".into());
        return tokio::runtime::Runtime::new()?
            .block_on(station_core::setup::run_add(edition, &config, &listen));
    }
    tokio::runtime::Runtime::new()?.block_on(station_core::run(edition, &config))
}

/// Port du récepteur : `--device`, `--tcp`, sinon l'entrée série de la première chaîne ; refus si
/// un autre programme tient le port série (sauf `force`).
fn receiver_target(
    config: &std::path::Path,
    device: &Option<String>,
    tcp: &Option<String>,
    force: bool,
) -> anyhow::Result<String> {
    let target = match (device, tcp) {
        (Some(_), Some(_)) => anyhow::bail!("--device ou --tcp, pas les deux"),
        (Some(d), None) => d.clone(),
        (None, Some(t)) => t.clone(),
        (None, None) => Config::load(config)?
            .pipelines
            .first()
            .and_then(|p| {
                p.inputs.iter().find_map(|i| match i {
                    station_core::config::Input::Serial { device, .. } => Some(device.clone()),
                    _ => None,
                })
            })
            .ok_or_else(|| {
                anyhow::anyhow!(
                    "aucun port série : --device /dev/serial/by-id/… ou --tcp hôte:port"
                )
            })?,
    };
    if tcp.is_none() {
        let held = station_core::apply::holders(std::path::Path::new(&target));
        if !held.is_empty() {
            let who: Vec<String> = held.iter().map(|(p, n)| format!("{n} ({p})")).collect();
            if !force {
                anyhow::bail!(
                    "{target} est ouvert par {} : arrêter ce programme d'abord (ou --force)",
                    who.join(", ")
                );
            }
            eprintln!(
                "attention : {target} est aussi ouvert par {}",
                who.join(", ")
            );
        }
    }
    Ok(target)
}

/// Retour arrière d'une configuration u-blox sauvegardée par `--apply-profile`. Codes de
/// sortie : 2 abandon, 4 refus ou silence, 5 valeurs relues différentes.
#[allow(clippy::too_many_arguments)]
fn restore_profile(
    config: &std::path::Path,
    file: &std::path::Path,
    device: Option<String>,
    tcp: Option<String>,
    baud: u32,
    persist: bool,
    yes: bool,
    force: bool,
) -> anyhow::Result<()> {
    let backup = station_core::ubxcfg::Backup::load(file)?;
    let target = receiver_target(config, &device, &tcp, force)?;
    eprintln!(
        "# retour arrière u-blox : {} valeurs sauvegardées le {} ({}), vers {target} ; {}",
        backup.values.len(),
        backup.at_utc,
        backup.device,
        if persist {
            "valeurs GRAVÉES"
        } else {
            "couche RAM seulement (couper l'alimentation revient à la configuration gravée)"
        }
    );
    let frames = station_core::ubxcfg::valset_frames(&backup.items(), persist);
    let rt = tokio::runtime::Runtime::new()?;
    let code = rt.block_on(async {
        if tcp.is_some() {
            let mut l = tokio::net::TcpStream::connect(&target).await?;
            restore_on(&mut l, &frames, yes).await
        } else {
            let mut l = station_core::apply::open_serial(&target, baud)?;
            restore_on(&mut l, &frames, yes).await
        }
    })?;
    if code != 0 {
        std::process::exit(code);
    }
    Ok(())
}

async fn restore_on<L>(link: &mut L, frames: &[Vec<u8>], yes: bool) -> anyhow::Result<i32>
where
    L: tokio::io::AsyncRead + tokio::io::AsyncWrite + Unpin,
{
    use station_core::apply::{apply, ApplyOptions, Command, Reply};
    use station_core::ubxcfg::{diff, render};
    let t = std::time::Duration::from_secs(3);
    let d = diff(link, frames, t).await?;
    eprintln!("# configuration en vigueur (VALGET) et valeurs sauvegardées :");
    eprint!("{}", render(&d));
    if d.changed == 0 {
        println!("le récepteur porte déjà les valeurs sauvegardées : rien à envoyer");
        return Ok(0);
    }
    if !yes {
        eprint!(
            "Taper oui pour renvoyer ces {} valeurs au récepteur : ",
            d.lines.len()
        );
        let mut r = String::new();
        std::io::stdin().read_line(&mut r)?;
        if r.trim() != "oui" {
            eprintln!("abandon : rien n'a été envoyé");
            return Ok(2);
        }
    }
    let cmds: Vec<Command> = frames.iter().cloned().map(Command::Ubx).collect();
    let o = ApplyOptions {
        verify_for: std::time::Duration::ZERO,
        ..ApplyOptions::default()
    };
    let report = apply(
        link,
        station_core::receivers::ReceiverModel::UbloxX20p,
        &cmds,
        &[],
        &o,
    )
    .await?;
    for s in &report.steps {
        match &s.reply {
            Reply::Ack => println!("  ✓ {:2}. VALSET accusé ({} ms)", s.index + 1, s.ms),
            Reply::Refused(t) => println!("  ✗ {:2}. VALSET refusé ({t})", s.index + 1),
            Reply::Timeout => println!("  ✗ {:2}. VALSET sans accusé", s.index + 1),
        }
    }
    if !report.completed {
        println!("retour arrière arrêté");
        return Ok(4);
    }
    let after = diff(link, frames, t).await?;
    if after.changed != 0 {
        eprint!("{}", render(&after));
        println!("valeurs relues différentes des valeurs sauvegardées");
        return Ok(5);
    }
    println!(
        "retour arrière fait : {} valeurs relues conformes",
        after.lines.len()
    );
    Ok(0)
}

/// Lot H : mise à jour du firmware d'un récepteur Septentrio (module `firmware`). Codes de
/// sortie : 6 rien n'a été envoyé, 7 fichier envoyé mais version non confirmée.
#[allow(clippy::too_many_arguments)]
fn upgrade_firmware(
    config: &std::path::Path,
    file: &std::path::Path,
    device: Option<String>,
    tcp: Option<String>,
    baud: u32,
    expect_version: Option<String>,
    yes: bool,
    force: bool,
) -> anyhow::Result<()> {
    use station_core::{firmware, firmware_unicore as unicore};
    let ext = file
        .extension()
        .and_then(|e| e.to_str())
        .map(str::to_ascii_lowercase)
        .unwrap_or_default();
    enum Pkg {
        Septentrio(firmware::SufFile),
        Unicore(unicore::PkgFile),
    }
    let pkg = match ext.as_str() {
        "suf" => Pkg::Septentrio(firmware::load_suf(file)?),
        "pkg" => Pkg::Unicore(unicore::load_pkg(file)?),
        _ => anyhow::bail!("fichier .suf (Septentrio) ou .pkg (Unicore) attendu"),
    };
    let (name, size, sha256, brand) = match &pkg {
        Pkg::Septentrio(s) => (s.name.clone(), s.size, s.sha256.clone(), "Septentrio"),
        Pkg::Unicore(p) => (p.name.clone(), p.size, p.sha256.clone(), "Unicore"),
    };
    let base = config
        .parent()
        .map(std::path::Path::to_path_buf)
        .unwrap_or_else(|| PathBuf::from("."));
    let target = receiver_target(config, &device, &tcp, force)?;
    eprintln!(
        "# firmware {brand} {name} ({size} octets, SHA-256 {}) vers {target}{} ; version attendue : {}",
        &sha256[..16],
        if tcp.is_some() {
            String::new()
        } else {
            format!(" ({baud} bauds)")
        },
        expect_version.as_deref().unwrap_or("(différente de l'actuelle)")
    );
    eprintln!("# le récepteur sera identifié d'abord, puis passé en mode mise à jour ; ne pas couper l'alimentation ; sa configuration peut être effacée : la relire ensuite");
    if !yes {
        eprint!("Taper oui pour envoyer ce fichier au récepteur : ");
        let mut r = String::new();
        std::io::stdin().read_line(&mut r)?;
        if r.trim() != "oui" {
            eprintln!("abandon : rien n'a été envoyé");
            std::process::exit(2);
        }
    }
    let rt = tokio::runtime::Runtime::new()?;
    // (réussite, octets envoyés, message)
    let outcome: (bool, u64, String) = match &pkg {
        Pkg::Septentrio(suf) => {
            let o = firmware::UpgradeOptions {
                expect_version: expect_version.clone(),
                login: station_core::rxlogin::RxLogin::load(&base)?,
                ..firmware::UpgradeOptions::default()
            };
            let report = rt.block_on(async {
                if tcp.is_some() {
                    let mut link = tokio::net::TcpStream::connect(&target).await?;
                    firmware::upgrade(&mut link, suf, &o).await
                } else {
                    let mut link = station_core::apply::open_serial(&target, baud)?;
                    firmware::upgrade(&mut link, suf, &o).await
                }
            })?;
            firmware::journal(&base, &target, &report);
            println!(
                "avant : {} {}",
                report.before.product.as_deref().unwrap_or("?"),
                report
                    .before
                    .firmware
                    .as_deref()
                    .unwrap_or("(version inconnue)")
            );
            if let Some(ms) = report.ready_ms {
                println!(
                    "mode mise à jour accepté en {ms} ms ; {} octets envoyés en {:.1} s",
                    report.bytes_sent,
                    report.send_ms as f64 / 1000.0
                );
            }
            if let Some(a) = &report.after {
                println!(
                    "après : {} {} (redémarrage en {:.0} s)",
                    a.product.as_deref().unwrap_or("?"),
                    a.firmware.as_deref().unwrap_or("(version inconnue)"),
                    report.restart_ms.unwrap_or(0) as f64 / 1000.0
                );
            }
            (report.ok, report.bytes_sent, report.message.clone())
        }
        Pkg::Unicore(p) => {
            let expect_build = match expect_version.as_deref() {
                None => None,
                Some(v) => {
                    let digits: String = match v.find("Build") {
                        Some(i) => v[i + 5..]
                            .chars()
                            .take_while(|c| c.is_ascii_digit())
                            .collect(),
                        None => v.chars().take_while(|c| c.is_ascii_digit()).collect(),
                    };
                    Some(digits.parse::<u64>().map_err(|_| {
                        anyhow::anyhow!(
                            "--expect-version : « R4.10Build20739 » ou « 20739 » attendu"
                        )
                    })?)
                }
            };
            let o = unicore::Options {
                expect_build,
                ..unicore::Options::default()
            };
            let report = rt.block_on(async {
                if tcp.is_some() {
                    let mut link = tokio::net::TcpStream::connect(&target).await?;
                    unicore::upgrade(&mut link, p, &o).await
                } else {
                    let mut link = station_core::apply::open_serial(&target, baud)?;
                    unicore::upgrade(&mut link, p, &o).await
                }
            })?;
            firmware::journal_value(
                &base,
                &serde_json::json!({
                    "at_utc": horodate::Horodate::now().to_rfc3339_secs(),
                    "device": target, "file": report.file, "size": report.size, "sha256": report.sha256,
                    "product": report.product,
                    "before": report.before.as_ref().map(|v| v.firmware.clone()),
                    "after": report.after.as_ref().map(|v| v.firmware.clone()),
                    "packets": report.packets, "resent": report.resent, "bytes_sent": report.bytes_sent,
                    "verified": report.verified, "ok": report.ok, "message": report.message,
                }),
            );
            if let Some(b) = &report.before {
                println!("avant : {} {}", b.model, b.firmware);
            }
            if let Some(ms) = report.menu_ms {
                println!(
                    "chargeur atteint en {ms} ms ; {} paquets ({} renvoyés), {} octets en {:.1} s ; écriture confirmée : {}",
                    report.packets,
                    report.resent,
                    report.bytes_sent,
                    report.send_ms as f64 / 1000.0,
                    if report.verified { "oui" } else { "non" }
                );
            }
            if let Some(a) = &report.after {
                println!("après : {} {}", a.model, a.firmware);
            }
            (report.ok, report.bytes_sent, report.message.clone())
        }
    };
    println!("{}", outcome.2);
    if outcome.0 {
        println!(
            "firmware mis à jour (journal : {})",
            base.join(firmware::JOURNAL_FILE).display()
        );
        return Ok(());
    }
    std::process::exit(if outcome.1 == 0 { 6 } else { 7 });
}

/// Doublures en TCP : `--simulate-septentrio|--simulate-unicore <adresse:port> <fichier> [avant après]`.
fn simulate_receiver(a: &[String]) -> anyhow::Result<()> {
    let rt = tokio::runtime::Runtime::new()?;
    if a[0] == "--simulate-ublox" {
        eprintln!(
            "doublure u-blox sur {} : configuration vide, VALGET/VALSET",
            a[1]
        );
        let sim = station_core::ubxcfg::Simulator {
            values: Default::default(),
            unknown: vec![],
        };
        return rt.block_on(sim.serve(&a[1]));
    }
    let expected = std::fs::read(&a[2])?;
    if a[0] == "--simulate-unicore" {
        let sim = station_core::firmware_unicore::Simulator {
            model: station_core::firmware_unicore::pkg_product(&expected)
                .unwrap_or_else(|| "UM980".into()),
            firmware: a
                .get(3)
                .cloned()
                .unwrap_or_else(|| "R4.10Build11833".into()),
            new_firmware: a
                .get(4)
                .cloned()
                .unwrap_or_else(|| "R4.10Build20739".into()),
            expected,
        };
        eprintln!(
            "doublure Unicore {} sur {} : paquet attendu de {} octets",
            sim.model,
            a[1],
            sim.expected.len()
        );
        return rt.block_on(sim.serve(&a[1]));
    }
    let sim = station_core::firmware::Simulator {
        product: "mosaic-X5".into(),
        firmware: a.get(3).cloned().unwrap_or_else(|| "4.14.10.1".into()),
        new_firmware: a.get(4).cloned().unwrap_or_else(|| "4.15.0".into()),
        expected,
        prompt: "USB1>".into(),
        restart: std::time::Duration::from_secs(3),
        login: None,
    };
    eprintln!(
        "doublure Septentrio sur {} : fichier attendu de {} octets",
        a[1],
        sim.expected.len()
    );
    rt.block_on(sim.serve(&a[1]))
}

/// Réglage de base d'un profil : position déclarée de la première chaîne, sinon levé automatique.
fn base_setup(
    config: &std::path::Path,
    port: Option<&str>,
    persist: bool,
) -> anyhow::Result<station_core::receivers::BaseSetup> {
    use station_core::receivers::{BaseSetup, RxPort};
    let port = port
        .map(RxPort::parse)
        .transpose()?
        .unwrap_or(RxPort::Uart2);
    let ecef = if config.exists() {
        Config::load(config)?
            .pipelines
            .first()
            .and_then(|p| p.station.as_ref())
            .and_then(|s| s.position_ecef())
    } else {
        None
    };
    Ok(BaseSetup {
        port,
        rate_hz: 1,
        msm: 7,
        systems: vec!['G', 'R', 'E', 'C'],
        ecef,
        survey_s: 300,
        position_every_s: 10,
        ephemeris_every_s: 10,
        persist,
    })
}

/// Réglage du Septentrio par RTKBase (`receiver_cfg/` à côté de `settings.conf`) portant une ligne
/// `login` : celui du firmware 4.15 d'abord. Lu sans être affiché.
fn rtkbase_septentrio_cfg(settings: &std::path::Path) -> Option<String> {
    let dir = settings.parent()?.join("receiver_cfg");
    let entries = std::fs::read_dir(&dir)
        .ok()?
        .take(129)
        .collect::<Result<Vec<_>, _>>()
        .ok()?;
    if entries.len() > 128 {
        return None;
    }
    let mut files: Vec<PathBuf> = entries
        .into_iter()
        .map(|e| e.path())
        .filter(|p| {
            let n = p
                .file_name()
                .and_then(|n| n.to_str())
                .unwrap_or("")
                .to_ascii_lowercase();
            n.starts_with("septentrio") && n.ends_with(".cfg")
        })
        .collect();
    // « …_4.15.cfg » avant le réglage ancien.
    files.sort_by_key(|p| std::cmp::Reverse(p.to_string_lossy().contains("4.15")));
    files.into_iter().find_map(|p| {
        let t = station_core::config_file::read_external(&p).ok()?;
        station_core::rxlogin::RxLogin::from_command_file(&t).map(|_| t)
    })
}

/// Jalon 5 : envoi d'un profil au récepteur, commande par commande avec accusés, après
/// confirmation. u-blox : aperçu différentiel (VALGET) avant la question ; `diff_only` s'arrête
/// là (`--diff-profile`, code 3 si des clés diffèrent). Codes de sortie : 4 refus ou silence
/// (envoi arrêté), 5 sortie RTCM incomplète.
#[allow(clippy::too_many_arguments)]
fn apply_profile(
    config: &std::path::Path,
    model: &str,
    port: Option<&str>,
    persist: bool,
    device: Option<String>,
    tcp: Option<String>,
    baud: u32,
    yes: bool,
    force: bool,
    diff_only: bool,
) -> anyhow::Result<()> {
    use station_core::apply::{apply, commands, expected_for, with_login, ApplyOptions, Reply};
    let model = station_core::receivers::ReceiverModel::parse(model)?;
    let setup = base_setup(config, port, persist)?;
    // Septentrio en firmware ≥ 4.15 : l'utilisateur enregistré se connecte d'abord.
    let login =
        station_core::rxlogin::RxLogin::load(config.parent().unwrap_or(std::path::Path::new(".")))?;
    let cmds = with_login(model, commands(model, &setup)?, login);
    let target = receiver_target(config, &device, &tcp, force)?;
    let rt = tokio::runtime::Runtime::new()?;
    // Liaison ouverte une fois : aperçu, puis envoi sur la même.
    enum Link {
        Serial(tokio_serial::SerialStream),
        Tcp(tokio::net::TcpStream),
    }
    let mut link = rt.block_on(async {
        anyhow::Ok(if tcp.is_some() {
            Link::Tcp(tokio::net::TcpStream::connect(&target).await?)
        } else {
            Link::Serial(station_core::apply::open_serial(&target, baud)?)
        })
    })?;
    // u-blox : ce qui changerait, clé par clé ; les valeurs en vigueur sont gardées pour un
    // retour arrière (`--restore-profile`), écrites seulement si l'envoi est confirmé.
    let mut backup: Option<station_core::ubxcfg::Backup> = None;
    if model.is_ublox() {
        let frames: Vec<Vec<u8>> = cmds
            .iter()
            .filter_map(|c| match c {
                station_core::apply::Command::Ubx(f) => Some(f.clone()),
                _ => None,
            })
            .collect();
        let d = rt.block_on(async {
            let t = std::time::Duration::from_secs(3);
            match &mut link {
                Link::Serial(l) => station_core::ubxcfg::diff(l, &frames, t).await,
                Link::Tcp(l) => station_core::ubxcfg::diff(l, &frames, t).await,
            }
        })?;
        eprintln!("# configuration en vigueur du récepteur (VALGET) et profil :");
        eprint!("{}", station_core::ubxcfg::render(&d));
        if diff_only {
            if d.changed > 0 {
                std::process::exit(3);
            }
            println!("le récepteur est déjà conforme au profil");
            return Ok(());
        }
        if d.changed == 0 && d.unknown.is_empty() && !persist {
            println!("le récepteur est déjà conforme au profil : rien à envoyer");
            return Ok(());
        }
        backup = Some(station_core::ubxcfg::Backup::from_diff(&d, &target));
    } else if diff_only {
        anyhow::bail!("--diff-profile : aperçu disponible pour u-blox seulement (Unicore et Septentrio : relire la configuration avec CONFIG ou lstConfigFile)");
    }
    eprintln!(
        "# profil {model:?} vers {target}{}, port du récepteur {:?}, {}, {}",
        if tcp.is_some() {
            String::new()
        } else {
            format!(" ({baud} bauds)")
        },
        setup.port,
        if setup.ecef.is_some() {
            "position déclarée"
        } else {
            "levé automatique de 300 s"
        },
        if persist {
            "configuration GRAVÉE à la fin"
        } else {
            "rien n'est gravé : couper l'alimentation défait l'essai"
        }
    );
    for (i, c) in cmds.iter().enumerate() {
        eprintln!("  {:2}. {}", i + 1, c.label());
    }
    eprintln!("# clés et commandes marquées « à confirmer » dans la documentation : premier essai en présence du propriétaire");
    if !yes {
        eprint!(
            "Taper oui pour envoyer ces {} commandes au récepteur : ",
            cmds.len()
        );
        let mut r = String::new();
        std::io::stdin().read_line(&mut r)?;
        if r.trim() != "oui" {
            eprintln!("abandon : rien n'a été envoyé");
            std::process::exit(2);
        }
    }
    if let Some(b) = &backup {
        let dir = config
            .parent()
            .map(std::path::Path::to_path_buf)
            .unwrap_or_else(|| PathBuf::from("."));
        let path = b.save(&dir)?;
        println!(
            "configuration en vigueur sauvegardée : {} (retour arrière : --restore-profile {})",
            path.display(),
            path.display()
        );
    }
    let expected = expected_for(model, &setup);
    let report = rt.block_on(async {
        let o = ApplyOptions::default();
        match &mut link {
            Link::Serial(l) => apply(l, model, &cmds, &expected, &o).await,
            Link::Tcp(l) => apply(l, model, &cmds, &expected, &o).await,
        }
    })?;
    for s in &report.steps {
        match &s.reply {
            Reply::Ack => println!("  ✓ {:2}. {} ({} ms)", s.index + 1, s.command, s.ms),
            Reply::Refused(t) => println!("  ✗ {:2}. {} : refusée ({t})", s.index + 1, s.command),
            Reply::Timeout => println!("  ✗ {:2}. {} : pas d'accusé", s.index + 1, s.command),
        }
    }
    if !report.completed {
        println!(
            "envoi arrêté : {} commande(s) non envoyée(s){}",
            cmds.len() - report.steps.len(),
            if persist {
                ""
            } else {
                " ; couper l'alimentation du récepteur rétablit sa configuration"
            }
        );
        std::process::exit(4);
    }
    if let Some(v) = &report.verification {
        let seen: Vec<String> = v.types.iter().map(|(t, n)| format!("{t}×{n}")).collect();
        println!(
            "sortie lue {:.0} s : {} trames RTCM 3 ({})",
            v.seconds,
            v.frames,
            seen.join(" ")
        );
        if model == station_core::receivers::ReceiverModel::UbloxRaw {
            println!(
                "données brutes : {} mesures RXM-RAWX, {} trames de navigation RXM-SFRBX{}",
                v.ubx_rawx,
                v.ubx_sfrbx,
                if v.ubx_sfrbx == 0 {
                    " (sans elles, pas d'éphémérides converties)"
                } else {
                    ""
                }
            );
            if !v.ok {
                println!("aucune mesure RXM-RAWX lue : sortie brute absente");
                std::process::exit(5);
            }
        }
        if !v.ok {
            println!("messages attendus absents : {:?}", v.missing);
            std::process::exit(5);
        }
    }
    println!("profil appliqué et vérifié");
    Ok(())
}

/// Commandes de mise en base d'un récepteur, affichées seulement (jalon 3 : jamais envoyées).
fn print_profile(
    config: &std::path::Path,
    model: &str,
    port: Option<&str>,
    persist: bool,
) -> anyhow::Result<()> {
    use station_core::receivers::{render, BaseSetup, ReceiverModel, RxPort};
    let model = ReceiverModel::parse(model)?;
    let port = port
        .map(RxPort::parse)
        .transpose()?
        .unwrap_or(RxPort::Uart2);
    let ecef = if config.exists() {
        Config::load(config)?
            .pipelines
            .first()
            .and_then(|p| p.station.as_ref())
            .and_then(|s| s.position_ecef())
    } else {
        None
    };
    let setup = BaseSetup {
        port,
        rate_hz: 1,
        msm: 7,
        systems: vec!['G', 'R', 'E', 'C'],
        ecef,
        survey_s: 300,
        position_every_s: 10,
        ephemeris_every_s: 10,
        persist,
    };
    eprintln!(
        "# profil {model:?} ({}, port {port:?}, {}) — affiché seulement, rien n'est envoyé au récepteur",
        if ecef.is_some() {
            "position déclarée"
        } else {
            "levé automatique de 300 s"
        },
        if persist {
            "configuration gravée"
        } else {
            "rien n'est gravé : couper l'alimentation défait l'essai"
        }
    );
    println!("{}", render(model, &setup)?);
    Ok(())
}

/// Reprise d'une base RTKBase (settings.conf) : écrit station.toml et secrets/, vérifie le tout.
/// Code de sortie 3 : point bloquant (récepteur pas encore en RTCM 3), rien n'est écrit.
#[allow(clippy::too_many_arguments)]
fn import_rtkbase(
    edition: Edition,
    config: &std::path::Path,
    settings: &std::path::Path,
    devices: &[String],
    enabled: Option<&str>,
    rtcm_ready: Option<&str>,
    replace: bool,
    force: bool,
) -> anyhow::Result<()> {
    use station_core::rtkbase::{import, parse_settings, Enabled, Options};
    use std::io::Write;
    let text = station_core::config_file::read_external(settings)
        .map_err(|e| anyhow::anyhow!("lecture de {} : {e}", settings.display()))?;
    let mut o = Options {
        enabled: enabled.map(Enabled::parse).transpose()?,
        master: edition == Edition::Master,
        receiver_cfg: rtkbase_septentrio_cfg(settings),
        ..Options::default()
    };
    for d in devices {
        // « /dev/… » : le récepteur principal ; « identité=/dev/… » : un autre.
        let (id, path) = match d.split_once('=') {
            Some((id, path)) if !d.starts_with('/') => (id.trim().to_string(), path.trim()),
            _ => ("main".to_string(), d.as_str()),
        };
        if o.devices.insert(id.clone(), path.to_string()).is_some() {
            anyhow::bail!("--device donné deux fois pour {id}");
        }
    }
    if let Some(list) = rtcm_ready {
        o.rtcm_ready = list
            .split(',')
            .map(str::trim)
            .filter(|x| !x.is_empty())
            .map(str::to_string)
            .collect();
    }
    let i = import(&parse_settings(&text), &o)?;
    for w in &i.warnings {
        eprintln!("attention : {w}");
    }
    for b in &i.blocking {
        eprintln!("BLOQUANT : {b}");
    }
    if !i.blocking.is_empty() && !force {
        eprintln!("rien n'a été écrit (--force pour écrire quand même)");
        std::process::exit(3);
    }
    // La configuration doit être valide avant d'écrire quoi que ce soit.
    Config::parse(&i.toml)?.validate(edition)?;
    if config.exists() {
        if !replace {
            anyhow::bail!(
                "{} existe déjà : --replace pour le remplacer (une copie .bak est gardée)",
                config.display()
            );
        }
        let bak = config.with_extension(format!("toml.{}.bak", std::process::id()));
        std::fs::copy(config, &bak)?;
        eprintln!("ancienne configuration gardée dans {}", bak.display());
    }
    let dir = config
        .parent()
        .map(std::path::Path::to_path_buf)
        .unwrap_or_else(|| PathBuf::from("."));
    let secrets = dir.join("secrets");
    std::fs::create_dir_all(&secrets)?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(&secrets, std::fs::Permissions::from_mode(0o700))?;
    }
    for (name, value) in &i.secrets {
        let p = secrets.join(name);
        let mut o = std::fs::OpenOptions::new();
        o.write(true).create(true).truncate(true);
        #[cfg(unix)]
        {
            use std::os::unix::fs::OpenOptionsExt;
            o.mode(0o600);
        }
        let mut f = o.open(&p)?;
        f.write_all(value.as_bytes())?;
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(&p, std::fs::Permissions::from_mode(0o600))?;
        }
    }
    std::fs::write(config, &i.toml)?;
    let c = Config::load(config)?;
    c.validate(edition)?;
    println!(
        "{} écrit : {} chaîne(s), {} sortie(s), {} mot(s) de passe dans {}",
        config.display(),
        c.pipelines.len(),
        c.pipelines.iter().map(|p| p.outputs.len()).sum::<usize>(),
        i.secrets.len(),
        secrets.display()
    );
    Ok(())
}

/// `--reset-password` : mot de passe oublié. On ne le retrouve pas (il est haché), on le
/// remplace : nouveau mot de passe demandé sans écho (vide : généré et affiché une seule fois),
/// tous les appareils déconnectés, action inscrite dans Diagnostics, service relancé.
fn reset_password_cli(config: &std::path::Path) -> anyhow::Result<()> {
    let cfg = station_core::config::Config::load(config)?;
    let base = config
        .parent()
        .map(std::path::Path::to_path_buf)
        .unwrap_or_else(|| PathBuf::from("."));
    let chosen = match station_core::uiauth::read_masked(
        "Nouveau mot de passe de la station (8 caractères au moins ; vide = généré) : ",
    )? {
        Some(p) => {
            let again =
                station_core::uiauth::read_masked("Encore une fois : ")?.unwrap_or_default();
            anyhow::ensure!(p == again, "les deux saisies diffèrent : rien n'a changé");
            Some(p)
        }
        None => None,
    };
    let shown = station_core::uiauth::reset_local(&cfg.api, &base, chosen.as_deref())?;
    match shown {
        Some(p) => {
            println!("nouveau mot de passe de la station : {p}");
            println!(
                "(affiché une seule fois : notez-le, puis changez-le dans Réglages › Station)"
            );
        }
        None => println!("mot de passe de la station remplacé"),
    }
    // Le service garde l'ancien en mémoire : il est relancé (s'il tourne sous systemd).
    let restarted = std::process::Command::new("systemctl")
        .args(["try-restart", "rtkc-station.service"])
        .status()
        .is_ok_and(|s| s.success());
    if restarted {
        println!("service relancé : tous les appareils sont déconnectés");
    } else {
        println!("relancer le service (sudo systemctl restart rtkc-station) : tous les appareils seront déconnectés");
    }
    Ok(())
}

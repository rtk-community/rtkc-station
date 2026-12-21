//! Copie à l'identique de station-core/src/rinex.rs, parties synchrones (essais, envoi rclone,
//! rapports d'état et boucle tokio retirés : tranche 2 ; chemins `crate::` adaptés, visibilité
//! seule changée).
#![allow(dead_code)]
//! RINEX natif (lot S3 de l'audit RTKBase) : la station écrit elle-même les observations et la
//! navigation en RINEX 3.04, 3.05 ou 4.02 à partir de son flux RTCM (MSM et éphémérides décodés par
//! `gnss-engine`), sans convbin ni RTKLIB. Fichiers horaires ou quotidiens au nom long IGS
//! (`MABA00FRA_R_20261105140000_01H_01S_MO.rnx`, `…_MN.rnx`), gzip, rangés par jour, purgés.

use std::collections::HashMap;
use std::path::{Path, PathBuf};

use bytes::Bytes;
use gnss_engine::eph::NavStore;
use gnss_engine::obs::EpochObs;
use gnss_engine::products::{
    rinex_obs_epoch, rinex_obs_header, write_rinex_nav_version, write_rinex_obs, RinexObsHeader,
    RinexVersion,
};
use gnss_engine::sat::Sys;
use gnss_engine::stream::Feeder;
use gnss_engine::time::Epoch;

use station_core::config::{RinexPeriod, StationRewrite};

#[derive(Clone)]
pub struct Settings {
    pub dir: PathBuf,
    pub version: f64,
    pub period: RinexPeriod,
    pub interval_s: f64,
    pub keep_days: u32,
    pub gzip: bool,
    /// Observations en Hatanaka (`…_MO.crx`).
    pub hatanaka: bool,
    /// Dépôt rclone (`"dépôt:chemin"`) où chaque fichier fermé est envoyé (`chemin/AAAAMMJJ/`).
    pub push: Option<String>,
    pub marker: String,
    pub station: Option<StationRewrite>,
}

/// Marqueur IGS à 9 caractères tiré d'un identifiant de chaîne (`base` → `BASE00FRA`).
pub fn marker_from(id: &str) -> String {
    let mut m: String = id
        .chars()
        .filter(|c| c.is_ascii_alphanumeric())
        .map(|c| c.to_ascii_uppercase())
        .take(4)
        .collect();
    while m.len() < 4 {
        m.push('X');
    }
    format!("{m}00FRA")
}

/// Nom du fichier d'observations d'une période (sans dossier ni `.gz`) : `…_MO.rnx`, ou
/// `…_MO.crx` en Hatanaka.
pub fn obs_file_name(cfg: &Settings, start_unix: i64) -> String {
    let (o, _) = file_names(&cfg.marker, start_unix, cfg.period, cfg.interval_s);
    if cfg.hatanaka {
        o.replace("_MO.rnx", "_MO.crx")
    } else {
        o
    }
}

/// Programme et date (UTC) de la ligne `CRINEX PROG / DATE`.
pub fn crx_stamp() -> (String, String) {
    (
        concat!("mp-station ", env!("CARGO_PKG_VERSION")).to_string(),
        horodate::Horodate::now().format("%d-%b-%y %H:%M").to_string(),
    )
}

/// Clé de période (début, en secondes Unix) d'une époque.
pub fn period_start(t: Epoch, period: RinexPeriod) -> i64 {
    let u = t.to_unix_utc().floor() as i64;
    match period {
        RinexPeriod::Hourly => u - u.rem_euclid(3600),
        RinexPeriod::Daily => u - u.rem_euclid(86_400),
    }
}

/// Noms de fichiers (observations, navigation) d'une période, sans dossier ni `.gz`.
pub fn file_names(
    marker: &str,
    start_unix: i64,
    period: RinexPeriod,
    interval_s: f64,
) -> (String, String) {
    let t = horodate::Horodate::from_timestamp(start_unix, 0).unwrap_or_default();
    let stamp = t.format("%Y%j%H%M").to_string();
    let per = match period {
        RinexPeriod::Hourly => "01H",
        RinexPeriod::Daily => "01D",
    };
    let step = if interval_s >= 1.0 {
        format!("{:02}S", interval_s.round() as u32)
    } else {
        "00U".into()
    };
    (
        format!("{marker}_R_{stamp}_{per}_{step}_MO.rnx"),
        format!("{marker}_R_{stamp}_{per}_MN.rnx"),
    )
}

/// Types d'observation (« C1C », « L1C »…) d'une époque, ajoutés à ceux déjà vus.
pub fn add_types(types: &mut HashMap<Sys, Vec<String>>, e: &EpochObs) {
    for so in &e.sats {
        let t = types.entry(so.sat.sys).or_default();
        for sg in &so.signals {
            let kinds = [
                ('C', sg.code.is_some()),
                ('L', sg.phase.is_some()),
                ('D', sg.doppler.is_some()),
                ('S', sg.cnr.is_some()),
            ];
            for (k, present) in kinds {
                if !present {
                    continue;
                }
                let name = format!("{k}{}{}", sg.sig.band, sg.sig.attr);
                if !t.contains(&name) {
                    t.push(name);
                }
            }
        }
    }
}

pub fn obs_types(epochs: &[EpochObs]) -> HashMap<Sys, Vec<String>> {
    let mut types: HashMap<Sys, Vec<String>> = HashMap::new();
    for e in epochs {
        add_types(&mut types, e);
    }
    for v in types.values_mut() {
        v.sort();
    }
    types
}

/// En-tête d'observations d'une sortie (antenne, récepteur, position de la chaîne).
pub fn header_for(
    cfg: &Settings,
    obs_types: HashMap<Sys, Vec<String>>,
    nav: &NavStore,
) -> RinexObsHeader {
    let st = cfg.station.as_ref();
    RinexObsHeader {
        version: cfg.version,
        marker: cfg.marker.clone(),
        receiver_type: st.and_then(|s| s.receiver.clone()).unwrap_or_default(),
        antenna_type: st.and_then(|s| s.antenna.clone()).unwrap_or_default(),
        antenna_serial: st
            .and_then(|s| s.antenna_serial.clone())
            .unwrap_or_default(),
        approx_xyz: st.and_then(|s| s.position_ecef()),
        antenna_delta_hen: [st.and_then(|s| s.antenna_height_m).unwrap_or(0.0), 0.0, 0.0],
        interval: (cfg.interval_s > 0.0).then_some(cfg.interval_s),
        obs_types,
        glo_channels: nav
            .sats()
            .into_iter()
            .filter_map(|s| nav.glo_channel(s).map(|c| (s, c)))
            .collect(),
        program: concat!("mp-station ", env!("CARGO_PKG_VERSION")).into(),
        agency: "Station de RTK Community".into(),
    }
}

pub fn day_of(start_unix: i64) -> String {
    horodate::Horodate::from_timestamp(start_unix, 0)
        .unwrap_or_default()
        .format("%Y%m%d")
        .to_string()
}

/// Tampon d'une période sur disque : le flux RTCM tel que reçu, fichier caché du dossier du jour.
/// La mémoire de la station reste constante quelle que soit la période (quotidien à 1 s :
/// ≈ 150 Mo de RTCM sur le disque, au lieu d'environ 1 Go d'époques en mémoire).
pub fn spool_path(cfg: &Settings, start_unix: i64) -> PathBuf {
    cfg.dir
        .join(day_of(start_unix))
        .join(format!(".spool-{start_unix}.rtcm"))
}

/// Époque retenue : sur la grille du pas, non vide, distincte de la précédente.
pub fn keep(cfg: &Settings, e: &EpochObs, last: Option<Epoch>) -> bool {
    if cfg.interval_s >= 1.0 {
        let (_, tow) = e.t.to_gps();
        let rem = tow.rem_euclid(cfg.interval_s);
        if rem > 0.05 && cfg.interval_s - rem > 0.05 {
            return false;
        }
    }
    !e.sats.is_empty() && last.is_none_or(|l| l.diff(e.t).abs() >= 1e-3)
}

/// Les deux passes gardent la même identité et la même longueur de tampon.
pub struct SpoolSnapshot {
    pub file: std::fs::File,
    pub len: u64,
}
impl SpoolSnapshot {
    pub fn open(path: &Path) -> std::io::Result<Self> {
        Self::from_file(crate::copie_archive_dir::read(path)?)
    }
    pub fn from_file(file: std::fs::File) -> std::io::Result<Self> {
        let len = file.metadata()?.len();
        Ok(Self { file, len })
    }
    pub fn reader(&self) -> std::io::Result<std::io::BufReader<std::io::Take<&std::fs::File>>> {
        use std::io::{Read, Seek};
        let mut file = &self.file;
        file.seek(std::io::SeekFrom::Start(0))?;
        Ok(std::io::BufReader::new(file.take(self.len)))
    }
}

/// Relit le tampon d'une période et passe chaque époque retenue de cette période à `f` ; rend
/// les éphémérides lues.
pub fn replay(
    cfg: &Settings,
    spool: &SpoolSnapshot,
    start_unix: i64,
    mut f: impl FnMut(&EpochObs) -> anyhow::Result<()>,
) -> anyhow::Result<(NavStore, ring::digest::Digest)> {
    use std::io::Read;
    let mut file = spool.reader()?;
    let mut digest = ring::digest::Context::new(&ring::digest::SHA256);
    let mut feeder = Feeder::replay();
    let mut identity_frames = gnss_codec::frame::Framer::new();
    let mut station_id = None;
    let half = match cfg.period {
        RinexPeriod::Hourly => 1800,
        RinexPeriod::Daily => 43_200,
    };
    let now = Epoch::from_unix_utc((start_unix + half) as f64);
    let mut last: Option<Epoch> = None;
    let mut buf = vec![0u8; 64 * 1024];
    let mut take = |e: EpochObs, last: &mut Option<Epoch>| -> anyhow::Result<()> {
        if period_start(e.t, cfg.period) == start_unix && keep(cfg, &e, *last) {
            *last = Some(e.t);
            f(&e)?;
        }
        Ok(())
    };
    loop {
        let n = file.read(&mut buf)?;
        if n == 0 {
            break;
        }
        digest.update(&buf[..n]);
        // Vérifier chaque fragment avant l'assembleur : son époque peut déjà avoir
        // fusionné des identifiants différents lorsqu'elle nous est rendue.
        identity_frames.push(&buf[..n]);
        while let Some(frame) = identity_frames.next_frame() {
            if let Some(header) = gnss_codec::msm::decode_msm_header(frame.payload()) {
                if let Some(expected) = station_id {
                    anyhow::ensure!(
                        header.station_id == expected,
                        "identifiants MSM différents dans la période RINEX : tampon conservé"
                    );
                } else {
                    station_id = Some(header.station_id);
                }
            }
        }
        for e in feeder.push(&buf[..n], now) {
            take(e, &mut last)?;
        }
    }
    if file.get_ref().limit() != 0 {
        anyhow::bail!("tampon tronque pendant lecture");
    }
    while let Some(e) = feeder.flush() {
        take(e, &mut last)?;
    }
    Ok((feeder.nav, digest.finish()))
}

pub fn emit_spool(
    cfg: &Settings,
    spool: &SpoolSnapshot,
    start: i64,
    header: &RinexObsHeader,
    first: Option<Epoch>,
    writer: &mut dyn std::io::Write,
    expected: &ring::digest::Digest,
) -> anyhow::Result<()> {
    writer.write_all(rinex_obs_header(header, first).as_bytes())?;
    let mut line = String::new();
    let (_, digest) = replay(cfg, spool, start, |epoch| {
        line.clear();
        rinex_obs_epoch(header, epoch, &mut line);
        writer.write_all(line.as_bytes())?;
        Ok(())
    })?;
    if digest.as_ref() != expected.as_ref() {
        anyhow::bail!("tampon modifie entre les deux passes");
    }
    Ok(())
}

#[derive(Debug)]
pub struct PublishedPeriod {
    pub bytes: u64,
    pub navigation: bool,
    #[cfg(target_os = "linux")]
    pub retained: Option<(std::fs::File, std::fs::File, std::ffi::OsString, u64)>,
}

/// Écrit les fichiers disponibles d'une période depuis son tampon, au fil de l'eau (deux lectures : types
/// d'observation et canaux, puis écriture) ; `live` : éphémérides connues de la tâche. Rend les
/// octets écrits (0 sans époque).
pub fn write_period_spool(
    cfg: &Settings,
    spool: &Path,
    start_unix: i64,
    live: &NavStore,
) -> anyhow::Result<u64> {
    let spool = SpoolSnapshot::open(spool)?;
    write_period_snapshot(cfg, &spool, start_unix, live).map(|result| result.bytes)
}

pub fn write_period_snapshot(
    cfg: &Settings,
    spool: &SpoolSnapshot,
    start_unix: i64,
    live: &NavStore,
) -> anyhow::Result<PublishedPeriod> {
    use std::io::Write;
    let mut types: HashMap<Sys, Vec<String>> = HashMap::new();
    let mut glo: HashMap<gnss_engine::sat::Sat, i8> = HashMap::new();
    let mut first: Option<Epoch> = None;
    let (mut nav, digest) = replay(cfg, spool, start_unix, |e| {
        first.get_or_insert(e.t);
        add_types(&mut types, e);
        for so in &e.sats {
            if let (Sys::Glonass, Some(k)) = (so.sat.sys, so.glo_channel) {
                glo.entry(so.sat).or_insert(k);
            }
        }
        Ok(())
    })?;
    if first.is_none() {
        return Ok(PublishedPeriod {
            bytes: 0,
            navigation: false,
            #[cfg(target_os = "linux")]
            retained: None,
        });
    }
    nav.merge(live);
    for v in types.values_mut() {
        v.sort();
    }
    let mut header = header_for(cfg, types, &nav);
    for (sat, k) in glo {
        header.glo_channels.entry(sat).or_insert(k);
    }
    let dir = cfg.dir.join(day_of(start_unix));
    let (_, nav_name) = file_names(&cfg.marker, start_unix, cfg.period, cfg.interval_s);
    let obs_name = obs_file_name(cfg, start_unix);
    let final_path = dir.join(if cfg.gzip {
        format!("{obs_name}.gz")
    } else {
        obs_name.clone()
    });
    let mut total = crate::copie_archive_dir::publish(&final_path, |file| {
        let mut buffered = std::io::BufWriter::new(file);
        let emit = |sink: &mut dyn Write| -> anyhow::Result<()> {
            if cfg.hatanaka {
                let (prog, date) = crx_stamp();
                let mut writer = gnss_engine::crinex::CrxWriter::new(sink, &prog, &date);
                emit_spool(cfg, spool, start_unix, &header, first, &mut writer, &digest)?;
                writer.finish()?;
            } else {
                emit_spool(cfg, spool, start_unix, &header, first, sink, &digest)?;
            }
            Ok(())
        };
        if cfg.gzip {
            let mut gzip =
                flate2::write::GzEncoder::new(&mut buffered, flate2::Compression::default());
            emit(&mut gzip)?;
            gzip.finish()?;
        } else {
            emit(&mut buffered)?;
        }
        buffered.flush()?;
        Ok(())
    })?;
    if !nav.is_empty() {
        let version = RinexVersion::from_f64(cfg.version);
        total += put(
            &dir.join(nav_name),
            &write_rinex_nav_version(&nav, version),
            cfg.gzip,
        )?;
    }
    Ok(PublishedPeriod {
        bytes: total,
        navigation: !nav.is_empty(),
        #[cfg(target_os = "linux")]
        retained: None,
    })
}

/// Écrit les deux fichiers d'une période ; rend les octets écrits.
pub fn write_period(
    cfg: &Settings,
    feeder: &Feeder,
    start_unix: i64,
    epochs: &[EpochObs],
) -> anyhow::Result<u64> {
    if let Some(first) = epochs.first() {
        anyhow::ensure!(
            epochs.iter().all(|e| e.station_id == first.station_id),
            "identifiants d'époque différents dans la période RINEX"
        );
    }
    let day = horodate::Horodate::from_timestamp(start_unix, 0)
        .unwrap_or_default()
        .format("%Y%m%d")
        .to_string();
    let dir = cfg.dir.join(day);
    let header = header_for(cfg, obs_types(epochs), &feeder.nav);
    let version = RinexVersion::from_f64(cfg.version);
    let (_, nav_name) = file_names(&cfg.marker, start_unix, cfg.period, cfg.interval_s);
    let obs_name = obs_file_name(cfg, start_unix);
    let mut text = write_rinex_obs(&header, epochs);
    if cfg.hatanaka {
        let (prog, date) = crx_stamp();
        text = gnss_engine::crinex::compress(&text, &prog, &date)?;
    }
    let mut total = 0;
    total += put(&dir.join(obs_name), &text, cfg.gzip)?;
    if !feeder.nav.is_empty() {
        total += put(
            &dir.join(nav_name),
            &write_rinex_nav_version(&feeder.nav, version),
            cfg.gzip,
        )?;
    }
    Ok(total)
}

/// Jour (`AAAAMMJJ`) et fichiers existants d'une période (observations, navigation), tels
/// qu'écrits par `write_period`.
pub fn period_files(cfg: &Settings, start_unix: i64) -> (String, Vec<PathBuf>) {
    let (day, files) = expected_period_files(cfg, start_unix);
    (day, files.into_iter().filter(|p| p.is_file()).collect())
}

/// L'envoi attend les deux produits : un fichier disparu est une erreur, pas un succès vide.
pub fn expected_period_files(cfg: &Settings, start_unix: i64) -> (String, Vec<PathBuf>) {
    let day = horodate::Horodate::from_timestamp(start_unix, 0)
        .unwrap_or_default()
        .format("%Y%m%d")
        .to_string();
    let (_, n) = file_names(&cfg.marker, start_unix, cfg.period, cfg.interval_s);
    let o = obs_file_name(cfg, start_unix);
    let files = [o, n]
        .into_iter()
        .map(|f| if cfg.gzip { format!("{f}.gz") } else { f })
        .map(|f| cfg.dir.join(&day).join(f))
        .collect();
    (day, files)
}

pub fn published_period_files(cfg: &Settings, start: i64, navigation: bool) -> (String, Vec<PathBuf>) {
    let (day, mut files) = expected_period_files(cfg, start);
    if !navigation {
        files.truncate(1);
    }
    (day, files)
}

/// Journal des envois (une ligne JSON par fichier, sans identifiant : le dépôt est un nom rclone).
pub const PUSH_JOURNAL: &str = "push.jsonl";

pub fn append_push_journal(dir: &Path, line: &serde_json::Value) -> std::io::Result<()> {
    use std::io::Write;
    // Sérialise le contrôle de taille et l'ajout entre sorties de cette Station.
    static LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
    const MAX_BYTES: u64 = 8 * 1024 * 1024;
    const MAX_LINE: usize = 16 * 1024;
    let _guard = LOCK
        .lock()
        .map_err(|_| std::io::Error::other("journal indisponible"))?;
    let mut bytes = serde_json::to_vec(line)?;
    bytes.push(b'\n');
    if bytes.len() > MAX_LINE {
        return Err(std::io::Error::other("ligne du journal trop volumineuse"));
    }
    let mut journal = crate::copie_archive_dir::append(&dir.join(PUSH_JOURNAL))?;
    if journal.metadata()?.len().saturating_add(bytes.len() as u64) > MAX_BYTES {
        return Err(std::io::Error::other(
            "journal plein (8 Mio), archivage requis",
        ));
    }
    journal.write_all(&bytes)?;
    journal.flush()
}

pub fn put(path: &Path, text: &str, gzip: bool) -> anyhow::Result<u64> {
    use std::io::Write;
    let bytes: Vec<u8> = if gzip {
        let mut e = flate2::write::GzEncoder::new(Vec::new(), flate2::Compression::default());
        e.write_all(text.as_bytes())?;
        e.finish()?
    } else {
        text.as_bytes().to_vec()
    };
    let final_path = if gzip {
        let mut p = path.as_os_str().to_owned();
        p.push(".gz");
        PathBuf::from(p)
    } else {
        path.to_path_buf()
    };
    crate::copie_archive_dir::publish(&final_path, |file| {
        file.write_all(&bytes)?;
        Ok(())
    })
}

#[cfg(target_os = "linux")]
pub struct RecoveryCandidate {
    pub directory: std::sync::Arc<std::fs::File>,
    pub name: std::ffi::OsString,
    pub start: i64,
}

#[cfg(target_os = "linux")]
pub fn recovery_start(name: &str, day: &str, now: i64, period: RinexPeriod) -> Option<i64> {
    let value = name.strip_prefix(".spool-")?.strip_suffix(".rtcm")?;
    if value.is_empty() || value.len() > 19 || !value.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    let start = value.parse::<i64>().ok()?;
    let step = match period {
        RinexPeriod::Hourly => 3600,
        RinexPeriod::Daily => 86_400,
    };
    if start >= now || start.rem_euclid(step) != 0 || name != format!(".spool-{start}.rtcm") {
        return None;
    }
    let time = horodate::Horodate::from_timestamp(start, 0)?;
    (time.format("%Y%m%d").to_string() == day).then_some(start)
}

#[cfg(target_os = "linux")]
pub fn recovery_inventory_after(
    cfg: &Settings,
    now: i64,
    entries: usize,
    candidates: usize,
    after: i64,
) -> anyhow::Result<(Vec<RecoveryCandidate>, bool)> {
    let root = match crate::copie_archive_dir::open(&cfg.dir) {
        Ok(root) => root,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok((Vec::new(), false)),
        Err(e) => return Err(e.into()),
    };
    let mut result = std::collections::BTreeMap::new();
    let mut partial = false;
    let mut examined = 0;
    for day in std::fs::read_dir(crate::copie_archive_dir::anchor(&root))? {
        if examined == entries {
            return Ok((result.into_values().collect(), true));
        }
        examined += 1;
        let day = day?;
        let name = day.file_name();
        let Some(text) = name.to_str() else {
            continue;
        };
        if text.len() != 8
            || !text.bytes().all(|b| b.is_ascii_digit())
            || !day.file_type()?.is_dir()
        {
            continue;
        }
        let directory = std::sync::Arc::new(crate::copie_archive_dir::child(&root, &name)?);
        for file in std::fs::read_dir(crate::copie_archive_dir::anchor(&directory))? {
            if examined == entries {
                return Ok((result.into_values().collect(), true));
            }
            examined += 1;
            let file = file?;
            if !file.file_type()?.is_file() {
                continue;
            }
            let name = file.file_name();
            let Some(start) = name
                .to_str()
                .and_then(|s| recovery_start(s, text, now, cfg.period))
            else {
                continue;
            };
            if start <= after {
                continue;
            }
            result.insert(
                start,
                RecoveryCandidate {
                    directory: directory.clone(),
                    name,
                    start,
                },
            );
            if result.len() > candidates {
                result.pop_last();
                partial = true;
            }
        }
    }
    Ok((result.into_values().collect(), partial))
}

#[cfg(target_os = "linux")]
pub fn publish_closed(
    cfg: &Settings,
    snapshot: &SpoolSnapshot,
    directory: &std::fs::File,
    name: &std::ffi::OsStr,
    start: i64,
    nav: &NavStore,
) -> anyhow::Result<PublishedPeriod> {
    use std::os::unix::fs::MetadataExt;
    let original = snapshot.file.metadata()?;
    let path = crate::copie_archive_dir::anchor(directory).join(name);
    let verify = || -> anyhow::Result<()> {
        let current = std::fs::symlink_metadata(&path)?;
        if !current.is_file()
            || current.dev() != original.dev()
            || current.ino() != original.ino()
            || current.len() != snapshot.len
        {
            anyhow::bail!("tampon change, publication ou nettoyage refuse");
        }
        Ok(())
    };
    verify()?;
    let mut bytes = write_period_snapshot(cfg, snapshot, start, nav)?;
    if bytes.bytes == 0 {
        anyhow::bail!("tampon sans observations conserve pour examen");
    }
    verify()?;
    if cfg.push.is_some() {
        // Durable retry queue: keep the closed spool until delivery succeeds.
        bytes.retained = Some((
            snapshot.file.try_clone()?,
            directory.try_clone()?,
            name.to_owned(),
            snapshot.len,
        ));
    } else {
        std::fs::remove_file(path)?;
        directory.sync_all()?;
    }
    Ok(bytes)
}

#[cfg(target_os = "linux")]
pub fn recover_one(cfg: &Settings, candidate: RecoveryCandidate) -> anyhow::Result<PublishedPeriod> {
    let file = crate::copie_archive_dir::read_child(&candidate.directory, &candidate.name)?;
    let snapshot = SpoolSnapshot::from_file(file)?;
    publish_closed(
        cfg,
        &snapshot,
        &candidate.directory,
        &candidate.name,
        candidate.start,
        &NavStore::new(),
    )
}

/// Ouvre (en ajout) le tampon d'une période et y écrit les trames données.
pub fn open_spool(
    cfg: &Settings,
    start: i64,
    frames: &[Bytes],
) -> std::io::Result<std::io::BufWriter<std::fs::File>> {
    use std::io::Write;
    let p = spool_path(cfg, start);
    let f = crate::copie_archive_dir::append_read(&p)?;
    let mut w = std::io::BufWriter::new(f);
    for b in frames {
        w.write_all(b)?;
    }
    Ok(w)
}

pub fn finish_spool<W: std::io::Write>(
    writer: std::io::BufWriter<W>,
    healthy: bool,
) -> std::io::Result<W> {
    let inner = writer.into_inner().map_err(|error| error.into_error())?;
    if !healthy {
        return Err(std::io::Error::other(
            "tampon ayant subi une erreur d'ecriture conserve",
        ));
    }
    Ok(inner)
}

/// Fenêtre d'amorçage : un flux sans époque ne doit pas remplir la mémoire.
pub struct EpochFrames {
    pub frames: Vec<Bytes>,
    pub bytes: usize,
    pub valid: bool,
    max_bytes: usize,
    max_frames: usize,
}
impl EpochFrames {
    pub fn new(max_bytes: usize, max_frames: usize) -> Self {
        Self {
            frames: Vec::new(),
            bytes: 0,
            valid: true,
            max_bytes,
            max_frames,
        }
    }
    /// Vrai au premier dépassement ; la fenêtre reste refusée jusqu'à la frontière suivante.
    pub fn push(&mut self, frame: Bytes) -> bool {
        if !self.valid {
            return false;
        }
        if self.frames.len() >= self.max_frames
            || frame.len() > self.max_bytes.saturating_sub(self.bytes)
        {
            self.frames.clear();
            self.bytes = 0;
            self.valid = false;
            return true;
        }
        self.bytes += frame.len();
        self.frames.push(frame);
        false
    }
    pub fn rotate(&mut self) -> Option<Vec<Bytes>> {
        let valid = self.valid;
        self.valid = true;
        self.bytes = 0;
        let frames = std::mem::take(&mut self.frames);
        valid.then_some(frames)
    }
}


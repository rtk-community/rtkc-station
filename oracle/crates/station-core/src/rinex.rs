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
use tokio::sync::broadcast;
use tokio::sync::broadcast::error::RecvError;

use crate::config::{RinexPeriod, StationRewrite};
use crate::output::with;
use crate::state::PipelineHandle;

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
fn crx_stamp() -> (String, String) {
    (
        concat!("mp-station ", env!("CARGO_PKG_VERSION")).to_string(),
        horodate::Horodate::now().format("%d-%b-%y %H:%M"),
    )
}

/// Clé de période (début, en secondes Unix) d'une époque.
fn period_start(t: Epoch, period: RinexPeriod) -> i64 {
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
    let stamp = t.format("%Y%j%H%M");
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
fn add_types(types: &mut HashMap<Sys, Vec<String>>, e: &EpochObs) {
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

fn obs_types(epochs: &[EpochObs]) -> HashMap<Sys, Vec<String>> {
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
fn header_for(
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

fn day_of(start_unix: i64) -> String {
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
fn keep(cfg: &Settings, e: &EpochObs, last: Option<Epoch>) -> bool {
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
struct SpoolSnapshot {
    file: std::fs::File,
    len: u64,
}
impl SpoolSnapshot {
    fn open(path: &Path) -> std::io::Result<Self> {
        Self::from_file(crate::archive_dir::read(path)?)
    }
    fn from_file(file: std::fs::File) -> std::io::Result<Self> {
        let len = file.metadata()?.len();
        Ok(Self { file, len })
    }
    fn reader(&self) -> std::io::Result<std::io::BufReader<std::io::Take<&std::fs::File>>> {
        use std::io::{Read, Seek};
        let mut file = &self.file;
        file.seek(std::io::SeekFrom::Start(0))?;
        Ok(std::io::BufReader::new(file.take(self.len)))
    }
}

/// Relit le tampon d'une période et passe chaque époque retenue de cette période à `f` ; rend
/// les éphémérides lues.
fn replay(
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

fn emit_spool(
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
struct PublishedPeriod {
    bytes: u64,
    navigation: bool,
    #[cfg(target_os = "linux")]
    retained: Option<(std::fs::File, std::fs::File, std::ffi::OsString, u64)>,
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

fn write_period_snapshot(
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
    let mut total = crate::archive_dir::publish(&final_path, |file| {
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
fn expected_period_files(cfg: &Settings, start_unix: i64) -> (String, Vec<PathBuf>) {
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

fn published_period_files(cfg: &Settings, start: i64, navigation: bool) -> (String, Vec<PathBuf>) {
    let (day, mut files) = expected_period_files(cfg, start);
    if !navigation {
        files.truncate(1);
    }
    (day, files)
}

/// Journal des envois (une ligne JSON par fichier, sans identifiant : le dépôt est un nom rclone).
pub const PUSH_JOURNAL: &str = "push.jsonl";

/// Envoie les fichiers d'une période fermée vers `remote/<jour>/` par rclone (`copyto`, un par
/// un) ; rend les erreurs (les autres fichiers sont partis). `bin` : `rclone` ou sa doublure.
pub async fn push_files(
    bin: &str,
    remote: &str,
    day: &str,
    files: &[PathBuf],
    journal_dir: &Path,
) -> Vec<String> {
    if crate::backup::check_remote(remote).is_err()
        || day.len() != 8
        || !day.bytes().all(|c| c.is_ascii_digit())
        || horodate::parse_date(day, "%Y%m%d").is_err()
    {
        return vec!["destination ou jour d'envoi invalide".into()];
    }
    let base = remote.trim_end_matches('/');
    let mut errs = Vec::new();
    for f in files {
        let name = f.file_name().and_then(|n| n.to_str()).unwrap_or("fichier");
        let target = if base.ends_with(':') {
            format!("{base}{day}/{name}")
        } else {
            format!("{base}/{day}/{name}")
        };
        let r = push_open_file(bin, f, &target).await;
        let line = serde_json::json!({
            "at_utc": horodate::Horodate::now().to_rfc3339_secs(),
            "file": name, "to": target, "ok": r.is_ok(),
            "error": r.as_ref().err().map(|e| format!("{e:#}")),
        });
        if let Err(error) = append_push_journal(journal_dir, &line) {
            errs.push(format!("{name} : journal d'envoi indisponible : {error}"));
        }
        match r {
            Ok(_) => tracing::info!("[rinex] envoyé {name} → {target}"),
            Err(e) => {
                tracing::warn!("[rinex] envoi de {name} vers {target} : {e:#}");
                errs.push(format!("{name} : {e:#}"));
            }
        }
    }
    errs
}

/// Le processus fils lit le descripteur retenu, pas un chemin sélectionné plus tôt.
#[cfg(target_os = "linux")]
async fn push_open_file(bin: &str, path: &Path, target: &str) -> anyhow::Result<String> {
    use std::os::fd::AsRawFd;
    let owned = path.to_path_buf();
    let file = tokio::task::spawn_blocking(move || crate::archive_dir::read(&owned)).await??;
    let source = format!("/proc/{}/fd/{}", std::process::id(), file.as_raw_fd());
    let result =
        crate::backup::rclone_with(bin, &["copyto", &source, target, "--copy-links"]).await;
    drop(file);
    result
}

#[cfg(not(target_os = "linux"))]
async fn push_open_file(_bin: &str, _path: &Path, _target: &str) -> anyhow::Result<String> {
    anyhow::bail!("envoi RINEX par descripteur pris en charge sous Linux uniquement")
}

fn append_push_journal(dir: &Path, line: &serde_json::Value) -> std::io::Result<()> {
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
    let mut journal = crate::archive_dir::append(&dir.join(PUSH_JOURNAL))?;
    if journal.metadata()?.len().saturating_add(bytes.len() as u64) > MAX_BYTES {
        return Err(std::io::Error::other(
            "journal plein (8 Mio), archivage requis",
        ));
    }
    journal.write_all(&bytes)?;
    journal.flush()
}

fn put(path: &Path, text: &str, gzip: bool) -> anyhow::Result<u64> {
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
    crate::archive_dir::publish(&final_path, |file| {
        file.write_all(&bytes)?;
        Ok(())
    })
}

/// État de l'écriture d'une sortie après une écriture de fichier.
fn apply_report(output: &mut crate::state::OutputStatus, result: anyhow::Result<u64>) {
    match result {
        Ok(bytes) => {
            if bytes > 0 {
                output.bytes_sent = bytes;
            }
            output.state = "writing";
            output.last_error = None;
        }
        Err(error) => {
            output.state = "error";
            output.last_error = Some(format!("RINEX : {error:#}"));
        }
    }
}
fn report(st: &PipelineHandle, idx: usize, result: anyhow::Result<u64>) {
    with(st, idx, |output| apply_report(output, result));
}
fn apply_background_report(
    output: &mut crate::state::OutputStatus,
    result: anyhow::Result<u64>,
    revision: &std::sync::atomic::AtomicU64,
    ticket: u64,
) {
    if result.is_err() || revision.load(std::sync::atomic::Ordering::SeqCst) == ticket {
        apply_report(output, result);
    }
}
fn report_background(
    st: &PipelineHandle,
    idx: usize,
    result: anyhow::Result<u64>,
    revision: &std::sync::atomic::AtomicU64,
    ticket: u64,
) {
    with(st, idx, |output| {
        apply_background_report(output, result, revision, ticket)
    });
}

/// Écrit les fichiers d'une période depuis son tampon, hors de la boucle asynchrone.
async fn write_bg(cfg: Settings, spool: PathBuf, start: i64, nav: NavStore) -> anyhow::Result<u64> {
    tokio::task::spawn_blocking(move || write_period_spool(&cfg, &spool, start, &nav)).await?
}

#[cfg(target_os = "linux")]
struct RecoveryCandidate {
    directory: std::sync::Arc<std::fs::File>,
    name: std::ffi::OsString,
    start: i64,
}

#[cfg(target_os = "linux")]
fn recovery_start(name: &str, day: &str, now: i64, period: RinexPeriod) -> Option<i64> {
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
    (time.format("%Y%m%d") == day).then_some(start)
}

#[cfg(all(test, target_os = "linux"))]
fn recovery_inventory(
    cfg: &Settings,
    now: i64,
    entries: usize,
    candidates: usize,
) -> anyhow::Result<(Vec<RecoveryCandidate>, bool)> {
    recovery_inventory_after(cfg, now, entries, candidates, -1)
}

#[cfg(target_os = "linux")]
fn recovery_inventory_after(
    cfg: &Settings,
    now: i64,
    entries: usize,
    candidates: usize,
    after: i64,
) -> anyhow::Result<(Vec<RecoveryCandidate>, bool)> {
    let root = match crate::archive_dir::open(&cfg.dir) {
        Ok(root) => root,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok((Vec::new(), false)),
        Err(e) => return Err(e.into()),
    };
    let mut result = std::collections::BTreeMap::new();
    let mut partial = false;
    let mut examined = 0;
    for day in std::fs::read_dir(crate::archive_dir::anchor(&root))? {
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
        let directory = std::sync::Arc::new(crate::archive_dir::child(&root, &name)?);
        for file in std::fs::read_dir(crate::archive_dir::anchor(&directory))? {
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
fn publish_closed(
    cfg: &Settings,
    snapshot: &SpoolSnapshot,
    directory: &std::fs::File,
    name: &std::ffi::OsStr,
    start: i64,
    nav: &NavStore,
) -> anyhow::Result<PublishedPeriod> {
    use std::os::unix::fs::MetadataExt;
    let original = snapshot.file.metadata()?;
    let path = crate::archive_dir::anchor(directory).join(name);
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
fn recover_one(cfg: &Settings, candidate: RecoveryCandidate) -> anyhow::Result<PublishedPeriod> {
    let file = crate::archive_dir::read_child(&candidate.directory, &candidate.name)?;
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

async fn write_closed_bg(
    cfg: Settings,
    file: std::fs::File,
    start: i64,
    nav: NavStore,
) -> anyhow::Result<PublishedPeriod> {
    tokio::task::spawn_blocking(move || {
        #[cfg(target_os = "linux")]
        {
            let directory = crate::archive_dir::open(&cfg.dir.join(day_of(start)))?;
            let name = format!(".spool-{start}.rtcm");
            let snapshot = SpoolSnapshot::from_file(file)?;
            publish_closed(
                &cfg,
                &snapshot,
                &directory,
                std::ffi::OsStr::new(&name),
                start,
                &nav,
            )
        }
        #[cfg(not(target_os = "linux"))]
        {
            let _ = (cfg, file, start, nav);
            anyhow::bail!("cloture protegee du tampon reservee a Linux")
        }
    })
    .await?
}

/// Failure leaves the closed spool on disk for the next bounded recovery pass.
async fn deliver_closed(
    cfg: &Settings,
    start: i64,
    result: PublishedPeriod,
) -> anyhow::Result<u64> {
    let bin = std::env::var("STATION_RCLONE").unwrap_or_else(|_| "rclone".into());
    deliver_closed_with(cfg, start, result, &bin).await
}

async fn deliver_closed_with(
    cfg: &Settings,
    start: i64,
    result: PublishedPeriod,
    bin: &str,
) -> anyhow::Result<u64> {
    if let Some(remote) = &cfg.push {
        let (day, files) = published_period_files(cfg, start, result.navigation);
        let errors = push_files(bin, remote, &day, &files, &cfg.dir).await;
        anyhow::ensure!(errors.is_empty(), "envoi : {}", errors.join(" ; "));
    }
    #[cfg(target_os = "linux")]
    if let Some((file, directory, name, len)) = result.retained {
        use std::os::unix::fs::MetadataExt;
        let path = crate::archive_dir::anchor(&directory).join(name);
        let held = file.metadata()?;
        let current = std::fs::symlink_metadata(&path)?;
        anyhow::ensure!(
            current.is_file()
                && current.dev() == held.dev()
                && current.ino() == held.ino()
                && current.len() == len
                && held.len() == len,
            "tampon changé pendant l'envoi, conservé"
        );
        std::fs::remove_file(path)?;
        directory.sync_all()?;
    }
    Ok(result.bytes)
}

/// Reprise bornée des périodes passées ; aucune lecture de dossier dans la boucle async.
async fn recover(
    cfg: &Settings,
    now_period: i64,
    idx: usize,
    st: &PipelineHandle,
    cursor: &std::sync::atomic::AtomicI64,
) -> bool {
    #[cfg(target_os = "linux")]
    {
        let copy = cfg.clone();
        let after = cursor.load(std::sync::atomic::Ordering::SeqCst);
        let inventory = tokio::task::spawn_blocking(move || {
            recovery_inventory_after(&copy, now_period, 16_384, 32, after)
        })
        .await;
        let (candidates, partial) = match inventory {
            Ok(Ok(result)) => result,
            Ok(Err(error)) => {
                report(st, idx, Err(error));
                return false;
            }
            Err(error) => {
                report(st, idx, Err(error.into()));
                return false;
            }
        };
        if partial {
            tracing::warn!("[rinex] inventaire de reprise partiel : budget atteint");
            report(
                st,
                idx,
                Err(anyhow::anyhow!(
                    "inventaire de reprise partiel : budget atteint"
                )),
            );
        }
        // Advance even on failed delivery. Wrap only after the ordered tail is exhausted.
        cursor.store(
            candidates.last().map_or(-1, |c| c.start),
            std::sync::atomic::Ordering::SeqCst,
        );
        let mut successful = !partial;
        for candidate in candidates {
            let copy = cfg.clone();
            let start = candidate.start;
            let result = tokio::task::spawn_blocking(move || recover_one(&copy, candidate)).await;
            let result = match result {
                Ok(Ok(publication)) => deliver_closed(cfg, start, publication).await,
                Ok(Err(e)) => Err(e),
                Err(e) => Err(e.into()),
            };
            successful &= result.is_ok();
            if successful || result.is_err() {
                report(st, idx, result);
            }
        }
        successful
    }
    #[cfg(not(target_os = "linux"))]
    {
        let _ = (cfg, now_period, idx, st, cursor);
        tracing::warn!("[rinex] reprise automatique reservee a Linux");
        false
    }
}

/// Ouvre (en ajout) le tampon d'une période et y écrit les trames données.
fn open_spool(
    cfg: &Settings,
    start: i64,
    frames: &[Bytes],
) -> std::io::Result<std::io::BufWriter<std::fs::File>> {
    use std::io::Write;
    let p = spool_path(cfg, start);
    let f = crate::archive_dir::append_read(&p)?;
    let mut w = std::io::BufWriter::new(f);
    for b in frames {
        w.write_all(b)?;
    }
    Ok(w)
}

fn finish_spool<W: std::io::Write>(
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
struct EpochFrames {
    frames: Vec<Bytes>,
    bytes: usize,
    valid: bool,
    max_bytes: usize,
    max_frames: usize,
}
impl EpochFrames {
    fn new(max_bytes: usize, max_frames: usize) -> Self {
        Self {
            frames: Vec::new(),
            bytes: 0,
            valid: true,
            max_bytes,
            max_frames,
        }
    }
    /// Vrai au premier dépassement ; la fenêtre reste refusée jusqu'à la frontière suivante.
    fn push(&mut self, frame: Bytes) -> bool {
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
    fn rotate(&mut self) -> Option<Vec<Bytes>> {
        let valid = self.valid;
        self.valid = true;
        self.bytes = 0;
        let frames = std::mem::take(&mut self.frames);
        valid.then_some(frames)
    }
}

/// Un seul traitement de publication/envoi par sortie ; pas de file de tâches implicite.
fn start_writer(
    slot: &mut Option<tokio::task::JoinHandle<()>>,
    task: impl std::future::Future<Output = ()> + Send + 'static,
) -> bool {
    if slot.as_ref().is_some_and(|running| !running.is_finished()) {
        return false;
    }
    *slot = Some(tokio::spawn(task));
    true
}

/// Tâche de sortie : le flux de la période en cours est **gardé sur disque** tel que reçu (tampon
/// caché du dossier du jour), jamais en mémoire ; le fichier RINEX de la période est réécrit
/// depuis ce tampon toutes les `flush_s` secondes (60 s en horaire : le fichier de l'heure en
/// cours est lisible tout de suite ; 1 h en quotidien), au fil de l'eau, puis une dernière fois au
/// changement de période et à la fermeture du flux. Après un arrêt brutal, les tampons encore
/// présents sont repris selon les contrôles et budgets ; les octets non écrits ne sont pas garantis.
pub async fn run(idx: usize, cfg: Settings, tx: broadcast::Sender<Bytes>, st: PipelineHandle) {
    use std::io::Write;
    let mut rx = tx.subscribe();
    // Fin du flux quand la chaîne s'arrête (ses émetteurs fermés) : dernière écriture.
    drop(tx);
    // Décodeur de la tâche : période en cours, éphémérides (ajoutées au fichier de navigation).
    let mut feeder = Feeder::new();
    let mut current: Option<i64> = None;
    let mut spool: Option<std::io::BufWriter<std::fs::File>> = None;
    let mut busy: Option<tokio::task::JoinHandle<()>> = None;
    let mut spool_failed = false;
    let revision = std::sync::Arc::new(std::sync::atomic::AtomicU64::new(0));
    let mut last: Option<Epoch> = None;
    // Trames de l'époque en cours de réception et de la précédente (une époque est rendue par le
    // décodeur à la première trame de la suivante) : elles ouvrent le tampon d'une période.
    let mut cur = EpochFrames::new(1024 * 1024, 4096);
    let mut prev: Vec<Bytes> = Vec::new();
    let mut prev_valid = true;
    let mut last_purge = String::new();
    let flush_s = match cfg.period {
        RinexPeriod::Hourly => 60,
        RinexPeriod::Daily => 3600,
    };
    let now_period = period_start(
        Epoch::from_unix_utc(horodate::Horodate::now().timestamp() as f64),
        cfg.period,
    );
    let recovery_cursor = std::sync::Arc::new(std::sync::atomic::AtomicI64::new(-1));
    recover(&cfg, now_period, idx, &st, &recovery_cursor).await;
    let mut tick = tokio::time::interval(std::time::Duration::from_secs(flush_s));
    tick.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
    tick.tick().await;
    with(&st, idx, |o| o.state = "writing");
    loop {
        let b = tokio::select! {
            r = rx.recv() => match r {
                Ok(b) => b,
                Err(RecvError::Lagged(n)) => {
                    with(&st, idx, |o| o.lagged_frames += n);
                    continue;
                }
                Err(RecvError::Closed) => break,
            },
            _ = tick.tick() => {
                if let (Some(c), Some(w)) = (current, spool.as_mut()) {
                    if spool_failed { continue; }
                    if let Err(error) = w.flush() {
                        spool_failed = true;
                        revision.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
                        report(&st, idx, Err(error.into()));
                        continue;
                    }
                    if busy.as_ref().is_none_or(|h| h.is_finished()) {
                        let (cfg2, st2, nav) = (cfg.clone(), st.clone(), feeder.nav.clone());
                        let ticket = revision.load(std::sync::atomic::Ordering::SeqCst);
                        let report_revision = revision.clone();
                        let recovery_cursor = recovery_cursor.clone();
                        busy = Some(tokio::spawn(async move {
                            let recovered = recover(&cfg2, c, idx, &st2, &recovery_cursor).await;
                            let r = write_bg(cfg2.clone(), spool_path(&cfg2, c), c, nav).await;
                            if recovered || r.is_err() {
                                report_background(&st2, idx, r, &report_revision, ticket);
                            }
                        }));
                    }
                } else if current.is_none() && busy.as_ref().is_none_or(|h| h.is_finished()) {
                    // Closed spools must progress even while the receiver sends no observations.
                    let (cfg2, st2, cursor) = (cfg.clone(), st.clone(), recovery_cursor.clone());
                    let cutoff = period_start(
                        Epoch::from_unix_utc(horodate::Horodate::now().timestamp() as f64), cfg.period);
                    busy = Some(tokio::spawn(async move {
                        recover(&cfg2, cutoff, idx, &st2, &cursor).await;
                    }));
                }
                continue;
            }
        };
        let now =
            Epoch::from_unix_utc(horodate::Horodate::now().timestamp_millis() as f64 / 1000.0);
        let epochs = feeder.push(&b, now);
        if !epochs.is_empty() {
            let closed = cur.rotate();
            prev_valid = closed.is_some();
            prev = closed.unwrap_or_default();
        }
        if cur.push(b.clone()) {
            tracing::warn!(
                "[rinex] fenetre sans epoque complete trop volumineuse, amorcage differe"
            );
        }
        let mut new_key = None;
        for e in &epochs {
            if !keep(&cfg, e, last) {
                continue;
            }
            last = Some(e.t);
            let key = period_start(e.t, cfg.period);
            if !prev_valid && current != Some(key) {
                continue; // ne pas amorcer une période depuis une fenêtre tronquée
            }
            if current.is_none() {
                current = Some(key);
                match open_spool(&cfg, key, &prev) {
                    Ok(w) => spool = Some(w),
                    Err(err) => report(&st, idx, Err(err.into())),
                }
            } else if current != Some(key) {
                new_key = Some(key);
            }
            with(&st, idx, |o| o.frames_sent += 1);
        }
        if let Some(w) = spool.as_mut() {
            if let Err(err) = w.write_all(&b) {
                spool_failed = true;
                revision.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
                report(&st, idx, Err(err.into()));
            }
        }
        let Some(key) = new_key else {
            continue;
        };
        // Changement de période : l'ancienne est écrite une dernière fois (après l'écriture en
        // cours), son tampon effacé, ses fichiers envoyés ; la nouvelle s'ouvre avec les trames
        // de sa première époque.
        let closed = current.replace(key).unwrap_or(key);
        revision.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
        let closed_file = match spool.take() {
            Some(w) => match finish_spool(w, !spool_failed) {
                Ok(file) => Some(file),
                Err(error) => {
                    report(&st, idx, Err(error.into()));
                    None
                }
            },
            None => None,
        };
        spool_failed = false;
        spool = match open_spool(&cfg, key, &prev) {
            Ok(mut w) => {
                if let Err(error) = w.write_all(&b) {
                    spool_failed = true;
                    revision.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
                    report(&st, idx, Err(error.into()));
                }
                Some(w)
            }
            Err(err) => {
                report(&st, idx, Err(err.into()));
                None
            }
        };
        let Some(closed_file) = closed_file else {
            continue;
        };
        let (cfg2, st2, nav) = (cfg.clone(), st.clone(), feeder.nav.clone());
        let ticket = revision.load(std::sync::atomic::Ordering::SeqCst);
        let report_revision = revision.clone();
        let started = start_writer(&mut busy, async move {
            let r = match write_closed_bg(cfg2.clone(), closed_file, closed, nav).await {
                Ok(publication) => deliver_closed(&cfg2, closed, publication).await,
                Err(e) => Err(e),
            };
            report_background(&st2, idx, r, &report_revision, ticket);
        });
        if !started {
            tracing::warn!("[rinex] publication occupee, tampon ferme conserve pour reprise");
            report(
                &st,
                idx,
                Err(anyhow::anyhow!(
                    "publication occupee : tampon ferme conserve pour reprise périodique"
                )),
            );
        }
        let day = horodate::Horodate::now().format("%Y%m%d");
        if last_purge != day {
            last_purge = day;
            crate::output::purge(&cfg.dir, cfg.keep_days, horodate::Horodate::now()).await;
        }
    }
    // Ne pas abandonner une publication/envoi encore actif à la fermeture du flux.
    if let Some(h) = busy.take() {
        let _ = h.await;
    }
    // Fin du flux : dernière écriture de la période en cours, tampon effacé.
    if let (Some(c), Some(w)) = (current, spool.take()) {
        let file = match finish_spool(w, !spool_failed) {
            Ok(file) => file,
            Err(error) => {
                report(&st, idx, Err(error.into()));
                return;
            }
        };
        let result = match write_closed_bg(cfg.clone(), file, c, feeder.nav.clone()).await {
            Ok(publication) => deliver_closed(&cfg, c, publication).await,
            Err(e) => Err(e),
        };
        report(&st, idx, result);
    }
}

#[cfg(test)]
mod tests {
    #[cfg(target_os = "linux")]
    #[tokio::test]
    async fn failed_delivery_survives_for_next_recovery_without_restart() {
        use gnss_codec::frame::encode_frame;
        use std::os::unix::fs::PermissionsExt;
        let root = tempfile::tempdir().unwrap();
        let (_, epochs) = flux_simule(3);
        let mut cfg = reglages(root.path(), RinexPeriod::Hourly, true);
        cfg.push = Some("fixture:archive".into());
        let start = period_start(epochs[0].t, cfg.period);
        let raw: Vec<u8> = epochs
            .iter()
            .flat_map(|epoch| gnss_engine::obs::encode_msm7(epoch, 7))
            .flat_map(|frame| encode_frame(&frame))
            .collect();
        let spool = spool_path(&cfg, start);
        std::fs::create_dir_all(spool.parent().unwrap()).unwrap();
        std::fs::write(&spool, raw).unwrap();
        let (mut pending, _) = recovery_inventory(&cfg, start + 3600, 100, 32).unwrap();
        let publication = recover_one(&cfg, pending.pop().unwrap()).unwrap();
        assert!(spool.exists());
        let fake = root.path().join("fake-rclone");
        std::fs::write(&fake, b"#!/bin/sh\nexit 1\n").unwrap();
        std::fs::set_permissions(&fake, std::fs::Permissions::from_mode(0o700)).unwrap();
        assert!(
            deliver_closed_with(&cfg, start, publication, fake.to_str().unwrap())
                .await
                .is_err()
        );
        assert!(spool.exists());
        let (mut pending, _) = recovery_inventory(&cfg, start + 3600, 100, 32).unwrap();
        let publication = recover_one(&cfg, pending.pop().unwrap()).unwrap();
        std::fs::write(&fake, b"#!/bin/sh\nexit 0\n").unwrap();
        assert!(
            deliver_closed_with(&cfg, start, publication, fake.to_str().unwrap())
                .await
                .is_ok()
        );
        assert!(!spool.exists());
        let (pending, _) = recovery_inventory(&cfg, start + 3600, 100, 32).unwrap();
        assert!(pending.is_empty());
    }

    #[test]
    fn publication_tracks_optional_navigation_without_sending_stale_file() {
        use gnss_codec::frame::encode_frame;
        let root = tempfile::tempdir().unwrap();
        let (feeder, epochs) = flux_simule(3);
        let cfg = reglages(root.path(), RinexPeriod::Hourly, true);
        let start = period_start(epochs[0].t, cfg.period);
        let raw: Vec<u8> = epochs
            .iter()
            .flat_map(|epoch| gnss_engine::obs::encode_msm7(epoch, 7))
            .flat_map(|frame| encode_frame(&frame))
            .collect();
        let spool = spool_path(&cfg, start);
        std::fs::create_dir_all(spool.parent().unwrap()).unwrap();
        std::fs::write(&spool, raw).unwrap();
        let stale_nav = expected_period_files(&cfg, start).1[1].clone();
        std::fs::write(&stale_nav, b"stale witness").unwrap();
        let snapshot = SpoolSnapshot::open(&spool).unwrap();
        let publication = write_period_snapshot(&cfg, &snapshot, start, &NavStore::new()).unwrap();
        assert!(publication.bytes > 0 && !publication.navigation);
        let (_, files) = published_period_files(&cfg, start, publication.navigation);
        assert_eq!(files.len(), 1);
        assert!(!files.contains(&stale_nav));
        assert_eq!(std::fs::read(&stale_nav).unwrap(), b"stale witness");
        let publication = write_period_snapshot(&cfg, &snapshot, start, &feeder.nav).unwrap();
        assert!(publication.navigation);
        assert_eq!(
            published_period_files(&cfg, start, publication.navigation)
                .1
                .len(),
            2
        );
    }

    #[test]
    fn mixed_msm_station_ids_refuse_publication_before_assembly() {
        use gnss_codec::frame::encode_frame;
        let root = tempfile::tempdir().unwrap();
        let (feeder, epochs) = flux_simule(3);
        let epoch = &epochs[0];
        let start = period_start(epoch.t, RinexPeriod::Hourly);
        let cfg = reglages(root.path(), RinexPeriod::Hourly, true);
        let first = gnss_engine::obs::encode_msm7(epoch, 7);
        let second = gnss_engine::obs::encode_msm7(epoch, 8);
        assert!(first.len() >= 2 && first.len() == second.len());
        let mut mixed = encode_frame(&first[0]);
        for frame in &second[1..] {
            mixed.extend(encode_frame(frame));
        }
        let spool = spool_path(&cfg, start);
        std::fs::create_dir_all(spool.parent().unwrap()).unwrap();
        std::fs::write(&spool, &mixed).unwrap();
        let output = expected_period_files(&cfg, start).1[0].clone();
        std::fs::write(&output, b"previous complete witness").unwrap();
        assert!(write_period_spool(&cfg, &spool, start, &feeder.nav).is_err());
        assert_eq!(
            std::fs::read(&output).unwrap(),
            b"previous complete witness"
        );
        assert_eq!(std::fs::read(&spool).unwrap(), mixed);
        let good: Vec<u8> = first.iter().flat_map(|frame| encode_frame(frame)).collect();
        std::fs::write(&spool, good).unwrap();
        assert!(write_period_spool(&cfg, &spool, start, &feeder.nav).unwrap() > 0);
        let mut conflicting_epochs = epochs.clone();
        conflicting_epochs[1].station_id = 8;
        assert!(write_period(&cfg, &feeder, start, &conflicting_epochs).is_err());
    }

    #[cfg(target_os = "linux")]
    #[tokio::test]
    async fn envoi_produits_absents_jamais_succes_vide() {
        let root = tempfile::tempdir().unwrap();
        let cfg = reglages(root.path(), RinexPeriod::Hourly, true);
        let (day, files) = expected_period_files(&cfg, 1_783_051_200);
        assert_eq!(files.len(), 2);
        assert!(period_files(&cfg, 1_783_051_200).1.is_empty());
        let errors = push_files(
            "/must-not-run",
            "fixture:archive",
            &day,
            &files,
            root.path(),
        )
        .await;
        assert_eq!(errors.len(), 2);
        let journal = std::fs::read_to_string(root.path().join(PUSH_JOURNAL)).unwrap();
        let lines: Vec<serde_json::Value> = journal
            .lines()
            .map(|s| serde_json::from_str(s).unwrap())
            .collect();
        assert_eq!(lines.len(), 2);
        assert!(lines.iter().all(|v| v["ok"] == false));
    }

    #[cfg(target_os = "linux")]
    #[tokio::test]
    async fn envoi_garde_fichier_ouvert_si_nom_remplace() {
        use std::os::unix::fs::PermissionsExt;
        let root = tempfile::tempdir().unwrap();
        let source = root.path().join("obs.rnx");
        let witness = root.path().join("witness");
        let received = root.path().join("received");
        let bin = root.path().join("rclone");
        std::fs::write(&source, b"selected archive").unwrap();
        std::fs::write(&witness, b"outside").unwrap();
        std::fs::write(&bin, format!(
            "#!/bin/sh\n[ \"$1\" = copyto ] && [ \"$4\" = --copy-links ] || exit 9\nmv '{0}/obs.rnx' '{0}/old'\nln -s '{0}/witness' '{0}/obs.rnx'\ncp \"$2\" '{0}/received'\n", root.path().display())).unwrap();
        std::fs::set_permissions(&bin, std::fs::Permissions::from_mode(0o755)).unwrap();
        push_open_file(bin.to_str().unwrap(), &source, "test:result")
            .await
            .unwrap();
        assert_eq!(std::fs::read(&received).unwrap(), b"selected archive");
        assert_eq!(std::fs::read(&witness).unwrap(), b"outside");
        std::fs::remove_file(&received).unwrap();
        assert!(
            push_open_file(bin.to_str().unwrap(), &source, "test:result")
                .await
                .is_err()
        );
        assert!(!received.exists());
    }

    #[cfg(target_os = "linux")]
    #[tokio::test]
    #[ignore = "rclone portable explicite requis ; aucun depot distant"]
    async fn envoi_rclone_reel_local_identite() {
        use std::os::unix::fs::PermissionsExt;
        let real = std::env::var("STATION_TEST_RCLONE").expect("rclone portable explicite");
        let root = tempfile::tempdir().unwrap();
        let source = root.path().join("obs.rnx");
        let received = root.path().join("received");
        let bin = root.path().join("wrapper");
        let bytes: Vec<u8> = (0..200_000).map(|i| (i % 251) as u8).collect();
        std::fs::write(&source, &bytes).unwrap();
        std::fs::write(root.path().join("witness"), b"outside").unwrap();
        std::fs::write(&bin, format!(
            "#!/bin/sh\nmv '{0}/obs.rnx' '{0}/old'\nln -s '{0}/witness' '{0}/obs.rnx'\nexec '{1}' --config /dev/null \"$@\"\n", root.path().display(), real)).unwrap();
        std::fs::set_permissions(&bin, std::fs::Permissions::from_mode(0o755)).unwrap();
        push_open_file(bin.to_str().unwrap(), &source, received.to_str().unwrap())
            .await
            .unwrap();
        assert_eq!(std::fs::read(&received).unwrap(), bytes);
        assert_eq!(
            std::fs::read(root.path().join("witness")).unwrap(),
            b"outside"
        );
    }

    #[tokio::test]
    async fn publication_occupee_refuse_file_de_taches() {
        let mut slot = None;
        let (release, wait) = tokio::sync::oneshot::channel::<()>();
        let (begun, active) = tokio::sync::oneshot::channel::<()>();
        assert!(start_writer(&mut slot, async move {
            let _ = begun.send(());
            let _ = wait.await;
        }));
        active.await.unwrap();
        let ran = std::sync::Arc::new(std::sync::atomic::AtomicBool::new(false));
        for _ in 0..100 {
            let ran = ran.clone();
            assert!(!start_writer(&mut slot, async move {
                ran.store(true, std::sync::atomic::Ordering::SeqCst);
            }));
        }
        assert!(!ran.load(std::sync::atomic::Ordering::SeqCst));
        release.send(()).unwrap();
        slot.take().unwrap().await.unwrap();
        let completed = ran.clone();
        assert!(start_writer(&mut slot, async move {
            completed.store(true, std::sync::atomic::Ordering::SeqCst);
        }));
        slot.take().unwrap().await.unwrap();
        assert!(ran.load(std::sync::atomic::Ordering::SeqCst));
    }

    #[tokio::test]
    #[cfg(target_os = "linux")]
    async fn fermeture_conserve_identite_du_tampon_ouvert() {
        let root = tempfile::tempdir().unwrap();
        let cfg = reglages(root.path(), RinexPeriod::Hourly, false);
        let (_, epochs, frames) = flux_simule_trames(20, None);
        let start = period_start(epochs[0].t, cfg.period);
        let frames: Vec<Bytes> = frames.into_iter().map(Bytes::from).collect();
        let writer = open_spool(&cfg, start, &frames).unwrap();
        let file = finish_spool(writer, true).unwrap();
        let path = spool_path(&cfg, start);
        let old = path.with_extension("saved");
        std::fs::rename(&path, &old).unwrap();
        std::fs::write(&path, b"replacement must remain").unwrap();
        assert!(write_closed_bg(cfg.clone(), file, start, NavStore::new())
            .await
            .is_err());
        assert_eq!(std::fs::read(&path).unwrap(), b"replacement must remain");
        assert!(period_files(&cfg, start).1.is_empty());
        std::fs::remove_file(&path).unwrap();
        std::fs::rename(&old, &path).unwrap();
        let file = crate::archive_dir::read(&path).unwrap();
        assert!(
            write_closed_bg(cfg.clone(), file, start, NavStore::new())
                .await
                .unwrap()
                .bytes
                > 0
        );
        assert!(!path.exists());
    }

    #[test]
    fn ancien_succes_ne_masque_pas_erreur_recente() {
        use std::sync::atomic::{AtomicU64, Ordering};
        let revision = AtomicU64::new(0);
        let mut status = crate::state::OutputStatus::new("rinex".into());
        let old = revision.load(Ordering::SeqCst);
        revision.fetch_add(1, Ordering::SeqCst);
        apply_report(&mut status, Err(anyhow::anyhow!("ecriture interrompue")));
        apply_background_report(&mut status, Ok(123), &revision, old);
        assert_eq!(status.state, "error");
        assert!(status
            .last_error
            .as_ref()
            .unwrap()
            .contains("ecriture interrompue"));
        assert_eq!(status.bytes_sent, 0);
        apply_background_report(
            &mut status,
            Ok(456),
            &revision,
            revision.load(Ordering::SeqCst),
        );
        assert_eq!(status.state, "writing");
        assert!(status.last_error.is_none());
        assert_eq!(status.bytes_sent, 456);
        apply_background_report(
            &mut status,
            Err(anyhow::anyhow!("ancienne publication echouee")),
            &revision,
            old,
        );
        assert_eq!(status.state, "error");
    }

    #[test]
    fn fermeture_tampon_refuse_erreur_flush_et_erreur_precedente() {
        use std::io::Write;
        struct Failed;
        impl Write for Failed {
            fn write(&mut self, _: &[u8]) -> std::io::Result<usize> {
                Err(std::io::Error::other("disque simule indisponible"))
            }
            fn flush(&mut self) -> std::io::Result<()> {
                Ok(())
            }
        }
        let mut failed = std::io::BufWriter::new(Failed);
        failed.write_all(b"pending").unwrap();
        assert!(finish_spool(failed, true).is_err());
        let mut healthy = std::io::BufWriter::new(Vec::new());
        healthy.write_all(b"complete").unwrap();
        assert_eq!(finish_spool(healthy, true).unwrap(), b"complete");
        assert!(finish_spool(std::io::BufWriter::new(Vec::new()), false).is_err());
    }

    #[cfg(target_os = "linux")]
    #[tokio::test]
    #[ignore = "explicit idle recovery integration test; real 60 second cadence"]
    async fn idle_input_recovers_closed_spool_on_real_timer() {
        let root = tempfile::tempdir().unwrap();
        let cfg = reglages(root.path(), RinexPeriod::Hourly, false);
        let status = test_pipeline();
        let (tx, _) = broadcast::channel(16);
        let worker = tokio::spawn(run(0, cfg.clone(), tx.clone(), status.clone()));
        let ready = tokio::time::timeout(std::time::Duration::from_secs(5), async {
            loop {
                if status.lock().unwrap().outputs[0].state == "writing" {
                    break;
                }
                tokio::time::sleep(std::time::Duration::from_millis(10)).await;
            }
        })
        .await;
        if ready.is_err() {
            worker.abort();
            panic!("worker not ready");
        }
        let (_, epochs, frames) = flux_simule_trames(20, None);
        let start = period_start(epochs[0].t, cfg.period);
        let path = spool_path(&cfg, start);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(&path, frames.concat()).unwrap();
        // No frame is ever sent on tx: only the production timer may trigger recovery.
        let recovered = tokio::time::timeout(std::time::Duration::from_secs(75), async {
            while path.exists() {
                tokio::time::sleep(std::time::Duration::from_millis(100)).await;
            }
        })
        .await;
        drop(tx);
        if recovered.is_err() {
            worker.abort();
        }
        let _ = worker.await;
        assert!(recovered.is_ok(), "closed spool starved with idle input");
        assert!(!period_files(&cfg, start).1.is_empty());
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn recovery_pages_pass_persistent_failures_without_increasing_budgets() {
        let root = tempfile::tempdir().unwrap();
        let cfg = reglages(root.path(), RinexPeriod::Hourly, false);
        let start = 1_790_000_000_i64.div_euclid(3600) * 3600;
        for n in 0..65 {
            let path = spool_path(&cfg, start + n * 3600);
            std::fs::create_dir_all(path.parent().unwrap()).unwrap();
            std::fs::write(path, b"invalid observations retained").unwrap();
        }
        let mut cursor = -1;
        let mut seen = Vec::new();
        for expected in [32, 32, 1] {
            let (batch, _) =
                recovery_inventory_after(&cfg, start + 66 * 3600, 16_384, 32, cursor).unwrap();
            assert_eq!(batch.len(), expected);
            cursor = batch.last().unwrap().start;
            for candidate in batch {
                seen.push(candidate.start);
                assert!(recover_one(&cfg, candidate).is_err());
            }
        }
        assert_eq!(seen, (0..65).map(|n| start + n * 3600).collect::<Vec<_>>());
        let (tail, _) =
            recovery_inventory_after(&cfg, start + 66 * 3600, 16_384, 32, cursor).unwrap();
        assert!(tail.is_empty());
        let (retry, partial) =
            recovery_inventory_after(&cfg, start + 66 * 3600, 16_384, 32, -1).unwrap();
        assert_eq!(retry.len(), 32);
        assert!(partial);
        for n in 0..65 {
            assert!(spool_path(&cfg, start + n * 3600).exists());
        }
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn reprise_inventaire_borne_et_nettoyage_apres_publication() {
        let root = tempfile::tempdir().unwrap();
        let cfg = reglages(root.path(), RinexPeriod::Hourly, false);
        let (_, epochs, frames) = flux_simule_trames(20, None);
        let start = period_start(epochs[0].t, cfg.period);
        let path = spool_path(&cfg, start);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(&path, frames.concat()).unwrap();
        let day = day_of(start);
        for bad in [
            format!(".spool-{}.rtcm", start + 1),
            ".spool-9223372036854775807.rtcm".into(),
        ] {
            std::fs::write(cfg.dir.join(&day).join(bad), b"keep").unwrap();
        }
        assert!(recovery_start(&format!(".spool-{start}.rtcm"), &day, start, cfg.period).is_none());
        assert!(recovery_start(
            &format!(".spool-{start}.rtcm"),
            "19700101",
            start + 3600,
            cfg.period
        )
        .is_none());
        assert!(recovery_inventory(&cfg, start + 3600, 0, 32).unwrap().1);
        let (mut candidates, partial) = recovery_inventory(&cfg, start + 3600, 100, 32).unwrap();
        assert!(!partial);
        assert_eq!(candidates.len(), 1);
        assert!(recover_one(&cfg, candidates.pop().unwrap()).unwrap().bytes > 0);
        assert!(!path.exists());
        assert!(!period_files(&cfg, start).1.is_empty());
        std::fs::write(&path, b"no observations").unwrap();
        let (mut candidates, _) = recovery_inventory(&cfg, start + 3600, 100, 32).unwrap();
        assert!(recover_one(&cfg, candidates.pop().unwrap()).is_err());
        assert!(path.exists());
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn reprise_refuse_source_remplacee_par_lien() {
        let root = tempfile::tempdir().unwrap();
        let cfg = reglages(root.path(), RinexPeriod::Hourly, false);
        let start = 1_790_000_000_i64.div_euclid(3600) * 3600;
        let path = spool_path(&cfg, start);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(&path, b"placeholder").unwrap();
        let (mut candidates, _) = recovery_inventory(&cfg, start + 3600, 100, 32).unwrap();
        assert_eq!(candidates.len(), 1);
        let witness = root.path().join("witness");
        std::fs::write(&witness, b"unchanged").unwrap();
        std::fs::remove_file(&path).unwrap();
        std::os::unix::fs::symlink(&witness, &path).unwrap();
        assert!(recover_one(&cfg, candidates.pop().unwrap()).is_err());
        assert_eq!(std::fs::read(&witness).unwrap(), b"unchanged");
        assert!(path.symlink_metadata().unwrap().is_symlink());
    }

    #[test]
    fn deux_passes_meme_tampon_et_longueur() {
        use std::io::Write;
        let root = tempfile::tempdir().unwrap();
        let cfg = reglages(root.path(), RinexPeriod::Hourly, false);
        let (_, epochs, frames) = flux_simule_trames(20, None);
        let start = period_start(epochs[0].t, cfg.period);
        let path = root.path().join("spool");
        let raw = frames.concat();
        std::fs::write(&path, &raw).unwrap();
        let snapshot = SpoolSnapshot::open(&path).unwrap();
        let (_, first) = replay(&cfg, &snapshot, start, |_| Ok(())).unwrap();
        std::fs::OpenOptions::new()
            .append(true)
            .open(&path)
            .unwrap()
            .write_all(b"new data")
            .unwrap();
        let (_, second) = replay(&cfg, &snapshot, start, |_| Ok(())).unwrap();
        assert_eq!(first.as_ref(), second.as_ref());
        let old = root.path().join("old");
        std::fs::rename(&path, &old).unwrap();
        std::fs::write(&path, b"replacement").unwrap();
        let (_, third) = replay(&cfg, &snapshot, start, |_| Ok(())).unwrap();
        assert_eq!(first.as_ref(), third.as_ref());
        let mut changed = raw.clone();
        changed[0] ^= 1;
        std::fs::write(&old, &changed).unwrap();
        let header = header_for(&cfg, obs_types(&epochs), &NavStore::new());
        assert!(emit_spool(
            &cfg,
            &snapshot,
            start,
            &header,
            Some(epochs[0].t),
            &mut Vec::new(),
            &first
        )
        .is_err());
        std::fs::write(&old, b"short").unwrap();
        assert!(replay(&cfg, &snapshot, start, |_| Ok(())).is_err());
    }

    #[test]
    fn fenetre_sans_epoque_bornee_et_reprise_apres_frontiere() {
        let mut window = EpochFrames::new(8, 2);
        assert!(!window.push(Bytes::from_static(b"1234")));
        assert!(!window.push(Bytes::from_static(b"5678")));
        assert!(window.push(Bytes::from_static(b"x")));
        for _ in 0..10_000 {
            assert!(!window.push(Bytes::from_static(b"x")));
        }
        assert!(window.frames.is_empty());
        assert_eq!(window.bytes, 0);
        assert!(window.rotate().is_none());
        assert!(!window.push(Bytes::from_static(b"ok")));
        assert_eq!(window.rotate().unwrap(), vec![Bytes::from_static(b"ok")]);
        assert!(window.push(Bytes::from_static(b"123456789")));
        assert!(window.rotate().is_none());
        assert!(!window.push(Bytes::new()));
        assert!(!window.push(Bytes::new()));
        assert!(window.push(Bytes::new()));
    }

    #[test]
    fn journal_envoi_budget_preserve_contenu() {
        let root = tempfile::tempdir().unwrap();
        let path = root.path().join(PUSH_JOURNAL);
        let file = std::fs::File::create(&path).unwrap();
        file.set_len(8 * 1024 * 1024).unwrap();
        assert!(append_push_journal(root.path(), &serde_json::json!({"ok": true})).is_err());
        assert_eq!(file.metadata().unwrap().len(), 8 * 1024 * 1024);
        drop(file);
        std::fs::remove_file(&path).unwrap();
        let oversized = serde_json::json!({"error": "x".repeat(16 * 1024)});
        assert!(append_push_journal(root.path(), &oversized).is_err());
        assert!(!path.exists());
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn journal_envoi_refuse_liens_et_fifo() {
        let root = tempfile::tempdir().unwrap();
        let witness = root.path().join("witness");
        std::fs::write(&witness, b"unchanged").unwrap();
        let journal = root.path().join(PUSH_JOURNAL);
        let line = serde_json::json!({"ok": true, "file": "test.rnx"});
        std::os::unix::fs::symlink(&witness, &journal).unwrap();
        assert!(append_push_journal(root.path(), &line).is_err());
        assert_eq!(std::fs::read(&witness).unwrap(), b"unchanged");
        std::fs::remove_file(&journal).unwrap();
        assert!(std::process::Command::new("mkfifo")
            .arg(&journal)
            .status()
            .unwrap()
            .success());
        assert!(append_push_journal(root.path(), &line).is_err());
        std::fs::remove_file(&journal).unwrap();
        append_push_journal(root.path(), &line).unwrap();
        append_push_journal(root.path(), &line).unwrap();
        assert_eq!(
            std::fs::read_to_string(&journal).unwrap().lines().count(),
            2
        );
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn publication_ignore_ancien_temporaire_lie() {
        let root = tempfile::tempdir().unwrap();
        let witness = root.path().join("witness");
        std::fs::write(&witness, b"unchanged").unwrap();
        let path = root.path().join("obs.rnx");
        std::os::unix::fs::symlink(&witness, path.with_extension("tmp")).unwrap();
        put(&path, "RINEX complete", false).unwrap();
        assert_eq!(std::fs::read(&witness).unwrap(), b"unchanged");
        assert_eq!(std::fs::read(&path).unwrap(), b"RINEX complete");
        put(&path, "RINEX complete", true).unwrap();
        let mut text = String::new();
        std::io::Read::read_to_string(
            &mut flate2::read::GzDecoder::new(
                std::fs::File::open(root.path().join("obs.rnx.gz")).unwrap(),
            ),
            &mut text,
        )
        .unwrap();
        assert_eq!(text, "RINEX complete");
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn tampon_refuse_lien_et_fifo_sans_ecriture_exterieure() {
        let root = tempfile::tempdir().unwrap();
        let cfg = reglages(root.path(), RinexPeriod::Hourly, false);
        let start = 1_790_000_000;
        let path = spool_path(&cfg, start);
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        let witness = root.path().join("outside-witness");
        std::fs::write(&witness, b"unchanged").unwrap();
        std::os::unix::fs::symlink(&witness, &path).unwrap();
        assert!(open_spool(&cfg, start, &[Bytes::from_static(b"unexpected")]).is_err());
        assert!(SpoolSnapshot::open(&path).is_err());
        assert_eq!(std::fs::read(&witness).unwrap(), b"unchanged");
        std::fs::remove_file(&path).unwrap();
        assert!(std::process::Command::new("mkfifo")
            .arg(&path)
            .status()
            .unwrap()
            .success());
        assert!(open_spool(&cfg, start, &[]).is_err());
        assert!(SpoolSnapshot::open(&path).is_err());
    }

    use super::*;

    #[test]
    fn noms_igs_et_marqueur() {
        assert_eq!(marker_from("base"), "BASE00FRA");
        assert_eq!(marker_from("exa3-um980"), "EXA300FRA");
        assert_eq!(marker_from("x"), "XXXX00FRA");
        // 5/11/2026 14:00 UTC = jour 309.
        let start = horodate::Horodate::parse_from_rfc3339("2026-11-05T14:00:00Z")
            .unwrap()
            .timestamp();
        let (o, n) = file_names("BASE00FRA", start, RinexPeriod::Hourly, 1.0);
        assert_eq!(o, "BASE00FRA_R_20263091400_01H_01S_MO.rnx");
        assert_eq!(n, "BASE00FRA_R_20263091400_01H_MN.rnx");
        let (o, _) = file_names("BASE00FRA", start - 14 * 3600, RinexPeriod::Daily, 30.0);
        assert_eq!(o, "BASE00FRA_R_20263090000_01D_30S_MO.rnx");
        let t = Epoch::from_unix_utc(start as f64 + 1234.5);
        assert_eq!(period_start(t, RinexPeriod::Hourly), start);
        assert_eq!(period_start(t, RinexPeriod::Daily), start - 14 * 3600);
    }

    /// Flux simulé (éphémérides 1019/1046 puis MSM7 à 1 Hz) passé par le décodeur de la station.
    fn flux_simule(n: usize) -> (Feeder, Vec<EpochObs>) {
        let (f, e, _) = flux_simule_trames(n, None);
        (f, e)
    }

    /// Même flux, avec ses trames RTCM époque par époque.
    fn flux_simule_trames(n: usize, start: Option<Epoch>) -> (Feeder, Vec<EpochObs>, Vec<Vec<u8>>) {
        use gnss_codec::frame::encode_frame;
        use gnss_engine::eph::Ephemeris;
        use gnss_engine::sat::Signal;
        use gnss_engine::sim::{SimConfig, SimWorld};
        let mut w = SimWorld::new(SimConfig {
            duration_s: n as f64,
            interval_s: 1.0,
            seed: 5,
            systems: vec![Sys::Gps, Sys::Galileo, Sys::Glonass],
            signals: vec![
                (Sys::Gps, vec![Signal::new(1, 'C'), Signal::new(2, 'W')]),
                (Sys::Galileo, vec![Signal::new(1, 'C'), Signal::new(5, 'Q')]),
                (Sys::Glonass, vec![Signal::new(1, 'C'), Signal::new(2, 'C')]),
            ],
            start: start.unwrap_or(SimConfig::default().start),
            ..Default::default()
        });
        let t0 = w.cfg.start;
        let mut feeder = Feeder::new();
        let mut epochs: Vec<EpochObs> = Vec::new();
        let mut trames: Vec<Vec<u8>> = Vec::new();
        for k in 0..n {
            let t = t0 + k as f64;
            let mut bytes = Vec::new();
            if k == 0 {
                for sat in w.nav.sats() {
                    for e in w.nav.all(sat) {
                        if let Ephemeris::Kepler(kep) = e {
                            bytes.extend(encode_frame(&gnss_engine::eph::to_rtcm(kep).unwrap()));
                        }
                    }
                }
            }
            let obs = w.next_epoch(t);
            for b in gnss_engine::obs::encode_msm7(&obs, 7) {
                bytes.extend(encode_frame(&b));
            }
            epochs.extend(feeder.push(&bytes, t + 0.5));
            trames.push(bytes);
        }
        while let Some(e) = feeder.flush() {
            epochs.push(e);
        }
        (feeder, epochs, trames)
    }

    fn reglages(dir: &Path, period: RinexPeriod, gzip: bool) -> Settings {
        Settings {
            dir: dir.to_path_buf(),
            version: 3.05,
            period,
            interval_s: 1.0,
            keep_days: 30,
            gzip,
            hatanaka: false,
            push: None,
            marker: "ESSA00FRA".into(),
            station: Some(StationRewrite {
                antenna: Some("ANN-MB-00".into()),
                receiver: Some("ZED-F9P".into()),
                llh: Some([45.0, 3.0, 400.0]),
                ..Default::default()
            }),
        }
    }

    fn lire(path: &Path) -> String {
        use std::io::Read;
        let raw = std::fs::read(path).unwrap();
        if path.extension().is_some_and(|e| e == "gz") {
            let mut s = String::new();
            flate2::read::GzDecoder::new(&raw[..])
                .read_to_string(&mut s)
                .unwrap();
            s
        } else {
            String::from_utf8(raw).unwrap()
        }
    }

    /// Écriture depuis le tampon sur disque, au fil de l'eau : même fichier que l'écriture en
    /// mémoire (époques, en-tête), conforme au format.
    #[test]
    fn tampon_sur_disque_meme_fichier_qu_en_memoire() {
        let d = tempfile::tempdir().unwrap();
        let (feeder, epochs, trames) = flux_simule_trames(30, None);
        let start = period_start(epochs[0].t, RinexPeriod::Hourly);
        let cfg = reglages(&d.path().join("m"), RinexPeriod::Hourly, false);
        write_period(&cfg, &feeder, start, &epochs).unwrap();
        let cfg2 = reglages(&d.path().join("s"), RinexPeriod::Hourly, true);
        let spool = spool_path(&cfg2, start);
        std::fs::create_dir_all(spool.parent().unwrap()).unwrap();
        std::fs::write(&spool, trames.concat()).unwrap();
        let n = write_period_spool(&cfg2, &spool, start, &NavStore::new()).unwrap();
        assert!(n > 1000, "{n}");
        let (o, nv) = file_names("ESSA00FRA", start, RinexPeriod::Hourly, 1.0);
        let day = day_of(start);
        let a = lire(&cfg.dir.join(&day).join(&o));
        let b = lire(&cfg2.dir.join(&day).join(format!("{o}.gz")));
        // Seule la date de création (PGM / RUN BY / DATE) peut différer.
        let sans_date = |t: &str| {
            t.lines()
                .filter(|l| !l.ends_with("PGM / RUN BY / DATE"))
                .collect::<Vec<_>>()
                .join("\n")
        };
        assert_eq!(sans_date(&a), sans_date(&b));
        let qc = gnss_engine::rinexqc::check_obs(&b);
        assert!(qc.conform && qc.epochs == epochs.len(), "{:?}", qc.findings);
        assert!(cfg2.dir.join(&day).join(format!("{nv}.gz")).exists());
        // Hatanaka : `…_MO.crx.gz`, compressé au fil de l'eau, même RINEX une fois décompressé.
        let mut cfg3 = reglages(&d.path().join("h"), RinexPeriod::Hourly, true);
        cfg3.hatanaka = true;
        let spool = spool_path(&cfg3, start);
        std::fs::create_dir_all(spool.parent().unwrap()).unwrap();
        std::fs::write(&spool, trames.concat()).unwrap();
        write_period_spool(&cfg3, &spool, start, &NavStore::new()).unwrap();
        let crx_name = obs_file_name(&cfg3, start);
        assert_eq!(crx_name, o.replace("_MO.rnx", "_MO.crx"));
        let crx = lire(&cfg3.dir.join(&day).join(format!("{crx_name}.gz")));
        assert!(
            crx.lines().next().unwrap().contains("CRINEX VERS"),
            "{}",
            &crx[..200]
        );
        let back = gnss_engine::crinex::decompress(&crx).unwrap();
        assert_eq!(sans_date(&back), sans_date(&b));
        let gz_rnx = std::fs::metadata(cfg2.dir.join(&day).join(format!("{o}.gz")))
            .unwrap()
            .len();
        let gz_crx = std::fs::metadata(cfg3.dir.join(&day).join(format!("{crx_name}.gz")))
            .unwrap()
            .len();
        assert!(gz_crx < gz_rnx, "{gz_crx} ≥ {gz_rnx}");
        assert_eq!(
            period_files(&cfg3, start).1.len(),
            2,
            "observations .crx.gz et navigation"
        );
    }

    fn test_pipeline() -> PipelineHandle {
        std::sync::Arc::new(std::sync::Mutex::new(crate::state::PipelineStatus {
            id: "t".into(),
            position_declared: false,
            active_input: None,
            inputs: vec![],
            outputs: vec![crate::state::OutputStatus::new("rinex".into())],
            frames_out: 0,
            filtered: 0,
            rewritten: 0,
            injected: 0,
            standby_frames: 0,
            switches: 0,
            switch_times_ms: vec![],
            types: Default::default(),
            obs: Default::default(),
            sky: vec![],
            sky_position: None,
            autonomous_position: None,
            antenna_group: None,
            complete: None,
        }))
    }

    /// La tâche d'enregistrement : flux reçu, fichier écrit à la fermeture, tampon effacé, rien
    /// de la période gardé en mémoire.
    #[tokio::test]
    async fn tache_ecrit_depuis_le_tampon_et_l_efface() {
        let d = tempfile::tempdir().unwrap();
        // Époques datées de maintenant : la tâche date le flux par l'horloge du système.
        // Les 20 époques (1 Hz) commencent 30 s avant maintenant et doivent tenir dans une seule
        // heure : si elles franchissaient l'heure pile (essai lancé entre HH:00:11 et HH:00:30),
        // la tâche changerait de période, fermerait et effacerait le tampon attendu avant qu'on
        // le voie. On recule alors le départ pour finir juste avant l'heure pile (époques passées
        // de 21 à 50 s, comme quand l'essai est lancé entre HH:00:00 et HH:00:10).
        const N: i64 = 20;
        let maintenant = Epoch::from_unix_utc(horodate::Horodate::now().timestamp() as f64);
        let mut debut = Epoch::new(maintenant.sec - 30, 0.0);
        let fin = Epoch::new(debut.sec + N - 1, 0.0);
        let heure_fin = period_start(fin, RinexPeriod::Hourly);
        if period_start(debut, RinexPeriod::Hourly) != heure_fin {
            debut = Epoch::new(debut.sec - (fin.to_unix_utc() as i64 - heure_fin) - 1, 0.0);
        }
        let (_, epochs, trames) = flux_simule_trames(N as usize, Some(debut));
        let start = period_start(epochs[0].t, RinexPeriod::Hourly);
        assert!(
            epochs
                .iter()
                .all(|e| period_start(e.t, RinexPeriod::Hourly) == start),
            "époques d'essai à cheval sur deux heures"
        );
        let cfg = reglages(d.path(), RinexPeriod::Hourly, true);
        let (tx, _) = broadcast::channel::<Bytes>(4096);
        let st = test_pipeline();
        let task = tokio::spawn(run(0, cfg.clone(), tx.clone(), st.clone()));
        // Attendre que la tâche soit abonnée au flux : une trame envoyée avant son abonnement est
        // perdue (canal broadcast), et le tampon n'apparaîtrait jamais (machine de CI chargée).
        let abonne = std::time::Instant::now() + std::time::Duration::from_secs(5);
        while tx.receiver_count() == 0 && std::time::Instant::now() < abonne {
            tokio::time::sleep(std::time::Duration::from_millis(5)).await;
        }
        assert!(
            tx.receiver_count() > 0,
            "tâche d'enregistrement jamais abonnée au flux"
        );
        for t in &trames {
            tx.send(Bytes::from(t.clone())).unwrap();
        }
        // Le tampon apparaît quand la tâche a écrit, pas après un délai fixe.
        let tampon = spool_path(&cfg, start);
        let limite = std::time::Instant::now() + std::time::Duration::from_secs(5);
        while !tampon.exists() && std::time::Instant::now() < limite {
            tokio::time::sleep(std::time::Duration::from_millis(20)).await;
        }
        assert!(tampon.exists(), "tampon absent pendant l'enregistrement");
        drop(tx);
        task.await.unwrap();
        assert!(
            !spool_path(&cfg, start).exists(),
            "tampon gardé après la fermeture"
        );
        let (o, _) = file_names("ESSA00FRA", start, RinexPeriod::Hourly, 1.0);
        let text = lire(&cfg.dir.join(day_of(start)).join(format!("{o}.gz")));
        let qc = gnss_engine::rinexqc::check_obs(&text);
        assert!(qc.conform, "{:?}", qc.findings);
        assert!(
            qc.epochs + 1 >= epochs.len(),
            "{} époques sur {}",
            qc.epochs,
            epochs.len()
        );
        assert!(st.lock().unwrap().outputs[0].last_error.is_none());
    }

    #[cfg(target_os = "linux")]
    #[tokio::test(flavor = "multi_thread", worker_threads = 2)]
    #[ignore = "banc prolongé explicite ; STATION_RINEX_SOAK_SECONDS entre 5 et 21600"]
    async fn cadence_reelle_publication_et_rotation() {
        use std::time::{Duration, Instant};
        let seconds: u64 = std::env::var("STATION_RINEX_SOAK_SECONDS")
            .expect("durée explicite")
            .parse()
            .unwrap();
        assert!((5..=21600).contains(&seconds));
        let root = tempfile::tempdir().unwrap();
        let cfg = reglages(root.path(), RinexPeriod::Hourly, true);
        let (tx, _) = broadcast::channel::<Bytes>(4096);
        let st = test_pipeline();
        let task = tokio::spawn(run(0, cfg.clone(), tx.clone(), st.clone()));
        tokio::time::sleep(Duration::from_millis(100)).await;
        let began = Instant::now();
        let mut sent = 0_u64;
        let mut peak_rss = 0_u64;
        let mut peak_disk = 0_u64;
        println!("SOAK start duration_s={seconds} rss_limit_kib=262144 disk_limit_bytes=536870912 synthetic=true push=false");
        while began.elapsed().as_secs() < seconds {
            let now = Epoch::from_unix_utc(horodate::Horodate::now().timestamp() as f64);
            let (_, _, frames) = flux_simule_trames(30, Some(now));
            for frame in frames {
                if began.elapsed().as_secs() >= seconds {
                    break;
                }
                tx.send(Bytes::from(frame)).unwrap();
                sent += 1;
                tokio::time::sleep(Duration::from_secs(1)).await;
                let state = st.lock().unwrap();
                assert!(
                    state.outputs[0].last_error.is_none(),
                    "{:?}",
                    state.outputs[0].last_error
                );
                assert_eq!(state.outputs[0].lagged_frames, 0);
                drop(state);
                if sent == 1 || sent.is_multiple_of(60) {
                    let status = std::fs::read_to_string("/proc/self/status").unwrap();
                    let rss: u64 = status
                        .lines()
                        .find(|s| s.starts_with("VmRSS:"))
                        .unwrap()
                        .split_whitespace()
                        .nth(1)
                        .unwrap()
                        .parse()
                        .unwrap();
                    peak_rss = peak_rss.max(rss);
                    assert!(rss <= 262144, "RSS {rss} KiB");
                    let mut disk = 0;
                    let mut count = 0;
                    for day in std::fs::read_dir(root.path()).unwrap() {
                        let day = day.unwrap();
                        if !day.file_type().unwrap().is_dir() {
                            continue;
                        }
                        for file in std::fs::read_dir(day.path()).unwrap() {
                            count += 1;
                            disk += file.unwrap().metadata().unwrap().len();
                        }
                    }
                    peak_disk = peak_disk.max(disk);
                    assert!(
                        disk <= 536870912 && count <= 512,
                        "disk={disk} files={count}"
                    );
                    println!(
                        "SOAK elapsed_s={} sent={} rss_kib={} disk_bytes={} files={}",
                        began.elapsed().as_secs(),
                        sent,
                        rss,
                        disk,
                        count
                    );
                }
            }
        }
        drop(tx);
        tokio::time::timeout(Duration::from_secs(60), task)
            .await
            .unwrap()
            .unwrap();
        let mut epochs = 0_u64;
        let mut periods = 0_u64;
        for day in std::fs::read_dir(root.path()).unwrap() {
            let day = day.unwrap();
            if !day.file_type().unwrap().is_dir() {
                continue;
            }
            for file in std::fs::read_dir(day.path()).unwrap() {
                let file = file.unwrap();
                let name = file.file_name().to_string_lossy().into_owned();
                assert!(!name.starts_with(".spool-"), "tampon résiduel {name}");
                if name.ends_with("_MO.rnx.gz") {
                    let qc = gnss_engine::rinexqc::check_obs(&lire(&file.path()));
                    assert!(qc.conform, "{:?}", qc.findings);
                    epochs += qc.epochs as u64;
                    periods += 1;
                }
            }
        }
        assert!(
            periods > 0 && epochs * 100 >= sent * 95,
            "epochs={epochs} sent={sent}"
        );
        assert!(st.lock().unwrap().outputs[0].last_error.is_none());
        println!("SOAK PASS elapsed_s={} sent={} epochs={} periods={} peak_rss_kib={} peak_disk_bytes={} limit=synthetic_PC_no_remote_no_powercut", began.elapsed().as_secs(), sent, epochs, periods, peak_rss, peak_disk);
    }

    /// `RINEX_OUT=<dossier> cargo test -p station-core --lib -- rinex::tests::exemple --ignored`
    /// écrit un exemple 4.02 (120 époques) pour un contrôle extérieur (georinex, gfzrnx, mRTKLIB).
    #[test]
    #[ignore]
    fn exemple_dans_un_dossier() {
        let Ok(out) = std::env::var("RINEX_OUT") else {
            return;
        };
        let (feeder, epochs) = flux_simule(120);
        let start = period_start(epochs[0].t, RinexPeriod::Hourly);
        let cfg = Settings {
            dir: PathBuf::from(out),
            version: 4.02,
            period: RinexPeriod::Hourly,
            interval_s: 1.0,
            keep_days: 30,
            gzip: true,
            hatanaka: false,
            push: None,
            marker: "ESSA00FRA".into(),
            station: Some(StationRewrite {
                antenna: Some("ANN-MB-00".into()),
                llh: Some([45.0, 3.0, 400.0]),
                ..Default::default()
            }),
        };
        write_period(&cfg, &feeder, start, &epochs).unwrap();
    }

    /// Un flux simulé (MSM7 + éphémérides) donne un RINEX 4.02 d'observations relu par le
    /// lecteur de `gnss-engine`, et un fichier de navigation ; en 3.04 aussi ; gzip relu.
    #[test]
    fn rinex_402_relu_depuis_un_flux_simule() {
        let d = tempfile::tempdir().unwrap();
        let (feeder, epochs) = flux_simule(10);
        assert!(epochs.len() >= 5, "{} époques", epochs.len());
        let start = period_start(epochs[0].t, RinexPeriod::Hourly);
        for (version, gzip) in [(4.02, false), (3.05, true), (3.04, false)] {
            let cfg = Settings {
                dir: d.path().join(format!("r{version}")),
                version,
                period: RinexPeriod::Hourly,
                interval_s: 1.0,
                keep_days: 30,
                gzip,
                hatanaka: false,
                push: None,
                marker: "ESSA00FRA".into(),
                station: Some(StationRewrite {
                    antenna: Some("ANN-MB-00".into()),
                    receiver: Some("ZED-F9P".into()),
                    antenna_height_m: Some(1.5),
                    llh: Some([45.0, 3.0, 400.0]),
                    ..Default::default()
                }),
            };
            let n = write_period(&cfg, &feeder, start, &epochs).unwrap();
            assert!(n > 1000);
            let day = horodate::Horodate::from_timestamp(start, 0)
                .unwrap()
                .format("%Y%m%d")
                .to_string();
            let (o, nv) = file_names("ESSA00FRA", start, RinexPeriod::Hourly, 1.0);
            let dir = cfg.dir.join(day);
            let text = if gzip {
                use std::io::Read;
                let mut s = String::new();
                flate2::read::GzDecoder::new(
                    std::fs::File::open(dir.join(format!("{o}.gz"))).unwrap(),
                )
                .read_to_string(&mut s)
                .unwrap();
                s
            } else {
                std::fs::read_to_string(dir.join(&o)).unwrap()
            };
            assert!(
                text.starts_with(&format!("{version:>9}")),
                "{}",
                &text[..80]
            );
            assert!(text.contains("ANN-MB-00"));
            assert!(text.contains("ZED-F9P"));
            assert!(text.contains("    1.5000"));
            // Conformité au format (enregistrements obligatoires de la version, colonnes…).
            let qc = gnss_engine::rinexqc::check_obs(&text);
            assert!(qc.conform, "RINEX {version} : {:?}", qc.findings);
            assert!(qc.systems.contains(&"R".to_string()), "{:?}", qc.systems);
            assert_eq!(qc.epochs, epochs.len());
            let back = gnss_engine::products::parse_rinex_obs(&text).unwrap();
            assert_eq!(back.epochs.len(), epochs.len());
            let first = &back.epochs[0];
            let orig = &epochs[0];
            assert_eq!(first.sats.len(), orig.sats.len());
            let (a, b) = (
                first.sats[0].signals[0].code.unwrap(),
                orig.sats[0].signals[0].code.unwrap(),
            );
            assert!((a - b).abs() < 1e-3, "{a} ≠ {b}");
            let nav_path = dir.join(if gzip { format!("{nv}.gz") } else { nv.clone() });
            assert!(nav_path.exists(), "{}", nav_path.display());
        }
    }

    /// Envoi d'une période fermée : chaque fichier par `rclone copyto` vers `dépôt/AAAAMMJJ/`,
    /// journal `push.jsonl`, erreurs rendues par fichier (doublure de rclone).
    #[cfg(unix)]
    #[tokio::test]
    async fn envoi_des_fichiers_fermes() {
        use std::os::unix::fs::PermissionsExt;
        let d = tempfile::tempdir().unwrap();
        let cloud = d.path().join("nuage");
        std::fs::create_dir_all(&cloud).unwrap();
        let bin = d.path().join("rclone");
        std::fs::write(
            &bin,
            format!(
                "#!/bin/sh\n[ \"$1\" = copyto ] || exit 2\ncase \"$3\" in refus:*) echo 'permission refusée' >&2; exit 1;; esac\nt=\"{}/${{3#essai:}}\"\nmkdir -p \"$(dirname \"$t\")\" && cp \"$2\" \"$t\"\n",
                cloud.display()
            ),
        )
        .unwrap();
        std::fs::set_permissions(&bin, std::fs::Permissions::from_mode(0o755)).unwrap();
        let f1 = d.path().join("A.rnx.gz");
        let f2 = d.path().join("B.rnx.gz");
        std::fs::write(&f1, b"obs").unwrap();
        std::fs::write(&f2, b"nav").unwrap();
        let errs = push_files(
            bin.to_str().unwrap(),
            "essai:depot/BASE",
            "20261106",
            &[f1.clone(), f2.clone()],
            d.path(),
        )
        .await;
        assert!(errs.is_empty(), "{errs:?}");
        assert_eq!(
            std::fs::read(cloud.join("depot/BASE/20261106/A.rnx.gz")).unwrap(),
            b"obs"
        );
        assert_eq!(
            std::fs::read(cloud.join("depot/BASE/20261106/B.rnx.gz")).unwrap(),
            b"nav"
        );
        let errs = push_files(
            bin.to_str().unwrap(),
            "refus:x",
            "20261106",
            &[f1],
            d.path(),
        )
        .await;
        assert_eq!(errs.len(), 1);
        assert!(errs[0].contains("permission refusée"), "{errs:?}");
        let j = std::fs::read_to_string(d.path().join(PUSH_JOURNAL)).unwrap();
        assert_eq!(j.lines().count(), 3);
        assert!(j.contains("\"ok\":false"));
    }
}

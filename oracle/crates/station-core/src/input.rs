//! Entrées : port série (lecture seule), TCP, rejeu de fichier, relais NTRIP.
//!
//! Un récepteur en sortie brute, tel que RTKBase le règle, est converti ici en RTCM 3 : MSM7 et
//! éphémérides (1019, 1020, 1042, 1046). u-blox : UBX RXM-RAWX et RXM-SFRBX ; Septentrio : SBF
//! MeasEpoch et trames de navigation brutes (GPSRawCA, GALRawINAV, GLORawCA, BDSRaw). La
//! conversion ne sert que si le flux ne porte pas déjà ses propres observations RTCM (5 s) ou
//! éphémérides (2 min).
//!
//! Aucune entrée n'écrit vers le récepteur : la configuration d'un récepteur est un autre module,
//! toujours prévisualisé et appliqué seulement sur confirmation.

use crate::sync::Recover;
use std::path::Path;
use std::time::Duration;

use gnss_codec::msm::decode_msm_header;
use gnss_codec::{Frame, Framer};
use tokio::io::AsyncReadExt;
use tokio::sync::mpsc;

use crate::config::Input;
use crate::state::{now_ms, PipelineHandle};

/// Connection identity travels with the frame, including while it waits in the queue.
pub type FrameTx = mpsc::Sender<(usize, u64, Frame)>;

const INPUT_TIMEOUT: Duration = Duration::from_secs(30);

/// User-agent des connexions de la station.
pub fn agent() -> String {
    format!("NTRIP RtkcStation/{}", env!("CARGO_PKG_VERSION"))
}

struct Sink<'a> {
    idx: usize,
    connection: u64,
    tx: &'a FrameTx,
    st: &'a PipelineHandle,
    framer: Framer,
    ubx: gnss_engine::ubx::Converter,
    sbf: gnss_engine::sbf::Converter,
    /// Encodeur MSM7 de la connexion : suit le décalage entier de cycles de chaque signal pour
    /// que la phase d'un récepteur brut reste émise quand elle s'éloigne du code.
    msm7: gnss_engine::obs::Msm7Encoder,
    native_obs_ms: i64,
    native_eph_ms: i64,
    rebroadcast_ms: i64,
}

/// Observations RTCM natives (MSM, anciens messages d'observation).
fn is_obs(t: u16) -> bool {
    (1071..=1137).contains(&t) || (1001..=1004).contains(&t) || (1009..=1012).contains(&t)
}

fn is_eph(t: u16) -> bool {
    matches!(t, 1019 | 1020 | 1041 | 1042 | 1044 | 1045 | 1046)
}

/// Trame d'une charge produite ici ; une charge trop longue est journalisée et écartée.
fn rtcm(payload: &[u8]) -> Option<Frame> {
    match gnss_codec::try_encode_frame(payload) {
        Ok(raw) => Some(Frame { raw }),
        Err(e) => {
            tracing::warn!(
                "message {} écarté : {e}",
                gnss_codec::frame::msg_type(payload)
            );
            None
        }
    }
}

fn eph_payload(e: &gnss_engine::eph::Ephemeris) -> Option<Vec<u8>> {
    match e {
        gnss_engine::eph::Ephemeris::Kepler(k) => gnss_engine::eph::to_rtcm(k),
        gnss_engine::eph::Ephemeris::Glonass(g) => gnss_engine::eph::to_rtcm_glonass(g),
    }
}

impl Sink<'_> {
    fn new<'a>(idx: usize, tx: &'a FrameTx, st: &'a PipelineHandle) -> Sink<'a> {
        Sink {
            idx,
            connection: st.recover().inputs[idx].connections,
            tx,
            st,
            framer: Framer::new(),
            ubx: gnss_engine::ubx::Converter::new(0),
            sbf: gnss_engine::sbf::Converter::new(0),
            msm7: gnss_engine::obs::Msm7Encoder::new(),
            native_obs_ms: i64::MIN / 2,
            native_eph_ms: i64::MIN / 2,
            rebroadcast_ms: i64::MIN / 2,
        }
    }

    /// Trames RTCM tirées des données brutes (UBX, SBF), s'il y en a et si le flux n'en porte pas
    /// d'équivalent ; rend aussi les formats bruts vus.
    fn convert_raw(&mut self, data: &[u8], native: &[Frame]) -> (Vec<Frame>, bool, bool) {
        let now = now_ms();
        for f in native {
            let t = f.msg_type();
            if is_obs(t) {
                self.native_obs_ms = now;
            }
            if is_eph(t) {
                self.native_eph_ms = now;
            }
        }
        // Flux sans RXM-RAWX (observations natives en RTCM, éphémérides en SFRBX) : l'horloge du
        // système date les messages de navigation.
        self.ubx.time_hint = Some(gnss_engine::time::Epoch::from_unix_utc(now as f64 / 1000.0));
        let mut out = self.ubx.push(data);
        let from_sbf = self.sbf.push(data);
        let (ubx, sbf) = (!out.epochs.is_empty(), !from_sbf.epochs.is_empty());
        out.epochs.extend(from_sbf.epochs);
        out.ephemerides.extend(from_sbf.ephemerides);
        let mut v = Vec::new();
        if now - self.native_obs_ms > 5_000 {
            for e in &out.epochs {
                v.extend(self.msm7.encode(e, 0).iter().filter_map(|p| rtcm(p)));
            }
        }
        if now - self.native_eph_ms > 120_000 {
            v.extend(
                out.ephemerides
                    .iter()
                    .filter_map(eph_payload)
                    .filter_map(|p| rtcm(&p)),
            );
            // Rediffusion des éphémérides connues chaque minute (rovers qui arrivent, hub).
            if !out.epochs.is_empty() && now - self.rebroadcast_ms >= 60_000 {
                self.rebroadcast_ms = now;
                v.extend(
                    self.ubx
                        .ephemerides()
                        .chain(self.sbf.ephemerides())
                        .filter_map(eph_payload)
                        .filter_map(|p| rtcm(&p)),
                );
            }
        }
        (v, ubx, sbf)
    }
}

impl Sink<'_> {
    /// Pousse des octets ; rend les trames extraites (et converties des données brutes) après les avoir
    /// transmises.
    async fn push(&mut self, data: &[u8]) -> Result<Vec<Frame>, ()> {
        self.framer.push(data);
        let mut frames = self.framer.drain_frames();
        let (converted, ubx, sbf) = self.convert_raw(data, &frames);
        let used = !converted.is_empty();
        frames.extend(converted);
        {
            let mut s = self.st.recover();
            let i = &mut s.inputs[self.idx];
            i.bytes += data.len() as u64;
            i.frames += frames.len() as u64;
            // Flux brut (UBX, SBF) : ses octets ne sont pas du RTCM perdu ; on compte les trames
            // brutes corrompues à la place.
            if self.sbf.meas > 0 {
                i.crc_errors = self.sbf.deframer.crc_errors;
                i.discarded_bytes = 0;
            } else if self.ubx.rawx > 0 {
                i.crc_errors = self.ubx.deframer.checksum_errors;
                i.discarded_bytes = 0;
            } else {
                i.crc_errors = self.framer.crc_errors;
                i.discarded_bytes = self.framer.discarded;
            }
            if used && ubx {
                i.ubx = true;
            }
            if used && sbf {
                i.sbf = true;
            }
            if let Some(h) = self.sbf.health.take().or_else(|| self.ubx.health.take()) {
                if h.antenna == gnss_engine::rxhealth::Antenna::Ok {
                    i.antenna_seen_ok = true;
                }
                i.rx_health = Some(h);
                i.rx_health_ms = Some(now_ms());
            }
            if !frames.is_empty() {
                i.last_frame_ms = Some(now_ms());
                i.state = "receiving";
                i.last_error = None;
            }
        }
        for f in &frames {
            self.tx
                .send((self.idx, self.connection, f.clone()))
                .await
                .map_err(|_| ())?;
        }
        Ok(frames)
    }
}

fn set_state(st: &PipelineHandle, idx: usize, state: &'static str, err: Option<String>) {
    let mut s = st.recover();
    let i = &mut s.inputs[idx];
    if i.state != state {
        i.state_since_ms = Some(crate::state::now_ms());
    }
    i.state = state;
    if err.is_some() {
        i.last_error = err;
    }
}

/// Fait vivre une entrée : connexion, lecture, reprise en cas d'erreur (2 s à 30 s).
pub async fn run(
    idx: usize,
    input: Input,
    base: std::path::PathBuf,
    tx: FrameTx,
    st: PipelineHandle,
) {
    let mut wait = Duration::from_secs(2);
    // Récepteur série débranché : pas une panne. L'entrée attend son retour (état `absent`,
    // sans alerte) et reprend dès qu'il est rebranché, à chaud comme à froid.
    let serial_dev = match &input {
        Input::Serial { device, .. } => Some(std::path::PathBuf::from(device)),
        _ => None,
    };
    let mut absent = false;
    // Secours par le récepteur d'une autre chaîne : pas de connexion, pas d'erreur ; l'entrée suit
    // simplement ce que l'autre chaîne reçoit de son récepteur.
    if let Input::Chain { id } = &input {
        return follow_chain(idx, id, &tx, &st).await;
    }
    loop {
        if let Some(dev) = &serial_dev {
            if !dev.exists() {
                if !absent {
                    tracing::info!(
                        "entrée {} : récepteur débranché, la chaîne reprendra dès son retour",
                        input.label()
                    );
                    set_state(
                        &st,
                        idx,
                        "absent",
                        Some(
                            "récepteur débranché : la chaîne reprend seule dès qu'il est rebranché"
                                .into(),
                        ),
                    );
                    absent = true;
                }
                tokio::time::sleep(Duration::from_secs(1)).await;
                if tx.is_closed() {
                    return;
                }
                continue;
            }
            if absent {
                tracing::info!("entrée {} : récepteur branché", input.label());
                absent = false;
                wait = Duration::from_secs(2);
                // Le temps que le système finisse d'installer le port.
                tokio::time::sleep(Duration::from_millis(800)).await;
            }
        }
        set_state(&st, idx, "connecting", None);
        st.recover().inputs[idx].connections += 1;
        let started = std::time::Instant::now();
        let r = session(idx, &input, &base, &tx, &st).await;
        if tx.is_closed() {
            return;
        }
        // Débranché en marche : on retourne attendre son retour, sans erreur.
        if serial_dev.as_ref().is_some_and(|d| !d.exists()) {
            continue;
        }
        let msg = match r {
            Ok(()) => "fin de flux".to_string(),
            Err(e) => format!("{e:#}"),
        };
        tracing::warn!("entrée {} : {msg}", input.label());
        set_state(&st, idx, "error", Some(msg));
        if started.elapsed() > Duration::from_secs(60) {
            wait = Duration::from_secs(2);
        }
        tokio::time::sleep(wait).await;
        wait = (wait * 2).min(Duration::from_secs(30));
    }
}

/// Trames brutes du récepteur de la chaîne `id` (registre [`crate::raw_tx`]), transmises telles
/// quelles. Silence de plus de 5 s : « attend des données », sans erreur (l'autre chaîne dit déjà
/// pourquoi son récepteur se tait).
async fn follow_chain(idx: usize, id: &str, tx: &FrameTx, st: &PipelineHandle) {
    use tokio::sync::broadcast::error::RecvError;
    let mut rx = crate::raw_tx(id).subscribe();
    set_state(st, idx, "waiting_data", None);
    loop {
        match tokio::time::timeout(Duration::from_secs(5), rx.recv()).await {
            Err(_) => {
                let mut s = st.recover();
                let i = &mut s.inputs[idx];
                if i.state != "waiting_data" {
                    i.state = "waiting_data";
                    i.last_error = Some(format!("le récepteur de la chaîne {id} n'émet pas"));
                }
            }
            Ok(Err(RecvError::Lagged(n))) => {
                st.recover().inputs[idx].discarded_bytes += n;
            }
            Ok(Err(RecvError::Closed)) => return,
            Ok(Ok(f)) => {
                {
                    let mut s = st.recover();
                    let i = &mut s.inputs[idx];
                    i.bytes += f.raw.len() as u64;
                    i.frames += 1;
                    i.last_frame_ms = Some(now_ms());
                    i.state = "receiving";
                    i.last_error = None;
                }
                // Followed chains do not yet expose their upstream connection identity.
                if tx.send((idx, 0, f)).await.is_err() {
                    return;
                }
            }
        }
    }
}

async fn session(
    idx: usize,
    input: &Input,
    base: &Path,
    tx: &FrameTx,
    st: &PipelineHandle,
) -> anyhow::Result<()> {
    let mut sink = Sink::new(idx, tx, st);
    let mut buf = vec![0u8; 8192];
    match input {
        Input::Chain { .. } => unreachable!("entrée suivie par follow_chain"),
        Input::Serial { device, baud, .. } => {
            use tokio_serial::SerialPortBuilderExt;
            let mut port = tokio_serial::new(device, *baud).open_native_async()?;
            read_loop(&mut port, &mut sink, &mut buf).await
        }
        Input::Tcp { address, .. } => {
            let mut s = tokio::time::timeout(
                Duration::from_secs(10),
                tokio::net::TcpStream::connect(address),
            )
            .await
            .map_err(|_| anyhow::anyhow!("délai de connexion dépassé"))??;
            read_loop(&mut s, &mut sink, &mut buf).await
        }
        Input::Ntrip {
            host,
            port,
            mountpoint,
            user,
            secret,
            tls,
            ca_file,
            ..
        } => {
            let mut ep = ntrip::Endpoint::new(host.clone(), *port);
            if *tls {
                ep = ep.with_tls(crate::config::tls_ca(base, ca_file)?);
            }
            if let Some(pw) = secret.load(base)? {
                ep = ep.with_auth(user.clone().unwrap_or_default(), pw);
            }
            ep.agent = Some(agent());
            let mut c = ntrip::Client::connect(&ep, mountpoint, ntrip::Version::V2, None).await?;
            loop {
                let n = tokio::time::timeout(INPUT_TIMEOUT, c.read(&mut buf))
                    .await
                    .map_err(|_| anyhow::anyhow!("aucune donnée depuis 30 s"))??;
                if n == 0 {
                    return Ok(());
                }
                sink.push(&buf[..n])
                    .await
                    .map_err(|_| anyhow::anyhow!("arrêt"))?;
            }
        }
        Input::File {
            path,
            realtime,
            repeat,
            ..
        } => {
            let p = if path.is_absolute() {
                path.clone()
            } else {
                base.join(path)
            };
            loop {
                let mut f = tokio::fs::File::open(&p).await?;
                let mut since_pause = 0usize;
                let mut pass_bytes = 0usize;
                loop {
                    let n = f.read(&mut buf).await?;
                    if n == 0 {
                        break;
                    }
                    pass_bytes += n;
                    if !*realtime {
                        sink.push(&buf[..n])
                            .await
                            .map_err(|_| anyhow::anyhow!("arrêt"))?;
                        continue;
                    }
                    // Petites tranches : la pause d'une seconde tombe juste après la fin d'époque.
                    for chunk in buf[..n].chunks(256) {
                        let frames = sink
                            .push(chunk)
                            .await
                            .map_err(|_| anyhow::anyhow!("arrêt"))?;
                        for fr in &frames {
                            since_pause += 1;
                            // Le dernier MSM d'une époque porte « multiple message » à 0.
                            let end_of_epoch = decode_msm_header(fr.payload())
                                .map(|h| !h.multiple_message)
                                .unwrap_or(false);
                            if end_of_epoch || since_pause >= 200 {
                                tokio::time::sleep(Duration::from_secs(1)).await;
                                since_pause = 0;
                            }
                        }
                    }
                }
                if !*repeat {
                    // Reste « silencieux » sans reboucler.
                    std::future::pending::<()>().await;
                }
                // A replay pass is a new byte stream, not a continuation of a truncated tail.
                st.recover().inputs[idx].connections += 1;
                sink = Sink::new(idx, tx, st);
                if pass_bytes == 0 {
                    // Fichier vide : relire aussitôt ferait tourner la boucle à vide.
                    tokio::time::sleep(Duration::from_secs(1)).await;
                }
            }
        }
    }
}

async fn read_loop<R: tokio::io::AsyncRead + Unpin>(
    r: &mut R,
    sink: &mut Sink<'_>,
    buf: &mut [u8],
) -> anyhow::Result<()> {
    loop {
        let n = tokio::time::timeout(INPUT_TIMEOUT, r.read(buf))
            .await
            .map_err(|_| anyhow::anyhow!("aucune donnée depuis 30 s"))??;
        if n == 0 {
            return Ok(());
        }
        sink.push(&buf[..n])
            .await
            .map_err(|_| anyhow::anyhow!("arrêt"))?;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::state::{InputStatus, PipelineStatus};
    use std::sync::{Arc, Mutex};

    #[tokio::test]
    async fn queued_frames_keep_their_session_and_fragments_do_not_cross_reconnect() {
        let st = Arc::new(Mutex::new(PipelineStatus {
            id: "test-input-session".into(),
            position_declared: false,
            active_input: None,
            inputs: vec![InputStatus::new("local fixture".into())],
            outputs: vec![],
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
        }));
        let (tx, mut rx) = mpsc::channel(8);
        let raw = gnss_codec::frame::encode_frame(&[0xff, 0xe0, 0x01, 0x02, 0x03]);
        st.lock().unwrap().inputs[0].connections = 1;
        {
            let mut first = Sink::new(0, &tx, &st);
            first.push(&raw).await.unwrap();
            first.push(&raw[..4]).await.unwrap();
        }
        st.lock().unwrap().inputs[0].connections = 2;
        {
            let mut second = Sink::new(0, &tx, &st);
            second.push(&raw[4..]).await.unwrap();
            second.push(&raw).await.unwrap();
        }
        // Drain only after reconnect: consulting the current status would wrongly label both 2.
        let first = rx.try_recv().unwrap();
        let second = rx.try_recv().unwrap();
        assert_eq!((first.0, first.1, first.2.raw), (0, 1, raw.clone()));
        assert_eq!((second.0, second.1, second.2.raw), (0, 2, raw));
        assert!(rx.try_recv().is_err());
    }
}

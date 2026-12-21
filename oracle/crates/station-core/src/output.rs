//! Sorties : source NTRIP (règles du document 7), serveur TCP et fichiers horaires (Master).

use crate::sync::Recover;
use std::path::PathBuf;
use std::sync::Arc;
use std::time::{Duration, Instant};

use bytes::Bytes;
use tokio::io::AsyncWriteExt;
use tokio::sync::broadcast;
use tokio::sync::broadcast::error::RecvError;

use crate::backoff::{classify, jitter, Backoff, Cause};
use crate::config::{AntennaProfile, Output, StationRewrite};
use crate::input::agent;
use crate::rinex;
use crate::state::{now_ms, PipelineHandle};

/// Une source sans données pendant ce délai se déconnecte (le caster la couperait à 60 s).
const IDLE_DISCONNECT: Duration = Duration::from_secs(30);
const WRITE_TIMEOUT: Duration = Duration::from_secs(15);

pub(crate) fn with<F: FnOnce(&mut crate::state::OutputStatus)>(
    st: &PipelineHandle,
    idx: usize,
    f: F,
) {
    let mut s = st.recover();
    f(&mut s.outputs[idx]);
}

pub async fn run(
    idx: usize,
    out: Output,
    station: Option<StationRewrite>,
    base: PathBuf,
    tx: broadcast::Sender<Bytes>,
    st: PipelineHandle,
) {
    let name = st.recover().id.clone();
    match out {
        Output::Ntrip {
            host,
            port,
            mountpoint,
            version,
            user,
            secret,
            drop_types,
            keep_types,
            antenna,
            tls,
            ca_file,
            ..
        } => {
            let shaper = Shaper::new(drop_types, keep_types, antenna, station.as_ref());
            let ca = if tls {
                match crate::config::tls_ca(&base, &ca_file) {
                    Ok(c) => Some(c),
                    Err(e) => {
                        with(&st, idx, |o| {
                            o.state = "error";
                            o.last_error = Some(format!("{e:#}"));
                        });
                        return;
                    }
                }
            } else {
                None
            };
            let password = match secret.load(&base) {
                Ok(p) => p,
                Err(e) => {
                    with(&st, idx, |o| {
                        o.state = "error";
                        o.last_error = Some(format!("{e:#}"));
                    });
                    return;
                }
            };
            let mut ep = ntrip::Endpoint::new(host, port);
            if let Some(ca) = ca {
                ep = ep.with_tls(ca);
            }
            if let Some(pw) = password {
                // NTRIP v2 : utilisateur requis par RTK Community et la plupart des casters ; sans
                // utilisateur déclaré, le point de montage (convention de source.auth).
                ep = ep.with_auth(source_user(user, &mountpoint), pw);
            }
            ep.agent = Some(agent());
            let v = if version == 1 {
                ntrip::Version::V1
            } else {
                ntrip::Version::V2
            };
            ntrip_source(idx, ep, mountpoint, v, shaper, tx, st).await
        }
        Output::TcpServer {
            listen,
            max_clients,
            ..
        } => tcp_server(idx, listen, max_clients, tx, st).await,
        Output::NtripCaster {
            listen,
            mountpoint,
            user,
            secret,
            max_clients,
            ..
        } => {
            let auth = match (user, secret.load(&base)) {
                (Some(u), Ok(Some(p))) => Some((u, p)),
                (None, _) => None,
                (Some(_), Ok(None)) => None,
                (Some(_), Err(e)) => {
                    with(&st, idx, |o| {
                        o.state = "error";
                        o.last_error = Some(format!("{e:#}"));
                    });
                    return;
                }
            };
            // Position publiée au dixième de degré seulement (environ 10 km).
            let approx = station.as_ref().and_then(|s| s.position_ecef()).map(|e| {
                let l = gnss_codec::geo::ecef_to_llh(gnss_codec::geo::Ecef {
                    x: e[0],
                    y: e[1],
                    z: e[2],
                });
                ((l.lat * 10.0).round() / 10.0, (l.lon * 10.0).round() / 10.0)
            });
            crate::localcaster::run(
                idx,
                crate::localcaster::Settings {
                    listen,
                    mountpoint,
                    auth,
                    max_clients,
                    name: name.clone(),
                    approx,
                },
                tx,
                st,
            )
            .await
        }
        Output::Serial { device, baud, .. } => serial_out(idx, device, baud, tx, st).await,
        Output::File { dir, keep_days, .. } => {
            let dir = if dir.is_absolute() {
                dir
            } else {
                base.join(dir)
            };
            files(idx, dir, keep_days, tx, st).await
        }
        Output::Rinex {
            dir,
            version,
            period,
            interval_s,
            keep_days,
            gzip,
            hatanaka,
            marker,
            push,
            ..
        } => {
            let dir = if dir.is_absolute() {
                dir
            } else {
                base.join(dir)
            };
            let cfg = rinex::Settings {
                dir,
                version: version.parse().unwrap_or(4.02),
                period,
                interval_s,
                keep_days,
                gzip,
                hatanaka,
                push,
                marker: marker.unwrap_or_else(|| rinex::marker_from(&name)),
                station,
            };
            rinex::run(idx, cfg, tx, st).await
        }
    }
}

/// Mise en forme propre à un caster : filtre de types et antenne présentée (ADVNULLANTENNA pour
/// Centipède, antenne réelle pour le hub). Les autres trames passent telles quelles.
#[derive(Debug, Clone, Default)]
pub struct Shaper {
    drop_types: Vec<u16>,
    keep_types: Vec<u16>,
    null_antenna: bool,
    /// Centre de phase L1 − ARP, [nord, est, haut] en mètres (sorties ADVNULLANTENNA).
    pco_l1_neu_m: Option<[f64; 3]>,
}

pub const NULL_ANTENNA: &str = "ADVNULLANTENNA";

impl Shaper {
    pub fn new(
        drop_types: Vec<u16>,
        keep_types: Vec<u16>,
        antenna: AntennaProfile,
        station: Option<&StationRewrite>,
    ) -> Self {
        Self {
            drop_types,
            keep_types,
            null_antenna: antenna == AntennaProfile::Null,
            pco_l1_neu_m: station
                .and_then(|s| s.antenna_pco_l1_neu_mm)
                .map(|v| [v[0] / 1000.0, v[1] / 1000.0, v[2] / 1000.0]),
        }
    }

    /// Trame à envoyer à ce caster, ou rien si elle est filtrée.
    pub fn apply(&self, frame: &Bytes) -> Option<Bytes> {
        if frame.len() < 8 {
            return Some(frame.clone());
        }
        let len = (((frame[1] & 0x03) as usize) << 8) | frame[2] as usize;
        if frame.len() < len + 6 {
            return Some(frame.clone());
        }
        let payload = &frame[3..3 + len];
        let t = gnss_codec::frame::msg_type(payload);
        if self.drop_types.contains(&t)
            || (!self.keep_types.is_empty() && !self.keep_types.contains(&t))
        {
            return None;
        }
        if !self.null_antenna {
            return Some(frame.clone());
        }
        let out = match t {
            1005 | 1006 => {
                let mut p = gnss_codec::station::decode_1005(payload)?;
                if let Some([n, e, u]) = self.pco_l1_neu_m {
                    let d = enu_to_ecef_delta([p.x, p.y, p.z], [e, n, u]);
                    p.x += d[0];
                    p.y += d[1];
                    p.z += d[2];
                }
                if p.antenna_height.is_some() {
                    p.antenna_height = Some(0.0);
                }
                gnss_codec::station::encode_1005(&p)
            }
            1033 => {
                let mut i = gnss_codec::station::decode_1033(payload)?;
                i.antenna = NULL_ANTENNA.into();
                i.antenna_serial = String::new();
                i.antenna_setup_id = 0;
                gnss_codec::station::encode_1033(&i)
            }
            1007 | 1008 => encode_1008(t, crate::pipeline::station_id_of(payload).unwrap_or(0)),
            _ => return Some(frame.clone()),
        };
        Some(Bytes::from(gnss_codec::encode_frame(&out)))
    }
}

/// 1007/1008 « ADVNULLANTENNA » (numéro de série vide pour la 1008).
fn encode_1008(t: u16, station_id: u16) -> Vec<u8> {
    let mut w = gnss_codec::bits::BitWriter::new();
    w.u(t as u64, 12);
    w.u(station_id as u64, 12);
    w.u(NULL_ANTENNA.len() as u64, 8);
    for c in NULL_ANTENNA.bytes() {
        w.u(c as u64, 8);
    }
    w.u(0, 8);
    if t == 1008 {
        w.u(0, 8);
    }
    w.into_bytes()
}

/// Composantes ECEF d'un vecteur [est, nord, haut] au point `p` (ECEF).
fn enu_to_ecef_delta(p: [f64; 3], enu: [f64; 3]) -> [f64; 3] {
    let g = gnss_codec::geo::ecef_to_llh(gnss_codec::geo::Ecef {
        x: p[0],
        y: p[1],
        z: p[2],
    });
    let (sl, cl) = g.lat.to_radians().sin_cos();
    let (so, co) = g.lon.to_radians().sin_cos();
    let [e, n, u] = enu;
    [
        -so * e - sl * co * n + cl * co * u,
        co * e - sl * so * n + cl * so * u,
        cl * n + sl * u,
    ]
}

/// Attend la première trame : une source ne se connecte que si elle a quelque chose à envoyer.
async fn first_frame(rx: &mut broadcast::Receiver<Bytes>, shaper: &Shaper) -> Option<Bytes> {
    loop {
        match rx.recv().await {
            Ok(b) => {
                if let Some(b) = shaper.apply(&b) {
                    return Some(b);
                }
            }
            Err(RecvError::Lagged(_)) => continue,
            Err(RecvError::Closed) => return None,
        }
    }
}

async fn ntrip_source(
    idx: usize,
    ep: ntrip::Endpoint,
    mountpoint: String,
    version: ntrip::Version,
    shaper: Shaper,
    tx: broadcast::Sender<Bytes>,
    st: PipelineHandle,
) {
    let mut backoff = Backoff::new();
    loop {
        with(&st, idx, |o| {
            o.state = "waiting_data";
            o.next_retry_ms = None;
        });
        let mut rx = tx.subscribe();
        let Some(first) = first_frame(&mut rx, &shaper).await else {
            return;
        };
        with(&st, idx, |o| o.state = "connecting");
        let cause = match ntrip::Source::connect(&ep, &mountpoint, version).await {
            Err(e) => {
                with(&st, idx, |o| o.last_error = Some(e.to_string()));
                classify(&e)
            }
            Ok(mut src) => {
                let since = Instant::now();
                with(&st, idx, |o| {
                    o.state = "connected";
                    o.connected_since_ms = Some(now_ms());
                    o.sessions += 1;
                    o.conflict_hint = false;
                    o.last_error = None;
                });
                tracing::info!("source {}:{}/{mountpoint} reliée", ep.host, ep.port);
                let end = session(idx, &mut src, first, &mut rx, &shaper, &st).await;
                with(&st, idx, |o| {
                    o.connected_since_ms = None;
                    o.last_error = Some(end.clone());
                });
                tracing::warn!("source {}:{}/{mountpoint} : {end}", ep.host, ep.port);
                backoff.session_ended(since.elapsed());
                Cause::Disconnect
            }
        };
        drop(rx);
        let d = backoff.next(cause, jitter());
        let state = match cause {
            Cause::Disconnect => "retry",
            Cause::Conflict => "conflict",
            Cause::Unauthorized => "auth_refused",
            Cause::NotFound => "not_found",
        };
        with(&st, idx, |o| {
            o.state = state;
            o.next_retry_ms = Some(now_ms() + d.wait.as_millis() as i64);
            o.conflict_hint = d.conflict_hint;
        });
        if d.conflict_hint {
            tracing::warn!(
                "{mountpoint} : refus 409 depuis plus de 75 s, une autre machine alimente sans doute ce point de montage"
            );
        }
        tokio::time::sleep(d.wait).await;
    }
}

async fn session(
    idx: usize,
    src: &mut ntrip::Source,
    first: Bytes,
    rx: &mut broadcast::Receiver<Bytes>,
    shaper: &Shaper,
    st: &PipelineHandle,
) -> String {
    let mut next = Some(first);
    loop {
        let b = match next.take() {
            Some(b) => b,
            None => match tokio::time::timeout(IDLE_DISCONNECT, rx.recv()).await {
                Err(_) => return "plus de données à envoyer depuis 30 s".into(),
                Ok(Err(RecvError::Closed)) => return "arrêt".into(),
                Ok(Err(RecvError::Lagged(n))) => {
                    with(st, idx, |o| o.lagged_frames += n);
                    continue;
                }
                Ok(Ok(b)) => match shaper.apply(&b) {
                    Some(b) => b,
                    None => continue,
                },
            },
        };
        match tokio::time::timeout(WRITE_TIMEOUT, src.send(&b)).await {
            Err(_) => return "écriture bloquée depuis 15 s".into(),
            Ok(Err(e)) => return format!("coupure : {e}"),
            Ok(Ok(())) => with(st, idx, |o| {
                o.bytes_sent += b.len() as u64;
                o.frames_sent += 1;
            }),
        }
    }
}

async fn tcp_server(
    idx: usize,
    listen: String,
    max_clients: usize,
    tx: broadcast::Sender<Bytes>,
    st: PipelineHandle,
) {
    let l = match tokio::net::TcpListener::bind(&listen).await {
        Ok(l) => l,
        Err(e) => {
            with(&st, idx, |o| {
                o.state = "error";
                o.last_error = Some(format!("écoute sur {listen} : {e}"));
            });
            return;
        }
    };
    with(&st, idx, |o| o.state = "listening");
    let clients = Arc::new(std::sync::atomic::AtomicUsize::new(0));
    loop {
        let (mut sock, peer) = match l.accept().await {
            Ok(c) => c,
            Err(e) => {
                // EMFILE, ENOBUFS… : réessayer aussitôt ferait tourner la boucle à vide.
                tracing::warn!("serveur TCP {listen} : accept : {e}");
                tokio::time::sleep(std::time::Duration::from_millis(500)).await;
                continue;
            }
        };
        if clients.load(std::sync::atomic::Ordering::SeqCst) >= max_clients {
            drop(sock);
            continue;
        }
        let n = clients.fetch_add(1, std::sync::atomic::Ordering::SeqCst) + 1;
        with(&st, idx, |o| {
            o.clients = n;
            o.sessions += 1;
        });
        tracing::info!("serveur tcp {listen} : client {peer}");
        let mut rx = tx.subscribe();
        let st2 = st.clone();
        let clients2 = clients.clone();
        tokio::spawn(async move {
            loop {
                let b = match rx.recv().await {
                    Ok(b) => b,
                    Err(RecvError::Lagged(n)) => {
                        with(&st2, idx, |o| o.lagged_frames += n);
                        continue;
                    }
                    Err(RecvError::Closed) => break,
                };
                match tokio::time::timeout(WRITE_TIMEOUT, sock.write_all(&b)).await {
                    Ok(Ok(())) => with(&st2, idx, |o| {
                        o.bytes_sent += b.len() as u64;
                        o.frames_sent += 1;
                    }),
                    _ => break,
                }
            }
            let n = clients2.fetch_sub(1, std::sync::atomic::Ordering::SeqCst) - 1;
            with(&st2, idx, |o| o.clients = n);
        });
    }
}

/// Sortie RTCM sur un port série (radio UHF, câble) : réouverture toutes les 5 s en cas d'erreur.
async fn serial_out(
    idx: usize,
    device: String,
    baud: u32,
    tx: broadcast::Sender<Bytes>,
    st: PipelineHandle,
) {
    use tokio_serial::SerialPortBuilderExt;
    loop {
        let mut port = match tokio_serial::new(&device, baud).open_native_async() {
            Ok(p) => p,
            Err(e) => {
                with(&st, idx, |o| {
                    o.state = "retry";
                    o.last_error = Some(format!("ouverture de {device} : {e}"));
                });
                tokio::time::sleep(std::time::Duration::from_secs(5)).await;
                continue;
            }
        };
        with(&st, idx, |o| {
            o.state = "writing";
            o.last_error = None;
            o.sessions += 1;
        });
        let mut rx = tx.subscribe();
        loop {
            let b = match rx.recv().await {
                Ok(b) => b,
                Err(RecvError::Lagged(n)) => {
                    with(&st, idx, |o| o.lagged_frames += n);
                    continue;
                }
                Err(RecvError::Closed) => return,
            };
            match tokio::time::timeout(WRITE_TIMEOUT, port.write_all(&b)).await {
                Ok(Ok(())) => with(&st, idx, |o| {
                    o.bytes_sent += b.len() as u64;
                    o.frames_sent += 1;
                }),
                Ok(Err(e)) => {
                    with(&st, idx, |o| {
                        o.state = "retry";
                        o.last_error = Some(format!("écriture sur {device} : {e}"));
                    });
                    break;
                }
                // Port bloqué (contrôle de flux, radio pleine) : la trame est perdue, pas le port.
                Err(_) => with(&st, idx, |o| o.lagged_frames += 1),
            }
        }
        tokio::time::sleep(std::time::Duration::from_secs(5)).await;
    }
}

/// Fichiers horaires `<dossier>/AAAAMMJJ/HH.rtcm3`, purge des jours au-delà de `keep_days`.
async fn files(
    idx: usize,
    dir: PathBuf,
    keep_days: u32,
    tx: broadcast::Sender<Bytes>,
    st: PipelineHandle,
) {
    let mut rx = tx.subscribe();
    let mut current: Option<(String, tokio::fs::File)> = None;
    let mut last_purge = String::new();
    loop {
        let b = match rx.recv().await {
            Ok(b) => b,
            Err(RecvError::Lagged(n)) => {
                with(&st, idx, |o| o.lagged_frames += n);
                continue;
            }
            Err(RecvError::Closed) => return,
        };
        let now = horodate::Horodate::now();
        let day = now.format("%Y%m%d");
        let name = format!("{day}/{}.rtcm3", now.format("%H"));
        if current.as_ref().map(|c| &c.0) != Some(&name) {
            let path = dir.join(&name);
            let target = path.clone();
            let opened = tokio::task::spawn_blocking(move || crate::archive_dir::append(&target))
                .await
                .map_err(std::io::Error::other)
                .and_then(|result| result)
                .map(tokio::fs::File::from_std);
            match opened {
                Ok(f) => {
                    current = Some((name.clone(), f));
                    with(&st, idx, |o| {
                        o.state = "writing";
                        o.last_error = None;
                    });
                }
                Err(e) => {
                    with(&st, idx, |o| {
                        o.state = "error";
                        o.last_error = Some(format!("{}: {e}", path.display()));
                    });
                    current = None;
                    continue;
                }
            }
            if last_purge != day {
                last_purge = day.clone();
                purge(&dir, keep_days, now).await;
            }
        }
        if let Some((_, f)) = current.as_mut() {
            if let Err(e) = f.write_all(&b).await {
                with(&st, idx, |o| {
                    o.state = "error";
                    o.last_error = Some(e.to_string());
                });
                current = None;
            } else {
                with(&st, idx, |o| {
                    o.bytes_sent += b.len() as u64;
                    o.frames_sent += 1;
                });
            }
        }
    }
}

pub(crate) async fn purge(dir: &std::path::Path, keep_days: u32, now: horodate::Horodate) {
    purge_limited(dir, keep_days, now, 16_384, 32, 4096).await;
}

async fn purge_limited(
    dir: &std::path::Path,
    keep_days: u32,
    now: horodate::Horodate,
    entry_budget: usize,
    day_budget: usize,
    file_budget: usize,
) {
    let limit = (now - horodate::Duration::days(keep_days as i64))
        .format("%Y%m%d")
        .to_string();
    #[cfg(target_os = "linux")]
    let directory = match crate::archive_dir::open(dir) {
        Ok(directory) => directory,
        Err(_) => return,
    };
    #[cfg(target_os = "linux")]
    let anchored = crate::archive_dir::anchor(&directory);
    #[cfg(target_os = "linux")]
    let dir = anchored.as_path();
    let Ok(mut rd) = tokio::fs::read_dir(dir).await else {
        return;
    };
    let mut examined = 0;
    #[cfg(target_os = "linux")]
    let mut days = 0;
    #[cfg(not(target_os = "linux"))]
    let days = 0;
    while let Ok(Some(e)) = rd.next_entry().await {
        if examined == entry_budget || days == day_budget {
            tracing::warn!("[archives] purge partielle : budget de parcours atteint");
            break;
        }
        examined += 1;
        let n = e.file_name().to_string_lossy().to_string();
        if n.len() == 8
            && n.bytes().all(|c| c.is_ascii_digit())
            && horodate::parse_date(&n, "%Y%m%d").is_ok()
            && n < limit
            && e.file_type().await.is_ok_and(|kind| kind.is_dir())
        {
            #[cfg(target_os = "linux")]
            {
                days += 1;
                let Ok(parent) = directory.try_clone() else {
                    break;
                };
                let name = e.file_name();
                let result = tokio::task::spawn_blocking(move || {
                    crate::archive_dir::remove_flat_day(&parent, &name, file_budget)
                })
                .await;
                if !matches!(result, Ok(Ok(()))) {
                    tracing::warn!("[archives] jour conserve ou purge interrompue : {n}");
                }
            }
            #[cfg(not(target_os = "linux"))]
            {
                let _ = file_budget;
                tracing::warn!("[archives] purge automatique reservee a Linux");
                return;
            }
        }
    }
}

/// Utilisateur d'une source NTRIP : celui déclaré, sinon le point de montage.
pub fn source_user(user: Option<String>, mountpoint: &str) -> String {
    user.filter(|u| !u.trim().is_empty())
        .unwrap_or_else(|| mountpoint.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    use gnss_codec::station::{
        decode_1005, decode_1033, encode_1005, encode_1033, ReceiverInfo, StationPosition,
    };

    #[cfg(target_os = "linux")]
    #[tokio::test]
    async fn purge_limites_parcours_et_jours() {
        let root = tempfile::tempdir().unwrap();
        for day in ["20200101", "20200102", "20200103"] {
            std::fs::create_dir(root.path().join(day)).unwrap();
            std::fs::write(root.path().join(day).join("a"), b"a").unwrap();
        }
        let now = horodate::Horodate::parse_from_rfc3339("2026-11-07T12:00:00Z").unwrap();
        purge_limited(root.path(), 7, now, 0, 3, 1).await;
        assert_eq!(std::fs::read_dir(root.path()).unwrap().count(), 3);
        purge_limited(root.path(), 7, now, 10, 1, 1).await;
        assert_eq!(std::fs::read_dir(root.path()).unwrap().count(), 2);
        purge_limited(root.path(), 7, now, 10, 3, 1).await;
        assert_eq!(std::fs::read_dir(root.path()).unwrap().count(), 0);
    }

    #[cfg(target_os = "linux")]
    #[tokio::test]
    async fn purge_refuse_racine_liee_et_preserve_entrees_hors_jours() {
        let root = tempfile::tempdir().unwrap();
        let archives = root.path().join("archives");
        let outside = root.path().join("outside");
        std::fs::create_dir_all(archives.join("20200101")).unwrap();
        std::fs::create_dir_all(archives.join("20209999")).unwrap();
        std::fs::create_dir_all(archives.join("20261107")).unwrap();
        std::fs::create_dir_all(outside.join("20200101")).unwrap();
        std::fs::write(outside.join("20200101/witness"), b"unchanged").unwrap();
        std::os::unix::fs::symlink(&outside, archives.join("20200102")).unwrap();
        let alias = root.path().join("alias");
        std::os::unix::fs::symlink(&outside, &alias).unwrap();
        let now = horodate::Horodate::parse_from_rfc3339("2026-11-07T12:00:00Z").unwrap();
        purge(&alias, 7, now).await;
        purge(&archives, 7, now).await;
        assert!(!archives.join("20200101").exists());
        assert!(archives.join("20209999").exists());
        assert!(archives.join("20261107").exists());
        assert!(archives
            .join("20200102")
            .symlink_metadata()
            .unwrap()
            .is_symlink());
        assert_eq!(
            std::fs::read(outside.join("20200101/witness")).unwrap(),
            b"unchanged"
        );
    }

    fn frame(payload: &[u8]) -> Bytes {
        Bytes::from(gnss_codec::encode_frame(payload))
    }

    /// Sortie série sur un pseudo-terminal : les trames de la chaîne arrivent telles quelles de
    /// l'autre côté (comme une radio branchée sur le port).
    #[cfg(target_os = "linux")]
    #[tokio::test]
    async fn sortie_serie_sur_un_pseudo_terminal() {
        use std::io::Read;
        let (mut master, mut slave) = (0, 0);
        // SAFETY : openpty remplit deux descripteurs ; noms et attributs non demandés.
        let r = unsafe {
            libc::openpty(
                &mut master,
                &mut slave,
                std::ptr::null_mut(),
                std::ptr::null(),
                std::ptr::null(),
            )
        };
        assert_eq!(r, 0);
        let name = std::fs::read_link(format!("/proc/self/fd/{slave}")).unwrap();
        let st: PipelineHandle = Arc::new(std::sync::Mutex::new(crate::state::PipelineStatus {
            id: "t".into(),
            position_declared: false,
            active_input: None,
            inputs: vec![],
            outputs: vec![crate::state::OutputStatus::new("série".into())],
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
        let (tx, _) = broadcast::channel::<Bytes>(16);
        tokio::spawn(serial_out(
            0,
            name.display().to_string(),
            38_400,
            tx.clone(),
            st.clone(),
        ));
        for _ in 0..50 {
            if st.lock().unwrap().outputs[0].state == "writing" {
                break;
            }
            tokio::time::sleep(Duration::from_millis(20)).await;
        }
        assert_eq!(st.lock().unwrap().outputs[0].state, "writing");
        let f = frame(&[0x3E, 0xD0, 1, 2, 3]);
        tx.send(f.clone()).unwrap();
        // SAFETY : descripteur maître ouvert par openpty, repris par un File qui le fermera.
        let mut m = unsafe { <std::fs::File as std::os::fd::FromRawFd>::from_raw_fd(master) };
        let want = f.len();
        let got = tokio::task::spawn_blocking(move || {
            let mut buf = vec![0u8; want];
            m.read_exact(&mut buf).unwrap();
            buf
        })
        .await
        .unwrap();
        assert_eq!(got, f.to_vec());
        assert_eq!(st.lock().unwrap().outputs[0].frames_sent, 1);
        unsafe { libc::close(slave) };
    }
    fn payload(b: &Bytes) -> Vec<u8> {
        let len = (((b[1] & 0x03) as usize) << 8) | b[2] as usize;
        b[3..3 + len].to_vec()
    }
    fn pos() -> StationPosition {
        let e = gnss_codec::geo::llh_to_ecef(gnss_codec::geo::Llh {
            lat: 45.0,
            lon: 3.0,
            h: 400.0,
        });
        StationPosition {
            msg_type: 1006,
            station_id: 12,
            itrf_year: 0,
            gps: true,
            glonass: true,
            galileo: true,
            x: e.x,
            y: e.y,
            z: e.z,
            antenna_height: Some(1.5),
            ..Default::default()
        }
    }
    fn station() -> StationRewrite {
        StationRewrite {
            antenna: Some("AS-ANT3BCAL01 NONE".into()),
            antenna_pco_l1_neu_mm: Some([2.56, 1.97, 61.74]),
            ..Default::default()
        }
    }

    /// Sortie ADVNULLANTENNA (Centipède) : 1033 générique, 1005 déplacée au centre de phase L1.
    #[test]
    fn sortie_advnullantenna() {
        let sh = Shaper::new(vec![], vec![], AntennaProfile::Null, Some(&station()));
        let info = ReceiverInfo {
            station_id: 12,
            antenna: "AS-ANT3BCAL01 NONE".into(),
            antenna_setup_id: 1,
            antenna_serial: "1234".into(),
            receiver: "UM980".into(),
            firmware: "1".into(),
            receiver_serial: "9".into(),
        };
        let out = decode_1033(&payload(&sh.apply(&frame(&encode_1033(&info))).unwrap())).unwrap();
        assert_eq!(out.antenna, NULL_ANTENNA);
        assert_eq!(out.antenna_serial, "");
        assert_eq!(out.receiver, "UM980");
        let p0 = pos();
        let p1 = decode_1005(&payload(&sh.apply(&frame(&encode_1005(&p0))).unwrap())).unwrap();
        // Décalage appliqué : sa projection sur la verticale locale vaut la composante haute (61,74 mm).
        let up = [
            45f64.to_radians().cos() * 3f64.to_radians().cos(),
            45f64.to_radians().cos() * 3f64.to_radians().sin(),
            45f64.to_radians().sin(),
        ];
        let d = [p1.x - p0.x, p1.y - p0.y, p1.z - p0.z];
        let du = d[0] * up[0] + d[1] * up[1] + d[2] * up[2];
        let norm = (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt();
        assert!((du - 0.06174).abs() < 0.0002, "{du}");
        let expect = (0.00256f64.powi(2) + 0.00197f64.powi(2) + 0.06174f64.powi(2)).sqrt();
        assert!((norm - expect).abs() < 0.0002, "{norm}");
        assert_eq!(p1.antenna_height, Some(0.0));
        // 1008 : descripteur générique, identifiant de station conservé.
        let mut w = gnss_codec::bits::BitWriter::new();
        w.u(1008, 12);
        w.u(12, 12);
        w.u(0, 8);
        w.u(0, 8);
        w.u(0, 8);
        let f = sh.apply(&frame(&w.into_bytes())).unwrap();
        let p = payload(&f);
        assert_eq!(crate::pipeline::station_id_of(&p), Some(12));
        assert_eq!(&p[4..4 + NULL_ANTENNA.len()], NULL_ANTENNA.as_bytes());
    }

    /// Sortie déclarée (hub) : rien ne change ; filtres propres à chaque caster.
    #[test]
    fn sortie_declaree_et_filtres() {
        let sh = Shaper::new(
            vec![1230],
            vec![],
            AntennaProfile::Declared,
            Some(&station()),
        );
        let f = frame(&encode_1005(&pos()));
        assert_eq!(sh.apply(&f).unwrap(), f);
        let mut w = gnss_codec::bits::BitWriter::new();
        w.u(1230, 12);
        w.u(0, 20);
        assert!(sh.apply(&frame(&w.into_bytes())).is_none());
        let keep = Shaper::new(vec![], vec![1077], AntennaProfile::Declared, None);
        assert!(keep.apply(&f).is_none());
    }
}

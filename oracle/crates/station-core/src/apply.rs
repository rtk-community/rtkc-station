//! Jalon 5 : envoi d'un profil à un récepteur.
//!
//! Les commandes du profil (`receivers`) partent une par une ; chacune attend son accusé de
//! réception (UBX-ACK-ACK pour u-blox, `response: OK` pour Unicore, `$R:` pour Septentrio).
//! Au premier refus, silence ou erreur, l'envoi s'arrête : le reste n'est jamais envoyé. Ensuite,
//! la sortie du port est lue quelques secondes pour vérifier que le récepteur émet bien le RTCM 3
//! attendu (MSM des constellations demandées, 1005), ou, en sortie brute u-blox, des mesures
//! UBX-RXM-RAWX (que la station convertit).
//!
//! Garde-fous : rien n'est envoyé sans confirmation explicite du propriétaire (le lanceur demande
//! « oui ») ; sans `persist`, rien n'est gravé (couper l'alimentation du récepteur défait l'essai) ;
//! un port déjà ouvert par un autre programme est refusé par le lanceur. Les clés u-blox, commandes
//! Unicore et groupes Septentrio marqués « à confirmer » dans `receivers` le restent : le premier
//! envoi à un vrai récepteur se fait en présence du propriétaire, accusé par accusé.

use std::collections::BTreeMap;
use std::time::{Duration, Instant};

use anyhow::Result;
use gnss_codec::frame::Framer;
use serde::Serialize;
use tokio::io::{AsyncRead, AsyncReadExt, AsyncWrite, AsyncWriteExt};

use crate::receivers::{
    septentrio_mosaic, ublox_raw, ublox_x20p, unicore_um980, BaseSetup, ReceiverModel,
};

/// Une commande du profil.
#[derive(Debug, Clone, PartialEq)]
pub enum Command {
    /// Trame UBX complète (UBX-CFG-VALSET).
    Ubx(Vec<u8>),
    /// Ligne ASCII (envoyée suivie de CR LF).
    Ascii(String),
    /// Connexion d'un utilisateur Septentrio (firmware ≥ 4.15), mot de passe masqué à l'affichage.
    Login(crate::rxlogin::RxLogin),
}

impl Command {
    /// Texte lisible (hexadécimal pour une trame UBX).
    pub fn label(&self) -> String {
        match self {
            Command::Ubx(f) => f
                .iter()
                .map(|b| format!("{b:02X}"))
                .collect::<Vec<_>>()
                .join(" "),
            Command::Ascii(s) => s.clone(),
            Command::Login(l) => l.label(),
        }
    }

    /// Octets envoyés au récepteur.
    pub fn bytes(&self) -> Vec<u8> {
        match self {
            Command::Ubx(f) => f.clone(),
            Command::Ascii(s) => format!("{s}\r\n").into_bytes(),
            Command::Login(l) => format!("{}\r\n", l.command_line()).into_bytes(),
        }
    }
}

/// Septentrio : la connexion de l'utilisateur en tête, si un identifiant est enregistré.
pub fn with_login(
    model: ReceiverModel,
    cmds: Vec<Command>,
    login: Option<crate::rxlogin::RxLogin>,
) -> Vec<Command> {
    match (model, login) {
        (ReceiverModel::SeptentrioMosaic, Some(l)) => {
            std::iter::once(Command::Login(l)).chain(cmds).collect()
        }
        (_, _) => cmds,
    }
}

/// Commandes d'un profil, dans l'ordre d'envoi.
pub fn commands(model: ReceiverModel, s: &BaseSetup) -> Result<Vec<Command>> {
    Ok(match model {
        ReceiverModel::UbloxX20p => ublox_x20p(s)?.into_iter().map(Command::Ubx).collect(),
        ReceiverModel::UbloxRaw => ublox_raw(s)?.into_iter().map(Command::Ubx).collect(),
        ReceiverModel::UnicoreUm980 => unicore_um980(s)?.into_iter().map(Command::Ascii).collect(),
        ReceiverModel::SeptentrioMosaic => septentrio_mosaic(s)?
            .into_iter()
            .map(Command::Ascii)
            .collect(),
    })
}

/// Messages que la vérification exige : les MSM des constellations demandées, et la 1005 si la
/// position est donnée. En levé automatique (pas d'`ecef`), u-blox et Unicore n'émettent la 1005
/// qu'à la fin du levé (plusieurs minutes) : l'exiger ferait conclure à tort à l'échec.
pub fn expected_types(s: &BaseSetup) -> Vec<u16> {
    let mut v: Vec<u16> = s
        .messages()
        .into_iter()
        .map(|(t, _)| t)
        .filter(|t| (1071..=1137).contains(t) || (*t == 1005 && s.ecef.is_some()))
        .collect();
    v.sort_unstable();
    v.dedup();
    v
}

/// Messages RTCM exigés pour un profil : aucun en sortie brute u-blox (la vérification y compte
/// les mesures RXM-RAWX).
pub fn expected_for(model: ReceiverModel, s: &BaseSetup) -> Vec<u16> {
    match model {
        ReceiverModel::UbloxRaw => Vec::new(),
        _ => expected_types(s),
    }
}

/// Réponse du récepteur à une commande.
#[derive(Debug, Clone, PartialEq, Serialize)]
#[serde(tag = "kind", content = "detail", rename_all = "snake_case")]
pub enum Reply {
    Ack,
    /// Refus explicite (UBX-ACK-NAK, réponse d'erreur), avec le texte reçu.
    Refused(String),
    Timeout,
}

#[derive(Debug, Clone, Serialize)]
pub struct Step {
    pub index: usize,
    pub command: String,
    pub reply: Reply,
    pub ms: u64,
}

#[derive(Debug, Clone, Serialize)]
pub struct Verification {
    pub seconds: f64,
    pub frames: usize,
    /// Messages RTCM vus et leur nombre.
    pub types: BTreeMap<u16, usize>,
    /// Messages attendus jamais vus.
    pub missing: Vec<u16>,
    /// Sortie brute u-blox : mesures (RXM-RAWX) et trames de navigation (RXM-SFRBX) lues.
    pub ubx_rawx: usize,
    pub ubx_sfrbx: usize,
    pub ok: bool,
}

#[derive(Debug, Clone, Serialize)]
pub struct Report {
    pub steps: Vec<Step>,
    /// Toutes les commandes accusées.
    pub completed: bool,
    pub verification: Option<Verification>,
}

#[derive(Debug, Clone)]
pub struct ApplyOptions {
    /// Attente maximale d'un accusé (par commande).
    pub ack_timeout: Duration,
    /// Durée de lecture de la sortie après la dernière commande (0 : pas de vérification).
    pub verify_for: Duration,
}

impl Default for ApplyOptions {
    fn default() -> Self {
        ApplyOptions {
            ack_timeout: Duration::from_millis(1500),
            verify_for: Duration::from_secs(12),
        }
    }
}

/// Cherche l'accusé d'une commande dans les octets reçus depuis son envoi (flux mêlé : RTCM,
/// NMEA, UBX de navigation…). `None` : rien encore.
fn find_reply(model: ReceiverModel, cmd: &Command, rx: &[u8]) -> Option<Reply> {
    match (model, cmd) {
        (ReceiverModel::UbloxX20p | ReceiverModel::UbloxRaw, Command::Ubx(f)) => {
            let (cls, id) = (f.get(2).copied()?, f.get(3).copied()?);
            let mut i = 0;
            while i + 10 <= rx.len() {
                if rx[i] == 0xB5 && rx[i + 1] == 0x62 && rx[i + 2] == 0x05 && rx[i + 3] <= 1 {
                    let len = u16::from_le_bytes([rx[i + 4], rx[i + 5]]) as usize;
                    if len == 2 && i + 10 <= rx.len() && rx[i + 6] == cls && rx[i + 7] == id {
                        let (mut a, mut b) = (0u8, 0u8);
                        for &x in &rx[i + 2..i + 8] {
                            a = a.wrapping_add(x);
                            b = b.wrapping_add(a);
                        }
                        if rx[i + 8] == a && rx[i + 9] == b {
                            return Some(if rx[i + 3] == 1 {
                                Reply::Ack
                            } else {
                                Reply::Refused("UBX-ACK-NAK".into())
                            });
                        }
                    }
                }
                i += 1;
            }
            None
        }
        (ReceiverModel::UnicoreUm980, Command::Ascii(c)) => {
            // « $command,MODE BASE …,response: OK*7C »
            let text = String::from_utf8_lossy(rx);
            let name = c
                .split_whitespace()
                .next()
                .unwrap_or("")
                .to_ascii_uppercase();
            for line in text.split('\n') {
                // L'accusé peut suivre, sur la même ligne, des octets binaires (RTCM en cours).
                let Some(at) = line.to_ascii_uppercase().find("$COMMAND,") else {
                    continue;
                };
                let l = line[at..].trim();
                let u = l.to_ascii_uppercase();
                if u.contains("RESPONSE:") && u[9..].starts_with(&name) {
                    let resp = u.split("RESPONSE:").nth(1).unwrap_or("").trim();
                    return Some(if resp.starts_with("OK") {
                        Reply::Ack
                    } else {
                        Reply::Refused(l.to_string())
                    });
                }
            }
            None
        }
        (ReceiverModel::SeptentrioMosaic, Command::Login(l)) => {
            crate::rxlogin::login_reply(l, &String::from_utf8_lossy(rx)).map(|r| match r {
                Ok(()) => Reply::Ack,
                Err(t) => Reply::Refused(t),
            })
        }
        (ReceiverModel::SeptentrioMosaic, Command::Ascii(c)) => {
            // Succès : « $R: setPVTMode, Static, … » (écho) ; erreur : « $R? setX: Invalid … ».
            let text = String::from_utf8_lossy(rx);
            let name = c
                .split(',')
                .next()
                .unwrap_or("")
                .trim()
                .to_ascii_lowercase();
            for line in text.split('\n') {
                // Après une invite (« USB2> ») ou des octets binaires sur la même ligne.
                let Some(at) = line.find("$R") else {
                    continue;
                };
                let l = line[at..].trim();
                let low = l.to_ascii_lowercase();
                if let Some(rest) = low.strip_prefix("$r:") {
                    if rest.trim_start().starts_with(&name) {
                        return Some(Reply::Ack);
                    }
                } else if let Some(rest) = low.strip_prefix("$r?") {
                    if rest.trim_start().starts_with(&name) {
                        return Some(Reply::Refused(l.to_string()));
                    }
                }
            }
            None
        }
        _ => Some(Reply::Refused("commande inadaptée au récepteur".into())),
    }
}

/// Envoie les commandes une à une et vérifie la sortie obtenue.
pub async fn apply<L: AsyncRead + AsyncWrite + Unpin>(
    link: &mut L,
    model: ReceiverModel,
    cmds: &[Command],
    expected: &[u16],
    o: &ApplyOptions,
) -> Result<Report> {
    let mut steps = Vec::new();
    let mut buf = vec![0u8; 4096];
    for (index, cmd) in cmds.iter().enumerate() {
        link.write_all(&cmd.bytes()).await?;
        link.flush().await?;
        let t0 = Instant::now();
        let mut rx: Vec<u8> = Vec::new();
        let reply = loop {
            if let Some(r) = find_reply(model, cmd, &rx) {
                break r;
            }
            let left = o.ack_timeout.saturating_sub(t0.elapsed());
            if left.is_zero() {
                break Reply::Timeout;
            }
            match tokio::time::timeout(left, link.read(&mut buf)).await {
                Ok(Ok(0)) => break Reply::Timeout,
                Ok(Ok(n)) => {
                    rx.extend_from_slice(&buf[..n]);
                    // Garder la fin : les accusés tiennent en quelques centaines d'octets.
                    if rx.len() > 1 << 16 {
                        rx.drain(..rx.len() - (1 << 15));
                    }
                }
                Ok(Err(e)) => return Err(e.into()),
                Err(_) => break Reply::Timeout,
            }
        };
        let ok = reply == Reply::Ack;
        steps.push(Step {
            index,
            command: cmd.label(),
            reply,
            ms: t0.elapsed().as_millis() as u64,
        });
        if !ok {
            return Ok(Report {
                steps,
                completed: false,
                verification: None,
            });
        }
    }
    let verification = if o.verify_for.is_zero() {
        None
    } else {
        let t0 = Instant::now();
        let mut framer = Framer::new();
        let mut ubx = gnss_engine::ubx::Deframer::default();
        let (mut rawx, mut sfrbx) = (0usize, 0usize);
        let mut types: BTreeMap<u16, usize> = BTreeMap::new();
        let mut frames = 0;
        while t0.elapsed() < o.verify_for {
            let left = o.verify_for.saturating_sub(t0.elapsed());
            match tokio::time::timeout(left, link.read(&mut buf)).await {
                Ok(Ok(0)) | Err(_) => break,
                Ok(Ok(n)) => {
                    framer.push(&buf[..n]);
                    for f in framer.drain_frames() {
                        frames += 1;
                        *types.entry(f.msg_type()).or_default() += 1;
                    }
                    if model == ReceiverModel::UbloxRaw {
                        use gnss_engine::ubx::{RAWX, RXM, SFRBX};
                        ubx.push(&buf[..n]);
                        while let Some((class, id, _)) = ubx.next_frame() {
                            match (class, id) {
                                (RXM, RAWX) => rawx += 1,
                                (RXM, SFRBX) => sfrbx += 1,
                                _ => {}
                            }
                        }
                    }
                }
                Ok(Err(e)) => return Err(e.into()),
            }
        }
        let missing: Vec<u16> = expected
            .iter()
            .copied()
            .filter(|t| !types.contains_key(t))
            .collect();
        let ok = if model == ReceiverModel::UbloxRaw {
            rawx > 0
        } else {
            missing.is_empty() && frames > 0
        };
        Some(Verification {
            seconds: t0.elapsed().as_secs_f64(),
            frames,
            ok,
            types,
            missing,
            ubx_rawx: rawx,
            ubx_sfrbx: sfrbx,
        })
    };
    Ok(Report {
        steps,
        completed: true,
        verification,
    })
}

/// Ouvre le port série du récepteur (lecture et écriture).
pub fn open_serial(device: &str, baud: u32) -> Result<tokio_serial::SerialStream> {
    use tokio_serial::SerialPortBuilderExt;
    Ok(tokio_serial::new(device, baud).open_native_async()?)
}

/// Programmes qui tiennent déjà ce périphérique ouvert (lecture de `/proc`, au mieux) : envoyer
/// un profil sur un port qu'un autre logiciel lit mélangerait les flux.
pub fn holders(device: &std::path::Path) -> Vec<(u32, String)> {
    let Ok(target) = std::fs::canonicalize(device) else {
        return Vec::new();
    };
    let mut out = Vec::new();
    let Ok(procs) = std::fs::read_dir("/proc") else {
        return out;
    };
    let me = std::process::id();
    for p in procs.flatten() {
        let Ok(pid) = p.file_name().to_string_lossy().parse::<u32>() else {
            continue;
        };
        if pid == me {
            continue;
        }
        let Ok(fds) = std::fs::read_dir(p.path().join("fd")) else {
            continue;
        };
        if fds
            .flatten()
            .any(|fd| std::fs::read_link(fd.path()).is_ok_and(|l| l == target))
        {
            let name = std::fs::read_to_string(p.path().join("comm"))
                .map(|s| s.trim().to_string())
                .unwrap_or_default();
            out.push((pid, name));
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::receivers::{sim_septentrio, sim_ublox, sim_unicore, RxPort};
    use gnss_codec::frame::encode_frame;
    use tokio::io::{duplex, DuplexStream};

    fn setup(port: RxPort) -> BaseSetup {
        BaseSetup {
            port,
            rate_hz: 1,
            msm: 7,
            systems: vec!['G', 'E'],
            ecef: Some([4_597_000.0, 403_000.0, 4_381_000.0]),
            survey_s: 300,
            position_every_s: 10,
            ephemeris_every_s: 10,
            persist: false,
        }
    }

    /// Levé automatique (pas de position) : la 1005 n'arrive qu'en fin de levé, elle n'est pas
    /// exigée par la vérification ; avec une position, elle l'est.
    #[test]
    fn la_1005_n_est_exigee_qu_avec_une_position() {
        let mut s = setup(RxPort::Usb);
        assert!(expected_types(&s).contains(&1005));
        s.ecef = None;
        let v = expected_types(&s);
        assert!(!v.contains(&1005), "{v:?}");
        assert!(v.contains(&1077) && v.contains(&1097));
    }

    /// Comportement du récepteur simulé.
    #[derive(Clone, Copy, PartialEq)]
    enum Fault {
        None,
        /// Refuse la commande d'indice donné.
        RefuseAt(usize),
        /// Ne répond plus à partir de cette commande.
        SilentFrom(usize),
        /// Accuse tout mais n'émet rien ensuite.
        NoOutput,
    }

    fn rtcm(t: u16) -> Vec<u8> {
        let mut p = vec![(t >> 4) as u8, ((t & 0xF) << 4) as u8];
        p.extend_from_slice(&[0x5A; 20]);
        encode_frame(&p)
    }

    fn ubx(cls: u8, id: u8, payload: &[u8]) -> Vec<u8> {
        let mut f = vec![
            0xB5,
            0x62,
            cls,
            id,
            payload.len() as u8,
            (payload.len() >> 8) as u8,
        ];
        f.extend_from_slice(payload);
        let (mut a, mut b) = (0u8, 0u8);
        for &x in &f[2..] {
            a = a.wrapping_add(x);
            b = b.wrapping_add(a);
        }
        f.push(a);
        f.push(b);
        f
    }

    /// Récepteur simulé : relit les commandes, accuse comme le vrai, mêle du bruit (NMEA, RTCM
    /// en cours) aux accusés, puis émet le RTCM que son état configuré prévoit.
    async fn receiver(
        mut io: DuplexStream,
        model: ReceiverModel,
        port: RxPort,
        fault: Fault,
    ) -> usize {
        let mut buf = vec![0u8; 4096];
        let mut acc: Vec<u8> = Vec::new();
        let (mut frames, mut lines) = (Vec::<Vec<u8>>::new(), Vec::<String>::new());
        let mut n_cmd = 0usize;
        let expected = match model {
            ReceiverModel::UbloxX20p => ublox_x20p(&setup(port)).unwrap().len(),
            ReceiverModel::UbloxRaw => ublox_raw(&setup(port)).unwrap().len(),
            ReceiverModel::UnicoreUm980 => unicore_um980(&setup(port)).unwrap().len(),
            ReceiverModel::SeptentrioMosaic => septentrio_mosaic(&setup(port)).unwrap().len(),
        };
        loop {
            let n = match tokio::time::timeout(Duration::from_millis(500), io.read(&mut buf)).await
            {
                Ok(Ok(0)) | Ok(Err(_)) => return n_cmd,
                Ok(Ok(n)) => n,
                Err(_) => {
                    if n_cmd == expected && fault != Fault::NoOutput {
                        break;
                    }
                    continue;
                }
            };
            acc.extend_from_slice(&buf[..n]);
            loop {
                // Une commande complète ?
                let cmd: Option<(usize, Option<Vec<u8>>, Option<String>)> = match model {
                    ReceiverModel::UbloxX20p | ReceiverModel::UbloxRaw => {
                        if acc.len() >= 8 && acc[0] == 0xB5 && acc[1] == 0x62 {
                            let len = u16::from_le_bytes([acc[4], acc[5]]) as usize;
                            (acc.len() >= len + 8)
                                .then(|| (len + 8, Some(acc[..len + 8].to_vec()), None))
                        } else {
                            None
                        }
                    }
                    _ => acc.windows(2).position(|w| w == b"\r\n").map(|p| {
                        (
                            p + 2,
                            None,
                            Some(String::from_utf8_lossy(&acc[..p]).to_string()),
                        )
                    }),
                };
                let Some((used, f, l)) = cmd else { break };
                acc.drain(..used);
                let i = n_cmd;
                n_cmd += 1;
                if matches!(fault, Fault::SilentFrom(k) if i >= k) {
                    continue;
                }
                let refuse = fault == Fault::RefuseAt(i);
                // Bruit avant l'accusé : une phrase NMEA et une trame RTCM.
                let mut out =
                    b"$GPGGA,120000.00,4500.0000,N,00300.0000,E,1,12,0.8,300.0,M,48.0,M,,*5A\r\n"
                        .to_vec();
                out.extend(rtcm(1077));
                match model {
                    ReceiverModel::UbloxX20p | ReceiverModel::UbloxRaw => {
                        let f = f.unwrap();
                        out.extend(ubx(0x05, if refuse { 0 } else { 1 }, &[f[2], f[3]]));
                        if !refuse {
                            frames.push(f);
                        }
                    }
                    ReceiverModel::UnicoreUm980 => {
                        let l = l.unwrap();
                        let r = if refuse {
                            "PARSING FAILD NO MATCHING FUNC"
                        } else {
                            "OK"
                        };
                        out.extend(format!("$command,{l},response: {r}*00\r\n").into_bytes());
                        if !refuse {
                            lines.push(l);
                        }
                    }
                    ReceiverModel::SeptentrioMosaic => {
                        let l = l.unwrap();
                        let name = l.split(',').next().unwrap_or("").to_string();
                        if refuse {
                            out.extend(
                                format!("$R? {name}: Invalid command!\r\nUSB2>").into_bytes(),
                            );
                        } else {
                            out.extend(format!("$R: {l}\r\nUSB2>").into_bytes());
                            lines.push(l);
                        }
                    }
                }
                if io.write_all(&out).await.is_err() {
                    return n_cmd;
                }
            }
        }
        // Sortie configurée : chaque message de l'état obtenu, plusieurs fois.
        let st = match model {
            ReceiverModel::UbloxX20p | ReceiverModel::UbloxRaw => sim_ublox(&frames, port).unwrap(),
            ReceiverModel::UnicoreUm980 => sim_unicore(&lines).unwrap(),
            ReceiverModel::SeptentrioMosaic => sim_septentrio(&lines).unwrap(),
        };
        for _ in 0..3 {
            let mut out = Vec::new();
            for t in st.rtcm.keys() {
                out.extend(rtcm(*t));
            }
            // Sortie brute : une mesure RXM-RAWX (en-tête seul) et une trame RXM-SFRBX.
            if st.ubx.contains_key("RXM-RAWX") {
                out.extend(ubx(0x02, 0x15, &[0u8; 16]));
            }
            if st.ubx.contains_key("RXM-SFRBX") {
                out.extend(ubx(0x02, 0x13, &[0u8; 8]));
            }
            if io.write_all(&out).await.is_err() {
                break;
            }
            tokio::time::sleep(Duration::from_millis(50)).await;
        }
        // Garder la liaison ouverte jusqu'à la fin de la lecture.
        tokio::time::sleep(Duration::from_millis(400)).await;
        n_cmd
    }

    async fn run(model: ReceiverModel, port: RxPort, fault: Fault) -> (Report, usize) {
        let (mut a, b) = duplex(1 << 16);
        let sim = tokio::spawn(receiver(b, model, port, fault));
        let s = setup(port);
        let cmds = commands(model, &s).unwrap();
        let o = ApplyOptions {
            ack_timeout: Duration::from_millis(300),
            verify_for: Duration::from_millis(900),
        };
        let r = apply(&mut a, model, &cmds, &expected_for(model, &s), &o)
            .await
            .unwrap();
        drop(a);
        (r, sim.await.unwrap())
    }

    /// F9P en sortie brute : accusé, puis vérification par les mesures RXM-RAWX (pas de RTCM
    /// exigé) ; sans RAWX en sortie, la vérification échoue.
    #[tokio::test]
    async fn sortie_brute_ublox_verifiee_par_rawx() {
        let m = ReceiverModel::UbloxRaw;
        let (r, sent) = run(m, RxPort::Usb, Fault::None).await;
        assert!(r.completed && sent == 1, "{:?}", r.steps);
        let v = r.verification.unwrap();
        assert!(v.ok && v.ubx_rawx > 0 && v.ubx_sfrbx > 0, "{v:?}");
        assert!(v.missing.is_empty());
        assert!(expected_for(m, &setup(RxPort::Usb)).is_empty());
        // Accusé mais rien en sortie : échec de la vérification.
        let (r, _) = run(m, RxPort::Usb, Fault::NoOutput).await;
        let v = r.verification.unwrap();
        assert!(!v.ok && v.ubx_rawx == 0, "{v:?}");
    }

    #[tokio::test]
    async fn trois_familles_accusees_et_verifiees() {
        for (m, p) in [
            (ReceiverModel::UbloxX20p, RxPort::Usb),
            (ReceiverModel::UnicoreUm980, RxPort::Uart2),
            (ReceiverModel::SeptentrioMosaic, RxPort::Usb2),
        ] {
            let (r, sent) = run(m, p, Fault::None).await;
            assert!(r.completed, "{m:?} : {:?}", r.steps.last());
            assert_eq!(sent, r.steps.len());
            assert!(r.steps.iter().all(|s| s.reply == Reply::Ack));
            let v = r.verification.unwrap();
            assert!(v.ok, "{m:?} : manquent {:?}, vus {:?}", v.missing, v.types);
            assert!(
                v.types.contains_key(&1077)
                    && v.types.contains_key(&1097)
                    && v.types.contains_key(&1005)
            );
        }
    }

    /// Septentrio en firmware 4.15 : commandes refusées sans utilisateur connecté ; l'identifiant
    /// enregistré part en tête, masqué partout ; un mauvais mot de passe arrête tout.
    #[tokio::test]
    async fn septentrio_connexion_d_abord() {
        use crate::rxlogin::RxLogin;
        async fn mosaic_4_15(mut io: DuplexStream) -> Vec<String> {
            let (mut acc, mut buf, mut seen, mut logged) =
                (Vec::new(), vec![0u8; 4096], Vec::new(), false);
            loop {
                let n = match tokio::time::timeout(Duration::from_millis(400), io.read(&mut buf))
                    .await
                {
                    Ok(Ok(n)) if n > 0 => n,
                    _ => return seen,
                };
                acc.extend_from_slice(&buf[..n]);
                while let Some(p) = acc.windows(2).position(|w| w == b"\r\n") {
                    let l = String::from_utf8_lossy(&acc[..p]).to_string();
                    acc.drain(..p + 2);
                    seen.push(l.clone());
                    let name = l.split(',').next().unwrap_or("").trim().to_string();
                    let out = if name == "login" {
                        logged = l == "login, base, bon-mot";
                        if logged {
                            "$R: login, base, ********\r\nUSB2>".to_string()
                        } else {
                            format!("$R? {l}: Invalid user name or password!\r\nUSB2>")
                        }
                    } else if logged {
                        format!("$R: {l}\r\nUSB2>")
                    } else {
                        format!(
                            "$R? {name}: Not authorized! Please use the \"login\" command\r\nUSB2>"
                        )
                    };
                    let _ = io.write_all(out.as_bytes()).await;
                }
            }
        }
        let s = setup(RxPort::Usb2);
        let o = ApplyOptions {
            ack_timeout: Duration::from_millis(300),
            verify_for: Duration::from_millis(100),
        };
        let m = ReceiverModel::SeptentrioMosaic;
        // Sans identifiant : refus dès la première commande.
        let (mut a, b) = duplex(1 << 16);
        let sim = tokio::spawn(mosaic_4_15(b));
        let cmds = with_login(m, commands(m, &s).unwrap(), None);
        let r = apply(&mut a, m, &cmds, &[], &o).await.unwrap();
        drop(a);
        assert!(!r.completed && r.steps.len() == 1);
        assert_eq!(sim.await.unwrap().len(), 1);
        // Bon identifiant : en tête, accusé, puis tout le profil.
        let (mut a, b) = duplex(1 << 16);
        let sim = tokio::spawn(mosaic_4_15(b));
        let good = RxLogin::new("base", "bon-mot").unwrap();
        let cmds = with_login(m, commands(m, &s).unwrap(), Some(good));
        assert_eq!(cmds[0].label(), "login, base, ********");
        let r = apply(&mut a, m, &cmds, &[], &o).await.unwrap();
        drop(a);
        assert!(
            r.steps.iter().all(|x| x.reply == Reply::Ack),
            "{:?}",
            r.steps
        );
        assert_eq!(r.steps.len(), cmds.len());
        assert!(r.steps.iter().all(|x| !x.command.contains("bon-mot")));
        assert_eq!(sim.await.unwrap().len(), cmds.len());
        // Mauvais mot de passe : refus masqué, rien d'autre n'est envoyé.
        let (mut a, b) = duplex(1 << 16);
        let sim = tokio::spawn(mosaic_4_15(b));
        let bad = RxLogin::new("base", "mauvais-mot").unwrap();
        let cmds = with_login(m, commands(m, &s).unwrap(), Some(bad));
        let r = apply(&mut a, m, &cmds, &[], &o).await.unwrap();
        drop(a);
        assert_eq!(r.steps.len(), 1);
        let Reply::Refused(t) = &r.steps[0].reply else {
            panic!("{:?}", r.steps[0]);
        };
        assert!(t.contains("Invalid") && !t.contains("mauvais-mot"), "{t}");
        assert_eq!(sim.await.unwrap().len(), 1);
        // Les autres récepteurs n'en reçoivent jamais.
        let u = ReceiverModel::UnicoreUm980;
        let cmds = with_login(
            u,
            commands(u, &setup(RxPort::Uart2)).unwrap(),
            Some(RxLogin::new("a", "b").unwrap()),
        );
        assert!(!cmds.iter().any(|c| matches!(c, Command::Login(_))));
    }

    #[tokio::test]
    async fn arret_au_premier_refus() {
        // Le profil u-blox tient en une trame : refus de la première ; deuxième commande pour
        // les autres.
        for (m, k) in [
            (ReceiverModel::UbloxX20p, 0),
            (ReceiverModel::UnicoreUm980, 1),
            (ReceiverModel::SeptentrioMosaic, 1),
        ] {
            let p = if m == ReceiverModel::SeptentrioMosaic {
                RxPort::Usb2
            } else {
                RxPort::Usb
            };
            let (r, sent) = run(m, p, Fault::RefuseAt(k)).await;
            assert!(!r.completed, "{m:?}");
            assert_eq!(r.steps.len(), k + 1, "{m:?}");
            assert!(
                matches!(r.steps[k].reply, Reply::Refused(_)),
                "{m:?} : {:?}",
                r.steps[k]
            );
            // Rien n'a été envoyé après le refus.
            assert_eq!(sent, k + 1, "{m:?}");
            assert!(r.verification.is_none());
        }
    }

    #[tokio::test]
    async fn silence_arrete_l_envoi() {
        let (r, sent) = run(
            ReceiverModel::UnicoreUm980,
            RxPort::Uart2,
            Fault::SilentFrom(0),
        )
        .await;
        assert!(!r.completed);
        assert_eq!(r.steps.len(), 1);
        assert_eq!(r.steps[0].reply, Reply::Timeout);
        assert_eq!(sent, 1);
    }

    #[tokio::test]
    async fn sortie_absente_signalee() {
        let (r, _) = run(
            ReceiverModel::SeptentrioMosaic,
            RxPort::Usb2,
            Fault::NoOutput,
        )
        .await;
        assert!(r.completed);
        let v = r.verification.unwrap();
        assert!(!v.ok);
        // Seules les trames de bruit (1077) passent : 1097 et 1005 manquent.
        assert!(
            v.missing.contains(&1005) && v.missing.contains(&1097),
            "{v:?}"
        );
    }

    #[test]
    fn accuses_mal_formes_ignores() {
        let c = Command::Ascii("MODE BASE 45.0 3.0 300.0".into());
        // Réponse à une autre commande : pas un accusé de celle-ci.
        assert_eq!(
            find_reply(
                ReceiverModel::UnicoreUm980,
                &c,
                b"$command,RTCM1005 COM2 10,response: OK*12\r\n"
            ),
            None
        );
        let u = Command::Ubx(ubx(0x06, 0x8A, &[0, 1, 0, 0]));
        // ACK d'une autre classe, puis somme de contrôle fausse : ignorés.
        let mut rx = ubx(0x05, 0x01, &[0x06, 0x8B]);
        let mut bad = ubx(0x05, 0x01, &[0x06, 0x8A]);
        *bad.last_mut().unwrap() ^= 0xFF;
        rx.extend(bad);
        assert_eq!(find_reply(ReceiverModel::UbloxX20p, &u, &rx), None);
        rx.extend(ubx(0x05, 0x01, &[0x06, 0x8A]));
        assert_eq!(
            find_reply(ReceiverModel::UbloxX20p, &u, &rx),
            Some(Reply::Ack)
        );
    }

    #[test]
    fn port_tenu_par_un_autre_programme() {
        // Ce processus tient un fichier ouvert : il n'est pas compté (le lanceur s'exclut), un
        // autre processus le serait.
        let f = tempfile::NamedTempFile::new().unwrap();
        assert!(holders(f.path()).is_empty());
        assert!(holders(std::path::Path::new("/nonexistent/tty")).is_empty());
    }
}

//! Parité de l'envoi d'un profil (`apply::apply` : accusés u-blox, Unicore et Septentrio,
//! connexion Septentrio, refus, silences, liaison fermée, bruit, vérification de la sortie RTCM
//! et UBX) : `scl_apply`. Le récepteur est un script sur un `tokio::io::duplex` : après chaque
//! commande lue, il écrit la réponse tirée (ou ferme la liaison) ; après la dernière, la sortie
//! tirée puis la fermeture. Le temps de tokio est suspendu (attentes instantanées).

use std::io::Write;
use std::time::Duration;

use station_core::apply::{apply, commands, expected_for, with_login, ApplyOptions, Command, Reply};
use station_core::receivers::{BaseSetup, ReceiverModel, RxPort};
use station_core::rxlogin::RxLogin;
use tokio::io::{AsyncReadExt, AsyncWriteExt};

use crate::tok::{Corpus, Rng, W};

fn ubx(cls: u8, id: u8, p: &[u8]) -> Vec<u8> {
    let mut f = vec![0xB5, 0x62, cls, id, p.len() as u8, (p.len() >> 8) as u8];
    f.extend_from_slice(p);
    let (mut a, mut b) = (0u8, 0u8);
    for &x in &f[2..] {
        a = a.wrapping_add(x);
        b = b.wrapping_add(a);
    }
    f.push(a);
    f.push(b);
    f
}

fn rtcm(t: u16, g: &mut Rng) -> Vec<u8> {
    let mut p = vec![(t >> 4) as u8, ((t & 0xF) << 4) as u8];
    let n = g.below(30) as usize;
    p.extend(g.bytes(n));
    gnss_codec::frame::encode_frame(&p)
}

const NOISE: &[&[u8]] = &[
    b"",
    b"$GNGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n",
    b"\xd3\x00\x13\x3e\xd0",
    b"\xb5\x62\x05\x01\x02\x00\x06",
    b"\xff\xfe\xc3",
    b"USB1> ",
    b"\r\n\r\n",
    b"$command,LOG,response: OK*7C\r\n",
    b"$R: getReceiverCapabilities\r\n",
];

fn noise(g: &mut Rng) -> Vec<u8> {
    let mut v = Vec::new();
    for _ in 0..g.below(3) {
        if g.chance(1, 4) {
            let n = g.below(40) as usize;
            v.extend(g.bytes(n));
        } else {
            v.extend_from_slice(g.pick(NOISE));
        }
    }
    v
}

fn first_word(c: &Command) -> String {
    match c {
        Command::Ascii(s) => s.split_whitespace().next().unwrap_or("").to_string(),
        _ => String::new(),
    }
}

/// Réponse tirée à une commande ; None : liaison fermée.
fn reply(g: &mut Rng, model: ReceiverModel, c: &Command) -> Option<Vec<u8>> {
    if g.chance(1, 40) {
        return None;
    }
    let mut out = noise(g);
    let k = g.below(12);
    match c {
        Command::Ubx(f) => {
            let (cls, id) = (f[2], f[3]);
            match k {
                0..=5 => out.extend(ubx(0x05, 0x01, &[cls, id])),
                6 => out.extend(ubx(0x05, 0x00, &[cls, id])),
                7 => out.extend(ubx(0x05, 0x01, &[cls, id ^ 1])),
                8 => {
                    let mut a = ubx(0x05, 0x01, &[cls, id]);
                    a[9] ^= 0x40;
                    out.extend(a);
                }
                9 => out.extend(ubx(0x05, g.below(3) as u8, &[cls, id, 0])),
                10 => out.extend(&ubx(0x05, 0x01, &[cls, id])[..g.below(10) as usize]),
                _ => {}
            }
        }
        Command::Login(_) => {
            let w = *g.pick(&["login", "lgi", "LOGIN", "logout", "setX"]);
            let s = match k {
                0..=5 => format!("USB1> $R: {w}, base, ****\r\n"),
                6..=8 => format!("$R? {w}: Invalid user name or password base motdepasse-1\r\n"),
                9 => format!("$r:{w}\n"),
                10 => format!("$R; {w}\r\n"),
                _ => String::new(),
            };
            out.extend(s.into_bytes());
        }
        Command::Ascii(s) => {
            let name = if g.chance(1, 8) {
                g.pick(&["MODE", "CONFIG", "setX", "lstConfigFile", ""]).to_string()
            } else if model == ReceiverModel::UnicoreUm980 {
                first_word(c)
            } else {
                s.split(',').next().unwrap_or("").trim().to_string()
            };
            let name = match g.below(4) {
                0 => name.to_ascii_lowercase(),
                1 => name.to_ascii_uppercase(),
                _ => name,
            };
            let t = match (model, k) {
                (ReceiverModel::UnicoreUm980, 0..=5) => format!("$command,{s},response: OK*7C\r\n"),
                (ReceiverModel::UnicoreUm980, 6 | 7) => {
                    format!("$command,{name} x,response: PARSING FAILD NO MATCHING FUNC  *43\r\n")
                }
                (ReceiverModel::UnicoreUm980, 8) => format!("$COMMAND,{name},RESPONSE:  ok\r\n"),
                (ReceiverModel::UnicoreUm980, 9) => {
                    format!("\u{a0}$command,{name},response: ERR,response: OK\n")
                }
                (ReceiverModel::UnicoreUm980, 10) => format!("$command,{name}\r\n"),
                (ReceiverModel::SeptentrioMosaic, 0..=5) => format!("USB1> $R: {s}\r\n  {name}, ok\r\n"),
                (ReceiverModel::SeptentrioMosaic, 6 | 7) => format!("$R? {name}: Argument invalid!\r\n"),
                (ReceiverModel::SeptentrioMosaic, 8) => format!("$r:\u{2003}{name}\r\n"),
                (ReceiverModel::SeptentrioMosaic, 9) => format!("x$R?{name}\u{85}\n"),
                (_, 10) => format!("$R {name}\r\n"),
                _ => String::new(),
            };
            out.extend(t.into_bytes());
            if g.chance(1, 6) {
                let at = g.below(out.len() as u64 + 1) as usize;
                out.insert(at, 0xFF);
            }
        }
    }
    if g.chance(1, 60) {
        out.extend(std::iter::repeat_n(b'.', 70_000));
    }
    Some(out)
}

fn verification(g: &mut Rng, model: ReceiverModel, expected: &[u16]) -> Vec<u8> {
    let mut v = noise(g);
    let mut types: Vec<u16> = expected.to_vec();
    types.extend([1005u16, 1077, 1230, 4072, 999]);
    for _ in 0..g.below(12) {
        let t = *g.pick(&types);
        v.extend(rtcm(t, g));
        if g.chance(1, 5) {
            v.extend(noise(g));
        }
    }
    if model == ReceiverModel::UbloxRaw || g.chance(1, 4) {
        for _ in 0..g.below(4) {
            v.extend(ubx(0x02, 0x15, &g.bytes(16)));
        }
        for _ in 0..g.below(3) {
            v.extend(ubx(0x02, 0x13, &g.bytes(8)));
        }
        if g.chance(1, 4) {
            v.extend(ubx(0x01, 0x07, &[0u8; 4]));
        }
    }
    if g.chance(1, 10) {
        let n = v.len();
        v.truncate(n.saturating_sub(3));
    }
    v
}

const MODELS: [&str; 4] = ["x20p", "ublox_brut", "um980", "mosaic"];
const PORTS: [RxPort; 4] = [RxPort::Uart1, RxPort::Uart2, RxPort::Usb, RxPort::Usb2];

pub fn run<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5c1_a991);
    let rt = tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .start_paused(true)
        .build()
        .expect("runtime");
    for _ in 0..6000 {
        let mut i = W::new();
        let mi = g.below(4) as usize;
        let model = ReceiverModel::parse(MODELS[mi]).expect("modèle");
        let pi = g.below(4) as usize;
        let ecef = g.chance(1, 2).then(|| [4_597_000.123, 403_000.5, 4_381_000.25]);
        let persist = g.chance(1, 3);
        i.t(mi).t(pi).b(ecef.is_some()).b(persist);
        let setup = BaseSetup {
            port: PORTS[pi],
            rate_hz: 1,
            msm: 7,
            systems: vec!['G', 'R', 'E', 'C'],
            ecef,
            survey_s: 300,
            position_every_s: 10,
            ephemeris_every_s: 10,
            persist,
        };
        let login = g.chance(1, 2);
        i.b(login);
        let mut o = W::new();
        let cmds = match commands(model, &setup) {
            Ok(v) => v,
            Err(_) => {
                o.t("B");
                c.case("scl_apply", &i, &o);
                continue;
            }
        };
        let cmds = with_login(
            model,
            cmds,
            login.then(|| RxLogin::new("base", "motdepasse-1").expect("login")),
        );
        let expected = expected_for(model, &setup);
        let mut script: Vec<Option<Vec<u8>>> = Vec::new();
        // Bien souvent tout accusé, pour atteindre la vérification.
        let all_ok = g.chance(1, 3);
        for cmd in &cmds {
            let r = if all_ok {
                let mut v = noise(&mut g);
                v.extend(match cmd {
                    Command::Ubx(f) => ubx(0x05, 0x01, &[f[2], f[3]]),
                    Command::Ascii(s) if model == ReceiverModel::UnicoreUm980 => {
                        format!("$command,{s},response: OK*7C\r\n").into_bytes()
                    }
                    Command::Ascii(s) => format!("$R: {s}\r\n").into_bytes(),
                    Command::Login(_) => b"$R: login\r\n".to_vec(),
                });
                Some(v)
            } else {
                reply(&mut g, model, cmd)
            };
            match &r {
                Some(v) => {
                    i.b(true).x(v);
                }
                None => {
                    i.b(false);
                }
            }
            script.push(r);
        }
        let verif = verification(&mut g, model, &expected);
        i.x(&verif);
        let lens: Vec<usize> = cmds.iter().map(|c| c.bytes().len()).collect();
        let report = rt.block_on(async {
            let (mut a, mut b) = tokio::io::duplex(1 << 21);
            let task = tokio::spawn(async move {
                let mut buf = vec![0u8; 1 << 16];
                for (k, r) in script.into_iter().enumerate() {
                    if b.read_exact(&mut buf[..lens[k]]).await.is_err() {
                        return;
                    }
                    match r {
                        Some(v) => {
                            if b.write_all(&v).await.is_err() {
                                return;
                            }
                        }
                        None => return,
                    }
                }
                tokio::time::sleep(Duration::from_millis(20)).await;
                let _ = b.write_all(&verif).await;
            });
            let o = ApplyOptions {
                ack_timeout: Duration::from_millis(300),
                verify_for: Duration::from_secs(5),
            };
            let r = apply(&mut a, model, &cmds, &expected, &o).await;
            drop(a);
            let _ = task.await;
            r
        });
        match report {
            Err(_) => {
                o.t("E");
            }
            Ok(r) => {
                o.t(r.steps.len());
                for s in &r.steps {
                    o.t(s.index).x(s.command.as_bytes());
                    match &s.reply {
                        Reply::Ack => o.t("A"),
                        Reply::Refused(t) => o.t("R").x(t.as_bytes()),
                        Reply::Timeout => o.t("T"),
                    };
                }
                o.b(r.completed);
                match &r.verification {
                    None => {
                        o.b(false);
                    }
                    Some(v) => {
                        o.b(true).t(v.frames).t(v.types.len());
                        for (t, n) in &v.types {
                            o.t(t).t(n);
                        }
                        o.t(v.missing.len());
                        for m in &v.missing {
                            o.t(m);
                        }
                        o.t(v.ubx_rawx).t(v.ubx_sfrbx).b(v.ok);
                    }
                }
            }
        }
        c.case("scl_apply", &i, &o);
    }
}

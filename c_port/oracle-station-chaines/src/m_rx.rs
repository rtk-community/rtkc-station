//! receivers.rs : profils de récepteurs (u-blox X20P et sortie brute, débit des ports u-blox,
//! Unicore UM980, Septentrio mosaic), `render`, et récepteurs simulés relisant les commandes
//! produites puis altérées. Tout est public : appelé tel quel. Une panique du Rust (VALSET
//! tronqué) est notée « P ».

use crate::tok::{Corpus, Rng, W};
use std::io::Write;
use station_core::receivers::{self, BaseSetup, ReceiverModel, RxPort, SimState};

fn state(o: &mut W, s: &SimState) {
    o.t(s.rtcm.len());
    for (k, v) in &s.rtcm {
        o.t(k).f(*v);
    }
    o.x(s.mode.as_bytes());
    match s.ecef {
        Some(p) => o.f(p[0]).f(p[1]).f(p[2]),
        None => o.none(),
    };
    match s.llh {
        Some(p) => o.f(p[0]).f(p[1]).f(p[2]),
        None => o.none(),
    };
    o.of(s.rate_hz).b(s.saved);
    o.t(s.ubx.len());
    for (k, v) in &s.ubx {
        o.x(k.as_bytes()).f(*v);
    }
    o.ob(s.ubx_out);
    match s.dynmodel {
        Some(d) => o.t(d),
        None => o.none(),
    };
    o.t(s.sbf.len());
    for (k, v) in &s.sbf {
        o.x(k.as_bytes()).x(v.as_bytes());
    }
}

fn res(o: &mut W, r: std::thread::Result<anyhow::Result<SimState>>) {
    match r {
        Err(_) => {
            o.t("P");
        }
        Ok(Err(e)) => {
            o.t("E").x(format!("{e:#}").as_bytes());
        }
        Ok(Ok(s)) => {
            o.t("O");
            state(o, &s);
        }
    }
}

fn port_name(p: RxPort) -> &'static str {
    match p {
        RxPort::Uart1 => "uart1",
        RxPort::Uart2 => "uart2",
        RxPort::Usb => "usb",
        RxPort::Usb2 => "usb2",
    }
}

/// Altère une ligne de commande (remplacement, coupure, ajout de champ…).
fn alterer(g: &mut Rng, l: &str) -> String {
    let mots = ["COM1", "COM9", "USB1", "USB2", "RTCM", "RTCM99999", "MSM8", "MSM0", "x", "0", "-1", "1e9", "nan", "inf",
        "Stream11", "Stream0", "sec7", "Bogus", "RTCMv2", "NMEA", "", " ", "+", ",", "TIME", "BASE", "91.0", "é"];
    let mut v: Vec<String> = if l.contains(',') { l.split(',').map(|s| s.to_string()).collect() } else { l.split(' ').map(|s| s.to_string()).collect() };
    let sep = if l.contains(',') { "," } else { " " };
    match g.below(4) {
        0 if !v.is_empty() => {
            let k = g.below(v.len() as u64) as usize;
            v[k] = (*g.pick(&mots)).to_string();
        }
        1 if v.len() > 1 => {
            v.pop();
        }
        2 => v.push((*g.pick(&mots)).to_string()),
        _ => {
            let k = g.below(v.len().max(1) as u64) as usize;
            if k < v.len() {
                v[k].push_str(g.pick(&mots));
            }
        }
    }
    v.join(sep)
}

pub fn receivers<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x2EC_E17E);
    std::panic::set_hook(Box::new(|_| {}));
    let modeles = ["ublox_x20p", "x20p", "ublox_brut", "f9p_brut", "um980", "unicore_um982", "mosaic", "mosaic_g5", "septentrio_mosaic_x5", "UM980", "", "trimble"];
    let ports = ["uart1", "COM1", " Uart2 ", "usb", "usb1", "USB2", "com3", ""];
    for k in 0..6000usize {
        let mut i = W::new();
        let mut o = W::new();
        let m = *g.pick(&modeles);
        let p = *g.pick(&ports);
        i.x(m.as_bytes()).x(p.as_bytes());
        let model = ReceiverModel::parse(m);
        match &model {
            Ok(x) => o.t("O").x(x.name().as_bytes()).b(x.is_ublox()),
            Err(e) => o.t("E").x(format!("{e:#}").as_bytes()),
        };
        let port = RxPort::parse(p);
        match &port {
            Ok(x) => o.t("O").x(port_name(*x).as_bytes()),
            Err(e) => o.t("E").x(format!("{e:#}").as_bytes()),
        };
        let port = port.unwrap_or(RxPort::Usb);
        let sys_choix = [vec!['G', 'R', 'E', 'C'], vec!['G'], vec!['R', 'G'], vec!['E', 'C', 'G'], vec![], vec!['G', 'X'], vec!['C', 'C']];
        let s = BaseSetup {
            port,
            rate_hz: *g.pick(&[1, 1, 2, 5, 10, 20, 0, 21, 3]),
            msm: *g.pick(&[7, 7, 4, 5]),
            systems: g.pick(&sys_choix).clone(),
            ecef: match g.below(5) {
                0 => None,
                1 => Some([1.0, 2.0, 3.0]),
                2 => Some([4201000.5 + g.f64_in(1.0), 177000.25, 4779000.75 - g.f64_in(1.0)]),
                3 => Some([-2700000.123456, -4290000.9876, 3850000.5]),
                _ => Some([6378137.0, 0.0, 0.0]),
            },
            survey_s: *g.pick(&[300, 0, 60, 4_000_000_000]),
            position_every_s: *g.pick(&[10, 1, 5, 300, 0x8000_0000]),
            ephemeris_every_s: *g.pick(&[10, 1, 60, 120]),
            persist: g.chance(1, 3),
        };
        i.t(port_name(port)).t(s.rate_hz).t(s.msm).t(s.systems.len());
        for ch in &s.systems {
            i.t(*ch as u32);
        }
        match s.ecef {
            Some(e) => i.f(e[0]).f(e[1]).f(e[2]),
            None => i.none(),
        };
        i.t(s.survey_s).t(s.position_every_s).t(s.ephemeris_every_s).b(s.persist);
        match s.validate() {
            Ok(()) => {
                o.t("O");
                for (t, e) in s.messages() {
                    o.t(t).t(e);
                }
            }
            Err(e) => {
                o.t("E").x(format!("{e:#}").as_bytes());
            }
        };
        // Profils, rendu et relecture par le récepteur simulé (commandes intactes ou altérées).
        let alt = k % 2 == 1;
        i.b(alt);
        match receivers::ublox_x20p(&s) {
            Ok(mut fr) => {
                o.t("O").t(fr.len());
                for f in &fr {
                    o.x(f);
                }
                if alt && !fr.is_empty() {
                    let j = g.below(fr.len() as u64) as usize;
                    match g.below(3) {
                        0 => {
                            let n = g.below(fr[j].len() as u64) as usize;
                            fr[j].truncate(n);
                        }
                        1 => {
                            let n = g.below(fr[j].len() as u64) as usize;
                            fr[j][n] ^= 0x10;
                        }
                        _ => {
                            // VALSET recalculé dont la charge est tronquée en plein milieu d'une clé.
                            let p = fr[j][6..fr[j].len() - 2].to_vec();
                            let cut = (g.below(p.len() as u64) as usize).max(0);
                            let mut f = vec![0xB5, 0x62, 0x06, 0x8A];
                            f.extend((cut as u16).to_le_bytes());
                            f.extend(&p[..cut]);
                            let (mut a, mut b) = (0u8, 0u8);
                            for &x in &f[2..] {
                                a = a.wrapping_add(x);
                                b = b.wrapping_add(a);
                            }
                            f.extend([a, b]);
                            fr[j] = f;
                        }
                    }
                    i.x(&fr[j]).t(j);
                }
                let fr2 = fr.clone();
                res(&mut o, std::panic::catch_unwind(move || receivers::sim_ublox(&fr2, port)));
            }
            Err(e) => {
                o.t("E").x(format!("{e:#}").as_bytes());
            }
        };
        match receivers::ublox_raw(&s) {
            Ok(fr) => {
                o.t("O").t(fr.len());
                for f in &fr {
                    o.x(f);
                }
                res(&mut o, std::panic::catch_unwind(move || receivers::sim_ublox(&fr, port)));
            }
            Err(e) => {
                o.t("E").x(format!("{e:#}").as_bytes());
            }
        };
        let baud = *g.pick(&[38_400u32, 115_200, 921_600, 9_600, 0]);
        i.t(baud);
        match receivers::ublox_uart_baud(port, baud, s.persist) {
            Ok(f) => o.t("O").x(&f),
            Err(e) => o.t("E").x(format!("{e:#}").as_bytes()),
        };
        for (nom, r) in [("u", receivers::unicore_um980(&s)), ("s", receivers::septentrio_mosaic(&s))] {
            match r {
                Ok(mut l) => {
                    o.t("O").t(l.len());
                    for x in &l {
                        o.x(x.as_bytes());
                    }
                    if alt && !l.is_empty() {
                        let j = g.below(l.len() as u64) as usize;
                        l[j] = alterer(&mut g, &l[j]);
                        i.x(l[j].as_bytes()).t(j);
                    }
                    let l2 = l.clone();
                    if nom == "u" {
                        res(&mut o, std::panic::catch_unwind(move || receivers::sim_unicore(&l2)));
                    } else {
                        res(&mut o, std::panic::catch_unwind(move || receivers::sim_septentrio(&l2)));
                    }
                }
                Err(e) => {
                    o.t("E").x(format!("{e:#}").as_bytes());
                }
            };
        }
        if let Ok(x) = &model {
            match receivers::render(*x, &s) {
                Ok(r) => o.t("O").x(r.as_bytes()),
                Err(e) => o.t("E").x(format!("{e:#}").as_bytes()),
            };
        }
        c.case("sc_receivers", &i, &o);
    }
    let _ = std::panic::take_hook();
}

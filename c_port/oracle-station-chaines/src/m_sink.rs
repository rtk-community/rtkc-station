//! input.rs : `Sink` (tramage RTCM, conversion UBX RAWX/SFRBX et SBF MeasEpoch/navigation brute
//! en MSM7 et éphémérides RTCM, priorité au RTCM natif, rediffusion des éphémérides chaque minute,
//! compteurs de l'entrée). `Sink` est privé : recopié ici avec l'instant donné (au lieu de
//! `now_ms()`) et sans canal ; les convertisseurs de gnss-engine sont appelés tels quels.

use crate::tok::{Corpus, Rng, W};
use gnss_codec::{Frame, Framer};
use gnss_engine::eph::Ephemeris;
use gnss_engine::sim::{SimConfig, SimWorld};
use gnss_engine::time::Epoch;
use std::io::Write;

fn is_obs(t: u16) -> bool {
    (1071..=1137).contains(&t) || (1001..=1004).contains(&t) || (1009..=1012).contains(&t)
}
fn is_eph(t: u16) -> bool {
    matches!(t, 1019 | 1020 | 1041 | 1042 | 1044 | 1045 | 1046)
}
fn rtcm(payload: &[u8]) -> Option<Frame> {
    gnss_codec::try_encode_frame(payload).ok().map(|raw| Frame { raw })
}
fn eph_payload(e: &Ephemeris) -> Option<Vec<u8>> {
    match e {
        Ephemeris::Kepler(k) => gnss_engine::eph::to_rtcm(k),
        Ephemeris::Glonass(g) => gnss_engine::eph::to_rtcm_glonass(g),
    }
}

#[derive(Default)]
struct Counters {
    bytes: u64,
    frames: u64,
    crc_errors: u64,
    discarded: u64,
    ubx: bool,
    sbf: bool,
    antenna_seen_ok: bool,
    health: u64,
}

struct Sink {
    framer: Framer,
    ubx: gnss_engine::ubx::Converter,
    sbf: gnss_engine::sbf::Converter,
    msm7: gnss_engine::obs::Msm7Encoder,
    native_obs_ms: i64,
    native_eph_ms: i64,
    rebroadcast_ms: i64,
}

impl Sink {
    fn new() -> Self {
        Sink {
            framer: Framer::new(),
            ubx: gnss_engine::ubx::Converter::new(0),
            sbf: gnss_engine::sbf::Converter::new(0),
            msm7: gnss_engine::obs::Msm7Encoder::new(),
            native_obs_ms: i64::MIN / 2,
            native_eph_ms: i64::MIN / 2,
            rebroadcast_ms: i64::MIN / 2,
        }
    }

    fn convert_raw(&mut self, data: &[u8], native: &[Frame], now: i64) -> (Vec<Frame>, bool, bool) {
        for f in native {
            let t = f.msg_type();
            if is_obs(t) {
                self.native_obs_ms = now;
            }
            if is_eph(t) {
                self.native_eph_ms = now;
            }
        }
        self.ubx.time_hint = Some(Epoch::from_unix_utc(now as f64 / 1000.0));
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
            v.extend(out.ephemerides.iter().filter_map(eph_payload).filter_map(|p| rtcm(&p)));
            if !out.epochs.is_empty() && now - self.rebroadcast_ms >= 60_000 {
                self.rebroadcast_ms = now;
                // Écart voulu : `ephemerides()` parcourt un HashMap (ordre au hasard d'une exécution
                // à l'autre) ; le C range ces trames par octets, la recopie aussi.
                let mut rb: Vec<Frame> = self.ubx.ephemerides().chain(self.sbf.ephemerides()).filter_map(eph_payload).filter_map(|p| rtcm(&p)).collect();
                rb.sort_by(|a, b| a.raw.cmp(&b.raw));
                v.extend(rb);
            }
        }
        (v, ubx, sbf)
    }

    fn push(&mut self, data: &[u8], now: i64, i: &mut Counters) -> Vec<Frame> {
        self.framer.push(data);
        let mut frames = self.framer.drain_frames();
        let (converted, ubx, sbf) = self.convert_raw(data, &frames, now);
        let used = !converted.is_empty();
        frames.extend(converted);
        i.bytes += data.len() as u64;
        i.frames += frames.len() as u64;
        if self.sbf.meas > 0 {
            i.crc_errors = self.sbf.deframer.crc_errors;
            i.discarded = 0;
        } else if self.ubx.rawx > 0 {
            i.crc_errors = self.ubx.deframer.checksum_errors;
            i.discarded = 0;
        } else {
            i.crc_errors = self.framer.crc_errors;
            i.discarded = self.framer.discarded;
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
            i.health += 1;
        }
        frames
    }
}

/// Flux brut d'un récepteur simulé : UBX, SBF, RTCM natif ou mélange.
fn flux(g: &mut Rng) -> Vec<u8> {
    let start = Epoch::from_gps(2390 + g.below(3) as i64, (g.below(600_000) as f64).floor());
    let cfg = SimConfig { seed: g.next(), start, ..Default::default() };
    let mut world = SimWorld::new(cfg);
    let mode = g.below(5);
    let mut out = Vec::new();
    let n = g.below(6) + 1;
    for e in 0..n {
        let t = start + e as f64;
        let ep = world.next_epoch(t);
        if e == 0 || g.chance(1, 4) {
            for sat in world.nav.sats().into_iter().take(6) {
                for eph in world.nav.all(sat).take(1) {
                    match mode {
                        0 | 3 => {
                            for f in gnss_engine::ubx::encode_sfrbx(eph, t) {
                                out.extend(f);
                            }
                        }
                        1 => {
                            for f in gnss_engine::sbf::encode_raw_nav(eph, t) {
                                out.extend(f);
                            }
                        }
                        _ => {
                            if let Some(p) = eph_payload(eph) {
                                out.extend(gnss_codec::encode_frame(&p));
                            }
                        }
                    }
                }
            }
        }
        match mode {
            0 => out.extend(gnss_engine::ubx::encode_rawx(&ep)),
            1 => out.extend(gnss_engine::sbf::encode_meas_epoch(&ep)),
            2 => {
                for p in gnss_engine::obs::encode_msm7(&ep, 3) {
                    out.extend(gnss_codec::encode_frame(&p));
                }
            }
            3 => {
                out.extend(gnss_engine::ubx::encode_rawx(&ep));
                for p in gnss_engine::obs::encode_msm7(&ep, 3).into_iter().take(1) {
                    out.extend(gnss_codec::encode_frame(&p));
                }
            }
            _ => {
                out.extend(gnss_engine::sbf::encode_meas_epoch(&ep));
                out.extend(gnss_engine::ubx::encode_rawx(&ep));
            }
        }
        if g.chance(1, 5) {
            let k = g.below(30) as usize;
            out.extend(g.bytes(k));
        }
    }
    if g.chance(1, 6) && !out.is_empty() {
        let k = g.below(out.len() as u64) as usize;
        out[k] ^= 0x40;
    }
    out
}

/// Jeux du banc : `rtcm.bin` (MSM7 et éphémérides de 8 époques, une époque par seconde),
/// `rtcm2.bin` (autre récepteur, autres constellations), `ubx.bin` (RAWX et SFRBX) et `sbf.bin`
/// (MeasEpoch et navigation brute). Chaque fichier : époques séparées par une ligne d'index
/// `<nom>.idx` (positions de début d'époque), pour que le banc envoie époque par époque.
pub fn jeux(dir: &std::path::Path) {
    std::fs::create_dir_all(dir).expect("dossier des jeux");
    for (nom, mode, seed) in [("rtcm", 2u64, 11u64), ("rtcm2", 5, 12), ("ubx", 0, 13), ("sbf", 1, 14)] {
        let start = Epoch::from_gps(2391, 345_600.0);
        let cfg = SimConfig { seed, start, ..Default::default() };
        let mut world = SimWorld::new(cfg);
        let mut out = Vec::new();
        let mut idx = Vec::new();
        for e in 0..8 {
            idx.push(out.len());
            let t = start + e as f64;
            let ep = world.next_epoch(t);
            if e == 0 || e == 4 {
                for sat in world.nav.sats().into_iter().take(8) {
                    for eph in world.nav.all(sat).take(1) {
                        match mode {
                            0 => {
                                for f in gnss_engine::ubx::encode_sfrbx(eph, t) {
                                    out.extend(f);
                                }
                            }
                            1 => {
                                for f in gnss_engine::sbf::encode_raw_nav(eph, t) {
                                    out.extend(f);
                                }
                            }
                            _ => {
                                if let Some(p) = eph_payload(eph) {
                                    out.extend(gnss_codec::encode_frame(&p));
                                }
                            }
                        }
                    }
                }
            }
            match mode {
                0 => out.extend(gnss_engine::ubx::encode_rawx(&ep)),
                1 => out.extend(gnss_engine::sbf::encode_meas_epoch(&ep)),
                _ => {
                    let msm: Vec<Vec<u8>> = gnss_engine::obs::encode_msm7(&ep, if mode == 5 { 9 } else { 3 });
                    for p in msm {
                        let t = gnss_codec::frame::msg_type(&p);
                        // Second récepteur : GLONASS et BeiDou seulement (complément).
                        if mode == 5 && !(1081..=1087).contains(&t) && !(1121..=1127).contains(&t) {
                            continue;
                        }
                        out.extend(gnss_codec::encode_frame(&p));
                    }
                }
            }
        }
        std::fs::write(dir.join(format!("{nom}.bin")), &out).expect("jeu");
        let s: Vec<String> = idx.iter().map(|i| i.to_string()).collect();
        std::fs::write(dir.join(format!("{nom}.idx")), s.join("\n")).expect("index");
    }
}

pub fn sink<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x51_4E_C0);
    let n_cas = std::env::var("ST_CHAINES_SINK").ok().and_then(|v| v.parse().ok()).unwrap_or(500);
    for _ in 0..n_cas {
        let data = flux(&mut g);
        let mut s = Sink::new();
        let mut cn = Counters::default();
        let mut i = W::new();
        let mut o = W::new();
        let mut now: i64 = 1_763_700_000_000 + g.below(1 << 30) as i64;
        let mut pos = 0;
        let mut parts = Vec::new();
        while pos < data.len() {
            let k = (*g.pick(&[1usize, 7, 64, 256, 1000, 8192])).min(data.len() - pos);
            now += *g.pick(&[0i64, 1, 200, 1000, 5001, 60_000, 120_001]);
            parts.push((now, data[pos..pos + k].to_vec()));
            pos += k;
        }
        i.t(parts.len());
        for (t, p) in &parts {
            i.t(t).x(p);
            let fs = s.push(p, *t, &mut cn);
            o.t(fs.len());
            for f in &fs {
                o.x(&f.raw);
            }
            o.t(cn.bytes).t(cn.frames).t(cn.crc_errors).t(cn.discarded).b(cn.ubx).b(cn.sbf).b(cn.antenna_seen_ok).t(cn.health);
        }
        c.case("sc_sink", &i, &o);
    }
}

/// hotplug.rs (partie pure) et `setup::sniff` (comptes) : `classify`, `device_key`,
/// `model_hint`, `native_usb`, `chain_id`.
pub fn hotplug<O: Write>(c: &mut Corpus<O>) {
    use station_core::hotplug;
    let mut g = Rng(0x407_9106);
    let labels = [
        "usb-u-blox_AG_-_www.u-blox.com_u-blox_GNSS_receiver-if00", "usb-Septentrio_Septentrio_USB_Device_3011-if02",
        "usb-FTDI_FT230X_Basic_UART_FX000001-if00-port0", "usb-Silicon_Labs_CP2102_USB_to_UART_0001-if00-port0",
        "usb-1a86_USB_Serial-if00-port0", "usb-Prolific_Technology_Inc._USB-Serial_Controller-if00-port0",
        "usb-UNICORE_UM980_SN-9-if00", "usb-Trimble_R10-if01", "usb-Inconnu_X-if-if03", "usb-__-if00", "PL2303", "um982",
        "usb-ab_CD-ef!gh-if00", "",
    ];
    let mut flux_cache: Vec<Vec<u8>> = Vec::new();
    for _ in 0..40 {
        flux_cache.push(flux(&mut g));
    }
    for k in 0..4000usize {
        let label = (*g.pick(&labels)).to_string();
        let target = if g.chance(1, 2) { Some(std::path::PathBuf::from(*g.pick(&["/dev/ttyACM0", "/dev/ttyUSB1", "/dev/pts/3"]))) } else { None };
        let mut existing: Vec<String> = Vec::new();
        for _ in 0..g.below(4) {
            existing.push((*g.pick(&["ublox", "ublox2", "septentrio", "rx-fx000001", "recepteur", "rx-0001", "base"])).to_string());
        }
        let mut buf = if k % 3 == 0 { flux_cache[k % 40].clone() } else { Vec::new() };
        if g.chance(1, 3) {
            for _ in 0..g.below(5) {
                buf.extend(g.pick(&[&b"$GPGGA,1,2*47\r\n"[..], b"$GNRMC*00\n", b"  $X*\r", b"$GGA*", b"\xc3\xa9$GPGSV,1*2\n"]).iter());
            }
        }
        if g.chance(1, 4) {
            let n = g.below(300) as usize;
            buf.extend(g.bytes(n));
        }
        let mut i = W::new();
        let mut o = W::new();
        i.x(label.as_bytes());
        match &target {
            Some(t) => i.x(t.to_string_lossy().as_bytes()),
            None => i.none(),
        };
        i.t(existing.len());
        for e in &existing {
            i.x(e.as_bytes());
        }
        i.x(&buf);
        o.x(hotplug::device_key(&label).as_bytes());
        match hotplug::model_hint(&label) {
            Some(m) => o.x(m.as_bytes()),
            None => o.none(),
        };
        o.b(hotplug::native_usb(&label, target.as_deref()));
        o.x(hotplug::chain_id(&label, &existing).as_bytes());
        let s = station_core::setup::sniff(&buf);
        o.t(s.rtcm_frames).t(s.nmea_sentences).t(s.ubx_frames).t(s.ubx_rawx).t(s.sbf_blocks).t(s.sbf_meas).b(s.has_observations);
        let (f, u) = hotplug::classify(&s);
        match f {
            Some(f) => o.x(f.as_bytes()),
            None => o.none(),
        };
        o.b(u);
        c.case("sc_hotplug", &i, &o);
    }
}

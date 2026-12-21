//! pipeline.rs (`Processor` : filtre, réécriture de la position et du matériel déclarés,
//! identifiant de station, injection des 1005/1006, 1033, 1230, résumé des observations) et
//! output.rs (`Shaper` : filtre propre à un caster, ADVNULLANTENNA, centre de phase). La
//! configuration est donnée en TOML (`Config::parse` des deux côtés) ; suites d'événements
//! (trame, pas d'injection, entrée active) avec leurs instants.

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use gnss_codec::station::{encode_1005, encode_1033, encode_1230, GlonassBias, ReceiverInfo, StationPosition};
use std::io::Write;
use station_core::config::{Config, Output};
use station_core::output::Shaper;
use station_core::pipeline::Processor;
use station_core::state::PipelineStatus;

/// Écrivain de bits (même convention que gnss_codec::bits::BitWriter).
struct Bits {
    b: Vec<u8>,
    n: usize,
}
impl Bits {
    fn new() -> Self {
        Bits { b: Vec::new(), n: 0 }
    }
    fn u(&mut self, v: u64, k: usize) {
        for i in (0..k).rev() {
            if self.n % 8 == 0 {
                self.b.push(0);
            }
            if (v >> i) & 1 != 0 {
                let l = self.b.len() - 1;
                self.b[l] |= 0x80 >> (self.n % 8);
            }
            self.n += 1;
        }
    }
}

fn msm(g: &mut Rng, t: u16, station: u16, epoch: u32) -> Vec<u8> {
    let mut w = Bits::new();
    w.u(t as u64, 12);
    w.u(station as u64, 12);
    w.u(epoch as u64, 30);
    w.u(g.below(2), 1);
    w.u(0, 18);
    let nsat = g.below(9) as usize;
    let mut sats = 0u64;
    for _ in 0..nsat {
        sats |= 1 << g.below(64);
    }
    let nsig = g.below(4) as usize + 1;
    let mut sigs = 0u64;
    for _ in 0..nsig {
        sigs |= 1 << g.below(32);
    }
    w.u(sats, 64);
    w.u(sigs, 32);
    let ncell = sats.count_ones() as usize * sigs.count_ones() as usize;
    if ncell <= 64 {
        let v = g.next();
        w.u(v & if ncell == 64 { u64::MAX } else { (1u64 << ncell) - 1 }, ncell);
    }
    let mut b = w.b;
    let k = g.below(6) as usize;
    b.extend(g.bytes(k));
    b
}

fn trame(g: &mut Rng) -> Vec<u8> {
    let r = g.below(4096) as u16;
    let station = *g.pick(&[0u16, 1, 4095, 2003, r]);
    let payload = match g.below(10) {
        0 | 1 | 2 => {
            let t = *g.pick(&[1074u16, 1077, 1084, 1087, 1094, 1097, 1124, 1127, 1117, 1137, 1071]);
            let (a, b) = (g.below(604_800_000) as u32, (g.next() as u32) & 0x3fff_ffff);
            let e = *g.pick(&[a, 1000, 2000, 1000, b]);
            msm(g, t, station, e)
        }
        3 => {
            let p = StationPosition {
                msg_type: *g.pick(&[1005, 1006]),
                station_id: station,
                itrf_year: 0,
                gps: true,
                glonass: g.chance(1, 2),
                galileo: true,
                x: *g.pick(&[4201000.5, 0.0, 6378137.0, -1.0, 1_000_000.0, 4201000.123]),
                y: *g.pick(&[177000.25, 0.0, 12.5]),
                z: *g.pick(&[4779000.75, 0.0, -10.0]),
                antenna_height: g.chance(1, 2).then(|| *g.pick(&[0.0, 1.5, 0.1234])),
                ..Default::default()
            };
            encode_1005(&p)
        }
        4 => encode_1033(&ReceiverInfo {
            station_id: station,
            antenna: (*g.pick(&["TRM59800.00     NONE", "", "LEIAR25.R4      LEIT"])).into(),
            antenna_setup_id: g.below(4) as u8,
            antenna_serial: (*g.pick(&["", "5111354062"])).into(),
            receiver: (*g.pick(&["SEPT POLARX5", "", "u-blox ZED-F9P"])).into(),
            firmware: (*g.pick(&["5.6.0", "HPG 1.32"])).into(),
            receiver_serial: (*g.pick(&["", "3014248"])).into(),
        }),
        5 => encode_1230(&GlonassBias { station_id: station, aligned: g.chance(1, 2), ..Default::default() }),
        6 => {
            let mut w = Bits::new();
            let t = *g.pick(&[1007u16, 1008, 1019, 1020, 1042, 1045, 1046, 4072, 1013, 1230]);
            w.u(t as u64, 12);
            w.u(station as u64, 12);
            let mut b = w.b;
            let k = g.below(30) as usize;
            b.extend(g.bytes(k));
            b
        }
        7 => {
            let k = g.below(3) as usize;
            g.bytes(k)
        }
        _ => {
            let mut w = Bits::new();
            w.u(*g.pick(&[1004u16, 1012, 1001, 1002, 1009, 1010]) as u64, 12);
            w.u(station as u64, 12);
            let mut b = w.b;
            let k = g.below(20) as usize + 3;
            b.extend(g.bytes(k));
            b
        }
    };
    gnss_codec::encode_frame(&payload)
}

fn config(g: &mut Rng) -> String {
    let mut s = String::from("[[pipeline]]\nid = \"base\"\n");
    match g.below(4) {
        0 => s.push_str("[pipeline.filter]\ndrop_types = [1230]\n"),
        1 => s.push_str("[pipeline.filter]\nkeep_types = [1005, 1006, 1033, 1077, 1087, 1127]\n"),
        _ => {}
    }
    if g.chance(4, 5) {
        s.push_str(&format!("[pipeline.station]\nstation_id = {}\n", g.pick(&[0, 1, 4095, 17, 2003])));
        if g.chance(3, 4) {
            s.push_str(&format!("ecef = [{}, {}, {}]\n", g.pick(&["4201000.5", "4201010.0", "0.0"]), g.pick(&["177000.25", "177001.5"]), g.pick(&["4779000.75", "4779002.0"])));
        }
        if g.chance(1, 2) {
            s.push_str(&format!("antenna_height_m = {}\n", g.pick(&["0.0", "1.5", "0.0815"])));
        }
        if g.chance(1, 2) {
            s.push_str(&format!("antenna = \"{}\"\n", g.pick(&["TRM59800.00     NONE", "ADVNULLANTENNA", "é"])));
        }
        if g.chance(1, 3) {
            s.push_str("antenna_serial = \"12345\"\n");
        }
        if g.chance(1, 3) {
            s.push_str("receiver = \"SEPT MOSAIC-X5\"\nfirmware = \"4.14.4\"\n");
        }
        if g.chance(1, 4) {
            s.push_str("receiver_serial = \"99\"\n");
        }
        if g.chance(1, 2) {
            s.push_str(&format!("inject_every_s = {}\n", g.pick(&[0, 1, 5, 10])));
        }
        if g.chance(1, 3) {
            s.push_str("glonass_biases = \"aligned\"\n");
        }
        if g.chance(1, 2) {
            s.push_str(&format!("antenna_pco_l1_neu_mm = [{}, {}, {}]\n", g.pick(&["1.2", "0.0", "-3.5"]), g.pick(&["0.5", "0.0"]), g.pick(&["66.3", "120.0"])));
        }
    }
    s.push_str("[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:9\"\n");
    for k in 0..g.below(3) + 1 {
        s.push_str(&format!("[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"127.0.0.1\"\nport = 9\nmountpoint = \"M{k}\"\n"));
        if g.chance(1, 2) {
            s.push_str("antenna = \"null\"\n");
        }
        match g.below(4) {
            0 => s.push_str("drop_types = [1033]\n"),
            1 => s.push_str("keep_types = [1005, 1006, 1007, 1008, 1033, 1077]\n"),
            _ => {}
        }
    }
    s
}

fn obs(w: &mut W, st: &PipelineStatus) {
    let o = &st.obs;
    w.t(st.filtered).t(st.rewritten).t(st.injected);
    w.ou(o.station_id.map(u64::from));
    match o.latency_ms {
        Some(l) => w.t(l),
        None => w.none(),
    };
    match o.position_source {
        Some(s) => w.x(s.as_bytes()),
        None => w.none(),
    };
    w.of(o.receiver_offset_m);
    w.t(o.satellites.len());
    for (k, v) in &o.satellites {
        w.x(k.as_bytes()).t(v);
    }
    w.t(o.bands.len());
    for (k, v) in &o.bands {
        w.x(k.as_bytes()).t(v.len());
        for b in v {
            w.x(b.as_bytes());
        }
    }
}

pub fn pipeline<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x919_E11E);
    for _ in 0..4000 {
        let toml = config(&mut g);
        let cfg = Config::parse(&toml).expect("configuration du banc");
        let p = &cfg.pipelines[0];
        let mut pr = Processor::new(p.station.clone(), p.filter.clone());
        let shapers: Vec<Shaper> = p
            .outputs
            .iter()
            .filter_map(|o| match o {
                Output::Ntrip { drop_types, keep_types, antenna, .. } => {
                    Some(Shaper::new(drop_types.clone(), keep_types.clone(), *antenna, p.station.as_ref()))
                }
                _ => None,
            })
            .collect();
        let mut st = PipelineStatus {
            id: "base".into(),
            position_declared: false,
            active_input: Some(0),
            inputs: vec![],
            outputs: vec![],
            frames_out: 0,
            filtered: 0,
            rewritten: 0,
            injected: 0,
            standby_frames: 0,
            switches: 0,
            switch_times_ms: Vec::new(),
            types: Default::default(),
            obs: Default::default(),
            sky: vec![],
            sky_position: None,
            autonomous_position: None,
            antenna_group: None,
            complete: None,
        };
        let mut i = W::new();
        i.x(toml.as_bytes());
        let mut o = W::new();
        let n = g.below(40) + 1;
        i.t(n);
        let mut now: i64 = 1_763_700_000_000 + g.below(1 << 30) as i64;
        macro_rules! emit {
            ($o:expr, $f:expr, $t:expr) => {{
                $o.x(&$f).t($t);
                for s in &shapers {
                    match s.apply(&$f) {
                        Some(b) => $o.x(&b),
                        None => $o.none(),
                    };
                }
            }};
        }
        for _ in 0..n {
            now += *g.pick(&[0, 1, 500, 1000, 2999, 3000, 3001, 5000, 10_000, 15_000, 60_000]);
            let op = g.below(10);
            i.t(op).t(now);
            match op {
                0..=6 => {
                    let raw = trame(&mut g);
                    i.x(&raw);
                    let mut fr = gnss_codec::Framer::new();
                    fr.push(&raw);
                    match fr.next_frame() {
                        Some(f) => match pr.process(&f, now, &mut st) {
                            Some(out) => {
                                o.t(1);
                                emit!(o, out.frame, out.msg_type);
                            }
                            None => {
                                o.t(0);
                            }
                        },
                        None => {
                            o.t(2);
                        }
                    }
                }
                7 | 8 => {
                    let v = pr.tick(now, &mut st);
                    o.t(v.len());
                    for out in &v {
                        emit!(o, out.frame, out.msg_type);
                    }
                }
                _ => {
                    let k = g.below(3) as usize;
                    i.t(k);
                    pr.set_input(k);
                    o.b(pr.observations_recent(now));
                }
            }
        }
        obs(&mut o, &st);
        c.case("st_pipe_proc", &i, &o);
    }
    let _ = gen::chaine(&mut g, 1);
}

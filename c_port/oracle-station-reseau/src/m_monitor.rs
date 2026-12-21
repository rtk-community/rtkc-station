//! monitor.rs, partie pure : lecture de /proc (`parse_stat`, `parse_meminfo`, `parse_net_dev`,
//! `decode_throttled`), conditions et alertes (`conditions`, `update_alerts`), vue JSON de
//! `current` (hôte, chaînes, alertes), historique en colonnes (`history_of`). Les générateurs
//! d'état (`hote`, `chaine_now`, `alertes`) sont repris par m_snmp.

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use gnss_engine::rxhealth::{Antenna, RxHealth};
use serde_json::json;
use std::io::Write;
use station_core::monitor::{
    conditions, decode_throttled, history_of, parse_meminfo, parse_net_dev, parse_stat, update_alerts, Alert, Host,
    NetIf, OutNow, PipeNow, PipeSample, Sample,
};

pub fn f32_any(g: &mut Rng) -> f32 {
    match g.below(12) {
        0 => *g.pick(&[f32::NAN, f32::INFINITY, f32::NEG_INFINITY, -0.0, 0.0, f32::MAX, f32::MIN_POSITIVE, 1e-45, -1.0]),
        1 => f32::from_bits(g.next() as u32),
        2 | 3 => *g.pick(&[
            29.999998, 30.0, 30.000002, 76.9, 77.0, 79.99, 80.0, 84.99, 85.0, 86.0, 87.9, 88.0, 89.9, 90.0, 91.9, 92.0,
            96.9, 97.0, 99.5, 100.4, 100.5, 0.5, 1.5, 2.5, 72.0, 74.9, 75.0, 0.49999997,
        ]),
        4 => g.range_i(-20, 120) as f32 + g.below(8) as f32 * 0.125,
        5 => (g.next() % 100_000) as f32 / 7.0,
        _ => g.f64_in(110.0) as f32,
    }
}

fn of32(g: &mut Rng) -> Option<f32> {
    g.chance(3, 4).then(|| f32_any(g))
}

const ETATS_ENTREE: [&str; 9] =
    ["receiving", "maintenance", "silent", "connecting", "error", "absent", "disabled", "unplugged", "é"];
const ETATS_SORTIE: [&str; 11] = [
    "connected", "auth_refused", "not_found", "error", "retry", "conflict", "listening", "writing", "idle",
    "connecting", "disabled",
];
const POWER: [&str; 9] = [
    "under_voltage", "freq_capped", "throttled", "soft_temp_limit", "under_voltage_occurred",
    "freq_capped_occurred", "throttled_occurred", "soft_temp_limit_occurred", "x",
];
const IDS: [&str; 8] = ["base", "b", "EXA1", "chaîne-é", "a:b", "", "Pilier «nord»", "rover—2"];
const LABELS: [&str; 9] = [
    "ntrip v2 c:2101/M", "serveur tcp :2102", "caster local :2101", "série /dev/ttyACM0", "rinex 1s",
    "fichier /tmp/x", "ntrip v1 caster.example:2101/MP", "", "NTRIP",
];

pub fn texte(g: &mut Rng, ids: &[&str]) -> String {
    if g.chance(1, 2) {
        (*g.pick(ids)).to_string()
    } else {
        gen::chaine(g, 6)
    }
}

pub fn hote(g: &mut Rng) -> Host {
    let mut h = Host {
        hostname: texte(g, &["station", "rtkc", "pi-é", ""]),
        model: texte(g, &["Raspberry Pi 4 Model B Rev 1.4", ""]),
        kernel: texte(g, &["6.6.31+rpt-rpi-v8", ""]),
        cpus: g.below(9) as usize,
        cpu_pct: of32(g),
        load: [f32_any(g), if g.chance(1, 2) { g.below(20) as f32 + 0.5 } else { f32_any(g) }, f32_any(g)],
        cpu_freq_mhz: of32(g),
        temp_c: of32(g),
        mem_total_mb: of32(g),
        mem_used_pct: of32(g),
        swap_used_pct: of32(g),
        disk_path: texte(g, &["/etc/rtkc", "/var/lib/station"]),
        disk_total_gb: of32(g),
        disk_used_pct: of32(g),
        uptime_s: g.chance(3, 4).then(|| match g.below(3) {
            0 => g.next(),
            1 => u32::MAX as u64 + g.below(3) - 1,
            _ => g.below(1_000_000),
        }),
        net: vec![],
        throttled: g.chance(1, 3).then(|| g.next() as u32 & 0xf000f),
        power: vec![],
        power_measured: g.chance(1, 2),
        clock_synced: if g.chance(1, 4) { None } else { Some(g.chance(1, 2)) },
        station_rss_mb: of32(g),
    };
    for _ in 0..g.below(4) {
        h.net.push(NetIf {
            name: texte(g, &["eth0", "wlan0", "wg0"]),
            rx_bps: f32_any(g),
            tx_bps: f32_any(g),
            rx_bytes: g.next(),
            tx_bytes: g.below(1 << 40),
        });
    }
    for _ in 0..g.below(5) {
        h.power.push(*g.pick(&POWER));
    }
    h
}

pub fn sante(g: &mut Rng) -> RxHealth {
    RxHealth {
        antenna: *g.pick(&[Antenna::Ok, Antenna::Short, Antenna::Open, Antenna::NoCurrent, Antenna::Unknown]),
        temperature_c: g.chance(3, 4).then(|| match g.below(3) {
            0 => g.f64_any(),
            1 => *g.pick(&[71.9, 72.0, 74.99, 75.0, 84.9, 85.0, 86.0, 85.5, 84.5]),
            _ => g.range_i(-40, 100) as f64 + g.below(4) as f64 * 0.25,
        }),
        cpu_load_pct: g.chance(1, 2).then(|| g.next() as u8),
        cpu_overload: g.chance(1, 3),
        jamming: g.chance(1, 2).then(|| g.below(5) as u8),
        uptime_s: g.chance(1, 2).then(|| g.next() as u32),
    }
}

pub fn chaine_now(g: &mut Rng) -> PipeNow {
    let mut p = PipeNow {
        id: texte(g, &IDS),
        suspended: g.chance(1, 8),
        unplugged: g.chance(1, 8),
        active_input: g.chance(2, 3).then(|| g.below(3) as usize),
        input_label: g.chance(2, 3).then(|| texte(g, &LABELS)),
        input_state: g.chance(5, 6).then(|| *g.pick(&ETATS_ENTREE)),
        in_bps: f32_any(g),
        in_fps: f32_any(g),
        last_frame_age_s: g.chance(5, 6).then(|| f32_any(g)),
        crc_errors_step: if g.chance(1, 2) { 0 } else { g.below(1000) },
        satellites: g.below(80) as usize,
        latency_ms: g.chance(3, 4).then(|| match g.below(3) {
            0 => g.next() as i64,
            1 => g.range_i(2900, 3100),
            _ => g.range_i(-100, 20_000),
        }),
        receiver_offset_m: g.chance(1, 2).then(|| match g.below(3) {
            0 => g.f64_any(),
            1 => *g.pick(&[0.3, 0.30000000000000004, 0.29, 2.5, 0.12, 0.305, 1.005]),
            _ => g.f64_in(3.0),
        }),
        rx_health: g.chance(2, 3).then(|| sante(g)),
        antenna_seen_ok: g.chance(1, 2),
        outputs: vec![],
    };
    for _ in 0..g.below(4) {
        p.outputs.push(OutNow {
            kind: *g.pick(&["ntrip", "tcp_server", "file", "rinex", "ntrip_caster", "serial"]),
            label: texte(g, &LABELS),
            name: g.chance(1, 2).then(|| texte(g, &["EXA1", "Centipede", "é"])),
            state: *g.pick(&ETATS_SORTIE),
            bps: f32_any(g),
            bytes: g.next(),
            reconnects_step: g.below(5),
            connected_for_s: of32(g),
            last_error: g.chance(1, 2).then(|| texte(g, &["connexion refusée", "délai dépassé", ""])),
        });
    }
    p
}

pub fn chaines(g: &mut Rng) -> Vec<PipeNow> {
    (0..g.below(4)).map(|_| chaine_now(g)).collect()
}

pub fn alertes(g: &mut Rng, h: &Host, pipes: &[PipeNow]) -> Vec<Alert> {
    // Alertes actives plausibles : une partie des conditions du moment, et des clés au hasard.
    let mut v = Vec::new();
    for (k, l, m) in conditions(h, pipes, &[]) {
        if g.chance(1, 2) {
            v.push(Alert { key: k, level: if g.chance(1, 4) { "warning" } else { l }, message: m, since_ms: g.next() as i64 });
        }
    }
    for _ in 0..g.below(3) {
        let key = match g.below(4) {
            0 => (*g.pick(&["temp", "disk", "mem", "load", "clock", "power:throttled"])).to_string(),
            1 => format!("rx:{}:temp", g.pick(&IDS)),
            2 => format!("output:{}:0", g.pick(&IDS)),
            _ => gen::chaine(g, 5),
        };
        if v.iter().any(|a: &Alert| a.key == key) {
            continue;
        }
        v.push(Alert {
            key,
            level: *g.pick(&["warning", "critical"]),
            message: gen::chaine(g, 10),
            since_ms: match g.below(3) {
                0 => g.next() as i64,
                1 => g.range_i(-5000, 5000),
                _ => 1_700_000_000_000 + g.below(1 << 40) as i64,
            },
        });
    }
    v
}

fn ox(w: &mut W, s: Option<&str>) {
    match s {
        Some(s) => w.x(s.as_bytes()),
        None => w.none(),
    };
}
fn of(w: &mut W, v: Option<f32>) {
    w.of(v.map(f64::from));
}
fn oi(w: &mut W, v: Option<i64>) {
    match v {
        Some(v) => w.t(v),
        None => w.none(),
    };
}

pub fn w_host(w: &mut W, h: &Host) {
    w.x(h.hostname.as_bytes()).x(h.model.as_bytes()).x(h.kernel.as_bytes()).t(h.cpus);
    of(w, h.cpu_pct);
    for l in h.load {
        w.f(l as f64);
    }
    of(w, h.cpu_freq_mhz);
    of(w, h.temp_c);
    of(w, h.mem_total_mb);
    of(w, h.mem_used_pct);
    of(w, h.swap_used_pct);
    w.x(h.disk_path.as_bytes());
    of(w, h.disk_total_gb);
    of(w, h.disk_used_pct);
    w.ou(h.uptime_s).t(h.net.len());
    for n in &h.net {
        w.x(n.name.as_bytes()).f(n.rx_bps as f64).f(n.tx_bps as f64).t(n.rx_bytes).t(n.tx_bytes);
    }
    w.ou(h.throttled.map(u64::from)).t(h.power.len());
    for p in &h.power {
        w.x(p.as_bytes());
    }
    w.b(h.power_measured).ob(h.clock_synced);
    of(w, h.station_rss_mb);
}

fn antenne(a: Antenna) -> u64 {
    match a {
        Antenna::Ok => 0,
        Antenna::Short => 1,
        Antenna::Open => 2,
        Antenna::NoCurrent => 3,
        Antenna::Unknown => 4,
    }
}

pub fn w_pipe(w: &mut W, p: &PipeNow) {
    w.x(p.id.as_bytes()).b(p.suspended).b(p.unplugged).ou(p.active_input.map(|x| x as u64));
    ox(w, p.input_label.as_deref());
    ox(w, p.input_state);
    w.f(p.in_bps as f64).f(p.in_fps as f64);
    of(w, p.last_frame_age_s);
    w.t(p.crc_errors_step).t(p.satellites);
    oi(w, p.latency_ms);
    w.of(p.receiver_offset_m);
    match &p.rx_health {
        None => {
            w.none();
        }
        Some(h) => {
            w.t(antenne(h.antenna)).of(h.temperature_c).ou(h.cpu_load_pct.map(u64::from)).b(h.cpu_overload);
            w.ou(h.jamming.map(u64::from)).ou(h.uptime_s.map(u64::from));
        }
    }
    w.b(p.antenna_seen_ok).t(p.outputs.len());
    for o in &p.outputs {
        w.x(o.kind.as_bytes()).x(o.label.as_bytes());
        ox(w, o.name.as_deref());
        w.x(o.state.as_bytes()).f(o.bps as f64).t(o.bytes).t(o.reconnects_step);
        of(w, o.connected_for_s);
        ox(w, o.last_error.as_deref());
    }
}

pub fn w_pipes(w: &mut W, ps: &[PipeNow]) {
    w.t(ps.len());
    for p in ps {
        w_pipe(w, p);
    }
}

pub fn w_alerts(w: &mut W, a: &[Alert]) {
    w.t(a.len());
    for x in a {
        w.x(x.key.as_bytes()).x(x.level.as_bytes()).x(x.message.as_bytes()).t(x.since_ms);
    }
}

fn ligne_proc(g: &mut Rng, cles: &[&str]) -> String {
    let mut s = String::new();
    match g.below(6) {
        0 => s.push_str(&gen::chaine(g, 12)),
        _ => {
            s.push_str(g.pick(cles));
            for _ in 0..g.below(12) {
                s.push_str(g.pick(&[" ", "  ", "\t", "\u{a0}", "\u{3000}"]));
                s.push_str(&match g.below(8) {
                    0 => g.next().to_string(),
                    1 => "+12".into(),
                    2 => "-3".into(),
                    3 => "x".into(),
                    4 => "18446744073709551616".into(),
                    5 => "1.5".into(),
                    _ => g.below(100_000).to_string(),
                });
            }
        }
    }
    s
}

fn texte_proc(g: &mut Rng, cles: &[&str]) -> String {
    let n = g.below(7);
    let mut s = String::new();
    for i in 0..n {
        s.push_str(&ligne_proc(g, cles));
        if i + 1 < n || g.chance(1, 2) {
            s.push_str(g.pick(&["\n", "\n", "\r\n", "\r"]));
        }
    }
    s
}

pub fn monitor<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x4D0_4170);
    // Lecture de /proc.
    let stat = "cpu  4705 356 584 3699 23 23 0 0 0 0\ncpu0 1393 280 260 914 4 6 0 0 0 0\ncpu1 1100 20 100 900 6 5 0 0 0 0\nintr 1\n";
    for k in 0..4000 {
        let s = if k == 0 {
            stat.to_string()
        } else {
            texte_proc(&mut g, &["cpu ", "cpu", "cpu0", "cpu1", "cpu12", "cpux", "intr", "cpu9 ", " cpu1"])
        };
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        match std::panic::catch_unwind(|| parse_stat(&s)) {
            Ok(Some((b, t, n))) => o.t(1).t(b).t(t).t(n),
            Ok(None) => o.t(0),
            Err(_) => o.t("panique"),
        };
        c.case("st_mon_stat", &i, &o);
    }
    let meminfo = "MemTotal:        3884188 kB\nMemFree:          230000 kB\nMemAvailable:    2913141 kB\nSwapTotal:        102396 kB\nSwapFree:          51198 kB\n";
    for k in 0..4000 {
        let s = if k == 0 {
            meminfo.to_string()
        } else {
            texte_proc(&mut g, &["MemTotal:", "MemAvailable:", "SwapTotal:", "SwapFree:", "MemTotal:x", "Mem", "SwapFreeX:"])
        };
        let (a, b, d) = parse_meminfo(&s);
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        o.of(a.map(f64::from)).of(b.map(f64::from)).of(d.map(f64::from));
        c.case("st_mon_meminfo", &i, &o);
    }
    for _ in 0..4000 {
        let mut s = String::new();
        for _ in 0..g.below(6) {
            let mut l = ligne_proc(&mut g, &["  eth0:", "lo:", " wlan0: ", "wg0:", "x", "eth0:", ":", "a:b:"]);
            if g.chance(1, 3) {
                l = format!("{}:{}", gen::chaine(&mut g, 3), (0..g.below(18)).map(|_| format!(" {}", g.below(3))).collect::<String>());
            }
            s.push_str(&l);
            s.push_str(g.pick(&["\n", "\r\n"]));
        }
        let m = parse_net_dev(&s);
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        o.t(m.len());
        for (k, (a, b)) in &m {
            o.x(k.as_bytes()).t(a).t(b);
        }
        c.case("st_mon_netdev", &i, &o);
    }
    for _ in 0..2000 {
        let w = if g.chance(1, 2) { g.next() as u32 } else { g.next() as u32 & 0xf000f };
        let mut i = W::new();
        i.t(w);
        let mut o = W::new();
        let d = decode_throttled(w);
        o.t(d.len());
        for x in d {
            o.x(x.as_bytes());
        }
        c.case("st_mon_throttled", &i, &o);
    }
    // Conditions, alertes et vue de `current`.
    for _ in 0..12_000 {
        let h = hote(&mut g);
        let ps = chaines(&mut g);
        let mut act = alertes(&mut g, &h, &ps);
        let now = match g.below(4) {
            0 => g.next() as i64,
            1 => *g.pick(&[i64::MIN, i64::MAX, 8_210_298_412_799_999, 8_210_298_412_800_000, -8_334_632_851_200_000, -8_334_632_851_200_001, -1, 0]),
            _ => 1_700_000_000_000 + g.below(1 << 41) as i64,
        };
        let mut i = W::new();
        w_host(&mut i, &h);
        w_pipes(&mut i, &ps);
        w_alerts(&mut i, &act);
        i.t(now);
        let conds = conditions(&h, &ps, &act);
        let mut o = W::new();
        o.t(conds.len());
        for (k, l, m) in &conds {
            o.x(k.as_bytes()).x(l.as_bytes()).x(m.as_bytes());
        }
        let ev = update_alerts(&mut act, conds, now);
        o.x(serde_json::to_string(&ev).unwrap().as_bytes());
        w_alerts(&mut o, &act);
        let v = json!({"host": h, "pipelines": ps, "alerts": act});
        o.x(v.to_string().as_bytes());
        c.case("st_mon_cond", &i, &o);
    }
    // Historique.
    for _ in 0..3000 {
        let n = match g.below(4) {
            0 => g.below(4),
            1 => g.below(300),
            _ => g.below(40),
        } as usize;
        let np = g.below(3) as usize;
        let layout: Vec<(String, Vec<String>)> = (0..g.below(3))
            .map(|_| (texte(&mut g, &IDS), (0..g.below(3)).map(|_| texte(&mut g, &["EXA1", "x"])).collect()))
            .collect();
        let samples: Vec<Sample> = (0..n)
            .map(|k| Sample {
                t: if g.chance(1, 8) { g.next() as i64 } else { k as i64 * 10_000 },
                cpu: of32(&mut g),
                temp: of32(&mut g),
                mem: of32(&mut g),
                disk: of32(&mut g),
                load1: f32_any(&mut g),
                rx_bps: f32_any(&mut g),
                tx_bps: f32_any(&mut g),
                pipes: (0..if g.chance(1, 6) { g.below(4) as usize } else { np })
                    .map(|_| {
                        let no = g.below(3) as usize;
                        PipeSample {
                            in_bps: f32_any(&mut g),
                            sats: g.next() as u16,
                            latency_ms: g.chance(2, 3).then(|| g.next() as i32),
                            out_bps: (0..if g.chance(1, 5) { g.below(3) as usize } else { no }).map(|_| f32_any(&mut g)).collect(),
                            out_ok: (0..if g.chance(1, 5) { g.below(3) as usize } else { no }).map(|_| g.chance(4, 5)).collect(),
                        }
                    })
                    .collect(),
            })
            .collect();
        let maxp = match g.below(3) {
            0 => g.below(12) as usize,
            1 => g.below(400) as usize,
            _ => *g.pick(&[usize::MAX, 10, 288, 360]),
        };
        let mut i = W::new();
        i.t(samples.len());
        for s in &samples {
            i.t(s.t);
            of(&mut i, s.cpu);
            of(&mut i, s.temp);
            of(&mut i, s.mem);
            of(&mut i, s.disk);
            i.f(s.load1 as f64).f(s.rx_bps as f64).f(s.tx_bps as f64).t(s.pipes.len());
            for p in &s.pipes {
                i.f(p.in_bps as f64).t(p.sats);
                oi(&mut i, p.latency_ms.map(i64::from));
                i.t(p.out_bps.len());
                for b in &p.out_bps {
                    i.f(*b as f64);
                }
                i.t(p.out_ok.len());
                for b in &p.out_ok {
                    i.b(*b);
                }
            }
        }
        i.t(layout.len());
        for (id, outs) in &layout {
            i.x(id.as_bytes()).t(outs.len());
            for o in outs {
                i.x(o.as_bytes());
            }
        }
        i.t(maxp);
        let refs: Vec<&Sample> = samples.iter().collect();
        let h = history_of(&refs, &layout, maxp);
        let mut o = W::new();
        o.x(h.to_string().as_bytes());
        c.case("st_mon_hist", &i, &o);
    }
}

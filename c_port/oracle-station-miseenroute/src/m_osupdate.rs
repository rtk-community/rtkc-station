//! Parité des parties pures de `osupdate.rs` : `parse` (état et avancement d'apt),
//! `parse_simulation` (`apt-get -s`) et `newer_kernel`, appelés tels quels. JSON de `Progress`
//! par serde_json (comme la route).

use std::io::Write;

use station_core::osupdate::{newer_kernel, parse, parse_simulation};

use crate::tok::{Corpus, Rng, W};

const ETATS: &[&str] = &[
    "running", "done", "failed", "idle", "", "running upgrade", "done refresh 1700000000 reboot=1", "failed upgrade 1700000000 upgrade",
    "running refresh 1699990000", "running upgrade -9223372036854775808", "done upgrade +17 reboot=0", "failed refresh x",
    "  running\tupgrade 1700000000  ", "done upgrade 1700000000 reboot=1 reboot=0",
];
const LIGNES: &[&str] = &[
    "phase:update", "phase:upgrade", "phase:x", "dlstatus:1:12.5:Retrieving file 1 of 3", "dlstatus:2:100:", "pmstatus:dpkg:37.25:Unpacking libc6",
    "pmstatus:x:150:Configuring", "pmstatus:x:-3", "pmerror:pkg:20:dpkg error: boom", "pmerror:pkg:20", "dlstatus:a:NaN:m",
    "dlstatus:a:inf:m:avec:deux:points", "  dlstatus:a: 55 :  espaces  ", "inconnu:a:10:m", "dlstatus:a", "", "pmstatus:z:99.95:Σ étape",
    "pmstatus:z:0.04:", "dlstatus:a:1e2:m",
];

pub fn osupdate<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x05_0bda7e);
    for _ in 0..4000 {
        let state = if g.chance(1, 4) {
            format!("{} {} {}", g.pick(&["running", "done", "failed"]), g.pick(&["upgrade", "refresh"]), g.range_i(1_699_000_000, 1_700_100_000))
        } else {
            g.pick(ETATS).to_string()
        };
        let n = g.below(12);
        let prog: Vec<&str> = (0..n).map(|_| *g.pick(LIGNES)).collect();
        let prog = prog.join(if g.chance(1, 5) { "\r\n" } else { "\n" });
        let now = 1_700_000_000 + g.range_i(-20_000, 20_000);
        let mut i = W::new();
        i.x(state.as_bytes()).x(prog.as_bytes()).t(now);
        let p = parse(&state, &prog, now);
        let mut o = W::new();
        o.x(serde_json::to_string(&p).unwrap().as_bytes());
        c.case("sm_os_parse", &i, &o);
    }
    const SIM: &[&str] = &[
        "Inst libc6 [2.36-9] (2.36-9+deb12u4 Debian:12.5/stable [arm64])", "Inst  nouveau (1.0 Debian)", "Inst x", "Inst ",
        "Conf libc6 (2.36-9+deb12u4 Debian:12.5/stable [arm64])", "Inst a [1] (", "Inst a [1] (  2.0  x)", "NOTE: simulation",
        "Inst Σ (é)", "Inst\tb (1)",
    ];
    for _ in 0..2000 {
        let n = g.below(8);
        let t: Vec<&str> = (0..n).map(|_| *g.pick(SIM)).collect();
        let t = t.join("\n");
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        let v = parse_simulation(&t);
        o.t(v.len());
        for (a, b) in &v {
            o.x(a.as_bytes()).x(b.as_bytes());
        }
        c.case("sm_os_sim", &i, &o);
    }
    const NOYAUX: &[&str] = &[
        "6.1.0-21-arm64", "6.1.0-22-arm64", "6.6.20+rpt-rpi-v8", "6.6.31+rpt-rpi-v8", "6.6.31+rpt-rpi-2712", "", "6.1.0-21-amd64",
        "18446744073709551616.1-v8", "6.6-v8", "6.6.31", "x-v8", "6.10.0-1-arm64",
    ];
    for _ in 0..2000 {
        let r = g.pick(NOYAUX).to_string();
        let n = g.below(5);
        let inst: Vec<String> = (0..n).map(|_| g.pick(NOYAUX).to_string()).collect();
        let mut i = W::new();
        i.x(r.as_bytes()).t(inst.len());
        for k in &inst {
            i.x(k.as_bytes());
        }
        let mut o = W::new();
        o.b(newer_kernel(&r, &inst));
        c.case("sm_os_kernel", &i, &o);
    }
}

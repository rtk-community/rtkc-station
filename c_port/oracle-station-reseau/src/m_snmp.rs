//! snmp.rs, partie pure : `parse_oid`, `SnmpConfig::validate`, BER (`encode_value`,
//! `decode_request`, `encode_request`, `decode_response`), `objects`, `answer`. La boucle UDP
//! (`serve`) est comparée par le banc réseau.

use crate::gen;
use crate::m_monitor::{alertes, chaines, hote, w_alerts, w_host, w_pipes};
use crate::tok::{Corpus, Rng, W};
use std::io::Write;
use station_core::monitor;
use station_core::snmp::{
    answer, decode_request, decode_response, encode_request, encode_value, objects, parse_oid, SnmpConfig, Value,
    DEFAULT_ROOT, GET, GETBULK, GETNEXT, RESPONSE, SET,
};

fn w_oid(w: &mut W, o: &[u32]) {
    w.t(o.len());
    for a in o {
        w.t(a);
    }
}

fn w_vbs(w: &mut W, v: &[(Vec<u32>, Value)]) {
    w.t(v.len());
    for (o, x) in v {
        w_oid(w, o);
        w.x(&encode_value(x));
    }
}

fn oid_texte(g: &mut Rng) -> String {
    match g.below(8) {
        0 => gen::chaine(g, 10),
        1 => (*g.pick(&[
            DEFAULT_ROOT, ".1.3.6.1.4.1.99999", " 1.3.6.1.4.1.1 ", "1.3", "1", "", "0.39", "0.40", "1.40", "2.40",
            "3.1", "2.4294967295", "1.3.6.1.4.1.4294967296", "1..3", "1.3.", "+1.3", "-1.3", "1.3.6.1.2.1.1",
            "1.3.6.1.4", "1.3.6.1.4.1", "1.3.6.2.4.1", "..1.3.6.1.4.1.5", "1.3.6.1.4.1.٣",
        ])).to_string(),
        _ => {
            let n = g.below(10);
            let mut s = String::new();
            if g.chance(1, 6) {
                s.push('.');
            }
            for k in 0..n {
                if k > 0 {
                    s.push('.');
                }
                s.push_str(&match g.below(6) {
                    0 => g.next().to_string(),
                    1 => (g.next() as u32).to_string(),
                    2 => "0".into(),
                    _ => g.below(50).to_string(),
                });
            }
            s
        }
    }
}

fn oid_au_hasard(g: &mut Rng, objs: &[(Vec<u32>, Value)], root: &[u32]) -> Vec<u32> {
    match g.below(8) {
        0 | 1 if !objs.is_empty() => objs[g.below(objs.len() as u64) as usize].0.clone(),
        2 if !objs.is_empty() => {
            let mut o = objs[g.below(objs.len() as u64) as usize].0.clone();
            match g.below(4) {
                0 => {
                    o.pop();
                }
                1 => o.push(g.below(3) as u32),
                2 => {
                    if let Some(l) = o.last_mut() {
                        *l = l.wrapping_add(1);
                    }
                }
                _ => {
                    let n = o.len().saturating_sub(1);
                    o.truncate(g.below(n as u64 + 1) as usize);
                    if o.len() < 2 {
                        o = vec![1, 3];
                    }
                }
            }
            o
        }
        3 => {
            let mut o = root.to_vec();
            o.extend((0..g.below(5)).map(|_| g.below(12) as u32));
            o
        }
        4 => vec![*g.pick(&[0, 1, 2]), g.below(40) as u32],
        5 => vec![2, u32::MAX, g.next() as u32],
        6 => vec![1, 3, 6, 1, 2, 1, 1, g.below(9) as u32],
        _ => {
            let mut o = vec![g.below(3) as u32, g.below(40) as u32];
            o.extend((0..g.below(12)).map(|_| if g.chance(1, 4) { g.next() as u32 } else { g.below(200) as u32 }));
            o
        }
    }
}

fn paquet(g: &mut Rng, objs: &[(Vec<u32>, Value)], root: &[u32], comm: &[u8]) -> Vec<u8> {
    let version = *g.pick(&[0, 1, 1, 0, 2, 3, -1, 1 << 40]);
    let community: Vec<u8> = if g.chance(5, 6) { comm.to_vec() } else { gen::chaine(g, 6).into_bytes() };
    let pdu = *g.pick(&[GET, GETNEXT, GETBULK, SET, RESPONSE, 0xa4, 0xa6, 0xa7, 0x30, GET, GETNEXT, GETBULK]);
    let id = match g.below(3) {
        0 => g.next() as i64,
        1 => g.range_i(-200, 200),
        _ => g.below(1 << 31) as i64,
    };
    let a = match g.below(4) {
        0 => g.next() as i64,
        1 => g.range_i(-3, 5),
        _ => 0,
    };
    let b = match g.below(4) {
        0 => g.next() as i64,
        1 => g.range_i(-3, 80),
        _ => g.range_i(0, 12),
    };
    let n = match g.below(10) {
        0 => g.below(140),
        1 => 0,
        _ => g.below(5) + 1,
    };
    let oids: Vec<Vec<u32>> = (0..n).map(|_| oid_au_hasard(g, objs, root)).collect();
    let mut p = encode_request(version, &community, pdu, id, a, b, &oids);
    match g.below(12) {
        0 if !p.is_empty() => {
            let n = p.len() as u64;
            let n = g.below(n) as usize;
            p.truncate(n);
        }
        1 if !p.is_empty() => {
            let n = p.len() as u64;
            let i = g.below(n) as usize;
            p[i] = g.next() as u8;
        }
        2 => {
            let i = g.below(p.len() as u64 + 1) as usize;
            let k = g.below(4) as usize + 1;
            let ins = g.bytes(k);
            p.splice(i..i, ins);
        }
        3 => p.push(0),
        4 => {
            let k = g.below(64) as usize;
            p = g.bytes(k);
            if g.chance(1, 2) && !p.is_empty() {
                p[0] = 0x30;
            }
        }
        _ => {}
    }
    p
}

pub fn snmp<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x5_4E4F);
    for _ in 0..6000 {
        let s = oid_texte(&mut g);
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        match parse_oid(&s) {
            Ok(v) => {
                o.t(1);
                w_oid(&mut o, &v);
            }
            Err(e) => {
                o.t(0).x(format!("{e:#}").as_bytes());
            }
        }
        c.case("st_snmp_oid", &i, &o);
    }
    for _ in 0..4000 {
        let cfg = SnmpConfig {
            listen: (*g.pick(&["127.0.0.1:1161", "0.0.0.0:161", "[::1]:1161", "localhost:161", "1.2.3.4", "", "[::]:0"])).to_string(),
            community_file: g.chance(1, 2).then(|| "secrets/snmp".into()),
            community_env: g.chance(1, 3).then(|| "SNMP_COMMUNITY".into()),
            root_oid: oid_texte(&mut g),
            max_rate: *g.pick(&[0, 1, 50, 1000, 1001, u32::MAX]),
        };
        let mut i = W::new();
        i.x(cfg.listen.as_bytes()).b(cfg.community_file.is_some()).b(cfg.community_env.is_some()).x(cfg.root_oid.as_bytes()).t(cfg.max_rate);
        let mut o = W::new();
        match cfg.validate() {
            Ok(()) => o.t(1),
            Err(e) => o.t(0).x(format!("{e:#}").as_bytes()),
        };
        c.case("st_snmp_validate", &i, &o);
    }
    // Décodage de réponses (essais) sur des paquets construits et altérés.
    for _ in 0..4000 {
        let mut vbs: Vec<(Vec<u32>, Value)> = Vec::new();
        for _ in 0..g.below(5) {
            let o = oid_au_hasard(&mut g, &[], &[1, 3, 6, 1, 4, 1, 8072]);
            let v = match g.below(10) {
                0 => Value::Int(g.next() as i64),
                1 => Value::Str(gen::chaine(&mut g, 8).into_bytes()),
                2 => Value::Null,
                3 => Value::Oid(oid_au_hasard(&mut g, &[], &[1, 3])),
                4 => Value::Counter32(g.next() as u32),
                5 => Value::Gauge32(g.next() as u32),
                6 => Value::TimeTicks(g.next() as u32),
                7 => Value::NoSuchObject,
                8 => Value::NoSuchInstance,
                _ => Value::EndOfMibView,
            };
            vbs.push((o, v));
        }
        let mut b = Vec::new();
        for (o, v) in &vbs {
            let mut x = vec![0x06];
            let ob = encode_value(&Value::Oid(o.clone()));
            x = [x, ob[1..].to_vec()].concat();
            x.extend(encode_value(v));
            b.push(0x30);
            b.extend(len(x.len()));
            b.extend(x);
        }
        let mut pdu = encode_value(&Value::Int(g.next() as i64));
        pdu.extend(encode_value(&Value::Int(g.range_i(-1, 6))));
        pdu.extend(encode_value(&Value::Int(g.range_i(-1, 6))));
        pdu.push(0x30);
        pdu.extend(len(b.len()));
        pdu.extend(b);
        let mut m = encode_value(&Value::Int(1));
        m.extend(encode_value(&Value::Str(b"public".to_vec())));
        m.push(if g.chance(5, 6) { RESPONSE } else { GET });
        m.extend(len(pdu.len()));
        m.extend(pdu);
        let mut p = vec![0x30];
        p.extend(len(m.len()));
        p.extend(m);
        if g.chance(1, 3) && !p.is_empty() {
            let i = g.below(p.len() as u64) as usize;
            if g.chance(1, 2) {
                p[i] = g.next() as u8;
            } else {
                p.truncate(i);
            }
        }
        let mut i = W::new();
        i.x(&p);
        let mut o = W::new();
        match decode_response(&p) {
            Some((s, ix, v)) => {
                o.t(1).t(s).t(ix);
                w_vbs(&mut o, &v);
            }
            None => {
                o.t(0);
            }
        }
        c.case("st_snmp_decresp", &i, &o);
    }
    // Objets et réponses.
    for k in 0..6000 {
        let root = if g.chance(3, 4) {
            parse_oid(DEFAULT_ROOT).unwrap()
        } else {
            let mut r = vec![1, 3, 6, 1, 4, 1];
            r.extend((0..g.below(4)).map(|_| g.next() as u32));
            r
        };
        let mut st = monitor::State::default();
        if g.chance(7, 8) {
            st.host = Some(hote(&mut g));
        }
        st.pipes = chaines(&mut g);
        let h = st.host.clone().unwrap_or_default();
        st.alerts = alertes(&mut g, &h, &st.pipes);
        let version = *g.pick(&["0.9.1", "1.0.0-rc.1", "é—«x»", ""]);
        let edition = *g.pick(&["station", "master"]);
        let ticks = g.next() as u32;
        let objs = objects(&root, &st, version, edition, ticks);
        let comm: Vec<u8> = gen::chaine(&mut g, 8).into_bytes();
        let mut base = W::new();
        w_oid(&mut base, &root);
        base.b(st.host.is_some());
        if let Some(h) = &st.host {
            w_host(&mut base, h);
        }
        w_pipes(&mut base, &st.pipes);
        w_alerts(&mut base, &st.alerts);
        base.x(version.as_bytes()).x(edition.as_bytes()).t(ticks);
        if k % 4 == 0 {
            let mut o = W::new();
            w_vbs(&mut o, &objs);
            c.case("st_snmp_objects", &base, &o);
        }
        for _ in 0..3 {
            let p = paquet(&mut g, &objs, &root, &comm);
            let mut i = base.clone();
            i.x(&p);
            let mut o = W::new();
            match decode_request(&p) {
                None => {
                    o.t(0);
                }
                Some(r) => {
                    o.t(1).t(r.version).x(&r.community).t(r.pdu).t(r.request_id).t(r.a).t(r.b).t(r.oids.len());
                    for x in &r.oids {
                        w_oid(&mut o, x);
                    }
                    match answer(&r, &objs) {
                        Some(a) => o.x(&a),
                        None => o.none(),
                    };
                }
            }
            c.case("st_snmp_answer", &i, &o);
        }
    }
}

fn len(n: usize) -> Vec<u8> {
    // Longueur BER (même règle que `push_len`).
    if n < 0x80 {
        vec![n as u8]
    } else {
        let b = n.to_be_bytes();
        let i = b.iter().position(|&x| x != 0).unwrap_or(b.len() - 1);
        let mut v = vec![0x80 | (b.len() - i) as u8];
        v.extend_from_slice(&b[i..]);
        v
    }
}

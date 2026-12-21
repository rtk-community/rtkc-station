//! Config::validate (éditions Station et Master) sur des station.toml presque valides (chaînes
//! de secours, contrôle de position, complément, sorties de toutes sortes, ports, marqueurs,
//! antennes ADVNULLANTENNA), puis sections [backup], [notify], [snmp] et [[hub]] (historique de clés) ;
//! `SocketAddr::from_str`, `backup::check_remote`, `update::public_key_valid`, `{:?}` d'une chaîne.

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;

use station_core::config::Config;
use station_core::Edition;

const IDS: [&str; 6] = ["base", "b2", "x-y", "z_1", "base", "é"];

fn sortie(g: &mut Rng) -> String {
    let secret = |g: &mut Rng| if g.chance(4, 5) { "password_file = \"secrets/pw\"\n" } else { "" }.to_string();
    match g.below(6) {
        0 => format!(
            "[[pipeline.output]]\nkind = \"ntrip\"\nhost = \"caster.example\"\nmountpoint = \"{}\"\nversion = {}\nantenna = \"{}\"\n{}",
            g.pick(&["MP1", "", "a/b", "M P"]),
            g.pick(&[1, 2, 2, 3]),
            g.pick(&["declared", "null"]),
            secret(g)
        ),
        1 => format!(
            "[[pipeline.output]]\nkind = \"ntrip_caster\"\nlisten = \"{}\"\nmountpoint = \"{}\"\n{}{}",
            g.pick(&["0.0.0.0:2101", "127.0.0.1:2102", "[::1]:2103", "[::]:2101", "1.2.3.4:99999", "01.2.3.4:5", "localhost:5", "[fe80::1%2]:7", "0.0.0.0:8080"]),
            g.pick(&["LOCAL", "", "a b"]),
            if g.chance(1, 2) { "user = \"u\"\n" } else { "" },
            secret(g)
        ),
        2 => format!("[[pipeline.output]]\nkind = \"serial\"\ndevice = \"{}\"\n", g.pick(&["/dev/ttyUSB1", "", "/dev/ttyACM0"])),
        3 => format!("[[pipeline.output]]\nkind = \"tcp_server\"\nlisten = \"{}\"\n", g.pick(&["0.0.0.0:2101", "0.0.0.0:5000", "x:5001"])),
        4 => "[[pipeline.output]]\nkind = \"file\"\ndir = \"rtcm\"\n".to_string(),
        _ => format!(
            "[[pipeline.output]]\nkind = \"rinex\"\ndir = \"rinex\"\nversion = \"{}\"\ninterval_s = {}\n{}{}",
            g.pick(&["3.04", "3.05", "4.02", "2.11"]),
            g.pick(&["1.0", "0.0", "3600.0", "3600.5", "-1.0", "nan", "inf"]),
            if g.chance(1, 2) { format!("marker = \"{}\"\n", g.pick(&["MABA00FRA", "ABC", "ABCDEFGHIJ", "AB-D", "ÉCOLE"])) } else { String::new() },
            if g.chance(1, 3) { format!("push = \"{}\"\n", g.pick(&["s3:seau/rinex", "-x:y", "nom:-c", "a,b:c", ":x", "mon dépôt:x", "é:x"])) } else { String::new() }
        ),
    }
}

fn entree(g: &mut Rng, ids: &[String]) -> String {
    match g.below(5) {
        0 => format!("[[pipeline.input]]\nkind = \"serial\"\ndevice = \"{}\"\n", g.pick(&["/dev/ttyACM0", "/dev/ttyUSB1"])),
        1 => format!("[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5015\"\nrole = \"{}\"\n", g.pick(&["receiver", "ephemeris"])),
        2 => format!("[[pipeline.input]]\nkind = \"chain\"\nid = \"{}\"\n", g.pick(ids)),
        3 => "[[pipeline.input]]\nkind = \"ntrip\"\nhost = \"h\"\nmountpoint = \"m\"\nrole = \"ephemeris\"\n".into(),
        _ => "[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5016\"\n".into(),
    }
}

pub fn document(g: &mut Rng) -> String {
    let n = g.range_i(0, 3) as usize;
    let ids: Vec<String> = (0..n).map(|_| (*g.pick(&IDS)).to_string()).collect();
    let mut t = String::new();
    if g.chance(1, 3) {
        t.push_str(&format!("mode = \"{}\"\n", g.pick(&["simple", "pro"])));
    }
    if g.chance(1, 10) {
        t.push_str(&format!("version = {}\n", g.pick(&[1, 2, 0])));
    }
    if g.chance(1, 6) {
        let k = match g.below(4) {
            0 => format!("ed25519:{}=", "A".repeat(43)),
            1 => format!("ed25519:{}B=", "A".repeat(42)),
            2 => format!("ed25519:{}==", "A".repeat(42)),
            _ => "ed25519:xyz".to_string(),
        };
        t.push_str(&format!("[station]\nupdate_signing_key = \"{k}\"\n"));
    }
    if g.chance(1, 4) {
        t.push_str(&format!("[api]\nlisten = \"{}\"\n{}", g.pick(&["0.0.0.0:8080", "0.0.0.0:2101"]), if g.chance(1, 2) { format!("user = \"{}\"\n", g.pick(&["admin", "", "a:b"])) } else { String::new() }));
    }
    for id in &ids {
        t.push_str(&format!("[[pipeline]]\nid = \"{id}\"\n"));
        for _ in 0..g.below(4) {
            t.push_str(&entree(g, &ids));
        }
        if g.chance(2, 3) {
            t.push_str("[pipeline.station]\n");
            match g.below(5) {
                0 => t.push_str("llh = [45.0, 3.0, 400.0]\n"),
                1 => t.push_str(&format!("llh = [{}, {}, {}]\n", g.pick(&["91.0", "-90.0", "nan"]), g.pick(&["181.0", "3.0"]), g.pick(&["9000.5", "-501.0", "100.25", "inf"]))),
                2 => t.push_str(&format!("ecef = [{}, 189856.0, 4779066.0]\n", g.pick(&["4201575.0", "0.0", "nan"]))),
                3 => t.push_str("ecef = [4201575.0, 189856.0, 4779066.0]\nllh = [45.0, 3.0, 400.0]\n"),
                _ => {}
            }
            if g.chance(1, 3) {
                t.push_str(&format!("station_id = {}\n", g.pick(&[1, 4095, 4096])));
            }
            if g.chance(1, 3) {
                t.push_str(&format!("antenna_height_m = {}\n", g.pick(&["1.5", "6.5535", "6.6", "-0.1", "nan"])));
            }
            if g.chance(1, 2) {
                t.push_str(&format!("antenna_pco_l1_neu_mm = [{}, 0.0, 60.0]\n", g.pick(&["1.0", "301.0", "nan"])));
            }
            if g.chance(1, 2) {
                t.push_str(&format!("antenna_group = \"{}\"\n", g.pick(&["toit", "mât"])));
            }
        }
        for _ in 0..g.below(4) {
            t.push_str(&sortie(g));
        }
        if g.chance(1, 4) && !ids.is_empty() {
            let m = g.below(3) as usize;
            let from: Vec<String> = (0..m).map(|_| format!("\"{}\"", g.pick(&ids))).collect();
            t.push_str(&format!("[pipeline.complete]\nfrom = [{}]\n", from.join(", ")));
        }
        if g.chance(1, 4) && !ids.is_empty() {
            t.push_str(&format!("[pipeline.monitor]\nreference = \"{}\"\n", g.pick(&ids)));
        }
    }
    t
}

fn bech32(hrp: &str, data: &[u8]) -> String {
    const CS: &[u8] = b"qpzry9x8gf2tvdw0s3jn54khce6mua7l";
    let mut fes = Vec::new();
    let (mut acc, mut bits) = (0u32, 0u32);
    for &b in data {
        acc = (acc << 8) | u32::from(b);
        bits += 8;
        while bits >= 5 {
            bits -= 5;
            fes.push(((acc >> bits) & 31) as u8);
        }
    }
    if bits > 0 {
        fes.push(((acc << (5 - bits)) & 31) as u8);
    }
    let polymod = |v: &[u8]| {
        let gen = [0x3b6a57b2u32, 0x26508e6d, 0x1ea119fa, 0x3d4233dd, 0x2a1462b3];
        let mut chk = 1u32;
        for &x in v {
            let b = chk >> 25;
            chk = ((chk & 0x1ffffff) << 5) ^ u32::from(x);
            for (i, g) in gen.iter().enumerate() {
                if (b >> i) & 1 == 1 {
                    chk ^= g;
                }
            }
        }
        chk
    };
    let mut v: Vec<u8> = hrp.bytes().map(|c| c >> 5).collect();
    v.push(0);
    v.extend(hrp.bytes().map(|c| c & 31));
    v.extend(&fes);
    v.extend([0u8; 6]);
    let m = polymod(&v) ^ 1;
    let mut s = format!("{hrp}1");
    for x in &fes {
        s.push(CS[*x as usize] as char);
    }
    for i in 0..6 {
        s.push(CS[((m >> (5 * (5 - i))) & 31) as usize] as char);
    }
    s
}

fn recipient(g: &mut Rng) -> String {
    match g.below(8) {
        0 => bech32("age", &g.bytes(31)),
        1 => bech32("agf", &g.bytes(32)),
        2 => {
            let mut r = bech32("age", &g.bytes(32));
            let k = 4 + g.below(r.len() as u64 - 4) as usize;
            r.replace_range(k..k + 1, "q");
            r
        }
        3 => bech32("age", &g.bytes(32)).to_uppercase(),
        4 => (*g.pick(&["", "age1", "pas une clé", "AGE1QQ", "age1é"])).to_string(),
        5 => format!(" {} ", bech32("age", &g.bytes(32))),
        _ => bech32("age", &g.bytes(32)),
    }
}

/// Sections [backup], [notify], [snmp] tirées (valides ou non).
fn sections(g: &mut Rng) -> String {
    let mut t = String::new();
    if g.chance(1, 2) {
        t.push_str("[backup]\n");
        if g.chance(3, 4) {
            t.push_str(&format!("dir = \"{}\"\n", g.pick(&["sauvegardes", "/srv/b"])));
        }
        if g.chance(1, 3) {
            t.push_str(&format!("remote = \"{}\"\n", g.pick(&["depot:chemin", "depot", "-x:y", "a,b:c", "d:-e", ":x", "n a.m-e_:p"])));
        }
        let n = g.below(3);
        let r: Vec<String> = (0..n).map(|_| format!("{:?}", recipient(g))).collect();
        t.push_str(&format!("recipients = [{}]\n", r.join(", ")));
        if g.chance(1, 3) {
            t.push_str(&format!("every_h = {}\n", g.pick(&[0, 1, 24, 168, 169])));
        }
        if g.chance(1, 3) {
            t.push_str(&format!("keep = {}\n", g.pick(&[0, 1, 30, 365, 366])));
        }
    }
    if g.chance(1, 2) {
        t.push_str("[notify]\n");
        let o = |g: &mut Rng, k: &str, v: &[&str], t: &mut String| {
            if g.chance(1, 2) {
                t.push_str(&format!("{k} = \"{}\"\n", g.pick(v)));
            }
        };
        o(g, "ntfy", &["https://ntfy.sh/ma-station", "https://ntfy.sh", "ftp://x", "https://u@ntfy.sh/a", "http://n.local/a/b"], &mut t);
        o(g, "webhook", &["https://example.org/hook", "http://10.0.0.2/x", "x", "https://a b/c"], &mut t);
        o(g, "telegram_chat_id", &["-12345", "12a", "-", "", "42"], &mut t);
        o(g, "telegram_token_file", &["secrets/tg"], &mut t);
        o(g, "email_to", &["a@b.fr", "a@b.fr, c@d.org", "pas-une-adresse", "a@.fr", "a@b.fr,c@d.fr,e@f.fr,g@h.fr", "@b.fr", "a@bfr"], &mut t);
        o(g, "email_smtp", &["smtps://smtp.example.org:465", "smtp://127.0.0.1:25", "smtp://localhost", "http://x", "smtp://u@h", "smtp://h:0", "smtp://h:+25", "smtp://[::1]", "smtps://h/"], &mut t);
        o(g, "email_user", &["moi@example.org", "moi"], &mut t);
        o(g, "email_password_file", &["secrets/smtp"], &mut t);
        o(g, "email_from", &["station@example.org", "x"], &mut t);
        o(g, "min_level", &["info", "warning", "critical", "debug"], &mut t);
        if g.chance(1, 3) {
            t.push_str(&format!("quiet_s = {}\n", g.pick(&[0, 300, 86400, 86401])));
        }
    }
    if g.chance(1, 2) {
        t.push_str("[snmp]\n");
        if g.chance(4, 5) {
            t.push_str(&format!("listen = \"{}\"\n", g.pick(&["0.0.0.0:161", "[::1]:1161", "localhost:161", "1.2.3.4", "127.0.0.1:1610"])));
        }
        if g.chance(3, 4) {
            t.push_str(&format!("{} = \"x\"\n", g.pick(&["community_file", "community_env"])));
        }
        if g.chance(1, 6) {
            t.push_str("community_env = \"SNMP\"\n");
        }
        if g.chance(4, 5) {
            t.push_str(&format!("root_oid = \"{}\"\n", g.pick(&["1.3.6.1.4.1.99999", ".1.3.6.1.4.1.5", "1.3.6.1.4", "2.999.1.2.3.4", "1.40.1", "1.3.6.1.4.1.+5", " 1.3.6.1.4.1.7 ", "1.3.6.1.4.1.4294967296", "1.3..6", "x"])));
        }
        if g.chance(1, 3) {
            t.push_str(&format!("max_rate = {}\n", g.pick(&[0, 1, 1000, 1001])));
        }
    }
    t
}

pub fn valid<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0x7A11D);
    let mut n_ok = 0;
    let mut n = 0;
    for k in 0..40000 {
        let mut t = if k < 30 { crate::m_toml::fixtures().get(k).cloned().unwrap_or_default() } else { document(&mut g) };
        if k >= 30 && g.chance(1, 3) {
            t.push_str(&sections(&mut g));
        }
        let Ok(cfg) = Config::parse(&t) else { continue };
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        for e in [Edition::Station, Edition::Master] {
            match cfg.validate(e) {
                Ok(()) => {
                    n_ok += 1;
                    o.t("OK");
                }
                Err(err) => {
                    o.t("E").x(crate::m_keyrot::json_class(&err).as_bytes());
                }
            }
        }
        n += 1;
        c.case("st_config_validate", &i, &o);
    }
    // Sections [backup], [notify], [snmp] sur une base valide.
    for _ in 0..8000 {
        let t = format!("[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5015\"\n{}", sections(&mut g));
        let Ok(cfg) = Config::parse(&t) else { continue };
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        for e in [Edition::Station, Edition::Master] {
            match cfg.validate(e) {
                Ok(()) => {
                    n_ok += 1;
                    o.t("OK");
                }
                Err(err) => {
                    o.t("E").x(crate::m_keyrot::json_class(&err).as_bytes());
                }
            }
        }
        n += 1;
        c.case("st_config_validate", &i, &o);
    }
    // Sections [[hub]] (historique de clés signé, adresse, AC, chaîne, jeton).
    for _ in 0..8000 {
        let extra = if g.chance(1, 3) { "[[pipeline]]\nid = \"a\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5016\"\n" } else { "" };
        let t = format!(
            "[[pipeline]]\nid = \"base\"\n[[pipeline.input]]\nkind = \"tcp\"\naddress = \"127.0.0.1:5015\"\n{extra}{}{}",
            crate::m_keyrot::hub_sections(&mut g),
            if g.chance(1, 4) { sections(&mut g) } else { String::new() }
        );
        let Ok(cfg) = Config::parse(&t) else { continue };
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        for e in [Edition::Station, Edition::Master] {
            match cfg.validate(e) {
                Ok(()) => {
                    n_ok += 1;
                    o.t("OK");
                }
                Err(err) => {
                    o.t("E").x(crate::m_keyrot::json_class(&err).as_bytes());
                }
            }
        }
        n += 1;
        c.case("st_config_validate", &i, &o);
    }
    eprintln!("validate : {n_ok} validations réussies sur {} ({n} configurations)", 2 * n);
    // SocketAddr
    let addrs = [
        "0.0.0.0:2101", "127.0.0.1:0", "255.255.255.255:65535", "256.0.0.1:1", "1.2.3:4", "1.2.3.4", "1.2.3.4:", "1.2.3.4:65536",
        "01.2.3.4:5", "1.2.3.4:05", "[::1]:80", "[::]:0", "[1:2:3:4:5:6:7:8]:1", "[1:2:3:4:5:6:7:8:9]:1", "[1::2::3]:1",
        "[::ffff:1.2.3.4]:5", "[1:2:3:4:5:6:1.2.3.4]:5", "[1:2:3:4:5:6:7:1.2.3.4]:5", "[fe80::1%2]:7", "[fe80::1%]:7",
        "[fe80::1%4294967296]:7", "[::1]", "::1:80", "[12345::]:1", "[AbCd::eF]:1", "localhost:80", " 1.2.3.4:5", "1.2.3.4:5 ",
        "[::1.2.3.4]:1", "[1::]:1", "[::1::]:1", "1.2.3.4:+5", "[0:0:0:0:0:0:0:0]:1", "[00000::]:1",
    ];
    for a in addrs {
        let mut i = W::new();
        i.x(a.as_bytes());
        let mut o = W::new();
        o.b(a.parse::<std::net::SocketAddr>().is_ok());
        c.case("st_socket_addr", &i, &o);
    }
    for _ in 0..6000 {
        let a = match g.below(3) {
            0 => format!("{}.{}.{}.{}:{}", g.below(300), g.below(300), g.below(300), g.below(300), g.below(70000)),
            1 => {
                let n = g.range_i(0, 9);
                let parts: Vec<String> = (0..n).map(|_| if g.chance(1, 6) { String::new() } else { format!("{:x}", g.below(0x1ffff)) }).collect();
                format!("[{}]:{}", parts.join(":"), g.below(70000))
            }
            _ => gen::chaine(&mut g, 10),
        };
        let mut i = W::new();
        i.x(a.as_bytes());
        let mut o = W::new();
        o.b(a.parse::<std::net::SocketAddr>().is_ok());
        c.case("st_socket_addr", &i, &o);
    }
    for _ in 0..3000 {
        let r = match g.below(3) {
            0 => format!("{}:{}", gen::chaine(&mut g, 4), gen::chaine(&mut g, 4)),
            1 => (*g.pick(&["s3:seau", "-a:b", "a:-b", "a,b:c", "a:b\nc", ":x", "x", "mon dépôt:x", "a.b_c-d e:/x", "a:"])).to_string(),
            _ => gen::chaine(&mut g, 8),
        };
        let mut i = W::new();
        i.x(r.as_bytes());
        let mut o = W::new();
        o.b(station_core::backup::check_remote(&r).is_ok());
        c.case("st_check_remote", &i, &o);
    }
    for _ in 0..3000 {
        let mut key = String::from("ed25519:");
        const B64: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        let l = *g.pick(&[42usize, 43, 44, 43, 43]);
        for _ in 0..l {
            key.push(B64[g.below(64) as usize] as char);
        }
        match g.below(4) {
            0 => key.push('='),
            1 => key.push_str("=="),
            2 => {}
            _ => key = key.replace('A', "-"),
        }
        let mut i = W::new();
        i.x(key.as_bytes());
        let mut o = W::new();
        o.b(station_core::update::public_key_valid(&key));
        c.case("st_public_key_valid", &i, &o);
    }
    for _ in 0..4000 {
        let s = match g.below(3) {
            0 => gen::chaine(&mut g, 10),
            1 => format!("a\u{301}b\u{300}\u{200d}{}\u{e000}\u{10ffff}\u{378}\0", gen::chaine(&mut g, 3)),
            _ => (0..g.range_i(1, 6)).map(|_| char::from_u32(g.below(0x110000) as u32).unwrap_or('x')).collect(),
        };
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        o.x(format!("{s:?}").as_bytes());
        c.case("st_debug_str", &i, &o);
    }
}

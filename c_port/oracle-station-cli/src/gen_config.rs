//! Générateur de station.toml valides, repris d'oracle-station/src/m_config.rs (`document`), avec
//! des chaînes et des flottants plus variés pour les formes d'écriture de toml_writer.
#![allow(dead_code)]

use crate::tok::Rng;

fn valide() -> bool {
    true
}

fn s(g: &mut Rng) -> String {
    let v: &str = g.pick(&[
        "base", "/dev/ttyACM0", "127.0.0.1:5015", "caster.example", "MP1", "é", "secrets/pw", "0.0.0.0:2101", "3.04",
        "4.02", "MABA00FRA", "dépôt:chemin", "", "a'b", "a\"b", "a\\b", "deux\nlignes", "tab\tici", "x'''y", "q\"\"\"r",
        "mêlé 'et' \"tout\"", "fin\r", "\u{7f}", "\u{1}", "日本", " espaces ", "a.b-c_d", "''", "\\\n", "l1\nl2 \"q\"",
        "a'\nb", "x\"\"y\n",
    ]);
    // valeur TOML : chaîne basique échappée
    let mut t = String::from("\"");
    for c in v.chars() {
        match c {
            '"' => t.push_str("\\\""),
            '\\' => t.push_str("\\\\"),
            '\n' => t.push_str("\\n"),
            '\r' => t.push_str("\\r"),
            '\t' => t.push_str("\\t"),
            c if (c as u32) < 0x20 || c as u32 == 0x7f => t.push_str(&format!("\\u{:04X}", c as u32)),
            c => t.push(c),
        }
    }
    t.push('"');
    t
}

fn u(g: &mut Rng) -> String {
    if valide() {
        return format!("{}", *g.pick(&[0u64, 1, 2, 10, 255, 2101, 4095]));
    }
    match g.below(12) {
        0 => "-1".into(),
        1 => "65536".into(),
        2 => "4294967296".into(),
        3 => "18446744073709551615".into(),
        4 => "18446744073709551616".into(),
        5 => "1.5".into(),
        6 => "\"5\"".into(),
        7 => "0x10".into(),
        8 => "255".into(),
        9 => "256".into(),
        _ => format!("{}", g.below(5000)),
    }
}

fn b(g: &mut Rng) -> String {
    if valide() {
        return (*g.pick(&["true", "false"])).to_string();
    }
    (*g.pick(&["true", "false", "true", "false", "1", "\"true\""])).to_string()
}

fn f(g: &mut Rng) -> String {
    match if valide() { 5 + g.below(3) } else { g.below(8) } {
        6 => (*g.pick(&["0.0", "-0.0", "1e300", "1e-300", "123456789012345680000.0", "0.1", "-2.5", "5e-324", "1.7976931348623157e308", "inf", "-inf", "nan", "-nan"])).into(),
        0 => "inf".into(),
        1 => "nan".into(),
        2 => "340282366920938463463374607431768211455".into(),
        3 => "-9223372036854775808".into(),
        4 => "\"1.0\"".into(),
        _ => format!("{}", g.f64_in(1000.0)),
    }
}

fn f3(g: &mut Rng) -> String {
    match if valide() { 2 + g.below(4) } else { g.below(6) } {
        0 => format!("[{}, {}]", f(g), f(g)),
        1 => format!("[{}, {}, {}, {}]", f(g), f(g), f(g), f(g)),
        2 => "[4201575.0, 189856.0, 4779066.0]".into(),
        _ => format!("[{}, {}, {}]", f(g), f(g), f(g)),
    }
}

fn u16v(g: &mut Rng) -> String {
    let n = g.below(5);
    format!("[{}]", (0..n).map(|_| u(g)).collect::<Vec<_>>().join(", "))
}

/// Champs d'une table : (nom, valeur) tirés parmi ceux connus, plus un inconnu parfois.
fn champs(g: &mut Rng, known: &[(&str, fn(&mut Rng) -> String)], obligatoires: &[&str]) -> String {
    let mut t = String::new();
    for (k, gen) in known {
        if obligatoires.contains(k) && (valide() || !g.chance(1, 25)) || g.chance(1, 2) {
            t.push_str(&format!("{k} = {}\n", gen(g)));
        }
    }
    if !valide() && g.chance(1, 20) {
        t.push_str("inconnu = 1\n");
    }
    t
}

fn kind_in(g: &mut Rng) -> &'static str {
    if valide() {
        return g.pick(&["serial", "tcp", "file", "ntrip", "chain"]);
    }
    g.pick(&["serial", "tcp", "file", "ntrip", "chain", "x"])
}
fn kind_out(g: &mut Rng) -> &'static str {
    if valide() {
        return g.pick(&["ntrip", "ntrip_caster", "serial", "tcp_server", "file", "rinex"]);
    }
    g.pick(&["ntrip", "ntrip_caster", "serial", "tcp_server", "file", "rinex", "y"])
}
fn role(g: &mut Rng) -> String {
    if valide() {
        return (*g.pick(&["\"receiver\"", "\"ephemeris\""])).to_string();
    }
    (*g.pick(&["\"receiver\"", "\"ephemeris\"", "\"other\""])).to_string()
}
fn antp(g: &mut Rng) -> String {
    if valide() {
        return (*g.pick(&["\"declared\"", "\"null\""])).to_string();
    }
    (*g.pick(&["\"declared\"", "\"null\"", "\"Null\""])).to_string()
}
fn period(g: &mut Rng) -> String {
    if valide() {
        return (*g.pick(&["\"hourly\"", "\"daily\""])).to_string();
    }
    (*g.pick(&["\"hourly\"", "\"daily\"", "\"weekly\""])).to_string()
}

fn entree(g: &mut Rng) -> String {
    let k = kind_in(g);
    let mut t = format!("[[pipeline.input]]\nkind = \"{k}\"\n");
    let f: String = match k {
        "serial" => champs(g, &[("device", s), ("baud", u), ("role", role)], &["device"]),
        "tcp" => champs(g, &[("address", s), ("role", role)], &["address"]),
        "file" => champs(g, &[("path", s), ("realtime", b), ("repeat", b), ("role", role)], &["path"]),
        "ntrip" => champs(
            g,
            &[("host", s), ("port", u), ("mountpoint", s), ("user", s), ("password_file", s), ("password_env", s), ("tls", b), ("ca_file", s), ("role", role)],
            &["host", "mountpoint"],
        ),
        _ => champs(g, &[("id", s)], &["id"]),
    };
    t.push_str(&f);
    t
}

fn sortie(g: &mut Rng) -> String {
    let k = kind_out(g);
    let mut t = format!("[[pipeline.output]]\nkind = \"{k}\"\n");
    let f: String = match k {
        "ntrip" => champs(
            g,
            &[
                ("enabled", b), ("host", s), ("port", u), ("mountpoint", s), ("version", u), ("user", s), ("password_file", s),
                ("password_env", s), ("name", s), ("drop_types", u16v), ("keep_types", u16v), ("antenna", antp), ("tls", b), ("ca_file", s),
            ],
            &["host", "mountpoint"],
        ),
        "ntrip_caster" => champs(g, &[("enabled", b), ("listen", s), ("mountpoint", s), ("user", s), ("password_file", s), ("password_env", s), ("max_clients", u)], &["listen", "mountpoint"]),
        "serial" => champs(g, &[("enabled", b), ("device", s), ("baud", u)], &["device"]),
        "tcp_server" => champs(g, &[("enabled", b), ("listen", s), ("max_clients", u)], &["listen"]),
        "file" => champs(g, &[("enabled", b), ("dir", s), ("keep_days", u)], &["dir"]),
        _ => champs(
            g,
            &[("enabled", b), ("dir", s), ("version", s), ("period", period), ("interval_s", f), ("keep_days", u), ("gzip", b), ("hatanaka", b), ("marker", s), ("push", s)],
            &["dir"],
        ),
    };
    t.push_str(&f);
    t
}

fn chaine(g: &mut Rng) -> String {
    let mut t = String::from("[[pipeline]]\n");
    t.push_str(&champs(g, &[("id", s), ("enabled", b), ("failover_after_s", u)], &["id"]));
    for _ in 0..g.below(3) {
        t.push_str(&entree(g));
    }
    if g.chance(1, 2) {
        t.push_str("[pipeline.station]\n");
        t.push_str(&champs(
            g,
            &[
                ("station_id", u), ("ecef", f3), ("llh", f3), ("frame", s), ("origin", s), ("antenna_height_m", f), ("antenna", s), ("antenna_serial", s),
                ("receiver", s), ("firmware", s), ("receiver_serial", s), ("inject_every_s", u), ("glonass_biases", |g| (*g.pick(&["\"aligned\"", "\"x\""])).to_string()),
                ("antenna_pco_l1_neu_mm", f3), ("antenna_group", s),
            ],
            &[],
        ));
    }
    if g.chance(1, 3) {
        t.push_str("[pipeline.filter]\n");
        t.push_str(&champs(g, &[("drop_types", u16v), ("keep_types", u16v)], &[]));
    }
    for _ in 0..g.below(3) {
        t.push_str(&sortie(g));
    }
    if g.chance(1, 5) {
        t.push_str(&format!("[pipeline.complete]\nfrom = [{}]\n", s(g)));
    }
    if g.chance(1, 5) {
        t.push_str(&format!("[pipeline.monitor]\nreference = {}\n", s(g)));
    }
    t
}

fn hub(g: &mut Rng) -> String {
    let f = |g: &mut Rng| {
        champs(
            g,
            &[
                ("url", s), ("ca_file", s), ("token_file", s), ("pipeline", s), ("telemetry", b), ("events", b), ("reports", b), ("metadata", b), ("update", b),
                ("update_min_uptime_s", u), ("update_signing_key", s), ("update_key_history", s), ("receiver_updates", b), ("receiver_target", s),
                ("receiver_baud", u),
            ],
            &["url", "token_file"],
        )
    };
    match g.below(4) {
        0 => format!("[hub]\n{}", f(g)),
        1 => format!("[[hub]]\n{}[[hub]]\n{}", f(g), f(g)),
        2 => format!("hub = [{}, {}, {}]\n", s(g), s(g), s(g)),
        _ => format!("[[hub]]\n{}", f(g)),
    }
}

pub fn document(g: &mut Rng) -> String {
    let mut t = String::new();
    if g.chance(1, 3) {
        t.push_str(&format!("mode = {}\n", g.pick(&["\"simple\"", "\"pro\"", "\"Pro\""])));
    }
    if g.chance(1, 4) {
        t.push_str(&format!("version = {}\n", u(g)));
    }
    if g.chance(1, 20) {
        t.push_str(&format!("station = [{}, {}]\n", s(g), s(g)));
    }
    if g.chance(1, 12) {
        t.push_str(&format!("hub = [[{}, {}, {}]]\n", s(g), s(g), s(g)));
    }
    if g.chance(1, 2) {
        t.push_str("[station]\n");
        t.push_str(&champs(g, &[("name", s), ("tagline", s), ("auto_receivers", b), ("update_signing_key", s)], &[]));
    }
    if g.chance(1, 3) {
        t.push_str("[api]\n");
        t.push_str(&champs(g, &[("listen", s), ("user", s), ("password_file", s), ("admin_without_code", b), ("local_without_code", b)], &[]));
    }
    for _ in 0..g.below(4) {
        t.push_str(&chaine(g));
    }
    if g.chance(1, 3) {
        t.push_str(&hub(g));
    }
    if g.chance(1, 5) {
        t.push_str("[backup]\n");
        t.push_str(&champs(g, &[("dir", s), ("remote", s), ("recipients", |g| format!("[{}]", s(g))), ("every_h", u), ("keep", u)], &["recipients"]));
    }
    if g.chance(1, 5) {
        t.push_str("[notify]\n");
        t.push_str(&champs(
            g,
            &[
                ("ntfy", s), ("ntfy_token_file", s), ("webhook", s), ("webhook_token_file", s), ("telegram_chat_id", s), ("telegram_token_file", s),
                ("email_to", s), ("email_smtp", s), ("email_user", s), ("email_password_file", s), ("email_from", s), ("min_level", s), ("quiet_s", u),
                ("resolved", b),
            ],
            &[],
        ));
    }
    if g.chance(1, 5) {
        t.push_str("[snmp]\n");
        t.push_str(&champs(g, &[("listen", s), ("community_file", s), ("community_env", s), ("root_oid", s), ("max_rate", u)], &[]));
    }
    t
}


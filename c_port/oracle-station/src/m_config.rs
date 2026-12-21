//! config.rs : `Config::parse` (toml::from_str::<Config>) sur des station.toml tirés (toutes les
//! sections, champs manquants, inconnus, de mauvais type, hors domaine, formes positionnelles de
//! serde), les fichiers du dépôt et les essais du crate, altérés ou non ; sortie
//! `serde_json::to_string(&Config)`. Méthodes pures (labels, filtres, position ECEF, tagline).

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use std::io::Write;

use station_core::config::{Config, Input, Output};
use std::sync::atomic::{AtomicBool, Ordering};

/// Document « valide » : seulement des valeurs du bon type et dans le domaine.
static VALIDE: AtomicBool = AtomicBool::new(false);
fn valide() -> bool {
    VALIDE.load(Ordering::Relaxed)
}

fn s(g: &mut Rng) -> String {
    match if valide() { 3 + g.below(7) } else { g.below(10) } {
        0 => format!("\"{}\"", gen::chaine(g, 6).replace(['"', '\\', '\n', '\r'], "").chars().filter(|c| !c.is_control() || *c == '\t').collect::<String>()),
        1 => "42".into(),
        2 => "true".into(),
        3 => "\"\"".into(),
        _ => format!("\"{}\"", g.pick(&["base", "/dev/ttyACM0", "127.0.0.1:5015", "caster.example", "MP1", "é", "secrets/pw", "0.0.0.0:2101", "3.04", "4.02", "MABA00FRA", "dépôt:chemin"])),
    }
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
    match if valide() { 5 } else { g.below(8) } {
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
    let n = g.below(4);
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

fn document(g: &mut Rng) -> String {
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

fn sortie_config(o: &mut W, t: &str) -> Option<Config> {
    match Config::parse(t) {
        Ok(c) => {
            o.x(serde_json::to_string(&c).unwrap().as_bytes());
            Some(c)
        }
        Err(e) => {
            o.t("E").x(e.to_string().as_bytes());
            None
        }
    }
}

pub fn config<O: Write>(c: &mut Corpus<O>) {
    let mut g = Rng(0xC0F1);
    let fx = crate::m_toml::fixtures();
    let mut textes: Vec<String> = fx.clone();
    for k in 0..30000 {
        let t = if k % 6 == 0 && !fx.is_empty() {
            let base = &fx[(k / 6) % fx.len()];
            // altération légère : une ligne retirée ou dupliquée
            let mut lines: Vec<&str> = base.lines().collect();
            if !lines.is_empty() {
                let i = g.below(lines.len() as u64) as usize;
                if g.chance(1, 2) {
                    lines.remove(i);
                } else {
                    let l = lines[i];
                    lines.insert(i, l);
                }
            }
            lines.join("\n")
        } else {
            VALIDE.store(k % 2 == 1, Ordering::Relaxed);
            let d = document(&mut g);
            VALIDE.store(false, Ordering::Relaxed);
            d
        };
        textes.push(t);
    }
    let mut ok = 0;
    for t in &textes {
        let mut i = W::new();
        i.x(t.as_bytes());
        let mut o = W::new();
        if let Some(cfg) = sortie_config(&mut o, t) {
            ok += 1;
            // méthodes pures
            o.x(cfg.station.tagline().as_bytes());
            for p in &cfg.pipelines {
                for inp in &p.inputs {
                    o.x(inp.label().as_bytes()).b(inp.role() == station_core::config::InputRole::Ephemeris);
                }
                for out in &p.outputs {
                    let (name, ant) = out.name_and_antenna();
                    o.x(out.label().as_bytes()).t(out.kind()).b(out.enabled()).t(ant);
                    match name {
                        Some(n) => o.x(n.as_bytes()),
                        None => o.none(),
                    };
                }
                match &p.station {
                    Some(st) => {
                        match st.position_ecef() {
                            Some(e) => o.fc(e[0]).fc(e[1]).fc(e[2]),
                            None => o.none(),
                        };
                        o.b(st.declares_hardware());
                    }
                    None => {
                        o.none();
                    }
                }
                for t in [0u16, 1005, 1077, 1230, 65535] {
                    o.b(p.filter.passes(t));
                }
            }
            for d in cfg.file_output_dirs() {
                o.x(d.to_string_lossy().as_bytes());
            }
        }
        c.case("st_config_parse", &i, &o);
        let _ = (Input::Chain { id: String::new() }, ());
        let _ = std::mem::size_of::<Output>();
    }
    eprintln!("config : {ok} acceptées sur {}", textes.len());
}

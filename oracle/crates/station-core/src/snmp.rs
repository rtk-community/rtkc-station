//! Agent SNMP en lecture seule (v1 et v2c) : l'état de surveillance de la station pour les parcs
//! suivis par Zabbix, Nagios ou LibreNMS (audit concurrence, point 4 ; PolaRx et NetR9 en ont un).
//!
//! ```toml
//! [snmp]
//! listen = "0.0.0.0:1161"                 # 161 demande CAP_NET_BIND_SERVICE
//! community_file = "secrets/snmp-community"
//! ```
//!
//! Objets servis (racine `root_oid`, par défaut le bac à sable de Net-SNMP
//! `1.3.6.1.4.1.8072.9999.9999.1`, à remplacer par un numéro d'entreprise IANA) :
//!
//! - groupe `system` de MIB-2 : `sysDescr`, `sysObjectID`, `sysUpTime`, `sysName` (jamais de
//!   position : `sysLocation` reste vide) ;
//! - `R.1.n.0` : version, alertes actives, pire niveau (0 normal, 1 avertissement, 2 critique),
//!   processeur, température (0,1 °C), mémoire, disque (%), durée de marche (s), horloge
//!   synchronisée (1 oui, 2 non), nombre de chaînes ;
//! - `R.2.1.c.i` : une ligne par chaîne (nom, état de l'entrée, débit, satellites, âge de la
//!   dernière trame, latence, sorties en service et total, température et antenne du récepteur) ;
//! - `R.3.1.c.i` : une ligne par alerte active (clé, niveau, message, début en secondes Unix).
//!
//! Sécurité : aucune écriture (SET refusé), communauté lue dans un fichier de secret et comparée
//! en temps constant ; une requête à la mauvaise communauté ne reçoit rien (pas d'amplification
//! pour une adresse usurpée) ; requêtes bornées en nombre par seconde ; réponses tenues dans un
//! datagramme de 1 400 octets.

use crate::config::Secret;
use crate::monitor;
use crate::sync::Recover;
use anyhow::{bail, Context, Result};
use serde::{Deserialize, Serialize};
use std::path::{Path, PathBuf};

/// Bac à sable de Net-SNMP (NET-SNMP-MIB::netSnmpPlaypen), réservé aux MIB locales.
pub const DEFAULT_ROOT: &str = "1.3.6.1.4.1.8072.9999.9999.1";
/// Taille maximale d'une réponse (un datagramme sans fragmentation sur Ethernet ou WireGuard).
const MAX_RESPONSE: usize = 1400;
/// Répétitions et liaisons au plus dans une réponse GETBULK.
const MAX_BULK: usize = 60;

#[derive(Debug, Clone, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub struct SnmpConfig {
    /// Adresse d'écoute UDP.
    #[serde(default = "default_listen")]
    pub listen: String,
    /// Communauté : fichier (conseillé, 0600) ou variable d'environnement.
    #[serde(default)]
    pub community_file: Option<PathBuf>,
    #[serde(default)]
    pub community_env: Option<String>,
    /// Racine des objets de la station.
    #[serde(default = "default_root")]
    pub root_oid: String,
    /// Requêtes par seconde au plus, toutes sources confondues (au-delà : ignorées).
    #[serde(default = "default_rate")]
    pub max_rate: u32,
}

fn default_listen() -> String {
    "127.0.0.1:1161".into()
}
fn default_root() -> String {
    DEFAULT_ROOT.into()
}
fn default_rate() -> u32 {
    50
}

impl SnmpConfig {
    fn secret(&self) -> Secret {
        Secret {
            password_file: self.community_file.clone(),
            password_env: self.community_env.clone(),
        }
    }

    pub fn validate(&self) -> Result<()> {
        self.listen
            .parse::<std::net::SocketAddr>()
            .with_context(|| {
                format!("[snmp] listen : adresse UDP illisible « {} »", self.listen)
            })?;
        if !self.secret().is_set() {
            bail!("[snmp] : communauté requise (community_file ou community_env)");
        }
        if self.community_file.is_some() && self.community_env.is_some() {
            bail!("[snmp] : community_file ou community_env, pas les deux");
        }
        let root = parse_oid(&self.root_oid)
            .with_context(|| format!("[snmp] root_oid illisible « {} »", self.root_oid))?;
        if root.len() < 6 || root[..4] != [1, 3, 6, 1] {
            bail!("[snmp] root_oid : sous 1.3.6.1 (p. ex. 1.3.6.1.4.1.<numéro IANA>)");
        }
        if !(1..=1000).contains(&self.max_rate) {
            bail!("[snmp] max_rate : 1 à 1000 requêtes par seconde");
        }
        Ok(())
    }
}

pub fn parse_oid(s: &str) -> Result<Vec<u32>> {
    let v: Vec<u32> = s
        .trim()
        .trim_start_matches('.')
        .split('.')
        .map(|p| p.parse::<u32>())
        .collect::<Result<_, _>>()
        .context("OID : nombres séparés par des points")?;
    if v.len() < 2 || v[0] > 2 || (v[0] < 2 && v[1] >= 40) {
        bail!("OID invalide");
    }
    Ok(v)
}

// ---------------------------------------------------------------------------------------------
// BER (sous-ensemble de SNMP v1/v2c)

#[derive(Debug, Clone, PartialEq)]
pub enum Value {
    Int(i64),
    Str(Vec<u8>),
    Null,
    Oid(Vec<u32>),
    Counter32(u32),
    Gauge32(u32),
    TimeTicks(u32),
    NoSuchObject,
    NoSuchInstance,
    EndOfMibView,
}

fn push_len(out: &mut Vec<u8>, n: usize) {
    if n < 0x80 {
        out.push(n as u8);
    } else {
        let b = n.to_be_bytes();
        let i = b.iter().position(|&x| x != 0).unwrap_or(b.len() - 1);
        out.push(0x80 | (b.len() - i) as u8);
        out.extend_from_slice(&b[i..]);
    }
}

fn tlv(tag: u8, body: &[u8]) -> Vec<u8> {
    let mut o = Vec::with_capacity(body.len() + 4);
    o.push(tag);
    push_len(&mut o, body.len());
    o.extend_from_slice(body);
    o
}

fn int_body(v: i64) -> Vec<u8> {
    let b = v.to_be_bytes();
    let mut i = 0;
    while i < 7 && ((b[i] == 0 && b[i + 1] & 0x80 == 0) || (b[i] == 0xff && b[i + 1] & 0x80 != 0)) {
        i += 1;
    }
    b[i..].to_vec()
}

fn uint_body(v: u32) -> Vec<u8> {
    int_body(v as i64)
}

fn oid_body(o: &[u32]) -> Vec<u8> {
    let mut b = Vec::new();
    // Deux arcs u32 sont combinés dans le premier sous-identifiant.
    let first =
        u64::from(o.first().copied().unwrap_or(0)) * 40 + u64::from(o.get(1).copied().unwrap_or(0));
    let arcs = std::iter::once(first).chain(o.iter().skip(2).copied().map(u64::from));
    for a in arcs {
        let mut tmp = [0u8; 6];
        let mut n = 0;
        let mut v = a;
        loop {
            tmp[n] = (v & 0x7f) as u8;
            n += 1;
            v >>= 7;
            if v == 0 {
                break;
            }
        }
        for k in (0..n).rev() {
            b.push(tmp[k] | if k > 0 { 0x80 } else { 0 });
        }
    }
    b
}

pub fn encode_value(v: &Value) -> Vec<u8> {
    match v {
        Value::Int(i) => tlv(0x02, &int_body(*i)),
        Value::Str(s) => tlv(0x04, s),
        Value::Null => vec![0x05, 0x00],
        Value::Oid(o) => tlv(0x06, &oid_body(o)),
        Value::Counter32(n) => tlv(0x41, &uint_body(*n)),
        Value::Gauge32(n) => tlv(0x42, &uint_body(*n)),
        Value::TimeTicks(n) => tlv(0x43, &uint_body(*n)),
        Value::NoSuchObject => vec![0x80, 0x00],
        Value::NoSuchInstance => vec![0x81, 0x00],
        Value::EndOfMibView => vec![0x82, 0x00],
    }
}

/// Lecteur BER : (étiquette, contenu) successifs.
struct Rd<'a> {
    b: &'a [u8],
}

impl<'a> Rd<'a> {
    fn next(&mut self) -> Option<(u8, &'a [u8])> {
        let (&tag, rest) = self.b.split_first()?;
        let (&l0, mut rest) = rest.split_first()?;
        let len = if l0 & 0x80 == 0 {
            l0 as usize
        } else {
            let n = (l0 & 0x7f) as usize;
            if n == 0 || n > 4 || rest.len() < n {
                return None;
            }
            let mut v = 0usize;
            for &x in &rest[..n] {
                v = (v << 8) | x as usize;
            }
            rest = &rest[n..];
            v
        };
        if rest.len() < len {
            return None;
        }
        let (body, tail) = rest.split_at(len);
        self.b = tail;
        Some((tag, body))
    }
}

fn dec_int(b: &[u8]) -> Option<i64> {
    if b.is_empty() || b.len() > 8 {
        return None;
    }
    let mut v: i64 = if b[0] & 0x80 != 0 { -1 } else { 0 };
    for &x in b {
        v = (v << 8) | x as i64;
    }
    Some(v)
}

fn dec_oid(b: &[u8]) -> Option<Vec<u32>> {
    let mut arcs = Vec::new();
    let mut v: u64 = 0;
    for &x in b {
        v = (v << 7) | (x & 0x7f) as u64;
        let limit = u64::from(u32::MAX) + if arcs.is_empty() { 80 } else { 0 };
        if v > limit {
            return None;
        }
        if x & 0x80 == 0 {
            arcs.push(v);
            v = 0;
        }
    }
    if b.last().is_none_or(|&x| x & 0x80 != 0) {
        return None;
    }
    let first = arcs.remove(0);
    let (a, b0) = if first < 40 {
        (0, first)
    } else if first < 80 {
        (1, first - 40)
    } else {
        (2, first - 80)
    };
    let mut o = vec![a, b0 as u32];
    o.extend(arcs.into_iter().map(|arc| arc as u32));
    Some(o)
}

#[derive(Debug, Clone, PartialEq)]
pub struct Request {
    pub version: i64,
    pub community: Vec<u8>,
    pub pdu: u8,
    pub request_id: i64,
    /// Erreur (GET…), ou `non-repeaters` (GETBULK).
    pub a: i64,
    /// Indice d'erreur, ou `max-repetitions` (GETBULK).
    pub b: i64,
    pub oids: Vec<Vec<u32>>,
}

pub const GET: u8 = 0xa0;
pub const GETNEXT: u8 = 0xa1;
pub const RESPONSE: u8 = 0xa2;
pub const SET: u8 = 0xa3;
pub const GETBULK: u8 = 0xa5;

/// Requête décodée, ou `None` si le message est mal formé : chaque niveau doit être consommé en
/// entier (un TLV tronqué n'est jamais pris pour une fin de liste — revue du 7/11, C3), et
/// chaque varbind est un OID suivi de NULL.
pub fn decode_request(pkt: &[u8]) -> Option<Request> {
    let mut top = Rd { b: pkt };
    let (t, msg) = top.next()?;
    if t != 0x30 || !top.b.is_empty() {
        return None;
    }
    let mut m = Rd { b: msg };
    let (t, v) = m.next()?;
    if t != 0x02 {
        return None;
    }
    let version = dec_int(v)?;
    let (t, community) = m.next()?;
    if t != 0x04 {
        return None;
    }
    let (pdu, body) = m.next()?;
    if !m.b.is_empty() {
        return None;
    }
    let mut p = Rd { b: body };
    let (t, rid) = p.next()?;
    let (t2, a) = p.next()?;
    let (t3, b) = p.next()?;
    if t != 0x02 || t2 != 0x02 || t3 != 0x02 {
        return None;
    }
    let (t, vbl) = p.next()?;
    if t != 0x30 || !p.b.is_empty() {
        return None;
    }
    let mut l = Rd { b: vbl };
    let mut oids = Vec::new();
    while !l.b.is_empty() {
        let (t, vb) = l.next()?;
        if t != 0x30 {
            return None;
        }
        let mut x = Rd { b: vb };
        let (t, o) = x.next()?;
        if t != 0x06 {
            return None;
        }
        let (t, v) = x.next()?;
        if t != 0x05 || !v.is_empty() || !x.b.is_empty() {
            return None;
        }
        oids.push(dec_oid(o)?);
        if oids.len() > 128 {
            return None;
        }
    }
    Some(Request {
        version,
        community: community.to_vec(),
        pdu,
        request_id: dec_int(rid)?,
        a: dec_int(a)?,
        b: dec_int(b)?,
        oids,
    })
}

fn varbind(o: &[u32], v: &Value) -> Vec<u8> {
    let mut b = tlv(0x06, &oid_body(o));
    b.extend(encode_value(v));
    tlv(0x30, &b)
}

/// Réponse complète (message SNMP), ou `None` si elle dépasse `MAX_RESPONSE`.
fn response(req: &Request, status: i64, index: i64, vbs: &[(Vec<u32>, Value)]) -> Option<Vec<u8>> {
    let mut list = Vec::new();
    for (o, v) in vbs {
        list.extend(varbind(o, v));
    }
    let mut pdu = tlv(0x02, &int_body(req.request_id));
    pdu.extend(tlv(0x02, &int_body(status)));
    pdu.extend(tlv(0x02, &int_body(index)));
    pdu.extend(tlv(0x30, &list));
    let mut msg = tlv(0x02, &int_body(req.version));
    msg.extend(tlv(0x04, &req.community));
    msg.extend(tlv(RESPONSE, &pdu));
    let out = tlv(0x30, &msg);
    (out.len() <= MAX_RESPONSE).then_some(out)
}

/// Encode une requête (essais, et l'e2e la refait en Python).
pub fn encode_request(
    version: i64,
    community: &[u8],
    pdu: u8,
    id: i64,
    a: i64,
    b: i64,
    oids: &[Vec<u32>],
) -> Vec<u8> {
    let mut list = Vec::new();
    for o in oids {
        list.extend(varbind(o, &Value::Null));
    }
    let mut p = tlv(0x02, &int_body(id));
    p.extend(tlv(0x02, &int_body(a)));
    p.extend(tlv(0x02, &int_body(b)));
    p.extend(tlv(0x30, &list));
    let mut msg = tlv(0x02, &int_body(version));
    msg.extend(tlv(0x04, community));
    msg.extend(tlv(pdu, &p));
    tlv(0x30, &msg)
}

/// Liaisons (OID, valeur).
pub type VarBinds = Vec<(Vec<u32>, Value)>;

/// Décode une réponse (essais) : (statut, indice, liaisons).
pub fn decode_response(pkt: &[u8]) -> Option<(i64, i64, VarBinds)> {
    let mut top = Rd { b: pkt };
    let (_, msg) = top.next()?;
    let mut m = Rd { b: msg };
    m.next()?;
    m.next()?;
    let (t, body) = m.next()?;
    if t != RESPONSE {
        return None;
    }
    let mut p = Rd { b: body };
    p.next()?;
    let status = dec_int(p.next()?.1)?;
    let index = dec_int(p.next()?.1)?;
    let (_, vbl) = p.next()?;
    let mut l = Rd { b: vbl };
    let mut out = Vec::new();
    while !l.b.is_empty() {
        let (_, vb) = l.next()?;
        let mut x = Rd { b: vb };
        let o = dec_oid(x.next()?.1)?;
        let (t, v) = x.next()?;
        let val = match t {
            0x02 => Value::Int(dec_int(v)?),
            0x04 => Value::Str(v.to_vec()),
            0x05 => Value::Null,
            0x06 => Value::Oid(dec_oid(v)?),
            0x41 => Value::Counter32(dec_int(&[&[0u8][..], v].concat())? as u32),
            0x42 => Value::Gauge32(dec_int(&[&[0u8][..], v].concat())? as u32),
            0x43 => Value::TimeTicks(dec_int(&[&[0u8][..], v].concat())? as u32),
            0x80 => Value::NoSuchObject,
            0x81 => Value::NoSuchInstance,
            0x82 => Value::EndOfMibView,
            _ => return None,
        };
        out.push((o, val));
    }
    Some((status, index, out))
}

// ---------------------------------------------------------------------------------------------
// Objets servis

fn ascii(s: &str) -> Vec<u8> {
    // DisplayString : ASCII imprimable (accents retirés plutôt que de l'UTF-8 que les outils
    // affichent en hexadécimal), 255 caractères au plus.
    let mut t = s.to_string();
    for sp in [" ", "\u{a0}", "\u{202f}"] {
        t = t
            .replace(&format!("«{sp}"), "\"")
            .replace(&format!("{sp}»"), "\"");
    }
    t.chars()
        .map(|c| match c {
            'à' | 'â' | 'ä' => 'a',
            'é' | 'è' | 'ê' | 'ë' => 'e',
            'î' | 'ï' => 'i',
            'ô' | 'ö' => 'o',
            'ù' | 'û' | 'ü' => 'u',
            'ç' => 'c',
            'À' | 'Â' => 'A',
            'É' | 'È' | 'Ê' => 'E',
            'Ç' => 'C',
            '’' => '\'',
            '«' | '»' => '"',
            '—' | '–' => '-',
            c if c.is_ascii() && !c.is_ascii_control() => c,
            ' ' | '\u{a0}' | '\u{202f}' => ' ',
            _ => '?',
        })
        .take(255)
        .collect::<String>()
        .into_bytes()
}

fn pct(v: Option<f32>) -> Option<Value> {
    v.map(|x| Value::Gauge32(x.round().clamp(0.0, 100.0) as u32))
}

fn deci(v: Option<f64>) -> Option<Value> {
    v.map(|x| Value::Int((x * 10.0).round() as i64))
}

fn antenna_code(a: gnss_engine::rxhealth::Antenna) -> &'static str {
    use gnss_engine::rxhealth::Antenna;
    match a {
        Antenna::Ok => "ok",
        Antenna::Short => "short",
        Antenna::Open => "open",
        Antenna::NoCurrent => "no_current",
        Antenna::Unknown => "unknown",
    }
}

/// Tous les objets, triés dans l'ordre des OID.
pub fn objects(
    root: &[u32],
    st: &monitor::State,
    version: &str,
    edition: &str,
    uptime_ticks: u32,
) -> Vec<(Vec<u32>, Value)> {
    let mut v: Vec<(Vec<u32>, Value)> = Vec::new();
    let sys = |n: u32| vec![1, 3, 6, 1, 2, 1, 1, n, 0];
    let host = st.host.clone().unwrap_or_default();
    v.push((
        sys(1),
        Value::Str(ascii(&format!(
            "Station de RTK Community {version} ({edition})"
        ))),
    ));
    v.push((sys(2), Value::Oid(root.to_vec())));
    v.push((sys(3), Value::TimeTicks(uptime_ticks)));
    v.push((sys(4), Value::Str(Vec::new())));
    v.push((sys(5), Value::Str(ascii(&host.hostname))));
    v.push((sys(6), Value::Str(Vec::new())));
    v.push((sys(7), Value::Int(72)));
    let sc = |n: u32| {
        let mut o = root.to_vec();
        o.extend([1, n, 0]);
        o
    };
    let worst = if st.alerts.iter().any(|a| a.level == "critical") {
        2
    } else if st.alerts.is_empty() {
        0
    } else {
        1
    };
    v.push((sc(1), Value::Str(ascii(version))));
    v.push((sc(2), Value::Gauge32(st.alerts.len() as u32)));
    v.push((sc(3), Value::Int(worst)));
    if let Some(x) = pct(host.cpu_pct) {
        v.push((sc(4), x));
    }
    if let Some(x) = deci(host.temp_c.map(f64::from)) {
        v.push((sc(5), x));
    }
    if let Some(x) = pct(host.mem_used_pct) {
        v.push((sc(6), x));
    }
    if let Some(x) = pct(host.disk_used_pct) {
        v.push((sc(7), x));
    }
    if let Some(u) = host.uptime_s {
        v.push((sc(8), Value::Gauge32(u.min(u32::MAX as u64) as u32)));
    }
    if let Some(c) = host.clock_synced {
        v.push((sc(9), Value::Int(if c { 1 } else { 2 })));
    }
    v.push((sc(10), Value::Gauge32(st.pipes.len() as u32)));
    // Table des chaînes (colonne par colonne : c'est l'ordre des OID).
    let cell = |table: u32, col: u32, i: usize| {
        let mut o = root.to_vec();
        o.extend([table, 1, col, i as u32 + 1]);
        o
    };
    type Col = fn(&monitor::PipeNow) -> Option<Value>;
    let cols: [(u32, Col); 10] = [
        (1, |p| Some(Value::Str(ascii(&p.id)))),
        (2, |p| {
            let s = if p.suspended {
                "suspended"
            } else if p.unplugged {
                "unplugged"
            } else {
                p.input_state.unwrap_or("none")
            };
            Some(Value::Str(ascii(s)))
        }),
        (3, |p| {
            Some(Value::Gauge32(p.in_bps.max(0.0).round() as u32))
        }),
        (4, |p| Some(Value::Gauge32(p.satellites as u32))),
        (5, |p| {
            p.last_frame_age_s
                .map(|a| Value::Gauge32((a.max(0.0) * 1000.0).round().min(u32::MAX as f32) as u32))
        }),
        (6, |p| p.latency_ms.map(Value::Int)),
        (7, |p| {
            Some(Value::Gauge32(
                p.outputs
                    .iter()
                    .filter(|o| matches!(o.state, "connected" | "listening" | "writing"))
                    .count() as u32,
            ))
        }),
        (8, |p| Some(Value::Gauge32(p.outputs.len() as u32))),
        (9, |p| {
            deci(p.rx_health.as_ref().and_then(|h| h.temperature_c))
        }),
        (10, |p| {
            p.rx_health
                .as_ref()
                .map(|h| Value::Str(ascii(antenna_code(h.antenna))))
        }),
    ];
    for (col, f) in cols {
        for (i, p) in st.pipes.iter().enumerate() {
            if let Some(x) = f(p) {
                v.push((cell(2, col, i), x));
            }
        }
    }
    for (i, a) in st.alerts.iter().enumerate() {
        v.push((cell(3, 1, i), Value::Str(ascii(&a.key))));
    }
    for (i, a) in st.alerts.iter().enumerate() {
        v.push((cell(3, 2, i), Value::Str(ascii(a.level))));
    }
    for (i, a) in st.alerts.iter().enumerate() {
        v.push((cell(3, 3, i), Value::Str(ascii(&a.message))));
    }
    for (i, a) in st.alerts.iter().enumerate() {
        v.push((
            cell(3, 4, i),
            Value::Gauge32((a.since_ms / 1000).clamp(0, u32::MAX as i64) as u32),
        ));
    }
    v.sort_by(|a, b| a.0.cmp(&b.0));
    v
}

/// Réponse à une requête déjà authentifiée ; `None` : rien à répondre.
pub fn answer(req: &Request, objs: &[(Vec<u32>, Value)]) -> Option<Vec<u8>> {
    let v1 = req.version == 0;
    let get = |o: &Vec<u32>| objs.iter().find(|(k, _)| k == o).map(|(_, v)| v.clone());
    let next = |o: &Vec<u32>| objs.iter().find(|(k, _)| k > o).cloned();
    match req.pdu {
        GET => {
            let mut out = Vec::new();
            for (i, o) in req.oids.iter().enumerate() {
                match get(o) {
                    Some(v) => out.push((o.clone(), v)),
                    None if v1 => {
                        let echo: Vec<_> =
                            req.oids.iter().map(|o| (o.clone(), Value::Null)).collect();
                        return response(req, 2, i as i64 + 1, &echo);
                    }
                    None => {
                        // Objet scalaire connu sans instance : noSuchInstance ; sinon noSuchObject.
                        let known = objs.iter().any(|(k, _)| {
                            k.len() == o.len() && k[..k.len() - 1] == o[..o.len().saturating_sub(1)]
                        });
                        out.push((
                            o.clone(),
                            if known {
                                Value::NoSuchInstance
                            } else {
                                Value::NoSuchObject
                            },
                        ));
                    }
                }
            }
            response(req, 0, 0, &out).or_else(|| too_big(req))
        }
        GETNEXT => {
            let mut out = Vec::new();
            for (i, o) in req.oids.iter().enumerate() {
                match next(o) {
                    Some(kv) => out.push(kv),
                    None if v1 => {
                        let echo: Vec<_> =
                            req.oids.iter().map(|o| (o.clone(), Value::Null)).collect();
                        return response(req, 2, i as i64 + 1, &echo);
                    }
                    None => out.push((o.clone(), Value::EndOfMibView)),
                }
            }
            response(req, 0, 0, &out).or_else(|| too_big(req))
        }
        GETBULK if !v1 => {
            let n = req.a.clamp(0, req.oids.len() as i64) as usize;
            let reps = req.b.clamp(0, MAX_BULK as i64) as usize;
            let mut out: Vec<(Vec<u32>, Value)> = Vec::new();
            for o in &req.oids[..n] {
                out.push(next(o).unwrap_or((o.clone(), Value::EndOfMibView)));
            }
            let mut cur: Vec<Vec<u32>> = req.oids[n..].to_vec();
            'rep: for _ in 0..reps {
                if cur.is_empty() {
                    break;
                }
                let mut all_end = true;
                for c in cur.iter_mut() {
                    if out.len() >= MAX_BULK {
                        break 'rep;
                    }
                    match next(c) {
                        Some((k, v)) => {
                            all_end = false;
                            *c = k.clone();
                            out.push((k, v));
                        }
                        None => out.push((c.clone(), Value::EndOfMibView)),
                    }
                }
                if all_end {
                    break;
                }
            }
            // Réponse trop grande : moins de liaisons (permis pour GETBULK, RFC 3416 § 4.2.3).
            loop {
                if let Some(r) = response(req, 0, 0, &out) {
                    return Some(r);
                }
                if out.len() <= 1 {
                    return too_big(req);
                }
                out.truncate(out.len() / 2);
            }
        }
        SET => {
            let echo: Vec<_> = req.oids.iter().map(|o| (o.clone(), Value::Null)).collect();
            // v1 : noSuchName ; v2c : noAccess (écriture jamais permise).
            response(req, if v1 { 2 } else { 6 }, 1, &echo)
        }
        _ => None,
    }
}

fn too_big(req: &Request) -> Option<Vec<u8>> {
    response(req, 1, 0, &[])
}

fn same(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

/// Agent : écoute jusqu'à l'arrêt du processus.
pub async fn run(cfg: SnmpConfig, base: PathBuf, edition: &'static str) {
    if let Err(e) = serve(cfg, &base, edition).await {
        tracing::error!("agent SNMP : {e:#}");
    }
}

async fn serve(cfg: SnmpConfig, base: &Path, edition: &'static str) -> Result<()> {
    let community = cfg
        .secret()
        .load(base)?
        .filter(|c| !c.is_empty())
        .context("communauté SNMP vide")?
        .into_bytes();
    let root = parse_oid(&cfg.root_oid)?;
    let sock = tokio::net::UdpSocket::bind(&cfg.listen)
        .await
        .with_context(|| format!("écoute SNMP sur {}", cfg.listen))?;
    tracing::info!(
        "agent SNMP (lecture seule, v1/v2c) sur udp://{}",
        cfg.listen
    );
    let started = std::time::Instant::now();
    let mut buf = vec![0u8; 1500];
    let mut window = std::time::Instant::now();
    let mut count = 0u32;
    loop {
        let (n, peer) = match sock.recv_from(&mut buf).await {
            Ok(x) => x,
            Err(e) => {
                tracing::warn!("SNMP : réception : {e}");
                tokio::time::sleep(std::time::Duration::from_millis(100)).await;
                continue;
            }
        };
        if window.elapsed() >= std::time::Duration::from_secs(1) {
            window = std::time::Instant::now();
            count = 0;
        }
        count += 1;
        if count > cfg.max_rate {
            continue;
        }
        let Some(req) = decode_request(&buf[..n]) else {
            continue;
        };
        if !(req.version == 0 || req.version == 1) || !same(&req.community, &community) {
            continue;
        }
        let ticks = (started.elapsed().as_millis() / 10).min(u32::MAX as u128) as u32;
        let objs = {
            let st = monitor::STATE.recover();
            objects(&root, &st, env!("CARGO_PKG_VERSION"), edition, ticks)
        };
        if let Some(out) = answer(&req, &objs) {
            if let Err(e) = sock.send_to(&out, peer).await {
                tracing::debug!("SNMP : envoi vers {peer} : {e}");
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn root() -> Vec<u32> {
        parse_oid(DEFAULT_ROOT).unwrap()
    }

    fn state() -> monitor::State {
        monitor::State {
            host: Some(monitor::Host {
                hostname: "basegnss".into(),
                cpu_pct: Some(12.4),
                temp_c: Some(51.26),
                mem_used_pct: Some(40.0),
                disk_used_pct: Some(63.6),
                uptime_s: Some(3600),
                clock_synced: Some(true),
                ..Default::default()
            }),
            pipes: vec![monitor::PipeNow {
                id: "base".into(),
                input_state: Some("connected"),
                in_bps: 1700.4,
                satellites: 31,
                last_frame_age_s: Some(0.25),
                latency_ms: Some(120),
                outputs: vec![
                    monitor::OutNow {
                        state: "connected",
                        ..Default::default()
                    },
                    monitor::OutNow {
                        state: "error",
                        ..Default::default()
                    },
                ],
                ..Default::default()
            }],
            alerts: vec![monitor::Alert {
                key: "output:base:1".into(),
                level: "critical",
                message: "mot de passe refusé par le caster « exemple »".into(),
                since_ms: 1_794_052_800_000,
            }],
            ..Default::default()
        }
    }

    #[test]
    fn oid_grands_arcs_sans_debordement() {
        // Le premier sous-identifiant contient deux arcs : 40*a + b peut dépasser u32.
        for o in [
            vec![2, u32::MAX],
            vec![2, u32::MAX, u32::MAX],
            vec![2, 0, 0],
        ] {
            let wire = oid_body(&o);
            assert_eq!(dec_oid(&wire), Some(o.clone()));
            let request = encode_request(1, b"test", GET, 1, 0, 0, std::slice::from_ref(&o));
            assert_eq!(decode_request(&request).unwrap().oids, vec![o]);
        }
        // Même valeur autorisée pour le premier sous-identifiant, refusée pour un arc isolé.
        let combined = oid_body(&[2, u32::MAX]);
        let mut invalid = vec![43];
        invalid.extend_from_slice(&combined);
        assert!(dec_oid(&invalid).is_none());
    }

    #[test]
    fn ber_aller_retour() {
        for v in [
            0i64,
            1,
            127,
            128,
            255,
            256,
            -1,
            -128,
            -129,
            65535,
            i32::MAX as i64,
            4_294_967_295,
        ] {
            assert_eq!(dec_int(&int_body(v)), Some(v), "{v}");
        }
        let o = vec![1, 3, 6, 1, 4, 1, 8072, 9999, 9999, 1, 2, 1, 3, 1];
        assert_eq!(dec_oid(&oid_body(&o)), Some(o.clone()));
        assert_eq!(oid_body(&[1, 3, 6, 1]), vec![0x2b, 6, 1]);
        // Longueur longue (plus de 127 octets).
        let big = tlv(0x04, &[b'x'; 300]);
        assert_eq!(&big[..4], &[0x04, 0x82, 0x01, 0x2c]);
        let mut r = Rd { b: &big };
        assert_eq!(r.next().map(|(t, b)| (t, b.len())), Some((0x04, 300)));
        // Paquets tronqués ou mal formés : rien.
        let p = encode_request(1, b"public", GET, 7, 0, 0, std::slice::from_ref(&o));
        for cut in 0..p.len() {
            let _ = decode_request(&p[..cut]);
        }
        assert!(decode_request(&p[..p.len() - 1]).is_none());
        let q = decode_request(&p).unwrap();
        assert_eq!(
            (q.version, q.pdu, q.request_id, q.oids),
            (1, GET, 7, vec![o])
        );
    }

    #[test]
    fn objets_et_ordre() {
        let st = state();
        let objs = objects(&root(), &st, "0.9.0", "master", 4200);
        assert!(objs.windows(2).all(|w| w[0].0 < w[1].0));
        let get = |s: &str| {
            let o = parse_oid(s).unwrap();
            objs.iter().find(|(k, _)| *k == o).map(|(_, v)| v.clone())
        };
        assert_eq!(
            get("1.3.6.1.2.1.1.1.0"),
            Some(Value::Str(
                b"Station de RTK Community 0.9.0 (master)".to_vec()
            ))
        );
        assert_eq!(
            get("1.3.6.1.2.1.1.5.0"),
            Some(Value::Str(b"basegnss".to_vec()))
        );
        let r = DEFAULT_ROOT;
        assert_eq!(get(&format!("{r}.1.2.0")), Some(Value::Gauge32(1)));
        assert_eq!(get(&format!("{r}.1.3.0")), Some(Value::Int(2)));
        assert_eq!(get(&format!("{r}.1.5.0")), Some(Value::Int(513)));
        assert_eq!(get(&format!("{r}.1.7.0")), Some(Value::Gauge32(64)));
        assert_eq!(
            get(&format!("{r}.2.1.1.1")),
            Some(Value::Str(b"base".to_vec()))
        );
        assert_eq!(get(&format!("{r}.2.1.3.1")), Some(Value::Gauge32(1700)));
        assert_eq!(get(&format!("{r}.2.1.5.1")), Some(Value::Gauge32(250)));
        assert_eq!(get(&format!("{r}.2.1.7.1")), Some(Value::Gauge32(1)));
        assert_eq!(get(&format!("{r}.2.1.8.1")), Some(Value::Gauge32(2)));
        // Message en ASCII (accents et guillemets français remplacés).
        assert_eq!(
            get(&format!("{r}.3.1.3.1")),
            Some(Value::Str(
                b"mot de passe refuse par le caster \"exemple\"".to_vec()
            ))
        );
        assert_eq!(
            get(&format!("{r}.3.1.4.1")),
            Some(Value::Gauge32(1_794_052_800))
        );
        // Aucune position.
        assert_eq!(get("1.3.6.1.2.1.1.6.0"), Some(Value::Str(Vec::new())));
    }

    fn ask(
        version: i64,
        pdu: u8,
        a: i64,
        b: i64,
        oids: &[&str],
    ) -> (i64, i64, Vec<(Vec<u32>, Value)>) {
        let st = state();
        let objs = objects(&root(), &st, "0.9.0", "station", 1);
        let oids: Vec<Vec<u32>> = oids.iter().map(|s| parse_oid(s).unwrap()).collect();
        let p = encode_request(version, b"c", pdu, 42, a, b, &oids);
        let req = decode_request(&p).unwrap();
        decode_response(&answer(&req, &objs).unwrap()).unwrap()
    }

    #[test]
    fn get_getnext_getbulk_set() {
        let r = DEFAULT_ROOT;
        // GET : un objet présent, un absent (v2c : exception ; v1 : noSuchName).
        let (s, _, v) = ask(1, GET, 0, 0, &["1.3.6.1.2.1.1.5.0", &format!("{r}.1.99.0")]);
        assert_eq!(s, 0);
        assert_eq!(v[0].1, Value::Str(b"basegnss".to_vec()));
        assert_eq!(v[1].1, Value::NoSuchObject);
        let (s, i, _) = ask(0, GET, 0, 0, &["1.3.6.1.2.1.1.5.0", &format!("{r}.1.99.0")]);
        assert_eq!((s, i), (2, 2));
        // Instance absente d'un scalaire connu.
        let (_, _, v) = ask(1, GET, 0, 0, &[&format!("{r}.1.2.1")]);
        assert_eq!(v[0].1, Value::NoSuchInstance);
        // GETNEXT depuis le début de MIB-2, puis au-delà de la fin.
        let (_, _, v) = ask(1, GETNEXT, 0, 0, &["1.3.6.1.2.1"]);
        assert_eq!(v[0].0, parse_oid("1.3.6.1.2.1.1.1.0").unwrap());
        let (_, _, v) = ask(1, GETNEXT, 0, 0, &["1.3.6.1.4.1.8072.9999.9999.2"]);
        assert_eq!(v[0].1, Value::EndOfMibView);
        let (s, _, _) = ask(0, GETNEXT, 0, 0, &["1.3.6.1.4.1.8072.9999.9999.2"]);
        assert_eq!(s, 2);
        // GETBULK : tout l'arbre de la station d'un coup, borné, fin signalée.
        let (s, _, v) = ask(1, GETBULK, 0, 200, &[r]);
        assert_eq!(s, 0);
        assert!(v.len() > 20 && v.len() <= MAX_BULK, "{}", v.len());
        assert_eq!(v.last().unwrap().1, Value::EndOfMibView);
        // GETBULK interdit en v1 : pas de réponse.
        let st = state();
        let objs = objects(&root(), &st, "x", "y", 0);
        let p = encode_request(0, b"c", GETBULK, 1, 0, 10, &[root()]);
        assert!(answer(&decode_request(&p).unwrap(), &objs).is_none());
        // SET refusé.
        let (s, _, _) = ask(1, SET, 0, 0, &["1.3.6.1.2.1.1.5.0"]);
        assert_eq!(s, 6);
    }

    #[test]
    fn reponse_tenue_dans_un_datagramme() {
        let mut st = state();
        for i in 0..40 {
            st.alerts.push(monitor::Alert {
                key: format!("alerte:{i}"),
                level: "warning",
                message: "x".repeat(200),
                since_ms: 0,
            });
        }
        let objs = objects(&root(), &st, "v", "e", 0);
        let p = encode_request(1, b"c", GETBULK, 1, 0, 60, &[root()]);
        let out = answer(&decode_request(&p).unwrap(), &objs).unwrap();
        assert!(out.len() <= MAX_RESPONSE, "{}", out.len());
        let (s, _, v) = decode_response(&out).unwrap();
        assert_eq!(s, 0);
        assert!(!v.is_empty());
    }

    /// Messages mal formés refusés (revue du 7/11, C3) : liste de varbinds tronquée après
    /// un varbind valide, longueur indéfinie, valeur autre que NULL, octets en trop ; le même
    /// message bien formé reste accepté.
    #[test]
    fn requetes_mal_formees() {
        let oid = vec![1, 3, 6, 1, 2, 1, 1, 1, 0];
        // Message construit à la main : liste de varbinds au contenu donné.
        let msg = |list: &[u8], trailing: &[u8]| {
            let mut p = tlv(0x02, &int_body(7));
            p.extend(tlv(0x02, &int_body(0)));
            p.extend(tlv(0x02, &int_body(0)));
            p.extend(tlv(0x30, list));
            let mut m = tlv(0x02, &int_body(1));
            m.extend(tlv(0x04, b"public"));
            m.extend(tlv(GET, &p));
            let mut out = tlv(0x30, &m);
            out.extend(trailing);
            out
        };
        let good = varbind(&oid, &Value::Null);
        let r = decode_request(&msg(&good, &[])).expect("témoin valide");
        assert_eq!(r.oids, vec![oid.clone()]);
        // Varbind valide suivi d'un TLV tronqué (`30` seul).
        let mut cut = good.clone();
        cut.push(0x30);
        assert!(decode_request(&msg(&cut, &[])).is_none());
        // Varbind valide suivi d'un TLV dont la longueur dépasse le reste.
        let mut cut2 = good.clone();
        cut2.extend([0x30, 0x10, 0x06]);
        assert!(decode_request(&msg(&cut2, &[])).is_none());
        // Longueur indéfinie (0x80).
        let mut indef = good.clone();
        indef.extend([0x30, 0x80, 0x00, 0x00]);
        assert!(decode_request(&msg(&indef, &[])).is_none());
        // Valeur autre que NULL dans une requête de lecture.
        let set_like = varbind(&oid, &Value::Int(5));
        assert!(decode_request(&msg(&set_like, &[])).is_none());
        // Octets en trop après le message.
        assert!(decode_request(&msg(&good, &[0x00])).is_none());
        // Varbind sans valeur.
        let no_val = tlv(0x30, &tlv(0x06, &oid_body(&oid)));
        assert!(decode_request(&msg(&no_val, &[])).is_none());
        // Message vide, longueur sur 5 octets.
        assert!(decode_request(&[]).is_none());
        assert!(decode_request(&[0x30, 0x85, 0, 0, 0, 0, 1]).is_none());
    }

    #[test]
    fn validation() {
        let mut c = SnmpConfig {
            listen: "127.0.0.1:1161".into(),
            community_file: Some("secrets/snmp-community".into()),
            community_env: None,
            root_oid: DEFAULT_ROOT.into(),
            max_rate: 50,
        };
        c.validate().unwrap();
        c.community_file = None;
        assert!(c.validate().unwrap_err().to_string().contains("communauté"));
        c.community_env = Some("SNMP_COMMUNITY".into());
        c.validate().unwrap();
        c.root_oid = "1.2.3".into();
        assert!(c.validate().is_err());
        c.root_oid = DEFAULT_ROOT.into();
        c.listen = "pas une adresse".into();
        assert!(c.validate().is_err());
    }

    #[tokio::test]
    async fn agent_udp() {
        let d = tempfile::tempdir().unwrap();
        std::fs::create_dir_all(d.path().join("secrets")).unwrap();
        std::fs::write(d.path().join("secrets/snmp"), "essai-communaute\n").unwrap();
        let port = {
            let s = std::net::UdpSocket::bind("127.0.0.1:0").unwrap();
            s.local_addr().unwrap().port()
        };
        let cfg = SnmpConfig {
            listen: format!("127.0.0.1:{port}"),
            community_file: Some("secrets/snmp".into()),
            community_env: None,
            root_oid: DEFAULT_ROOT.into(),
            max_rate: 50,
        };
        tokio::spawn(run(cfg, d.path().to_path_buf(), "station"));
        let c = tokio::net::UdpSocket::bind("127.0.0.1:0").await.unwrap();
        let sys_descr = vec![parse_oid("1.3.6.1.2.1.1.1.0").unwrap()];
        let mut buf = [0u8; 1500];
        let mut got = None;
        for _ in 0..50 {
            let p = encode_request(1, b"essai-communaute", GET, 9, 0, 0, &sys_descr);
            c.send_to(&p, ("127.0.0.1", port)).await.unwrap();
            if let Ok(Ok((n, _))) =
                tokio::time::timeout(std::time::Duration::from_millis(100), c.recv_from(&mut buf))
                    .await
            {
                got = decode_response(&buf[..n]);
                break;
            }
        }
        let (s, _, v) = got.expect("pas de réponse");
        assert_eq!(s, 0);
        assert!(matches!(&v[0].1, Value::Str(s) if s.starts_with(b"Station de RTK Community")));
        // Mauvaise communauté : aucune réponse.
        let p = encode_request(1, b"public", GET, 10, 0, 0, &sys_descr);
        c.send_to(&p, ("127.0.0.1", port)).await.unwrap();
        assert!(
            tokio::time::timeout(std::time::Duration::from_millis(300), c.recv_from(&mut buf))
                .await
                .is_err()
        );
    }
}

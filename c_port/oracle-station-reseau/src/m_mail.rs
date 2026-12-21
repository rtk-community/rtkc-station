//! Courriel des alertes (`notify::send_mail`, lettre 0.11.24, email-encoding 0.4.3) : lecture
//! des adresses (`Mailbox`, `Mailboxes`), affichage et en-tête de boîtes, message formaté et
//! enveloppe (construction recopiée de `send_mail`, date fixée), et client SMTP. Recopiées
//! (privées dans lettre) : `parse_response` (nom 8, en flux : `parse_line` puis
//! `ResponseParser::push`), `Response::message_joined`, l'erreur d'une réponse négative.
//! Appelés tels quels, sur une connexion de lettre (`AsyncSmtpConnection::connect_with_transport`)
//! à un flux en mémoire aux réponses écrites d'avance : `read_response` (lecture ligne à ligne,
//! borne de la réponse, UTF-8), `ServerInfo::from_response`, et `message` (`ClientCodec::encode`
//! puis `terminator`, octets réellement écrits). `Mechanism::response` est appelée telle quelle.

use crate::gen;
use crate::tok::{Corpus, Rng, W};
use lettre::message::header::{ContentType, Date, Headers, To};
use lettre::message::{Mailbox, Mailboxes};
use lettre::transport::smtp::authentication::{Credentials, Mechanism};
use lettre::transport::smtp::client::{AsyncSmtpConnection, AsyncTokioStream};
use lettre::transport::smtp::extension::{ClientId, Extension, ServerInfo};
use lettre::transport::smtp::response::{Category, Code, Detail, Response, Severity};
use lettre::{Address, Message};
use std::io::Write;
use std::pin::Pin;
use std::sync::{Arc, Mutex};
use std::task::{Context, Poll};
use std::time::{Duration, SystemTime};
use tokio::io::{AsyncRead, AsyncWrite, ReadBuf};
use tokio::runtime::Runtime;

const BOUTS: [&str; 40] = [
    "a", "b", "Z", "0", "9", ".", ".", "@", "@", "<", ">", "\"", "\\", " ", " ", "\t", ",", "é", "中", "\u{3000}",
    "\u{a0}", "(", ")", "[", "]", ":", ";", "!", "#", "-", "_", "=", "?", "\u{1}", "\u{7f}", "ﬁ", "Ａ", "x", "\u{85}",
    "'",
];
const ADR: [&str; 24] = [
    "moi@example.org", "a@b.c", "Base <base@exemple.fr>", "\"Jean Dupont\" <jd@ex.fr>", "a.b@c.d", "été@exemple.fr",
    "x@été.fr", "a@[127.0.0.1]", "a@127.0.0.1", "a@b", "a@b.c, d@e.f", "  a@b.c  ", "a..b@c.d", "\"a b\"@c.d",
    "a@-b.c", "a@b-.c", "a@B.C", "x@ÉTÉ.fr", "Moi<moi@ex.fr>", "\"\"<a@b.c>", "a b c <a@b.c>", "a.<a@b.c>",
    "a@xn--t-bga.fr", "\"q\\\"x\" <a@b.c>",
];
/// Parties locales entre guillemets (lettre 0.11.24 les garde telles qu'écrites,
/// GHSA-62w5-58xq-p27j), blancs et contrôles hors ASCII (refusés par `check_user` et
/// `check_domain`).
const ADR_Q: [&str; 26] = [
    "\"d \"@d", "\"\\\"x\\\"\"@y", "\"\\\".\\\"\"@A", "\"a b\"@example.com", "\"john..doe\"@example.com",
    "\"abc\"@example.com", "<\"a b\"@c.d>", "K. <\"a b\"@c.d>", "\"Q, R\" <  \"x y\"@e.f>", "  \"abc\"@ex.fr",
    "\"a\tb\"@c.d", "\"a\".\"b\"@c.d", "\"a\\ b\"@c.d", "\"é è\"@c.d", "\"a\"@c.d, x@e.f",
    "\"\u{a0}\"@c.d", "x@exa\u{a0}mple.com", "\"some\u{3000}thing\"@x.y", "some\u{2028}thing@x.y",
    "\"a  b\"@c.d", "Nom <\t\"a\"@c.d>", "\"\"@c.d", "\" \"@c.d", "\"a\u{85}\"@c.d", "a@[192.0.2.1\u{a0}]",
    "\"a\\\"b\" <\"c d\"@e.f>",
];

fn adresse(g: &mut Rng) -> String {
    match g.below(5) {
        0 => (*g.pick(&ADR)).to_string(),
        4 => (*g.pick(&ADR_Q)).to_string(),
        1 => {
            let n = g.below(14) + 1;
            (0..n).map(|_| *g.pick(&BOUTS)).collect()
        }
        2 => {
            let base = *g.pick(&ADR);
            let mut s: Vec<char> = base.chars().collect();
            let k = g.below(s.len() as u64 + 1) as usize;
            let b = *g.pick(&BOUTS);
            let mut out: String = s.drain(..k).collect();
            out.push_str(b);
            out.extend(s);
            out
        }
        _ => {
            let user: String = (0..g.below(6) + 1).map(|_| *g.pick(&["a", "é", ".", "+", "x", "\"", "1", "Ａ"])).collect();
            let dom: String = (0..g.below(8) + 1).map(|_| *g.pick(&["b", ".", "-", "é", "c", "9", "ﬁ", "Ü", "_"])).collect();
            let name = if g.chance(1, 2) {
                let n: String = (0..g.below(5)).map(|_| *g.pick(&["Jo", " ", "é", ".", "\"", ",", "9"])).collect();
                format!("{n} <")
            } else {
                String::new()
            };
            format!("{name}{user}@{dom}{}", if name.is_empty() { "" } else { ">" })
        }
    }
}

fn w_mbox(o: &mut W, m: &Mailbox) {
    match &m.name {
        Some(n) => o.x(n.as_bytes()),
        None => o.none(),
    };
    o.x(m.email.to_string().as_bytes()).x(m.to_string().as_bytes());
}

/// Copie de la construction du message de `notify::send_mail` (date fixée après coup, en place).
fn build(from: &str, to: &str, title: &str, body: &str, ev: &str, lv: &str, key: &str, at: &str, date: SystemTime)
    -> Result<Message, String> {
    let first: String = body.chars().take(90).collect();
    let mut m = Message::builder()
        .from(from.parse().map_err(|e| format!("courriel : expéditeur invalide: {e}"))?)
        .subject(format!("{title} — {first}"));
    for a in to.split(',').map(str::trim).filter(|a| !a.is_empty()) {
        m = m.to(a.parse().map_err(|e| format!("courriel : destinataire invalide: {e}"))?);
    }
    let mut msg = m
        .header(ContentType::TEXT_PLAIN)
        .body(format!(
            "{body}\n\n{title}\nÉvénement : {} ({}), clé {}\nHeure : {} UTC\n\nEnvoyé par Station de RTK Community (Réglages › Alertes envoyées).\n",
            ev, lv, key, at
        ))
        .map_err(|e| format!("courriel : message: {e}"))?;
    msg.headers_mut().set(Date::new(date));
    Ok(msg)
}

// ---- recopié de lettre::transport::smtp::response (privé) -----------------------------------
mod rsp {
    use super::*;
    use nom::{
        branch::alt,
        bytes::streaming::{tag, take_until},
        combinator::{map, peek},
        sequence::preceded,
        IResult, Parser,
    };
    fn parse_code(i: &str) -> IResult<&str, Code> {
        let (i, severity) = alt((
            map(tag("2"), |_| Severity::PositiveCompletion),
            map(tag("3"), |_| Severity::PositiveIntermediate),
            map(tag("4"), |_| Severity::TransientNegativeCompletion),
            map(tag("5"), |_| Severity::PermanentNegativeCompletion),
        ))
        .parse(i)?;
        let (i, category) = alt((
            map(tag("0"), |_| Category::Syntax),
            map(tag("1"), |_| Category::Information),
            map(tag("2"), |_| Category::Connections),
            map(tag("3"), |_| Category::Unspecified3),
            map(tag("4"), |_| Category::Unspecified4),
            map(tag("5"), |_| Category::MailSystem),
        ))
        .parse(i)?;
        let (i, detail) = alt((
            map(tag("0"), |_| Detail::Zero),
            map(tag("1"), |_| Detail::One),
            map(tag("2"), |_| Detail::Two),
            map(tag("3"), |_| Detail::Three),
            map(tag("4"), |_| Detail::Four),
            map(tag("5"), |_| Detail::Five),
            map(tag("6"), |_| Detail::Six),
            map(tag("7"), |_| Detail::Seven),
            map(tag("8"), |_| Detail::Eight),
            map(tag("9"), |_| Detail::Nine),
        ))
        .parse(i)?;
        Ok((i, Code { severity, category, detail }))
    }
    /// `parse_line` (lettre 0.11.24).
    fn parse_line(i: &str) -> IResult<&str, (Code, &str, bool)> {
        let (i, code) = parse_code(i)?;
        let (i, (text, last)) = alt((
            map(preceded(tag("-"), take_until("\r\n")), |text| (text, false)),
            map(preceded(tag(" "), take_until("\r\n")), |text| (text, true)),
            map(peek(tag("\r\n")), |_| ("", true)),
        ))
        .parse(i)?;
        let (i, _) = tag("\r\n").parse(i)?;
        Ok((i, (code, text, last)))
    }
    /// `parse_response` et `ResponseParser::push` (lettre 0.11.24).
    pub fn parse_response(mut i: &str) -> IResult<&str, Response> {
        let mut first: Option<Code> = None;
        let mut message: Vec<String> = Vec::new();
        loop {
            let (rest, (code, text, last)) = parse_line(i)?;
            i = rest;
            if *first.get_or_insert(code) != code {
                return Err(nom::Err::Failure(nom::error::Error::new("", nom::error::ErrorKind::Not)));
            }
            message.push(text.into());
            if last {
                return Ok((i, Response::new(code, message)));
            }
        }
    }
    pub fn message_joined(r: &Response) -> String {
        let msg: Vec<&str> = r.message().collect();
        let Some((first, rest)) = msg.split_first() else { return String::new() };
        let repeated = enhanced(r);
        let mut joined = String::from(*first);
        for line in rest {
            joined.push(' ');
            joined.push_str(match repeated {
                Some(code) => line.strip_prefix(code).filter(|rest| rest.starts_with(' ')).map_or(*line, str::trim_start),
                None => line,
            });
        }
        joined
    }
    fn enhanced(r: &Response) -> Option<&str> {
        let expected_class = match r.code().severity {
            Severity::PositiveCompletion => "2",
            Severity::TransientNegativeCompletion => "4",
            Severity::PermanentNegativeCompletion => "5",
            Severity::PositiveIntermediate => return None,
        };
        let word = r.first_word()?;
        let (class, rest) = word.split_once('.')?;
        let (subject, detail) = rest.split_once('.')?;
        (class == expected_class
            && [subject, detail].into_iter().all(|part| (1..=3).contains(&part.len()) && part.bytes().all(|b| b.is_ascii_digit())))
        .then_some(word)
    }
    /// `error::code_from_response` (Display).
    pub fn code_error(r: &Response) -> String {
        match r.code().severity {
            Severity::TransientNegativeCompletion => format!("transient error ({}): {}", r.code(), message_joined(r)),
            Severity::PermanentNegativeCompletion => format!("permanent error ({}): {}", r.code(), message_joined(r)),
            _ => "internal client error: Unknown error code".into(),
        }
    }
}

// ---- connexion de lettre à un flux en mémoire ---------------------------------------------

/// Flux du « serveur » : rend les octets écrits d'avance (puis la fin du flux), garde ceux que
/// lettre écrit.
#[derive(Debug)]
struct Flux {
    lu: Vec<u8>,
    pos: usize,
    ecrit: Arc<Mutex<Vec<u8>>>,
}

impl AsyncRead for Flux {
    fn poll_read(mut self: Pin<&mut Self>, _: &mut Context<'_>, buf: &mut ReadBuf<'_>) -> Poll<std::io::Result<()>> {
        let n = (self.lu.len() - self.pos).min(buf.remaining());
        let a = self.pos;
        buf.put_slice(&self.lu[a..a + n]);
        self.pos += n;
        Poll::Ready(Ok(()))
    }
}

impl AsyncWrite for Flux {
    fn poll_write(self: Pin<&mut Self>, _: &mut Context<'_>, b: &[u8]) -> Poll<std::io::Result<usize>> {
        self.ecrit.lock().unwrap().extend_from_slice(b);
        Poll::Ready(Ok(b.len()))
    }
    fn poll_flush(self: Pin<&mut Self>, _: &mut Context<'_>) -> Poll<std::io::Result<()>> {
        Poll::Ready(Ok(()))
    }
    fn poll_shutdown(self: Pin<&mut Self>, _: &mut Context<'_>) -> Poll<std::io::Result<()>> {
        Poll::Ready(Ok(()))
    }
}

impl AsyncTokioStream for Flux {
    fn peer_addr(&self) -> std::io::Result<std::net::SocketAddr> {
        Ok(([127, 0, 0, 1], 25).into())
    }
}

/// Connexion de lettre (`connect_with_transport` : accueil puis EHLO) au flux `lu`.
async fn connexion(lu: &[u8]) -> (Result<AsyncSmtpConnection, lettre::transport::smtp::Error>, Arc<Mutex<Vec<u8>>>) {
    let ecrit = Arc::new(Mutex::new(Vec::new()));
    let f = Flux { lu: lu.to_vec(), pos: 0, ecrit: ecrit.clone() };
    let c = AsyncSmtpConnection::connect_with_transport(Box::new(f), &ClientId::Domain("localhost".into())).await;
    (c, ecrit)
}

/// Octets écrits par `AsyncSmtpConnection::message(m)` (lettre 0.11.24 : `ClientCodec::encode`
/// puis `ClientCodec::terminator`).
fn data(rt: &Runtime, m: &[u8]) -> Vec<u8> {
    rt.block_on(async {
        let (c, ecrit) = connexion(b"220 essai\r\n250 essai\r\n250 ok\r\n").await;
        let mut c = c.expect("connexion au flux en mémoire");
        ecrit.lock().unwrap().clear();
        c.message(m).await.expect("réponse au message");
        let v = ecrit.lock().unwrap().clone();
        v
    })
}

/// Nom du serveur de `ServerInfo` (`Display` : « nom with … »).
fn nom_serveur(si: &ServerInfo) -> String {
    let d = si.to_string();
    d.split(" with ").next().unwrap_or_default().to_owned()
}

fn w_extensions(o: &mut W, si: &ServerInfo) {
    for e in [
        Extension::EightBitMime,
        Extension::SmtpUtfEight,
        Extension::StartTls,
        Extension::Authentication(Mechanism::Plain),
        Extension::Authentication(Mechanism::Login),
        Extension::Authentication(Mechanism::Xoauth2),
    ] {
        o.b(si.supports_feature(e));
    }
}

/// Lecture par lettre d'un flux : accueil et réponse à EHLO (`connect_with_transport`), puis la
/// réponse suivante (`read_response`).
fn lire(rt: &Runtime, lu: &[u8], o: &mut W) {
    rt.block_on(async {
        let (c, _) = connexion(lu).await;
        match c {
            Err(e) => {
                o.t(0).x(e.to_string().as_bytes());
            }
            Ok(mut c) => {
                o.t(1).x(nom_serveur(c.server_info()).as_bytes());
                w_extensions(o, c.server_info());
                match c.read_response().await {
                    Ok(r) => {
                        o.t(1).t(r.code()).t(r.message().count());
                        for l in r.message() {
                            o.x(l.as_bytes());
                        }
                    }
                    Err(e) => {
                        o.t(0).x(e.to_string().as_bytes());
                    }
                }
            }
        }
    })
}

const LIGNES: [&str; 46] = [
    "250 OK\r\n", "250-essai\r\n", "250 8BITMIME\r\n", "250-AUTH PLAIN LOGIN\r\n", "250-STARTTLS\r\n", "550 5.1.1 non\r\n",
    "550-5.1.1 a\r\n", "421 4.3.0 occupé\r\n", "354 suite\r\n", "334 VXNlcm5hbWU6\r\n", "250 SMTPUTF8\r\n", "250-  \r\n",
    "250-\r\n", "220 \r\n", "2", "25", "250", "250 ", "250 x", "250 x\r", "x50 x\r\n", "260 a\r\n", "250\u{3000}x\r\n",
    "250-AUTH XOAUTH2 CRAM-MD5\r\n", "250 é\r\n", "550 5.1.1  b\r\n",
    // lettre 0.11.24 : texte facultatif après le code, LF nu au milieu d'une ligne, ligne de blancs
    "250\r\n", "550\r\n", "250\r", "250x\r\n", "250\n", "250-a\n", "250 b\n", "250 \r\r\n", "250-\t\r\n",
    "250-   \r\n", "250-AUTH\u{3000}PLAIN\r\n", "251 b\r\n", "250-8BITMIME\r\n", "c\r\n",
    // lettre 0.11.26 : mots-clés et mécanismes lus sans tenir compte de la casse
    "250-starttls\r\n", "250 Auth plain\r\n", "250-auth Login xoauth2\r\n", "250 8bitmime\r\n", "250-SmtpUtf8\r\n",
    "250-StartTLS\r\n",
];

/// Réponses d'un flux pour `lire` : lignes de `LIGNES`, lignes longues (lettre 0.11.24 n'a plus
/// de borne de 1000 octets par ligne), réponses de plus de 100 000 octets, UTF-8 invalide,
/// flux coupé.
fn reponse_flux(g: &mut Rng) -> Vec<u8> {
    let mut v: Vec<u8> = Vec::new();
    match g.below(12) {
        0 => {
            // ligne longue : sous la borne de la réponse, ou au-delà
            // (les réponses de près de 100 000 octets restent rares : taille du corpus)
            let n = if g.chance(1, 25) {
                *g.pick(&[99_990usize, 99_994, 99_995, 99_996, 100_000, 150_000])
            } else {
                *g.pick(&[999usize, 1000, 1001, 1500, 5000])
            };
            v.extend_from_slice(if g.chance(1, 2) { b"250 " } else { b"250-" });
            v.extend(std::iter::repeat(b'x').take(n));
            if g.chance(4, 5) {
                v.extend_from_slice(b"\r\n");
            }
            if g.chance(1, 2) {
                v.extend_from_slice(b"250 fin\r\n");
            }
        }
        1 => {
            // beaucoup de lignes courtes (0.11.23 relisait tout après chaque ligne)
            let n = if g.chance(1, 25) { *g.pick(&[14_284usize, 14_285, 14_286, 20_000]) } else { *g.pick(&[10usize, 1000]) };
            for _ in 0..n {
                v.extend_from_slice(b"250-a\r\n");
            }
            v.extend_from_slice(b"250 b\r\n");
        }
        2 => {
            // UTF-8 invalide
            v.extend_from_slice(b"250-");
            v.extend_from_slice(g.pick(&[&b"\xff"[..], b"\xc3", b"\xc3(", b"\xe2\x82", b"\xe0\x80\x80", b"\xed\xa0\x80", b"\xf0\x9f\x98", b"\xf4\x90\x80\x80", b"\xc0\xaf"]));
            v.extend_from_slice(b"x\r\n250 8BITMIME\r\n");
        }
        3 => {
            // ligne faite de blancs, ligne vide, réponse sans texte
            v.extend_from_slice(g.pick(&[&b"250-essai\r\n250-   \r\n250 8BITMIME\r\n"[..], b"250-essai\r\n250 \r\r\n", b"250\r\n",
                b"250-essai\r\n250\r\n", b"250-essai\r\n250-\t \r\n250-\r\n250 STARTTLS\r\n", b"250 \r\n"]));
        }
        _ => {
            let n = g.below(5) + 1;
            for _ in 0..n {
                v.extend_from_slice(g.pick(&LIGNES).as_bytes());
            }
            if g.chance(1, 5) {
                v.extend_from_slice(gen::chaine(g, 6).as_bytes());
            }
        }
    }
    v
}

pub fn mail<O: Write>(c: &mut Corpus<O>) {
    let rt = tokio::runtime::Builder::new_current_thread().build().expect("tokio");
    let mut g = Rng(0x0_3A11);
    for _ in 0..5000 {
        let s = if g.chance(1, 6) { gen::chaine(&mut g, 14) } else { adresse(&mut g) };
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        match s.parse::<Mailbox>() {
            Ok(m) => {
                o.t(1);
                w_mbox(&mut o, &m);
            }
            Err(e) => {
                o.t(0).x(e.to_string().as_bytes());
            }
        }
        match s.parse::<Mailboxes>() {
            Ok(v) => {
                o.t(1).t(v.iter().count());
                for m in v.iter() {
                    w_mbox(&mut o, m);
                }
            }
            Err(e) => {
                o.t(0).x(e.to_string().as_bytes());
            }
        }
        c.case("st_mail_mbox", &i, &o);
    }
    // Tabulations près du pli (EmailWriter d'email-encoding 0.4.3 : pas de ligne faite de blancs).
    let titres = ["Station de RTK Community Base", "Station : mot de passe oublié", "", "T", "Station de RTK Community é «x» très long nom de station pour plier l'en-tête",
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA \t BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB \t",
        "\t BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB", "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA \t\t \t BB",
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\t", "a \t b \t c \t d \t e \t f \t g \t h \t i \t j \t k \t l \t m \t n \t o \t p \t q \t r"];
    for k in 0..4000 {
        let from = if g.chance(3, 4) { (*g.pick(&ADR)).to_string() } else { adresse(&mut g) };
        let to = match g.below(4) {
            0 => "proprio@exemple.fr, aide@exemple.fr".to_string(),
            1 => (0..g.below(4)).map(|_| adresse(&mut g)).collect::<Vec<_>>().join(","),
            2 => (*g.pick(&ADR)).to_string(),
            _ => format!("{} , {}", g.pick(&ADR), g.pick(&ADR)),
        };
        let title = if g.chance(1, 5) { gen::chaine(&mut g, 30) } else { (*g.pick(&titres)).to_string() };
        let body = match g.below(6) {
            0 => gen::chaine(&mut g, 200),
            1 => "x".repeat(g.below(300) as usize),
            2 => format!("[CRITIQUE] {}", "mesure é = 3 ; ".repeat(g.below(20) as usize)),
            3 => (0..g.below(40)).map(|_| *g.pick(&["a ", "é", "=", " ", "\t", "\n", "\r\n", "\r", ".", "\n.", "中", "😀", "x", "    ", "\r.", "\r\r\n"])).collect(),
            4 => format!("Une réinitialisation du mot de passe a été demandée depuis 127.0.0.1.\n\nPour choisir :\nhttp://127.0.0.1:{}/#reinitialiser={:048x}\n", g.below(65536), g.next()),
            _ => (0..g.below(200)).map(|_| (0x20 + g.below(0x5f) as u8) as char).collect(),
        };
        let ev = *g.pick(&["raised", "test", "resolved", "reset", "start"]);
        let lv = *g.pick(&["info", "warning", "critical"]);
        let key = *g.pick(&["temp", "securite", "input:base", "é"]);
        let at = "2026-11-21T10:32:58Z";
        let secs = if k % 7 == 0 { g.below(1u64 << 35) } else { 1_700_000_000 + g.below(400_000_000) };
        let date = SystemTime::UNIX_EPOCH + Duration::from_secs(secs);
        let mut i = W::new();
        i.x(from.as_bytes()).x(to.as_bytes()).x(title.as_bytes()).x(body.as_bytes()).x(ev.as_bytes());
        i.x(lv.as_bytes()).x(key.as_bytes()).x(at.as_bytes()).t(secs);
        let mut o = W::new();
        match build(&from, &to, &title, &body, ev, lv, key, at, date) {
            Ok(m) => {
                let env = m.envelope();
                o.t(1).x(&m.formatted());
                match env.from() {
                    Some(a) => o.x(a.to_string().as_bytes()),
                    None => o.none(),
                };
                o.t(env.to().len());
                for a in env.to() {
                    o.x(a.to_string().as_bytes());
                }
                let na = env.from().into_iter().chain(env.to().iter()).any(|a| !a.to_string().is_ascii());
                o.b(na);
                o.x(&data(&rt, &m.formatted()));
            }
            Err(e) => {
                o.t(0).x(e.as_bytes());
            }
        }
        c.case("st_mail_build", &i, &o);
    }
    // Réponses SMTP : lecture en flux, message joint, extensions (lettre 0.11.24 passe une ligne
    // faite de blancs, 0.11.23 paniquait).
    for _ in 0..6000 {
        let n = g.below(5) + 1;
        let mut s: String = (0..n).map(|_| *g.pick(&LIGNES)).collect();
        if g.chance(1, 5) {
            s.push_str(&gen::chaine(&mut g, 6));
        }
        if g.chance(1, 8) {
            s = gen::chaine(&mut g, 10) + "\r\n";
        }
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        match rsp::parse_response(&s) {
            Ok((_, r)) => {
                o.t(1).t(r.code()).t(r.message().count());
                for l in r.message() {
                    o.x(l.as_bytes());
                }
                o.x(rsp::message_joined(&r).as_bytes()).x(rsp::code_error(&r).as_bytes());
                match ServerInfo::from_response(&r) {
                    Err(_) => {
                        o.t(1);
                    }
                    Ok(si) => {
                        o.t(0);
                        w_extensions(&mut o, &si);
                    }
                }
            }
            Err(nom::Err::Incomplete(_)) => {
                o.t(2);
            }
            Err(nom::Err::Error(e)) | Err(nom::Err::Failure(e)) => {
                o.t(0).x(e.to_string().as_bytes());
            }
        }
        c.case("st_smtp_resp", &i, &o);
    }
    // Lecture d'un flux par lettre (read_response 0.11.24) : accueil, EHLO, réponse suivante.
    for k in 0..3000 {
        let mut s: Vec<u8> = Vec::new();
        if k % 3 == 0 {
            s.extend(reponse_flux(&mut g));
        } else {
            s.extend_from_slice(g.pick(&[&b"220 essai ESMTP\r\n"[..], b"220\r\n", b"220-a\r\n220 b\r\n", b"220 a\n220 b\r\n"]));
        }
        if k % 3 != 2 {
            s.extend(reponse_flux(&mut g));
        } else {
            s.extend_from_slice(b"250-essai\r\n250 8BITMIME\r\n");
        }
        if g.chance(3, 4) {
            s.extend(reponse_flux(&mut g));
        }
        let mut i = W::new();
        i.x(&s);
        let mut o = W::new();
        lire(&rt, &s, &mut o);
        c.case("st_smtp_read", &i, &o);
    }
    // Données du message (ClientCodec 0.11.24) : un point après un CR ou un LF nus est doublé ;
    // la fin n'ajoute pas de ligne vide après un CRLF final.
    for _ in 0..3000 {
        let n = g.below(30);
        let mut m: Vec<u8> = Vec::new();
        for _ in 0..n {
            m.extend_from_slice(g.pick(&[&b"a"[..], b".", b".", b"\r", b"\n", b"\r\n", b"..", b"\n.", b"\r.", b"\r\n.", b"x", b"\xc3\xa9", b"\xff", b" ", b"\0"]));
        }
        let mut i = W::new();
        i.x(&m);
        let mut o = W::new();
        o.x(&data(&rt, &m));
        c.case("st_smtp_data", &i, &o);
    }
    // Affichage et en-tête de boîtes à nom quelconque (`Mailbox::new`) : CR et LF du nom écrits
    // en espace (lettre 0.11.24, 0.11.23 paniquait), tabulations près du pli (email-encoding
    // 0.4.3).
    let emails = ["kayo@example.com", "a@b.c", "\"a b\"@c.d", "été@exemple.fr", "x@[127.0.0.1]"];
    for _ in 0..3000 {
        let k = g.below(3) + 1;
        let mut i = W::new();
        let mut v = Vec::new();
        i.t(k);
        for _ in 0..k {
            let name: Option<String> = g.chance(4, 5).then(|| {
                let n = g.below(30);
                (0..n).map(|_| *g.pick(&["Foo", "Bar", "\r", "\n", "\r\n", " ", "\t", "\"", "\\", "é", ",", "(", "x", "AAAAAAAAAAAAAAAAAAAA", " \t "])).collect()
            });
            let e = *g.pick(&emails);
            match &name {
                Some(n) => i.x(n.as_bytes()),
                None => i.none(),
            };
            i.x(e.as_bytes());
            v.push(Mailbox::new(name, e.parse::<Address>().expect("adresse")));
        }
        let mut o = W::new();
        o.x(v[0].to_string().as_bytes());
        let mbs: Mailboxes = v.into_iter().collect();
        o.x(mbs.to_string().as_bytes());
        let mut h = Headers::new();
        h.set(To::from(mbs));
        o.x(h.to_string().as_bytes());
        c.case("st_mail_display", &i, &o);
    }
    // Défis de AUTH LOGIN (décodés).
    let cr = Credentials::new("compte".into(), "secret".into());
    for _ in 0..1500 {
        let s = if g.chance(1, 2) {
            (*g.pick(&["Username:", "username", "User Name", "User Name\0", "PASSWORD:", "password\0", "Password", "Pass", "user name ", "USERNAME:"])).to_string()
        } else {
            gen::chaine(&mut g, 10)
        };
        let mut i = W::new();
        i.x(s.as_bytes());
        let mut o = W::new();
        match Mechanism::Login.response(&cr, Some(&s)) {
            Ok(v) if v == "compte" => o.t(0),
            Ok(_) => o.t(1),
            Err(e) => o.t(-1).x(e.to_string().as_bytes()),
        };
        c.case("st_smtp_login", &i, &o);
    }
}

//! Hatanaka : Compact RINEX 3.0 (CRINEX), compression sans perte des fichiers d'observations
//! RINEX 3.x et 4.x, format de diffusion de l'IGS (`…_MO.crx.gz`, environ trois fois plus petit
//! que le RINEX compressé seul).
//!
//! Règles (Hatanaka, « A Compression Format and Tools for GNSS Observation Data », GSI ; même
//! résultat, octet pour octet hors ligne `CRINEX PROG / DATE`, que RNX2CRX 4.1.0) :
//! - l'en-tête RINEX est recopié tel quel, précédé de `CRINEX VERS / TYPE` et
//!   `CRINEX PROG / DATE` ;
//! - ligne d'époque : les 41 premiers caractères suivis de la liste des satellites (trois
//!   caractères chacun), en différence de texte avec l'époque précédente (caractère inchangé →
//!   espace, caractère devenu espace → `&`, espaces finales retirées) ; une ligne qui commence par
//!   `>` réinitialise tout ;
//! - décalage d'horloge du récepteur sur sa propre ligne, en 10⁻¹² s, différences d'ordre 3 ;
//! - une ligne par satellite : chaque valeur en millièmes, `3&valeur` au départ d'une série puis
//!   différences jusqu'à l'ordre 3, rien pour une valeur absente (la série s'arrête) ; après la
//!   N-ième espace, les indicateurs LLI et force du signal de tous les types, en différence de
//!   texte avec l'époque précédente du même satellite (`&` partout au départ) ;
//! - époque d'événement (indicateur > 1) : recopiée avec ses lignes, l'époque suivante repart de
//!   zéro.

use std::collections::HashMap;

/// Ordre des différences (celui de RNX2CRX 4).
const ORDER: usize = 3;

#[derive(Debug, thiserror::Error)]
#[error("Hatanaka, ligne {line} : {msg}")]
pub struct CrxError {
    pub line: usize,
    pub msg: String,
}

fn err<T>(line: usize, msg: impl Into<String>) -> Result<T, CrxError> {
    Err(CrxError {
        line,
        msg: msg.into(),
    })
}

/// Série numérique : dernière valeur et ses différences, ordre montant jusqu'à `max`.
#[derive(Clone, Debug)]
struct Series {
    d: [i64; 10],
    n: usize,
    max: usize,
}

impl Series {
    fn start(v: i64, max: usize) -> Self {
        let mut d = [0; 10];
        d[0] = v;
        Series { d, n: 0, max }
    }

    /// Compression : nouvelle valeur → différence à écrire.
    fn push(&mut self, v: i64) -> i64 {
        let n = (self.n + 1).min(self.max);
        let mut nd = [0; 10];
        nd[0] = v;
        for k in 1..=n {
            nd[k] = nd[k - 1].wrapping_sub(self.d[k - 1]);
        }
        self.d = nd;
        self.n = n;
        nd[n]
    }

    /// Décompression : différence lue → valeur.
    fn apply(&mut self, diff: i64) -> i64 {
        let n = (self.n + 1).min(self.max);
        let mut nd = [0; 10];
        nd[n] = diff;
        for k in (0..n).rev() {
            nd[k] = nd[k + 1].wrapping_add(self.d[k]);
        }
        self.d = nd;
        self.n = n;
        nd[0]
    }
}

/// Différence de texte : inchangé → espace, devenu espace → `&`, espaces finales retirées.
fn text_diff(new: &[u8], old: &[u8]) -> String {
    let n = new.len().max(old.len());
    let mut out = Vec::with_capacity(n);
    for i in 0..n {
        let a = new.get(i).copied().unwrap_or(b' ');
        let b = old.get(i).copied().unwrap_or(b' ');
        out.push(if a == b {
            b' '
        } else if a == b' ' {
            b'&'
        } else {
            a
        });
    }
    while out.last() == Some(&b' ') {
        out.pop();
    }
    String::from_utf8_lossy(&out).into_owned()
}

/// Inverse de [`text_diff`] : espace → ancien caractère, `&` → espace.
fn text_apply(diff: &[u8], old: &[u8]) -> Vec<u8> {
    let n = diff.len().max(old.len());
    (0..n)
        .map(|i| match diff.get(i) {
            Some(b'&') => b' ',
            Some(b' ') | None => old.get(i).copied().unwrap_or(b' '),
            Some(&c) => c,
        })
        .collect()
}

/// « 22314152.540 » → 22314152540 (`decimals` chiffres après la virgule).
fn parse_fixed(s: &str, decimals: usize, line: usize) -> Result<i64, CrxError> {
    let t = s.trim();
    let (int, frac) = t.split_once('.').unwrap_or((t, ""));
    if frac.len() > decimals || !frac.bytes().all(|c| c.is_ascii_digit()) {
        return err(line, format!("valeur illisible « {t} »"));
    }
    let neg = int.starts_with('-');
    let int = int.trim_start_matches(['-', '+']);
    if !int.bytes().all(|c| c.is_ascii_digit()) {
        return err(line, format!("valeur illisible « {t} »"));
    }
    let mut digits = String::with_capacity(int.len() + decimals);
    digits.push_str(int);
    digits.push_str(frac);
    digits.extend(std::iter::repeat_n('0', decimals - frac.len()));
    let v: i64 = digits
        .parse()
        .or_else(|_| err(line, format!("valeur hors limites « {t} »")))?;
    Ok(if neg { -v } else { v })
}

/// 22314152540 → «   22314152.540 » sur `width` caractères.
fn format_fixed(v: i64, decimals: u32, width: usize) -> String {
    let p = 10i64.pow(decimals);
    let a = v.unsigned_abs();
    let s = format!(
        "{}{}.{:0w$}",
        if v < 0 { "-" } else { "" },
        a / p as u64,
        a % p as u64,
        w = decimals as usize
    );
    format!("{s:>width$}")
}

/// Nombre de types d'observation par système, lus dans l'en-tête.
fn obs_types(header: &[&str]) -> HashMap<u8, usize> {
    let mut m = HashMap::new();
    for l in header {
        if l.get(60..)
            .is_some_and(|x| x.starts_with("SYS / # / OBS TYPES"))
        {
            let b = l.as_bytes();
            // `get` : un caractère multi-octet à cheval sur la colonne ne fait pas paniquer.
            if b[0] != b' ' {
                if let Some(Ok(n)) = l.get(3..6).map(|x| x.trim().parse::<usize>()) {
                    m.insert(b[0], n);
                }
            }
        }
    }
    m
}

/// Compresse un fichier d'observations RINEX 3.x ou 4.x. `program` et `date` (« 06-Nov-26
/// 16:25 », UTC) vont dans la ligne `CRINEX PROG / DATE`.
pub fn compress(rnx: &str, program: &str, date: &str) -> Result<String, CrxError> {
    let mut c = Compressor::new(program, date);
    for l in rnx.lines() {
        c.push_line(l)?;
    }
    c.finish()
}

struct SatState {
    vals: Vec<Option<Series>>,
    flags: Vec<u8>,
}

/// Compression ligne à ligne, mémoire bornée par une époque (fichiers quotidiens à 1 s).
pub struct Compressor {
    program: String,
    date: String,
    line_no: usize,
    started: bool,
    in_header: bool,
    types: HashMap<u8, usize>,
    /// Époque en cours de lecture : ligne d'époque, lignes de satellites attendues.
    epoch: Option<(String, usize, usize)>,
    body: Vec<String>,
    /// Lignes d'événement restant à recopier.
    event_left: usize,
    prev_text: Option<Vec<u8>>,
    clock: Option<Series>,
    sats: HashMap<[u8; 3], SatState>,
    out: String,
}

impl Compressor {
    pub fn new(program: &str, date: &str) -> Self {
        Compressor {
            program: program.into(),
            date: date.into(),
            line_no: 0,
            started: false,
            in_header: true,
            types: HashMap::new(),
            epoch: None,
            body: Vec::new(),
            event_left: 0,
            prev_text: None,
            clock: None,
            sats: HashMap::new(),
            out: String::new(),
        }
    }

    /// Texte compressé produit jusqu'ici (vidé).
    pub fn take(&mut self) -> String {
        std::mem::take(&mut self.out)
    }

    /// Fin du fichier : rend le reste ; erreur si une époque est incomplète.
    pub fn finish(mut self) -> Result<String, CrxError> {
        if self.in_header {
            return err(self.line_no, "pas de « END OF HEADER »");
        }
        if self.epoch.is_some() || self.event_left > 0 {
            return err(self.line_no, "dernière époque tronquée");
        }
        Ok(self.take())
    }

    pub fn push_line(&mut self, raw: &str) -> Result<(), CrxError> {
        self.line_no += 1;
        let ln = self.line_no;
        let l = raw.trim_end();
        if !self.started {
            let version: f64 = l.get(..9).unwrap_or("").trim().parse().unwrap_or(0.0);
            if !(3.0..5.0).contains(&version) || l.get(20..21) != Some("O") {
                return err(ln, "RINEX d'observations 3.x ou 4.x attendu");
            }
            self.started = true;
            self.out.push_str(&format!(
                "{:<20}{:<40}{:<20}\n",
                "3.0", "COMPACT RINEX FORMAT", "CRINEX VERS   / TYPE"
            ));
            self.out.push_str(&format!(
                "{:<40.40}{:<20.20}CRINEX PROG / DATE\n",
                self.program, self.date
            ));
        }
        if self.in_header {
            if l.get(60..)
                .is_some_and(|x| x.starts_with("SYS / # / OBS TYPES"))
            {
                let b = l.as_bytes();
                if b[0] != b' ' {
                    if let Some(Ok(n)) = l.get(3..6).map(|x| x.trim().parse::<usize>()) {
                        self.types.insert(b[0], n);
                    }
                }
            }
            if l.get(60..).is_some_and(|x| x.starts_with("END OF HEADER")) {
                self.in_header = false;
            }
            self.out.push_str(l);
            self.out.push('\n');
            return Ok(());
        }
        if self.event_left > 0 {
            self.out.push_str(l);
            self.out.push('\n');
            self.event_left -= 1;
            return Ok(());
        }
        if let Some((_, _, need)) = &self.epoch {
            self.body.push(l.to_string());
            if self.body.len() == *need {
                let (ep, eln, _) = self.epoch.take().unwrap_or_default();
                let body = std::mem::take(&mut self.body);
                self.epoch_out(&ep, eln, &body)?;
            }
            return Ok(());
        }
        if l.is_empty() {
            return Ok(());
        }
        if !l.starts_with('>') || l.len() < 35 {
            return err(ln, "ligne d'époque attendue");
        }
        let flag = l.as_bytes()[31];
        let n: usize = l
            .get(32..35)
            .and_then(|x| x.trim().parse().ok())
            .map_or_else(|| err(ln, "nombre de satellites illisible"), Ok)?;
        if (b'2'..=b'6').contains(&flag) {
            // Événement : recopié, puis tout repart de zéro.
            self.out.push_str(l);
            self.out.push('\n');
            self.event_left = n;
            self.prev_text = None;
            return Ok(());
        }
        if !matches!(flag, b'0' | b'1') {
            return err(ln, "indicateur d'époque inconnu");
        }
        if n == 0 {
            return self.epoch_out(l, ln, &[]);
        }
        self.epoch = Some((l.to_string(), ln, n));
        Ok(())
    }

    fn epoch_out(&mut self, l: &str, ln: usize, body: &[String]) -> Result<(), CrxError> {
        let n = body.len();
        let mut text: Vec<u8> = l.as_bytes()[..l.len().min(41)].to_vec();
        text.resize(41, b' ');
        for s in body {
            let b = s.as_bytes();
            if b.len() < 3 {
                return err(ln, "ligne de satellite trop courte");
            }
            text.extend_from_slice(&b[..3]);
        }
        if self.prev_text.is_none() {
            let t = String::from_utf8_lossy(&text);
            self.out.push_str(t.trim_end());
            self.sats.clear();
            self.clock = None;
        } else {
            let d = text_diff(&text, self.prev_text.as_deref().unwrap_or(&[]));
            self.out.push_str(&d);
        }
        self.out.push('\n');
        self.prev_text = Some(text);
        // Horloge du récepteur (colonnes 42 à 56).
        let clk = l.get(41..).map(str::trim).filter(|x| !x.is_empty());
        match clk {
            Some(c) => {
                let v = parse_fixed(c, 12, ln)?;
                match self.clock.as_mut() {
                    Some(s) => self.out.push_str(&s.push(v).to_string()),
                    None => {
                        self.out.push_str(&format!("{ORDER}&{v}"));
                        self.clock = Some(Series::start(v, ORDER));
                    }
                }
            }
            None => self.clock = None,
        }
        self.out.push('\n');
        let mut next: HashMap<[u8; 3], SatState> = HashMap::with_capacity(n);
        for (k, s) in body.iter().enumerate() {
            let b = s.as_bytes();
            let id = [b[0], b[1], b[2]];
            let Some(&nt) = self.types.get(&b[0]) else {
                return err(ln + 1 + k, "système absent de l'en-tête");
            };
            let mut st = self.sats.remove(&id);
            let fresh = st.is_none();
            let mut vals: Vec<Option<Series>> = Vec::with_capacity(nt);
            let mut fields: Vec<String> = Vec::with_capacity(nt);
            let mut flags: Vec<u8> = Vec::with_capacity(2 * nt);
            for t in 0..nt {
                let at = 3 + 16 * t;
                let f = s.get(at..(at + 14).min(s.len())).unwrap_or("");
                let prev = st
                    .as_mut()
                    .and_then(|x| x.vals.get_mut(t))
                    .and_then(Option::take);
                if f.trim().is_empty() {
                    fields.push(String::new());
                    vals.push(None);
                } else {
                    let v = parse_fixed(f, 3, ln + 1 + k)?;
                    match prev {
                        Some(mut p) => {
                            fields.push(p.push(v).to_string());
                            vals.push(Some(p));
                        }
                        None => {
                            fields.push(format!("{ORDER}&{v}"));
                            vals.push(Some(Series::start(v, ORDER)));
                        }
                    }
                }
                flags.push(b.get(at + 14).copied().unwrap_or(b' '));
                flags.push(b.get(at + 15).copied().unwrap_or(b' '));
            }
            let fd = if fresh {
                flags
                    .iter()
                    .map(|&c| if c == b' ' { '&' } else { c as char })
                    .collect()
            } else {
                text_diff(
                    &flags,
                    st.as_ref().map(|x| x.flags.as_slice()).unwrap_or(&[]),
                )
            };
            let mut line = fields.join(" ");
            if !fd.is_empty() {
                line.push(' ');
                line.push_str(&fd);
            }
            self.out.push_str(line.trim_end());
            self.out.push('\n');
            next.insert(id, SatState { vals, flags });
        }
        self.sats = next;
        Ok(())
    }
}

/// Écrit du CRINEX à partir du RINEX qu'on lui écrit (ligne à ligne) ; [`CrxWriter::finish`]
/// rend l'écrivain intérieur.
pub struct CrxWriter<W: std::io::Write> {
    inner: W,
    c: Compressor,
    pending: Vec<u8>,
}

impl<W: std::io::Write> CrxWriter<W> {
    pub fn new(inner: W, program: &str, date: &str) -> Self {
        CrxWriter {
            inner,
            c: Compressor::new(program, date),
            pending: Vec::new(),
        }
    }

    pub fn finish(mut self) -> std::io::Result<W> {
        if !self.pending.is_empty() {
            let l = String::from_utf8_lossy(&std::mem::take(&mut self.pending)).into_owned();
            self.c.push_line(&l).map_err(std::io::Error::other)?;
        }
        let rest = self.c.finish().map_err(std::io::Error::other)?;
        self.inner.write_all(rest.as_bytes())?;
        self.inner.flush()?;
        Ok(self.inner)
    }
}

impl<W: std::io::Write> std::io::Write for CrxWriter<W> {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        let mut start = 0;
        for (i, &b) in buf.iter().enumerate() {
            if b == b'\n' {
                self.pending.extend_from_slice(&buf[start..i]);
                let l = String::from_utf8_lossy(&self.pending).into_owned();
                self.pending.clear();
                self.c.push_line(&l).map_err(std::io::Error::other)?;
                start = i + 1;
            }
        }
        self.pending.extend_from_slice(&buf[start..]);
        let out = self.c.take();
        if !out.is_empty() {
            self.inner.write_all(out.as_bytes())?;
        }
        Ok(buf.len())
    }

    fn flush(&mut self) -> std::io::Result<()> {
        self.inner.flush()
    }
}

/// Décompresse un fichier CRINEX 3.0 en RINEX 3.x ou 4.x (lignes sans espaces finales ; valeurs
/// au format F14.3, horloge en F15.12).
pub fn decompress(crx: &str) -> Result<String, CrxError> {
    decompress_limited(crx, usize::MAX)
}

/// Variante destinée aux diagnostics bornés : refuse avant de dépasser la taille de sortie.
/// Le demandeur borne séparément l'entrée et son nombre de lignes.
pub fn decompress_limited(crx: &str, limit: usize) -> Result<String, CrxError> {
    fn line(out: &mut String, value: &str, number: usize, limit: usize) -> Result<(), CrxError> {
        if out.len().saturating_add(value.len()).saturating_add(1) > limit {
            return err(number, "décompression CRINEX : limite de sortie dépassée");
        }
        out.push_str(value);
        out.push('\n');
        Ok(())
    }
    let lines: Vec<&str> = crx.lines().collect();
    if lines.len() < 3 || !lines[0].starts_with("3.0") || !lines[0].contains("CRINEX VERS") {
        return err(1, "CRINEX 3.0 attendu");
    }
    let Some(eoh) = lines
        .iter()
        .position(|l| l.get(60..).is_some_and(|x| x.starts_with("END OF HEADER")))
    else {
        return err(0, "pas de « END OF HEADER »");
    };
    // Les deux premières lignes sont celles du CRINEX : la fin d'en-tête RINEX vient après.
    if eoh < 2 {
        return err(eoh + 1, "« END OF HEADER » dans l'en-tête CRINEX");
    }
    let types = obs_types(&lines[2..eoh]);
    let mut out = String::with_capacity(crx.len().saturating_mul(4).min(limit));
    for l in &lines[2..=eoh] {
        line(&mut out, l, 0, limit)?;
    }
    struct Sat {
        vals: Vec<Option<Series>>,
        flags: Vec<u8>,
    }
    let mut text: Option<Vec<u8>> = None;
    let mut clock: Option<Series> = None;
    let mut sats: HashMap<[u8; 3], Sat> = HashMap::new();
    let mut i = eoh + 1;
    while i < lines.len() {
        let l = lines[i];
        let ln = i + 1;
        i += 1;
        if l.starts_with('&') {
            continue; // ligne d'échappement réservée
        }
        let full = l.starts_with('>');
        if full && l.len() >= 35 && (b'2'..=b'6').contains(&l.as_bytes()[31]) {
            let n: usize = l
                .get(32..35)
                .and_then(|x| x.trim().parse().ok())
                .map_or_else(|| err(ln, "nombre de lignes de l'événement illisible"), Ok)?;
            line(&mut out, l, ln, limit)?;
            for _ in 0..n {
                let Some(x) = lines.get(i) else {
                    return err(i + 1, "événement tronqué");
                };
                line(&mut out, x, i + 1, limit)?;
                i += 1;
            }
            text = None;
            continue;
        }
        let t = if full {
            sats.clear();
            clock = None;
            l.as_bytes().to_vec()
        } else {
            match &text {
                Some(old) => text_apply(l.as_bytes(), old),
                None => return err(ln, "époque différentielle sans époque de départ"),
            }
        };
        if t.len() < 35 {
            return err(ln, "ligne d'époque trop courte");
        }
        let n: usize = String::from_utf8_lossy(&t[32..35])
            .trim()
            .parse()
            .or_else(|_| err(ln, "nombre de satellites illisible"))?;
        let ids: Vec<[u8; 3]> = (0..n)
            .map(|k| {
                let at = 41 + 3 * k;
                let mut id = [b' '; 3];
                for (j, c) in id.iter_mut().enumerate() {
                    *c = t.get(at + j).copied().unwrap_or(b' ');
                }
                id
            })
            .collect();
        // Horloge.
        let Some(cl) = lines.get(i) else {
            return err(ln + 1, "ligne d'horloge absente");
        };
        i += 1;
        let clk = if cl.trim().is_empty() {
            clock = None;
            None
        } else if let Some((m, v)) = cl.split_once('&') {
            let m: usize = m.parse().or_else(|_| err(ln + 1, "ordre illisible"))?;
            let v: i64 = v
                .trim()
                .parse()
                .or_else(|_| err(ln + 1, "horloge illisible"))?;
            clock = Some(Series::start(v, m.clamp(1, 9)));
            Some(v)
        } else {
            let d: i64 = cl
                .trim()
                .parse()
                .or_else(|_| err(ln + 1, "horloge illisible"))?;
            match clock.as_mut() {
                Some(s) => Some(s.apply(d)),
                None => return err(ln + 1, "différence d'horloge sans départ"),
            }
        };
        let mut epoch = String::from_utf8_lossy(&t[..t.len().min(41)])
            .trim_end()
            .to_string();
        if let Some(v) = clk {
            epoch = format!("{epoch:<41}{}", format_fixed(v, 12, 15));
        }
        line(&mut out, &epoch, ln, limit)?;
        let mut next: HashMap<[u8; 3], Sat> = HashMap::with_capacity(n);
        for id in ids {
            let Some(dl) = lines.get(i) else {
                return err(i + 1, "ligne de satellite absente");
            };
            let dn = i + 1;
            i += 1;
            let Some(&nt) = types.get(&id[0]) else {
                return err(dn, "système absent de l'en-tête");
            };
            let mut st = sats.remove(&id);
            // Les N premières espaces séparent les valeurs ; la suite est le texte des indicateurs.
            let mut rest = *dl;
            let mut fields: Vec<&str> = Vec::with_capacity(nt);
            for _ in 0..nt {
                match rest.find(' ') {
                    Some(p) => {
                        fields.push(&rest[..p]);
                        rest = &rest[p + 1..];
                    }
                    None => {
                        fields.push(rest);
                        rest = "";
                    }
                }
            }
            let old_flags = match &st {
                Some(x) => x.flags.clone(),
                None => vec![b' '; 2 * nt],
            };
            let mut flags = text_apply(rest.as_bytes(), &old_flags);
            flags.resize(2 * nt, b' ');
            let mut vals: Vec<Option<Series>> = Vec::with_capacity(nt);
            let mut rec = String::from_utf8_lossy(&id).into_owned();
            for (t, f) in fields.iter().enumerate() {
                let prev = st
                    .as_mut()
                    .and_then(|x| x.vals.get_mut(t))
                    .and_then(Option::take);
                let v = if f.is_empty() {
                    vals.push(None);
                    None
                } else if let Some((m, v)) = f.split_once('&') {
                    let m: usize = m.parse().or_else(|_| err(dn, "ordre illisible"))?;
                    let v: i64 = v
                        .parse()
                        .or_else(|_| err(dn, format!("valeur illisible « {f} »")))?;
                    vals.push(Some(Series::start(v, m.clamp(1, 9))));
                    Some(v)
                } else {
                    let d: i64 = f
                        .parse()
                        .or_else(|_| err(dn, format!("valeur illisible « {f} »")))?;
                    let Some(mut p) = prev else {
                        return err(dn, "différence sans départ de série");
                    };
                    let v = p.apply(d);
                    vals.push(Some(p));
                    Some(v)
                };
                match v {
                    Some(v) => rec.push_str(&format_fixed(v, 3, 14)),
                    None => rec.push_str(&" ".repeat(14)),
                }
                rec.push(flags[2 * t] as char);
                rec.push(flags[2 * t + 1] as char);
            }
            line(&mut out, rec.trim_end(), dn, limit)?;
            next.insert(id, Sat { vals, flags });
        }
        sats = next;
        text = Some(t);
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::products::{write_rinex_obs, RinexObsHeader};
    use crate::sim::{SimConfig, SimWorld};

    fn sample(version: f64) -> String {
        let mut w = SimWorld::new(SimConfig {
            duration_s: 120.0,
            interval_s: 1.0,
            slip_every_s: Some(40.0),
            seed: 5,
            ..Default::default()
        });
        let epochs = w.generate();
        let mut types = std::collections::HashMap::new();
        for e in &epochs {
            for so in &e.sats {
                let t: &mut Vec<String> = types.entry(so.sat.sys).or_default();
                for sg in &so.signals {
                    for (k, p) in [
                        ('C', sg.code.is_some()),
                        ('L', sg.phase.is_some()),
                        ('D', sg.doppler.is_some()),
                        ('S', sg.cnr.is_some()),
                    ] {
                        let n = format!("{k}{}{}", sg.sig.band, sg.sig.attr);
                        if p && !t.contains(&n) {
                            t.push(n);
                        }
                    }
                }
            }
        }
        for v in types.values_mut() {
            v.sort();
        }
        let h = RinexObsHeader {
            version,
            marker: "CRX0".into(),
            obs_types: types,
            interval: Some(1.0),
            approx_xyz: Some([4_583_281.297, 385_314.209, 4_404_099.526]),
            ..Default::default()
        };
        write_rinex_obs(&h, &epochs)
    }

    /// Altère un RINEX : valeurs absentes, indicateurs LLI et force du signal, satellite qui
    /// disparaît puis revient, ordre changé, horloge du récepteur, événement, ligne courte.
    fn altere(rnx: &str) -> String {
        let mut out = Vec::new();
        let mut it = rnx.lines();
        for l in it.by_ref() {
            out.push(l.to_string());
            if l.contains("END OF HEADER") {
                break;
            }
        }
        let lines: Vec<&str> = it.collect();
        let mut i = 0;
        let mut e = 0;
        let mut r: u64 = 12345;
        let mut rnd = || {
            r = r
                .wrapping_mul(6364136223846793005)
                .wrapping_add(1442695040888963407);
            (r >> 33) % 1000
        };
        while i < lines.len() {
            let l = lines[i];
            let n: usize = l[32..35].trim().parse().unwrap();
            let mut sats: Vec<String> = lines[i + 1..i + 1 + n]
                .iter()
                .map(|s| s.to_string())
                .collect();
            i += 1 + n;
            e += 1;
            if (20..40).contains(&e) {
                sats.remove(2);
            }
            if (60..64).contains(&e) {
                sats.reverse();
            }
            for s in sats.iter_mut() {
                let mut b = s.clone().into_bytes();
                let nf = (b.len() - 3).div_ceil(16);
                b.resize(3 + 16 * nf, b' ');
                for k in 0..nf {
                    let at = 3 + 16 * k;
                    let x = rnd();
                    let filled = b[at..at + 14].iter().any(|c| *c != b' ');
                    if x < 20 {
                        b[at..at + 16].fill(b' ');
                    } else if x < 40 && filled {
                        b[at + 14] = b"1245"[(x % 4) as usize];
                    } else if x < 70 && filled {
                        b[at + 15] = b"56789"[(x % 5) as usize];
                    }
                }
                let mut t = String::from_utf8(b).unwrap().trim_end().to_string();
                if rnd() < 10 {
                    t.truncate(35);
                    t = t.trim_end().to_string();
                }
                *s = t;
            }
            let mut ep = l[..35].to_string();
            if (30..50).contains(&e) {
                ep = format!(
                    "{ep:<41}{:>15}",
                    format!("{:.12}", 0.000123456789 + 1e-9 * e as f64)
                );
            } else if e == 52 || e == 53 {
                ep = format!("{ep:<41}{:>15}", "-0.000004500000");
            }
            ep.replace_range(32..35, &format!("{:3}", sats.len()));
            out.push(ep);
            out.extend(sats);
            if e == 80 {
                out.push("> 2026 10 31 10 06 58.0000000  4  2".into());
                out.push(format!("{:<60}COMMENT", "ESSAI"));
                out.push(format!("{:<60}COMMENT", "AUTRE LIGNE"));
            }
        }
        out.join("\n") + "\n"
    }

    /// Fichiers déposés par un utilisateur : caractère multi-octet à cheval sur une colonne lue,
    /// fin d'en-tête dans les deux lignes CRINEX. Une erreur, jamais de panique (trouvé par
    /// mutation des lecteurs, audit du 10/11).
    #[test]
    fn colonnes_non_ascii_et_en_tete_tronque_refuses() {
        let tete = format!(
            "{:>9}{:11}{:<40}RINEX VERSION / TYPE\n",
            "3.05", "", "OBSERVATION DATA"
        );
        let fin = format!("{:60}END OF HEADER\n", "");
        // « é » sur les octets 2 et 3 : la colonne 3..6 commence au milieu du caractère.
        let types = format!("G é{:<56}SYS / # / OBS TYPES\n", "");
        assert_eq!(types.find("SYS").unwrap(), 60);
        let ok_types = format!("{:<60}SYS / # / OBS TYPES\n", "G    1 C1C");
        // « é » sur les octets 34 et 35 : la colonne 32..35 finit au milieu du caractère.
        let epoque = |flag: char| format!("> 2026 10 31 12 00  0.0000000  {flag} 1é\n");
        assert_eq!(epoque('0').len(), 37);
        for rnx in [
            format!("{tete}{types}{fin}"),
            format!("{tete}{ok_types}{fin}{}", epoque('0')),
            format!("{tete}{ok_types}{fin}{}", epoque('4')),
        ] {
            let _ = compress(&rnx, "test", "test");
        }
        assert!(compress(&format!("{tete}{ok_types}{fin}{}", epoque('0')), "t", "t").is_err());
        let crx_tete = format!(
            "{:<20}{:<40}CRINEX VERS   / TYPE\n{:<60}CRINEX PROG / DATE\n",
            "3.0", "COMPACT RINEX FORMAT", "test"
        );
        for crx in [
            format!("{crx_tete}{tete}{types}{fin}"),
            format!("{crx_tete}{tete}{ok_types}{fin}{}", epoque('4')),
            format!("{crx_tete}{tete}{ok_types}{fin}{}", epoque('0')),
        ] {
            let _ = decompress_limited(&crx, 1 << 20);
        }
        assert!(
            decompress(&format!("{crx_tete}{tete}{ok_types}{fin}{}", epoque('4'))).is_err(),
            "nombre de lignes de l'événement illisible"
        );
        // « END OF HEADER » dès la deuxième ligne : `lines[2..1]` paniquait.
        let court = format!(
            "{:<20}{:<40}CRINEX VERS   / TYPE\n{:60}END OF HEADER\nx\n",
            "3.0", "COMPACT RINEX FORMAT", ""
        );
        assert!(decompress(&court).is_err());
    }

    #[test]
    fn decompression_bornee_exactement() {
        let rnx = altere(&sample(4.02));
        let crx = compress(&rnx, "test", "test").unwrap();
        let expected = decompress(&crx).unwrap();
        assert_eq!(decompress_limited(&crx, expected.len()).unwrap(), expected);
        assert!(decompress_limited(&crx, expected.len() - 1).is_err());
        assert!(decompress_limited(&crx, 0).is_err());
    }

    #[test]
    fn aller_retour_rinex_4_et_3() {
        for v in [4.02, 3.05] {
            let rnx = altere(&sample(v));
            let crx = compress(&rnx, "mp-crinex 1.0", "06-Nov-26 16:25").unwrap();
            assert!(crx.len() * 3 < rnx.len(), "{} / {}", crx.len(), rnx.len());
            let back = decompress(&crx).unwrap();
            assert_eq!(back, rnx);
            assert!(crx.contains("3&"));
            assert!(crx.lines().nth(1).unwrap().ends_with("CRINEX PROG / DATE"));
        }
    }

    /// Écriture par morceaux (coupés n'importe où) : même résultat que d'un bloc.
    #[test]
    fn ecrivain_par_morceaux() {
        use std::io::Write;
        let rnx = altere(&sample(4.02));
        let whole = compress(&rnx, "p", "d").unwrap();
        let mut w = CrxWriter::new(Vec::new(), "p", "d");
        for chunk in rnx.as_bytes().chunks(777) {
            w.write_all(chunk).unwrap();
        }
        let out = w.finish().unwrap();
        assert_eq!(String::from_utf8(out).unwrap(), whole);
        // Époque tronquée : refusée à la fin.
        let cut = &rnx[..rnx.len() - 200];
        let mut w = CrxWriter::new(Vec::new(), "p", "d");
        w.write_all(cut.as_bytes()).unwrap();
        assert!(w.finish().is_err());
    }

    #[test]
    fn differences_jusqu_a_l_ordre_3() {
        let vals = [1000i64, 1010, 1030, 1070, 1150, 1310];
        let mut s = Series::start(vals[0], 3);
        let diffs: Vec<i64> = vals[1..].iter().map(|&v| s.push(v)).collect();
        // 1re, 2e puis 3e différence.
        assert_eq!(diffs, vec![10, 10, 10, 20, 40]);
        let mut d = Series::start(vals[0], 3);
        let back: Vec<i64> = diffs.iter().map(|&x| d.apply(x)).collect();
        assert_eq!(back, vals[1..]);
        assert_eq!(
            text_diff(b"> 2026 10 31 10 00 19", b"> 2026 10 31 10 00 18"),
            "                    9"
        );
        assert_eq!(text_diff(b"G02G03", b"G02G03G06"), "      &&&");
        assert_eq!(
            text_apply(b"      &&&", b"G02G03G06"),
            b"G02G03   ".to_vec()
        );
        assert_eq!(parse_fixed("  -12.5", 3, 0).unwrap(), -12500);
        assert_eq!(parse_fixed("0.000", 3, 0).unwrap(), 0);
        assert_eq!(format_fixed(-12500, 3, 14), "       -12.500");
        assert_eq!(format_fixed(123456789, 12, 15), " 0.000123456789");
        assert!(compress("pas un RINEX", "x", "y").is_err());
        assert!(decompress("pas un CRINEX").is_err());
    }

    /// Fichiers donnés (`CRX_CHECK=fichier.rnx:fichier_ref.crx`) : notre compression égale à la
    /// référence hors ligne 2, notre décompression de la référence égale au RINEX.
    #[test]
    #[ignore]
    fn comparaison_avec_la_reference() {
        let spec = std::env::var("CRX_CHECK").unwrap();
        for pair in spec.split(',') {
            let (rnx, reference) = pair.split_once(':').unwrap();
            let rnx = std::fs::read_to_string(rnx).unwrap();
            let reference = std::fs::read_to_string(reference).unwrap();
            let ours = compress(&rnx, "x", "y").unwrap();
            let skip2 = |s: &str| {
                s.lines()
                    .enumerate()
                    .filter(|(i, _)| *i != 1)
                    .map(|(_, l)| l.to_string())
                    .collect::<Vec<_>>()
            };
            assert_eq!(skip2(&ours), skip2(&reference), "compression {pair}");
            assert_eq!(decompress(&reference).unwrap(), rnx, "décompression {pair}");
        }
    }

    /// Échantillon pour les outils de référence (`CRX_SAMPLE_DIR=… cargo test -- --ignored`).
    #[test]
    #[ignore]
    fn echantillon_pour_rnx2crx() {
        let dir = std::env::var("CRX_SAMPLE_DIR").unwrap();
        for v in [4.02, 3.05] {
            let rnx = altere(&sample(v));
            let tag = if v > 4.0 { "402" } else { "305" };
            std::fs::write(format!("{dir}/a{tag}.rnx"), &rnx).unwrap();
            let crx = compress(&rnx, "mp-crinex 1.0", "06-Nov-26 16:25").unwrap();
            std::fs::write(format!("{dir}/a{tag}.crx"), crx).unwrap();
        }
    }
}

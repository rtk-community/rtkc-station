//! Tramage RTCM3 : préambule 0xD3, longueur sur 10 bits, charge utile, CRC-24Q.

pub const PREAMBLE: u8 = 0xD3;
pub const MAX_PAYLOAD: usize = 1023;

const CRC24Q_POLY: u32 = 0x86_4CFB;

const fn crc_table() -> [u32; 256] {
    let mut table = [0u32; 256];
    let mut i = 0;
    while i < 256 {
        let mut crc = (i as u32) << 16;
        let mut j = 0;
        while j < 8 {
            crc <<= 1;
            if crc & 0x100_0000 != 0 {
                crc ^= CRC24Q_POLY;
            }
            j += 1;
        }
        table[i] = crc & 0xFF_FFFF;
        i += 1;
    }
    table
}

static TABLE: [u32; 256] = crc_table();

/// CRC-24Q (valeur initiale 0), tel qu'utilisé par RTCM3.
pub fn crc24q(data: &[u8]) -> u32 {
    let mut crc: u32 = 0;
    for &b in data {
        let idx = (((crc >> 16) as u8) ^ b) as usize;
        crc = ((crc << 8) ^ TABLE[idx]) & 0xFF_FFFF;
    }
    crc
}

/// Une trame RTCM3 complète et valide.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Frame {
    /// Trame entière : en-tête 3 octets + charge utile + CRC 3 octets.
    pub raw: Vec<u8>,
}

impl Frame {
    /// Charge utile ; vide pour une trame tronquée (jamais de panique).
    pub fn payload(&self) -> &[u8] {
        self.raw
            .get(3..self.raw.len().saturating_sub(3))
            .unwrap_or(&[])
    }

    /// Numéro de message (12 premiers bits de la charge utile), 0 si charge vide.
    pub fn msg_type(&self) -> u16 {
        msg_type(self.payload())
    }

    pub fn len(&self) -> usize {
        self.raw.len()
    }

    pub fn is_empty(&self) -> bool {
        self.raw.is_empty()
    }
}

pub fn msg_type(payload: &[u8]) -> u16 {
    if payload.len() < 2 {
        return 0;
    }
    ((payload[0] as u16) << 4) | ((payload[1] as u16) >> 4)
}

/// Charge utile qui ne tient pas dans une trame RTCM3.
#[derive(Debug, Clone, Copy, PartialEq, Eq, thiserror::Error)]
pub enum FrameError {
    #[error("charge RTCM3 de {0} octets (1 023 au plus)")]
    PayloadTooLong(usize),
}

/// Encapsule une charge utile dans une trame RTCM3 ; au-delà de 1 023 octets (le champ longueur
/// en compte 10 bits), rend une erreur au lieu d'une trame fausse.
pub fn try_encode_frame(payload: &[u8]) -> Result<Vec<u8>, FrameError> {
    if payload.len() > MAX_PAYLOAD {
        return Err(FrameError::PayloadTooLong(payload.len()));
    }
    let mut out = Vec::with_capacity(payload.len() + 6);
    out.push(PREAMBLE);
    out.push(((payload.len() >> 8) & 0x03) as u8);
    out.push((payload.len() & 0xFF) as u8);
    out.extend_from_slice(payload);
    let crc = crc24q(&out);
    out.push((crc >> 16) as u8);
    out.push((crc >> 8) as u8);
    out.push(crc as u8);
    Ok(out)
}

/// Encapsule une charge utile dans une trame RTCM3 (préambule, longueur, CRC), sans jamais
/// paniquer : une charge de plus de 1 023 octets rend un vecteur **vide** (rien n'est émis).
/// Pour une charge dont la taille n'est pas bornée d'avance (SSR, messages réécrits), utiliser
/// [`try_encode_frame`] et journaliser l'erreur.
pub fn encode_frame(payload: &[u8]) -> Vec<u8> {
    try_encode_frame(payload).unwrap_or_default()
}

/// Octets en attente au-delà desquels [`Framer::push`] extrait les trames complètes et écarte le
/// reste : la mémoire reste bornée sur un flux qui n'est pas du RTCM, sans jamais perdre une trame
/// valide quand l'appelant pousse un gros tampon d'un coup.
const PENDING_MAX: usize = 64 * 1024;

/// Extracteur incrémental de trames : on lui pousse des octets bruts (flux NTRIP),
/// il rend les trames valides et compte les octets écartés (resynchronisation).
#[derive(Debug, Default)]
pub struct Framer {
    buf: Vec<u8>,
    /// Début des octets non encore examinés dans `buf` (évite de recopier le tampon à chaque
    /// faux préambule : l'analyse reste linéaire).
    pos: usize,
    /// Trames extraites pendant une poussée volumineuse, rendues avant toute autre.
    ready: std::collections::VecDeque<Frame>,
    /// Octets écartés hors trame ou à CRC faux.
    pub discarded: u64,
    /// Trames rejetées pour CRC invalide.
    pub crc_errors: u64,
}

impl Framer {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn push(&mut self, data: &[u8]) {
        for chunk in data.chunks(PENDING_MAX / 2) {
            self.buf.extend_from_slice(chunk);
            if self.buf.len() - self.pos > PENDING_MAX {
                while let Some(f) = self.scan() {
                    self.ready.push_back(f);
                }
            }
        }
    }

    /// Prochaine trame valide disponible, ou `None` s'il faut plus d'octets.
    pub fn next_frame(&mut self) -> Option<Frame> {
        if let Some(f) = self.ready.pop_front() {
            return Some(f);
        }
        self.scan()
    }

    fn scan(&mut self) -> Option<Frame> {
        let found = loop {
            let avail = &self.buf[self.pos..];
            let Some(start) = avail.iter().position(|&b| b == PREAMBLE) else {
                self.discarded += avail.len() as u64;
                self.pos = self.buf.len();
                break None;
            };
            self.discarded += start as u64;
            self.pos += start;
            let avail = &self.buf[self.pos..];
            if avail.len() < 3 {
                break None;
            }
            let len = (((avail[1] & 0x03) as usize) << 8) | avail[2] as usize;
            let total = len + 6;
            if avail.len() < total {
                break None;
            }
            let crc = crc24q(&avail[..len + 3]);
            let got = ((avail[len + 3] as u32) << 16)
                | ((avail[len + 4] as u32) << 8)
                | avail[len + 5] as u32;
            if crc == got {
                let raw = avail[..total].to_vec();
                self.pos += total;
                break Some(Frame { raw });
            }
            // Faux préambule : on avance d'un octet et on recommence.
            self.crc_errors += 1;
            self.discarded += 1;
            self.pos += 1;
        };
        // Les octets examinés sont rendus de temps en temps (coût amorti).
        if self.pos == self.buf.len() {
            self.buf.clear();
            self.pos = 0;
        } else if self.pos > PENDING_MAX / 4 {
            self.buf.drain(..self.pos);
            self.pos = 0;
        }
        found
    }

    /// Toutes les trames disponibles.
    pub fn drain_frames(&mut self) -> Vec<Frame> {
        let mut v = Vec::new();
        while let Some(f) = self.next_frame() {
            v.push(f);
        }
        v
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn crc_vecteur_connu() {
        // Vecteur de référence CRC-24Q (OpenPGP/Qualcomm) : "123456789" -> 0xCDE703.
        assert_eq!(crc24q(b"123456789"), 0xCDE703);
    }

    /// 1 023 octets : trame valide ; 1 024 : erreur, jamais de panique ni de longueur repliée
    /// (`encode_frame` rend alors un vecteur vide). Trame tronquée : charge vide sans panique.
    #[test]
    fn charge_trop_longue_refusee() {
        let ok = vec![0x3E; MAX_PAYLOAD];
        let f = try_encode_frame(&ok).unwrap();
        assert_eq!(f.len(), MAX_PAYLOAD + 6);
        let mut fr = Framer::new();
        fr.push(&f);
        assert_eq!(fr.next_frame().unwrap().payload(), &ok[..]);
        let trop = vec![0x3E; MAX_PAYLOAD + 1];
        assert_eq!(
            try_encode_frame(&trop),
            Err(FrameError::PayloadTooLong(1024))
        );
        assert!(encode_frame(&trop).is_empty());
        for raw in [vec![], vec![PREAMBLE], vec![PREAMBLE, 0, 0, 1, 2]] {
            assert!(Frame { raw }.payload().is_empty());
        }
    }

    #[test]
    fn tramage_et_resynchronisation() {
        let p1 = [0x3E, 0xD0, 0x01, 0x02];
        let p2 = [0x43, 0x50, 0xAA];
        let mut stream = vec![0x00, 0x11];
        stream.extend(encode_frame(&p1));
        stream.extend([0xD3, 0x00, 0x01, 0x99]); // faux départ
        stream.extend(encode_frame(&p2));
        let mut f = Framer::new();
        // Poussée octet par octet pour éprouver l'incrémental.
        let mut frames = Vec::new();
        for b in stream {
            f.push(&[b]);
            frames.extend(f.drain_frames());
        }
        assert_eq!(frames.len(), 2);
        assert_eq!(frames[0].payload(), &p1);
        assert_eq!(frames[0].msg_type(), 1005);
        assert_eq!(frames[1].msg_type(), 1077);
        assert!(f.discarded > 0);
    }

    /// Flux partagé d'un récepteur qui sort de l'UBX et du RTCM 3 sur le même port (X20P en
    /// essai à côté de RTKBase) : toutes les trames RTCM sont retrouvées, dans l'ordre, malgré les
    /// octets 0xD3 des charges UBX.
    #[test]
    fn ubx_et_rtcm_meles() {
        let mut seed: u32 = 12345;
        let mut rnd = || {
            seed = seed.wrapping_mul(1_103_515_245).wrapping_add(12345);
            (seed >> 16) as u8
        };
        let mut stream = Vec::new();
        let mut want = Vec::new();
        for k in 0..200u32 {
            // Trame UBX (RXM-RAWX simulée) de 100 à 1100 octets, charge aléatoire avec des 0xD3.
            let len = 100 + (k as usize * 37) % 1000;
            let mut ubx = vec![0xB5, 0x62, 0x02, 0x15, (len & 0xFF) as u8, (len >> 8) as u8];
            for i in 0..len {
                ubx.push(if i % 97 == 0 { PREAMBLE } else { rnd() });
            }
            ubx.extend([rnd(), rnd()]);
            stream.extend(ubx);
            // Trame RTCM 1077 dont la charge porte le numéro d'ordre.
            let p = [0x43, 0x50, (k >> 8) as u8, k as u8, 0x5A];
            want.push(p.to_vec());
            stream.extend(encode_frame(&p));
        }
        // Le flux continue : un faux préambule tardif n'est invalidé qu'avec les octets suivants.
        stream.extend(vec![0u8; 1100]);
        let mut f = Framer::new();
        let mut got = Vec::new();
        for chunk in stream.chunks(733) {
            f.push(chunk);
            got.extend(f.drain_frames().into_iter().map(|fr| fr.payload().to_vec()));
        }
        assert_eq!(got.len(), want.len(), "trames RTCM perdues");
        assert_eq!(got, want);
    }

    /// Un gros tampon poussé d'un coup (assistant : 14 s de MSM7, plusieurs centaines de Kio) rend
    /// toutes ses trames, dans l'ordre ; un flux qui n'est pas du RTCM reste borné en mémoire.
    #[test]
    fn grosse_poussee_sans_perte_et_memoire_bornee() {
        let mut stream = Vec::new();
        let mut want = Vec::new();
        for k in 0..400u32 {
            let mut p = vec![0x43, 0x50, (k >> 8) as u8, k as u8];
            p.extend_from_slice(&[0xD3; 600]); // charges pleines de faux préambules
            want.push(p.clone());
            stream.extend(encode_frame(&p));
        }
        assert!(stream.len() > 200 * 1024);
        let mut f = Framer::new();
        f.push(&stream);
        let got: Vec<Vec<u8>> = f
            .drain_frames()
            .into_iter()
            .map(|fr| fr.payload().to_vec())
            .collect();
        assert_eq!(got.len(), want.len(), "trames perdues");
        assert_eq!(got, want);
        assert_eq!(f.crc_errors, 0);

        let mut g = Framer::new();
        g.push(&vec![0x55u8; 300 * 1024]);
        assert!(g.buf.len() - g.pos <= PENDING_MAX, "tampon non borné");
        assert!(g.next_frame().is_none());
        assert_eq!(g.discarded, 300 * 1024);
    }

    #[test]
    fn faux_preambule_a_grande_longueur() {
        // 0xD3 0x11 0xD3 annonce 467 octets : la trame réelle qui suit n'est rendue
        // qu'une fois assez d'octets reçus pour invalider le faux départ par CRC.
        let p = [0x3E, 0xD0, 0x05];
        let mut stream = vec![0xD3, 0x11];
        stream.extend(encode_frame(&p));
        let mut f = Framer::new();
        f.push(&stream);
        assert!(f.next_frame().is_none());
        f.push(&vec![0u8; 480]);
        let fr = f
            .next_frame()
            .expect("trame retrouvée après resynchronisation");
        assert_eq!(fr.payload(), &p);
        assert_eq!(f.crc_errors, 1);
    }
}

//! Lecture et écriture de champs binaires big-endian (convention RTCM3).

#[derive(Debug, Clone)]
pub struct BitReader<'a> {
    data: &'a [u8],
    pos: usize,
}

impl<'a> BitReader<'a> {
    pub fn new(data: &'a [u8]) -> Self {
        Self { data, pos: 0 }
    }

    /// Position courante, en bits.
    pub fn pos(&self) -> usize {
        self.pos
    }

    /// Bits restants.
    pub fn remaining(&self) -> usize {
        (self.data.len() * 8).saturating_sub(self.pos)
    }

    pub fn skip(&mut self, n: usize) -> Option<()> {
        if self.remaining() < n {
            return None;
        }
        self.pos += n;
        Some(())
    }

    /// Entier non signé sur `n` bits (n <= 64).
    pub fn u(&mut self, n: usize) -> Option<u64> {
        if n > 64 || self.remaining() < n {
            return None;
        }
        let mut v: u64 = 0;
        for _ in 0..n {
            let byte = self.data[self.pos / 8];
            let bit = (byte >> (7 - (self.pos % 8))) & 1;
            v = (v << 1) | bit as u64;
            self.pos += 1;
        }
        Some(v)
    }

    /// Entier signé en complément à deux sur `n` bits.
    pub fn i(&mut self, n: usize) -> Option<i64> {
        let v = self.u(n)?;
        if n == 0 {
            return Some(0);
        }
        if n == 64 {
            return Some(v as i64);
        }
        let sign = 1u64 << (n - 1);
        Some(if v & sign != 0 {
            (v as i64) - (1i64 << n)
        } else {
            v as i64
        })
    }

    pub fn bool(&mut self) -> Option<bool> {
        self.u(1).map(|b| b == 1)
    }

    /// Lit `len` octets alignés ou non (chaînes RTCM).
    pub fn bytes(&mut self, len: usize) -> Option<Vec<u8>> {
        (0..len).map(|_| self.u(8).map(|b| b as u8)).collect()
    }
}

#[derive(Debug, Default, Clone)]
pub struct BitWriter {
    data: Vec<u8>,
    nbits: usize,
}

impl BitWriter {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn u(&mut self, v: u64, n: usize) {
        for i in (0..n).rev() {
            let bit = ((v >> i) & 1) as u8;
            if self.nbits.is_multiple_of(8) {
                self.data.push(0);
            }
            if bit == 1 {
                let last = self.data.len() - 1;
                self.data[last] |= 1 << (7 - (self.nbits % 8));
            }
            self.nbits += 1;
        }
    }

    pub fn i(&mut self, v: i64, n: usize) {
        let mask = if n == 64 { u64::MAX } else { (1u64 << n) - 1 };
        self.u((v as u64) & mask, n);
    }

    pub fn bool(&mut self, b: bool) {
        self.u(b as u64, 1);
    }

    pub fn len_bits(&self) -> usize {
        self.nbits
    }

    /// Octets écrits, dernier octet complété par des zéros.
    pub fn into_bytes(self) -> Vec<u8> {
        self.data
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn aller_retour_signes_et_non_signes() {
        let mut w = BitWriter::new();
        w.u(0xD3, 8);
        w.i(-5, 7);
        w.u(1, 1);
        w.i(-123_456_789_012, 38);
        w.u(4076, 12);
        let bytes = w.into_bytes();
        let mut r = BitReader::new(&bytes);
        assert_eq!(r.u(8), Some(0xD3));
        assert_eq!(r.i(7), Some(-5));
        assert_eq!(r.bool(), Some(true));
        assert_eq!(r.i(38), Some(-123_456_789_012));
        assert_eq!(r.u(12), Some(4076));
    }

    #[test]
    fn lecture_au_dela_de_la_fin() {
        let mut r = BitReader::new(&[0xFF]);
        assert_eq!(r.u(9), None);
        assert_eq!(r.u(8), Some(0xFF));
        assert_eq!(r.u(1), None);
    }
}

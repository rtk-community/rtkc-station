#![allow(dead_code)]
//! Jetons du corpus (format partagé avec c_port/tests) :
//! entier décimal, `f` + 16 chiffres hexadécimaux (bits d'un f64), `x` + hexadécimal (octets,
//! chaînes UTF-8 comprises), `~` (None). Une ligne : `nom<TAB>entrée<TAB>sortie attendue`.

use std::fmt::Display;
use std::io::Write;

#[derive(Default, Clone)]
pub struct W {
    s: String,
}

impl W {
    pub fn new() -> Self {
        W::default()
    }
    fn sep(&mut self) {
        if !self.s.is_empty() {
            self.s.push(' ');
        }
    }
    pub fn t(&mut self, v: impl Display) -> &mut Self {
        self.sep();
        self.s.push_str(&v.to_string());
        self
    }
    pub fn f(&mut self, v: f64) -> &mut Self {
        self.sep();
        self.s.push_str(&format!("f{:016x}", v.to_bits()));
        self
    }
    /// Flottant calculé dont seul le caractère NaN compte : tout NaN est écrit
    /// 7ff8000000000000. Le signe et la charge utile d'un NaN produit par une opération ne sont
    /// garantis ni par IEEE 754 ni par Rust (ils dépendent de l'ordre des opérandes que choisit
    /// le compilateur) ; tolérance documentée dans le README (module geo seulement).
    /// Le test se fait sur les bits (opérations entières) : LLVM ne garantit pas non plus les
    /// bits d'un NaN à travers un `select` flottant.
    pub fn fc(&mut self, v: f64) -> &mut Self {
        let b = v.to_bits();
        if b & 0x7ff0_0000_0000_0000 == 0x7ff0_0000_0000_0000 && b & 0x000f_ffff_ffff_ffff != 0 {
            self.t("f7ff8000000000000")
        } else {
            self.f(v)
        }
    }
    pub fn x(&mut self, b: &[u8]) -> &mut Self {
        self.sep();
        self.s.push('x');
        for c in b {
            self.s.push_str(&format!("{c:02x}"));
        }
        self
    }
    pub fn none(&mut self) -> &mut Self {
        self.t("~")
    }
    pub fn b(&mut self, v: bool) -> &mut Self {
        self.t(v as u8)
    }
    pub fn of(&mut self, v: Option<f64>) -> &mut Self {
        match v {
            Some(v) => self.f(v),
            None => self.none(),
        }
    }
    pub fn ob(&mut self, v: Option<bool>) -> &mut Self {
        match v {
            Some(v) => self.b(v),
            None => self.none(),
        }
    }
    pub fn ou(&mut self, v: Option<u64>) -> &mut Self {
        match v {
            Some(v) => self.t(v),
            None => self.none(),
        }
    }
    /// Jetons déjà écrits (préfixe d'une entrée), recopiés tels quels.
    pub fn raw(&mut self, s: &str) -> &mut Self {
        if !s.is_empty() {
            self.sep();
            self.s.push_str(s);
        }
        self
    }
    pub fn as_str(&self) -> &str {
        &self.s
    }
}

pub struct Corpus<O: Write> {
    out: O,
    pub count: usize,
}

impl<O: Write> Corpus<O> {
    pub fn new(out: O) -> Self {
        Corpus { out, count: 0 }
    }
    pub fn case(&mut self, name: &str, inp: &W, out: &W) {
        writeln!(self.out, "{name}\t{}\t{}", inp.as_str(), out.as_str()).expect("écriture");
        self.count += 1;
    }
}

/// Générateur pseudo-aléatoire déterministe (splitmix64).
pub struct Rng(pub u64);

impl Rng {
    pub fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        z ^ (z >> 31)
    }
    pub fn below(&mut self, n: u64) -> u64 {
        if n == 0 {
            0
        } else {
            self.next() % n
        }
    }
    pub fn range_i(&mut self, lo: i64, hi: i64) -> i64 {
        lo + self.below((hi - lo + 1) as u64) as i64
    }
    pub fn chance(&mut self, num: u64, den: u64) -> bool {
        self.below(den) < num
    }
    pub fn bytes(&mut self, n: usize) -> Vec<u8> {
        (0..n).map(|_| self.next() as u8).collect()
    }
    pub fn pick<'a, T>(&mut self, v: &'a [T]) -> &'a T {
        &v[self.below(v.len() as u64) as usize]
    }
    /// Flottant « intéressant » : valeurs spéciales, bornes, aléatoires d'échelles variées.
    pub fn f64_any(&mut self) -> f64 {
        const SPECIAL: [f64; 22] = [
            0.0,
            -0.0,
            1.0,
            -1.0,
            0.5,
            2.5,
            1e-300,
            5e-324,
            -5e-324,
            f64::MAX,
            f64::MIN,
            f64::MIN_POSITIVE,
            f64::INFINITY,
            f64::NEG_INFINITY,
            f64::NAN,
            1e20,
            -1e20,
            9.223372036854775807e18,
            -9.223372036854775808e18,
            4294967296.0,
            123.456,
            0.1,
        ];
        match self.below(5) {
            0 => *self.pick(&SPECIAL),
            1 => f64::from_bits(self.next()),
            2 => (self.next() as i64 as f64) / 1e9,
            3 => {
                let e = self.range_i(-12, 12);
                (self.next() as i64 as f64 / i64::MAX as f64) * 10f64.powi(e as i32)
            }
            _ => self.range_i(-1000, 1000) as f64 * 0.25,
        }
    }
    /// Flottant fini dans [-m, m].
    pub fn f64_in(&mut self, m: f64) -> f64 {
        (self.next() as i64 as f64 / i64::MAX as f64) * m
    }
}

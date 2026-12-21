//! Audit « vu de l'extérieur » (novembre 2026) : fuzz court par mutation des décodeurs qui lisent
//! ce qui arrive du dehors (flux RTCM des bases et des rovers, SBF et UBX des récepteurs, fichiers
//! RINEX, CRINEX et produits). Version de poche de `fuzz/` : chaîne stable, sans `cargo-fuzz`, en
//! profil de mise au point (les débordements d'entiers y paniquent, ce que `-O` cache).
//!
//! ```bash
//! AUDIT_FUZZ_SECS=60 cargo test -p gnss-engine --test audit_exterieur_fuzz -- --ignored --nocapture
//! ```
//!
//! L'essai liste chaque panique trouvée (lieu, message, entrée en hexadécimal) et échoue s'il y
//! en a une. Il est `#[ignore]` : il ne tourne ni dans `cargo test --all` ni en CI.

use gnss_engine::obs::{EpochObs, ObsSignal, SatObs};
use gnss_engine::sat::{Sat, Signal, Sys};
use gnss_engine::time::Epoch;
use std::collections::BTreeMap;
use std::panic::{catch_unwind, AssertUnwindSafe};
use std::sync::Mutex;
use std::time::{Duration, Instant};

/// Générateur déterministe (xorshift64*) : une panique trouvée se retrouve avec la même graine.
struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(0x2545_F491_4F6C_DD1D)
    }
    fn below(&mut self, n: usize) -> usize {
        if n == 0 {
            0
        } else {
            (self.next() % n as u64) as usize
        }
    }
}

fn epoque(t: Epoch) -> EpochObs {
    let sig = |b: u8, c: char, code: f64| ObsSignal {
        sig: Signal::new(b, c),
        code: Some(code),
        phase: Some(code / 0.19),
        doppler: Some(-1234.5),
        cnr: Some(44.0),
        lock_ms: Some(60_000),
        slip: false,
        half_cycle: false,
    };
    let sat = |sys, prn, chan, signals| SatObs {
        sat: Sat::new(sys, prn),
        glo_channel: chan,
        signals,
    };
    EpochObs {
        t,
        station_id: 4,
        sats: vec![
            sat(
                Sys::Gps,
                5,
                None,
                vec![sig(1, 'C', 21_000_000.0), sig(2, 'W', 21_000_004.0)],
            ),
            sat(
                Sys::Galileo,
                11,
                None,
                vec![sig(1, 'C', 23_500_000.0), sig(5, 'Q', 23_500_003.0)],
            ),
            sat(Sys::Glonass, 3, Some(-2), vec![sig(1, 'C', 20_100_000.0)]),
            sat(Sys::Beidou, 23, None, vec![sig(2, 'I', 22_700_000.0)]),
        ],
    }
}

fn mutate_bytes(rng: &mut Rng, seed: &[u8]) -> Vec<u8> {
    let mut v = seed.to_vec();
    for _ in 0..1 + rng.below(4) {
        if v.is_empty() {
            v.push(rng.next() as u8);
            continue;
        }
        let i = rng.below(v.len());
        match rng.below(8) {
            0 => v[i] ^= 1 << rng.below(8),
            1 => v[i] = rng.next() as u8,
            2 => v[i] = [0x00, 0xff, 0x7f, 0x80][rng.below(4)],
            3 => v.truncate(i),
            4 => {
                let n = 1 + rng.below(8);
                let end = (i + n).min(v.len());
                v.drain(i..end);
            }
            5 => {
                let n = 1 + rng.below(8);
                for _ in 0..n {
                    v.insert(i, [0x00, 0xff][rng.below(2)]);
                }
            }
            6 => {
                let n = (1 + rng.below(16)).min(v.len() - i);
                let part = v[i..i + n].to_vec();
                v.splice(i..i, part);
            }
            _ => {
                let n = (1 + rng.below(4)).min(v.len() - i);
                for b in &mut v[i..i + n] {
                    *b = 0xff;
                }
            }
        }
    }
    v
}

fn mutate_text(rng: &mut Rng, seed: &str) -> String {
    const JETONS: [&str; 14] = [
        "9",
        "-",
        " ",
        "é",
        "€",
        "99999999999999999999",
        "-0",
        "1e999",
        "NaN",
        "\n",
        "\u{a0}",
        "&",
        "0",
        "2147483648",
    ];
    let mut s: Vec<char> = seed.chars().collect();
    for _ in 0..1 + rng.below(4) {
        if s.is_empty() {
            s.push('9');
            continue;
        }
        let i = rng.below(s.len());
        match rng.below(6) {
            0 => {
                let t: Vec<char> = JETONS[rng.below(JETONS.len())].chars().collect();
                let n = t.len().min(s.len() - i);
                s.splice(i..i + n, t);
            }
            1 => {
                let t: Vec<char> = JETONS[rng.below(JETONS.len())].chars().collect();
                s.splice(i..i, t);
            }
            2 => {
                let end = (i + 1 + rng.below(12)).min(s.len());
                s.drain(i..end);
            }
            3 => s.truncate(i),
            4 => {
                // Ligne dupliquée ou déplacée.
                let debut = s[..i].iter().rposition(|c| *c == '\n').map_or(0, |p| p + 1);
                let fin = s[i..]
                    .iter()
                    .position(|c| *c == '\n')
                    .map_or(s.len(), |p| i + p + 1);
                let ligne: Vec<char> = s[debut..fin].to_vec();
                let ou = rng.below(s.len());
                s.splice(ou..ou, ligne);
            }
            _ => {
                let fin = s[i..]
                    .iter()
                    .position(|c| *c == '\n')
                    .map_or(s.len(), |p| i + p);
                s.drain(i..fin);
            }
        }
    }
    s.into_iter().collect()
}

type Trouvailles = BTreeMap<String, (String, Vec<u8>)>;

static DERNIERE: Mutex<Option<String>> = Mutex::new(None);

fn essayer(found: &mut Trouvailles, cible: &str, entree: &[u8], f: impl FnOnce()) {
    if catch_unwind(AssertUnwindSafe(f)).is_err() {
        let lieu = DERNIERE
            .lock()
            .ok()
            .and_then(|mut d| d.take())
            .unwrap_or_else(|| "lieu inconnu".into());
        let cle = format!("{cible} @ {}", lieu.split(" — ").next().unwrap_or(""));
        found.entry(cle).or_insert((lieu, entree.to_vec()));
    }
}

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

const SP3: &str = "#dP2026 11  5  0  0  0.00000000      96 ORBIT IGS20 HLM  IGS\n## 2391 259200.00000000   900.00000000 61349 0.0000000000000\n+    2   G05E11  0  0  0  0  0  0  0  0  0  0  0  0  0  0  0\n++         2  2  0  0  0  0  0  0  0  0  0  0  0  0  0  0  0\n%c M  cc GPS ccc cccc cccc cccc cccc ccccc ccccc ccccc ccccc\n*  2026 11  5  0  0  0.00000000\nPG05  15000.123456 -20000.654321   5000.111111    123.456789\nPE11 -11000.123456  21000.654321  15000.111111   -223.456789\n*  2026 11  5  0 15  0.00000000\nPG05  15100.123456 -19900.654321   5100.111111    123.456790\nPE11 -11100.123456  21100.654321  15100.111111   -223.456790\nEOF\n";
const CLK: &str = "     3.04           C                                       RINEX VERSION / TYPE\n                                                            END OF HEADER\nAS G05  2026 11 05 00 00  0.000000  2    1.234567890123E-04  1.000000000000E-11\nAS E11  2026 11 05 00 00  0.000000  2   -2.234567890123E-04  1.000000000000E-11\nAS G05  2026 11 05 00 00 30.000000  2    1.234567890200E-04  1.000000000000E-11\nAS E11  2026 11 05 00 00 30.000000  2   -2.234567890200E-04  1.000000000000E-11\n";
const BIA: &str = "%=BIA 1.00 COD 2026:309:00000 COD 2026:309:00000 2026:310:00000 A 00000002\n+BIAS/SOLUTION\n*BIAS SVN_ PRN STATION__ OBS1 OBS2 BIAS_START____ BIAS_END______ UNIT __ESTIMATED_VALUE____ _STD_DEV___\n OSB  G074 G05           C1C       2026:309:00000 2026:310:00000 ns                  1.2345      0.0100\n OSB  E210 E11           L1C       2026:309:00000 2026:310:00000 ns                 -0.3345      0.0100\n-BIAS/SOLUTION\n%=ENDBIA\n";
const ATX: &str = "     1.4            M                                       ANTEX VERSION / SYST\nA                                                           PCV TYPE / REFANT\n                                                            END OF HEADER\n                                                            START OF ANTENNA\nTRM57971.00     NONE                                        TYPE / SERIAL NO\n     0.0                                                    DAZI\n     0.0  90.0   5.0                                        ZEN1 / ZEN2 / DZEN\n     2                                                      # OF FREQUENCIES\n   G01                                                      START OF FREQUENCY\n      1.23     -0.45     66.78                              NORTH / EAST / UP\n   NOAZI    0.00   -0.10   -0.20   -0.30   -0.40   -0.50   -0.60   -0.70   -0.80   -0.90   -1.00   -1.10   -1.20   -1.30   -1.40   -1.50   -1.60   -1.70   -1.80\n   G01                                                      END OF FREQUENCY\n   G02                                                      START OF FREQUENCY\n      0.23     -1.45     57.78                              NORTH / EAST / UP\n   NOAZI    0.00   -0.10   -0.20   -0.30   -0.40   -0.50   -0.60   -0.70   -0.80   -0.90   -1.00   -1.10   -1.20   -1.30   -1.40   -1.50   -1.60   -1.70   -1.80\n   G02                                                      END OF FREQUENCY\n                                                            END OF ANTENNA\n";

#[test]
#[ignore = "fuzz par mutation, à lancer à la demande (AUDIT_FUZZ_SECS)"]
fn fuzz_par_mutation_des_decodeurs() {
    let secs: u64 = std::env::var("AUDIT_FUZZ_SECS")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(3);
    std::panic::set_hook(Box::new(|info| {
        let lieu = info
            .location()
            .map(|l| format!("{}:{}", l.file(), l.line()))
            .unwrap_or_default();
        let msg = info
            .payload()
            .downcast_ref::<String>()
            .cloned()
            .or_else(|| info.payload().downcast_ref::<&str>().map(|s| s.to_string()))
            .unwrap_or_default();
        if let Ok(mut d) = DERNIERE.lock() {
            *d = Some(format!("{lieu} — {msg}"));
        }
    }));

    let t0 = Epoch::from_gps_civil(2026, 11, 5, 12, 0, 0.0);
    let epochs: Vec<EpochObs> = (0..3).map(|i| epoque(t0.add_secs(i as f64))).collect();
    let now = Epoch::from_unix_utc(t0.to_unix_utc());

    // Graines binaires.
    let rtcm_payloads: Vec<Vec<u8>> = epochs
        .iter()
        .flat_map(|e| gnss_engine::obs::encode_msm7(e, 4))
        .collect();
    let sbf_seed = gnss_engine::sbf::encode_meas_epoch(&epochs[0]);
    let ubx_seed = gnss_engine::ubx::encode_rawx(&epochs[0]);

    // Graines de texte.
    let mut header = gnss_engine::products::RinexObsHeader {
        version: 3.04,
        marker: "AUDIT".into(),
        ..Default::default()
    };
    for (sys, types) in [
        (
            Sys::Gps,
            vec!["C1C", "L1C", "D1C", "S1C", "C2W", "L2W", "D2W", "S2W"],
        ),
        (
            Sys::Galileo,
            vec!["C1C", "L1C", "D1C", "S1C", "C5Q", "L5Q", "D5Q", "S5Q"],
        ),
        (Sys::Glonass, vec!["C1C", "L1C", "D1C", "S1C"]),
        (Sys::Beidou, vec!["C2I", "L2I", "D2I", "S2I"]),
    ] {
        header
            .obs_types
            .insert(sys, types.into_iter().map(String::from).collect());
    }
    let rinex = gnss_engine::products::write_rinex_obs_dated(&header, &epochs, 1.79e9);
    let crinex = gnss_engine::crinex::compress(&rinex, "audit", "audit").unwrap_or_default();

    let mut found = Trouvailles::new();
    let mut rng = Rng(0x00A0_D17E_2026_1112);
    let mut tours = 0u64;
    let fin = Instant::now() + Duration::from_secs(secs * 6);
    while Instant::now() < fin {
        tours += 1;
        // 1. Flux RTCM : charge utile mutée puis retramée (CRC valide), et flux brut muté.
        let quel = rng.below(rtcm_payloads.len());
        let p = mutate_bytes(&mut rng, &rtcm_payloads[quel]);
        let p = &p[..p.len().min(1023)];
        let framed = gnss_codec::encode_frame(p);
        essayer(&mut found, "rtcm", p, || {
            let mut f = gnss_engine::stream::Feeder::new();
            let _ = f.push(&framed, now);
            let mut f = gnss_engine::stream::Feeder::replay();
            let _ = f.push(&framed, now);
            let _ = f.flush();
            let _ = gnss_codec::msm::decode_msm_header(p);
            let _ = gnss_codec::classify::decode_full_json(p);
            let _ = gnss_codec::ssr::decode_ssr(p);
            let _ = gnss_codec::station::decode_1005(p);
            let _ = gnss_codec::station::decode_1033(p);
            let _ = gnss_codec::crs::decode_crs(p);
            let _ = gnss_codec::eph::ephemeris_id(p);
        });
        // 2. SBF : corps muté dans un bloc à CRC valide.
        let b = mutate_bytes(&mut rng, &sbf_seed);
        essayer(&mut found, "sbf", &b, || {
            let mut c = gnss_engine::sbf::Converter::new(1);
            let _ = c.push(&b);
            if b.len() > 8 {
                let id = u16::from_le_bytes([b[4], b[5]]) & 0x1fff;
                let mut c = gnss_engine::sbf::Converter::new(1);
                let _ = c.push(&gnss_engine::sbf::block(id, b[5] >> 5, &b[8..]));
            }
        });
        // 3. UBX : charge utile mutée dans une trame à somme valide.
        let u = mutate_bytes(&mut rng, &ubx_seed);
        essayer(&mut found, "ubx", &u, || {
            let mut c = gnss_engine::ubx::Converter::new(1);
            let _ = c.push(&u);
            if u.len() > 8 {
                let mut c = gnss_engine::ubx::Converter::new(1);
                let _ = c.push(&gnss_engine::ubx::frame(u[2], u[3], &u[6..u.len() - 2]));
            }
        });
        // 4. RINEX et CRINEX.
        let r = mutate_text(&mut rng, &rinex);
        essayer(&mut found, "rinexqc", r.as_bytes(), || {
            let _ = gnss_engine::rinexqc::check_obs(&r);
        });
        essayer(&mut found, "crinex::compress", r.as_bytes(), || {
            let _ = gnss_engine::crinex::compress(&r, "f", "f");
        });
        essayer(&mut found, "parse_rinex_obs", r.as_bytes(), || {
            if let Ok(o) = gnss_engine::products::parse_rinex_obs(&r) {
                let _ = gnss_engine::products::write_rinex_obs_dated(&o.header, &o.epochs, 1.79e9);
            }
        });
        let c = mutate_text(&mut rng, &crinex);
        essayer(&mut found, "crinex::decompress", c.as_bytes(), || {
            let _ = gnss_engine::crinex::decompress_limited(&c, 1 << 20);
        });
        // 5. Produits téléchargés.
        let s = mutate_text(&mut rng, SP3);
        essayer(&mut found, "parse_sp3", s.as_bytes(), || {
            let _ = gnss_engine::products::parse_sp3(&s);
        });
        let s = mutate_text(&mut rng, CLK);
        essayer(&mut found, "parse_clk", s.as_bytes(), || {
            let _ = gnss_engine::products::parse_clk(&s);
        });
        let s = mutate_text(&mut rng, BIA);
        essayer(&mut found, "parse_bia", s.as_bytes(), || {
            let _ = gnss_engine::products::parse_bia(&s);
        });
        let s = mutate_text(&mut rng, ATX);
        essayer(&mut found, "parse_antex", s.as_bytes(), || {
            let _ = gnss_engine::products::parse_antex(&s);
        });
    }
    let _ = std::panic::take_hook();
    println!("{tours} tours, {} panique(s) distincte(s)", found.len());
    for (cle, (lieu, entree)) in &found {
        println!("--- {cle}\n    {lieu}");
        match std::str::from_utf8(entree) {
            Ok(t)
                if !cle.starts_with("rtcm")
                    && !cle.starts_with("sbf")
                    && !cle.starts_with("ubx") =>
            {
                println!("    entrée (texte, {} octets) : {:?}", t.len(), t)
            }
            _ => println!("    entrée (hex) : {}", hex(entree)),
        }
    }
    assert!(
        found.is_empty(),
        "{} panique(s) : voir la liste ci-dessus",
        found.len()
    );
}

fn dehex(s: &str) -> Vec<u8> {
    (0..s.len() / 2)
        .map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).unwrap())
        .collect()
}

/// Constat F-12 de l'audit (docs/securite/audit-exterieur-2026-11.md) : un MSM7 Galileo forgé de
/// 47 octets, à CRC valide, fait déborder un décalage de bits dans `rtcm-rs` 0.11.0
/// (`df/parser.rs:59`). Avec le contrôle des débordements (profil de mise au point, donc tous nos
/// essais), le décodage panique ; en version publiée (`--release`, sans ce contrôle), le
/// décalage est tronqué en silence et le champ lu est faux. Le fuzzing de la CI tourne en `-O` :
/// il ne peut pas voir ce défaut.
///
/// L'essai décrit l'état actuel. Quand `rtcm-rs` sera corrigé (ou la lecture protégée chez nous),
/// il échouera : le remplacer alors par « ce message est refusé sans panique ».
#[test]
fn constat_msm7_forge_deborde_dans_rtcm_rs() {
    let payload = dehex(
        "4490047cb29742000000100000000069c0c601d6dd268dfc600000c8008dfc601000c800009a00000581607cc78000",
    );
    let framed = gnss_codec::encode_frame(&payload);
    let now = Epoch::from_gps_civil(2026, 11, 5, 12, 0, 0.0);
    let hook = std::panic::take_hook();
    std::panic::set_hook(Box::new(|_| {}));
    let flux = catch_unwind(AssertUnwindSafe(|| {
        let mut f = gnss_engine::stream::Feeder::new();
        let _ = f.push(&framed, now);
    }))
    .is_err();
    let json = catch_unwind(AssertUnwindSafe(|| {
        let _ = gnss_codec::classify::decode_full_json(&payload);
    }))
    .is_err();
    std::panic::set_hook(hook);
    println!("panique : Feeder::push = {flux}, decode_full_json = {json}");
    assert_eq!(
        flux || json,
        cfg!(debug_assertions),
        "le débordement de rtcm-rs ne se comporte plus comme constaté le 12/11/2026"
    );
}

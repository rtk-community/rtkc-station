//! Écriture des instants, recopiée de chrono 0.4.45 (`format/formatting.rs`).

use std::fmt::Write;

use time::OffsetDateTime;

pub(crate) enum Fraction {
    /// Rien, 3, 6 ou 9 chiffres selon la précision utile (`SecondsFormat::AutoSi`).
    Auto,
    /// Aucune fraction (`SecondsFormat::Secs`), tronquée.
    Aucune,
    /// Toujours 3 chiffres (`SecondsFormat::Millis`), tronqués.
    Millis,
}

/// Année RFC 3339 / ISO 8601 : 4 chiffres de 0 à 9999, sinon signe et au moins 4 chiffres.
fn annee_iso(s: &mut String, annee: i32) {
    if (0..=9999).contains(&annee) {
        let _ = write!(s, "{annee:04}");
    } else {
        let _ = write!(s, "{annee:+05}");
    }
}

fn fraction_auto(s: &mut String, ns: u32) {
    let _ = if ns == 0 {
        Ok(())
    } else if ns.is_multiple_of(1_000_000) {
        write!(s, ".{:03}", ns / 1_000_000)
    } else if ns.is_multiple_of(1_000) {
        write!(s, ".{:06}", ns / 1_000)
    } else {
        write!(s, ".{ns:09}")
    };
}

fn date_iso(s: &mut String, t: OffsetDateTime) {
    annee_iso(s, t.year());
    let _ = write!(s, "-{:02}-{:02}", u8::from(t.month()), t.day());
}

/// Décalage `+HH:MM` (ou `Z`), précision à la minute comme chrono.
fn decalage(s: &mut String, t: OffsetDateTime, z: bool, deux_points: bool) {
    let secs = t.offset().whole_seconds();
    if secs == 0 && z {
        s.push('Z');
        return;
    }
    let signe = if secs < 0 { '-' } else { '+' };
    // Arrondi à la minute la plus proche, comme chrono.
    let minutes = (secs.unsigned_abs() + 30) / 60;
    let sep = if deux_points { ":" } else { "" };
    let _ = write!(s, "{signe}{:02}{sep}{:02}", minutes / 60, minutes % 60);
}

/// `write_rfc3339` de chrono.
pub(crate) fn rfc3339(t: OffsetDateTime, fraction: Fraction, z: bool) -> String {
    let mut s = String::with_capacity(32);
    date_iso(&mut s, t);
    let _ = write!(s, "T{:02}:{:02}:{:02}", t.hour(), t.minute(), t.second());
    let ns = t.nanosecond();
    match fraction {
        Fraction::Auto => fraction_auto(&mut s, ns),
        Fraction::Aucune => {}
        Fraction::Millis => {
            let _ = write!(s, ".{:03}", ns / 1_000_000);
        }
    }
    decalage(&mut s, t, z, true);
    s
}

/// `Display` de `DateTime<Utc>` : `2026-11-25 12:34:56.123 UTC`.
pub(crate) fn affichage(t: OffsetDateTime) -> String {
    let mut s = String::with_capacity(32);
    date_iso(&mut s, t);
    let _ = write!(s, " {:02}:{:02}:{:02}", t.hour(), t.minute(), t.second());
    fraction_auto(&mut s, t.nanosecond());
    s.push_str(" UTC");
    s
}

const MOIS_COURTS: [&str; 12] = [
    "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
];
const MOIS_LONGS: [&str; 12] = [
    "January",
    "February",
    "March",
    "April",
    "May",
    "June",
    "July",
    "August",
    "September",
    "October",
    "November",
    "December",
];

/// `%Y` de chrono : 4 chiffres de 0 à 9999, signe au-delà.
fn annee_motif(s: &mut String, annee: i32) {
    if (0..10_000).contains(&annee) {
        let _ = write!(s, "{annee:04}");
    } else {
        let _ = write!(s, "{annee:+05}");
    }
}

/// Motif strftime (sous-ensemble de chrono utilisé dans RTK Community), sur l'heure de `t`.
pub(crate) fn motif(t: OffsetDateTime, motif: &str) -> String {
    let mut s = String::with_capacity(motif.len() + 16);
    let mois0 = usize::from(u8::from(t.month())) - 1;
    let ns = t.nanosecond();
    let mut reste = motif;
    while let Some(i) = reste.find('%') {
        s.push_str(&reste[..i]);
        let spec = &reste[i + 1..];
        let lus = match spec.as_bytes() {
            [b'Y', ..] => {
                annee_motif(&mut s, t.year());
                1
            }
            [b'y', ..] => deux(&mut s, t.year().rem_euclid(100)),
            [b'm', ..] => deux(&mut s, i32::from(u8::from(t.month()))),
            [b'b' | b'h', ..] => {
                s.push_str(MOIS_COURTS[mois0]);
                1
            }
            [b'B', ..] => {
                s.push_str(MOIS_LONGS[mois0]);
                1
            }
            [b'd', ..] => deux(&mut s, i32::from(t.day())),
            [b'e', ..] => {
                let _ = write!(s, "{:>2}", t.day());
                1
            }
            [b'j', ..] => {
                let _ = write!(s, "{:03}", t.ordinal());
                1
            }
            [b'H', ..] => deux(&mut s, i32::from(t.hour())),
            [b'M', ..] => deux(&mut s, i32::from(t.minute())),
            [b'S', ..] => deux(&mut s, i32::from(t.second())),
            [b'f', ..] => {
                let _ = write!(s, "{ns:09}");
                1
            }
            [b'.', b'f', ..] => {
                fraction_auto(&mut s, ns);
                2
            }
            [b'.', b'3', b'f', ..] => {
                let _ = write!(s, ".{:03}", ns / 1_000_000);
                3
            }
            [b'.', b'6', b'f', ..] => {
                let _ = write!(s, ".{:06}", ns / 1_000);
                3
            }
            [b'.', b'9', b'f', ..] => {
                let _ = write!(s, ".{ns:09}");
                3
            }
            [b'Z', ..] => {
                if t.offset().is_utc() {
                    s.push_str("UTC");
                } else {
                    decalage(&mut s, t, false, true);
                }
                1
            }
            [b'z', ..] => {
                decalage(&mut s, t, false, false);
                1
            }
            [b':', b'z', ..] => {
                decalage(&mut s, t, false, true);
                2
            }
            [b'%', ..] => {
                s.push('%');
                1
            }
            [b'n', ..] => {
                s.push('\n');
                1
            }
            [b't', ..] => {
                s.push('\t');
                1
            }
            // Spécification inconnue : recopiée telle quelle.
            _ => {
                s.push('%');
                0
            }
        };
        reste = &spec[lus..];
    }
    s.push_str(reste);
    s
}

/// Nombre sur deux chiffres au moins (`%m`, `%d`, `%H`…).
fn deux(s: &mut String, v: i32) -> usize {
    let _ = write!(s, "{v:02}");
    1
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn motifs_rares() {
        let t = OffsetDateTime::from_unix_timestamp(1_795_610_096).unwrap();
        assert_eq!(
            motif(t, "%e|%B|%h|%Z|%z|%:z|%%|%q|%"),
            "25|November|Nov|UTC|+0000|+00:00|%|%q|%"
        );
        assert_eq!(motif(t, "%n%t%.f"), "\n\t");
        assert_eq!(motif(t, "é%Hà"), "é12à");
    }
}

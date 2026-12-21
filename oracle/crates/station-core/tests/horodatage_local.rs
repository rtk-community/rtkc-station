//! Heure locale de la Station (Diagnostics : « reparti le … »), figée avant le remplacement
//! de chrono par time. Valeurs produites par chrono 0.4.45. Binaire d'essai à part : il fixe
//! la variable TZ pour tout le processus.

use station_core::lifecycle::fmt_ms;

#[test]
fn heure_locale_selon_tz() {
    // Règle POSIX de l'heure de Paris : aucun fichier de zone nécessaire.
    std::env::set_var("TZ", "CET-1CEST,M3.5.0,M10.5.0/3");
    // Hiver (UTC+1).
    assert_eq!(fmt_ms(1_795_610_096_000), "25/11/2026 à 13:34");
    // Été (UTC+2).
    assert_eq!(fmt_ms(1_784_025_000_000), "14/07/2026 à 12:30");
    // Passage à l'heure d'été, le 29/03/2026 à 01:00 UTC.
    assert_eq!(fmt_ms(1_774_745_999_000), "29/03/2026 à 01:59");
    assert_eq!(fmt_ms(1_774_746_000_000), "29/03/2026 à 03:00");
    // Retour à l'heure d'hiver, le 25/10/2026 à 01:00 UTC.
    assert_eq!(fmt_ms(1_792_889_999_000), "25/10/2026 à 02:59");
    assert_eq!(fmt_ms(1_792_890_000_000), "25/10/2026 à 02:00");
    // Avant 1970.
    assert_eq!(fmt_ms(-1_000), "01/01/1970 à 00:59");
    // Hors des dates représentables.
    assert_eq!(fmt_ms(i64::MAX), "?");
    assert_eq!(fmt_ms(i64::MIN), "?");
    // Zone fixe sans changement d'heure.
    std::env::set_var("TZ", "UTC0");
    std::thread::sleep(std::time::Duration::from_millis(1100));
    assert_eq!(fmt_ms(1_795_610_096_000), "25/11/2026 à 12:34");
}

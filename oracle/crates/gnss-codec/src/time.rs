//! Échelles de temps GNSS et calcul de latence d'un flux à partir de l'époque MSM.

use crate::msm::MsmEpoch;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::RwLock;

/// Secondes intercalaires GPS − UTC (valeur en vigueur depuis le 1er janvier 2017) : valeur par
/// défaut, complétée par les sauts que les signaux annoncent (voir [`set_signal_leaps`]).
pub const GPS_UTC_LEAP_S: i64 = 18;
/// Début du temps GPS (6 janvier 1980) en secondes Unix.
const GPS_EPOCH_UNIX_S: i64 = 315_964_800;
const WEEK_MS: i64 = 604_800_000;
const DAY_MS: i64 = 86_400_000;

/// Sauts appris des signaux : (minuit UTC en secondes Unix, GPS − UTC à partir de là), croissant.
/// Tenus à jour par la source GPS − UTC du moteur (`gnss_engine::time::LeapSource`).
static SIGNAL_LEAPS: RwLock<Vec<(i64, i64)>> = RwLock::new(Vec::new());
static SIGNAL_ACTIVE: AtomicBool = AtomicBool::new(false);

/// Remplace les sauts appris des signaux (minuit UTC en secondes Unix, GPS − UTC).
pub fn set_signal_leaps(leaps: &[(i64, i64)]) {
    let mut v = leaps.to_vec();
    v.sort_unstable();
    let active = !v.is_empty();
    match SIGNAL_LEAPS.write() {
        Ok(mut g) => *g = v,
        Err(p) => *p.into_inner() = v,
    }
    SIGNAL_ACTIVE.store(active, Ordering::Release);
}

/// GPS − UTC (s) à un instant UTC en ms Unix : [`GPS_UTC_LEAP_S`] sauf saut appris des signaux.
pub fn gps_utc_leap_s(unix_ms: i64) -> i64 {
    if SIGNAL_ACTIVE.load(Ordering::Acquire) {
        let unix_s = unix_ms.div_euclid(1000);
        let g = match SIGNAL_LEAPS.read() {
            Ok(g) => g,
            Err(p) => p.into_inner(),
        };
        if let Some(&(_, leap)) = g.iter().rev().find(|(start, _)| unix_s >= *start) {
            return leap;
        }
    }
    GPS_UTC_LEAP_S
}

/// GPS − UTC (s) en vigueur maintenant.
pub fn current_gps_utc_leap_s() -> i64 {
    gps_utc_leap_s(now_unix_ms())
}

/// Millisecondes depuis le début de la semaine GPS courante, pour un instant UTC donné en ms Unix.
pub fn gps_tow_ms(unix_ms: i64) -> i64 {
    let gps_ms = unix_ms - GPS_EPOCH_UNIX_S * 1000 + gps_utc_leap_s(unix_ms) * 1000;
    gps_ms.rem_euclid(WEEK_MS)
}

/// Numéro de semaine GPS.
pub fn gps_week(unix_ms: i64) -> i64 {
    (unix_ms - GPS_EPOCH_UNIX_S * 1000 + gps_utc_leap_s(unix_ms) * 1000).div_euclid(WEEK_MS)
}

fn fold_week(d: i64) -> i64 {
    let d = d.rem_euclid(WEEK_MS);
    if d > WEEK_MS / 2 {
        d - WEEK_MS
    } else {
        d
    }
}

/// Latence (ms) = heure de réception − heure de l'époque observée. Positive si l'époque est passée.
/// `None` si l'époque GLONASS a un jour inconnu.
pub fn latency_ms(epoch: &MsmEpoch, now_unix_ms: i64) -> Option<i64> {
    let now_tow = gps_tow_ms(now_unix_ms);
    match *epoch {
        MsmEpoch::GpsTow(tow) => Some(fold_week(now_tow - tow as i64)),
        // BDT = GPST − 14 s.
        MsmEpoch::BdsTow(tow) => Some(fold_week(now_tow - 14_000 - tow as i64)),
        MsmEpoch::Glonass { day, tod_ms } => {
            if day > 6 {
                // Jour inconnu : on compare sur la journée seulement.
                let glo_ms = (now_unix_ms + 3 * 3_600_000).rem_euclid(DAY_MS);
                let mut d = (glo_ms - tod_ms as i64).rem_euclid(DAY_MS);
                if d > DAY_MS / 2 {
                    d -= DAY_MS;
                }
                return Some(d);
            }
            // Temps GLONASS = UTC + 3 h ; le 1er janvier 1970 était un jeudi (jour 4, dimanche = 0).
            let glo_ms = now_unix_ms + 3 * 3_600_000;
            let days = glo_ms.div_euclid(DAY_MS);
            let dow = (days + 4).rem_euclid(7);
            let now_week_ms = dow * DAY_MS + glo_ms.rem_euclid(DAY_MS);
            let epoch_week_ms = day as i64 * DAY_MS + tod_ms as i64;
            Some(fold_week(now_week_ms - epoch_week_ms))
        }
    }
}

/// Instant présent en ms Unix.
pub fn now_unix_ms() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as i64)
        .unwrap_or(0)
}

#[cfg(test)]
mod tests {
    use super::*;

    // 2026-10-31T09:00:00Z
    const NOW: i64 = 1_793_437_200_000;

    #[test]
    fn latence_gps_et_bds() {
        let tow = gps_tow_ms(NOW);
        assert_eq!(
            latency_ms(&MsmEpoch::GpsTow((tow - 850) as u32), NOW),
            Some(850)
        );
        assert_eq!(
            latency_ms(&MsmEpoch::BdsTow((tow - 14_000 - 300) as u32), NOW),
            Some(300)
        );
    }

    #[test]
    fn latence_a_cheval_sur_la_semaine() {
        // Époque observée 1 s avant la fin de semaine, réception 0,5 s après.
        let start_of_week = NOW - gps_tow_ms(NOW);
        let now = start_of_week + 500;
        assert_eq!(
            latency_ms(&MsmEpoch::GpsTow((WEEK_MS - 1000) as u32), now),
            Some(1500)
        );
    }

    #[test]
    fn latence_glonass() {
        let glo_ms = NOW + 3 * 3_600_000;
        let days = glo_ms.div_euclid(DAY_MS);
        let dow = ((days + 4).rem_euclid(7)) as u8;
        let tod = glo_ms.rem_euclid(DAY_MS) as u32 - 1200;
        assert_eq!(
            latency_ms(
                &MsmEpoch::Glonass {
                    day: dow,
                    tod_ms: tod
                },
                NOW
            ),
            Some(1200)
        );
        assert_eq!(
            latency_ms(
                &MsmEpoch::Glonass {
                    day: 7,
                    tod_ms: tod
                },
                NOW
            ),
            Some(1200)
        );
    }

    /// Saut appris des signaux (ici en 2040, loin des dates des autres essais) : GPS − UTC passe à
    /// 19 s à minuit UTC et pas avant ; sans saut, 18 s partout comme avant.
    #[test]
    fn saut_appris_des_signaux() {
        // 2040-01-01 00:00:00 UTC.
        let leap_unix_s = 2_208_988_800;
        assert_eq!(gps_utc_leap_s(leap_unix_s * 1000), GPS_UTC_LEAP_S);
        let tow_before = gps_tow_ms(leap_unix_s * 1000 + 5000);
        set_signal_leaps(&[(leap_unix_s, 19)]);
        assert_eq!(gps_utc_leap_s(leap_unix_s * 1000 - 1), 18);
        assert_eq!(gps_utc_leap_s(leap_unix_s * 1000), 19);
        assert_eq!(gps_tow_ms(leap_unix_s * 1000 + 5000), tow_before + 1000);
        assert_eq!(gps_utc_leap_s(NOW), 18);
        set_signal_leaps(&[]);
        assert_eq!(gps_utc_leap_s(leap_unix_s * 1000 + 5000), GPS_UTC_LEAP_S);
    }

    #[test]
    fn samedi_31_octobre_2026() {
        // 2026-10-31 est un samedi : jour GLONASS 6 à 09:00 UTC (12:00 heure GLONASS).
        let glo_ms = NOW + 3 * 3_600_000;
        assert_eq!((glo_ms.div_euclid(DAY_MS) + 4).rem_euclid(7), 6);
        assert_eq!(gps_week(NOW), 2442);
    }
}

//! Heure locale du système, comme `chrono::Local` sous Unix.
//!
//! chrono lisait déjà les zones avec une copie de tz-rs : même ordre de recherche ici.
//! 1. `TZ` : vide = UTC ; sinon chemin, nom de zone (`Europe/Paris`) ou règle POSIX ;
//!    sans `TZ`, `/etc/localtime`.
//! 2. En cas d'échec, la zone nommée par le lien `/etc/localtime` ou par `/etc/timezone`
//!    (comme iana-time-zone), lue dans `/usr/share/zoneinfo`.
//! 3. Sinon UTC.
//!
//! Pas de cache (chrono relisait au plus une fois par seconde) : seul l'affichage de
//! Diagnostics s'en sert.

use time::{OffsetDateTime, UtcOffset};
use tz::{TimeZone, TimeZoneSettings};

const DOSSIERS: &[&str] = &[
    "/usr/share/zoneinfo",
    "/share/zoneinfo",
    "/etc/zoneinfo",
    "/usr/share/lib/zoneinfo",
];

fn lire(chemin: &str) -> Result<Vec<u8>, Box<dyn std::error::Error + Send + Sync + 'static>> {
    Ok(std::fs::read(chemin)?)
}

const REGLAGES: TimeZoneSettings<'static> = TimeZoneSettings::new(DOSSIERS, lire);

fn zone_du_systeme() -> Option<TimeZone> {
    const PREFIXES: &[&str] = &[
        "/usr/share/zoneinfo/",
        "../usr/share/zoneinfo/",
        "/etc/zoneinfo/",
        "../etc/zoneinfo/",
    ];
    let nom = std::fs::read_link("/etc/localtime")
        .ok()
        .and_then(|l| l.into_os_string().into_string().ok())
        .and_then(|l| {
            PREFIXES
                .iter()
                .find_map(|p| l.strip_prefix(p).map(str::to_string))
        })
        .or_else(|| {
            std::fs::read_to_string("/etc/timezone")
                .ok()
                .map(|s| s.trim_end().to_string())
        })?;
    REGLAGES
        .parse_posix_tz(&format!("/usr/share/zoneinfo/{nom}"))
        .ok()
}

fn zone() -> TimeZone {
    let tz = std::env::var("TZ").ok();
    let lue = match tz.as_deref() {
        Some("") => return TimeZone::utc(),
        Some(tz) => REGLAGES.parse_posix_tz(tz),
        None => REGLAGES.parse_posix_tz("localtime"),
    };
    lue.ok()
        .or_else(zone_du_systeme)
        .unwrap_or_else(TimeZone::utc)
}

/// Le même instant, avec le décalage local du moment.
pub(crate) fn vers_local(t: OffsetDateTime) -> OffsetDateTime {
    let decalage = zone()
        .find_local_time_type(t.unix_timestamp())
        .ok()
        .and_then(|l| UtcOffset::from_whole_seconds(l.ut_offset()).ok())
        .unwrap_or(UtcOffset::UTC);
    t.to_offset(decalage)
}

#[cfg(test)]
mod tests {
    #[test]
    fn regle_posix_et_utc() {
        let paris = tz::TimeZone::from_posix_tz("CET-1CEST,M3.5.0,M10.5.0/3").unwrap();
        assert_eq!(
            paris
                .find_local_time_type(1_795_610_096)
                .unwrap()
                .ut_offset(),
            3600
        );
        assert_eq!(
            paris
                .find_local_time_type(1_784_025_000)
                .unwrap()
                .ut_offset(),
            7200
        );
    }
}

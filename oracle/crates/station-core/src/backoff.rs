//! Règles de reconnexion de la source NTRIP — document 7 du contrat d'API (`docs/contrat-api/07-reconnexion.md`).
//!
//! délai = max(minimum, min(plafond, base × 2^tentatives) × gigue), gigue uniforme dans [0,5 ; 1,0].
//! Les minimums priment sur la gigue. Le compteur revient à zéro après 60 s de connexion stable.

use std::time::Duration;

/// Ce qui a mis fin à la tentative ou à la session.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Cause {
    /// Coupure TCP, fin de flux, délai dépassé, refus de connexion.
    Disconnect,
    /// 409 : point de montage déjà alimenté.
    Conflict,
    /// 401 ou `ERROR - Bad Password`.
    Unauthorized,
    /// 404 ou sourcetable : point de montage inconnu, en quarantaine ou archivé.
    NotFound,
}

/// Durée de connexion au-delà de laquelle le compteur de tentatives revient à zéro.
pub const STABLE_AFTER: Duration = Duration::from_secs(60);
/// 409 cumulés au-delà desquels on signale qu'une autre machine alimente sans doute le point de montage.
pub const CONFLICT_HINT_AFTER: Duration = Duration::from_secs(75);

#[derive(Debug, Default, Clone)]
pub struct Backoff {
    attempts: u32,
    conflict_total: Duration,
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Decision {
    pub wait: Duration,
    /// Indice (pas une preuve) qu'une autre machine alimente ce point de montage.
    pub conflict_hint: bool,
}

impl Backoff {
    pub fn new() -> Self {
        Self::default()
    }

    /// À appeler à la fin d'une session qui a duré `connected_for`.
    pub fn session_ended(&mut self, connected_for: Duration) {
        if connected_for >= STABLE_AFTER {
            self.attempts = 0;
        }
        self.conflict_total = Duration::ZERO;
    }

    /// Délai avant la prochaine tentative, `jitter` dans [0,5 ; 1,0].
    pub fn next(&mut self, cause: Cause, jitter: f64) -> Decision {
        let jitter = jitter.clamp(0.5, 1.0);
        let (min, base, cap) = match cause {
            Cause::Disconnect => (5.0, 5.0, 120.0),
            Cause::Conflict => (15.0, 15.0, 120.0),
            // Arrêt de la boucle : un essai toutes les 10 min au plus.
            Cause::Unauthorized => (600.0, 600.0, 600.0),
            Cause::NotFound => (300.0, 300.0, 300.0),
        };
        let exp = base * 2f64.powi(self.attempts.min(16) as i32);
        let wait = (exp.min(cap) * jitter).max(min);
        self.attempts = self.attempts.saturating_add(1);
        if cause == Cause::Conflict {
            self.conflict_total += Duration::from_secs_f64(wait);
        } else {
            self.conflict_total = Duration::ZERO;
        }
        Decision {
            wait: Duration::from_secs_f64(wait),
            conflict_hint: cause == Cause::Conflict && self.conflict_total >= CONFLICT_HINT_AFTER,
        }
    }

    pub fn attempts(&self) -> u32 {
        self.attempts
    }
}

/// Gigue uniforme dans [0,5 ; 1,0].
pub fn jitter() -> f64 {
    use rand::Rng;
    rand::thread_rng().gen_range(0.5..=1.0)
}

/// Classe une erreur de connexion NTRIP selon le document 7.
pub fn classify(e: &ntrip::NtripError) -> Cause {
    use ntrip::NtripError::*;
    match e {
        Unauthorized => Cause::Unauthorized,
        MountpointNotFound => Cause::NotFound,
        Conflict => Cause::Conflict,
        BadResponse(s) if s.contains("409") => Cause::Conflict,
        _ => Cause::Disconnect,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn s(d: Decision) -> f64 {
        d.wait.as_secs_f64()
    }

    #[test]
    fn coupure_premiere_reprise_a_5_s_puis_recul_plafonne() {
        let mut b = Backoff::new();
        assert_eq!(s(b.next(Cause::Disconnect, 0.5)), 5.0); // la gigue ne raccourcit pas le minimum
        assert_eq!(s(b.next(Cause::Disconnect, 1.0)), 10.0);
        assert_eq!(s(b.next(Cause::Disconnect, 1.0)), 20.0);
        for _ in 0..10 {
            b.next(Cause::Disconnect, 1.0);
        }
        assert_eq!(s(b.next(Cause::Disconnect, 1.0)), 120.0);
        assert_eq!(s(b.next(Cause::Disconnect, 0.5)), 60.0);
    }

    #[test]
    fn compteur_remis_a_zero_apres_60_s_stables() {
        let mut b = Backoff::new();
        for _ in 0..5 {
            b.next(Cause::Disconnect, 1.0);
        }
        b.session_ended(Duration::from_secs(30));
        assert!(s(b.next(Cause::Disconnect, 1.0)) > 5.0);
        b.session_ended(Duration::from_secs(61));
        assert_eq!(s(b.next(Cause::Disconnect, 1.0)), 5.0);
    }

    #[test]
    fn conflit_15_s_au_moins_et_indice_apres_75_s_cumules() {
        let mut b = Backoff::new();
        let d1 = b.next(Cause::Conflict, 0.5);
        assert_eq!(s(d1), 15.0);
        assert!(!d1.conflict_hint);
        let d2 = b.next(Cause::Conflict, 1.0); // 30 → cumul 45
        assert!(!d2.conflict_hint);
        let d3 = b.next(Cause::Conflict, 1.0); // 60 → cumul 105
        assert!(d3.conflict_hint);
        assert_eq!(s(b.next(Cause::Conflict, 1.0)), 120.0);
    }

    #[test]
    fn mot_de_passe_refuse_10_min_et_point_inconnu_5_min() {
        let mut b = Backoff::new();
        assert_eq!(s(b.next(Cause::Unauthorized, 0.5)), 600.0);
        assert_eq!(s(b.next(Cause::Unauthorized, 1.0)), 600.0);
        assert_eq!(s(b.next(Cause::NotFound, 0.5)), 300.0);
    }

    #[test]
    fn classement_des_erreurs() {
        use ntrip::NtripError as E;
        assert_eq!(classify(&E::Unauthorized), Cause::Unauthorized);
        assert_eq!(classify(&E::MountpointNotFound), Cause::NotFound);
        assert_eq!(classify(&E::Conflict), Cause::Conflict);
        assert_eq!(classify(&E::Timeout("en-têtes")), Cause::Disconnect);
    }
}

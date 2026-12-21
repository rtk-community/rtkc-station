//! Verrous standard sans panique en cascade (même règle que `rtkc_hub::sync`).
//!
//! Un `Mutex` ou un `RwLock` de la bibliothèque standard est « empoisonné » quand une tâche panique
//! en le tenant ; `lock().unwrap()` panique alors à chaque usage suivant, et une seule erreur fait
//! tomber toutes les tâches qui partagent la donnée. Les données gardées ici sont des caches, des
//! compteurs et des états courants, cohérents champ par champ : on reprend la garde et on continue.

use std::sync::{Mutex, MutexGuard, PoisonError, RwLock, RwLockReadGuard, RwLockWriteGuard};

/// Prise d'un `Mutex` qui reprend la garde d'un verrou empoisonné au lieu de paniquer.
pub trait Recover<T: ?Sized> {
    fn recover(&self) -> MutexGuard<'_, T>;
}

impl<T: ?Sized> Recover<T> for Mutex<T> {
    fn recover(&self) -> MutexGuard<'_, T> {
        self.lock().unwrap_or_else(PoisonError::into_inner)
    }
}

/// Lecture et écriture d'un `RwLock` sans panique en cascade.
pub trait RecoverRw<T: ?Sized> {
    fn read_recover(&self) -> RwLockReadGuard<'_, T>;
    fn write_recover(&self) -> RwLockWriteGuard<'_, T>;
}

impl<T: ?Sized> RecoverRw<T> for RwLock<T> {
    fn read_recover(&self) -> RwLockReadGuard<'_, T> {
        self.read().unwrap_or_else(PoisonError::into_inner)
    }
    fn write_recover(&self) -> RwLockWriteGuard<'_, T> {
        self.write().unwrap_or_else(PoisonError::into_inner)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Arc;

    #[test]
    fn verrou_empoisonne_repris() {
        let m = Arc::new(Mutex::new(1));
        let r = Arc::new(RwLock::new(1));
        let (m2, r2) = (m.clone(), r.clone());
        let _ = std::thread::spawn(move || {
            let _g = m2.lock().unwrap();
            let _w = r2.write().unwrap();
            panic!("panique volontaire");
        })
        .join();
        assert!(m.is_poisoned() && r.is_poisoned());
        *m.recover() += 1;
        *r.write_recover() += 1;
        assert_eq!((*m.recover(), *r.read_recover()), (2, 2));
    }
}

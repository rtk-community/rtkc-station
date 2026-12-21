//! Suivi du mouvement d'une antenne à partir d'une série de solutions RTK fixées, exprimées en
//! écarts Est, Nord, Haut (m) à sa position déclarée. Partagé par la Station (contrôle de position
//! par la base elle-même) et par le hub (mouvement rapide vu depuis les voisines), à la manière du
//! « Rapid Motion Engine » de Trimble Pivot et du « Site Monitor » des serveurs Leica :
//!
//! - **mouvement brusque** : trois solutions fixées d'affilée à plus de 3 cm en plan (4,5 cm en
//!   hauteur) de la médiane de la minute qui précède → `moved`, gardé 10 min ;
//! - **écart durable** : médiane de la fenêtre (10 min par défaut) à plus de 1,5 cm en plan ou
//!   2,5 cm en hauteur → `drift`.
//!
//! Aucune dépendance d'horloge : les instants (ms) sont fournis par l'appelant.

use std::collections::VecDeque;

/// Seuil d'un mouvement brusque (m) et nombre de solutions fixées qui le confirment.
pub const JUMP_M: f64 = 0.03;
pub const JUMP_EPOCHS: usize = 3;
/// Écart durable toléré, en plan et en hauteur (m).
pub const DRIFT_H_M: f64 = 0.015;
/// Durée couverte par les solutions fixées avant de juger un écart durable : la moitié de la
/// fenêtre, 90 s au plus. Au démarrage, une trentaine de solutions cinématiques ne distinguent pas
/// 2,5 cm de hauteur du bruit (fausse alerte vue dans l'e2e du 6/11, résolue 10 s plus tard).
pub const SETTLE_MAX_MS: i64 = 90_000;
pub const DRIFT_V_M: f64 = 0.025;
/// Une alerte de mouvement brusque reste levée 10 min.
pub const JUMP_HOLD_MS: i64 = 600_000;
/// Fenêtre par défaut de l'écart durable (ms).
pub const WINDOW_MS: i64 = 600_000;
/// Ancienneté maximale des solutions de comparaison d'un mouvement brusque (ms).
const BEFORE_MAX_MS: i64 = 600_000;
/// Nombre maximal d'époques gardées, quelle que soit la fenêtre : si l'instant fourni n'avance
/// plus (flux figé, époque rejouée), la fenêtre en temps ne purge rien.
const MAX_KEPT: usize = 100_000;

/// Écarts Est, Nord, Haut (m) des solutions fixées, avec leur instant (ms).
pub struct Track {
    pub window_ms: i64,
    pub fixes: VecDeque<(i64, [f64; 3])>,
    pub epochs: VecDeque<(i64, bool)>,
    pub jump_at: Option<i64>,
    pub jump: Option<[f64; 3]>,
}

impl Default for Track {
    fn default() -> Self {
        Self::new(WINDOW_MS)
    }
}

fn median(mut v: Vec<f64>) -> f64 {
    v.sort_by(|a, b| a.total_cmp(b));
    let n = v.len();
    if n == 0 {
        return 0.0;
    }
    if n % 2 == 1 {
        v[n / 2]
    } else {
        (v[n / 2 - 1] + v[n / 2]) / 2.0
    }
}

fn med3(pts: &[[f64; 3]]) -> [f64; 3] {
    [0, 1, 2].map(|k| median(pts.iter().map(|p| p[k]).collect()))
}

impl Track {
    pub fn new(window_ms: i64) -> Self {
        Self {
            window_ms: window_ms.max(10_000),
            fixes: VecDeque::new(),
            epochs: VecDeque::new(),
            jump_at: None,
            jump: None,
        }
    }

    /// Une époque traitée (fixée ou non) à `t` ; `enu` pour une solution fixée. Rend vrai quand
    /// cette époque révèle un nouveau mouvement brusque.
    pub fn push(&mut self, t: i64, enu: Option<[f64; 3]>) -> bool {
        let w = self.window_ms;
        // Une solution « fixée » non finie (NaN sorti d'un filtre) n'est pas une solution : gardée,
        // elle rendait la médiane NaN, et toutes les comparaisons aux seuils fausses — l'état
        // restait « ok » et aucun mouvement n'était plus signalé.
        let enu = enu.filter(|e| e.iter().all(|v| v.is_finite()));
        self.epochs.push_back((t, enu.is_some()));
        while self.epochs.len() > MAX_KEPT
            || self
                .epochs
                .front()
                .is_some_and(|(x, _)| t.saturating_sub(*x) > w)
        {
            self.epochs.pop_front();
        }
        let Some(e) = enu else {
            return false;
        };
        // Mouvement brusque : comparé à la médiane des 60 solutions fixées qui précèdent les 3
        // dernières, sur 10 min au plus. Un déplacement brusque fait souvent perdre la fixation
        // quelques dizaines de secondes : la comparaison enjambe ce trou.
        let before: Vec<[f64; 3]> = self
            .fixes
            .iter()
            .rev()
            .skip(JUMP_EPOCHS - 1)
            .take_while(|(x, _)| t.saturating_sub(*x) <= BEFORE_MAX_MS)
            .take(60)
            .map(|(_, p)| *p)
            .collect();
        self.fixes.push_back((t, e));
        while self.fixes.len() > MAX_KEPT
            || self
                .fixes
                .front()
                .is_some_and(|(x, _)| t.saturating_sub(*x) > w)
        {
            self.fixes.pop_front();
        }
        // Pas de verdict avant que les solutions fixées couvrent la moitié de la fenêtre (90 s au
        // plus), comme pour l'écart durable : au démarrage (ou après une longue perte de fixation),
        // une première fixation fausse de quelques centimètres puis la bonne ressemblent à un saut
        // (fausse alerte critique vue dans l'e2e du 7/11, 36 s après le démarrage, 14,5 cm en
        // hauteur sur deux chaînes à la fois).
        if before.len() < 20 || self.fixes.len() < JUMP_EPOCHS || !self.settled() {
            return false;
        }
        let m = med3(&before);
        let recent: Vec<[f64; 3]> = self
            .fixes
            .iter()
            .rev()
            .take(JUMP_EPOCHS)
            .map(|(_, p)| *p)
            .collect();
        let moved = |p: &[f64; 3]| {
            let dh = ((p[0] - m[0]).powi(2) + (p[1] - m[1]).powi(2)).sqrt();
            dh > JUMP_M || (p[2] - m[2]).abs() > JUMP_M * 1.5
        };
        if recent.iter().all(moved) && self.jump_at.is_none_or(|j| t - j > 60_000) {
            let r = med3(&recent);
            self.jump = Some([r[0] - m[0], r[1] - m[1], r[2] - m[2]]);
            self.jump_at = Some(t);
            return true;
        }
        false
    }

    /// Médiane des écarts sur la fenêtre (au moins 30 solutions fixées).
    pub fn median(&self) -> Option<[f64; 3]> {
        let pts: Vec<[f64; 3]> = self.fixes.iter().map(|(_, p)| *p).collect();
        (pts.len() >= 30).then(|| med3(&pts))
    }

    pub fn fixed_pct(&self) -> f64 {
        if self.epochs.is_empty() {
            return 0.0;
        }
        let f = self.epochs.iter().filter(|(_, x)| *x).count();
        (f as f64 / self.epochs.len() as f64 * 1000.0).round() / 10.0
    }

    /// Les solutions fixées couvrent assez de temps pour juger un écart durable.
    pub fn settled(&self) -> bool {
        match (self.fixes.front(), self.fixes.back()) {
            (Some(a), Some(b)) => b.0 - a.0 >= (self.window_ms / 2).min(SETTLE_MAX_MS),
            _ => false,
        }
    }

    /// Mouvement brusque encore à signaler à `now` (10 min après sa détection).
    pub fn moved(&self, now: i64) -> bool {
        self.jump_at.is_some_and(|j| now - j < JUMP_HOLD_MS)
    }

    /// État : `waiting`, `converging`, `ok`, `drift`, `moved`.
    pub fn state(&self, now: i64) -> &'static str {
        if self.moved(now) {
            return "moved";
        }
        match self.median() {
            None if self.epochs.is_empty() => "waiting",
            None => "converging",
            Some(_) if !self.settled() => "converging",
            Some(m)
                if (m[0].powi(2) + m[1].powi(2)).sqrt() > DRIFT_H_M || m[2].abs() > DRIFT_V_M =>
            {
                "drift"
            }
            Some(_) => "ok",
        }
    }
}

/// Qui a bougé, d'après les mouvements brusques récents des liaisons (base ← référence),
/// indépendantes : la liaison inverse (A ← B pour B ← A) ne confirme rien. Si la base B a bougé de
/// Δ, ses liaisons B ← X voient toutes +Δ ; si la référence A a bougé de Δ, les liaisons Y ← A
/// voient toutes −Δ, et ses propres liaisons A ← X voient +Δ. Deux sauts ne se confirment que
/// s'ils sont simultanés (`tol_ms`) **et** de même vecteur, au centimètre près.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Culprit {
    Base(String),
    Reference(String),
    Either { base: String, reference: String },
}

/// Un mouvement brusque vu par une liaison : base, référence, instant (ms), saut E/N/H (m).
pub type Jump = (String, String, i64, [f64; 3]);

/// Deux sauts de même vecteur, au centimètre près (30 % au-delà de 5 cm).
pub fn same_jump(a: &[f64; 3], b: &[f64; 3]) -> bool {
    let d = ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)).sqrt();
    let n = (a[0].powi(2) + a[1].powi(2) + a[2].powi(2)).sqrt();
    d <= (0.3 * n).max(0.015)
}

/// `jumps` : mouvements brusques récents ; `link` : la liaison qui vient d'en voir un, à `t`, de
/// vecteur `d` ; tolérance de simultanéité `tol_ms`.
pub fn culprit(jumps: &[Jump], link: (&str, &str), t: i64, d: [f64; 3], tol_ms: i64) -> Culprit {
    let (base, reference) = link;
    let near = |x: i64| (x - t).abs() <= tol_ms;
    let neg = [-d[0], -d[1], -d[2]];
    let base_seen_elsewhere = jumps
        .iter()
        .any(|(b, r, x, v)| b == base && r != reference && near(*x) && same_jump(v, &d));
    if base_seen_elsewhere {
        return Culprit::Base(base.to_string());
    }
    // La référence vue bouger depuis une autre base (même −Δ), ou elle-même contrôlée et vue
    // bouger (+Δ, soit l'opposé de ce que voit cette liaison).
    let ref_seen_elsewhere = jumps.iter().any(|(b, r, x, v)| {
        near(*x)
            && ((r == reference && b != base && same_jump(v, &d))
                || (b == reference && r != base && same_jump(v, &neg)))
    });
    if ref_seen_elsewhere {
        return Culprit::Reference(reference.to_string());
    }
    Culprit::Either {
        base: base.to_string(),
        reference: reference.to_string(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Solutions « fixées » non finies au milieu d'un écart durable : ignorées, l'écart reste
    /// signalé (avant : médiane NaN, état « ok »). Et un instant qui n'avance plus ne fait pas
    /// grossir les files sans limite.
    #[test]
    fn solution_non_finie_ignoree_et_files_bornees() {
        let mut tr = Track::new(60_000);
        for k in 0..120i64 {
            tr.push(k * 1000, Some([0.05, 0.0, 0.0]));
            tr.push(k * 1000 + 500, Some([f64::NAN, 0.0, f64::INFINITY]));
        }
        let m = tr.median().expect("médiane");
        assert!(m.iter().all(|v| v.is_finite()));
        assert_eq!(tr.state(120_000), "drift");
        assert!((tr.fixed_pct() - 50.0).abs() < 2.0, "{}", tr.fixed_pct());
        // Horloge figée : la purge par le temps ne retire rien, la borne de taille si.
        for _ in 0..MAX_KEPT + 500 {
            tr.push(200_000, Some([0.0; 3]));
        }
        assert!(tr.fixes.len() <= MAX_KEPT && tr.epochs.len() <= MAX_KEPT);
        // Instants extrêmes : pas de débordement.
        tr.push(i64::MAX, Some([0.0; 3]));
        tr.push(i64::MIN, None);
    }

    #[test]
    fn mouvement_brusque_puis_ecart_durable() {
        let mut t = Track::default();
        let t0 = 1_000_000;
        for k in 0..120 {
            let n = (k % 5) as f64 * 0.001;
            assert!(!t.push(t0 + k * 1000, Some([n, -n, 2.0 * n])));
        }
        assert_eq!(t.state(t0 + 120_000), "ok");
        let mut seen = 0;
        for k in 120..124 {
            if t.push(t0 + k * 1000, Some([0.05, 0.0, 0.0])) {
                seen += 1;
            }
        }
        assert_eq!(seen, 1, "un seul signalement par mouvement");
        assert_eq!(t.state(t0 + 124_000), "moved");
        let j = t.jump.unwrap();
        assert!((j[0] - 0.05).abs() < 0.005, "{j:?}");
        for k in 124..900 {
            t.push(t0 + k * 1000, Some([0.05, 0.0, 0.0]));
        }
        assert_eq!(t.state(t0 + 900_000 + JUMP_HOLD_MS), "drift");
    }

    /// Démarrage : un écart de 2,6 cm en hauteur sur 40 s de solutions n'est pas encore jugé
    /// (fenêtre de 90 s : 45 s requises) ; tenu au-delà, il devient un écart durable.
    #[test]
    fn pas_de_verdict_avant_assez_de_solutions() {
        let mut t = Track::new(90_000);
        for k in 0..40 {
            t.push(k * 1000, Some([0.0, 0.0, -0.026]));
        }
        assert!(t.median().is_some());
        assert_eq!(t.state(40_000), "converging");
        for k in 40..60 {
            t.push(k * 1000, Some([0.0, 0.0, -0.026]));
        }
        assert_eq!(t.state(60_000), "drift");
        // Fenêtre de 10 min : 90 s suffisent.
        let mut t = Track::default();
        for k in 0..80 {
            t.push(k * 1000, Some([0.0, 0.0, 0.0]));
        }
        assert_eq!(t.state(80_000), "converging");
        for k in 80..95 {
            t.push(k * 1000, Some([0.0, 0.0, 0.0]));
        }
        assert_eq!(t.state(95_000), "ok");
    }

    /// Démarrage : 25 s sur une fixation fausse (14,5 cm en hauteur) puis la bonne : pas de saut
    /// signalé (e2e du 7/11) ; un vrai saut après 90 s de solutions l'est toujours.
    #[test]
    fn fixation_fausse_au_demarrage_sans_alerte() {
        let mut t = Track::default();
        for k in 0..25 {
            assert!(!t.push(k * 1000, Some([0.0, 0.0, -0.145])));
        }
        for k in 25..200 {
            assert!(
                !t.push(k * 1000, Some([0.0, 0.0, 0.0])),
                "saut signalé à {k} s"
            );
        }
        assert_eq!(t.state(200_000), "ok");
        let mut seen = false;
        for k in 200..205 {
            seen |= t.push(k * 1000, Some([0.05, 0.0, 0.0]));
        }
        assert!(seen && t.state(205_000) == "moved");
        // Fenêtre courte (90 s, e2e de la station) : même chose.
        let mut t = Track::new(90_000);
        for k in 0..20 {
            assert!(!t.push(k * 1000, Some([0.0, 0.0, -0.145])));
        }
        for k in 20..120 {
            assert!(
                !t.push(k * 1000, Some([0.0, 0.0, 0.0])),
                "saut signalé à {k} s"
            );
        }
    }

    #[test]
    fn bruit_de_quelques_mm_sans_alerte() {
        let mut t = Track::new(60_000);
        for k in 0..600 {
            let n = ((k * 7919) % 11) as f64 * 0.001 - 0.005;
            assert!(!t.push(k * 1000, Some([n, n / 2.0, 1.5 * n])));
        }
        assert_eq!(t.state(600_000), "ok");
    }

    #[test]
    fn saut_vu_apres_une_perte_de_fixation() {
        let mut t = Track::default();
        for k in 0..120 {
            t.push(k * 1000, Some([0.0, 0.0, 0.0]));
        }
        // 40 s sans fixation après le déplacement, puis les solutions reviennent 5 cm plus loin.
        for k in 120..160 {
            assert!(!t.push(k * 1000, None));
        }
        let mut seen = false;
        for k in 160..165 {
            seen |= t.push(k * 1000, Some([0.05, 0.0, 0.0]));
        }
        assert!(seen && t.state(165_000) == "moved");
    }

    #[test]
    fn coupable_d_apres_les_liaisons() {
        let e = [0.05, 0.0, 0.0];
        let o = [-0.05, 0.0, 0.0];
        let j = |b: &str, r: &str, t: i64, v: [f64; 3]| (b.to_string(), r.to_string(), t, v);
        // Une seule liaison : la base ou sa référence.
        assert_eq!(
            culprit(&[j("B", "A", 10_000, e)], ("B", "A"), 10_000, e, 120_000),
            Culprit::Either {
                base: "B".into(),
                reference: "A".into()
            }
        );
        // B vue bouger de +5 cm depuis A et depuis C : B a bougé.
        let jumps = [j("B", "A", 10_000, e), j("B", "C", 12_000, e)];
        assert_eq!(
            culprit(&jumps, ("B", "C"), 12_000, e, 120_000),
            Culprit::Base("B".into())
        );
        // A vue bouger (−5 cm) depuis B et depuis D : A a bougé.
        let jumps = [j("B", "A", 10_000, o), j("D", "A", 11_000, o)];
        assert_eq!(
            culprit(&jumps, ("D", "A"), 11_000, o, 120_000),
            Culprit::Reference("A".into())
        );
        // A contrôlée depuis X la voit à +5 cm, B ← A à −5 cm : A a bougé.
        let jumps = [j("A", "X", 10_000, e), j("B", "A", 11_000, o)];
        assert_eq!(
            culprit(&jumps, ("B", "A"), 11_000, o, 120_000),
            Culprit::Reference("A".into())
        );
        // Deux sauts simultanés mais différents (5 cm et 70 cm) : pas de confirmation.
        let jumps = [
            j("B", "A", 10_000, e),
            j("D", "A", 11_000, [-0.7, -0.7, 0.0]),
        ];
        assert!(matches!(
            culprit(&jumps, ("D", "A"), 11_000, [-0.7, -0.7, 0.0], 120_000),
            Culprit::Either { .. }
        ));
        // Trop éloignés dans le temps : on ne sait pas.
        let jumps = [j("B", "A", 10_000, e), j("B", "C", 900_000, e)];
        assert!(matches!(
            culprit(&jumps, ("B", "C"), 900_000, e, 120_000),
            Culprit::Either { .. }
        ));
    }
}

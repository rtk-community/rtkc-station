//! Résolution des ambiguïtés en PPP (PPP-AR) et en ligne de base, avec validation.
//!
//! Avec les biais de phase satellites appliqués (ou en simple différence entre stations), les
//! simples différences entre satellites des ambiguïtés flottantes du filtre non combiné sont des
//! entiers. On les fixe par LAMBDA, toutes constellations et bandes ensemble (le satellite de
//! référence d'une constellation et d'une bande est gardé tant qu'il reste éligible, sinon c'est
//! le plus haut).
//!
//! Une fixation fausse publie une coordonnée fausse avec un écart-type millimétrique : elle est
//! donc **validée** avant d'être rendue, et chaque refus dit pourquoi (`ArRefusal`) :
//!
//! 1. **Fixation partielle par taux de réussite** : dans l'espace décorrélé, on garde le plus
//!    grand bloc d'ambiguïtés dont le taux de réussite par bootstrapping (borne inférieure de celui
//!    des moindres carrés entiers) atteint `min_success_rate` (Teunissen et al. 1999). Ce taux ne
//!    dépend que du modèle : il dit si la précision du flottant permet de fixer.
//! 2. **Recherche complète** : une recherche interrompue ne garantit ni le meilleur candidat ni le
//!    deuxième ; on refuse (ou on réduit le bloc).
//! 3. **Test du ratio** sur le bloc (distance du 2e candidat / distance du 1er) ; en cas d'échec,
//!    le bloc est réduit d'une ambiguïté décorrélée (la moins précise) jusqu'à `min_amb`.
//! 4. **Cohérence flottant/entier** : la distance du meilleur candidat (â − ǎ)ᵀ Q⁻¹ (â − ǎ) suit
//!    au plus un χ² à n degrés de liberté si le modèle est juste ; au-delà du quantile
//!    1 − `consistency_alpha`, le flottant n'est pas « près d'un entier » au sens de sa propre
//!    précision (biais de phase faux, saut non détecté, modèle faux). Le test du ratio ne le voit
//!    pas : un biais de 0,3 cycle donne un ratio qui tend vers (0,7/0,3)² ≈ 5,4 à mesure que le
//!    flottant se précise, alors que la distance, elle, croît sans limite. La covariance du test
//!    reçoit une tolérance de biais (`consistency_tolerance_cycles`) : les petits biais inévitables
//!    ne doivent pas tout refuser une fois le flottant convergé. Identification : le satellite
//!    dont le retrait rend le reste cohérent, s'il domine nettement les autres candidats ; il est
//!    écarté et la fixation recommencée. Sans coupable désigné, refus motivé.
//! 5. **Contrôle des résidus** : la solution fixée doit expliquer les phases de l'époque. Un
//!    résidu de phase au-delà de `max_resid_sigma` écarts-types de la mesure (au-delà de ce que le
//!    flottant laissait déjà) trahit un entier faux ou un biais de phase faux : le satellite est
//!    écarté et la fixation recommencée, `max_exclusions` fois au plus. Ce contrôle n'a de force
//!    que sur les simples différences déterminées : après une fixation partielle, les ambiguïtés
//!    restées flottantes absorbent l'erreur, d'où le test de cohérence.
//! 6. **Position déterminée**, si demandé (`max_pos_var_ratio`, réglé pour les lignes de base) :
//!    « fixée » veut dire que la position est celle des entiers. Une fixation partielle peut être
//!    juste et ne rien dire de la position : au début de la convergence, le bloc sûr ne contient
//!    que des combinaisons entre bandes (voies larges), ou tout sauf la combinaison qui porte la
//!    hauteur, et la position contrainte reste celle du flottant (code), au décimètre. On compare
//!    donc la covariance de la position contrainte à celle d'une fixation complète (toutes les
//!    ambiguïtés de nature entière au-dessus du masque d'élévation connues) : si, dans une
//!    direction, la variance dépasse `max_pos_var_ratio` fois celle de la fixation complète, la
//!    solution n'est pas déclarée fixée (`PositionNotFixed`). Mesure sur le banc de ligne de base
//!    nulle du poste d’essai (trois récepteurs sur une antenne, 540 démarrages à froid de 120 s) : sans ce
//!    contrôle, 71 % des démarrages publiaient des époques « fixées » à plus de 5 cm en plan ou
//!    10 cm en hauteur (jusqu'à 1,16 m), toutes avec un rapport ≥ 5 ; en dessous de 2, l'écart
//!    reste sous 1 cm en plan et 7,5 cm en hauteur. Seul le statut change : les entiers sont
//!    validés, et la position contrainte reste publiée avec sa covariance (sur les 617 époques
//!    concernées des 9 cas du banc, elle est plus près de la vérité que le flottant du filtre
//!    dans tous les cas en plan, 3 mm contre 11 cm en médiane, et dans 94 % des cas en hauteur,
//!    14 mm contre 16 cm).
//! 7. **Position précise**, si demandé (`max_pos_sigma_h_m`, `max_pos_sigma_u_m`, réglés pour les
//!    lignes de base) : le contrôle précédent compare à une fixation complète ; il ne dit rien
//!    quand la fixation complète elle-même ne détermine pas la position. C'est le cas d'une
//!    géométrie trop faible : quatre satellites d'une seule constellation et une position libre à
//!    chaque époque (cinématique) ne laissent aucune redondance, et la position des entiers,
//!    pourtant justes, vaut l'ionosphère différentielle multipliée par la dilution de précision,
//!    soit des décimètres. On ne déclare donc pas fixée une solution dont l'écart-type annoncé
//!    dépasse `max_pos_sigma_h_m` en plan ou `max_pos_sigma_u_m` en hauteur
//!    (`PositionImprecise`) : le moteur ne peut pas promettre le centimètre et annoncer lui-même
//!    le décimètre. Mesure sur le banc « lignes de base » (10/11/2026, paire simulée à 8,7 km,
//!    GPS seul ou Galileo seul, 14 sessions d'une heure à 30 s et 8 d'un quart d'heure à 1 Hz,
//!    26 457 époques fixées) : 233 époques « fixées » à plus de 5 cm en plan ou 10 cm en hauteur
//!    (jusqu'à 6,7 m et 9,5 m), **toutes** avec quatre satellites et un écart-type annoncé d'au
//!    moins 13,9 cm en hauteur, 225 en cinématique et 8 en statique. Deux règles les retirent
//!    toutes : « au moins cinq satellites » ou « écart-type annoncé dans la tolérance ». En
//!    cinématique elles retirent presque les mêmes époques (630 et 646 ; outre les fausses, des
//!    époques dans la tolérance mais annoncées à 10 cm ou plus, dont 170 seulement étaient au
//!    centimètre). En statique la première retirerait 2 083 époques justes (16 % des époques
//!    fixées), où la position, accumulée depuis des minutes, reste déterminée avec quatre
//!    satellites ; la seconde n'en retire que 2. C'est donc l'écart-type qui est contrôlé, pas le
//!    nombre de satellites. Seuils : 5 cm en plan (√(σ_est² + σ_nord²)) et 10 cm en hauteur, la
//!    tolérance au-delà de laquelle une époque fixée est comptée fausse ; deux fois plus bas, ils
//!    n'enlèvent aucune fausse fixation de plus et coûtent un quart des époques fixées en
//!    Galileo seul cinématique. En GPS + Galileo (17 437 époques fixées, aucune fausse) le
//!    contrôle ne retire rien, ni sur l'enregistrement réel de la ligne de base nulle du poste d’essai.
//!    Limite : il reste, en une seule constellation, des époques fixées annoncées à 5 à 10 cm en
//!    hauteur et justes à 10 cm près seulement (pire écart : 99,7 mm pour 81 mm annoncés). Ce
//!    contrôle ne remplace pas le précédent : il arrête aussi la plupart des fixations partielles
//!    qui ne déterminent pas la position, mais pas celles d'un flottant trop sûr de lui (erreurs
//!    de code corrélées : essai `code_correle_sans_fausse_fixation`, 35 époques fausses sans
//!    aucun contrôle, 6 avec celui-ci seul, 0 avec les deux). Comme pour le contrôle précédent,
//!    seul le statut change : les entiers sont validés, la position contrainte reste publiée
//!    avec sa covariance.
//! 8. **Maintien (« fix and hold »)**, si demandé : seules les simples différences fixées au même
//!    entier pendant `hold_min_epochs` époques validées consécutives sont maintenues, par une
//!    contrainte souple (`hold_sigma_cycles`). Chaque époque, le maintien est contrôlé (dérive du
//!    flottant, résidus, rejets de phase) ; s'il est contredit, **retour arrière** : toutes les
//!    ambiguïtés sont réinitialisées, la position est desserrée, et plus rien n'est maintenu
//!    pendant `2 × hold_min_epochs` époques.
//!
//! La solution fixée est obtenue par contrainte sur l'état flottant, sans le modifier (sauf
//! maintien). GLONASS (FDMA) est exclu : les biais inter-fréquences rendent les ambiguïtés non
//! entières. La cascade EWL/WL/NL en trois fréquences est implicite : LAMBDA décorrèle l'ensemble
//! (L1, L2, L5) et les combinaisons à longue longueur d'onde sont les plus précises, donc fixées
//! en premier par la fixation partielle.

use crate::lambda::{chi2_quantile, decorrelate, MAX_SEARCH_ITER};
use crate::models::{Geodetic, V3};
use crate::ppp::{PosMode, Ppp, StateKey};
use crate::sat::{Sat, Sys};
use nalgebra::{DMatrix, DVector};
use serde::{Deserialize, Serialize};
use std::collections::{HashMap, HashSet};
use std::fmt;

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(default)]
pub struct ArConfig {
    pub enabled: bool,
    /// Seuil du test du ratio (distance du 2e candidat / distance du 1er).
    pub ratio_threshold: f64,
    /// Taux de réussite minimal (bootstrapping) du bloc d'ambiguïtés fixé.
    pub min_success_rate: f64,
    /// Risque du test de cohérence flottant/entier (0 : test désactivé).
    pub consistency_alpha: f64,
    /// Tolérance de biais des simples différences (cycles) ajoutée à leur covariance dans ce
    /// test : des biais de quelques centièmes de cycle (biais de phase SSR, multitrajet, PCV)
    /// sont inévitables et sans effet sur les entiers ; sans tolérance, le test les verrait tous
    /// une fois le flottant convergé.
    pub consistency_tolerance_cycles: f64,
    /// Contrôle des résidus : seuil en écarts-types de la mesure de phase.
    pub max_resid_sigma: f64,
    /// Satellites que le contrôle des résidus peut écarter avant de refuser.
    pub max_exclusions: usize,
    /// Itérations maximales de la recherche LAMBDA.
    pub max_search_iter: usize,
    pub min_elevation_deg: f64,
    /// Époques minimales depuis le début de l'arc.
    pub min_arc_epochs: u32,
    /// Secondes que vaut une époque pour `min_arc_epochs`, quand les mesures sont plus
    /// serrées que ça. 0 : le nombre d'époques seul. Une ligne de base le pose au temps de
    /// corrélation des mesures : cinq époques à 1 Hz ne sont pas cinq mesures indépendantes.
    #[serde(default)]
    pub min_arc_step_s: f64,
    /// Nombre minimal d'ambiguïtés (combinaisons entières) à fixer.
    pub min_amb: usize,
    /// Rapport maximal, dans toute direction, entre la variance de la position de la solution
    /// fixée et celle d'une fixation complète (toutes les ambiguïtés de nature entière au-dessus
    /// de `min_elevation_deg` connues). Au-delà, le bloc fixé ne détermine pas la position : la
    /// solution contrainte est publiée, mais pas déclarée fixée. 0 (défaut) : sans contrôle. Les lignes de base
    /// (`BaselineConfig`) le règlent à 2 : la fixation doit garder au moins la moitié de
    /// l'information d'une fixation complète (mesure : voir l'en-tête du module). En PPP, la
    /// fixation partielle ne commence qu'une fois le flottant convergé (`max_var_cycles2`) : elle
    /// resserre une position déjà centimétrique, et reste publiée comme fixée.
    pub max_pos_var_ratio: f64,
    /// Écarts-types maximaux (m) de la position d'une solution déclarée fixée : en plan
    /// (√(σ_est² + σ_nord²)) et en hauteur. Au-delà, les entiers sont validés mais la géométrie
    /// ne détermine pas la position (quatre satellites en cinématique, par exemple) : la solution
    /// contrainte est publiée, mais pas déclarée fixée (`PositionImprecise`). 0 (défaut) : sans
    /// contrôle. Les lignes de base (`BaselineConfig`) les règlent à 5 cm et 10 cm, la tolérance
    /// au-delà de laquelle une époque fixée est comptée fausse (mesure : voir l'en-tête du module).
    pub max_pos_sigma_h_m: f64,
    pub max_pos_sigma_u_m: f64,
    /// Variance flottante maximale (cycles²) d'une ambiguïté candidate. 0,25 (écart-type d'un
    /// demi-cycle) : sur données réelles (banc gnss-engine / MRTKLIB, GEONET 3034), l'ancien seuil
    /// de 25 cycles² laissait passer 20 à 30 fausses fixations pendant la convergence (jusqu'à
    /// 48 cm en plan), le taux de réussite calculé sur une covariance encore optimiste ne les
    /// arrêtant pas ; à 0,25 il n'en reste aucune, la première fixation venant vers 30 min.
    pub max_var_cycles2: f64,
    /// Maintien des entiers validés dans le filtre (fix and hold).
    pub hold: bool,
    /// Époques validées consécutives au même entier avant maintien.
    pub hold_min_epochs: u32,
    /// Écart-type de la contrainte de maintien (cycles).
    pub hold_sigma_cycles: f64,
    /// Constellations autorisées (GLONASS est toujours exclu).
    pub systems: Vec<Sys>,
}

impl Default for ArConfig {
    fn default() -> Self {
        ArConfig {
            enabled: true,
            ratio_threshold: 3.0,
            min_success_rate: 0.999,
            consistency_alpha: 1e-3,
            consistency_tolerance_cycles: 0.05,
            max_resid_sigma: 4.0,
            max_exclusions: 3,
            max_search_iter: MAX_SEARCH_ITER,
            min_elevation_deg: 15.0,
            min_arc_epochs: 5,
            min_arc_step_s: 0.0,
            min_amb: 4,
            max_pos_var_ratio: 0.0,
            max_pos_sigma_h_m: 0.0,
            max_pos_sigma_u_m: 0.0,
            max_var_cycles2: 0.25,
            hold: false,
            hold_min_epochs: 10,
            hold_sigma_cycles: 0.01,
            systems: vec![Sys::Gps, Sys::Galileo, Sys::Beidou, Sys::Qzss],
        }
    }
}

/// Dérive maximale (cycles) d'une simple différence maintenue avant retour arrière.
const HOLD_MAX_DRIFT_CYCLES: f64 = 0.25;
/// Écart-type ajouté à la position (m) lors d'un retour arrière.
const ROLLBACK_POS_SIGMA_M: f64 = 0.10;
/// Une simple différence est « fixée individuellement » si sa variance après contrainte est
/// sous ce seuil (cycles²).
const SD_FIXED_VAR: f64 = 1e-4;

/// Raison d'un refus de fixation (ou d'un retrait du maintien).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
pub enum ArRefusal {
    /// Des ambiguïtés seraient éligibles, mais aucune n'a de biais de phase entier.
    NoPhaseBias,
    /// Trop peu de simples différences éligibles (élévation, âge d'arc, variance, biais).
    TooFewCandidates { n: usize, min: usize },
    /// Covariance des ambiguïtés non définie positive.
    Numerical,
    /// Recherche LAMBDA interrompue sur tous les blocs essayés.
    SearchIncomplete,
    /// Moins de deux candidats : pas de test du ratio possible.
    SingleCandidate,
    /// Taux de réussite insuffisant même pour le plus petit bloc admis (`n` ambiguïtés).
    SuccessRate { p: f64, min: f64, n: usize },
    /// Test du ratio échoué sur tous les blocs (meilleur ratio obtenu).
    Ratio { ratio: f64, threshold: f64 },
    /// Flottant incohérent avec l'entier le plus proche (plus grand bloc essayé).
    Inconsistent {
        distance: f64,
        threshold: f64,
        n: usize,
        /// Satellite désigné par l'identification.
        sat: Option<Sat>,
    },
    /// Résidu de phase de la solution fixée (dernier satellite écarté).
    Residual { sat: Sat, band: u8, sigma: f64 },
    /// Fixation partielle validée (`n_fixed` combinaisons entières sur `n` simples différences
    /// candidates) qui ne détermine pas la position : dans une direction au moins, la variance de
    /// la position contrainte vaut `ratio` fois celle d'une fixation complète. La solution
    /// contrainte est publiée (`ArResult::constrained`), sans le statut « fixée ».
    PositionNotFixed {
        ratio: f64,
        max: f64,
        n_fixed: usize,
        n: usize,
    },
    /// Entiers validés (`n_fixed` combinaisons entières sur `n` simples différences candidates),
    /// mais géométrie trop faible : l'écart-type de la position contrainte vaut `sigma_h_m` en
    /// plan et `sigma_u_m` en hauteur, au-delà de `max_h_m` ou de `max_u_m`. La solution
    /// contrainte est publiée (`ArResult::constrained`), sans le statut « fixée ».
    PositionImprecise {
        sigma_h_m: f64,
        sigma_u_m: f64,
        max_h_m: f64,
        max_u_m: f64,
        n_fixed: usize,
        n: usize,
    },
    /// Maintien contredit : retour arrière.
    HoldReleased { sat: Sat, band: u8, detail: String },
}

/// Nombre à la française (virgule décimale).
fn fr(x: f64, decimals: usize) -> String {
    format!("{x:.decimals$}").replace('.', ",")
}

/// Nom de bande lisible : L1/L2/L5 (GPS, QZSS), E1/E5/E7 (Galileo), B2/B6/B7 (BeiDou).
pub fn band_label(sys: Sys, band: u8) -> String {
    let p = match sys {
        Sys::Galileo => 'E',
        Sys::Beidou => 'B',
        Sys::Glonass => 'G',
        _ => 'L',
    };
    format!("{p}{band}")
}

impl fmt::Display for ArRefusal {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            ArRefusal::NoPhaseBias => {
                write!(
                    f,
                    "pas de biais de phase entiers (corrections sans biais de phase ?)"
                )
            }
            ArRefusal::TooFewCandidates { n, min } => {
                write!(f, "trop peu d'ambiguïtés éligibles ({n} < {min})")
            }
            ArRefusal::Numerical => write!(f, "covariance des ambiguïtés non définie positive"),
            ArRefusal::SearchIncomplete => {
                write!(f, "recherche LAMBDA interrompue (flottant trop imprécis)")
            }
            ArRefusal::SingleCandidate => {
                write!(f, "un seul candidat entier : test du ratio impossible")
            }
            ArRefusal::SuccessRate { p, min, n } => write!(
                f,
                "taux de réussite {} < {} ({n} ambiguïtés) : flottant encore trop imprécis",
                if *p > 0.99 { fr(*p, 5) } else { fr(*p, 3) },
                fr(*min, 4)
            ),
            ArRefusal::Ratio { ratio, threshold } => {
                write!(f, "ratio {} < {}", fr(*ratio, 1), fr(*threshold, 1))
            }
            ArRefusal::Inconsistent {
                distance,
                threshold,
                n,
                sat,
            } => {
                write!(
                    f,
                    "flottant incohérent avec l'entier le plus proche (χ² {} > {} pour {n} ambiguïtés)",
                    fr(*distance, 1),
                    fr(*threshold, 1)
                )?;
                match sat {
                    Some(s) => write!(f, " : {s} en cause (biais de phase ou saut ?)"),
                    None => write!(f, " : biais de phase ou modèle faux ?"),
                }
            }
            ArRefusal::Residual { sat, band, sigma } => write!(
                f,
                "résidu de phase après fixation : {sat} {} à {} σ (biais de phase ou entier faux)",
                band_label(sat.sys, *band),
                fr(*sigma, 1)
            ),
            ArRefusal::PositionNotFixed {
                ratio,
                max,
                n_fixed,
                n,
            } => write!(
                f,
                "fixation partielle ({n_fixed} combinaisons entières sur {n}) : position pas \
                 encore fixée (variance {} fois celle d'une fixation complète, seuil {})",
                fr(*ratio, 1),
                fr(*max, 1)
            ),
            ArRefusal::PositionImprecise {
                sigma_h_m,
                sigma_u_m,
                max_h_m,
                max_u_m,
                n_fixed,
                n,
            } => write!(
                f,
                "ambiguïtés fixées ({n_fixed} combinaisons entières sur {n}), mais géométrie trop \
                 faible : position connue à {} m en plan et {} m en hauteur seulement \
                 (écarts-types ; seuils {} et {} m)",
                fr(*sigma_h_m, 2),
                fr(*sigma_u_m, 2),
                fr(*max_h_m, 2),
                fr(*max_u_m, 2)
            ),
            ArRefusal::HoldReleased { sat, band, detail } => write!(
                f,
                "maintien contredit ({sat} {} : {detail}) : ambiguïtés réinitialisées",
                band_label(sat.sys, *band)
            ),
        }
    }
}

/// Bilan de la résolution d'une époque, joint à la solution.
#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct ArSummary {
    pub fixed: bool,
    /// Ratio du bloc fixé (ou meilleur ratio obtenu en cas de refus).
    pub ratio: f64,
    /// Taux de réussite (bootstrapping) du bloc fixé ou du plus grand bloc essayé.
    pub success_rate: f64,
    /// Simples différences éligibles.
    pub n_candidates: usize,
    /// Combinaisons entières fixées.
    pub n_fixed: usize,
    /// Simples différences maintenues dans le filtre.
    pub n_held: usize,
    /// Plus grand résidu de phase normalisé de la solution fixée.
    pub max_resid_sigma: f64,
    /// Distance du candidat fixé rapportée à son seuil de cohérence (≤ 1).
    pub consistency: f64,
    /// Plus grand rapport entre la variance de la position de la fixation obtenue et celle d'une
    /// fixation complète (1 : fixation complète ; 0 : non calculé).
    pub pos_var_ratio: f64,
    /// Satellites écartés à cette époque, avec la cause (« résidu 6,3 σ », « χ² 43 > 24 »).
    pub excluded: Vec<(Sat, String)>,
    pub refusal: Option<ArRefusal>,
    /// `refusal` en clair.
    pub reason: Option<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ArResult {
    pub fixed: bool,
    /// `pos` et `cov` sont ceux de la solution contrainte par les entiers validés : vrai pour
    /// une solution fixée, et pour une fixation validée qui ne détermine pas la position
    /// (`PositionNotFixed`, `PositionImprecise`), publiée sans le statut « fixée ».
    #[serde(default)]
    pub constrained: bool,
    pub ratio: f64,
    pub success_rate: f64,
    pub n_fixed: usize,
    pub n_candidates: usize,
    pub pos: V3,
    pub cov: [[f64; 3]; 3],
    /// Simples différences fixées individuellement : (satellite, bande, référence, entier).
    pub fixed_sd: Vec<(Sat, u8, Sat, i64)>,
    pub refusal: Option<ArRefusal>,
    pub excluded: Vec<(Sat, String)>,
    pub max_resid_sigma: f64,
    pub consistency: f64,
    #[serde(default)]
    pub pos_var_ratio: f64,
    pub n_held: usize,
}

impl ArResult {
    fn refused(refusal: ArRefusal) -> Self {
        ArResult {
            fixed: false,
            constrained: false,
            ratio: 0.0,
            success_rate: 0.0,
            n_fixed: 0,
            n_candidates: 0,
            pos: [0.0; 3],
            cov: [[0.0; 3]; 3],
            fixed_sd: Vec::new(),
            refusal: Some(refusal),
            excluded: Vec::new(),
            max_resid_sigma: 0.0,
            consistency: 0.0,
            pos_var_ratio: 0.0,
            n_held: 0,
        }
    }

    pub fn summary(&self) -> ArSummary {
        ArSummary {
            fixed: self.fixed,
            ratio: self.ratio,
            success_rate: self.success_rate,
            n_candidates: self.n_candidates,
            n_fixed: self.n_fixed,
            n_held: self.n_held,
            max_resid_sigma: self.max_resid_sigma,
            consistency: self.consistency,
            pos_var_ratio: self.pos_var_ratio,
            excluded: self.excluded.clone(),
            refusal: self.refusal.clone(),
            reason: self.refusal.as_ref().map(|r| r.to_string()),
        }
    }
}

/// Information sur une ambiguïté candidate.
#[derive(Debug, Clone, Copy)]
pub struct AmbInfo {
    pub sat: Sat,
    pub band: u8,
    pub idx: usize,
    pub el_deg: f64,
    pub arc_epochs: u32,
    /// Secondes depuis le début de l'arc.
    pub arc_span_s: f64,
    /// Numéro d'arc (change à chaque réinitialisation de l'ambiguïté).
    pub arc_id: u32,
    pub bias_ok: bool,
}

/// Observation de phase de l'époque, pour contrôler une solution fixée.
#[derive(Debug, Clone)]
pub struct PhaseRow {
    pub sat: Sat,
    pub band: u8,
    /// Ligne de la matrice d'observation (indice d'état, coefficient).
    pub h: Vec<(usize, f64)>,
    /// Résidu a posteriori de la solution flottante (m).
    pub post: f64,
    /// Variance de la mesure (m²).
    pub r: f64,
    /// Retenue par le test d'innovation.
    pub active: bool,
}

#[derive(Debug, Clone, Copy)]
struct Held {
    n: i64,
    arc_sat: u32,
    arc_ref: u32,
}

type SdKey = (Sat, u8, Sat);

/// Mémoire de la résolution entre les époques (références, séries, maintien).
#[derive(Debug, Clone, Default)]
pub struct ArMemory {
    /// Satellite de référence par (constellation, bande), gardé tant qu'il est éligible.
    refs: HashMap<(Sys, u8), Sat>,
    /// Dernier entier validé et nombre d'époques validées consécutives, par simple différence.
    streak: HashMap<SdKey, (i64, u32)>,
    held: HashMap<SdKey, Held>,
    /// Époques restantes sans nouveau maintien après un retour arrière.
    cooldown: u32,
    /// Retours arrière depuis le début.
    pub releases: u64,
}

impl ArMemory {
    pub fn n_held(&self) -> usize {
        self.held.len()
    }

    /// Simples différences maintenues : (satellite, bande, référence, entier), triées.
    pub fn held(&self) -> Vec<(Sat, u8, Sat, i64)> {
        let mut v: Vec<(Sat, u8, Sat, i64)> = self
            .held
            .iter()
            .map(|((s, b, r), h)| (*s, *b, *r, h.n))
            .collect();
        v.sort_by_key(|(s, b, r, _)| (sys_rank(s.sys), *b, s.prn, r.prn));
        v
    }
}

#[derive(Debug, Clone, Copy)]
struct Sd {
    i: usize,
    r: usize,
    sat: Sat,
    band: u8,
    ref_sat: Sat,
}

struct Selection {
    sds: Vec<Sd>,
    /// Ambiguïtés éligibles hors biais de phase, et parmi elles celles qui en ont un.
    eligible: usize,
    with_bias: usize,
}

fn sys_rank(s: Sys) -> u8 {
    crate::sat::sys_letter(s) as u8
}

/// Simples différences candidates (satellites `excluded` écartés).
fn select(
    cfg: &ArConfig,
    ambs: &[AmbInfo],
    p: &DMatrix<f64>,
    excluded: &[Sat],
    refs: &mut HashMap<(Sys, u8), Sat>,
) -> Selection {
    let mut eligible = 0;
    let mut with_bias = 0;
    let mut groups: HashMap<(Sys, u8), Vec<AmbInfo>> = HashMap::new();
    for a in ambs {
        if a.sat.sys == Sys::Glonass || !cfg.systems.contains(&a.sat.sys) {
            continue;
        }
        if a.el_deg < cfg.min_elevation_deg
            || a.arc_epochs < cfg.min_arc_epochs
            || a.arc_span_s + 1e-6
                < (cfg.min_arc_epochs.saturating_sub(1) as f64) * cfg.min_arc_step_s.max(0.0)
            || p[(a.idx, a.idx)].is_nan()
            || p[(a.idx, a.idx)] > cfg.max_var_cycles2
            || excluded.contains(&a.sat)
        {
            continue;
        }
        eligible += 1;
        if !a.bias_ok {
            continue;
        }
        with_bias += 1;
        groups.entry((a.sat.sys, a.band)).or_default().push(*a);
    }
    let mut keys: Vec<(Sys, u8)> = groups.keys().copied().collect();
    keys.sort_by_key(|(s, b)| (sys_rank(*s), *b));
    let mut sds = Vec::new();
    for key in keys {
        let mut g = groups.remove(&key).unwrap_or_default();
        g.sort_by_key(|a| a.sat.prn);
        if g.len() < 2 {
            continue;
        }
        let r = match refs.get(&key).and_then(|s| g.iter().find(|a| a.sat == *s)) {
            Some(r) => *r,
            None => *g
                .iter()
                .max_by(|a, b| {
                    a.el_deg
                        .total_cmp(&b.el_deg)
                        .then(a.arc_epochs.cmp(&b.arc_epochs))
                })
                .unwrap(),
        };
        refs.insert(key, r.sat);
        for a in &g {
            if a.idx != r.idx {
                sds.push(Sd {
                    i: a.idx,
                    r: r.idx,
                    sat: a.sat,
                    band: a.band,
                    ref_sat: r.sat,
                });
            }
        }
    }
    Selection {
        sds,
        eligible,
        with_bias,
    }
}

fn sym(m: DMatrix<f64>) -> DMatrix<f64> {
    let t = m.transpose();
    (m + t) * 0.5
}

/// Résidus de phase de la solution x̂ + dx : pire (satellite, bande, σ) au-delà du seuil, et
/// plus grand résidu normalisé. On ne reproche à la fixation que ce qu'elle ajoute à un résidu
/// flottant déjà au-delà du seuil.
fn fixed_residuals(
    rows: &[PhaseRow],
    dx: &DVector<f64>,
    thr: f64,
) -> (Option<(Sat, u8, f64)>, f64) {
    let mut worst: Option<(Sat, u8, f64)> = None;
    let mut max = 0.0f64;
    for row in rows.iter().filter(|r| r.active) {
        let sigma = row.r.sqrt();
        if sigma.is_nan() || sigma <= 0.0 {
            continue;
        }
        let hdx: f64 = row
            .h
            .iter()
            .map(|(i, hi)| hi * dx.get(*i).copied().unwrap_or(0.0))
            .sum();
        let fixed = row.post - hdx;
        let z = if row.post.abs() / sigma > thr {
            (fixed.abs() - row.post.abs()) / sigma
        } else {
            fixed.abs() / sigma
        };
        max = max.max(z);
        if z > thr && worst.is_none_or(|(_, _, w)| z > w) {
            worst = Some((row.sat, row.band, z));
        }
    }
    (worst, max)
}

fn position_indices(ppp: &Ppp) -> Option<[usize; 3]> {
    let keys = ppp.keys();
    Some([
        keys.iter().position(|k| *k == StateKey::Pos(0))?,
        keys.iter().position(|k| *k == StateKey::Pos(1))?,
        keys.iter().position(|k| *k == StateKey::Pos(2))?,
    ])
}

/// Tente la fixation. `ambs` décrit les ambiguïtés du filtre (`Ppp::amb_infos`), `rows` les
/// observations de phase de l'époque avec leurs résidus flottants.
pub fn resolve(ppp: &mut Ppp, cfg: &ArConfig, ambs: &[AmbInfo], rows: &[PhaseRow]) -> ArResult {
    let mut mem = std::mem::take(&mut ppp.ar_mem);
    let mut r = resolve_with(ppp, cfg, ambs, rows, &mut mem);
    r.n_held = mem.held.len();
    ppp.ar_mem = mem;
    r
}

fn resolve_with(
    ppp: &mut Ppp,
    cfg: &ArConfig,
    ambs: &[AmbInfo],
    rows: &[PhaseRow],
    mem: &mut ArMemory,
) -> ArResult {
    mem.cooldown = mem.cooldown.saturating_sub(1);
    if let Some(f) = check_hold(ppp, cfg, ambs, rows, mem) {
        return ArResult::refused(f);
    }
    let x = ppp.values().clone();
    let p = ppp.covariance().clone();
    let n = x.len();
    let Some(pos_idx) = position_indices(ppp) else {
        return ArResult::refused(ArRefusal::Numerical);
    };
    let mut excluded: Vec<(Sat, String)> = Vec::new();
    let mut n_candidates: Option<usize> = None;
    let mut last_suspect: Option<ArRefusal> = None;
    loop {
        let excl: Vec<Sat> = excluded.iter().map(|e| e.0).collect();
        let sel = select(cfg, ambs, &p, &excl, &mut mem.refs);
        let k = sel.sds.len();
        let n_cand = *n_candidates.get_or_insert(k);
        let refuse = |refusal: ArRefusal, ratio: f64, success: f64, excluded: &[(Sat, String)]| {
            let mut r = ArResult::refused(refusal);
            r.ratio = ratio;
            r.success_rate = success;
            r.n_candidates = n_cand;
            r.excluded = excluded.to_vec();
            r
        };
        let min_amb = cfg.min_amb.max(1);
        if k < min_amb {
            let refusal = match last_suspect.take() {
                Some(r) => r,
                None if sel.eligible > 0 && sel.with_bias == 0 => ArRefusal::NoPhaseBias,
                None => ArRefusal::TooFewCandidates { n: k, min: min_amb },
            };
            return refuse(refusal, 0.0, 0.0, &excluded);
        }
        let mut d = DMatrix::zeros(k, n);
        for (row, sd) in sel.sds.iter().enumerate() {
            d[(row, sd.i)] = 1.0;
            d[(row, sd.r)] = -1.0;
        }
        let a_sd = &d * &x;
        let q_sd = sym(&d * &p * d.transpose());
        let Some(dec) = decorrelate(&a_sd, &q_sd) else {
            return refuse(ArRefusal::Numerical, 0.0, 0.0, &excluded);
        };
        let last_start = k - min_amb;
        let first_start = match dec.partial_start(cfg.min_success_rate) {
            Some(s) if s <= last_start => s,
            _ => {
                let ps = dec.success_rate(last_start);
                return refuse(
                    ArRefusal::SuccessRate {
                        p: ps,
                        min: cfg.min_success_rate,
                        n: min_amb,
                    },
                    0.0,
                    ps,
                    &excluded,
                );
            }
        };
        let start = first_start;
        let kb = k - start;
        let p_block = dec.success_rate(start);
        let tol2 = cfg.consistency_tolerance_cycles.powi(2);
        let q_tol = &q_sd + DMatrix::identity(k, k) * tol2;
        // Satellite à écarter (identification) avant de recommencer, ou refus motivé.
        let exclude_or_refuse = |refusal: ArRefusal,
                                 ratio: f64,
                                 excluded: &mut Vec<(Sat, String)>|
         -> Result<ArRefusal, Box<ArResult>> {
            match identify(cfg, &sel.sds, &a_sd, &q_tol) {
                Some((sat, t)) if excluded.len() < cfg.max_exclusions => {
                    let mut refusal = refusal;
                    if let ArRefusal::Inconsistent { sat: s, .. } = &mut refusal {
                        *s = Some(sat);
                    }
                    excluded.push((sat, format!("{refusal} ; part du satellite {}", fr(t, 1))));
                    Ok(refusal)
                }
                _ => Err(Box::new(refuse(refusal, ratio, p_block, excluded))),
            }
        };
        let s = dec.search(start, 2, cfg.max_search_iter);
        if !s.complete {
            return refuse(ArRefusal::SearchIncomplete, 0.0, p_block, &excluded);
        }
        if s.dists.len() < 2 {
            return refuse(ArRefusal::SingleCandidate, 0.0, p_block, &excluded);
        }
        let ratio = s.dists[1] / s.dists[0].max(1e-12);
        // Cohérence : (ẑ − ž)ᵀ [G (Q + τ² I) Gᵀ]⁻¹ (ẑ − ž), G : lignes du bloc de Zᵀ.
        let resid = dec.zhat.rows(start, kb) - &s.cands[0];
        let gb = dec.rows_of(start);
        let chi2_max = if cfg.consistency_alpha > 0.0 {
            chi2_quantile(kb, 1.0 - cfg.consistency_alpha)
        } else {
            f64::INFINITY
        };
        let dist = match nalgebra::Cholesky::new(sym(&gb * &q_tol * gb.transpose())) {
            Some(ch) => resid.dot(&ch.solve(&resid)),
            None => s.dists[0],
        };
        // Un ratio insuffisant ou un flottant incohérent : on cherche un satellite en cause ; à
        // défaut, refus. Le bloc n'est jamais réduit pour « faire passer » le ratio : chaque essai
        // supplémentaire est une chance de plus d'accepter un entier faux.
        if dist > chi2_max {
            let refusal = ArRefusal::Inconsistent {
                distance: dist,
                threshold: chi2_max,
                n: kb,
                sat: None,
            };
            match exclude_or_refuse(refusal, ratio, &mut excluded) {
                Ok(r) => {
                    last_suspect = Some(r);
                    continue;
                }
                Err(r) => return *r,
            }
        }
        if ratio < cfg.ratio_threshold {
            let refusal = ArRefusal::Ratio {
                ratio,
                threshold: cfg.ratio_threshold,
            };
            match exclude_or_refuse(refusal, ratio, &mut excluded) {
                Ok(r) => {
                    last_suspect = Some(r);
                    continue;
                }
                Err(r) => return *r,
            }
        }
        // Contrainte G x = ž : x̌ = x̂ − P Gᵀ S⁻¹ (G x̂ − ž), S = G P Gᵀ.
        let g = &gb * &d;
        let pgt = &p * g.transpose();
        let Some(chol) = nalgebra::Cholesky::new(sym(&g * &pgt)) else {
            return refuse(ArRefusal::Numerical, ratio, p_block, &excluded);
        };
        let w = chol.solve(&resid);
        let dx: DVector<f64> = -(&pgt * &w);
        // Résidus de phase : forts sur les simples différences déterminées.
        let (worst, max_sig) = fixed_residuals(rows, &dx, cfg.max_resid_sigma);
        if let Some((sat, band, sigma)) = worst {
            let refusal = ArRefusal::Residual { sat, band, sigma };
            if excluded.len() >= cfg.max_exclusions {
                return refuse(refusal, ratio, p_block, &excluded);
            }
            excluded.push((sat, format!("résidu {} σ", fr(sigma, 1))));
            last_suspect = Some(refusal);
            continue;
        }
        // Fixation partielle : les ambiguïtés restées flottantes absorbent l'erreur d'un entier
        // faux, les résidus ne la voient pas ; on vérifie qu'aucun satellite ne porte à lui seul
        // un écart significatif.
        if kb < k {
            if let Some((sat, t)) = identify(cfg, &sel.sds, &a_sd, &q_tol) {
                let refusal = ArRefusal::Inconsistent {
                    distance: dist,
                    threshold: chi2_max,
                    n: kb,
                    sat: Some(sat),
                };
                if excluded.len() >= cfg.max_exclusions {
                    return refuse(refusal, ratio, p_block, &excluded);
                }
                excluded.push((sat, format!("écart propre au satellite {}", fr(t, 1))));
                last_suspect = Some(refusal);
                continue;
            }
        }
        // Validée : position et covariance fixées.
        let mut pos = [0.0; 3];
        for a in 0..3 {
            pos[a] = x[pos_idx[a]] + dx[pos_idx[a]];
        }
        let pg_p = DMatrix::from_fn(3, kb, |a, c| pgt[(pos_idx[a], c)]);
        let corr = &pg_p * chol.solve(&pg_p.transpose());
        let mut cov = [[0.0; 3]; 3];
        for a in 0..3 {
            for b in 0..3 {
                cov[a][b] = p[(pos_idx[a], pos_idx[b])] - corr[(a, b)];
            }
        }
        // Simples différences déterminées par le bloc fixé.
        let dpg = &d * &pgt;
        let a_fix = &a_sd + &d * &dx;
        let t = chol.solve(&dpg.transpose());
        let mut fixed_sd = Vec::new();
        for (i, sd) in sel.sds.iter().enumerate() {
            let var = q_sd[(i, i)] - (0..kb).map(|c| dpg[(i, c)] * t[(c, i)]).sum::<f64>();
            let v = a_fix[i];
            if var < SD_FIXED_VAR && (v - v.round()).abs() < 0.05 {
                fixed_sd.push((sd.sat, sd.band, sd.ref_sat, v.round() as i64));
            }
        }
        if let Err(f) = hold_update(ppp, cfg, ambs, mem, &fixed_sd) {
            return refuse(f, ratio, p_block, &excluded);
        }
        // Position déterminée par le bloc fixé ? Sinon la solution contrainte reste celle du
        // flottant dans une direction au moins : elle n'est pas déclarée fixée. Les entiers,
        // eux, sont validés : les séries du maintien ont été mises à jour, et la position
        // contrainte (meilleure que le flottant, avec sa covariance) reste publiée.
        let mut pos_var_ratio = 0.0;
        let mut refusal = None;
        if cfg.max_pos_var_ratio > 0.0 && !matches!(ppp.cfg.mode, PosMode::Fixed(_)) {
            let d_all = fixable_single_differences(cfg, ambs, &p, &excl);
            let Some(r) = position_variance_ratio(&p, &d_all, &pos_idx, &cov) else {
                return refuse(ArRefusal::Numerical, ratio, p_block, &excluded);
            };
            pos_var_ratio = r;
            if r > cfg.max_pos_var_ratio {
                refusal = Some(ArRefusal::PositionNotFixed {
                    ratio: r,
                    max: cfg.max_pos_var_ratio,
                    n_fixed: kb,
                    n: k,
                });
            }
        }
        // Position précise ? Des entiers justes ne donnent pas une position au centimètre quand
        // la géométrie est trop faible (quatre satellites et une position libre à chaque époque,
        // par exemple) : la covariance de la solution contrainte le dit elle-même.
        let (max_h, max_u) = (cfg.max_pos_sigma_h_m, cfg.max_pos_sigma_u_m);
        if refusal.is_none()
            && (max_h > 0.0 || max_u > 0.0)
            && !matches!(ppp.cfg.mode, PosMode::Fixed(_))
        {
            let (sigma_h, sigma_u) = position_sigmas(&pos, &cov);
            // Une covariance non finie n'est pas une position précise.
            let beyond = |sigma: f64, max: f64| max > 0.0 && (sigma.is_nan() || sigma > max);
            if beyond(sigma_h, max_h) || beyond(sigma_u, max_u) {
                refusal = Some(ArRefusal::PositionImprecise {
                    sigma_h_m: sigma_h,
                    sigma_u_m: sigma_u,
                    max_h_m: max_h,
                    max_u_m: max_u,
                    n_fixed: kb,
                    n: k,
                });
            }
        }
        return ArResult {
            fixed: refusal.is_none(),
            constrained: true,
            ratio,
            success_rate: p_block,
            n_fixed: kb,
            n_candidates: n_cand,
            pos,
            cov,
            fixed_sd,
            refusal,
            excluded,
            max_resid_sigma: max_sig,
            consistency: dist / chi2_max,
            pos_var_ratio,
            n_held: 0,
        };
    }
}

/// Écarts-types (m) d'une position ECEF de covariance `cov` : en plan (√(σ_est² + σ_nord²),
/// l'écart quadratique moyen de la distance horizontale) et en hauteur.
fn position_sigmas(pos: &V3, cov: &[[f64; 3]; 3]) -> (f64, f64) {
    let (e, n, u) = Geodetic::from_ecef(pos).enu_axes();
    let var = |d: &V3| {
        let mut s = 0.0;
        for a in 0..3 {
            for b in 0..3 {
                s += d[a] * cov[a][b] * d[b];
            }
        }
        s.max(0.0)
    };
    ((var(&e) + var(&n)).sqrt(), var(&u).sqrt())
}

/// Simples différences (par constellation et bande, par rapport à la première du groupe) de
/// toutes les ambiguïtés de nature entière au-dessus du masque d'élévation de la résolution, que
/// leur arc soit assez long et leur variance assez faible pour être candidates ou non : les
/// connaître toutes, c'est la fixation complète. Les satellites écartés à cette époque (`excluded`)
/// n'en font pas partie : leur ambiguïté n'est pas un entier auquel on puisse se fier.
fn fixable_single_differences(
    cfg: &ArConfig,
    ambs: &[AmbInfo],
    p: &DMatrix<f64>,
    excluded: &[Sat],
) -> DMatrix<f64> {
    let mut groups: Vec<((u8, u8), Vec<usize>)> = Vec::new();
    for a in ambs {
        if a.sat.sys == Sys::Glonass
            || !cfg.systems.contains(&a.sat.sys)
            || !a.bias_ok
            || a.el_deg < cfg.min_elevation_deg
            || !p[(a.idx, a.idx)].is_finite()
            || excluded.contains(&a.sat)
        {
            continue;
        }
        let key = (sys_rank(a.sat.sys), a.band);
        match groups.iter_mut().find(|(k, _)| *k == key) {
            Some((_, g)) => g.push(a.idx),
            None => groups.push((key, vec![a.idx])),
        }
    }
    groups.sort_by_key(|(k, _)| *k);
    let rows: Vec<(usize, usize)> = groups
        .iter()
        .flat_map(|(_, g)| g.iter().skip(1).map(|i| (*i, g[0])))
        .collect();
    let mut d = DMatrix::zeros(rows.len(), p.nrows());
    for (row, (i, r)) in rows.iter().enumerate() {
        d[(row, *i)] = 1.0;
        d[(row, *r)] = -1.0;
    }
    d
}

/// Plus grand rapport, sur toutes les directions de l'espace, entre la variance de la position
/// de la solution fixée (`cov`) et celle qu'aurait la position si toutes les simples différences
/// de `d_all` étaient connues : plus grande valeur propre de C_complète⁻¹ · C_fixée (1 pour une
/// fixation complète). `None` si une covariance n'est pas définie positive.
fn position_variance_ratio(
    p: &DMatrix<f64>,
    d_all: &DMatrix<f64>,
    pos_idx: &[usize; 3],
    cov: &[[f64; 3]; 3],
) -> Option<f64> {
    let m = d_all.nrows();
    let pdt = p * d_all.transpose();
    let q_all = sym(d_all * &pdt);
    let pd_p = DMatrix::from_fn(3, m, |a, c| pdt[(pos_idx[a], c)]);
    let corr = &pd_p * nalgebra::Cholesky::new(q_all)?.solve(&pd_p.transpose());
    let full = sym(DMatrix::from_fn(3, 3, |a, b| {
        p[(pos_idx[a], pos_idx[b])] - corr[(a, b)]
    }));
    // Rapporté à l'échelle de la covariance complète (mm² à m² selon le cas).
    let scale = full.trace() / 3.0;
    if !(scale.is_finite() && scale > 0.0) {
        return None;
    }
    let l_inv = nalgebra::Cholesky::new(&full / scale)?.l().try_inverse()?;
    let part = DMatrix::from_fn(3, 3, |a, b| cov[a][b] / scale);
    let ratio = sym(&l_inv * part * l_inv.transpose())
        .symmetric_eigenvalues()
        .iter()
        .cloned()
        .fold(0.0, f64::max);
    ratio.is_finite().then_some(ratio)
}

/// Distance du meilleur candidat entier (moindres carrés entiers complets).
fn ils_distance(a: &DVector<f64>, q: &DMatrix<f64>, max_iter: usize) -> Option<f64> {
    let dec = decorrelate(a, q)?;
    let s = dec.search(0, 1, max_iter);
    (s.complete && !s.dists.is_empty()).then(|| s.dists[0])
}

/// Identification après un test de cohérence échoué (test du rapport de vraisemblance) : pour
/// chaque satellite, la part T de la distance entière qui disparaît avec ses simples différences
/// (comme satellite ou comme référence, m simples différences). Un satellite est candidat si T
/// dépasse le quantile du χ² à m degrés **et** si, sans lui, le reste redevient cohérent. Il
/// n'est désigné que s'il domine : seul candidat, ou T / seuil au moins double de celui du
/// suivant. Des écarts répartis sur tous les satellites (modèle imparfait, ionosphère
/// différentielle sous-estimée…) font plusieurs candidats voisins et ne désignent personne.
/// Renvoie le satellite et T / seuil.
fn identify(
    cfg: &ArConfig,
    sds: &[Sd],
    a_sd: &DVector<f64>,
    q_sd: &DMatrix<f64>,
) -> Option<(Sat, f64)> {
    let full = ils_distance(a_sd, q_sd, cfg.max_search_iter)?;
    let mut sats: Vec<Sat> = sds.iter().flat_map(|s| [s.sat, s.ref_sat]).collect();
    sats.sort_by_key(|s| (sys_rank(s.sys), s.prn));
    sats.dedup();
    let p = 1.0 - cfg.consistency_alpha;
    // (satellite, T / seuil, simples différences retirées)
    let mut cands: Vec<(Sat, f64, Vec<usize>)> = Vec::new();
    for sat in sats {
        let keep: Vec<usize> = (0..sds.len())
            .filter(|&i| sds[i].sat != sat && sds[i].ref_sat != sat)
            .collect();
        let m = sds.len() - keep.len();
        if keep.is_empty() || m == 0 {
            continue;
        }
        let a = DVector::from_fn(keep.len(), |r, _| a_sd[keep[r]]);
        let q = DMatrix::from_fn(keep.len(), keep.len(), |r, c| q_sd[(keep[r], keep[c])]);
        let Some(rest) = ils_distance(&a, &q, cfg.max_search_iter) else {
            continue;
        };
        if rest > chi2_quantile(keep.len(), p) {
            continue;
        }
        let norm = (full - rest) / chi2_quantile(m, p);
        if norm > 1.0 {
            let removed: Vec<usize> = (0..sds.len()).filter(|i| !keep.contains(i)).collect();
            cands.push((sat, norm, removed));
        }
    }
    // Retirer une référence retire aussi les simples différences de ses satellites : ce
    // sur-ensemble n'est pas une explication concurrente d'un candidat qu'il contient.
    let minimal: Vec<(Sat, f64)> = cands
        .iter()
        .filter(|(_, _, r)| {
            !cands
                .iter()
                .any(|(_, _, o)| o.len() < r.len() && o.iter().all(|i| r.contains(i)))
        })
        .map(|(s, n, _)| (*s, *n))
        .collect();
    let mut minimal = minimal;
    minimal.sort_by(|a, b| b.1.total_cmp(&a.1));
    match minimal.as_slice() {
        [] => None,
        [one] => Some(*one),
        [first, second, ..] => (first.1 >= 2.0 * second.1).then_some(*first),
    }
}

/// Contrôle du maintien avant la fixation. Les simples différences dont un arc a été
/// réinitialisé sont abandonnées ; si le maintien est contredit (dérive du flottant, résidu de
/// phase, rejets de phase sur plusieurs satellites maintenus), retour arrière.
fn check_hold(
    ppp: &mut Ppp,
    cfg: &ArConfig,
    ambs: &[AmbInfo],
    rows: &[PhaseRow],
    mem: &mut ArMemory,
) -> Option<ArRefusal> {
    if mem.held.is_empty() {
        return None;
    }
    let find = |s: Sat, b: u8| ambs.iter().find(|a| a.sat == s && a.band == b).copied();
    mem.held.retain(|(s, b, r), h| {
        matches!((find(*s, *b), find(*r, *b)),
            (Some(a), Some(c)) if a.arc_id == h.arc_sat && c.arc_id == h.arc_ref)
    });
    if mem.held.is_empty() {
        return None;
    }
    let mut keys: Vec<(SdKey, Held)> = mem.held.iter().map(|(k, h)| (*k, *h)).collect();
    keys.sort_by_key(|((s, b, r), _)| (sys_rank(s.sys), *b, s.prn, r.prn));
    let x = ppp.values();
    let mut fault: Option<ArRefusal> = None;
    for ((s, b, r), h) in &keys {
        let (Some(a), Some(c)) = (find(*s, *b), find(*r, *b)) else {
            continue;
        };
        let dev = x[a.idx] - x[c.idx] - h.n as f64;
        if dev.abs() > HOLD_MAX_DRIFT_CYCLES {
            fault = Some(ArRefusal::HoldReleased {
                sat: *s,
                band: *b,
                detail: format!("le flottant s'écarte de {} cycle", fr(dev, 2)),
            });
            break;
        }
    }
    let sats: HashSet<Sat> = keys.iter().flat_map(|((s, _, r), _)| [*s, *r]).collect();
    if fault.is_none() {
        let thr = 1.5 * cfg.max_resid_sigma;
        let mut worst: Option<(Sat, u8, f64)> = None;
        for row in rows.iter().filter(|r| r.active && sats.contains(&r.sat)) {
            let z = row.post.abs() / row.r.sqrt();
            if z > thr && worst.is_none_or(|(_, _, w)| z > w) {
                worst = Some((row.sat, row.band, z));
            }
        }
        if let Some((sat, band, z)) = worst {
            fault = Some(ArRefusal::HoldReleased {
                sat,
                band,
                detail: format!("résidu de phase {} σ", fr(z, 1)),
            });
        }
    }
    if fault.is_none() {
        // Un rejet isolé (saut non détecté) ne concerne que son satellite, dont l'ambiguïté sera
        // réinitialisée ; des rejets sur plusieurs satellites maintenus trahissent un maintien
        // faux.
        let mut rejected: Vec<(Sat, u8)> = rows
            .iter()
            .filter(|r| !r.active && sats.contains(&r.sat))
            .map(|r| (r.sat, r.band))
            .collect();
        rejected.sort_by_key(|(s, b)| (sys_rank(s.sys), s.prn, *b));
        let n_sats = rejected
            .iter()
            .map(|(s, _)| *s)
            .collect::<HashSet<Sat>>()
            .len();
        if n_sats >= 2 {
            let (sat, band) = rejected[0];
            fault = Some(ArRefusal::HoldReleased {
                sat,
                band,
                detail: format!("phases rejetées sur {n_sats} satellites maintenus"),
            });
        }
    }
    let f = fault?;
    rollback(ppp, cfg, mem);
    Some(f)
}

/// Retour arrière : toutes les ambiguïtés repartent en flottant, la position est desserrée.
fn rollback(ppp: &mut Ppp, cfg: &ArConfig, mem: &mut ArMemory) {
    ppp.reset_ambiguities();
    ppp.inflate_position(ROLLBACK_POS_SIGMA_M * ROLLBACK_POS_SIGMA_M);
    mem.held.clear();
    mem.streak.clear();
    mem.cooldown = cfg.hold_min_epochs.saturating_mul(2).max(1);
    mem.releases += 1;
}

/// Après une fixation validée : séries d'entiers identiques, maintien des simples différences
/// stables et application de la contrainte de maintien au filtre.
fn hold_update(
    ppp: &mut Ppp,
    cfg: &ArConfig,
    ambs: &[AmbInfo],
    mem: &mut ArMemory,
    fixed_sd: &[(Sat, u8, Sat, i64)],
) -> Result<(), ArRefusal> {
    // Un entier validé qui contredit un entier maintenu : quelque chose a changé (saut non
    // détecté) ; on ne sait pas lequel croire, retour arrière.
    for (s, b, r, v) in fixed_sd {
        let held = mem.held.get(&(*s, *b, *r)).map(|h| h.n);
        if let Some(h) = held.filter(|h| h != v) {
            rollback(ppp, cfg, mem);
            return Err(ArRefusal::HoldReleased {
                sat: *s,
                band: *b,
                detail: format!("entier fixé {v} au lieu de {h}"),
            });
        }
    }
    let mut streak = HashMap::new();
    for (s, b, r, v) in fixed_sd {
        let key = (*s, *b, *r);
        let count = match mem.streak.get(&key) {
            Some((n, c)) if n == v => c + 1,
            _ => 1,
        };
        streak.insert(key, (*v, count));
    }
    mem.streak = streak;
    if !cfg.hold {
        return Ok(());
    }
    let find = |s: Sat, b: u8| ambs.iter().find(|a| a.sat == s && a.band == b).copied();
    if mem.cooldown == 0 {
        for (key, (v, count)) in &mem.streak {
            if *count >= cfg.hold_min_epochs && !mem.held.contains_key(key) {
                if let (Some(a), Some(c)) = (find(key.0, key.1), find(key.2, key.1)) {
                    mem.held.insert(
                        *key,
                        Held {
                            n: *v,
                            arc_sat: a.arc_id,
                            arc_ref: c.arc_id,
                        },
                    );
                }
            }
        }
    }
    // Contrainte de maintien sur les simples différences maintenues et fixées à cette époque.
    let mut cons: Vec<(usize, usize, i64)> = Vec::new();
    for (s, b, r, v) in fixed_sd {
        if mem.held.contains_key(&(*s, *b, *r)) {
            if let (Some(a), Some(c)) = (find(*s, *b), find(*r, *b)) {
                cons.push((a.idx, c.idx, *v));
            }
        }
    }
    if !cons.is_empty() {
        apply_hold(ppp, &cons, cfg.hold_sigma_cycles);
    }
    Ok(())
}

/// Mise à jour du filtre par les pseudo-mesures x_s − x_r = n (écart-type `sigma` cycles).
fn apply_hold(ppp: &mut Ppp, cons: &[(usize, usize, i64)], sigma: f64) {
    let x = ppp.values().clone();
    let p = ppp.covariance().clone();
    let n = x.len();
    let m = cons.len();
    let mut h = DMatrix::zeros(m, n);
    let mut v = DVector::zeros(m);
    for (row, (i, r, val)) in cons.iter().enumerate() {
        h[(row, *i)] = 1.0;
        h[(row, *r)] = -1.0;
        v[row] = *val as f64 - (x[*i] - x[*r]);
    }
    let rm = DMatrix::identity(m, m) * sigma.max(1e-4).powi(2);
    let pht = &p * h.transpose();
    let Some(ch) = nalgebra::Cholesky::new(sym(&h * &pht + &rm)) else {
        return;
    };
    let kg = ch.solve(&pht.transpose()).transpose();
    let dx = &kg * v;
    let ikh = DMatrix::identity(n, n) - &kg * &h;
    let p_new = sym(&ikh * &p * ikh.transpose() + &kg * &rm * kg.transpose());
    ppp.apply_update(&dx, p_new);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn raisons_en_clair() {
        let g7 = Sat::new(Sys::Gps, 7);
        let r = ArRefusal::Residual {
            sat: g7,
            band: 1,
            sigma: 6.25,
        };
        assert_eq!(
            r.to_string(),
            "résidu de phase après fixation : G07 L1 à 6,2 σ (biais de phase ou entier faux)"
        );
        let r = ArRefusal::SuccessRate {
            p: 0.9934,
            min: 0.999,
            n: 4,
        };
        assert!(
            r.to_string()
                .starts_with("taux de réussite 0,99340 < 0,9990"),
            "{r}"
        );
        let r = ArRefusal::Ratio {
            ratio: 1.84,
            threshold: 3.0,
        };
        assert_eq!(r.to_string(), "ratio 1,8 < 3,0");
        let j = serde_json::to_value(ArRefusal::TooFewCandidates { n: 2, min: 4 }).unwrap();
        assert_eq!(j["kind"], "too_few_candidates");
        assert_eq!(band_label(Sys::Galileo, 5), "E5");
    }

    /// Le refus « position non déterminée » se lit en clair et se sérialise.
    #[test]
    fn refus_position_non_determinee() {
        let r = ArRefusal::PositionNotFixed {
            ratio: 14.04,
            max: 2.0,
            n_fixed: 6,
            n: 10,
        };
        assert_eq!(
            r.to_string(),
            "fixation partielle (6 combinaisons entières sur 10) : position pas encore fixée \
             (variance 14,0 fois celle d'une fixation complète, seuil 2,0)"
        );
        let j = serde_json::to_value(&r).unwrap();
        assert_eq!(j["kind"], "position_not_fixed");
        // Désactivé par défaut (PPP inchangé) ; un ancien bilan sans le champ se relit.
        assert_eq!(ArConfig::default().max_pos_var_ratio, 0.0);
        let old: ArSummary = serde_json::from_str(r#"{"fixed":true,"ratio":5.0}"#).unwrap();
        assert_eq!(old.pos_var_ratio, 0.0);
    }

    /// Le refus « position imprécise » se lit en clair et se sérialise ; les écarts-types
    /// contrôlés sont ceux du plan (√(σ_est² + σ_nord²)) et de la hauteur, où que soit le point.
    #[test]
    fn refus_position_imprecise() {
        let r = ArRefusal::PositionImprecise {
            sigma_h_m: 0.0436,
            sigma_u_m: 0.2911,
            max_h_m: 0.05,
            max_u_m: 0.10,
            n_fixed: 9,
            n: 9,
        };
        assert_eq!(
            r.to_string(),
            "ambiguïtés fixées (9 combinaisons entières sur 9), mais géométrie trop faible : \
             position connue à 0,04 m en plan et 0,29 m en hauteur seulement (écarts-types ; \
             seuils 0,05 et 0,10 m)"
        );
        let j = serde_json::to_value(&r).unwrap();
        assert_eq!(j["kind"], "position_imprecise");
        // Désactivé par défaut (PPP inchangé).
        let d = ArConfig::default();
        assert_eq!((d.max_pos_sigma_h_m, d.max_pos_sigma_u_m), (0.0, 0.0));
        // Covariance de 3 cm à l'est, 4 cm au nord, 20 cm en hauteur, en un point quelconque.
        let geo = Geodetic {
            lat: 43.56f64.to_radians(),
            lon: 1.48f64.to_radians(),
            h: 200.0,
        };
        let (e, n, u) = geo.enu_axes();
        let mut cov = [[0.0; 3]; 3];
        for (axis, sigma) in [(e, 0.03), (n, 0.04), (u, 0.20)] {
            for a in 0..3 {
                for b in 0..3 {
                    cov[a][b] += sigma * sigma * axis[a] * axis[b];
                }
            }
        }
        let (h, v) = position_sigmas(&geo.to_ecef(), &cov);
        assert!(
            (h - 0.05).abs() < 1e-9 && (v - 0.20).abs() < 1e-9,
            "{h} {v}"
        );
    }

    /// Simples différences « fixables » : ambiguïtés de nature entière au-dessus du masque, par
    /// constellation et bande ; ni GLONASS, ni sans biais de phase entier, ni satellite écarté.
    #[test]
    fn simples_differences_fixables() {
        let amb = |sys, prn, band, idx, el_deg, bias_ok| AmbInfo {
            sat: Sat::new(sys, prn),
            band,
            idx,
            el_deg,
            arc_epochs: 1,
            arc_span_s: 0.0,
            arc_id: 0,
            bias_ok,
        };
        let ambs = vec![
            amb(Sys::Gps, 1, 1, 3, 60.0, true),
            amb(Sys::Gps, 2, 1, 4, 40.0, true),
            amb(Sys::Gps, 3, 1, 5, 10.0, true),  // sous le masque
            amb(Sys::Gps, 4, 1, 6, 50.0, false), // demi-cycle ou biais absent
            amb(Sys::Gps, 5, 1, 7, 50.0, true),  // écarté à cette époque
            amb(Sys::Glonass, 1, 1, 8, 70.0, true),
            amb(Sys::Galileo, 1, 1, 9, 30.0, true),
            amb(Sys::Galileo, 2, 1, 10, 30.0, true),
            amb(Sys::Gps, 1, 2, 11, 60.0, true), // seule de son groupe : pas de différence
        ];
        let p = DMatrix::<f64>::identity(12, 12);
        let d =
            fixable_single_differences(&ArConfig::default(), &ambs, &p, &[Sat::new(Sys::Gps, 5)]);
        assert_eq!(d.nrows(), 2);
        // Galileo (E) avant GPS (G), comme les candidates.
        assert_eq!((d[(0, 10)], d[(0, 9)]), (1.0, -1.0));
        assert_eq!((d[(1, 4)], d[(1, 3)]), (1.0, -1.0));
        assert_eq!(d.iter().filter(|v| **v != 0.0).count(), 4);
    }

    /// Rapport de variance de la position : 1 quand tout est fixé ; très grand quand le bloc fixé
    /// laisse une direction au flottant, même si les deux autres sont au millimètre.
    #[test]
    fn rapport_de_variance_de_position() {
        // États : position (3), puis quatre ambiguïtés a0..a3. a_i = pos_i / λ + c + bruit pour
        // i = 1..3 (une direction chacune), a0 = c + bruit ; c : terme commun (horloge).
        let (lambda, sp, sc, sn) = (0.19f64, 0.5f64, 30.0f64, 0.01f64);
        let mut j = DMatrix::<f64>::zeros(7, 8); // variables : pos(3), c, bruits(4)
        for a in 0..3 {
            j[(a, a)] = 1.0;
            j[(4 + a, a)] = 1.0 / lambda;
        }
        for a in 0..4 {
            j[(3 + a, 3)] = 1.0;
            j[(3 + a, 4 + a)] = 1.0;
        }
        let mut sigma = DMatrix::<f64>::zeros(8, 8);
        for a in 0..3 {
            sigma[(a, a)] = sp * sp;
        }
        sigma[(3, 3)] = sc * sc;
        for a in 4..8 {
            sigma[(a, a)] = sn * sn;
        }
        let p = sym(&j * sigma * j.transpose());
        let pos_idx = [0usize, 1, 2];
        let sd = |rows: &[usize]| {
            let mut d = DMatrix::<f64>::zeros(rows.len(), 7);
            for (r, i) in rows.iter().enumerate() {
                d[(r, 3 + i)] = 1.0;
                d[(r, 3)] = -1.0;
            }
            d
        };
        // Covariance de la position connaissant les simples différences de `d`.
        let conditional = |d: &DMatrix<f64>| {
            let pdt = &p * d.transpose();
            let pd_p = DMatrix::from_fn(3, d.nrows(), |a, c| pdt[(a, c)]);
            let q = sym(d * &pdt);
            let corr = &pd_p * nalgebra::Cholesky::new(q).unwrap().solve(&pd_p.transpose());
            let mut cov = [[0.0; 3]; 3];
            for a in 0..3 {
                for b in 0..3 {
                    cov[a][b] = p[(a, b)] - corr[(a, b)];
                }
            }
            cov
        };
        let all = sd(&[1, 2, 3]);
        let full = conditional(&all);
        let r = position_variance_ratio(&p, &all, &pos_idx, &full).unwrap();
        assert!((r - 1.0).abs() < 1e-6, "{r}");
        // Deux directions fixées sur trois : la troisième reste au demi-mètre du flottant.
        let part = conditional(&sd(&[1, 2]));
        let r = position_variance_ratio(&p, &all, &pos_idx, &part).unwrap();
        let expected = part[2][2] / full[2][2];
        assert!(part[2][2] > 0.2 && full[2][2] < 1e-5, "{part:?} {full:?}");
        assert!(
            r > 1e4 && (r / expected - 1.0).abs() < 0.5,
            "{r} {expected}"
        );
        // Sans aucune simple différence fixable, la « fixation complète » est le flottant : 1.
        let none = DMatrix::<f64>::zeros(0, 7);
        let float = conditional(&none);
        let r = position_variance_ratio(&p, &none, &pos_idx, &float).unwrap();
        assert!((r - 1.0).abs() < 1e-9, "{r}");
    }

    #[test]
    fn residus_apres_fixation() {
        let g1 = Sat::new(Sys::Gps, 1);
        let g2 = Sat::new(Sys::Gps, 2);
        let rows = vec![
            PhaseRow {
                sat: g1,
                band: 1,
                h: vec![(0, 1.0)],
                post: 0.001,
                r: 1e-5,
                active: true,
            },
            PhaseRow {
                sat: g2,
                band: 1,
                h: vec![(1, 1.0)],
                post: 0.02, // déjà 6,3 σ en flottant
                r: 1e-5,
                active: true,
            },
            PhaseRow {
                sat: g2,
                band: 2,
                h: vec![(1, 1.0)],
                post: 0.5, // rejetée : ignorée
                r: 1e-5,
                active: false,
            },
        ];
        // La fixation déplace l'état 0 de 3 cm : G01 L1 passe à ~9,8 σ.
        let dx = DVector::from_vec(vec![-0.03, 0.0]);
        let (w, m) = fixed_residuals(&rows, &dx, 4.0);
        let (s, b, z) = w.unwrap();
        assert_eq!((s, b), (g1, 1));
        assert!((z - 0.031 / 1e-5f64.sqrt()).abs() < 1e-9 && m >= z);
        // G02 : déjà fort en flottant, la fixation n'y ajoute que 1 cm → 3,2 σ, accepté.
        let dx = DVector::from_vec(vec![0.0, -0.01]);
        let (w, _) = fixed_residuals(&rows, &dx, 4.0);
        assert!(w.is_none(), "{w:?}");
    }

    // ---------------------------------------------------------------------------------------
    // Essais d'injection sur le simulateur : aucune fixation publiée ne doit être fausse.

    use crate::eph::SatState;
    use crate::models::{self, Geodetic};
    use crate::obs::EpochObs;
    use crate::ppp::{PppConfig, Solution};
    use crate::provider::SatProvider;
    use crate::sat::{wavelength, Signal};
    use crate::sim::{SimConfig, SimWorld, TruthProvider};
    use crate::time::Epoch;

    fn err_m(w: &SimWorld, s: &Solution) -> f64 {
        let truth = w.truth_position(s.t);
        models::norm(&Geodetic::from_ecef(&truth).to_enu(&models::sub(&s.pos, &truth)))
    }

    /// Réglages des essais qui portent sur autre chose que le seuil de variance (maintien,
    /// recherche tronquée, biais faux) : l'ancien seuil de 25 cycles² fait tenter la fixation dès
    /// les premières minutes du simulateur, ce que ces essais supposent. Le seuil par défaut
    /// (0,25) est éprouvé sur données réelles par le banc gnss-engine / MRTKLIB.
    fn sim_ar() -> ArConfig {
        ArConfig {
            max_var_cycles2: 25.0,
            ..Default::default()
        }
    }

    fn ar_ppp(ar: ArConfig) -> Ppp {
        Ppp::new(PppConfig {
            bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
            use_phase_bias: true,
            ar: Some(ar),
            ..Default::default()
        })
    }

    fn run(
        w: &SimWorld,
        obs: &[EpochObs],
        prov: &dyn SatProvider,
        ppp: &mut Ppp,
    ) -> Vec<(Solution, f64)> {
        let mut out = Vec::new();
        for ep in obs {
            let Ok(s) = ppp.process(ep, prov) else {
                continue;
            };
            let float_pos = ppp.position().unwrap();
            let vf = ppp.variance_factors();
            out.push({
                let e = err_m(w, &s);
                if std::env::var("AR_DEBUG").is_ok() {
                    let mut f = s.clone();
                    f.pos = float_pos;
                    let fe = err_m(w, &f);
                    let a = s.ar.clone().unwrap_or_default();
                    eprintln!(
                        "  {} fixé {} err {:.3} σ {:.3} | flottant err {:.3} | vf {:.2}/{:.2} ratio {:.1} P {:.6} nfix {}/{} rés {:.1} excl {:?} {:?}",
                        s.epochs, s.fixed, e, sigma_max(&s), fe, vf.0, vf.1, a.ratio, a.success_rate, a.n_fixed,
                        a.n_candidates, a.max_resid_sigma,
                        a.excluded.iter().map(|(x, z)| format!("{x} ({z})")).collect::<Vec<_>>(),
                        a.reason
                    );
                }
                (s, e)
            });
        }
        out
    }

    fn sigma_max(s: &Solution) -> f64 {
        s.sigma_enu.iter().cloned().fold(0.0, f64::max)
    }

    /// Chaque époque fixée reste cohérente avec son écart-type (3σ + 1 cm), et une fixation
    /// « solide » (σ horizontal < 2 cm) est à moins de 3 cm de la vérité.
    fn assert_no_false_fix(sols: &[(Solution, f64)], what: &str) {
        for (s, e) in sols.iter().filter(|(s, _)| s.fixed) {
            let sm = sigma_max(s);
            assert!(
                *e < 3.0 * sm + 0.01,
                "{what} : fixation fausse, erreur {e:.3} m pour σ {sm:.3} m ({:?})",
                s.ar
            );
            if s.sigma_enu[0].hypot(s.sigma_enu[1]) < 0.02 {
                assert!(
                    *e < 0.03,
                    "{what} : fixation solide fausse, erreur {e:.3} m"
                );
            }
        }
    }

    /// Fournisseur dont le biais de phase d'un satellite et d'une bande est faux.
    struct BiasedProvider<'a> {
        inner: TruthProvider<'a>,
        sat: Sat,
        band: u8,
        offset_m: f64,
    }

    impl SatProvider for BiasedProvider<'_> {
        fn sat_state(&self, sat: Sat, t_tx: Epoch) -> Option<SatState> {
            self.inner.sat_state(sat, t_tx)
        }
        fn code_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<f64> {
            self.inner.code_bias(sat, sig, t)
        }
        fn phase_bias(&self, sat: Sat, sig: Signal, t: Epoch) -> Option<(f64, bool)> {
            self.inner.phase_bias(sat, sig, t).map(|(b, i)| {
                if sat == self.sat && sig.band == self.band {
                    (b + self.offset_m, i)
                } else {
                    (b, i)
                }
            })
        }
        fn sat_pco_delta(&self, sat: Sat, band: u8, t_tx: Epoch) -> Option<[f64; 3]> {
            self.inner.sat_pco_delta(sat, band, t_tx)
        }
        fn glo_channel(&self, sat: Sat) -> Option<i8> {
            self.inner.glo_channel(sat)
        }
        fn name(&self) -> &'static str {
            "biaisé"
        }
    }

    /// Satellites GPS de la première époque, du plus haut au plus bas.
    fn gps_by_elevation(w: &SimWorld, obs: &[EpochObs]) -> Vec<Sat> {
        let mut probe = ar_ppp(ArConfig::default());
        let s0 = probe.process(&obs[0], &w.provider()).unwrap();
        let mut gps: Vec<_> = s0
            .sats
            .iter()
            .filter(|s| s.sat.sys == Sys::Gps && s.el_deg > 35.0)
            .collect();
        gps.sort_by(|a, b| b.el_deg.total_cmp(&a.el_deg));
        gps.iter().map(|s| s.sat).collect()
    }

    /// Biais de phase faux de 0,3 cycle sur L1 d'un satellite (flux SSR erroné) : le flottant
    /// l'absorbe dans l'ambiguïté, la fixation le révèle dans les résidus ; le satellite est
    /// écarté et les autres fixent juste.
    #[test]
    fn biais_de_phase_faux_ecarte() {
        let cfg = SimConfig {
            duration_s: 3600.0,
            interval_s: 30.0,
            seed: 13,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let lam = wavelength(Sys::Gps, 1, None).unwrap();
        for (rank, victim) in gps_by_elevation(&w, &obs).into_iter().take(2).enumerate() {
            let prov = BiasedProvider {
                inner: w.provider(),
                sat: victim,
                band: 1,
                offset_m: 0.3 * lam,
            };
            let mut ppp = ar_ppp(sim_ar());
            let sols = run(&w, &obs, &prov, &mut ppp);
            assert_no_false_fix(&sols, "biais faux");
            let caught = sols
                .iter()
                .filter(|(s, _)| {
                    s.ar.as_ref()
                        .is_some_and(|a| a.excluded.iter().any(|(x, _)| *x == victim))
                })
                .count();
            let other = sols
                .iter()
                .filter(|(s, _)| {
                    s.ar.as_ref()
                        .is_some_and(|a| a.excluded.iter().any(|(x, _)| *x != victim))
                })
                .count();
            let fixed = sols.iter().filter(|(s, _)| s.fixed).count();
            let worst = sols
                .iter()
                .skip(40)
                .filter(|(s, _)| s.fixed)
                .map(|(_, e)| *e)
                .fold(0.0, f64::max);
            eprintln!(
                "biais faux sur {victim} (rang {rank}) : écarté à {caught} époques (autres : {other}), \
                 {fixed}/{} fixées, erreur fixée max après 20 min {worst:.4} m",
                sols.len()
            );
            assert!(
                caught > 60,
                "satellite au biais faux rarement écarté : {caught}"
            );
            assert_eq!(other, 0, "mauvais satellite écarté");
            assert!(
                fixed > sols.len() * 3 / 4,
                "les autres satellites doivent fixer : {fixed}"
            );
            assert!(worst < 0.02, "{worst}");
        }
    }

    /// Recherche tronquée : jamais de fixation, raison donnée.
    #[test]
    fn recherche_tronquee_refusee() {
        let cfg = SimConfig {
            duration_s: 1200.0,
            interval_s: 30.0,
            seed: 13,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let mut ppp = ar_ppp(ArConfig {
            max_search_iter: 5,
            ..sim_ar()
        });
        let sols = run(&w, &obs, &w.provider(), &mut ppp);
        assert!(sols.iter().all(|(s, _)| !s.fixed));
        let incomplete = sols
            .iter()
            .filter(|(s, _)| {
                s.ar.as_ref().and_then(|a| a.refusal.as_ref()) == Some(&ArRefusal::SearchIncomplete)
            })
            .count();
        assert!(incomplete > sols.len() / 2, "{incomplete}");
        // Chaque époque non fixée porte une raison lisible.
        assert!(sols
            .iter()
            .all(|(s, _)| s.ar.as_ref().is_some_and(|a| a.reason.is_some())));
    }

    /// Géométrie faible (GPS seul, masque haut) et bruit réel deux fois plus fort que le modèle du
    /// filtre (code 0,6 m pour 0,3 m, phase 4 mm pour 3 mm) : sans les facteurs de variance, le
    /// filtre trop confiant fixait faux (7 cm pour σ 2,6 cm) ; avec eux, aucune fixation fausse.
    #[test]
    fn geometrie_faible() {
        for seed in [3u64, 5, 21] {
            let cfg = SimConfig {
                duration_s: 1800.0,
                interval_s: 30.0,
                seed,
                systems: vec![Sys::Gps],
                signals: vec![(Sys::Gps, vec![Signal::new(1, 'C'), Signal::new(2, 'W')])],
                noise_code: 0.6,
                noise_phase: 0.004,
                ..Default::default()
            };
            let mut w = SimWorld::new(cfg);
            let obs = w.generate();
            let mut ppp = Ppp::new(PppConfig {
                systems: vec![Sys::Gps],
                bands: vec![(Sys::Gps, vec![1, 2])],
                elevation_mask_deg: 25.0,
                use_phase_bias: true,
                ar: Some(ArConfig::default()),
                ..Default::default()
            });
            let sols = run(&w, &obs, &w.provider(), &mut ppp);
            assert_no_false_fix(&sols, "géométrie faible");
            let first_fix = sols.iter().position(|(s, _)| s.fixed);
            let early: Vec<String> = sols
                .iter()
                .take(first_fix.unwrap_or(sols.len()).min(10))
                .filter_map(|(s, _)| s.ar.as_ref()?.reason.clone())
                .collect();
            eprintln!(
                "géométrie faible (graine {seed}) : {} satellites, premier fix {first_fix:?}, \
                 {}/{} fixées ; premiers refus : {:?}",
                sols[0].0.n_sat,
                sols.iter().filter(|(s, _)| s.fixed).count(),
                sols.len(),
                early.iter().take(3).collect::<Vec<_>>()
            );
            assert!(sols.iter().take(3).all(|(s, _)| !s.fixed));
            assert!(sols
                .iter()
                .all(|(s, _)| s.fixed || s.ar.as_ref().is_some_and(|a| a.reason.is_some())));
        }
    }

    /// Maintien : les entiers stables sont maintenus, sans retour arrière ni fixation fausse.
    #[test]
    fn maintien_nominal() {
        let cfg = SimConfig {
            duration_s: 3600.0,
            interval_s: 30.0,
            seed: 13,
            ..Default::default()
        };
        let mut w = SimWorld::new(cfg);
        let obs = w.generate();
        let mut ppp = ar_ppp(ArConfig {
            hold: true,
            hold_min_epochs: 5,
            ..sim_ar()
        });
        let sols = run(&w, &obs, &w.provider(), &mut ppp);
        assert_no_false_fix(&sols, "maintien");
        let mem = ppp.ar_memory();
        let fixed = sols.iter().filter(|(s, _)| s.fixed).count();
        eprintln!(
            "maintien : {} simples différences maintenues, {} retours arrière, {fixed}/{} fixées",
            mem.n_held(),
            mem.releases,
            sols.len()
        );
        assert!(mem.n_held() >= 8, "{}", mem.n_held());
        assert_eq!(mem.releases, 0);
        assert!(fixed > sols.len() * 3 / 4);
    }

    /// Saut d'un cycle non détecté (détecteurs GF et MW désactivés, verrouillage continu) sur des
    /// satellites maintenus : la phase est écartée a posteriori, l'ambiguïté repart (un
    /// satellite) ou tout le maintien est retiré (deux satellites) ; aucune fixation fausse.
    #[test]
    fn maintien_et_saut_non_detecte() {
        for n_victims in [1usize, 2] {
            let cfg = SimConfig {
                duration_s: 3600.0,
                interval_s: 30.0,
                seed: 13,
                ..Default::default()
            };
            let mut w = SimWorld::new(cfg);
            let mut obs = w.generate();
            let mut ppp = Ppp::new(PppConfig {
                bands: vec![(Sys::Gps, vec![1, 2]), (Sys::Galileo, vec![1, 5])],
                use_phase_bias: true,
                gf_slip_m: 10.0,
                mw_slip_cycles: 1e4,
                ar: Some(ArConfig {
                    hold: true,
                    hold_min_epochs: 5,
                    ..sim_ar()
                }),
                ..Default::default()
            });
            let k_slip = 70;
            let before = run(&w, &obs[..k_slip], &w.provider(), &mut ppp);
            let held = ppp.ar_memory().held();
            let mut victims: Vec<Sat> = Vec::new();
            for (s, b, _, _) in &held {
                if *b == 1 && s.sys == Sys::Gps && !victims.contains(s) {
                    victims.push(*s);
                }
            }
            victims.truncate(n_victims);
            assert_eq!(
                victims.len(),
                n_victims,
                "maintien avant le saut : {held:?}"
            );
            for e in obs.iter_mut().skip(k_slip) {
                for so in e.sats.iter_mut().filter(|so| victims.contains(&so.sat)) {
                    for sig in so.signals.iter_mut().filter(|s| s.sig.band == 1) {
                        if let Some(ph) = sig.phase.as_mut() {
                            *ph += 1.0;
                        }
                    }
                }
            }
            let after = run(&w, &obs[k_slip..], &w.provider(), &mut ppp);
            assert_no_false_fix(&before, "avant le saut");
            assert_no_false_fix(&after, "après le saut");
            let reset = after
                .iter()
                .take(6)
                .any(|(s, _)| s.sats.iter().any(|x| victims.contains(&x.sat) && x.slip));
            let released = after.iter().take(6).any(|(s, _)| {
                matches!(
                    s.ar.as_ref().and_then(|a| a.refusal.as_ref()),
                    Some(ArRefusal::HoldReleased { .. })
                )
            });
            let fixed_late = after.iter().skip(10).filter(|(s, _)| s.fixed).count();
            eprintln!(
                "saut non détecté sur {victims:?} : réinitialisée {reset}, maintien retiré {released}, \
                 {} retours arrière, {fixed_late}/{} fixées ensuite",
                ppp.ar_memory().releases,
                after.len() - 10
            );
            if n_victims == 1 {
                assert!(reset, "l'ambiguïté du satellite sauté doit repartir");
            } else {
                assert!(reset || released, "le maintien contredit doit être retiré");
            }
            assert!(fixed_late > (after.len() - 10) / 2, "{fixed_late}");
        }
    }
}

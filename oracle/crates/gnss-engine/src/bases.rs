//! Surveillance des bases par leurs voisines : le cœur réseau détecte seul une base dont
//! l'antenne a bougé (`docs/vrs/bases-deplacees.md`).
//!
//! Une base qui bouge sans que ses coordonnées déclarées changent fausse toutes les corrections
//! de ses triangles, et ses triangles ferment toujours (l'erreur est la même sur ses deux
//! liaisons de chaque triangle) : la fermeture ne la voit pas. Ce qui la trahit, c'est la
//! géométrie : sur chacune de ses liaisons, les résidus non dispersifs des satellites fixés
//! prennent d'un coup la forme `−u·d` (u : direction du satellite, d : le déplacement).
//!
//! 1. **Variation d'une époque à l'autre**, par liaison : sur les satellites fixés aux deux
//!    époques, la phase sans ionosphère moins la géométrie (le résidu non dispersif plus ce que
//!    pèsent ses entiers : elle ne dépend pas des entiers, que le cœur peut changer au moment du
//!    saut), moindres carrés de sa variation sur un décalage (est, nord, haut) et une horloge
//!    par constellation. Le retard humide ne bouge pas
//!    en 30 s : il n'entre pas, et la hauteur se sépare bien (mesuré directement, le décalage de
//!    position d'une liaison se confond avec le retard humide, ±10 cm de bruit).
//! 2. **Saut** : au moins [`ReglagesBases::liaisons_min`] liaisons d'une base voient, à la même
//!    époque, une variation de plus de [`ReglagesBases::saut_m`] dans la même direction (ce qui
//!    sort de cette direction reste sous [`ReglagesBases::travers`] fois le saut).
//! 3. **Confirmation** après [`ReglagesBases::maintien_s`] : sur ces liaisons, le niveau
//!    (variations cumulées) des époques suivantes dépasse encore de
//!    [`ReglagesBases::maintien_m`] celui des époques précédentes (si le cœur a défixé ces
//!    liaisons au moment du saut, elle attend qu'elles se refixent, au plus
//!    [`ReglagesBases::attente_max_s`]), et l'ajustement du réseau
//!    ([`crate::network::adjust`]) sur ces marches désigne bien cette base. Elle est alors **mise
//!    de côté** : le service retire les zones qui la contiennent, le cœur continue de suivre ses
//!    liaisons.
//! 4. **Retour** : un saut inverse confirmé la ramène à sa position déclarée ; elle est
//!    **réintégrée** après [`ReglagesBases::calme_s`] de calme. **Nouvelle position** : sans
//!    retour pendant [`ReglagesBases::stable_s`], la position déclarée plus le saut est
//!    proposée ([`EvenementBase::NouvellePosition`]). Le jumeau l'applique seul
//!    ([`crate::netrtk::NetCore::deplacer_station`], puis [`SurveillanceBases::position_appliquee`]) ;
//!    en exploitation, elle attend l'accord de l'administrateur. **Suivi perdu** (liaisons
//!    défixées ou muettes plus de [`ReglagesBases::trou_max_s`]) : on ne sait plus où elle est ;
//!    elle reste de côté, sans position proposée, jusqu'à la décision de l'administrateur
//!    ([`EvenementBase::SuiviPerdu`]). Des liaisons qui se relisent ne prouvent pas son retour :
//!    à 1 Hz, le cœur refixe celles d'une base restée déplacée de 12 cm.
//!
//! Seuils mesurés sur les dix jours du banc RGP (10 bases, 30 s) : bruit de la variation
//! commune à trois liaisons au plus 13 cm sur une époque, 9 cm avec la confirmation ; l'antenne
//! d'AGDE montée de 20 cm : 20 cm sur l'époque, 18 cm confirmés.

use std::collections::{BTreeMap, VecDeque};

use nalgebra::{DMatrix, DVector};

use crate::eph::NavStore;
use crate::models::{azimuth_elevation, Geodetic, V3};
use crate::netrtk::{NetCore, NetEpoch};
use crate::network::{self, NetworkConfig};
use crate::sat::{frequency, Sat, C};
use crate::time::Epoch;

/// Seuils et durées de la surveillance des bases.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct ReglagesBases {
    /// Saut minimal (m) vu sur chaque liaison de la base, à la même époque.
    pub saut_m: f64,
    /// Liaisons d'accord nécessaires.
    pub liaisons_min: usize,
    /// Part du saut d'une liaison permise hors de la direction commune.
    pub travers: f64,
    /// Durée (s) de la confirmation, et marche minimale (m) à son terme.
    pub maintien_s: f64,
    pub maintien_m: f64,
    /// Marche minimale (m) quand les époques arrivent au plus toutes les
    /// [`ReglagesBases::rapide_s`] secondes : la moyenne sur 2,5 minutes porte alors sur
    /// 150 époques au lieu de 5, son bruit est bien plus faible.
    pub maintien_rapide_m: f64,
    pub rapide_s: i64,
    /// Au-delà de cet écart (s) entre deux époques fixées d'une liaison, son niveau repart de
    /// zéro. La phase reste continue quand le cœur relâche ses entiers quelques minutes.
    pub trou_max_s: f64,
    /// Liaisons défixées juste après le saut : la confirmation attend au plus cette durée (s)
    /// qu'elles se refixent.
    pub attente_max_s: f64,
    /// Calme (s) avant de réintégrer une base revenue ou repositionnée.
    pub calme_s: f64,
    /// Sans retour pendant cette durée (s), la nouvelle position est proposée.
    pub stable_s: f64,
    /// Un saut inverse vaut au moins cette part du saut de départ.
    pub retour_part: f64,
}

impl Default for ReglagesBases {
    /// Décision du propriétaire (18/11) : trois liaisons d'accord, saut de plus de 10 cm,
    /// confirmé 2,5 min, réintégration après 30 min de calme ; nouvelle position proposée après
    /// une heure. Mesuré à 30 s (dix jours) et à 1 Hz (deux heures) : à 1 Hz, la marche
    /// confirmée est jugée à 6 cm (bruit : 4 cm au plus ; un retour de 12 cm lu 9 cm).
    fn default() -> Self {
        ReglagesBases {
            saut_m: 0.10,
            liaisons_min: 3,
            travers: 0.5,
            maintien_s: 150.0,
            maintien_m: 0.10,
            maintien_rapide_m: 0.06,
            rapide_s: 5,
            trou_max_s: 600.0,
            attente_max_s: 600.0,
            calme_s: 1800.0,
            stable_s: 3600.0,
            retour_part: 0.5,
        }
    }
}

/// Ce qui arrive à une base.
#[derive(Debug, Clone, PartialEq)]
pub enum EvenementBase {
    /// Saut confirmé : la base est mise de côté. `saut_m` : est, nord, haut (m), à la base.
    Ecartee { t: Epoch, base: usize, saut_m: V3 },
    /// Saut inverse confirmé : la base est revenue à sa position déclarée.
    Revenue { t: Epoch, base: usize },
    /// Pas de retour : position déclarée plus le saut (`repere`, ECEF), à valider.
    NouvellePosition {
        t: Epoch,
        base: usize,
        saut_m: V3,
        repere: V3,
    },
    /// Calme depuis assez longtemps : la base rentre dans le service.
    Reintegree { t: Epoch, base: usize },
    /// Mise de côté et plus suivie (liaisons défixées ou muettes) : on ne sait plus où elle
    /// est. Elle reste de côté, sans position proposée, jusqu'à la décision de l'administrateur.
    SuiviPerdu { t: Epoch, base: usize },
}

/// Issue d'une confirmation.
enum Confirmation {
    Oui(V3),
    Non,
    Attendre,
}

#[derive(Debug, Clone, PartialEq)]
enum Etat {
    Normale,
    /// Saut vu à `t0`, à confirmer ; `avant` : l'état à reprendre s'il ne l'est pas.
    Suspecte {
        t0: i64,
        saut_m: V3,
        retour: bool,
        avant: Box<Etat>,
    },
    /// Mise de côté depuis `depuis`. `references` : par liaison, son segment et son niveau
    /// avant le saut, et le sens (+1 si la base est au bout `b`) ; `perdu` : suivi perdu, déjà
    /// signalé.
    Ecartee {
        depuis: i64,
        saut_m: V3,
        proposee: bool,
        references: Vec<(usize, u64, V3, f64)>,
        perdu: bool,
    },
    /// Revenue ou repositionnée : hors service jusqu'à `depuis + calme_s`.
    Calme {
        depuis: i64,
    },
}

/// Phase sans ionosphère moins géométrie (m), par satellite fixé d'une liaison.
type Residus = BTreeMap<Sat, f64>;

/// Une liaison : ses satellites de l'époque précédente, et son niveau.
#[derive(Debug, Clone, Default)]
struct SuiviLien {
    a: usize,
    b: usize,
    precedente: Option<(i64, Residus)>,
    segment: u64,
    niveau: V3,
    /// (instant, segment, niveau).
    histoire: VecDeque<(i64, u64, V3)>,
}

/// Variation d'une liaison à une époque : extrémités (`a`, `b`) et variation (b − a, est, nord,
/// haut à `b` ; `None` si elle n'a pas pu être calculée).
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Variation {
    pub lien: usize,
    pub a: usize,
    pub b: usize,
    pub d_m: Option<V3>,
}

/// La surveillance des bases d'un cœur.
#[derive(Debug, Clone)]
pub struct SurveillanceBases {
    reglages: ReglagesBases,
    etats: Vec<Etat>,
    liens: BTreeMap<usize, SuiviLien>,
    /// Instant de la dernière époque, et plus petit écart vu entre deux époques (s).
    derniere: Option<i64>,
    pas_s: Option<i64>,
}

fn cle(t: Epoch) -> i64 {
    t.sec + t.frac.round() as i64
}

fn norme(v: &V3) -> f64 {
    (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt()
}

fn mediane(mut v: Vec<f64>) -> f64 {
    v.sort_by(f64::total_cmp);
    let n = v.len();
    if n == 0 {
        return 0.0;
    }
    if n % 2 == 1 {
        v[n / 2]
    } else {
        0.5 * (v[n / 2 - 1] + v[n / 2])
    }
}

/// Direction commune de vecteurs : la médiane, si au moins `n_min` vecteurs dépassent `seuil`
/// dans sa direction et ne s'en écartent pas de plus de `travers` fois leur part utile.
fn commune(vs: &[V3], n_min: usize, seuil: f64, travers: f64) -> Option<V3> {
    if vs.len() < n_min.max(1) {
        return None;
    }
    let m = [
        mediane(vs.iter().map(|v| v[0]).collect()),
        mediane(vs.iter().map(|v| v[1]).collect()),
        mediane(vs.iter().map(|v| v[2]).collect()),
    ];
    let nm = norme(&m);
    if nm < 1e-9 {
        return None;
    }
    let u = [m[0] / nm, m[1] / nm, m[2] / nm];
    for v in vs {
        let p = v[0] * u[0] + v[1] * u[1] + v[2] * u[2];
        let perp = (norme(v).powi(2) - p * p).max(0.0).sqrt();
        if p <= seuil || perp > travers * p.max(seuil) {
            return None;
        }
    }
    Some(m)
}

/// Variation du décalage d'une liaison : moindres carrés de `dr = −u·d + horloge(système)`.
/// Un satellite qui s'écarte de plus de 3 cm de l'ajustement (saut de cycle) est retiré, le
/// pire d'abord, tant qu'il en reste assez. Une constellation qui n'a qu'un satellite est
/// laissée de côté : il ne sert qu'à sa propre horloge.
fn variation(lignes: &[(u8, f64, V3)], marge: usize) -> Option<V3> {
    let mut garde = sans_isoles(lignes.to_vec());
    loop {
        let (d, residus) = ajuster(&garde, marge)?;
        let pire = residus
            .iter()
            .enumerate()
            .max_by(|x, y| x.1.abs().total_cmp(&y.1.abs()));
        match pire {
            Some((i, r)) if r.abs() > 0.03 => {
                garde.remove(i);
                garde = sans_isoles(garde);
            }
            _ => return Some(d),
        }
    }
}

/// Variation d'une liaison à l'instant `ts`, depuis sa dernière époque fixée, que `actuels`
/// remplace. `None` : le niveau repart de zéro (première époque, trou de plus de `trou_max_s`,
/// ou variation incalculable).
fn suivre(
    suivi: &mut SuiviLien,
    ts: i64,
    actuels: Residus,
    trou_max_s: f64,
    marge: usize,
    direction: impl Fn(Sat) -> Option<V3>,
) -> Option<V3> {
    let lignes: Option<Vec<(u8, f64, V3)>> = match &suivi.precedente {
        Some((t0, avant)) if ((ts - t0) as f64) <= trou_max_s => Some(
            actuels
                .iter()
                .filter_map(|(sat, r)| {
                    let r0 = avant.get(sat)?;
                    Some((sat.sys as u8, r - r0, direction(*sat)?))
                })
                .collect(),
        ),
        _ => None,
    };
    suivi.precedente = Some((ts, actuels));
    variation(&lignes?, marge)
}

/// Retire les satellites seuls de leur constellation.
fn sans_isoles(lignes: Vec<(u8, f64, V3)>) -> Vec<(u8, f64, V3)> {
    let mut nombre: BTreeMap<u8, usize> = BTreeMap::new();
    for l in &lignes {
        *nombre.entry(l.0).or_default() += 1;
    }
    lignes
        .into_iter()
        .filter(|l| nombre.get(&l.0).is_some_and(|n| *n > 1))
        .collect()
}

/// Moindres carrés de la variation, et résidus de chaque satellite. Il faut `marge` mesures de
/// plus que d'inconnues : deux à 30 s (une seule laisse passer des géométries faibles : fausses
/// mises de côté sur les journées sans panne), une à 1 Hz (juste après un saut, une liaison n'y
/// a parfois plus que cinq satellites d'une constellation).
fn ajuster(lignes: &[(u8, f64, V3)], marge: usize) -> Option<(V3, Vec<f64>)> {
    let mut systemes: Vec<u8> = lignes.iter().map(|l| l.0).collect();
    systemes.sort_unstable();
    systemes.dedup();
    let k = 3 + systemes.len();
    if lignes.len() < k + marge {
        return None;
    }
    let mut a = DMatrix::<f64>::zeros(lignes.len(), k);
    let mut y = DVector::<f64>::zeros(lignes.len());
    for (i, (s, dr, u)) in lignes.iter().enumerate() {
        a[(i, 0)] = -u[0];
        a[(i, 1)] = -u[1];
        a[(i, 2)] = -u[2];
        let j = systemes.iter().position(|x| x == s)?;
        a[(i, 3 + j)] = 1.0;
        y[i] = *dr;
    }
    let n = a.transpose() * &a;
    let b = a.transpose() * &y;
    let x = n.lu().solve(&b)?;
    let residus = (y - &a * &x).iter().copied().collect();
    Some(([x[0], x[1], x[2]], residus))
}

impl SurveillanceBases {
    pub fn new(n_bases: usize, reglages: ReglagesBases) -> Self {
        SurveillanceBases {
            reglages,
            etats: vec![Etat::Normale; n_bases],
            liens: BTreeMap::new(),
            derniere: None,
            pas_s: None,
        }
    }

    /// Marche minimale de la confirmation, selon la cadence des époques.
    fn maintien_m(&self) -> f64 {
        if self.rapide() {
            self.reglages.maintien_rapide_m
        } else {
            self.reglages.maintien_m
        }
    }

    /// Les époques arrivent au plus toutes les [`ReglagesBases::rapide_s`] secondes.
    fn rapide(&self) -> bool {
        self.pas_s.is_some_and(|p| p <= self.reglages.rapide_s)
    }

    pub fn reglages(&self) -> &ReglagesBases {
        &self.reglages
    }

    /// La base est hors service : mise de côté, ou revenue mais pas encore réintégrée.
    pub fn ecartee(&self, base: usize) -> bool {
        matches!(
            self.etats.get(base),
            Some(Etat::Ecartee { .. } | Etat::Calme { .. })
                | Some(Etat::Suspecte { retour: true, .. })
        )
    }

    /// Une zone (les trois bases d'un triangle) est hors service.
    pub fn zone_ecartee(&self, bases: &[usize]) -> bool {
        bases.iter().any(|b| self.ecartee(*b))
    }

    /// Variations de toutes les liaisons à cette époque (satellites fixés aux deux époques).
    pub fn variations(
        &mut self,
        core: &NetCore,
        ep: &NetEpoch,
        nav: &NavStore,
        t: Epoch,
    ) -> Vec<Variation> {
        let ts = cle(t);
        let trou_max_s = self.reglages.trou_max_s;
        let marge = if self.rapide() { 1 } else { 2 };
        let mut out = Vec::new();
        for l in &ep.links {
            let Some(lien) = core.links.get(l.link) else {
                continue;
            };
            let Some(sb) = core.stations.get(lien.b) else {
                continue;
            };
            // La phase sans ionosphère moins la géométrie : résidu plus ses entiers, en mètres.
            let actuels: Residus = l
                .sats
                .iter()
                .filter_map(|s| {
                    let (b1, b2) = lien.band_pair(s.sat.sys)?;
                    let f1 = frequency(s.sat.sys, b1, None)?;
                    let f2 = frequency(s.sat.sys, b2, None)?;
                    let l_nl = C / (f1 + f2);
                    let k_wl = C * f2 / (f1 * f1 - f2 * f2);
                    Some((s.sat, s.nondisp_m + l_nl * s.n1 as f64 + k_wl * s.wl as f64))
                })
                .collect();
            if actuels.is_empty() {
                // Liaison défixée : rien à cette époque, son niveau attend qu'elle se refixe.
                continue;
            }
            let geo = Geodetic::from_ecef(&sb.marker);
            let direction = |sat: Sat| -> Option<V3> {
                let eph = nav.select(sat, t)?;
                let (az, el) = azimuth_elevation(&geo, &sb.marker, &eph.state(t).pos);
                (el.is_finite() && el > 0.0)
                    .then(|| [el.cos() * az.sin(), el.cos() * az.cos(), el.sin()])
            };
            let suivi = self.liens.entry(l.link).or_default();
            out.push(Variation {
                lien: l.link,
                a: lien.a,
                b: lien.b,
                d_m: suivre(suivi, ts, actuels, trou_max_s, marge, direction),
            });
        }
        out
    }

    /// Une époque du cœur : variations, puis jugement. `reperes` : repère (ECEF) de chaque base.
    pub fn noter(
        &mut self,
        core: &NetCore,
        ep: &NetEpoch,
        nav: &NavStore,
        t: Epoch,
    ) -> Vec<EvenementBase> {
        let v = self.variations(core, ep, nav, t);
        let reperes: Vec<V3> = core.stations.iter().map(|s| s.marker).collect();
        self.avancer(t, &v, &reperes)
    }

    /// Le niveau moyen d'une liaison sur `[de, a)`, sur ses époques du segment `seg`, s'il y en
    /// a au moins deux.
    fn niveau_moyen(&self, lien: usize, de: i64, a: i64, seg: u64) -> Option<V3> {
        let s = self.liens.get(&lien)?;
        let pris: Vec<&(i64, u64, V3)> = s
            .histoire
            .iter()
            .filter(|(t, g, _)| *t >= de && *t < a && *g == seg)
            .collect();
        if pris.len() < 2 {
            return None;
        }
        let n = pris.len() as f64;
        let mut m = [0.0; 3];
        for (_, _, v) in &pris {
            for c in 0..3 {
                m[c] += v[c] / n;
            }
        }
        Some(m)
    }

    /// Marche d'une liaison à `t0` : niveau moyen de `[t0, fin]` moins celui des
    /// [`ReglagesBases::maintien_s`] précédentes, sur le segment où le saut a été vu (une
    /// remise à zéro après le saut n'efface pas ce qui a été vu avant elle).
    fn marche(&self, lien: usize, t0: i64, fin: i64) -> Option<V3> {
        let w = self.reglages.maintien_s.round() as i64;
        let seg = self
            .liens
            .get(&lien)?
            .histoire
            .iter()
            .find(|x| x.0 == t0)?
            .1;
        let avant = self.niveau_moyen(lien, t0 - w, t0, seg)?;
        let apres = self.niveau_moyen(lien, t0, fin + 1, seg)?;
        Some([
            apres[0] - avant[0],
            apres[1] - avant[1],
            apres[2] - avant[2],
        ])
    }

    /// La logique seule, sur des variations déjà calculées (essais).
    pub fn avancer(
        &mut self,
        t: Epoch,
        variations: &[Variation],
        reperes: &[V3],
    ) -> Vec<EvenementBase> {
        let r = self.reglages;
        let ts = cle(t);
        if let Some(d) = self.derniere.filter(|d| ts > *d) {
            self.pas_s = Some(self.pas_s.map_or(ts - d, |p| p.min(ts - d)));
        }
        self.derniere = Some(ts);
        // Niveaux des liaisons.
        for v in variations {
            let s = self.liens.entry(v.lien).or_default();
            s.a = v.a;
            s.b = v.b;
            match v.d_m {
                Some(d) => {
                    for c in 0..3 {
                        s.niveau[c] += d[c];
                    }
                }
                None => {
                    s.segment += 1;
                    s.niveau = [0.0; 3];
                }
            }
            s.histoire.push_back((ts, s.segment, s.niveau));
            let garde = 3 * r.maintien_s.round() as i64 + 60;
            while s.histoire.front().is_some_and(|x| x.0 < ts - garde) {
                s.histoire.pop_front();
            }
        }
        if self.etats.len() < reperes.len() {
            self.etats.resize(reperes.len(), Etat::Normale);
        }
        let mut evenements = Vec::new();
        for base in 0..self.etats.len() {
            // Variations de ses liaisons, orientées vers elle.
            let vues: Vec<V3> = variations
                .iter()
                .filter_map(|v| {
                    let d = v.d_m?;
                    if v.b == base {
                        Some(d)
                    } else if v.a == base {
                        Some([-d[0], -d[1], -d[2]])
                    } else {
                        None
                    }
                })
                .collect();
            let saut = commune(&vues, r.liaisons_min, r.saut_m, r.travers);
            let etat = std::mem::replace(&mut self.etats[base], Etat::Normale);
            let nouvel = match etat {
                Etat::Normale => match saut {
                    Some(s) => Etat::Suspecte {
                        t0: ts,
                        saut_m: s,
                        retour: false,
                        avant: Box::new(Etat::Normale),
                    },
                    None => Etat::Normale,
                },
                Etat::Ecartee {
                    depuis,
                    saut_m,
                    proposee,
                    references,
                    perdu,
                } => {
                    let n = norme(&saut_m).max(1e-9);
                    let inverse = saut.filter(|x| {
                        (x[0] * saut_m[0] + x[1] * saut_m[1] + x[2] * saut_m[2]) / n
                            < -r.retour_part * n
                    });
                    let lisible = saut.is_none() && vues.len() >= r.liaisons_min;
                    match (inverse, self.decalage_suivi(&references, ts)) {
                        (Some(x), _) => Etat::Suspecte {
                            t0: ts,
                            saut_m: x,
                            retour: true,
                            avant: Box::new(Etat::Ecartee {
                                depuis,
                                saut_m,
                                proposee,
                                references,
                                perdu,
                            }),
                        },
                        // Suivie sans coupure, sans saut inverse : toujours déplacée. Nouvelle
                        // position (le saut confirmé : le cumul des variations dérive sur une
                        // heure), une fois, à une époque où elle se lit bien.
                        (None, Some(_)) => {
                            let mut proposee = proposee;
                            if !proposee && (ts - depuis) as f64 >= r.stable_s && lisible {
                                proposee = true;
                                if let Some(m) = reperes.get(base) {
                                    let d = Geodetic::from_ecef(m).from_enu(&saut_m);
                                    evenements.push(EvenementBase::NouvellePosition {
                                        t,
                                        base,
                                        saut_m,
                                        repere: [m[0] + d[0], m[1] + d[1], m[2] + d[2]],
                                    });
                                }
                            }
                            Etat::Ecartee {
                                depuis,
                                saut_m,
                                proposee,
                                references,
                                perdu,
                            }
                        }
                        // Suivi perdu : on ne sait plus où elle est. Elle reste de côté, sans
                        // position proposée ; des liaisons qui se relisent ne disent pas qu'elle
                        // est revenue (à 1 Hz, le cœur refixe celles d'une base restée déplacée).
                        (None, None) => {
                            if !perdu {
                                evenements.push(EvenementBase::SuiviPerdu { t, base });
                            }
                            Etat::Ecartee {
                                depuis,
                                saut_m,
                                proposee,
                                references,
                                perdu: true,
                            }
                        }
                    }
                }
                Etat::Calme { depuis } => match saut {
                    Some(s) => Etat::Suspecte {
                        t0: ts,
                        saut_m: s,
                        retour: false,
                        avant: Box::new(Etat::Calme { depuis }),
                    },
                    None if (ts - depuis) as f64 >= r.calme_s && vues.len() >= r.liaisons_min => {
                        evenements.push(EvenementBase::Reintegree { t, base });
                        Etat::Normale
                    }
                    None => Etat::Calme { depuis },
                },
                Etat::Suspecte {
                    t0,
                    saut_m,
                    retour,
                    avant,
                } => {
                    if ((ts - t0) as f64) < r.maintien_s {
                        Etat::Suspecte {
                            t0,
                            saut_m,
                            retour,
                            avant,
                        }
                    } else {
                        match self.confirmer(base, t0, ts, reperes) {
                            Confirmation::Attendre
                                if ((ts - t0) as f64) < r.maintien_s + r.attente_max_s =>
                            {
                                Etat::Suspecte {
                                    t0,
                                    saut_m,
                                    retour,
                                    avant,
                                }
                            }
                            Confirmation::Oui(m) if !retour => {
                                evenements.push(EvenementBase::Ecartee { t, base, saut_m: m });
                                Etat::Ecartee {
                                    depuis: t0,
                                    saut_m: m,
                                    proposee: false,
                                    references: self.references(base, t0),
                                    perdu: false,
                                }
                            }
                            Confirmation::Oui(_) => {
                                evenements.push(EvenementBase::Revenue { t, base });
                                Etat::Calme { depuis: ts }
                            }
                            Confirmation::Non | Confirmation::Attendre => *avant,
                        }
                    }
                }
            };
            self.etats[base] = nouvel;
        }
        evenements
    }

    /// Niveau de chaque liaison de `base` avant le saut de `t0`, sur le segment du saut.
    fn references(&self, base: usize, t0: i64) -> Vec<(usize, u64, V3, f64)> {
        let w = self.reglages.maintien_s.round() as i64;
        let mut out = Vec::new();
        for (lien, s) in &self.liens {
            let signe = if s.b == base {
                1.0
            } else if s.a == base {
                -1.0
            } else {
                continue;
            };
            let Some(seg) = s.histoire.iter().find(|x| x.0 == t0).map(|x| x.1) else {
                continue;
            };
            if let Some(avant) = self.niveau_moyen(*lien, t0 - w, t0, seg) {
                out.push((*lien, seg, avant, signe));
            }
        }
        out
    }

    /// Niveau actuel d'une base mise de côté, lu sur ses liaisons suivies sans coupure depuis le
    /// saut (au moins [`ReglagesBases::liaisons_min`] : leur niveau n'est pas reparti de zéro,
    /// et elles ont été lues il y a moins de [`ReglagesBases::trou_max_s`]). `None` : suivi
    /// perdu. Il ne sert qu'à savoir si le suivi tient : sur une heure, le cumul dérive.
    fn decalage_suivi(&self, references: &[(usize, u64, V3, f64)], ts: i64) -> Option<V3> {
        let mut vus = Vec::new();
        for (lien, seg, avant, signe) in references {
            let Some(&(t, g, niveau)) = self.liens.get(lien).and_then(|s| s.histoire.back()) else {
                continue;
            };
            if g == *seg && ((ts - t) as f64) <= self.reglages.trou_max_s {
                vus.push([
                    signe * (niveau[0] - avant[0]),
                    signe * (niveau[1] - avant[1]),
                    signe * (niveau[2] - avant[2]),
                ]);
            }
        }
        if vus.len() < self.reglages.liaisons_min.max(1) {
            return None;
        }
        Some([
            mediane(vus.iter().map(|v| v[0]).collect()),
            mediane(vus.iter().map(|v| v[1]).collect()),
            mediane(vus.iter().map(|v| v[2]).collect()),
        ])
    }

    /// Confirmation d'un saut de `base` à `t0`, à l'instant `ts` : marche commune sur ses
    /// liaisons, et ajustement du réseau qui la désigne. Trop peu de liaisons lisibles (défixées
    /// depuis le saut) : attendre.
    fn confirmer(&self, base: usize, t0: i64, ts: i64, reperes: &[V3]) -> Confirmation {
        let r = self.reglages;
        let mut siennes = Vec::new();
        let mut toutes = Vec::new();
        for (lien, s) in &self.liens {
            let Some(m) = self.marche(*lien, t0, ts) else {
                continue;
            };
            // ENU à `b` vers ECEF, pour l'ajustement.
            if let Some(rb) = reperes.get(s.b) {
                let l = Geodetic::from_ecef(rb).from_enu(&m);
                toutes.push(network::Link {
                    from: s.a,
                    to: s.b,
                    l,
                    sigma: 0.02,
                });
            }
            if s.b == base {
                siennes.push(m);
            } else if s.a == base {
                siennes.push([-m[0], -m[1], -m[2]]);
            }
        }
        if siennes.len() < r.liaisons_min.max(1) {
            return Confirmation::Attendre;
        }
        let Some(m) = commune(&siennes, r.liaisons_min, self.maintien_m(), r.travers) else {
            return Confirmation::Non;
        };
        let res = network::adjust(reperes.len(), &toutes, &NetworkConfig::default());
        let designee = res
            .stations
            .iter()
            .enumerate()
            .max_by(|x, y| norme(&x.1.u).total_cmp(&norme(&y.1.u)))
            .map(|(i, _)| i);
        let poids = res.stations.get(base).map_or(1.0, |s| s.prior_weight);
        if designee == Some(base) && poids < 0.5 {
            Confirmation::Oui(m)
        } else {
            Confirmation::Non
        }
    }

    /// La nouvelle position de `base` a été appliquée au cœur (ses liaisons repartent de zéro) :
    /// elle reste hors service jusqu'au calme.
    pub fn position_appliquee(&mut self, base: usize, t: Epoch) {
        if let Some(e) = self.etats.get_mut(base) {
            *e = Etat::Calme { depuis: cle(t) };
        }
        self.liens.retain(|_, s| s.a != base && s.b != base);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// Quatre bases : 0 au centre, reliée à 1, 2, 3 ; et 1–2, 2–3, 3–1.
    fn liens() -> Vec<(usize, usize, usize)> {
        vec![
            (0, 0, 1),
            (1, 0, 2),
            (2, 0, 3),
            (3, 1, 2),
            (4, 2, 3),
            (5, 1, 3),
        ]
    }

    fn reperes() -> Vec<V3> {
        let g = |lat: f64, lon: f64| {
            Geodetic {
                lat: lat.to_radians(),
                lon: lon.to_radians(),
                h: 50.0,
            }
            .to_ecef()
        };
        vec![g(43.4, 4.6), g(43.7, 4.6), g(43.2, 4.3), g(43.2, 4.9)]
    }

    /// Variations d'une époque : la base `bouge` saute de `saut` (est, nord, haut) à cette
    /// époque, bruit de ±`bruit` alterné.
    fn epoque(k: i64, bouge: Option<(usize, V3)>, bruit: f64) -> Vec<Variation> {
        liens()
            .into_iter()
            .map(|(lien, a, b)| {
                let mut d = [
                    bruit
                        * if (k + lien as i64) % 2 == 0 {
                            1.0
                        } else {
                            -1.0
                        },
                    0.0,
                    0.0,
                ];
                if let Some((s, v)) = bouge {
                    for c in 0..3 {
                        if b == s {
                            d[c] += v[c];
                        } else if a == s {
                            d[c] -= v[c];
                        }
                    }
                }
                Variation {
                    lien,
                    a,
                    b,
                    d_m: Some(d),
                }
            })
            .collect()
    }

    fn rejouer(
        s: &mut SurveillanceBases,
        de: i64,
        a: i64,
        sauts: &[(i64, usize, V3)],
    ) -> Vec<(i64, EvenementBase)> {
        let mut ev = Vec::new();
        for k in de..a {
            let bouge = sauts.iter().find(|x| x.0 == k).map(|x| (x.1, x.2));
            for e in s.avancer(
                Epoch::new(k * 30, 0.0),
                &epoque(k, bouge, 0.004),
                &reperes(),
            ) {
                ev.push((k * 30, e));
            }
        }
        ev
    }

    #[test]
    fn une_base_qui_monte_de_vingt_centimetres_est_mise_de_cote_puis_reintegree() {
        let mut s = SurveillanceBases::new(4, ReglagesBases::default());
        // Monte de 20 cm à l'époque 100, redescend à l'époque 220.
        let ev = rejouer(
            &mut s,
            0,
            400,
            &[(100, 0, [0.0, 0.0, 0.20]), (220, 0, [0.0, 0.0, -0.20])],
        );
        let t: Vec<(i64, &str, usize)> = ev
            .iter()
            .map(|(t, e)| match e {
                EvenementBase::Ecartee { base, .. } => (*t, "écartée", *base),
                EvenementBase::Revenue { base, .. } => (*t, "revenue", *base),
                EvenementBase::Reintegree { base, .. } => (*t, "réintégrée", *base),
                EvenementBase::NouvellePosition { base, .. } => (*t, "nouvelle", *base),
                EvenementBase::SuiviPerdu { base, .. } => (*t, "perdu", *base),
            })
            .collect();
        // Confirmée 150 s après le saut ; revenue 150 s après le retour ; réintégrée 30 min
        // après.
        assert_eq!(
            t,
            vec![
                (3150, "écartée", 0),
                (6750, "revenue", 0),
                (6750 + 1800, "réintégrée", 0)
            ]
        );
        let EvenementBase::Ecartee { saut_m, .. } = &ev[0].1 else {
            panic!()
        };
        assert!(
            (saut_m[2] - 0.20).abs() < 0.01 && saut_m[0].abs() < 0.01,
            "{saut_m:?}"
        );
        assert!(!s.ecartee(0) && !s.ecartee(1));
    }

    #[test]
    fn un_deplacement_a_plat_est_vu_et_la_nouvelle_position_est_proposee() {
        let mut s = SurveillanceBases::new(4, ReglagesBases::default());
        let ev = rejouer(&mut s, 0, 172, &[(50, 2, [0.12, -0.05, 0.0])]);
        assert!(
            matches!(
                ev.first(),
                Some((1650, EvenementBase::Ecartee { base: 2, .. }))
            ),
            "{ev:?}"
        );
        assert!(s.ecartee(2) && s.zone_ecartee(&[0, 1, 2]) && !s.zone_ecartee(&[0, 1, 3]));
        // Une heure sans retour : la nouvelle position est proposée, une seule fois.
        let nouvelles: Vec<_> = ev
            .iter()
            .filter_map(|(t, e)| match e {
                EvenementBase::NouvellePosition {
                    base,
                    saut_m,
                    repere,
                    ..
                } => Some((*t, *base, *saut_m, *repere)),
                _ => None,
            })
            .collect();
        assert_eq!(nouvelles.len(), 1, "{ev:?}");
        let (t, base, saut, repere) = nouvelles[0];
        assert_eq!((t, base), (1500 + 3600, 2));
        assert!((saut[0] - 0.12).abs() < 0.01 && (saut[1] + 0.05).abs() < 0.01);
        let d = Geodetic::from_ecef(&reperes()[2]).to_enu(&[
            repere[0] - reperes()[2][0],
            repere[1] - reperes()[2][1],
            repere[2] - reperes()[2][2],
        ]);
        assert!(
            (d[0] - 0.12).abs() < 0.01 && (d[1] + 0.05).abs() < 0.01,
            "{d:?}"
        );
        // Appliquée à 5 130 s : calme, puis réintégrée 30 minutes après.
        s.position_appliquee(2, Epoch::new(5130, 0.0));
        assert!(s.ecartee(2));
        let ev = rejouer(&mut s, 172, 300, &[]);
        assert!(
            matches!(
                ev.as_slice(),
                [(6930, EvenementBase::Reintegree { base: 2, .. })]
            ),
            "{ev:?}"
        );
        assert!(!s.ecartee(2));
    }

    #[test]
    fn le_bruit_et_un_saut_d_une_seule_epoque_ne_mettent_rien_de_cote() {
        let mut s = SurveillanceBases::new(4, ReglagesBases::default());
        // Bruit de ±8 cm sur chaque liaison (signes alternés : pas de direction commune).
        let mut ev = Vec::new();
        for k in 0..200 {
            ev.extend(s.avancer(Epoch::new(k * 30, 0.0), &epoque(k, None, 0.08), &reperes()));
        }
        assert!(ev.is_empty(), "{ev:?}");
        // Un saut de 15 cm sur une époque, annulé à la suivante : la marche ne tient pas.
        let ev = rejouer(
            &mut s,
            200,
            300,
            &[(250, 1, [0.0, 0.0, 0.15]), (251, 1, [0.0, 0.0, -0.15])],
        );
        assert!(ev.is_empty(), "{ev:?}");
        assert!(!s.ecartee(1));
        // Deux liaisons seulement (la troisième ne calcule pas) : rien.
        let mut s = SurveillanceBases::new(4, ReglagesBases::default());
        for k in 0..300 {
            let mut v = epoque(k, (k == 100).then_some((0, [0.0, 0.0, 0.2])), 0.004);
            v[2].d_m = None;
            assert!(s
                .avancer(Epoch::new(k * 30, 0.0), &v, &reperes())
                .is_empty());
        }
    }

    #[test]
    fn des_liaisons_defixees_apres_le_saut_retardent_la_confirmation_sans_l_empecher() {
        let mut s = SurveillanceBases::new(4, ReglagesBases::default());
        let mut ev = Vec::new();
        for k in 0..200 {
            let mut v = epoque(k, (k == 100).then_some((2, [0.15, 0.0, 0.0])), 0.004);
            // Après le saut, les liaisons de la base 2 sont défixées six minutes : absentes.
            if (101..113).contains(&k) {
                v.retain(|x| x.a != 2 && x.b != 2);
            }
            for e in s.avancer(Epoch::new(k * 30, 0.0), &v, &reperes()) {
                ev.push((k * 30, e));
            }
        }
        // Refixées à l'époque 113 (3 390 s) : confirmée à cette époque.
        assert!(
            matches!(
                ev.as_slice(),
                [(3390, EvenementBase::Ecartee { base: 2, .. })]
            ),
            "{ev:?}"
        );
    }

    #[test]
    fn une_remise_a_zero_apres_le_saut_n_efface_pas_ce_qui_a_ete_vu() {
        let mut s = SurveillanceBases::new(4, ReglagesBases::default());
        let mut ev = Vec::new();
        for k in 0..120 {
            let mut v = epoque(k, (k == 100).then_some((2, [0.15, 0.0, 0.0])), 0.004);
            // Deux époques après le saut, deux liaisons de la base 2 repartent de zéro.
            if k == 102 {
                for x in v.iter_mut().filter(|x| x.lien == 3 || x.lien == 4) {
                    x.d_m = None;
                }
            }
            for e in s.avancer(Epoch::new(k * 30, 0.0), &v, &reperes()) {
                ev.push((k * 30, e));
            }
        }
        // Mise de côté quand même ; ses deux liaisons reparties de zéro, son suivi est perdu
        // (signalé une fois), elle reste de côté.
        assert!(
            matches!(
                ev.as_slice(),
                [
                    (3150, EvenementBase::Ecartee { base: 2, .. }),
                    (3180, EvenementBase::SuiviPerdu { base: 2, .. })
                ]
            ),
            "{ev:?}"
        );
    }

    #[test]
    fn suivi_perdu_la_base_reste_de_cote_et_l_alerte_le_dit() {
        let mut s = SurveillanceBases::new(4, ReglagesBases::default());
        let mut ev = Vec::new();
        for k in 0..400 {
            let mut v = epoque(k, (k == 100).then_some((2, [0.15, 0.0, 0.0])), 0.004);
            // Muette de l'époque 103 à 280 (au-delà d'une heure), puis relue : le niveau repart
            // de zéro (suivi perdu).
            if (103..280).contains(&k) {
                v.retain(|x| x.a != 2 && x.b != 2);
            }
            if k == 280 {
                for x in v.iter_mut().filter(|x| x.a == 2 || x.b == 2) {
                    x.d_m = None;
                }
            }
            for e in s.avancer(Epoch::new(k * 30, 0.0), &v, &reperes()) {
                ev.push((k * 30, e));
            }
        }
        let t: Vec<(i64, &str)> = ev
            .iter()
            .map(|(t, e)| match e {
                EvenementBase::Ecartee { .. } => (*t, "écartée"),
                EvenementBase::Revenue { .. } => (*t, "revenue"),
                EvenementBase::Reintegree { .. } => (*t, "réintégrée"),
                EvenementBase::NouvellePosition { .. } => (*t, "nouvelle"),
                EvenementBase::SuiviPerdu { .. } => (*t, "perdu"),
            })
            .collect();
        // Plus lue depuis 3 060 s : suivi perdu au-delà de `trou_max_s` (10 minutes, époque 123),
        // une seule alerte ; relue ensuite, elle reste de côté, sans position proposée.
        assert_eq!(t, vec![(3150, "écartée"), (3690, "perdu")]);
        assert!(s.ecartee(2));
    }

    #[test]
    fn le_suivi_d_une_liaison_enjambe_un_trou_court_pas_un_long() {
        let dirs = [
            (10.0, 70.0),
            (80.0, 40.0),
            (150.0, 25.0),
            (220.0, 55.0),
            (300.0, 15.0),
            (45.0, 30.0),
            (260.0, 35.0),
        ];
        let sats: Vec<Sat> = (1..=7u8)
            .map(|p| Sat::new(crate::sat::Sys::Gps, p))
            .collect();
        let u = |sat: Sat| -> Option<V3> {
            let (az, el) = dirs[usize::from(sat.prn) - 1];
            let (az, el) = (f64::to_radians(az), f64::to_radians(el));
            Some([el.cos() * az.sin(), el.cos() * az.cos(), el.sin()])
        };
        // Phase de chaque satellite pour une base à `d` de sa position déclarée.
        let phases = |d: V3, n: usize| -> Residus {
            sats.iter()
                .take(n)
                .map(|s| {
                    let v = u(*s).unwrap_or([0.0; 3]);
                    (*s, -(v[0] * d[0] + v[1] * d[1] + v[2] * d[2]) + 0.4)
                })
                .collect()
        };
        let mut suivi = SuiviLien::default();
        assert_eq!(
            suivre(&mut suivi, 0, phases([0.0; 3], 7), 600.0, 2, u),
            None
        );
        // Liaison défixée de 30 s à 300 s (rien n'est noté) : à 330 s, la base a monté de 12 cm,
        // la variation se lit depuis 0 s.
        let d = suivre(&mut suivi, 330, phases([0.0, 0.0, 0.12], 7), 600.0, 2, u);
        let d = d.unwrap_or([f64::NAN; 3]);
        assert!((d[2] - 0.12).abs() < 1e-9 && d[0].abs() < 1e-9, "{d:?}");
        // Quatre satellites seulement : variation incalculable, le niveau repartira de zéro.
        assert_eq!(
            suivre(&mut suivi, 360, phases([0.0; 3], 4), 600.0, 2, u),
            None
        );
        // Plus rien pendant plus de `trou_max_s` : pas de variation non plus.
        assert_eq!(
            suivre(&mut suivi, 1000, phases([0.0; 3], 7), 600.0, 2, u),
            None
        );
    }

    #[test]
    fn une_constellation_d_un_seul_satellite_est_laissee_de_cote() {
        let d = [0.085, 0.085, 0.0];
        let dirs = [
            (10.0, 70.0),
            (80.0, 40.0),
            (150.0, 25.0),
            (220.0, 55.0),
            (300.0, 15.0),
            (45.0, 30.0),
        ];
        // Cinq satellites GPS et un Galileo, comme la liaison AGDE–STMR à 1 Hz juste après le
        // déplacement : le Galileo seul est laissé de côté, cinq satellites suffisent.
        let lignes: Vec<(u8, f64, V3)> = dirs
            .iter()
            .enumerate()
            .map(|(i, (az, el))| {
                let (az, el) = (f64::to_radians(*az), f64::to_radians(*el));
                let u = [el.cos() * az.sin(), el.cos() * az.cos(), el.sin()];
                let sys = u8::from(i == 5) * 2;
                (
                    sys,
                    -(u[0] * d[0] + u[1] * d[1] + u[2] * d[2]) + 0.1 * f64::from(sys),
                    u,
                )
            })
            .collect();
        let v = variation(&lignes, 1).unwrap_or([f64::NAN; 3]);
        for c in 0..3 {
            assert!((v[c] - d[c]).abs() < 1e-9, "{v:?}");
        }
        assert_eq!(sans_isoles(lignes.clone()).len(), 5);
        // À 30 s (deux mesures de marge), cinq satellites ne suffisent pas.
        assert_eq!(variation(&lignes, 2), None);
        // Quatre satellites GPS : trop peu à toute cadence.
        assert_eq!(variation(&lignes[2..], 1), None);
    }

    #[test]
    fn a_un_hertz_la_marche_confirmee_est_jugee_a_six_centimetres() {
        // Saut de 12 cm à l'époque 300, dont 4 cm repartent dès l'époque suivante : la marche
        // vaut 8 cm. À 1 Hz, mise de côté 150 s après ; à 30 s, la même marche ne suffit pas.
        let rejouer_a = |pas: i64| {
            let mut s = SurveillanceBases::new(4, ReglagesBases::default());
            let mut ev = Vec::new();
            let n = (300 * 30 + 600) / pas;
            let k_saut = 300 * 30 / pas;
            for k in 0..n {
                let bouge = match k {
                    _ if k == k_saut => Some((0, [0.0, 0.0, 0.12])),
                    _ if k == k_saut + 1 => Some((0, [0.0, 0.0, -0.04])),
                    _ => None,
                };
                for e in s.avancer(
                    Epoch::new(k * pas, 0.0),
                    &epoque(k, bouge, 0.004),
                    &reperes(),
                ) {
                    ev.push((k * pas, e));
                }
            }
            ev
        };
        let ev = rejouer_a(1);
        assert!(
            matches!(
                ev.as_slice(),
                [(9150, EvenementBase::Ecartee { base: 0, .. })]
            ),
            "{ev:?}"
        );
        assert!(rejouer_a(30).is_empty());
    }

    #[test]
    fn la_variation_retrouve_le_deplacement_et_ignore_l_horloge() {
        let d = [0.03, -0.02, 0.20];
        let dirs = [
            (10.0, 70.0),
            (80.0, 40.0),
            (150.0, 25.0),
            (220.0, 55.0),
            (300.0, 15.0),
            (45.0, 30.0),
            (260.0, 35.0),
        ];
        let lignes: Vec<(u8, f64, V3)> = dirs
            .iter()
            .enumerate()
            .map(|(i, (az, el))| {
                let (az, el) = (f64::to_radians(*az), f64::to_radians(*el));
                let u = [el.cos() * az.sin(), el.cos() * az.cos(), el.sin()];
                let sys = (i % 2) as u8;
                (
                    sys,
                    -(u[0] * d[0] + u[1] * d[1] + u[2] * d[2]) + 0.3 * f64::from(sys),
                    u,
                )
            })
            .collect();
        let v = variation(&lignes, 2).unwrap_or([f64::NAN; 3]);
        for c in 0..3 {
            assert!((v[c] - d[c]).abs() < 1e-9, "{v:?}");
        }
        // Cinq satellites, deux constellations : une mesure de moins que d'inconnues plus une.
        assert_eq!(variation(&lignes[..5], 2), None);
        // Un saut de cycle de 19 cm sur un satellite : retiré, le déplacement reste juste.
        let mut sautee = lignes.clone();
        sautee.push((0, 0.19, [0.0, 0.6, 0.8]));
        sautee.push((1, 0.3 - (0.2 * 0.8 - 0.02 * 0.6), [0.0, 0.6, 0.8]));
        let v = variation(&sautee, 2).unwrap_or([f64::NAN; 3]);
        for c in 0..3 {
            assert!((v[c] - d[c]).abs() < 1e-6, "{v:?}");
        }
    }
}

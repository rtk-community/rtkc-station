//! Jeux de paramètres des messages RTCM de transformation (1021, 1023, 1026) pour la France :
//! ITRF2020 → RGF93 v2b (ETRF2000), Lambert-93 et coniques conformes CC42 à CC50, altitudes NGF
//! par une grille de géoïde (RAF20). Le codage binaire est dans `gnss_codec::crs::transfo`.
//!
//! # Helmert (1021)
//!
//! Le 1021 ne porte que 7 paramètres fixes ; ITRF2020 → ETRF2000 (EPSG 10586, voir le module
//! parent) en a 14, dépendant du temps. Les 7 paramètres sont donc évalués à l'époque d'émission
//! et le message est recalculé à chaque envoi. Écart dû à cette approximation pour une position
//! française (essai `derive_temporelle`) : moins de 0,1 mm par jour d'ancienneté du message, soit
//! moins de 3 mm sur un mois et environ 2,5 cm sur un an. Avec un envoi toutes les 30 s, l'écart
//! est inférieur au micromètre. Les vitesses intra-plaques en ETRF2000 (≲ 1 mm/an en France
//! métropolitaine) restent négligées comme dans le module parent : la coordonnée ETRF2000 à
//! l'époque t vaut RGF93 v2b (époque 2019.0) à quelques millimètres près.
//!
//! Quantification du message : 1 mm sur les translations, 0,00002″ sur les rotations (≈ 0,6 mm à
//! la surface), 0,00001 ppm sur l'échelle ; l'écart total au calcul exact reste sous le millimètre
//! en France (essai `helmert_1021_comme_frames`).
//!
//! # Sens des champs : ce qui est confirmé et ce qui ne l'est pas
//!
//! La norme RTCM 10403.3 n'a pas été consultée directement. Les tailles des champs sont recoupées
//! (voir `gnss_codec::crs::transfo`) ; le sens des indicateurs a été recoupé avec des sources
//! ouvertes indépendantes (décodeurs gpsd, rtcm-rs et pyrtcm ; en-têtes de l'API Trimble SSI ;
//! documentation Septentrio du bloc SBF RTCMDatum ; documentation Topcon ; javadoc et code
//! d'openNTRIP, seul générateur ouvert, peu fiable par ailleurs ; extraits de la norme cités par
//! un moteur de recherche) et avec l'article de présentation de R. Jäger et S. Kälber, « The new
//! RTCM 3.1 Transformation Messages » (GEOS 2008), dont le premier auteur était membre du groupe
//! de travail RTCM sur ces messages, ainsi que la fiche à 7 paramètres de Hong Kong
//! (geodetic.gov.hk), diffusée dans un 1021. Rien n'a encore été essayé sur un vrai récepteur.
//!
//! **Confirmé** :
//! - convention des rotations du 1021 ([`ConventionRotation`]) : la norme définit une rotation
//!   positive comme une rotation horaire du repère vue depuis l'origine (une rotation positive
//!   autour de Z donne une longitude plus petite dans le système cible), ce qui est la définition
//!   EPSG de « Coordinate Frame rotation » (méthode 1032). La matrice de rotation de Jäger et
//!   Kälber 2008 (p. 10, éq. 2b) et celle de la fiche de Hong Kong sont aussi celles de cette
//!   convention. D'où le défaut [`ConventionRotation::RotationRepere`] : les rotations
//!   d'EPSG 10586, publiées en convention « vecteur position », sont envoyées avec le signe
//!   opposé. Formule appliquée par le
//!   récepteur, de la source vers la cible (essai `rotation_repere_formule_de_la_norme`) :
//!   `X_T = dX + (1 + dS·10⁻⁶)·[[1, R3, −R2], [−R3, 1, R1], [R2, −R1, 1]]·X_S`. Le réglage
//!   `rotation_convention` permet encore d'essayer l'autre signe sur un récepteur ;
//! - DF150 = 0 « sept paramètres, formule approchée » (Trimble SSI, openNTRIP, Topcon) ;
//! - DF170 = 4 pour LCC2SP, envoyé dans le 1026 (gpsd, openNTRIP ; RTKLIB et pyrtcm pour le
//!   rattachement LCC2SP → 1026) ;
//! - résolutions : DF162 à 0,00001 ppm (gpsd, rtcm-rs, openNTRIP ; pyrtcm isolé ; arrondis de
//!   la fiche de Hong Kong), et les autres champs (rtcm-rs, pyrtcm, gpsd) ;
//! - 1023 : 16 points en grille 4 × 4 (gpsd, pyrtcm), interpolation bilinéaire DF212/213 = 0
//!   (gpsd), résidus **ajoutés** à la position transformée (altitude = h + δh, δh = −N) ;
//!   DF149 = 0 (pas de plaque), DF214-217 = 0 (qualité inconnue ; table gpsd et Septentrio).
//!
//! **Source unique (Jäger et Kälber 2008, membre du groupe RTCM), à confirmer par la norme** :
//! - géométrie de la grille du 1023 (fig. 2.1 p. 7, fig. 2.2 p. 8, texte p. 13) : origine
//!   DF192/193 au **centre** de la grille (le mobile est dans la maille centrale), DF194/195 =
//!   **pas entre deux nœuds voisins** (et non étendue totale, malgré le nom « Grid Area
//!   Extension » ; l'API Trimble l'appelle aussi `getGridAreaLatSpacing`), nœuds 1 à 4 = rangée
//!   nord d'ouest en est, … , 13 à 16 = rangée sud ([`noeud_grille`]). Une autre lecture par le
//!   récepteur se traduirait par une erreur d'altitude de l'ordre de l'écart crête à crête de −N
//!   sur les 16 nœuds ([`Hauteurs1023::ecart_crete_m`]), d'où une grille petite par défaut.
//!
//! **Contradictoire entre sources** :
//! - DF151 (indicateur de hauteur). gpsd, Trimble SSI et Septentrio : 0 hauteur géométrique, 1
//!   hauteur physique du système cible, 2 hauteur physique du système source. Jäger et Kälber
//!   (p. 10-11) : 1 = le Helmert donne directement les hauteurs cibles et la grille n'en corrige
//!   que les résidus ; 2 = les résidus de hauteur de la grille représentent le géoïde, H = h − N.
//!   Pour notre cas (grille du géoïde → NGF), la première lecture désigne 1, la seconde 2. On
//!   envoie 0 sans grille et 1 avec la grille ; le réglage par relais `height_indicator` permet
//!   d'essayer 2. Le signe des résidus est aussi en jeu (des carnets proposent d'inverser le
//!   géoïde) : réglage `geoid_sign_reversed`.
//!
//! **Non tranché** :
//! - DF148 : on met le 1023 sur le premier bit transmis (bit de poids fort), puis 1024, 1025,
//!   1026, 1027. Une copie de la norme numérote « Bit(1) = 1023 » dans l'ordre de transmission,
//!   ce qui va dans notre sens ; openNTRIP fait l'inverse. Aucun décodeur ouvert n'exploite ce
//!   champ ;
//! - origine de la zone de validité (DF152-155) : centre probable (Jäger et Kälber, p. 7, la
//!   définissent par rapport à l'origine dessinée au centre ; openNTRIP aussi), mais Topcon parle
//!   de bornes min et max, ce qui évoque un coin. La zone est construite pour contenir la base
//!   dans les deux lectures ([`Zone::robuste`]).

use super::{params, MAS};
use crate::models::V3;
use gnss_codec::crs::transfo::{
    GridResidual, Helmert1021, Lcc2sp1026, Residuals1023, TransfoError, POINTS_GRILLE,
};
use std::path::Path;

/// Demi-axes de GRS80 (ellipsoïde d'ITRF2020 et de RGF93).
pub const GRS80_A: f64 = 6_378_137.0;
pub const GRS80_B: f64 = 6_356_752.314_140_356;

/// Noms annoncés dans le 1021 (31 caractères au plus).
pub const NOM_ITRF2020: &str = "ITRF2020";
pub const NOM_RGF93: &str = "RGF93 v2b";

/// DF170 : Lambert conique conforme à deux parallèles (confirmé, voir l'en-tête).
pub const DF170_LCC2SP: u8 = 4;

/// DF148 : bits « message utilisé » (ordre non tranché, voir l'en-tête).
pub const DF148_1023: u16 = 1 << 9;
pub const DF148_1026: u16 = 1 << 6;

/// Convention des rotations attendue par le récepteur dans le 1021.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum ConventionRotation {
    /// « Position vector » (IERS, EPSG 9606) : la convention d'EPSG 10586. Réglage d'essai
    /// seulement : ce n'est pas la convention de la norme.
    VecteurPosition,
    /// « Coordinate frame » (EPSG 1032 / 9607) : rotations de signe opposé. Convention définie
    /// par la norme pour DF159-161 (voir l'en-tête), donc la valeur par défaut.
    #[default]
    RotationRepere,
}

impl ConventionRotation {
    /// `position_vector` ou `coordinate_frame`.
    pub fn parse(s: &str) -> Option<Self> {
        match s {
            "position_vector" => Some(Self::VecteurPosition),
            "coordinate_frame" => Some(Self::RotationRepere),
            _ => None,
        }
    }
}

/// Repère des coordonnées de la base, donc des positions que le mobile calcule.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RepereBase {
    /// La base diffuse des coordonnées ITRF2020 (époque de la mesure) : Helmert vers RGF93.
    Itrf2020,
    /// La base diffuse déjà des coordonnées RGF93 v2b : Helmert identité.
    Rgf93,
}

impl From<super::RefFrame> for RepereBase {
    fn from(f: super::RefFrame) -> Self {
        match f {
            super::RefFrame::Itrf2020 => Self::Itrf2020,
            super::RefFrame::Etrf2000 => Self::Rgf93,
        }
    }
}

/// Marge de la zone de validité du 1021 autour de la base (degrés) : origine à base − 2°,
/// étendue 8°, sous le maximum de DF154/155 (uint14 au pas de 2″ : 9,1011°).
pub const MARGE_ZONE_DEG: f64 = 2.0;

/// Zone de validité du 1021 (degrés) : DF152/153 (origine) et DF154/155 (étendue).
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Zone {
    pub lat_origine: f64,
    pub lon_origine: f64,
    pub dlat: f64,
    pub dlon: f64,
}

impl Zone {
    /// Zone qui contient le point quelle que soit la lecture de l'origine par le récepteur :
    /// origine au point − `d`, étendue `4·d`. Le point est dans la zone si l'origine est lue
    /// comme le coin sud-ouest ([φ − d, φ + 3d]), comme le centre d'une zone de ± étendue / 2
    /// ([φ − 3d, φ + d]) ou comme le centre d'une zone de ± étendue ([φ − 5d, φ + 3d]). Origine
    /// ramenée aux bornes des champs.
    pub fn robuste(lat: f64, lon: f64, d: f64) -> Self {
        Zone {
            lat_origine: (lat - d).clamp(-90.0, 90.0),
            lon_origine: (lon - d).clamp(-180.0, 180.0),
            dlat: 4.0 * d,
            dlon: 4.0 * d,
        }
    }
}

/// Paramètres du 1021 pour une base, à l'année décimale `annee`.
pub fn helmert_1021(
    repere: RepereBase,
    annee: f64,
    convention: ConventionRotation,
    system_id: u8,
    zone: Zone,
    avec_grille_hauteurs: bool,
) -> Helmert1021 {
    let (t, r, d) = match repere {
        RepereBase::Itrf2020 => params(annee),
        RepereBase::Rgf93 => ([0.0; 3], [0.0; 3], 0.0),
    };
    let signe = match convention {
        ConventionRotation::VecteurPosition => 1.0,
        ConventionRotation::RotationRepere => -1.0,
    };
    // Radians → secondes d'arc : r / MAS donne des millisecondes d'arc.
    let sec = |x: f64| signe * x / MAS / 1000.0;
    let mut utilises = DF148_1026;
    if avec_grille_hauteurs {
        utilises |= DF148_1023;
    }
    Helmert1021 {
        source_name: match repere {
            RepereBase::Itrf2020 => NOM_ITRF2020,
            RepereBase::Rgf93 => NOM_RGF93,
        }
        .into(),
        target_name: NOM_RGF93.into(),
        system_id,
        utilized_msgs: utilises,
        plate_number: 0,
        computation: 0,
        height_indicator: if avec_grille_hauteurs { 1 } else { 0 },
        validity_lat_deg: zone.lat_origine,
        validity_lon_deg: zone.lon_origine,
        validity_dlat_deg: zone.dlat,
        validity_dlon_deg: zone.dlon,
        dx_m: t[0],
        dy_m: t[1],
        dz_m: t[2],
        r1_arcsec: sec(r[0]),
        r2_arcsec: sec(r[1]),
        r3_arcsec: sec(r[2]),
        ds_ppm: d * 1e6,
        source_a_m: Some(GRS80_A),
        source_b_m: Some(GRS80_B),
        target_a_m: Some(GRS80_A),
        target_b_m: Some(GRS80_B),
        hor_quality: 0,
        ver_quality: 0,
    }
}

/// Applique un 1021 (formule linéarisée, comme le ferait un récepteur) à une position ECEF.
pub fn appliquer_1021(m: &Helmert1021, convention: ConventionRotation, p: &V3) -> V3 {
    let signe = match convention {
        ConventionRotation::VecteurPosition => 1.0,
        ConventionRotation::RotationRepere => -1.0,
    };
    let rad = |s: f64| signe * s * 1000.0 * MAS;
    super::helmert(
        p,
        &[m.dx_m, m.dy_m, m.dz_m],
        &[rad(m.r1_arcsec), rad(m.r2_arcsec), rad(m.r3_arcsec)],
        m.ds_ppm * 1e-6,
    )
}

/// Projections planes légales en France métropolitaine (RGF93, GRS80).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ProjectionFrance {
    /// EPSG 2154.
    Lambert93,
    /// CC42 à CC50 : EPSG 3942 à 3950.
    Cc(u8),
}

impl ProjectionFrance {
    /// `lambert93`, `l93`, `2154`, `cc42`…`cc50`, `3942`…`3950` (casse et tirets ignorés).
    pub fn parse(s: &str) -> Option<Self> {
        let k: String = s
            .chars()
            .filter(|c| c.is_ascii_alphanumeric())
            .collect::<String>()
            .to_ascii_lowercase();
        match k.as_str() {
            "lambert93" | "l93" | "2154" => Some(Self::Lambert93),
            _ => {
                let z: u8 = k
                    .strip_prefix("cc")
                    .or_else(|| k.strip_prefix("39"))?
                    .parse()
                    .ok()?;
                (42..=50).contains(&z).then_some(Self::Cc(z))
            }
        }
    }

    pub fn epsg(self) -> u16 {
        match self {
            Self::Lambert93 => 2154,
            Self::Cc(z) => 3900 + z as u16,
        }
    }

    /// (φ origine, λ origine, φ1, φ2, E0, N0), valeurs EPSG (vérifiées sur PROJ 9.8.1).
    fn definition(self) -> (f64, f64, f64, f64, f64, f64) {
        match self {
            Self::Lambert93 => (46.5, 3.0, 49.0, 44.0, 700_000.0, 6_600_000.0),
            Self::Cc(z) => {
                let z = z as f64;
                (
                    z,
                    3.0,
                    z - 0.75,
                    z + 0.75,
                    1_700_000.0,
                    (z - 41.0) * 1_000_000.0 + 200_000.0,
                )
            }
        }
    }

    /// Paramètres du 1026.
    pub fn lcc_1026(self, system_id: u8) -> Lcc2sp1026 {
        let (lat0, lon0, lat1, lat2, e0, n0) = self.definition();
        Lcc2sp1026 {
            system_id,
            projection_type: DF170_LCC2SP,
            lat_false_origin_deg: lat0,
            lon_false_origin_deg: lon0,
            lat_sp1_deg: lat1,
            lat_sp2_deg: lat2,
            easting_false_origin_m: e0,
            northing_false_origin_m: n0,
        }
    }
}

/// Lambert conique conforme sécante (EPSG 9802, IOGP 373-7-2 § 3.2.1.1) sur GRS80.
#[derive(Debug, Clone, Copy)]
pub struct Lcc {
    e: f64,
    n: f64,
    af: f64,
    rf: f64,
    lon0: f64,
    e0: f64,
    n0: f64,
}

impl Lcc {
    fn t(e: f64, phi: f64) -> f64 {
        let s = e * phi.sin();
        (std::f64::consts::FRAC_PI_4 - phi / 2.0).tan() / ((1.0 - s) / (1.0 + s)).powf(e / 2.0)
    }

    fn m(e: f64, phi: f64) -> f64 {
        phi.cos() / (1.0 - (e * phi.sin()).powi(2)).sqrt()
    }

    /// Depuis les paramètres d'un 1026 (degrés et mètres).
    pub fn from_1026(p: &Lcc2sp1026) -> Self {
        let e = (1.0 - (GRS80_B / GRS80_A).powi(2)).sqrt();
        let (p0, p1, p2) = (
            p.lat_false_origin_deg.to_radians(),
            p.lat_sp1_deg.to_radians(),
            p.lat_sp2_deg.to_radians(),
        );
        let (m1, m2) = (Self::m(e, p1), Self::m(e, p2));
        let (t0, t1, t2) = (Self::t(e, p0), Self::t(e, p1), Self::t(e, p2));
        let n = (m1.ln() - m2.ln()) / (t1.ln() - t2.ln());
        let f = m1 / (n * t1.powf(n));
        let af = GRS80_A * f;
        Lcc {
            e,
            n,
            af,
            rf: af * t0.powf(n),
            lon0: p.lon_false_origin_deg.to_radians(),
            e0: p.easting_false_origin_m,
            n0: p.northing_false_origin_m,
        }
    }

    /// Latitude et longitude (degrés) → (E, N) en mètres.
    pub fn forward(&self, lat: f64, lon: f64) -> (f64, f64) {
        let r = self.af * Self::t(self.e, lat.to_radians()).powf(self.n);
        let th = self.n * (lon.to_radians() - self.lon0);
        (self.e0 + r * th.sin(), self.n0 + self.rf - r * th.cos())
    }

    /// (E, N) → latitude et longitude (degrés).
    pub fn inverse(&self, e: f64, n: f64) -> (f64, f64) {
        let (de, dn) = (e - self.e0, self.rf - (n - self.n0));
        let r = self.n.signum() * de.hypot(dn);
        let t = (r / self.af).powf(1.0 / self.n);
        let th = (self.n.signum() * de).atan2(self.n.signum() * dn);
        let mut phi = std::f64::consts::FRAC_PI_2 - 2.0 * t.atan();
        for _ in 0..20 {
            let s = self.e * phi.sin();
            let next = std::f64::consts::FRAC_PI_2
                - 2.0 * (t * ((1.0 - s) / (1.0 + s)).powf(self.e / 2.0)).atan();
            let fini = (next - phi).abs() < 1e-14;
            phi = next;
            if fini {
                break;
            }
        }
        (phi.to_degrees(), (th / self.n + self.lon0).to_degrees())
    }
}

/// Grille de géoïde : ondulation N (m) telle que altitude = h − N.
pub trait GrilleGeoide: Send + Sync {
    /// N interpolé au point (degrés) ; `None` hors de la grille.
    fn ondulation(&self, lat: f64, lon: f64) -> Option<f64>;
}

/// Grille régulière en latitude et longitude, interpolation bilinéaire (comme PROJ
/// `vgridshift`). Rangées du nord vers le sud, comme le format MGRD du dépôt.
#[derive(Debug, Clone)]
pub struct GrilleReguliere {
    lon0: f64,
    lat0: f64,
    dlon: f64,
    dlat: f64,
    cols: usize,
    rows: usize,
    vals: Vec<f64>,
}

impl GrilleReguliere {
    /// `lat_nord`, `lon_ouest` : nœud nord-ouest ; pas positifs ; valeurs rangée par rangée
    /// depuis le nord, d'ouest en est.
    pub fn new(
        lat_nord: f64,
        lon_ouest: f64,
        dlat: f64,
        dlon: f64,
        cols: usize,
        rows: usize,
        vals: Vec<f64>,
    ) -> Result<Self, String> {
        let pas_ok = dlat.is_finite() && dlon.is_finite() && dlat > 0.0 && dlon > 0.0;
        let origine_ok = lat_nord.is_finite() && lon_ouest.is_finite();
        if !pas_ok || !origine_ok || cols < 2 || rows < 2 || vals.len() != cols * rows {
            return Err("grille : dimensions ou pas incohérents".into());
        }
        if vals.iter().any(|v| !v.is_finite()) {
            return Err("grille : valeur non finie".into());
        }
        Ok(Self {
            lon0: lon_ouest,
            lat0: lat_nord,
            dlon,
            dlat,
            cols,
            rows,
            vals,
        })
    }

    /// Format MGRD du dépôt (`crates/releve/src/geoide.rs`, `scripts/grilles-ign.py`), dans lequel
    /// RAF20 et RAC23 de l'IGN ont été convertis. Petit-boutiste : `MGRD`, u16 version 1, u16 0,
    /// f64 longitude et latitude du nœud nord-ouest, f64 pas en longitude et en latitude, u32
    /// colonnes, u32 rangées, puis les N en f32 rangée par rangée depuis le nord.
    pub fn parse_mgrd(b: &[u8]) -> Result<Self, String> {
        let f64_at = |o: usize| -> Result<f64, String> {
            let s: [u8; 8] = b
                .get(o..o + 8)
                .and_then(|s| s.try_into().ok())
                .ok_or("grille MGRD tronquée")?;
            Ok(f64::from_le_bytes(s))
        };
        let u32_at = |o: usize| -> Result<usize, String> {
            let s: [u8; 4] = b
                .get(o..o + 4)
                .and_then(|s| s.try_into().ok())
                .ok_or("grille MGRD tronquée")?;
            Ok(u32::from_le_bytes(s) as usize)
        };
        if b.get(..6) != Some(b"MGRD\x01\x00".as_slice()) {
            return Err("grille : en-tête MGRD version 1 attendu".into());
        }
        let (cols, rows) = (u32_at(40)?, u32_at(44)?);
        let n = cols
            .checked_mul(rows)
            .and_then(|n| n.checked_mul(4))
            .ok_or("grille MGRD : taille incohérente")?;
        if b.len() != 48 + n {
            return Err("grille MGRD : taille incohérente".into());
        }
        let vals = b[48..]
            .as_chunks::<4>()
            .0
            .iter()
            .map(|c| f32::from_le_bytes(*c) as f64)
            .collect();
        Self::new(
            f64_at(16)?,
            f64_at(8)?,
            f64_at(32)?,
            f64_at(24)?,
            cols,
            rows,
            vals,
        )
    }

    /// Texte générique : une ligne `latitude longitude N` par nœud (degrés, mètres), séparateurs
    /// blancs ou virgules, lignes vides et `#` ignorées. Les nœuds doivent former une grille
    /// régulière complète, dans n'importe quel ordre.
    pub fn parse_texte(s: &str) -> Result<Self, String> {
        let mut pts: Vec<(f64, f64, f64)> = Vec::new();
        for (i, l) in s.lines().enumerate() {
            let l = l.trim();
            if l.is_empty() || l.starts_with('#') {
                continue;
            }
            let v: Vec<f64> = l
                .split(|c: char| c.is_whitespace() || c == ',')
                .filter(|x| !x.is_empty())
                .map(|x| x.parse::<f64>())
                .collect::<Result<_, _>>()
                .map_err(|_| format!("grille texte, ligne {} : nombre illisible", i + 1))?;
            let [lat, lon, n] = v[..] else {
                return Err(format!(
                    "grille texte, ligne {} : trois valeurs attendues",
                    i + 1
                ));
            };
            pts.push((lat, lon, n));
        }
        let distincts = |sel: fn(&(f64, f64, f64)) -> f64| {
            let mut v: Vec<f64> = pts.iter().map(sel).collect();
            v.sort_by(f64::total_cmp);
            v.dedup_by(|a, b| (*a - *b).abs() < 1e-9);
            v
        };
        let (lats, lons) = (distincts(|p| p.0), distincts(|p| p.1));
        let (rows, cols) = (lats.len(), lons.len());
        if rows < 2 || cols < 2 || pts.len() != rows * cols {
            return Err("grille texte : nœuds ne formant pas une grille complète".into());
        }
        let (dlat, dlon) = (lats[1] - lats[0], lons[1] - lons[0]);
        let reg = |v: &[f64], d: f64| {
            v.windows(2)
                .all(|w| ((w[1] - w[0]) - d).abs() < 1e-7 * d.max(1.0))
        };
        if !reg(&lats, dlat) || !reg(&lons, dlon) {
            return Err("grille texte : pas irrégulier".into());
        }
        let mut vals = vec![f64::NAN; rows * cols];
        let (lat_nord, lon_ouest) = (lats[rows - 1], lons[0]);
        for (lat, lon, n) in pts {
            let r = ((lat_nord - lat) / dlat).round() as usize;
            let c = ((lon - lon_ouest) / dlon).round() as usize;
            let k = r * cols + c;
            if !vals[k].is_nan() {
                return Err("grille texte : nœud en double".into());
            }
            vals[k] = n;
        }
        Self::new(lat_nord, lon_ouest, dlat, dlon, cols, rows, vals)
    }

    /// Lit un fichier MGRD (`.bin`) ou texte (autre extension).
    pub fn charger(chemin: &Path) -> Result<Self, String> {
        let b = std::fs::read(chemin).map_err(|e| format!("{} : {e}", chemin.display()))?;
        if b.starts_with(b"MGRD") {
            Self::parse_mgrd(&b)
        } else {
            let s = String::from_utf8(b).map_err(|_| "grille texte : UTF-8 invalide")?;
            Self::parse_texte(&s)
        }
    }
}

impl GrilleGeoide for GrilleReguliere {
    fn ondulation(&self, lat: f64, lon: f64) -> Option<f64> {
        let x = (lon - self.lon0) / self.dlon;
        let y = (self.lat0 - lat) / self.dlat;
        let (xmax, ymax) = ((self.cols - 1) as f64, (self.rows - 1) as f64);
        const EPS: f64 = 1e-9;
        if !(x > -EPS && y > -EPS && x < xmax + EPS && y < ymax + EPS) {
            return None;
        }
        let (x, y) = (x.clamp(0.0, xmax), y.clamp(0.0, ymax));
        let (i, j) = (
            (x.floor() as usize).min(self.cols - 2),
            (y.floor() as usize).min(self.rows - 2),
        );
        let (fx, fy) = (x - i as f64, y - j as f64);
        let v = |c: usize, r: usize| self.vals.get(r * self.cols + c).copied();
        let haut = v(i, j)? * (1.0 - fx) + v(i + 1, j)? * fx;
        let bas = v(i, j + 1)? * (1.0 - fx) + v(i + 1, j + 1)? * fx;
        Some(haut * (1.0 - fy) + bas * fy)
    }
}

/// Position (latitude, longitude) du nœud `i` (0 à 15) d'une grille 1023, d'après Jäger et
/// Kälber 2008 (voir l'en-tête) : origine (DF192/193) au centre de la grille, `pas` (DF194/195)
/// entre deux nœuds voisins, nœuds rangée par rangée du nord vers le sud, d'ouest en est dans
/// chaque rangée.
pub fn noeud_grille(origine: (f64, f64), pas: (f64, f64), i: usize) -> (f64, f64) {
    let (rangee, colonne) = ((i / 4) as f64, (i % 4) as f64);
    (
        origine.0 + (1.5 - rangee) * pas.0,
        origine.1 + (colonne - 1.5) * pas.1,
    )
}

/// Erreur de construction du 1023.
#[derive(Debug, Clone, PartialEq, thiserror::Error)]
pub enum ErreurGrille {
    #[error("le nœud ({0:.4}, {1:.4}) est hors de la grille du géoïde")]
    HorsGrille(f64, f64),
    #[error("variation du géoïde trop forte pour l'étendue choisie : réduisez-la")]
    TropDeRelief,
    #[error(transparent)]
    Champ(#[from] TransfoError),
}

/// Largeur totale par défaut de la grille du 1023, soit 3 pas entre nœuds (degrés, environ
/// 2,2 km × 1,5 km en France ; pas de 24″). Tant que la géométrie de la grille n'est pas
/// confirmée par la norme et sur un récepteur, la grille est gardée petite
/// pour borner l'erreur d'une autre lecture ([`Hauteurs1023::ecart_crete_m`]). Mesuré sur RAF20
/// (essai `raf20_ecart_crete`) : 1,4 à 1,8 cm dans les plaines (Paris, Lille, Nantes, Toulouse),
/// 2 à 6 cm dans la plupart des régions, jusqu'à 25 cm là où le géoïde varie vite (Alpes,
/// Pyrénées, Massif central, Côte d'Azur). À 0,1° (ancien défaut), ces écarts sont cinq fois
/// plus grands et la grille est refusée (« relief trop fort ») dans ces régions. Valeur à
/// relever une fois la géométrie vérifiée sur un point connu.
pub const ETENDUE_GRILLE_DEFAUT_DEG: f64 = 0.02;

/// 1023 construit par [`residus_1023`].
#[derive(Debug, Clone, PartialEq)]
pub struct Hauteurs1023 {
    pub message: Residuals1023,
    /// Écart crête à crête de −N sur les 16 nœuds (m). Si le récepteur lit la géométrie de la
    /// grille autrement que nous (origine, étendue ou pas, ordre des points : non tranché, voir
    /// l'en-tête), il interpole entre ces mêmes 16 valeurs placées ailleurs : son erreur
    /// d'altitude près de la base reste de l'ordre de cet écart.
    pub ecart_crete_m: f64,
}

/// 1023 « altitudes » autour d'un point : les 16 nœuds portent δh = −N (altitude = h + δh),
/// sans décalage horizontal. La moyenne est arrondie au centimètre (DF198) et chaque résidu
/// rattrape cet arrondi au millimètre (DF201, ±0,255 m) : sur le fil, moyenne + résidu = −N au
/// millimètre près. `etendue` : largeur totale (degrés) en latitude et en longitude ; le message
/// porte le centre et le pas `etendue / 3` ([`noeud_grille`]).
pub fn residus_1023(
    grille: &dyn GrilleGeoide,
    centre: (f64, f64),
    etendue: (f64, f64),
    system_id: u8,
    mjd: u16,
) -> Result<Hauteurs1023, ErreurGrille> {
    // DF192-195 au pas de 0,5″ : origine et pas sont arrondis avant de placer les nœuds, pour
    // que le récepteur et ce calcul voient les mêmes positions.
    let demi_sec = |x: f64| (x * 7200.0).round() / 7200.0;
    let origine = (demi_sec(centre.0), demi_sec(centre.1));
    let pas = (demi_sec(etendue.0 / 3.0), demi_sec(etendue.1 / 3.0));
    let mut moins_n = [0.0; POINTS_GRILLE];
    for (i, v) in moins_n.iter_mut().enumerate() {
        let (lat, lon) = noeud_grille(origine, pas, i);
        *v = -grille
            .ondulation(lat, lon)
            .ok_or(ErreurGrille::HorsGrille(lat, lon))?;
    }
    let (min, max) = moins_n
        .iter()
        .fold((f64::INFINITY, f64::NEG_INFINITY), |(a, b), &v| {
            (a.min(v), b.max(v))
        });
    let moyenne = moins_n.iter().sum::<f64>() / POINTS_GRILLE as f64;
    let moyenne = (moyenne * 100.0).round() / 100.0;
    let mut points = [GridResidual::default(); POINTS_GRILLE];
    for (p, v) in points.iter_mut().zip(moins_n) {
        let r = ((v - moyenne) * 1000.0).round() / 1000.0;
        if r.abs() > 0.255 {
            return Err(ErreurGrille::TropDeRelief);
        }
        p.dh_m = r;
    }
    let m = Residuals1023 {
        system_id,
        horizontal_shift: false,
        vertical_shift: true,
        origin_lat_deg: origine.0,
        origin_lon_deg: origine.1,
        spacing_lat_deg: pas.0,
        spacing_lon_deg: pas.1,
        mean_dlat_arcsec: 0.0,
        mean_dlon_arcsec: 0.0,
        mean_dh_m: moyenne,
        points,
        hor_interp: 0,
        ver_interp: 0,
        hor_quality: 0,
        ver_quality: 0,
        mjd,
    };
    // Vérifie les étendues des champs dès maintenant (erreur claire plutôt qu'à l'émission).
    gnss_codec::crs::transfo::encode_1023(&m)?;
    Ok(Hauteurs1023 {
        message: m,
        ecart_crete_m: max - min,
    })
}

/// δh interpolé bilinéairement dans un 1023 décodé (ce que ferait un récepteur, sous les
/// hypothèses de géométrie de [`noeud_grille`]) ; `None` hors de la grille.
pub fn dh_interpole(m: &Residuals1023, lat: f64, lon: f64) -> Option<f64> {
    // y : rangées comptées depuis le nord ; x : colonnes depuis l'ouest.
    let y = (m.origin_lat_deg - lat) / m.spacing_lat_deg + 1.5;
    let x = (lon - m.origin_lon_deg) / m.spacing_lon_deg + 1.5;
    if !(-1e-9..=3.0 + 1e-9).contains(&x) || !(-1e-9..=3.0 + 1e-9).contains(&y) {
        return None;
    }
    let (x, y) = (x.clamp(0.0, 3.0), y.clamp(0.0, 3.0));
    let (i, j) = ((x.floor() as usize).min(2), (y.floor() as usize).min(2));
    let (fx, fy) = (x - i as f64, y - j as f64);
    let v = |c: usize, r: usize| m.mean_dh_m + m.points[r * 4 + c].dh_m;
    let nord = v(i, j) * (1.0 - fx) + v(i + 1, j) * fx;
    let sud = v(i, j + 1) * (1.0 - fx) + v(i + 1, j + 1) * fx;
    Some(nord * (1.0 - fy) + sud * fy)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::frames::itrf2020_to_etrf2000;
    use gnss_codec::crs::transfo::{
        decode_1021, decode_1023, decode_1026, encode_1021, encode_1026,
    };
    use gnss_codec::geo::{llh_to_ecef, Llh};

    fn ecef(lat: f64, lon: f64, h: f64) -> V3 {
        let p = llh_to_ecef(Llh { lat, lon, h });
        [p.x, p.y, p.z]
    }

    fn dist(a: &V3, b: &V3) -> f64 {
        ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)).sqrt()
    }

    /// Points français : Brest, Strasbourg, Perpignan, Lille, Nice.
    const VILLES: [(f64, f64); 5] = [
        (48.39, -4.49),
        (48.57, 7.75),
        (42.70, 2.90),
        (50.63, 3.06),
        (43.70, 7.27),
    ];

    /// Le 1021 tel qu'il part sur le fil (encodé puis décodé), appliqué comme un récepteur,
    /// redonne la transformation de `frames.rs` (EPSG 10586, elle-même vérifiée contre PROJ) à
    /// moins d'un millimètre, à l'époque d'évaluation. Cohérence interne : ne valide pas la
    /// convention de signe de la norme (voir l'en-tête).
    #[test]
    fn helmert_1021_comme_frames() {
        for conv in [
            ConventionRotation::VecteurPosition,
            ConventionRotation::RotationRepere,
        ] {
            for annee in [2019.0, 2026.86, 2030.0] {
                let m = helmert_1021(
                    RepereBase::Itrf2020,
                    annee,
                    conv,
                    1,
                    Zone::robuste(46.5, 2.5, MARGE_ZONE_DEG),
                    false,
                );
                let sur_fil = decode_1021(&encode_1021(&m).unwrap()).unwrap();
                for (lat, lon) in VILLES {
                    let p = ecef(lat, lon, 150.0);
                    let exact = itrf2020_to_etrf2000(&p, annee);
                    let d = dist(&appliquer_1021(&sur_fil, conv, &p), &exact);
                    assert!(d < 1e-3, "{annee} {lat} {lon} : {d} m");
                    // Sans quantification : identique au calcul de frames.rs.
                    assert!(dist(&appliquer_1021(&m, conv, &p), &exact) < 1e-8);
                }
            }
        }
    }

    /// Le 1021 émis par défaut, appliqué avec la formule « Coordinate Frame » de la norme
    /// (écrite ici à la main, sans passer par `frames.rs`), redonne EPSG 10586 de `frames.rs`.
    #[test]
    fn rotation_repere_formule_de_la_norme() {
        assert_eq!(
            ConventionRotation::default(),
            ConventionRotation::RotationRepere
        );
        let sec = std::f64::consts::PI / 180.0 / 3600.0;
        for annee in [2019.0, 2026.86, 2030.0] {
            let m = helmert_1021(
                RepereBase::Itrf2020,
                annee,
                ConventionRotation::default(),
                1,
                Zone::robuste(46.5, 2.5, MARGE_ZONE_DEG),
                false,
            );
            let m = decode_1021(&encode_1021(&m).unwrap()).unwrap();
            let (r1, r2, r3) = (m.r1_arcsec * sec, m.r2_arcsec * sec, m.r3_arcsec * sec);
            let rot = [[1.0, r3, -r2], [-r3, 1.0, r1], [r2, -r1, 1.0]];
            let k = 1.0 + m.ds_ppm * 1e-6;
            let t = [m.dx_m, m.dy_m, m.dz_m];
            for (lat, lon) in VILLES {
                let p = ecef(lat, lon, 150.0);
                let mut cible = [0.0; 3];
                for (i, c) in cible.iter_mut().enumerate() {
                    *c = t[i] + k * (0..3).map(|j| rot[i][j] * p[j]).sum::<f64>();
                }
                let exact = itrf2020_to_etrf2000(&p, annee);
                let d = dist(&cible, &exact);
                assert!(d < 1e-3, "{annee} {lat} {lon} : {d} m");
                // L'autre convention s'écarte nettement (≈ 1 m en 2026) : le signe compte.
                if annee > 2020.0 {
                    let faux = appliquer_1021(&m, ConventionRotation::VecteurPosition, &p);
                    assert!(dist(&faux, &exact) > 0.3, "{annee} {lat} {lon}");
                }
            }
        }
    }

    /// La zone de validité contient la base quelle que soit la lecture de l'origine (coin
    /// sud-ouest, centre ± étendue / 2, centre ± étendue), et tient dans DF154/155.
    #[test]
    fn zone_de_validite_robuste() {
        for (lat, lon) in VILLES {
            let z = Zone::robuste(lat, lon, MARGE_ZONE_DEG);
            let m = helmert_1021(
                RepereBase::Rgf93,
                2026.9,
                ConventionRotation::default(),
                0,
                z,
                false,
            );
            let fil = decode_1021(&encode_1021(&m).unwrap()).unwrap();
            let (o, e) = (
                (fil.validity_lat_deg, fil.validity_lon_deg),
                (fil.validity_dlat_deg, fil.validity_dlon_deg),
            );
            assert!((e.0 - 8.0).abs() < 1e-9 && (e.1 - 8.0).abs() < 1e-9);
            let lectures = [
                ((o.0, o.0 + e.0), (o.1, o.1 + e.1)),
                (
                    (o.0 - e.0 / 2.0, o.0 + e.0 / 2.0),
                    (o.1 - e.1 / 2.0, o.1 + e.1 / 2.0),
                ),
                ((o.0 - e.0, o.0 + e.0), (o.1 - e.1, o.1 + e.1)),
            ];
            for (i, (la, lo)) in lectures.into_iter().enumerate() {
                // Au moins une marge de 1° dans chaque lecture.
                assert!(lat > la.0 + 1.0 && lat < la.1 - 1.0, "lecture {i} {lat}");
                assert!(lon > lo.0 + 1.0 && lon < lo.1 - 1.0, "lecture {i} {lon}");
            }
        }
        // Le maximum du champ (9,1011°) laisse passer 8° mais pas une marge de 2,3°.
        let mut m = helmert_1021(
            RepereBase::Rgf93,
            2026.9,
            ConventionRotation::default(),
            0,
            Zone::robuste(46.0, 2.0, 2.3),
            false,
        );
        assert!(encode_1021(&m).is_err());
        m.validity_dlat_deg = 8.0;
        m.validity_dlon_deg = 8.0;
        assert!(encode_1021(&m).is_ok());
    }

    #[test]
    fn identite_pour_une_base_rgf93() {
        let m = helmert_1021(
            RepereBase::Rgf93,
            2026.9,
            ConventionRotation::VecteurPosition,
            0,
            Zone::robuste(45.0, 5.0, MARGE_ZONE_DEG),
            true,
        );
        assert_eq!(m.source_name, "RGF93 v2b");
        assert_eq!((m.dx_m, m.r3_arcsec, m.ds_ppm), (0.0, 0.0, 0.0));
        assert_eq!(m.height_indicator, 1);
        assert_eq!(m.utilized_msgs, DF148_1023 | DF148_1026);
        let p = ecef(45.0, 5.0, 300.0);
        assert!(
            dist(
                &appliquer_1021(&m, ConventionRotation::VecteurPosition, &p),
                &p
            ) < 1e-9
        );
        assert_eq!(
            RepereBase::from(crate::frames::RefFrame::Etrf2000),
            RepereBase::Rgf93
        );
    }

    /// Ancienneté du message : écart entre les paramètres figés à t et ceux de t + Δ.
    #[test]
    fn derive_temporelle() {
        let conv = ConventionRotation::VecteurPosition;
        let zone = Zone::robuste(46.5, 2.5, MARGE_ZONE_DEG);
        let t0 = 2026.86;
        let fige = helmert_1021(RepereBase::Itrf2020, t0, conv, 1, zone, false);
        let ecart = |jours: f64| {
            let t = t0 + jours / 365.25;
            VILLES
                .iter()
                .map(|&(lat, lon)| {
                    let p = ecef(lat, lon, 150.0);
                    dist(
                        &appliquer_1021(&fige, conv, &p),
                        &itrf2020_to_etrf2000(&p, t),
                    )
                })
                .fold(0.0, f64::max)
        };
        assert!(ecart(30.0 / 86_400.0) < 1e-6, "30 s");
        assert!(ecart(1.0) < 1e-4, "1 jour : {}", ecart(1.0));
        assert!(ecart(30.0) < 3e-3, "30 jours : {}", ecart(30.0));
        let an = ecart(365.25);
        assert!(an > 0.01 && an < 0.04, "1 an : {an}");
    }

    /// (lat, lon, E, N) : PROJ 9.8.1 (pyproj 3.8.0), EPSG:4171 → EPSG:2154, calculés pour cet
    /// essai ; les quatre premières lignes concordent avec celles de `crates/releve`.
    const L93: &[(f64, f64, f64, f64)] = &[
        (48.8566, 2.3522, 652469.0227, 6862035.2594),
        (43.2965, 5.3698, 892390.2216, 6247035.2568),
        (47.2184, -1.5536, 355577.8016, 6689723.1029),
        (50.6292, 3.0573, 704061.1459, 7059136.5895),
        (42.6977, 2.8956, 691435.0723, 6177571.5064),
        (48.5734, 7.7521, 1050362.6954, 6840899.6472),
        (45.764, 4.8357, 842666.6592, 6519924.3668),
        (44.0, 3.0, 700000.0000, 6322333.1395),
        (49.0, -4.5, 152036.3314, 6903829.5797),
    ];

    /// (zone, lat, lon, E, N) : PROJ 9.8.1, EPSG:4171 → EPSG:39zz.
    const CC: &[(u8, f64, f64, f64, f64)] = &[
        (49, 48.8566, 2.3522, 1652467.8689, 8184256.8691),
        (43, 43.2965, 5.3698, 1892264.6693, 2235649.1452),
        (47, 47.2184, -1.5536, 1355306.3600, 6234298.8555),
        (50, 50.6292, 3.0573, 1704054.1985, 9269986.1049),
        (43, 42.6977, 2.8956, 1691446.1216, 2166425.5802),
        (49, 48.5734, 7.7521, 2050430.4223, 8163534.8762),
        (46, 45.764, 4.8357, 1842779.1092, 5175416.4283),
        (44, 44.0, 3.0, 1700000.0000, 3200000.0000),
        (49, 49.0, -4.5, 1152150.6401, 8227084.1769),
    ];

    /// Projection calculée à partir du 1026 tel qu'il part sur le fil, comparée aux valeurs de
    /// PROJ (source indépendante) ; puis inverse, aller-retour sous le millimètre.
    #[test]
    fn lambert93_et_cc_comme_proj() {
        let verifie = |pr: ProjectionFrance, lat: f64, lon: f64, e: f64, n: f64| {
            let exact = Lcc::from_1026(&pr.lcc_1026(0));
            let (ge, gn) = exact.forward(lat, lon);
            assert!(
                (ge - e).abs() < 1e-4 && (gn - n).abs() < 1e-4,
                "{pr:?} {lat} {lon}"
            );
            let fil = decode_1026(&encode_1026(&pr.lcc_1026(0)).unwrap()).unwrap();
            let (fe, fn_) = Lcc::from_1026(&fil).forward(lat, lon);
            assert!(
                (fe - e).abs() < 2e-3 && (fn_ - n).abs() < 2e-3,
                "{pr:?} sur le fil : {} {}",
                fe - e,
                fn_ - n
            );
            let (la, lo) = exact.inverse(ge, gn);
            let pas_m = 111_000.0;
            assert!(
                (la - lat).abs() * pas_m < 1e-3 && (lo - lon).abs() * pas_m < 1e-3,
                "inverse {pr:?}"
            );
        };
        for &(lat, lon, e, n) in L93 {
            verifie(ProjectionFrance::Lambert93, lat, lon, e, n);
        }
        for &(z, lat, lon, e, n) in CC {
            verifie(ProjectionFrance::Cc(z), lat, lon, e, n);
        }
        // Origine : (700 000, 6 600 000) par définition d'EPSG 2154.
        let (e, n) = Lcc::from_1026(&ProjectionFrance::Lambert93.lcc_1026(0)).forward(46.5, 3.0);
        assert!((e - 700_000.0).abs() < 1e-6 && (n - 6_600_000.0).abs() < 1e-6);
        // Aller-retour plan → géographique → plan sur une grille de points de la France.
        let l = Lcc::from_1026(&ProjectionFrance::Lambert93.lcc_1026(0));
        for e in (100_000..=1_200_000).step_by(100_000) {
            for n in (6_050_000..=7_150_000).step_by(100_000) {
                let (la, lo) = l.inverse(e as f64, n as f64);
                let (e2, n2) = l.forward(la, lo);
                assert!((e2 - e as f64).abs() < 1e-3 && (n2 - n as f64).abs() < 1e-3);
            }
        }
    }

    #[test]
    fn noms_de_projection() {
        assert_eq!(
            ProjectionFrance::parse("Lambert-93"),
            Some(ProjectionFrance::Lambert93)
        );
        assert_eq!(
            ProjectionFrance::parse("2154"),
            Some(ProjectionFrance::Lambert93)
        );
        assert_eq!(
            ProjectionFrance::parse("CC46"),
            Some(ProjectionFrance::Cc(46))
        );
        assert_eq!(
            ProjectionFrance::parse("3950"),
            Some(ProjectionFrance::Cc(50))
        );
        assert_eq!(ProjectionFrance::parse("cc51"), None);
        assert_eq!(ProjectionFrance::parse("utm31"), None);
        assert_eq!(ProjectionFrance::Cc(42).epsg(), 3942);
        let m = ProjectionFrance::Cc(46).lcc_1026(2);
        assert_eq!((m.lat_sp1_deg, m.lat_sp2_deg), (45.25, 46.75));
        assert_eq!(m.northing_false_origin_m, 5_200_000.0);
        assert_eq!(m.projection_type, DF170_LCC2SP);
    }

    /// Grille synthétique N = 40 + 0,8·lat − 0,3·lon + 0,05·lat·lon (exactement bilinéaire).
    fn synthetique() -> GrilleReguliere {
        let n = |lat: f64, lon: f64| 40.0 + 0.8 * lat - 0.3 * lon + 0.005 * lat * lon;
        let (lat_nord, lon_ouest, pas) = (47.0, 4.0, 0.1);
        let (cols, rows) = (21, 21);
        let mut v = Vec::new();
        for r in 0..rows {
            for c in 0..cols {
                v.push(n(lat_nord - r as f64 * pas, lon_ouest + c as f64 * pas));
            }
        }
        GrilleReguliere::new(lat_nord, lon_ouest, pas, pas, cols, rows, v).unwrap()
    }

    fn n_vrai(lat: f64, lon: f64) -> f64 {
        40.0 + 0.8 * lat - 0.3 * lon + 0.005 * lat * lon
    }

    #[test]
    fn grille_bilineaire_et_formats() {
        let g = synthetique();
        for (lat, lon) in [(46.0, 5.0), (45.123, 4.567), (47.0, 4.0), (45.0, 6.0)] {
            let v = g.ondulation(lat, lon).unwrap();
            assert!((v - n_vrai(lat, lon)).abs() < 1e-9, "{lat} {lon}");
        }
        assert!(g.ondulation(44.99, 5.0).is_none());
        assert!(g.ondulation(46.0, 6.01).is_none());

        // Même grille en texte (ordre quelconque) et en MGRD (valeurs en f32).
        let mut txt = String::from("# lat lon N\n");
        let mut mgrd = b"MGRD\x01\x00\x00\x00".to_vec();
        for x in [4.0f64, 47.0, 0.1, 0.1] {
            mgrd.extend_from_slice(&x.to_le_bytes());
        }
        mgrd.extend_from_slice(&21u32.to_le_bytes());
        mgrd.extend_from_slice(&21u32.to_le_bytes());
        for r in 0..21 {
            for c in 0..21 {
                let (lat, lon) = (47.0 - r as f64 * 0.1, 4.0 + c as f64 * 0.1);
                mgrd.extend_from_slice(&(n_vrai(lat, lon) as f32).to_le_bytes());
            }
        }
        for c in (0..21).rev() {
            for r in 0..21 {
                let (lat, lon) = (47.0 - r as f64 * 0.1, 4.0 + c as f64 * 0.1);
                txt.push_str(&format!("{lat:.6}, {lon:.6} {:.6}\n", n_vrai(lat, lon)));
            }
        }
        let t = GrilleReguliere::parse_texte(&txt).unwrap();
        let m = GrilleReguliere::parse_mgrd(&mgrd).unwrap();
        for (lat, lon) in [(46.0, 5.0), (45.123, 4.567)] {
            assert!((t.ondulation(lat, lon).unwrap() - n_vrai(lat, lon)).abs() < 1e-5);
            assert!((m.ondulation(lat, lon).unwrap() - n_vrai(lat, lon)).abs() < 1e-4);
        }
        assert!(GrilleReguliere::parse_mgrd(&mgrd[..mgrd.len() - 1]).is_err());
        assert!(GrilleReguliere::parse_mgrd(b"MGRD").is_err());
        assert!(GrilleReguliere::parse_texte("45 5 40\n45 5.1 40\n46 5 40\n").is_err());
        assert!(GrilleReguliere::parse_texte("45 5\n").is_err());
    }

    /// RAF20 (grille de l'IGN du dépôt) : écart crête à crête de −N sur les 16 nœuds avec la
    /// largeur par défaut, autour de quelques villes. Mesure qui justifie
    /// [`ETENDUE_GRILLE_DEFAUT_DEG`].
    #[test]
    fn raf20_ecart_crete() {
        let g = GrilleReguliere::parse_mgrd(include_bytes!(
            "../../../../espace-rover/releve/data/raf20.bin"
        ))
        .unwrap();
        let e = ETENDUE_GRILLE_DEFAUT_DEG;
        let ecart = |lat: f64, lon: f64, e: f64| {
            residus_1023(&g, (lat, lon), (e, e), 0, 0)
                .map(|h| h.ecart_crete_m)
                .unwrap()
        };
        // Plaines : sous 2 cm.
        for (lat, lon) in [(48.8566, 2.3522), (50.6292, 3.0573), (47.2184, -1.5536)] {
            let v = ecart(lat, lon, e);
            assert!(v > 0.005 && v <= 0.02, "{lat} {lon} : {v}");
        }
        // Reliefs : la grille par défaut passe partout (Nice, Chamonix, Lourdes, Clermont), avec
        // un écart qui reste sous 25 cm.
        for (lat, lon) in [
            (43.7102, 7.262),
            (45.9237, 6.8694),
            (43.0947, -0.0459),
            (45.7772, 3.087),
        ] {
            let v = ecart(lat, lon, e);
            assert!(v <= 0.25, "{lat} {lon} : {v}");
            // À 0,1°, le relief est trop fort pour le message.
            assert_eq!(
                residus_1023(&g, (lat, lon), (0.1, 0.1), 0, 0).unwrap_err(),
                ErreurGrille::TropDeRelief
            );
        }
        // L'écart croît à peu près comme la largeur.
        let (petit, grand) = (ecart(48.8566, 2.3522, e), ecart(48.8566, 2.3522, 0.1));
        assert!(grand > 4.0 * petit, "{petit} {grand}");
    }

    /// 1023 tiré de la grille synthétique : sur le fil, moyenne + résidu = −N aux 16 nœuds au
    /// millimètre près, et l'interpolation bilinéaire du message redonne −N entre les nœuds.
    #[test]
    fn residus_1023_grille_synthetique() {
        let g = synthetique();
        let h = residus_1023(&g, (46.0, 5.0), (0.15, 0.2), 1, 61_354).unwrap();
        let fil = decode_1023(&gnss_codec::crs::transfo::encode_1023(&h.message).unwrap()).unwrap();
        assert!(fil.vertical_shift && !fil.horizontal_shift);
        for i in 0..POINTS_GRILLE {
            let (lat, lon) = noeud_grille(
                (fil.origin_lat_deg, fil.origin_lon_deg),
                (fil.spacing_lat_deg, fil.spacing_lon_deg),
                i,
            );
            let dh = fil.mean_dh_m + fil.points[i].dh_m;
            assert!((dh + n_vrai(lat, lon)).abs() < 5.01e-4, "nœud {i}");
            assert_eq!(fil.points[i].dlat_arcsec, 0.0);
        }
        for (lat, lon) in [(46.0, 5.0), (45.95, 4.93), (46.07, 5.09)] {
            let dh = dh_interpole(&fil, lat, lon).unwrap();
            // La surface n'est bilinéaire que maille par maille de la grille source : quelques
            // dixièmes de millimètre d'écart au plus ici.
            assert!((dh + n_vrai(lat, lon)).abs() < 1e-3, "{lat} {lon} : {dh}");
        }
        assert!(dh_interpole(&fil, 46.2, 5.0).is_none());
        // Géométrie : origine au centre, pas = largeur / 3, nœud 0 au nord-ouest, 3 au
        // nord-est, 12 au sud-ouest, 15 au sud-est.
        let (o, pas) = (
            (fil.origin_lat_deg, fil.origin_lon_deg),
            (fil.spacing_lat_deg, fil.spacing_lon_deg),
        );
        assert!((o.0 - 46.0).abs() < 1e-9 && (o.1 - 5.0).abs() < 1e-9);
        assert!((pas.0 - 0.05).abs() < 1e-9 && (pas.1 - 0.2 / 3.0).abs() < 1.0 / 7200.0);
        let n = |i| noeud_grille(o, pas, i);
        assert_eq!((n(0).0, n(0).1), (o.0 + 1.5 * pas.0, o.1 - 1.5 * pas.1));
        assert!(n(3).0 == n(0).0 && n(3).1 > n(0).1);
        assert!(n(12).1 == n(0).1 && n(12).0 < n(0).0);
        assert_eq!((n(15).0, n(15).1), (o.0 - 1.5 * pas.0, o.1 + 1.5 * pas.1));
        // Écart crête à crête de −N aux nœuds : N croît vers le nord et vers l'ouest sur la
        // grille, l'écart va donc du nœud 0 (nord-ouest) au nœud 15 (sud-est).
        let attendu = n_vrai(n(0).0, n(0).1) - n_vrai(n(15).0, n(15).1);
        assert!(
            (h.ecart_crete_m - attendu).abs() < 1e-9,
            "{}",
            h.ecart_crete_m
        );
        // Hors de la grille du géoïde, et relief trop fort pour l'étendue.
        assert!(matches!(
            residus_1023(&g, (45.0, 5.0), (0.15, 0.2), 1, 0),
            Err(ErreurGrille::HorsGrille(..))
        ));
        assert_eq!(
            residus_1023(&g, (46.0, 5.0), (1.5, 1.5), 1, 0).unwrap_err(),
            ErreurGrille::TropDeRelief
        );
    }
}

//! Messages RTCM 3 de transformation de coordonnées (RTCM 10403.3, § 3.5.x) : ils permettent à un
//! récepteur mobile de convertir lui-même sa position (repère du réseau, ITRF) en coordonnées
//! nationales (RGF93, projection Lambert, altitudes), comme le font Leica Spider ou Trimble Pivot.
//!
//! - 1021 : Helmert / Molodensky abrégé (7 paramètres, noms des repères, zone de validité) ;
//! - 1023 : résidus sur une grille de 16 points en coordonnées ellipsoïdales (φ, λ, h) ;
//! - 1025 : paramètres de projection (types autres que LCC2SP et OM) ;
//! - 1026 : paramètres de projection Lambert conique conforme à deux parallèles (LCC2SP) ;
//! - 1027 : paramètres de projection oblique de Mercator (OM).
//!
//! # Sources des tailles et résolutions
//!
//! La norme RTCM 10403.3 est payante et n'a pas pu être consultée ici. Chaque champ (`DFxxx`
//! ci-dessous) a été recoupé entre :
//! - **rtcm-rs 0.11** (`src/df/dfs.rs`, `src/msg/msg1021.rs` … `msg1027.rs`), déjà dans
//!   `Cargo.lock`, qui sert aussi de vérification croisée dans les essais (encodage et décodage) ;
//! - **pyrtcm 1.2.1** (`rtcmtypes_core.py`, `rtcmtypes_get.py`), lu comme données seulement.
//!
//! Les deux concordent sur tous les champs (largeur, signe, résolution, ordre), sauf DF162 (dS) :
//! rtcm-rs donne 0,00001 ppm, pyrtcm 0,00002 ppm. On retient 0,00001 ppm (étendue ±167,77215 ppm
//! sur 25 bits signés), confirmé par gpsd et openNTRIP ; la valeur de pyrtcm ressemble à une
//! copie de DF159-161 ; arrondis de 0,00002″ et 0,00001 ppm aussi visibles dans la fiche de
//! Hong Kong (geodetic.gov.hk). Les décalages (DF166-169, DF173, DF187) viennent de rtcm-rs
//! (pyrtcm ne les applique pas).
//!
//! Les champs « valeur 0 = non utilisé » de rtcm-rs (DF166-169 : demi-axes) sont rendus par
//! `Option` ; pour DF154/155 (étendue de la zone) et DF194/195 (pas de la grille), rtcm-rs traite
//! aussi 0 comme absent, ici la valeur 0 est gardée telle quelle.
//!
//! Une valeur hors de l'étendue d'un champ est une erreur : rien n'est jamais tronqué ni replié.
//! Le sens des indicateurs (DF148, DF150, DF151, DF170, DF212-217) n'est pas interprété ici : voir
//! `gnss_engine::frames::rtcm` pour les valeurs retenues et leurs réserves.

use crate::bits::{BitReader, BitWriter};
use serde::{Deserialize, Serialize};

pub const MSG_HELMERT: u16 = 1021;
pub const MSG_RESIDUS_ELLIPSOIDAUX: u16 = 1023;
pub const MSG_PROJECTION: u16 = 1025;
pub const MSG_PROJECTION_LCC2SP: u16 = 1026;
pub const MSG_PROJECTION_OM: u16 = 1027;

/// Nombre de points de la grille de résidus du 1023.
pub const POINTS_GRILLE: usize = 16;

/// Erreur d'encodage ou de décodage.
#[derive(Debug, Clone, PartialEq, thiserror::Error)]
pub enum TransfoError {
    #[error("{champ} : valeur {valeur} hors de l'étendue du champ")]
    HorsPlage { champ: &'static str, valeur: f64 },
    #[error("{champ} : valeur non finie")]
    NonFini { champ: &'static str },
    #[error("{champ} : {valeur} ne tient pas sur {bits} bits")]
    EntierTropGrand {
        champ: &'static str,
        valeur: u64,
        bits: usize,
    },
    #[error("{champ} : nom de plus de 31 caractères ou caractère hors ISO 8859-1")]
    NomInvalide { champ: &'static str },
    #[error("message tronqué")]
    Tronque,
    #[error("message {0} inattendu")]
    MauvaisType(u16),
}

type Res<T> = Result<T, TransfoError>;

/// Description d'un champ numérique à pas fixe : valeur = brut × `res` + `decalage`, en unités de
/// l'interface (degrés, secondes d'arc, mètres, ppm). `min`/`max` : étendue physique admise en
/// plus de la capacité binaire (latitudes ±90°, longitudes ±180°…).
#[derive(Debug, Clone, Copy)]
struct Df {
    nom: &'static str,
    bits: usize,
    signe: bool,
    res: f64,
    decalage: f64,
    min: f64,
    max: f64,
    /// Brut 0 réservé à « non utilisé » (rendu par `None`).
    zero_absent: bool,
}

const SEC: f64 = 1.0 / 3600.0;
const INF: f64 = f64::INFINITY;

const fn df(nom: &'static str, bits: usize, signe: bool, res: f64) -> Df {
    Df {
        nom,
        bits,
        signe,
        res,
        decalage: 0.0,
        min: -INF,
        max: INF,
        zero_absent: false,
    }
}

const fn borne(d: Df, min: f64, max: f64) -> Df {
    Df { min, max, ..d }
}

// --- 1021 (rtcm-rs msg1021.rs + dfs.rs ; pyrtcm rtcmtypes_core.py) ---
/// DF152 φV, int19, 2″ (rtcm-rs df152, pyrtcm DF152).
const DF152: Df = borne(df("DF152 φV", 19, true, 2.0 * SEC), -90.0, 90.0);
/// DF153 λV, int20, 2″ (rtcm-rs df153, pyrtcm DF153).
const DF153: Df = borne(df("DF153 λV", 20, true, 2.0 * SEC), -180.0, 180.0);
/// DF154/155 ΔφV, ΔλV, uint14, 2″ (rtcm-rs df154_5, pyrtcm DF154/155).
const DF154: Df = df("DF154 ΔφV", 14, false, 2.0 * SEC);
const DF155: Df = df("DF155 ΔλV", 14, false, 2.0 * SEC);
/// DF156-158 dX dY dZ, int23, 1 mm (rtcm-rs df156_7_8, pyrtcm DF156-158).
const DF156: Df = df("DF156 dX", 23, true, 0.001);
const DF157: Df = df("DF157 dY", 23, true, 0.001);
const DF158: Df = df("DF158 dZ", 23, true, 0.001);
/// DF159-161 R1 R2 R3, int32, 0,00002″ (rtcm-rs df159_60_61, pyrtcm DF159-161).
const DF159: Df = df("DF159 R1", 32, true, 0.000_02);
const DF160: Df = df("DF160 R2", 32, true, 0.000_02);
const DF161: Df = df("DF161 R3", 32, true, 0.000_02);
/// DF162 dS, int25, 0,00001 ppm (rtcm-rs df162 ; pyrtcm écrit 0,00002, voir l'en-tête).
const DF162: Df = df("DF162 dS", 25, true, 0.000_01);
/// DF166/168 demi-grand axe, uint24, 1 mm, décalage 6 370 000 m, 0 = non utilisé (rtcm-rs df166_8).
const DF166: Df = Df {
    decalage: 6_370_000.0,
    zero_absent: true,
    ..df("DF166 aS", 24, false, 0.001)
};
const DF168: Df = Df {
    nom: "DF168 aT",
    ..DF166
};
/// DF167/169 demi-petit axe, uint25, 1 mm, décalage 6 350 000 m, 0 = non utilisé (rtcm-rs df167_9).
const DF167: Df = Df {
    decalage: 6_350_000.0,
    zero_absent: true,
    ..df("DF167 bS", 25, false, 0.001)
};
const DF169: Df = Df {
    nom: "DF169 bT",
    ..DF167
};

// --- 1023 (rtcm-rs msg1023.rs + dfs.rs ; pyrtcm) ---
/// DF192 φ0, int21, 0,5″ (rtcm-rs df192, pyrtcm DF192).
const DF192: Df = borne(df("DF192 φ0", 21, true, 0.5 * SEC), -90.0, 90.0);
/// DF193 λ0, int22, 0,5″ (rtcm-rs df193, pyrtcm DF193).
const DF193: Df = borne(df("DF193 λ0", 22, true, 0.5 * SEC), -180.0, 180.0);
/// DF194/195 Δφ Δλ, uint12, 0,5″ (rtcm-rs df194_5, pyrtcm DF194/195).
const DF194: Df = df("DF194 Δφ", 12, false, 0.5 * SEC);
const DF195: Df = df("DF195 Δλ", 12, false, 0.5 * SEC);
/// DF196/197 moyennes Δφ Δλ, int8, 0,001″ (rtcm-rs df196_7, pyrtcm DF196/197).
const DF196: Df = df("DF196 Δφ moyen", 8, true, 0.001);
const DF197: Df = df("DF197 Δλ moyen", 8, true, 0.001);
/// DF198 Δh moyen, int15, 1 cm (rtcm-rs df198_208, pyrtcm DF198).
const DF198: Df = df("DF198 Δh moyen", 15, true, 0.01);
/// DF199/200 δφi δλi, int9, 0,00003″ (rtcm-rs df199_200, pyrtcm DF199/200).
const DF199: Df = df("DF199 δφi", 9, true, 0.000_03);
const DF200: Df = df("DF200 δλi", 9, true, 0.000_03);
/// DF201 δhi, int9, 1 mm (rtcm-rs df201_209_10_11, pyrtcm DF201).
const DF201: Df = df("DF201 δhi", 9, true, 0.001);

// --- 1025/1026/1027 (rtcm-rs msg1025-1027.rs + dfs.rs ; pyrtcm) ---
/// Latitudes : int34, 11×10⁻⁹ ° (rtcm-rs df171_6_8_9_83, pyrtcm DF171/176/178/179/183).
const fn lat(nom: &'static str) -> Df {
    borne(df(nom, 34, true, 1.1e-8), -90.0, 90.0)
}
/// Longitudes : int35, 11×10⁻⁹ ° (rtcm-rs df172_7_84, pyrtcm DF172/177/184).
const fn lon(nom: &'static str) -> Df {
    borne(df(nom, 35, true, 1.1e-8), -180.0, 180.0)
}
/// Facteurs d'échelle en ppm : uint30, 0,00001 ppm, décalage 993 000 ppm (rtcm-rs df173, df187).
const fn echelle(nom: &'static str) -> Df {
    Df {
        decalage: 993_000.0,
        ..df(nom, 30, false, 0.000_01)
    }
}
/// Abscisses : uint36, 1 mm (rtcm-rs df174_80_88, pyrtcm DF174/180/188).
const fn est(nom: &'static str) -> Df {
    df(nom, 36, false, 0.001)
}
/// Ordonnées : int35, 1 mm (rtcm-rs df175_81_89, pyrtcm DF175/181/189).
const fn nord(nom: &'static str) -> Df {
    df(nom, 35, true, 0.001)
}
/// DF185 AzIL, uint35, 11×10⁻⁹ ° (rtcm-rs df185, pyrtcm DF185), 0 à 360°.
const DF185: Df = borne(df("DF185 AzIL", 35, false, 1.1e-8), 0.0, 360.0);
/// DF186 Diff ARSG, int26, 11×10⁻⁹ ° (rtcm-rs df186, pyrtcm DF186).
const DF186: Df = df("DF186 Diff ARSG", 26, true, 1.1e-8);

fn brut(d: &Df, v: f64) -> Res<i64> {
    if !v.is_finite() {
        return Err(TransfoError::NonFini { champ: d.nom });
    }
    let hors = TransfoError::HorsPlage {
        champ: d.nom,
        valeur: v,
    };
    if v < d.min || v > d.max {
        return Err(hors);
    }
    let q = ((v - d.decalage) / d.res).round();
    // Étendue symétrique pour les champs signés : la valeur la plus négative n'est pas émise.
    let (lo, hi) = if d.signe {
        let m = ((1u64 << (d.bits - 1)) - 1) as f64;
        (-m, m)
    } else {
        (
            if d.zero_absent { 1.0 } else { 0.0 },
            ((1u64 << d.bits) - 1) as f64,
        )
    };
    if q < lo || q > hi {
        return Err(hors);
    }
    Ok(q as i64)
}

fn put(w: &mut BitWriter, d: &Df, v: f64) -> Res<()> {
    let q = brut(d, v)?;
    if d.signe {
        w.i(q, d.bits);
    } else {
        w.u(q as u64, d.bits);
    }
    Ok(())
}

fn put_opt(w: &mut BitWriter, d: &Df, v: Option<f64>) -> Res<()> {
    match v {
        Some(v) => put(w, d, v),
        None => {
            w.u(0, d.bits);
            Ok(())
        }
    }
}

fn get(r: &mut BitReader, d: &Df) -> Res<f64> {
    let q = if d.signe {
        r.i(d.bits).ok_or(TransfoError::Tronque)? as f64
    } else {
        r.u(d.bits).ok_or(TransfoError::Tronque)? as f64
    };
    Ok(q * d.res + d.decalage)
}

fn get_opt(r: &mut BitReader, d: &Df) -> Res<Option<f64>> {
    let q = r.u(d.bits).ok_or(TransfoError::Tronque)?;
    Ok((q != 0).then_some(q as f64 * d.res + d.decalage))
}

fn put_uint(w: &mut BitWriter, champ: &'static str, v: u64, bits: usize) -> Res<()> {
    if v >> bits != 0 {
        return Err(TransfoError::EntierTropGrand {
            champ,
            valeur: v,
            bits,
        });
    }
    w.u(v, bits);
    Ok(())
}

fn get_uint(r: &mut BitReader, bits: usize) -> Res<u64> {
    r.u(bits).ok_or(TransfoError::Tronque)
}

/// DF143-146 : compteur sur 5 bits puis caractères ISO 8859-1.
fn put_name(w: &mut BitWriter, champ: &'static str, s: &str) -> Res<()> {
    let b: Vec<u8> = s
        .chars()
        .map(|c| u8::try_from(u32::from(c)).map_err(|_| TransfoError::NomInvalide { champ }))
        .collect::<Res<_>>()?;
    if b.len() > 31 {
        return Err(TransfoError::NomInvalide { champ });
    }
    w.u(b.len() as u64, 5);
    for c in b {
        w.u(c as u64, 8);
    }
    Ok(())
}

fn get_name(r: &mut BitReader) -> Res<String> {
    let n = get_uint(r, 5)? as usize;
    let b = r.bytes(n).ok_or(TransfoError::Tronque)?;
    Ok(b.into_iter().map(char::from).collect())
}

fn entete(r: &mut BitReader, attendu: u16) -> Res<()> {
    let t = get_uint(r, 12)? as u16;
    if t == attendu {
        Ok(())
    } else {
        Err(TransfoError::MauvaisType(t))
    }
}

/// 1021 : transformation de Helmert ou Molodensky abrégé.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Helmert1021 {
    /// DF143/144 : nom du repère source (31 caractères au plus).
    pub source_name: String,
    /// DF145/146 : nom du repère cible.
    pub target_name: String,
    /// DF147 : numéro du système (relie 1021 aux 1023-1027 du même jeu).
    pub system_id: u8,
    /// DF148 : messages de transformation utilisés (10 bits).
    pub utilized_msgs: u16,
    /// DF149 : numéro de plaque (5 bits).
    pub plate_number: u8,
    /// DF150 : formule de calcul (4 bits).
    pub computation: u8,
    /// DF151 : indicateur de hauteur (2 bits).
    pub height_indicator: u8,
    /// DF152/153 : origine de la zone de validité (degrés).
    pub validity_lat_deg: f64,
    pub validity_lon_deg: f64,
    /// DF154/155 : étendue de la zone de validité (degrés, pas 2″).
    pub validity_dlat_deg: f64,
    pub validity_dlon_deg: f64,
    /// DF156-158 : translations (m).
    pub dx_m: f64,
    pub dy_m: f64,
    pub dz_m: f64,
    /// DF159-161 : rotations (secondes d'arc).
    pub r1_arcsec: f64,
    pub r2_arcsec: f64,
    pub r3_arcsec: f64,
    /// DF162 : correction d'échelle (ppm).
    pub ds_ppm: f64,
    /// DF166-169 : demi-axes des ellipsoïdes source et cible (m) ; `None` = non utilisé.
    pub source_a_m: Option<f64>,
    pub source_b_m: Option<f64>,
    pub target_a_m: Option<f64>,
    pub target_b_m: Option<f64>,
    /// DF214/215 : indicateurs de qualité horizontale et verticale (3 bits).
    pub hor_quality: u8,
    pub ver_quality: u8,
}

/// Charge utile 1021 (sans tramage).
pub fn encode_1021(m: &Helmert1021) -> Res<Vec<u8>> {
    let mut w = BitWriter::new();
    w.u(MSG_HELMERT as u64, 12);
    put_name(&mut w, "DF144 nom source", &m.source_name)?;
    put_name(&mut w, "DF146 nom cible", &m.target_name)?;
    put_uint(&mut w, "DF147", m.system_id as u64, 8)?;
    put_uint(&mut w, "DF148", m.utilized_msgs as u64, 10)?;
    put_uint(&mut w, "DF149", m.plate_number as u64, 5)?;
    put_uint(&mut w, "DF150", m.computation as u64, 4)?;
    put_uint(&mut w, "DF151", m.height_indicator as u64, 2)?;
    put(&mut w, &DF152, m.validity_lat_deg)?;
    put(&mut w, &DF153, m.validity_lon_deg)?;
    put(&mut w, &DF154, m.validity_dlat_deg)?;
    put(&mut w, &DF155, m.validity_dlon_deg)?;
    put(&mut w, &DF156, m.dx_m)?;
    put(&mut w, &DF157, m.dy_m)?;
    put(&mut w, &DF158, m.dz_m)?;
    put(&mut w, &DF159, m.r1_arcsec)?;
    put(&mut w, &DF160, m.r2_arcsec)?;
    put(&mut w, &DF161, m.r3_arcsec)?;
    put(&mut w, &DF162, m.ds_ppm)?;
    put_opt(&mut w, &DF166, m.source_a_m)?;
    put_opt(&mut w, &DF167, m.source_b_m)?;
    put_opt(&mut w, &DF168, m.target_a_m)?;
    put_opt(&mut w, &DF169, m.target_b_m)?;
    put_uint(&mut w, "DF214", m.hor_quality as u64, 3)?;
    put_uint(&mut w, "DF215", m.ver_quality as u64, 3)?;
    Ok(w.into_bytes())
}

/// Décode une charge utile 1021.
pub fn decode_1021(payload: &[u8]) -> Res<Helmert1021> {
    let mut r = BitReader::new(payload);
    entete(&mut r, MSG_HELMERT)?;
    Ok(Helmert1021 {
        source_name: get_name(&mut r)?,
        target_name: get_name(&mut r)?,
        system_id: get_uint(&mut r, 8)? as u8,
        utilized_msgs: get_uint(&mut r, 10)? as u16,
        plate_number: get_uint(&mut r, 5)? as u8,
        computation: get_uint(&mut r, 4)? as u8,
        height_indicator: get_uint(&mut r, 2)? as u8,
        validity_lat_deg: get(&mut r, &DF152)?,
        validity_lon_deg: get(&mut r, &DF153)?,
        validity_dlat_deg: get(&mut r, &DF154)?,
        validity_dlon_deg: get(&mut r, &DF155)?,
        dx_m: get(&mut r, &DF156)?,
        dy_m: get(&mut r, &DF157)?,
        dz_m: get(&mut r, &DF158)?,
        r1_arcsec: get(&mut r, &DF159)?,
        r2_arcsec: get(&mut r, &DF160)?,
        r3_arcsec: get(&mut r, &DF161)?,
        ds_ppm: get(&mut r, &DF162)?,
        source_a_m: get_opt(&mut r, &DF166)?,
        source_b_m: get_opt(&mut r, &DF167)?,
        target_a_m: get_opt(&mut r, &DF168)?,
        target_b_m: get_opt(&mut r, &DF169)?,
        hor_quality: get_uint(&mut r, 3)? as u8,
        ver_quality: get_uint(&mut r, 3)? as u8,
    })
}

/// Résidu en un point de la grille du 1023.
#[derive(Debug, Clone, Copy, Default, PartialEq, Serialize, Deserialize)]
pub struct GridResidual {
    /// DF199 δφi (secondes d'arc).
    pub dlat_arcsec: f64,
    /// DF200 δλi (secondes d'arc).
    pub dlon_arcsec: f64,
    /// DF201 δhi (m).
    pub dh_m: f64,
}

/// 1023 : résidus sur grille, représentation ellipsoïdale.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Residuals1023 {
    /// DF147.
    pub system_id: u8,
    /// DF190/191 : indicateurs de décalage horizontal et vertical.
    pub horizontal_shift: bool,
    pub vertical_shift: bool,
    /// DF192/193 : origine de la grille (degrés), au centre de la grille d'après Jäger et
    /// Kälber 2008 (voir `gnss_engine::frames::rtcm`).
    pub origin_lat_deg: f64,
    pub origin_lon_deg: f64,
    /// DF194/195 : « Grid Area Extension », lu comme le pas entre deux nœuds voisins d'après la
    /// même source (degrés, résolution 0,5″).
    pub spacing_lat_deg: f64,
    pub spacing_lon_deg: f64,
    /// DF196/197 : décalages moyens (secondes d'arc) ; DF198 : décalage moyen en hauteur (m).
    pub mean_dlat_arcsec: f64,
    pub mean_dlon_arcsec: f64,
    pub mean_dh_m: f64,
    /// DF199-201 pour les 16 points, dans l'ordre du message (rangées du nord vers le sud,
    /// d'ouest en est dans chaque rangée, d'après la même source).
    pub points: [GridResidual; POINTS_GRILLE],
    /// DF212/213 : méthodes d'interpolation horizontale et verticale (2 bits).
    pub hor_interp: u8,
    pub ver_interp: u8,
    /// DF216/217 : qualité de la grille (3 bits).
    pub hor_quality: u8,
    pub ver_quality: u8,
    /// DF051 : jour julien modifié.
    pub mjd: u16,
}

/// Charge utile 1023 (sans tramage).
pub fn encode_1023(m: &Residuals1023) -> Res<Vec<u8>> {
    let mut w = BitWriter::new();
    w.u(MSG_RESIDUS_ELLIPSOIDAUX as u64, 12);
    put_uint(&mut w, "DF147", m.system_id as u64, 8)?;
    w.bool(m.horizontal_shift);
    w.bool(m.vertical_shift);
    put(&mut w, &DF192, m.origin_lat_deg)?;
    put(&mut w, &DF193, m.origin_lon_deg)?;
    put(&mut w, &DF194, m.spacing_lat_deg)?;
    put(&mut w, &DF195, m.spacing_lon_deg)?;
    put(&mut w, &DF196, m.mean_dlat_arcsec)?;
    put(&mut w, &DF197, m.mean_dlon_arcsec)?;
    put(&mut w, &DF198, m.mean_dh_m)?;
    for p in &m.points {
        put(&mut w, &DF199, p.dlat_arcsec)?;
        put(&mut w, &DF200, p.dlon_arcsec)?;
        put(&mut w, &DF201, p.dh_m)?;
    }
    put_uint(&mut w, "DF212", m.hor_interp as u64, 2)?;
    put_uint(&mut w, "DF213", m.ver_interp as u64, 2)?;
    put_uint(&mut w, "DF216", m.hor_quality as u64, 3)?;
    put_uint(&mut w, "DF217", m.ver_quality as u64, 3)?;
    w.u(m.mjd as u64, 16);
    Ok(w.into_bytes())
}

/// Décode une charge utile 1023.
pub fn decode_1023(payload: &[u8]) -> Res<Residuals1023> {
    let mut r = BitReader::new(payload);
    entete(&mut r, MSG_RESIDUS_ELLIPSOIDAUX)?;
    let system_id = get_uint(&mut r, 8)? as u8;
    let horizontal_shift = get_uint(&mut r, 1)? == 1;
    let vertical_shift = get_uint(&mut r, 1)? == 1;
    let origin_lat_deg = get(&mut r, &DF192)?;
    let origin_lon_deg = get(&mut r, &DF193)?;
    let spacing_lat_deg = get(&mut r, &DF194)?;
    let spacing_lon_deg = get(&mut r, &DF195)?;
    let mean_dlat_arcsec = get(&mut r, &DF196)?;
    let mean_dlon_arcsec = get(&mut r, &DF197)?;
    let mean_dh_m = get(&mut r, &DF198)?;
    let mut points = [GridResidual::default(); POINTS_GRILLE];
    for p in points.iter_mut() {
        p.dlat_arcsec = get(&mut r, &DF199)?;
        p.dlon_arcsec = get(&mut r, &DF200)?;
        p.dh_m = get(&mut r, &DF201)?;
    }
    Ok(Residuals1023 {
        system_id,
        horizontal_shift,
        vertical_shift,
        origin_lat_deg,
        origin_lon_deg,
        spacing_lat_deg,
        spacing_lon_deg,
        mean_dlat_arcsec,
        mean_dlon_arcsec,
        mean_dh_m,
        points,
        hor_interp: get_uint(&mut r, 2)? as u8,
        ver_interp: get_uint(&mut r, 2)? as u8,
        hor_quality: get_uint(&mut r, 3)? as u8,
        ver_quality: get_uint(&mut r, 3)? as u8,
        mjd: get_uint(&mut r, 16)? as u16,
    })
}

/// 1025 : projection (types autres que LCC2SP et OM).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Projection1025 {
    /// DF147.
    pub system_id: u8,
    /// DF170 : type de projection (6 bits).
    pub projection_type: u8,
    /// DF171/172 : origine naturelle (degrés).
    pub lat_origin_deg: f64,
    pub lon_origin_deg: f64,
    /// DF173 : facteur d'échelle à l'origine, en ppm (1 000 000 = 1).
    pub scale_ppm: f64,
    /// DF174/175 : fausse abscisse et fausse ordonnée (m).
    pub false_easting_m: f64,
    pub false_northing_m: f64,
}

/// Charge utile 1025 (sans tramage).
pub fn encode_1025(m: &Projection1025) -> Res<Vec<u8>> {
    let mut w = BitWriter::new();
    w.u(MSG_PROJECTION as u64, 12);
    put_uint(&mut w, "DF147", m.system_id as u64, 8)?;
    put_uint(&mut w, "DF170", m.projection_type as u64, 6)?;
    put(&mut w, &lat("DF171 LaNO"), m.lat_origin_deg)?;
    put(&mut w, &lon("DF172 LoNO"), m.lon_origin_deg)?;
    put(&mut w, &echelle("DF173 SNO"), m.scale_ppm)?;
    put(&mut w, &est("DF174 FE"), m.false_easting_m)?;
    put(&mut w, &nord("DF175 FN"), m.false_northing_m)?;
    Ok(w.into_bytes())
}

/// Décode une charge utile 1025.
pub fn decode_1025(payload: &[u8]) -> Res<Projection1025> {
    let mut r = BitReader::new(payload);
    entete(&mut r, MSG_PROJECTION)?;
    Ok(Projection1025 {
        system_id: get_uint(&mut r, 8)? as u8,
        projection_type: get_uint(&mut r, 6)? as u8,
        lat_origin_deg: get(&mut r, &lat("DF171 LaNO"))?,
        lon_origin_deg: get(&mut r, &lon("DF172 LoNO"))?,
        scale_ppm: get(&mut r, &echelle("DF173 SNO"))?,
        false_easting_m: get(&mut r, &est("DF174 FE"))?,
        false_northing_m: get(&mut r, &nord("DF175 FN"))?,
    })
}

/// 1026 : projection Lambert conique conforme à deux parallèles (Lambert-93, CC42-CC50).
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct Lcc2sp1026 {
    /// DF147.
    pub system_id: u8,
    /// DF170 : type de projection (6 bits).
    pub projection_type: u8,
    /// DF176/177 : origine fictive (degrés).
    pub lat_false_origin_deg: f64,
    pub lon_false_origin_deg: f64,
    /// DF178/179 : parallèles standard (degrés).
    pub lat_sp1_deg: f64,
    pub lat_sp2_deg: f64,
    /// DF180/181 : coordonnées de l'origine fictive (m).
    pub easting_false_origin_m: f64,
    pub northing_false_origin_m: f64,
}

/// Charge utile 1026 (sans tramage).
pub fn encode_1026(m: &Lcc2sp1026) -> Res<Vec<u8>> {
    let mut w = BitWriter::new();
    w.u(MSG_PROJECTION_LCC2SP as u64, 12);
    put_uint(&mut w, "DF147", m.system_id as u64, 8)?;
    put_uint(&mut w, "DF170", m.projection_type as u64, 6)?;
    put(&mut w, &lat("DF176 LaFO"), m.lat_false_origin_deg)?;
    put(&mut w, &lon("DF177 LoFO"), m.lon_false_origin_deg)?;
    put(&mut w, &lat("DF178 LaSP1"), m.lat_sp1_deg)?;
    put(&mut w, &lat("DF179 LaSP2"), m.lat_sp2_deg)?;
    put(&mut w, &est("DF180 EFO"), m.easting_false_origin_m)?;
    put(&mut w, &nord("DF181 NFO"), m.northing_false_origin_m)?;
    Ok(w.into_bytes())
}

/// Décode une charge utile 1026.
pub fn decode_1026(payload: &[u8]) -> Res<Lcc2sp1026> {
    let mut r = BitReader::new(payload);
    entete(&mut r, MSG_PROJECTION_LCC2SP)?;
    Ok(Lcc2sp1026 {
        system_id: get_uint(&mut r, 8)? as u8,
        projection_type: get_uint(&mut r, 6)? as u8,
        lat_false_origin_deg: get(&mut r, &lat("DF176 LaFO"))?,
        lon_false_origin_deg: get(&mut r, &lon("DF177 LoFO"))?,
        lat_sp1_deg: get(&mut r, &lat("DF178 LaSP1"))?,
        lat_sp2_deg: get(&mut r, &lat("DF179 LaSP2"))?,
        easting_false_origin_m: get(&mut r, &est("DF180 EFO"))?,
        northing_false_origin_m: get(&mut r, &nord("DF181 NFO"))?,
    })
}

/// 1027 : projection oblique de Mercator.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub struct ObliqueMercator1027 {
    /// DF147.
    pub system_id: u8,
    /// DF170 : type de projection (6 bits).
    pub projection_type: u8,
    /// DF182 : indicateur de redressement.
    pub rectification: bool,
    /// DF183/184 : centre de la projection (degrés).
    pub lat_center_deg: f64,
    pub lon_center_deg: f64,
    /// DF185 : azimut de la ligne initiale (degrés, 0 à 360).
    pub azimuth_deg: f64,
    /// DF186 : écart entre grille redressée et grille oblique (degrés).
    pub diff_arsg_deg: f64,
    /// DF187 : facteur d'échelle sur la ligne initiale, en ppm (1 000 000 = 1).
    pub scale_ppm: f64,
    /// DF188/189 : coordonnées du centre (m).
    pub easting_center_m: f64,
    pub northing_center_m: f64,
}

/// Charge utile 1027 (sans tramage).
pub fn encode_1027(m: &ObliqueMercator1027) -> Res<Vec<u8>> {
    let mut w = BitWriter::new();
    w.u(MSG_PROJECTION_OM as u64, 12);
    put_uint(&mut w, "DF147", m.system_id as u64, 8)?;
    put_uint(&mut w, "DF170", m.projection_type as u64, 6)?;
    w.bool(m.rectification);
    put(&mut w, &lat("DF183 LaPC"), m.lat_center_deg)?;
    put(&mut w, &lon("DF184 LoPC"), m.lon_center_deg)?;
    put(&mut w, &DF185, m.azimuth_deg)?;
    put(&mut w, &DF186, m.diff_arsg_deg)?;
    put(&mut w, &echelle("DF187 SIL"), m.scale_ppm)?;
    put(&mut w, &est("DF188 EPC"), m.easting_center_m)?;
    put(&mut w, &nord("DF189 NPC"), m.northing_center_m)?;
    Ok(w.into_bytes())
}

/// Décode une charge utile 1027.
pub fn decode_1027(payload: &[u8]) -> Res<ObliqueMercator1027> {
    let mut r = BitReader::new(payload);
    entete(&mut r, MSG_PROJECTION_OM)?;
    Ok(ObliqueMercator1027 {
        system_id: get_uint(&mut r, 8)? as u8,
        projection_type: get_uint(&mut r, 6)? as u8,
        rectification: get_uint(&mut r, 1)? == 1,
        lat_center_deg: get(&mut r, &lat("DF183 LaPC"))?,
        lon_center_deg: get(&mut r, &lon("DF184 LoPC"))?,
        azimuth_deg: get(&mut r, &DF185)?,
        diff_arsg_deg: get(&mut r, &DF186)?,
        scale_ppm: get(&mut r, &echelle("DF187 SIL"))?,
        easting_center_m: get(&mut r, &est("DF188 EPC"))?,
        northing_center_m: get(&mut r, &nord("DF189 NPC"))?,
    })
}

/// Un message de transformation décodé.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
pub enum TransfoMessage {
    Helmert(Helmert1021),
    Residuals(Box<Residuals1023>),
    Projection(Projection1025),
    Lcc2sp(Lcc2sp1026),
    ObliqueMercator(ObliqueMercator1027),
}

/// Décode n'importe lequel des messages de ce module ; `MauvaisType` pour les autres.
pub fn decode_transfo(payload: &[u8]) -> Res<TransfoMessage> {
    let t = BitReader::new(payload).u(12).ok_or(TransfoError::Tronque)? as u16;
    Ok(match t {
        MSG_HELMERT => TransfoMessage::Helmert(decode_1021(payload)?),
        MSG_RESIDUS_ELLIPSOIDAUX => TransfoMessage::Residuals(Box::new(decode_1023(payload)?)),
        MSG_PROJECTION => TransfoMessage::Projection(decode_1025(payload)?),
        MSG_PROJECTION_LCC2SP => TransfoMessage::Lcc2sp(decode_1026(payload)?),
        MSG_PROJECTION_OM => TransfoMessage::ObliqueMercator(decode_1027(payload)?),
        t => return Err(TransfoError::MauvaisType(t)),
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::frame::encode_frame;
    use rtcm_rs::{Message, MessageBuilder, MessageFrame};

    fn helmert() -> Helmert1021 {
        Helmert1021 {
            source_name: "ITRF2020".into(),
            target_name: "RGF93 v2b".into(),
            system_id: 3,
            utilized_msgs: 0b10_1000_0000,
            plate_number: 7,
            computation: 1,
            height_indicator: 0,
            validity_lat_deg: 46.0,
            validity_lon_deg: -2.5,
            validity_dlat_deg: 2.0,
            validity_dlon_deg: 3.0,
            dx_m: 0.0549,
            dy_m: -0.0518,
            dz_m: -0.1009,
            r1_arcsec: 0.003_001_14,
            r2_arcsec: 0.018_130_6,
            r3_arcsec: -0.029_331_08,
            ds_ppm: 0.003_46,
            source_a_m: Some(6_378_137.0),
            source_b_m: Some(6_356_752.314),
            target_a_m: Some(6_378_137.0),
            target_b_m: None,
            hor_quality: 1,
            ver_quality: 2,
        }
    }

    fn residus() -> Residuals1023 {
        let mut points = [GridResidual::default(); POINTS_GRILLE];
        for (i, p) in points.iter_mut().enumerate() {
            let k = i as f64 - 7.5;
            p.dlat_arcsec = k * 0.000_99;
            p.dlon_arcsec = -k * 0.000_51;
            p.dh_m = k * 0.0313;
        }
        Residuals1023 {
            system_id: 3,
            horizontal_shift: false,
            vertical_shift: true,
            origin_lat_deg: 45.25,
            origin_lon_deg: 5.5,
            spacing_lat_deg: 0.25,
            spacing_lon_deg: 1.0 / 3.0,
            mean_dlat_arcsec: -0.042,
            mean_dlon_arcsec: 0.127,
            mean_dh_m: -50.53,
            points,
            hor_interp: 0,
            ver_interp: 1,
            hor_quality: 0,
            ver_quality: 3,
            mjd: 61_354,
        }
    }

    fn lambert93() -> Lcc2sp1026 {
        Lcc2sp1026 {
            system_id: 3,
            projection_type: 4,
            lat_false_origin_deg: 46.5,
            lon_false_origin_deg: 3.0,
            lat_sp1_deg: 49.0,
            lat_sp2_deg: 44.0,
            easting_false_origin_m: 700_000.0,
            northing_false_origin_m: 6_600_000.0,
        }
    }

    fn utm31() -> Projection1025 {
        Projection1025 {
            system_id: 3,
            projection_type: 1,
            lat_origin_deg: 0.0,
            lon_origin_deg: 3.0,
            scale_ppm: 999_600.0,
            false_easting_m: 500_000.0,
            false_northing_m: 0.0,
        }
    }

    fn om() -> ObliqueMercator1027 {
        ObliqueMercator1027 {
            system_id: 3,
            projection_type: 7,
            rectification: true,
            lat_center_deg: 46.952_405_555,
            lon_center_deg: 7.439_583_333,
            azimuth_deg: 90.0,
            diff_arsg_deg: -0.25,
            scale_ppm: 1_000_000.0,
            easting_center_m: 2_600_000.0,
            northing_center_m: -1_200_000.0,
        }
    }

    fn proche(a: f64, b: f64, tol: f64) -> bool {
        (a - b).abs() <= tol
    }

    /// Encodage → décodage → réencodage : mêmes octets ; valeurs à la résolution près.
    #[test]
    fn aller_retour_bit_a_bit() {
        let m = helmert();
        let p = encode_1021(&m).unwrap();
        let d = decode_1021(&p).unwrap();
        assert_eq!(encode_1021(&d).unwrap(), p);
        assert_eq!(
            (d.source_name.as_str(), d.target_name.as_str()),
            ("ITRF2020", "RGF93 v2b")
        );
        assert!(proche(d.dx_m, 0.055, 1e-12) && proche(d.dz_m, -0.101, 1e-12));
        assert!(proche(d.r3_arcsec, m.r3_arcsec, 1e-5));
        assert!(proche(d.ds_ppm, m.ds_ppm, 5e-6));
        assert_eq!(
            d.source_b_m.map(|b| (b * 1000.0).round()),
            Some(6_356_752_314.0)
        );
        assert_eq!(d.target_b_m, None);

        let m = residus();
        let p = encode_1023(&m).unwrap();
        let d = decode_1023(&p).unwrap();
        assert_eq!(encode_1023(&d).unwrap(), p);
        assert!(proche(d.spacing_lon_deg, 1.0 / 3.0, 0.25 / 3600.0));
        assert!(proche(d.points[15].dh_m, 7.5 * 0.0313, 5.01e-4));
        assert!(proche(d.mean_dh_m, -50.53, 1e-9));
        assert_eq!(d.mjd, 61_354);

        let p = encode_1025(&utm31()).unwrap();
        assert_eq!(encode_1025(&decode_1025(&p).unwrap()).unwrap(), p);
        let p = encode_1026(&lambert93()).unwrap();
        let d = decode_1026(&p).unwrap();
        assert_eq!(encode_1026(&d).unwrap(), p);
        assert!(proche(d.lat_false_origin_deg, 46.5, 1.1e-8));
        assert!(proche(d.northing_false_origin_m, 6_600_000.0, 1e-6));
        let p = encode_1027(&om()).unwrap();
        assert_eq!(encode_1027(&decode_1027(&p).unwrap()).unwrap(), p);

        assert!(matches!(
            decode_transfo(&encode_1026(&lambert93()).unwrap()),
            Ok(TransfoMessage::Lcc2sp(_))
        ));
        assert_eq!(
            decode_1021(&encode_1026(&lambert93()).unwrap()),
            Err(TransfoError::MauvaisType(1026))
        );
    }

    /// Longueurs attendues d'après la liste des champs (somme des largeurs, arrondie à l'octet).
    #[test]
    fn longueurs() {
        let bits_1021: usize = 12
            + (5 + 8 * 8)
            + (5 + 8 * 9)
            + 8
            + 10
            + 5
            + 4
            + 2
            + 19
            + 20
            + 14
            + 14
            + 3 * 23
            + 3 * 32
            + 25
            + 24
            + 25
            + 24
            + 25
            + 3
            + 3;
        assert_eq!(
            encode_1021(&helmert()).unwrap().len(),
            bits_1021.div_ceil(8)
        );
        let bits_1023: usize =
            12 + 8 + 1 + 1 + 21 + 22 + 12 + 12 + 8 + 8 + 15 + 16 * 27 + 2 + 2 + 3 + 3 + 16;
        assert_eq!(
            encode_1023(&residus()).unwrap().len(),
            bits_1023.div_ceil(8)
        );
        let bits_1026: usize = 12 + 8 + 6 + 34 + 35 + 34 + 34 + 36 + 35;
        assert_eq!(
            encode_1026(&lambert93()).unwrap().len(),
            bits_1026.div_ceil(8)
        );
    }

    #[test]
    fn hors_plage_refuse() {
        let mut m = helmert();
        m.dx_m = 4194.304; // int23 à 1 mm : ±4194,303 m
        assert!(matches!(
            encode_1021(&m),
            Err(TransfoError::HorsPlage {
                champ: "DF156 dX",
                ..
            })
        ));
        let mut m = helmert();
        m.validity_lat_deg = 90.001;
        assert!(encode_1021(&m).is_err());
        let mut m = helmert();
        m.validity_dlat_deg = -1.0;
        assert!(encode_1021(&m).is_err());
        let mut m = helmert();
        m.validity_dlat_deg = 9.11; // uint14 à 2″ : 9,1017° au plus
        assert!(encode_1021(&m).is_err());
        let mut m = helmert();
        m.ds_ppm = f64::NAN;
        assert!(matches!(encode_1021(&m), Err(TransfoError::NonFini { .. })));
        let mut m = helmert();
        m.source_a_m = Some(6_369_999.0);
        assert!(encode_1021(&m).is_err());
        let mut m = helmert();
        m.source_a_m = Some(6_370_000.0); // brut 0 réservé à « non utilisé »
        assert!(encode_1021(&m).is_err());
        let mut m = helmert();
        m.plate_number = 32;
        assert!(matches!(
            encode_1021(&m),
            Err(TransfoError::EntierTropGrand { champ: "DF149", .. })
        ));
        let mut m = helmert();
        m.utilized_msgs = 1024;
        assert!(encode_1021(&m).is_err());
        let mut m = helmert();
        m.source_name = "N".repeat(32);
        assert!(matches!(
            encode_1021(&m),
            Err(TransfoError::NomInvalide { .. })
        ));
        m.source_name = "Repère €".into();
        assert!(encode_1021(&m).is_err());

        let mut m = residus();
        m.points[3].dh_m = 0.256; // int9 à 1 mm : ±0,255 m
        assert!(encode_1023(&m).is_err());
        let mut m = residus();
        m.mean_dlat_arcsec = 0.128;
        assert!(encode_1023(&m).is_err());
        let mut m = residus();
        m.mean_dh_m = 163.84;
        assert!(encode_1023(&m).is_err());

        let mut m = lambert93();
        m.easting_false_origin_m = -1.0;
        assert!(encode_1026(&m).is_err());
        let mut m = lambert93();
        m.lat_sp1_deg = 91.0;
        assert!(encode_1026(&m).is_err());
        let mut m = lambert93();
        m.projection_type = 64;
        assert!(encode_1026(&m).is_err());
        let mut m = utm31();
        m.scale_ppm = 992_999.0;
        assert!(encode_1025(&m).is_err());
        let mut m = om();
        m.azimuth_deg = 360.5;
        assert!(encode_1027(&m).is_err());
    }

    #[test]
    fn tronque() {
        let p = encode_1021(&helmert()).unwrap();
        for n in [0, 1, 5, p.len() - 2] {
            assert_eq!(decode_1021(&p[..n]), Err(TransfoError::Tronque), "{n}");
        }
        let p = encode_1023(&residus()).unwrap();
        assert_eq!(decode_1023(&p[..p.len() - 2]), Err(TransfoError::Tronque));
    }

    /// Même invariant que la cible de fuzzing `rtcm_transfo`, sur des charges pseudo-aléatoires :
    /// jamais de panique, et un message décodé puis réencodé se relit à l'identique.
    #[test]
    fn charges_arbitraires() {
        let mut x: u64 = 0x9E37_79B9_7F4A_7C15;
        let mut alea = || {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            x
        };
        let mut relus = 0;
        for i in 0..20_000 {
            let t = [1021u64, 1023, 1025, 1026, 1027][i % 5];
            let n = (alea() % 90) as usize;
            let mut w = BitWriter::new();
            w.u(t, 12);
            for _ in 0..n {
                w.u(alea() & 0xFF, 8);
            }
            let p = w.into_bytes();
            let Ok(m) = decode_transfo(&p) else {
                continue;
            };
            let e = match &m {
                TransfoMessage::Helmert(m) => encode_1021(m),
                TransfoMessage::Residuals(m) => encode_1023(m),
                TransfoMessage::Projection(m) => encode_1025(m),
                TransfoMessage::Lcc2sp(m) => encode_1026(m),
                TransfoMessage::ObliqueMercator(m) => encode_1027(m),
            };
            if let Ok(e) = e {
                assert_eq!(decode_transfo(&e).unwrap(), m);
                relus += 1;
            }
        }
        assert!(relus > 1000, "{relus}");
    }

    fn rtcm_rs_lit(payload: &[u8]) -> Message {
        let frame = encode_frame(payload);
        match MessageFrame::new(&frame) {
            Ok(f) => f.get_message(),
            Err(e) => panic!("rtcm-rs refuse la trame : {e:?}"),
        }
    }

    fn rtcm_rs_ecrit(m: &Message) -> Vec<u8> {
        let mut b = MessageBuilder::new();
        let frame = b.build_message(m).unwrap().to_vec();
        let mut f = crate::frame::Framer::new();
        f.push(&frame);
        f.next_frame().unwrap().payload().to_vec()
    }

    /// Vérification croisée avec rtcm-rs (implémentation indépendante) : il décode nos trames,
    /// et ses trames, décodées ici puis réencodées, redonnent les mêmes octets.
    #[test]
    fn croisement_rtcm_rs_1021() {
        let m = helmert();
        let p = encode_1021(&m).unwrap();
        let Message::Msg1021(d) = rtcm_rs_lit(&p) else {
            panic!("rtcm-rs ne lit pas le 1021");
        };
        assert_eq!(d.source_name_str.chars().collect::<String>(), "ITRF2020");
        assert_eq!(d.target_name_str.chars().collect::<String>(), "RGF93 v2b");
        assert_eq!(
            (d.system_id, d.utilized_trans_msg_ind, d.plate_number),
            (3, 0b10_1000_0000, 7)
        );
        assert_eq!((d.computation_ind, d.height_ind), (1, 0));
        assert!(proche(d.phi_v_asec as f64, 46.0 * 3600.0, 1e-6));
        assert!(proche(d.lambda_v_asec as f64, -2.5 * 3600.0, 1e-6));
        assert_eq!(d.delta_phi_v_asec, Some(7200.0));
        assert_eq!(d.delta_lambda_v_asec, Some(10800.0));
        assert!(proche(d.dx_m, 0.055, 1e-9) && proche(d.dy_m, -0.052, 1e-9));
        assert!(proche(d.r_1_asec, m.r1_arcsec, 1e-5));
        assert!(proche(d.r_2_asec, m.r2_arcsec, 1e-5));
        assert!(proche(d.r_3_asec, m.r3_arcsec, 1e-5));
        assert!(proche(d.ds_ppm, m.ds_ppm, 5e-6));
        assert!(proche(d.a_s_m.unwrap(), 6_378_137.0, 1e-6));
        assert!(proche(d.b_s_m.unwrap(), 6_356_752.314, 1e-6));
        assert_eq!(d.b_t_m, None);
        assert_eq!(
            (d.hor_hel_mol_quality_ind, d.ver_hel_mol_quality_ind),
            (1, 2)
        );
        // Sens inverse : rtcm-rs encode, on décode.
        let back = rtcm_rs_ecrit(&Message::Msg1021(d));
        assert_eq!(back, p);
        assert_eq!(decode_1021(&back).unwrap(), decode_1021(&p).unwrap());
    }

    #[test]
    fn croisement_rtcm_rs_1023() {
        let m = residus();
        let p = encode_1023(&m).unwrap();
        let Message::Msg1023(d) = rtcm_rs_lit(&p) else {
            panic!("rtcm-rs ne lit pas le 1023");
        };
        assert_eq!(d.system_id, 3);
        assert_eq!((d.hor_shift_flag, d.ver_shift_flag), (0, 1));
        assert!(proche(d.phi_0_asec, 45.25 * 3600.0, 1e-6));
        assert!(proche(d.lambda_0_asec, 5.5 * 3600.0, 1e-6));
        assert_eq!(d.delta_phi_asec, Some(900.0));
        assert_eq!(d.delta_lambda_asec, Some(1200.0));
        assert!(proche(d.mean_delta_phi_asec as f64, -0.042, 1e-6));
        assert!(proche(d.mean_delta_lambda_asec as f64, 0.127, 1e-6));
        assert!(proche(d.mean_delta_h_m as f64, -50.53, 1e-4));
        for (g, w) in d.grid.iter().zip(m.points.iter()) {
            assert!(proche(g.delta_phi_asec as f64, w.dlat_arcsec, 1.51e-5));
            assert!(proche(g.delta_lambda_asec as f64, w.dlon_arcsec, 1.51e-5));
            assert!(proche(g.delta_h_m as f64, w.dh_m, 5.01e-4));
        }
        assert_eq!((d.hor_interp_ind, d.ver_interp_ind), (0, 1));
        assert_eq!((d.hor_grid_quality_ind, d.ver_grid_quality_ind), (0, 3));
        assert_eq!(d.modified_julian_day_number, 61_354);
        let back = rtcm_rs_ecrit(&Message::Msg1023(d));
        assert_eq!(back, p);
    }

    #[test]
    fn croisement_rtcm_rs_1025_1026_1027() {
        let p = encode_1025(&utm31()).unwrap();
        let Message::Msg1025(d) = rtcm_rs_lit(&p) else {
            panic!("rtcm-rs ne lit pas le 1025");
        };
        assert_eq!((d.system_id, d.projection_type_ind), (3, 1));
        assert!(proche(d.lo_no_deg, 3.0, 1.1e-8));
        assert!(proche(d.sno_ppm, 999_600.0, 1e-6));
        assert!(proche(d.fe_m, 500_000.0, 1e-6));
        assert_eq!(rtcm_rs_ecrit(&Message::Msg1025(d)), p);

        let p = encode_1026(&lambert93()).unwrap();
        let Message::Msg1026(d) = rtcm_rs_lit(&p) else {
            panic!("rtcm-rs ne lit pas le 1026");
        };
        assert_eq!((d.system_id, d.projection_type_ind), (3, 4));
        assert!(proche(d.la_fo_deg, 46.5, 1.1e-8));
        assert!(proche(d.lo_fo_deg, 3.0, 1.1e-8));
        assert!(proche(d.la_sp1_deg, 49.0, 1.1e-8));
        assert!(proche(d.la_sp2_deg, 44.0, 1.1e-8));
        assert!(proche(d.efo_m, 700_000.0, 1e-6));
        assert!(proche(d.nfo_m, 6_600_000.0, 1e-6));
        assert_eq!(rtcm_rs_ecrit(&Message::Msg1026(d)), p);

        let m = om();
        let p = encode_1027(&m).unwrap();
        let Message::Msg1027(d) = rtcm_rs_lit(&p) else {
            panic!("rtcm-rs ne lit pas le 1027");
        };
        assert_eq!(
            (d.system_id, d.projection_type_ind, d.rectification_flag),
            (3, 7, 1)
        );
        assert!(proche(d.la_pc_deg, m.lat_center_deg, 1.1e-8));
        assert!(proche(d.az_il_deg, 90.0, 1.1e-8));
        assert!(proche(d.diff_arsg_deg, -0.25, 1.1e-8));
        assert!(proche(d.sil_ppm, 1_000_000.0, 1e-6));
        assert!(proche(d.npc_m, -1_200_000.0, 1e-6));
        assert_eq!(rtcm_rs_ecrit(&Message::Msg1027(d)), p);
    }
}

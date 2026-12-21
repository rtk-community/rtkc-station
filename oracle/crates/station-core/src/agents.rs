//! Agents de la station (6/11 ; demande du propriétaire : « IA interne avec plusieurs agents pour
//! le contrôle et le suivi sans avoir recours à une IA externe payante, en corrélation avec le
//! hub »).
//!
//! Six agents travaillent sur la station même, toutes les 30 s, sans réseau ni modèle externe :
//!
//! - **Signal** : satellites par constellation et C/N0 par bande. Il apprend le ciel de l'antenne
//!   par créneau de jour sidéral (la géométrie GPS revient toutes les 23 h 56 min 4 s) et compare
//!   le moment présent au même ciel les jours précédents ; avant d'avoir appris, il ne repère que
//!   les ruptures brusques (dix dernières minutes contre les deux heures d'avant).
//! - **Flux** : récepteur muet ou qui décroche en rafale, latence, casters qui refusent les
//!   identifiants, point de montage occupé ou inconnu, caster injoignable, sorties locales.
//! - **Matériel** : température avec prévision (régression sur 30 min), alimentation, disque avec
//!   date de remplissage prévue, mémoire de la station (fuite), processeur, horloge.
//! - **Position** : écart entre la position fixe du récepteur et la position déclarée, changement
//!   de cette position fixe, verdict du contrôle de position du hub.
//! - **Enregistrements** : RINEX et RTCM en écriture, envois en échec.
//! - **Coordinateur** : rapproche les constats des autres agents en diagnostics (cause la plus
//!   probable, confiance, indices, gestes conseillés), en tenant compte des groupes d'antenne et
//!   du contexte du réseau rendu par le hub (`/station/fleet-context`) : un constat vu au même
//!   moment sur plusieurs bases a une cause extérieure (constellation, ionosphère, caster), pas une
//!   panne de cette station.
//!
//! Les agents **conseillent** : aucun geste n'est fait à leur place. Un diagnostic est levé après
//! deux pas consécutifs (1 min) et résolu après trois pas sans lui ; levées et résolutions partent
//! par les alertes envoyées (`notify`) et vers le hub dans la télémétrie (classe, famille, niveau,
//! confiance ; jamais d'adresse ni de coordonnée). L'apprentissage du ciel est gardé dans
//! `agents.json` (dossier d'état) et survit aux redémarrages.

use crate::sync::Recover;
use std::collections::{BTreeMap, BTreeSet, HashMap, VecDeque};
use std::path::{Path, PathBuf};
use std::sync::{Arc, LazyLock, Mutex};
use std::time::Duration;

use serde::{Deserialize, Serialize};
use serde_json::{json, Value};

use crate::state::{now_ms, Shared};

pub const STEP_S: u64 = 30;
pub const LEARNED_FILE: &str = "agents.json";
/// Jour sidéral (s) : la constellation GPS repasse au même endroit du ciel.
pub const SIDEREAL_DAY_S: f64 = 86_164.090_5;
/// Créneaux de jour sidéral (15 min chacun).
pub const SLOTS: usize = 96;
/// Jours appris dans un créneau avant de le juger.
pub const SLOT_READY_DAYS: u32 = 3;
const SHORT_KEEP_MS: i64 = 3 * 3_600_000;
const SLOW_KEEP_MS: i64 = 24 * 3_600_000;
const SLOW_EVERY_MS: i64 = 300_000;
const RAISE_AFTER: u32 = 2;
const RESOLVE_AFTER: u32 = 3;
const EVENTS_MAX: usize = 200;

// ---------------------------------------------------------------------------------------------
// Observation (ce que les agents voient à un pas)

#[derive(Debug, Clone, Default)]
pub struct Obs {
    pub t_ms: i64,
    pub host: HostObs,
    pub chains: Vec<ChainObs>,
    pub hub: HubObs,
}

#[derive(Debug, Clone, Default)]
pub struct HostObs {
    pub temp_c: Option<f32>,
    pub power: Vec<String>,
    pub disk_used_pct: Option<f32>,
    pub cpu_pct: Option<f32>,
    pub rss_mb: Option<f32>,
    pub clock_synced: Option<bool>,
}

#[derive(Debug, Clone, Default)]
pub struct ChainObs {
    pub id: String,
    pub group: Option<String>,
    pub suspended: bool,
    /// `connecting`, `receiving`, `silent`, `error`, `maintenance`…
    pub input_state: Option<String>,
    pub input_connections: u64,
    pub last_frame_age_s: Option<f64>,
    /// Satellites par constellation.
    pub sats: BTreeMap<String, usize>,
    /// C/N0 moyen par bande (`1`, `2`, `5`, `6`, `7`), satellites au-dessus de 15° quand
    /// l'élévation est connue.
    pub cn0: BTreeMap<String, f64>,
    pub latency_ms: Option<i64>,
    pub receiver_offset_m: Option<f64>,
    pub autonomous_position: Option<crate::autonomous::AutonomousView>,
    pub outputs: Vec<OutObs>,
}

#[derive(Debug, Clone, Default)]
pub struct OutObs {
    pub kind: String,
    pub label: String,
    pub host: Option<String>,
    pub state: String,
    pub last_error: Option<String>,
}

#[derive(Debug, Clone, Default)]
pub struct HubObs {
    pub configured: bool,
    pub linked: Option<bool>,
    /// Contexte du réseau rendu par le hub (absent : hub sans cette fonction ou pas encore lu).
    pub fleet: Option<FleetContext>,
    /// Verdict du contrôle de position du hub (`ok`, `moved`, `ambiguous`, `unknown`).
    pub position_verdict: Option<String>,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize, PartialEq)]
pub struct FleetContext {
    /// Bases qui rendent leurs agents au hub (fenêtre de 15 min).
    #[serde(default)]
    pub reporting: u32,
    #[serde(default)]
    pub events: Vec<FleetEvent>,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize, PartialEq)]
pub struct FleetEvent {
    pub family: String,
    pub count: u32,
    pub total: u32,
    #[serde(default)]
    pub label: String,
    #[serde(default)]
    pub cause: String,
    #[serde(default)]
    pub since_utc: Option<String>,
    /// Cette station fait partie des bases touchées.
    #[serde(default)]
    pub includes_you: bool,
}

// ---------------------------------------------------------------------------------------------
// Constats et diagnostics

#[derive(Debug, Clone, Serialize, PartialEq)]
pub struct Finding {
    pub agent: &'static str,
    pub class: String,
    pub chain: Option<String>,
    pub level: &'static str,
    pub text: String,
}

#[derive(Debug, Clone, Serialize)]
pub struct Diagnosis {
    /// Clé stable (classe et chaîne) pour l'hystérésis.
    pub key: String,
    pub class: String,
    /// Famille partagée avec le hub (`signal.cn0`, `flux.caster`…).
    pub family: String,
    pub title: String,
    pub cause: String,
    pub level: &'static str,
    pub confidence: f64,
    pub agents: Vec<&'static str>,
    pub chains: Vec<String>,
    pub evidence: Vec<String>,
    pub actions: Vec<String>,
    /// `local` (propre à cette station), `commun` (vu sur d'autres bases), `inconnu` (pas de
    /// contexte du réseau).
    pub scope: &'static str,
    pub fleet: Option<String>,
    pub since_utc: Option<String>,
}

fn level_rank(l: &str) -> u8 {
    match l {
        "critical" => 3,
        "warning" => 2,
        "info" => 1,
        _ => 0,
    }
}

/// Famille d'une classe : ce que le hub compare d'une base à l'autre.
pub fn family_of(class: &str) -> String {
    let (head, arg) = class
        .split_once(':')
        .map_or((class, None), |(h, a)| (h, Some(a)));
    let fam = match head {
        "signal.sats_low" | "signal.sats_drop" => "signal.sats",
        "signal.cn0_low" | "signal.cn0_drop" | "diag.antenna" | "diag.antenna_group" => {
            "signal.cn0"
        }
        "signal.band_drop" | "diag.interference" => "signal.band",
        "signal.sys_missing" | "diag.constellation" => "signal.sys",
        "flux.caster_auth" | "flux.caster_mount" | "flux.caster_mount_taken" => {
            "flux.caster_refused"
        }
        "flux.caster_unreachable" | "flux.dns" | "diag.casters" => "flux.caster",
        "diag.internet" => "flux.internet",
        "flux.receiver_silent"
        | "flux.input_down"
        | "flux.input_flapping"
        | "diag.receiver_down"
        | "diag.receiver_silent"
        | "diag.receiver_flapping" => "flux.receiver",
        "flux.latency" | "diag.latency" => "flux.latency",
        "materiel.undervoltage"
        | "materiel.undervoltage_past"
        | "materiel.throttled"
        | "diag.power" => "materiel.power",
        "materiel.temp_rising" | "diag.heat" => "materiel.temp",
        "materiel.disk_forecast" | "diag.disk" => "materiel.disk",
        "position.autonomous_offset"
        | "position.receiver_offset"
        | "position.fix_changed"
        | "position.hub_moved"
        | "diag.position" => "position",
        h => h,
    };
    match arg {
        Some(a) if matches!(fam, "signal.sys" | "signal.band") => format!("{fam}:{a}"),
        _ => fam.to_string(),
    }
}

/// Un diagnostic qui redit une alerte de la surveillance (même symptôme, même geste) n'est pas
/// envoyé une seconde fois au téléphone ; il reste dans la page et part au hub. Les diagnostics
/// qui ajoutent une cause, une prévision ou un rapprochement sont envoyés.
pub fn notified(class: &str) -> bool {
    !matches!(
        class,
        "flux.caster_auth"
            | "flux.caster_mount"
            | "flux.caster_mount_taken"
            | "diag.clock"
            | "diag.position"
            | "diag.power_past"
            | "diag.receiver_down"
            | "diag.receiver_silent"
            | "diag.cpu"
            | "diag.records"
    )
}

/// Nom d'une bande (premier caractère du code de signal RINEX).
pub fn band_name(b: &str) -> &'static str {
    match b {
        "1" => "L1/E1/B1",
        "2" => "L2/B1-2",
        "5" => "L5/E5a",
        "6" => "E6/B3/L6",
        "7" => "E5b/B2b",
        "8" => "E5ab",
        _ => "autre bande",
    }
}

pub fn sys_name(s: &str) -> &'static str {
    match s {
        "G" => "GPS",
        "R" => "GLONASS",
        "E" => "Galileo",
        "C" => "BeiDou",
        "J" => "QZSS",
        "S" => "SBAS",
        "I" => "NavIC",
        _ => "constellation inconnue",
    }
}

// ---------------------------------------------------------------------------------------------
// Mémoire : créneaux de jour sidéral (appris) et fenêtres courtes

/// Statistique d'un créneau : moyenne et variance exponentielles des moyennes journalières.
#[derive(Debug, Clone, Copy, Default, Serialize, Deserialize, PartialEq)]
pub struct SlotStat {
    pub days: u32,
    pub mean: f64,
    pub var: f64,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct SlotBank {
    pub slots: Vec<SlotStat>,
    /// Créneau en cours : (indice, numéro de jour sidéral, somme, nombre).
    #[serde(default)]
    pub cur: Option<(usize, i64, f64, u32)>,
}

pub fn sidereal(t_ms: i64) -> (i64, usize) {
    let s = t_ms as f64 / 1000.0;
    let day = (s / SIDEREAL_DAY_S).floor();
    let frac = s - day * SIDEREAL_DAY_S;
    let k = ((frac / SIDEREAL_DAY_S) * SLOTS as f64).floor() as usize;
    (day as i64, k.min(SLOTS - 1))
}

impl SlotBank {
    pub fn push(&mut self, t_ms: i64, x: f64) {
        if self.slots.len() != SLOTS {
            self.slots = vec![SlotStat::default(); SLOTS];
        }
        let (day, k) = sidereal(t_ms);
        match &mut self.cur {
            Some((ck, cd, sum, n)) if *ck == k && *cd == day => {
                *sum += x;
                *n += 1;
            }
            _ => {
                self.commit();
                self.cur = Some((k, day, x, 1));
            }
        }
    }

    /// Range la moyenne du créneau écoulé (au moins 10 relevés, soit 5 min).
    fn commit(&mut self) {
        let Some((k, _, sum, n)) = self.cur.take() else {
            return;
        };
        if n < 10 || k >= self.slots.len() {
            return;
        }
        let x = sum / n as f64;
        let s = &mut self.slots[k];
        if s.days == 0 {
            *s = SlotStat {
                days: 1,
                mean: x,
                var: 0.0,
            };
            return;
        }
        // Moyenne exponentielle sur une semaine environ.
        let a = 1.0 / f64::from((s.days + 1).min(7));
        let d = x - s.mean;
        s.mean += a * d;
        s.var = (1.0 - a) * (s.var + a * d * d);
        s.days = s.days.saturating_add(1);
    }

    pub fn expected(&self, t_ms: i64) -> Option<SlotStat> {
        let (_, k) = sidereal(t_ms);
        self.slots
            .get(k)
            .copied()
            .filter(|s| s.days >= SLOT_READY_DAYS)
    }

    pub fn ready_ratio(&self) -> f64 {
        if self.slots.is_empty() {
            return 0.0;
        }
        self.slots
            .iter()
            .filter(|s| s.days >= SLOT_READY_DAYS)
            .count() as f64
            / self.slots.len() as f64
    }
}

#[derive(Debug, Clone, Default)]
pub struct Window {
    pub pts: VecDeque<(i64, f64)>,
}

impl Window {
    pub fn push(&mut self, t: i64, x: f64, keep_ms: i64) {
        self.pts.push_back((t, x));
        while self.pts.front().is_some_and(|(t0, _)| *t0 < t - keep_ms) {
            self.pts.pop_front();
        }
    }

    fn between(&self, a: i64, b: i64) -> Vec<f64> {
        self.pts
            .iter()
            .filter(|(t, _)| *t >= a && *t < b)
            .map(|(_, x)| *x)
            .collect()
    }

    pub fn mean_between(&self, a: i64, b: i64, min_n: usize) -> Option<f64> {
        let v = self.between(a, b);
        (v.len() >= min_n).then(|| v.iter().sum::<f64>() / v.len() as f64)
    }

    pub fn median_between(&self, a: i64, b: i64, min_n: usize) -> Option<f64> {
        let mut v = self.between(a, b);
        if v.len() < min_n {
            return None;
        }
        v.sort_by(|x, y| x.partial_cmp(y).unwrap_or(std::cmp::Ordering::Equal));
        Some(v[v.len() / 2])
    }

    /// Pente (unités par heure) et R² d'une régression linéaire sur `[a, b)`.
    pub fn slope_per_h(&self, a: i64, b: i64, min_n: usize) -> Option<(f64, f64)> {
        let v: Vec<(f64, f64)> = self
            .pts
            .iter()
            .filter(|(t, _)| *t >= a && *t < b)
            .map(|(t, x)| (*t as f64 / 3_600_000.0, *x))
            .collect();
        if v.len() < min_n {
            return None;
        }
        let n = v.len() as f64;
        let (mx, my) = (
            v.iter().map(|p| p.0).sum::<f64>() / n,
            v.iter().map(|p| p.1).sum::<f64>() / n,
        );
        let sxx: f64 = v.iter().map(|p| (p.0 - mx).powi(2)).sum();
        let sxy: f64 = v.iter().map(|p| (p.0 - mx) * (p.1 - my)).sum();
        let syy: f64 = v.iter().map(|p| (p.1 - my).powi(2)).sum();
        if sxx <= 0.0 {
            return None;
        }
        let k = sxy / sxx;
        let r2 = if syy > 0.0 {
            (sxy * sxy) / (sxx * syy)
        } else {
            1.0
        };
        Some((k, r2))
    }

    pub fn span_ms(&self) -> i64 {
        match (self.pts.front(), self.pts.back()) {
            (Some(a), Some(b)) => b.0 - a.0,
            _ => 0,
        }
    }
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct Learned {
    #[serde(default)]
    pub version: u32,
    #[serde(default)]
    pub banks: BTreeMap<String, SlotBank>,
    #[serde(default)]
    pub saved_utc: Option<String>,
}

#[derive(Debug, Clone, Default)]
struct Hyst {
    seen: u32,
    missing: u32,
    raised: bool,
    since_ms: i64,
    last: Option<Diagnosis>,
}

// ---------------------------------------------------------------------------------------------
// Moteur

/// Récepteur débranché depuis plus longtemps que cela : information « chaîne à retirer ? ».
const ABSENT_LONG_MS: i64 = 6 * 3_600_000;

#[derive(Default)]
pub struct Engine {
    pub learned: Learned,
    short: HashMap<String, Window>,
    slow: HashMap<String, Window>,
    slow_last: HashMap<String, i64>,
    first_bad: HashMap<String, i64>,
    /// Décrochages (passage de « reçoit » à autre chose) dans l'heure, par chaîne.
    drops: HashMap<String, VecDeque<i64>>,
    last_input: HashMap<String, String>,
    /// Début de l'absence du récepteur de chaque chaîne (débranché).
    absent_since: HashMap<String, i64>,
    known_sys: HashMap<String, BTreeSet<String>>,
    last_offset: HashMap<String, (f64, i64)>,
    hyst: BTreeMap<String, Hyst>,
    pub events: VecDeque<Value>,
    pub steps: u64,
    pub last_findings: Vec<Finding>,
}

/// Ce que rend un pas : constats bruts, diagnostics levés, événements (levée, résolution).
#[derive(Debug, Clone, Default)]
pub struct StepOut {
    pub findings: Vec<Finding>,
    pub active: Vec<Diagnosis>,
    pub events: Vec<Value>,
}

impl Engine {
    pub fn with_learned(learned: Learned) -> Self {
        Self {
            learned,
            ..Default::default()
        }
    }

    fn short(&mut self, key: &str, t: i64, x: f64) {
        self.short
            .entry(key.to_string())
            .or_default()
            .push(t, x, SHORT_KEEP_MS);
    }

    fn slow(&mut self, key: &str, t: i64, x: f64) {
        let last = self.slow_last.get(key).copied().unwrap_or(i64::MIN / 2);
        if t - last >= SLOW_EVERY_MS {
            self.slow_last.insert(key.to_string(), t);
            self.slow
                .entry(key.to_string())
                .or_default()
                .push(t, x, SLOW_KEEP_MS);
        }
    }

    fn learn(&mut self, key: &str, t: i64, x: f64) {
        self.learned
            .banks
            .entry(key.to_string())
            .or_default()
            .push(t, x);
    }

    /// Valeur attendue d'un indicateur : le même ciel les jours précédents si le créneau est
    /// appris, sinon les deux heures d'avant (médiane). (attendu, écart type, appris).
    fn expected(&self, key: &str, t: i64) -> Option<(f64, f64, bool)> {
        if let Some(s) = self.learned.banks.get(key).and_then(|b| b.expected(t)) {
            return Some((s.mean, s.var.sqrt(), true));
        }
        self.short
            .get(key)
            .and_then(|w| w.median_between(t - 130 * 60_000, t - 10 * 60_000, 120))
            .map(|m| (m, 0.0, false))
    }

    fn recent(&self, key: &str, t: i64, min: i64) -> Option<f64> {
        self.short
            .get(key)
            .and_then(|w| w.mean_between(t - min * 60_000, t + 1, (min * 2 - 1).max(1) as usize))
    }

    /// Un pas complet : mémorisation, agents, coordinateur, hystérésis.
    pub fn step(&mut self, o: &Obs) -> StepOut {
        self.steps += 1;
        let mut f = Vec::new();
        self.agent_signal(o, &mut f);
        self.agent_flux(o, &mut f);
        self.agent_materiel(o, &mut f);
        self.agent_position(o, &mut f);
        self.agent_records(o, &mut f);
        let diags = coordinate(o, &f);
        let (active, events) = self.hysteresis(o.t_ms, diags);
        self.last_findings = f.clone();
        for e in &events {
            if self.events.len() >= EVENTS_MAX {
                self.events.pop_front();
            }
            self.events.push_back(e.clone());
        }
        StepOut {
            findings: f,
            active,
            events,
        }
    }

    // ---- Agent Signal ----------------------------------------------------------------------
    fn agent_signal(&mut self, o: &Obs, out: &mut Vec<Finding>) {
        let t = o.t_ms;
        for c in &o.chains {
            if c.suspended || c.input_state.as_deref() != Some("receiving") {
                continue;
            }
            let id = c.id.as_str();
            let total: usize = c.sats.values().sum();
            if total == 0 {
                continue;
            }
            let k_sats = format!("{id}|sats");
            self.short(&k_sats, t, total as f64);
            self.learn(&k_sats, t, total as f64);
            // Constellations : zéro enregistré pour celles déjà vues, pour repérer une absence.
            let known = self.known_sys.entry(id.to_string()).or_default();
            for s in c.sats.keys() {
                known.insert(s.clone());
            }
            let known: Vec<String> = known.iter().cloned().collect();
            for s in &known {
                let n = c.sats.get(s).copied().unwrap_or(0) as f64;
                self.short(&format!("{id}|sats:{s}"), t, n);
            }
            if !c.cn0.is_empty() {
                let all = c.cn0.values().sum::<f64>() / c.cn0.len() as f64;
                self.short(&format!("{id}|cn0"), t, all);
                self.learn(&format!("{id}|cn0"), t, all);
                for (b, v) in &c.cn0 {
                    let k = format!("{id}|cn0:{b}");
                    self.short(&k, t, *v);
                    self.learn(&k, t, *v);
                }
            }

            // Satellites.
            if let (Some(now), Some((exp, sd, learned))) =
                (self.recent(&k_sats, t, 10), self.expected(&k_sats, t))
            {
                let drop = exp - now;
                let low = if learned {
                    drop >= (3.0 * sd.max(1.0)).max(0.2 * exp) && drop >= 3.0
                } else {
                    drop >= 0.35 * exp && drop >= 4.0
                };
                if low {
                    out.push(Finding {
                        agent: "signal",
                        class: if learned { "signal.sats_low" } else { "signal.sats_drop" }.into(),
                        chain: Some(id.into()),
                        level: "warning",
                        text: if learned {
                            format!("{now:.0} satellites au lieu de {exp:.0} d'habitude sous ce ciel (même heure sidérale les jours précédents)")
                        } else {
                            format!("{now:.0} satellites sur les 10 dernières minutes contre {exp:.0} les deux heures d'avant")
                        },
                    });
                }
            }

            // C/N0 par bande.
            let mut drops: Vec<(String, f64, bool)> = Vec::new();
            for b in c.cn0.keys() {
                let k = format!("{id}|cn0:{b}");
                if let (Some(now), Some((exp, sd, learned))) =
                    (self.recent(&k, t, 10), self.expected(&k, t))
                {
                    // Appris : le seuil monte avec la variabilité habituelle du créneau.
                    let noise = if learned {
                        (3.0 * sd - 4.0).max(0.0)
                    } else {
                        0.0
                    };
                    drops.push((b.clone(), exp - now - noise, learned));
                }
            }
            if !drops.is_empty() {
                let all_drop = drops.iter().all(|(_, d, _)| *d >= 4.0);
                let mean = drops.iter().map(|d| d.1).sum::<f64>() / drops.len() as f64;
                let learned = drops.iter().all(|d| d.2);
                if all_drop {
                    out.push(Finding {
                        agent: "signal",
                        class: if learned {
                            "signal.cn0_low"
                        } else {
                            "signal.cn0_drop"
                        }
                        .into(),
                        chain: Some(id.into()),
                        level: if mean >= 8.0 { "critical" } else { "warning" },
                        text: format!(
                            "C/N0 en baisse de {mean:.1} dB-Hz sur toutes les bandes ({})",
                            drops
                                .iter()
                                .map(|(b, d, _)| format!("{} −{d:.1}", band_name(b)))
                                .collect::<Vec<_>>()
                                .join(", ")
                        ),
                    });
                } else if drops.len() >= 2 {
                    for (b, d, _) in &drops {
                        let others = drops
                            .iter()
                            .filter(|x| &x.0 != b)
                            .map(|x| x.1)
                            .fold(f64::MIN, f64::max);
                        if *d >= 6.0 && others < 2.0 {
                            out.push(Finding {
                                agent: "signal",
                                class: format!("signal.band_drop:{b}"),
                                chain: Some(id.into()),
                                level: "warning",
                                text: format!(
                                    "C/N0 en baisse de {d:.1} dB-Hz sur la seule bande {} (les autres tiennent)",
                                    band_name(b)
                                ),
                            });
                        }
                    }
                }
            }

            // Constellation disparue : présente (3 satellites ou plus) sur 80 % des relevés des
            // deux heures d'avant, absente depuis 5 minutes.
            for s in &known {
                let k = format!("{id}|sats:{s}");
                let Some(w) = self.short.get(&k) else {
                    continue;
                };
                let before = w.between(t - 130 * 60_000, t - 10 * 60_000);
                let recent = w.between(t - 5 * 60_000, t + 1);
                if before.len() >= 120
                    && recent.len() >= 9
                    && before.iter().filter(|x| **x >= 3.0).count() as f64
                        >= 0.8 * before.len() as f64
                    && recent.iter().all(|x| *x == 0.0)
                {
                    out.push(Finding {
                        agent: "signal",
                        class: format!("signal.sys_missing:{s}"),
                        chain: Some(id.into()),
                        level: "warning",
                        text: format!(
                            "{} absent du flux depuis 5 min (présent les deux heures d'avant)",
                            sys_name(s)
                        ),
                    });
                }
            }
        }
    }

    // ---- Agent Flux ------------------------------------------------------------------------
    fn agent_flux(&mut self, o: &Obs, out: &mut Vec<Finding>) {
        let t = o.t_ms;
        for c in &o.chains {
            if c.suspended {
                continue;
            }
            // Récepteur débranché : en attente, pas une panne. Au-delà de 6 h, une simple
            // information : la chaîne est peut-être restée sur un récepteur qui n'est plus là
            // (chaîne « fantôme » du poste d’essai, 7/11).
            if c.input_state.as_deref() == Some("absent") {
                self.first_bad
                    .retain(|k, _| !k.starts_with(&format!("{}|", c.id)));
                self.last_input.insert(c.id.clone(), "absent".into());
                let since = *self.absent_since.entry(c.id.clone()).or_insert(t);
                if t - since >= ABSENT_LONG_MS {
                    out.push(Finding {
                        agent: "flux",
                        class: "flux.unplugged_long".into(),
                        chain: Some(c.id.clone()),
                        level: "info",
                        text: format!("récepteur débranché depuis {} h", (t - since) / 3_600_000),
                    });
                }
                continue;
            }
            self.absent_since.remove(&c.id);
            let id = c.id.as_str();
            let st = c.input_state.as_deref().unwrap_or("");
            // Entrée coupée depuis plus d'une minute.
            let kd = format!("{id}|input_down");
            if matches!(st, "connecting" | "error") {
                let since = *self.first_bad.entry(kd.clone()).or_insert(t);
                if t - since >= 60_000 {
                    out.push(Finding {
                        agent: "flux",
                        class: "flux.input_down".into(),
                        chain: Some(id.into()),
                        level: "critical",
                        text: format!("récepteur injoignable depuis {} s", (t - since) / 1000),
                    });
                }
            } else {
                self.first_bad.remove(&kd);
            }
            // Relié mais muet.
            let silent = st == "silent"
                || (st == "receiving" && c.last_frame_age_s.is_some_and(|a| a > 15.0));
            let ks = format!("{id}|silent");
            if silent {
                let since = *self.first_bad.entry(ks.clone()).or_insert(t);
                if t - since >= 30_000 {
                    out.push(Finding {
                        agent: "flux",
                        class: "flux.receiver_silent".into(),
                        chain: Some(id.into()),
                        level: "warning",
                        text: format!(
                            "récepteur relié mais muet{}",
                            c.last_frame_age_s
                                .map(|a| format!(" (dernière trame il y a {a:.0} s)"))
                                .unwrap_or_default()
                        ),
                    });
                }
            } else {
                self.first_bad.remove(&ks);
            }
            // Décrochages en rafale (une heure) : passages de « reçoit » à une coupure. Les essais
            // d'ouverture d'un port absent ou refusé ne comptent pas.
            let prev = self.last_input.insert(id.to_string(), st.to_string());
            let q = self.drops.entry(id.to_string()).or_default();
            if prev.as_deref() == Some("receiving")
                && !matches!(st, "receiving" | "maintenance" | "disabled" | "")
            {
                q.push_back(t);
            }
            while q.front().is_some_and(|t0| *t0 < t - 3_600_000) {
                q.pop_front();
            }
            if q.len() >= 6 {
                out.push(Finding {
                    agent: "flux",
                    class: "flux.input_flapping".into(),
                    chain: Some(id.into()),
                    level: "warning",
                    text: format!("{} coupures du récepteur dans l'heure", q.len()),
                });
            }
            // Latence.
            if let Some(l) = c.latency_ms {
                let k = format!("{id}|lat");
                self.short(&k, t, l as f64);
                let now = self
                    .short
                    .get(&k)
                    .and_then(|w| w.median_between(t - 5 * 60_000, t + 1, 9));
                let before = self
                    .short
                    .get(&k)
                    .and_then(|w| w.median_between(t - 130 * 60_000, t - 10 * 60_000, 120));
                if let (Some(n), Some(b)) = (now, before) {
                    if n > 1500.0 && n > 2.5 * b.max(100.0) {
                        out.push(Finding {
                            agent: "flux",
                            class: "flux.latency".into(),
                            chain: Some(id.into()),
                            level: "warning",
                            text: format!("latence du flux {n:.0} ms contre {b:.0} ms d'habitude"),
                        });
                    }
                }
            }
            // Sorties.
            for (i, s) in c.outputs.iter().enumerate() {
                let key = format!("{id}|out{i}");
                let bad = match s.kind.as_str() {
                    "ntrip" => {
                        !matches!(s.state.as_str(), "connected" | "waiting_data" | "disabled")
                    }
                    "rinex" | "file" => false,
                    _ => s.state == "error",
                };
                if !bad {
                    self.first_bad.remove(&key);
                    continue;
                }
                let since = *self.first_bad.entry(key).or_insert(t);
                let dur = (t - since) / 1000;
                let host = s.host.clone().unwrap_or_else(|| s.label.clone());
                let err = s.last_error.clone().unwrap_or_default();
                let el = err.to_lowercase();
                let (class, level, text) = match s.state.as_str() {
                    "auth_refused" => (
                        "flux.caster_auth",
                        "critical",
                        format!("le caster {host} refuse les identifiants"),
                    ),
                    "not_found" => (
                        "flux.caster_mount",
                        "critical",
                        format!("le caster {host} ne connaît pas ce point de montage"),
                    ),
                    "conflict" => (
                        "flux.caster_mount_taken",
                        "critical",
                        format!("le point de montage est déjà alimenté sur {host} (autre source)"),
                    ),
                    _ if s.kind != "ntrip" => (
                        "flux.local_output",
                        "warning",
                        format!("sortie {} en erreur : {err}", s.label),
                    ),
                    _ if dur < 90 => continue,
                    _ if el.contains("dns")
                        || el.contains("resolve")
                        || el.contains("lookup")
                        || el.contains("résolution")
                        || el.contains("name or service") =>
                    {
                        (
                            "flux.dns",
                            "warning",
                            format!("nom du caster {host} introuvable (DNS) depuis {dur} s"),
                        )
                    }
                    _ => (
                        "flux.caster_unreachable",
                        "warning",
                        format!(
                            "caster {host} injoignable depuis {dur} s{}",
                            if err.is_empty() {
                                String::new()
                            } else {
                                format!(" ({})", err.chars().take(80).collect::<String>())
                            }
                        ),
                    ),
                };
                out.push(Finding {
                    agent: "flux",
                    class: class.into(),
                    chain: Some(id.into()),
                    level,
                    text,
                });
            }
        }
    }

    // ---- Agent Matériel --------------------------------------------------------------------
    fn agent_materiel(&mut self, o: &Obs, out: &mut Vec<Finding>) {
        let t = o.t_ms;
        let h = &o.host;
        if let Some(temp) = h.temp_c {
            self.short("host|temp", t, f64::from(temp));
            if let Some((k, _)) = self
                .short
                .get("host|temp")
                .and_then(|w| w.slope_per_h(t - 30 * 60_000, t + 1, 40))
            {
                let per_min = k / 60.0;
                let temp = f64::from(temp);
                if (55.0..80.0).contains(&temp) && per_min >= 0.1 {
                    let eta = (80.0 - temp) / per_min;
                    if eta <= 60.0 {
                        out.push(Finding {
                            agent: "materiel",
                            class: "materiel.temp_rising".into(),
                            chain: None,
                            level: "warning",
                            text: format!(
                                "processeur à {temp:.0} °C, +{:.1} °C par 10 min : 80 °C (bridage) dans {eta:.0} min environ",
                                per_min * 10.0
                            ),
                        });
                    }
                }
            }
        }
        for p in &h.power {
            let (class, level, text) = match p.as_str() {
                "under_voltage" => (
                    "materiel.undervoltage",
                    "critical",
                    "sous-tension en ce moment",
                ),
                "under_voltage_occurred" => (
                    "materiel.undervoltage_past",
                    "info",
                    "une sous-tension a eu lieu depuis le démarrage",
                ),
                "throttled" => (
                    "materiel.throttled",
                    "warning",
                    "processeur bridé en ce moment",
                ),
                _ => continue,
            };
            out.push(Finding {
                agent: "materiel",
                class: class.into(),
                chain: None,
                level,
                text: text.into(),
            });
        }
        if let Some(d) = h.disk_used_pct {
            self.slow("host|disk", t, f64::from(d));
            if let Some(w) = self.slow.get("host|disk") {
                if w.span_ms() >= 2 * 3_600_000 {
                    if let Some((k, _)) = w.slope_per_h(t - SLOW_KEEP_MS, t + 1, 20) {
                        let d = f64::from(d);
                        if k > 0.05 && d < 95.0 {
                            let eta_h = (95.0 - d) / k;
                            if eta_h <= 72.0 {
                                out.push(Finding {
                                    agent: "materiel",
                                    class: "materiel.disk_forecast".into(),
                                    chain: None,
                                    level: if eta_h <= 12.0 { "critical" } else { "warning" },
                                    text: format!(
                                        "disque à {d:.0} %, +{:.1} % par jour : 95 % dans {eta_h:.0} h environ",
                                        k * 24.0
                                    ),
                                });
                            }
                        }
                    }
                }
            }
        }
        if let Some(r) = h.rss_mb {
            self.slow("host|rss", t, f64::from(r));
            if let Some(w) = self.slow.get("host|rss") {
                if w.span_ms() >= 6 * 3_600_000 {
                    if let Some((k, r2)) = w.slope_per_h(t - SLOW_KEEP_MS, t + 1, 60) {
                        let grown = k * w.span_ms() as f64 / 3_600_000.0;
                        if k > 2.0 && r2 >= 0.8 && grown >= 30.0 {
                            out.push(Finding {
                                agent: "materiel",
                                class: "materiel.memory_growth".into(),
                                chain: None,
                                level: if k > 10.0 { "warning" } else { "info" },
                                text: format!(
                                    "mémoire de la station en hausse régulière : +{k:.1} Mo/h ({r:.0} Mo)"
                                ),
                            });
                        }
                    }
                }
            }
        }
        if let Some(c) = h.cpu_pct {
            self.short("host|cpu", t, f64::from(c));
            if self.recent("host|cpu", t, 10).is_some_and(|m| m >= 90.0) {
                out.push(Finding {
                    agent: "materiel",
                    class: "materiel.cpu".into(),
                    chain: None,
                    level: "warning",
                    text: "processeur occupé à plus de 90 % depuis 10 min".into(),
                });
            }
        }
        if h.clock_synced == Some(false) {
            out.push(Finding {
                agent: "materiel",
                class: "materiel.clock".into(),
                chain: None,
                level: "warning",
                text: "horloge non synchronisée (NTP)".into(),
            });
        }
    }

    // ---- Agent Position --------------------------------------------------------------------
    fn agent_position(&mut self, o: &Obs, out: &mut Vec<Finding>) {
        let t = o.t_ms;
        for c in &o.chains {
            if c.suspended || c.input_state.as_deref() == Some("absent") {
                continue;
            }
            if let Some(v) = &c.autonomous_position {
                if (0..=60_000).contains(&t.saturating_sub(v.last_solution_ms)) && v.warning() {
                    out.push(Finding {
                        agent: "position",
                        class: "position.autonomous_offset".into(),
                        chain: Some(c.id.clone()),
                        level: "warning",
                        text: format!(
                            "écart autonome médian E/N/H : {:.2}/{:.2}/{:.2} m ({} solutions)",
                            v.median_enu_m[0], v.median_enu_m[1], v.median_enu_m[2], v.n_solutions
                        ),
                    });
                }
            }
            let Some(d) = c.receiver_offset_m else {
                continue;
            };
            if d > crate::monitor::POSITION_OFFSET_M {
                out.push(Finding {
                    agent: "position",
                    class: "position.receiver_offset".into(),
                    chain: Some(c.id.clone()),
                    level: "warning",
                    text: format!("position fixe du récepteur à {d:.2} m de la position déclarée"),
                });
            }
            let prev = self.last_offset.get(&c.id).copied();
            match prev {
                Some((p, _)) if (p - d).abs() > 0.05 => {
                    self.last_offset.insert(c.id.clone(), (d, t));
                }
                None => {
                    self.last_offset.insert(c.id.clone(), (d, i64::MIN / 2));
                }
                _ => {}
            }
            if let Some((_, changed)) = self.last_offset.get(&c.id) {
                if t - changed < 10 * 60_000 {
                    out.push(Finding {
                        agent: "position",
                        class: "position.fix_changed".into(),
                        chain: Some(c.id.clone()),
                        level: "info",
                        text: "la position fixe programmée dans le récepteur vient de changer"
                            .into(),
                    });
                }
            }
        }
        if o.hub.position_verdict.as_deref() == Some("moved") {
            out.push(Finding {
                agent: "position",
                class: "position.hub_moved".into(),
                chain: None,
                level: "critical",
                text: "le contrôle de position du hub conclut à une antenne déplacée".into(),
            });
        }
    }

    // ---- Agent Enregistrements -------------------------------------------------------------
    fn agent_records(&mut self, o: &Obs, out: &mut Vec<Finding>) {
        for c in &o.chains {
            if c.suspended || c.input_state.as_deref() == Some("absent") {
                continue;
            }
            for s in &c.outputs {
                if !matches!(s.kind.as_str(), "rinex" | "file") {
                    continue;
                }
                let err = s.last_error.clone().unwrap_or_default();
                if err.starts_with("envoi") {
                    out.push(Finding {
                        agent: "archives",
                        class: "archives.push_failed".into(),
                        chain: Some(c.id.clone()),
                        level: "warning",
                        text: format!(
                            "{} : {}",
                            s.label,
                            err.chars().take(160).collect::<String>()
                        ),
                    });
                } else if s.state == "error" {
                    out.push(Finding {
                        agent: "archives",
                        class: "archives.write_error".into(),
                        chain: Some(c.id.clone()),
                        level: "critical",
                        text: format!(
                            "{} : écriture impossible{}",
                            s.label,
                            if err.is_empty() {
                                String::new()
                            } else {
                                format!(" ({err})")
                            }
                        ),
                    });
                }
            }
        }
    }

    // ---- Hystérésis ------------------------------------------------------------------------
    fn hysteresis(&mut self, t: i64, diags: Vec<Diagnosis>) -> (Vec<Diagnosis>, Vec<Value>) {
        let mut events = Vec::new();
        let utc =
            |ms: i64| horodate::Horodate::from_timestamp_millis(ms).map(|d| d.to_rfc3339_secs());
        let present: BTreeSet<String> = diags.iter().map(|d| d.key.clone()).collect();
        for d in diags {
            let h = self.hyst.entry(d.key.clone()).or_default();
            h.missing = 0;
            h.seen += 1;
            if h.seen == 1 {
                h.since_ms = t;
            }
            let was_level = h.last.as_ref().map(|x| x.level);
            let mut d = d;
            d.since_utc = utc(h.since_ms);
            if !h.raised && h.seen >= RAISE_AFTER {
                h.raised = true;
                events.push(
                    json!({"at_utc": utc(t), "event": "raised", "key": d.key, "class": d.class,
                                   "level": d.level, "title": d.title, "scope": d.scope}),
                );
            } else if h.raised && was_level.is_some_and(|l| l != d.level) {
                events.push(
                    json!({"at_utc": utc(t), "event": "changed", "key": d.key, "class": d.class,
                                   "level": d.level, "title": d.title, "scope": d.scope}),
                );
            }
            h.last = Some(d);
        }
        let mut gone = Vec::new();
        for (k, h) in self.hyst.iter_mut() {
            if present.contains(k) {
                continue;
            }
            h.missing += 1;
            h.seen = 0;
            if h.missing >= RESOLVE_AFTER || !h.raised {
                if h.raised {
                    if let Some(d) = &h.last {
                        events.push(json!({"at_utc": utc(t), "event": "resolved", "key": k, "class": d.class,
                                           "level": d.level, "title": d.title, "scope": d.scope}));
                    }
                }
                gone.push(k.clone());
            }
        }
        for k in gone {
            self.hyst.remove(&k);
        }
        let mut active: Vec<Diagnosis> = self
            .hyst
            .values()
            .filter(|h| h.raised)
            .filter_map(|h| h.last.clone())
            .collect();
        active.sort_by(|a, b| {
            level_rank(b.level).cmp(&level_rank(a.level)).then(
                b.confidence
                    .partial_cmp(&a.confidence)
                    .unwrap_or(std::cmp::Ordering::Equal),
            )
        });
        (active, events)
    }

    /// Avancement de l'apprentissage du ciel, par chaîne (part des créneaux appris).
    pub fn learning(&self) -> Value {
        let mut v = serde_json::Map::new();
        for (k, b) in &self.learned.banks {
            if let Some(id) = k.strip_suffix("|sats") {
                let days = b.slots.iter().map(|s| s.days).max().unwrap_or(0);
                v.insert(
                    id.to_string(),
                    json!({"ready_ratio": (b.ready_ratio() * 1000.0).round() / 1000.0,
                           "days_max": days, "ready_after_days": SLOT_READY_DAYS}),
                );
            }
        }
        Value::Object(v)
    }
}

mod coordinate;
pub use coordinate::coordinate;

// ---------------------------------------------------------------------------------------------
// Collecte, service, rapport

mod observation;
pub use observation::{cn0_by_band, collect, out_kind_host};

/// Rapport rendu à la page et au hub.
#[derive(Default)]
pub struct Report {
    pub at_ms: i64,
    pub active: Vec<Diagnosis>,
    pub findings: Vec<Finding>,
    pub events: Vec<Value>,
    pub learning: Value,
    pub fleet: Option<FleetContext>,
    pub hub_configured: bool,
    pub steps: u64,
    pub running: bool,
}

pub static REPORT: LazyLock<Mutex<Report>> = LazyLock::new(|| Mutex::new(Report::default()));

const AGENTS: &[(&str, &str, &str)] = &[
    (
        "signal",
        "Signal",
        "satellites et C/N0 par bande, comparés au même ciel les jours précédents",
    ),
    (
        "flux",
        "Flux",
        "récepteur, latence, casters et sorties locales",
    ),
    (
        "materiel",
        "Matériel",
        "température et prévision, alimentation, disque, mémoire, horloge",
    ),
    (
        "position",
        "Position",
        "position fixe du récepteur et contrôle de position du hub",
    ),
    (
        "archives",
        "Enregistrements",
        "RINEX et RTCM en écriture, envois",
    ),
    (
        "coordinateur",
        "Coordinateur",
        "rapproche les constats, cause la plus probable, contexte du réseau",
    ),
];

/// `GET /api/agents`.
pub fn report_json() -> Value {
    let r = REPORT.recover();
    let agents: Vec<Value> = AGENTS
        .iter()
        .map(|(id, name, role)| {
            let n = if *id == "coordinateur" {
                r.active.len()
            } else {
                r.findings.iter().filter(|f| f.agent == *id).count()
            };
            let worst = if *id == "coordinateur" {
                r.active.iter().map(|d| d.level).max_by_key(|l| level_rank(l))
            } else {
                r.findings
                    .iter()
                    .filter(|f| f.agent == *id)
                    .map(|f| f.level)
                    .max_by_key(|l| level_rank(l))
            };
            let note = match *id {
                "signal" => {
                    let best = r
                        .learning
                        .as_object()
                        .map(|m| {
                            m.values()
                                .filter_map(|v| v["ready_ratio"].as_f64())
                                .fold(0.0, f64::max)
                        })
                        .unwrap_or(0.0);
                    if best >= 0.99 {
                        "ciel appris sur tout le jour sidéral".to_string()
                    } else {
                        format!(
                            "ciel appris sur {:.0} % du jour sidéral (complet après {SLOT_READY_DAYS} jours) ; ruptures brusques suivies dès maintenant",
                            best * 100.0
                        )
                    }
                }
                "coordinateur" => match (&r.fleet, r.hub_configured) {
                    (Some(f), _) => format!("contexte du réseau : {} base(s) suivie(s), {} événement(s) commun(s)", f.reporting, f.events.len()),
                    (None, true) => "contexte du réseau pas encore rendu par le hub".into(),
                    (None, false) => "sans hub : diagnostics locaux seulement".into(),
                },
                _ => String::new(),
            };
            json!({"id": id, "name": name, "role": role, "findings": n,
                   "state": match worst { Some("critical") => "alert", Some("warning") => "watch", Some(_) => "info", None => "ok" },
                   "note": note})
        })
        .collect();
    json!({
        "running": r.running,
        "step_s": STEP_S,
        "at_utc": horodate::Horodate::from_timestamp_millis(r.at_ms).map(|d| d.to_rfc3339_secs()),
        "steps": r.steps,
        "agents": agents,
        "diagnoses": r.active,
        "findings": r.findings,
        "events": r.events.iter().rev().take(100).collect::<Vec<_>>(),
        "learning": r.learning,
        "fleet": r.fleet,
        "external_ai": false,
    })
}

/// Résumé pour la télémétrie du hub : classes, familles, niveaux, confiance ; ni texte libre, ni
/// adresse, ni coordonnée. `None` tant que les agents n'ont pas tourné.
pub fn telemetry_summary() -> Option<Value> {
    let r = REPORT.recover();
    if r.steps == 0 {
        return None;
    }
    let d: Vec<Value> = r
        .active
        .iter()
        .take(20)
        .map(|d| {
            json!({"class": d.class, "family": d.family, "level": d.level,
                   "confidence": d.confidence, "agents": d.agents, "since_utc": d.since_utc})
        })
        .collect();
    Some(json!({"v": 1, "steps": r.steps, "diagnoses": d,
                "learning_ratio": r.learning.as_object().map(|m| m.values().filter_map(|v| v["ready_ratio"].as_f64()).fold(0.0, f64::max))}))
}

fn load(path: &Path) -> Learned {
    std::fs::read_to_string(path)
        .ok()
        .and_then(|s| serde_json::from_str(&s).ok())
        .unwrap_or_default()
}

fn save(path: &Path, l: &mut Learned) {
    l.version = 1;
    l.saved_utc = Some(horodate::Horodate::now().to_rfc3339_secs());
    if let Ok(s) = serde_json::to_string(l) {
        let tmp = path.with_extension("json.tmp");
        if std::fs::write(&tmp, s).is_ok() {
            let _ = std::fs::rename(&tmp, path);
        }
    }
}

/// Tâche des agents : un pas toutes les 30 s, apprentissage gardé toutes les 10 min.
pub async fn run(shared: Arc<Shared>, base: PathBuf) {
    let file = crate::receiver_job::state_dir(&base).join(LEARNED_FILE);
    let mut eng = Engine::with_learned(load(&file));
    {
        let mut r = REPORT.recover();
        r.running = true;
        r.hub_configured = !shared.hub.is_empty();
    }
    tracing::info!(
        "agents de la station : {} indicateur(s) du ciel déjà appris",
        eng.learned.banks.len()
    );
    // Pas des agents : 30 s ; `STATION_AGENTS_STEP_S` (1 à 300) pour les essais de bout en bout.
    let step = std::env::var("STATION_AGENTS_STEP_S")
        .ok()
        .and_then(|v| v.parse::<u64>().ok())
        .map(|v| v.clamp(1, 300))
        .unwrap_or(STEP_S);
    // Laisser la surveillance faire son premier relevé.
    tokio::time::sleep(Duration::from_secs(step.min(12))).await;
    let mut iv = tokio::time::interval(Duration::from_secs(step));
    iv.set_missed_tick_behavior(tokio::time::MissedTickBehavior::Delay);
    let mut last_save = std::time::Instant::now();
    loop {
        iv.tick().await;
        let o = collect(&shared);
        let s = eng.step(&o);
        for e in &s.events {
            let level = e["level"].as_str().unwrap_or("info");
            let ev = e["event"].as_str().unwrap_or("raised");
            let title = e["title"].as_str().unwrap_or("");
            let scope = e["scope"].as_str().unwrap_or("");
            let msg = match ev {
                "resolved" => format!("agents : résolu — {title}"),
                _ => format!(
                    "agents : {title}{}",
                    if scope == "commun" {
                        " (commun à plusieurs bases)"
                    } else {
                        ""
                    }
                ),
            };
            tracing::info!(
                "[agents] {ev} {} : {title}",
                e["key"].as_str().unwrap_or("")
            );
            if !notified(e["class"].as_str().unwrap_or("")) {
                continue;
            }
            crate::notify::publish(
                if ev == "resolved" { "resolved" } else { ev },
                &format!("agents:{}", e["key"].as_str().unwrap_or("")),
                level,
                msg,
            );
        }
        {
            let mut r = REPORT.recover();
            r.at_ms = o.t_ms;
            r.active = s.active;
            r.findings = s.findings;
            r.events = eng.events.iter().cloned().collect();
            r.learning = eng.learning();
            r.fleet = o.hub.fleet.clone();
            r.steps = eng.steps;
        }
        if last_save.elapsed() >= Duration::from_secs(600) {
            save(&file, &mut eng.learned);
            last_save = std::time::Instant::now();
        }
    }
}

#[cfg(test)]
mod tests;

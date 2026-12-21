//! Maintenance du récepteur depuis la page de la station en service (lot S2 de l'audit RTKBase).
//!
//! Le propriétaire ouvre la maintenance d'une chaîne avec son code d'action (ou TOTP) : l'entrée
//! de cette chaîne est mise en pause (son port est refermé), les autres chaînes continuent. La
//! page reçoit un jeton (dix caractères, 50 bits) valable pour cette maintenance seulement, et sur
//! le seul port de la chaîne : écoute, « Configurer mon récepteur » avec aperçu, envoi et retour
//! arrière, moyenne de position, mise à jour du firmware (Septentrio `.suf`, Unicore `.pkg`).
//! La maintenance se referme d'elle-même après 20 minutes sans prolongation (jamais au milieu
//! d'une opération sur le récepteur) ; l'entrée reprend alors.
//!
//! Rien n'est envoyé au récepteur sans un geste explicite du propriétaire sur la page (aperçu,
//! case de confirmation, bouton) ; le jeton ne suffit pas à lui seul pour l'envoi (`confirm`).

use crate::sync::Recover;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use anyhow::{bail, Context, Result};
use serde_json::{json, Value};

use crate::config::{Config, Input, InputRole};
use crate::setup::{Maintenance as SetupMaint, SetupInput};
use crate::InputCtl;

/// Durée d'une maintenance sans prolongation.
pub const TIMEOUT: Duration = Duration::from_secs(20 * 60);

pub struct Session {
    pub pipeline: String,
    pub input_idx: usize,
    pub target: SetupInput,
    pub label: String,
    pub token: String,
    pub deadline: Instant,
    pub opened_at_utc: String,
    /// Mise à jour du firmware : état (`running`, `installed`, `failed`, `refused`) et compte rendu.
    pub flash: Option<Value>,
}

pub struct Maint {
    pub setup: SetupMaint,
    pub session: Mutex<Option<Session>>,
    pub config_dir: PathBuf,
}

/// Entrée de la station vue par l'assistant (port série avec sa vitesse, ou adresse TCP).
pub fn target_of(i: &Input) -> Option<SetupInput> {
    match i {
        Input::Serial { device, baud, .. } => Some(SetupInput::Serial {
            device: device.clone(),
            baud: Some(*baud),
        }),
        Input::Tcp { address, .. } => Some(SetupInput::Tcp {
            address: address.clone(),
        }),
        _ => None,
    }
}

impl Maint {
    pub fn new(edition: crate::Edition, config_path: &Path) -> Arc<Self> {
        Arc::new(Self {
            setup: SetupMaint::new(edition, config_path),
            session: Mutex::new(None),
            config_dir: config_path
                .parent()
                .map(Path::to_path_buf)
                .unwrap_or_else(|| PathBuf::from(".")),
        })
    }

    /// Ouvre la maintenance d'une chaîne : entrée choisie (sinon le récepteur actif, sinon le
    /// premier), mise en pause. Rend le jeton et la description du port.
    pub fn open(
        &self,
        cfg: &Config,
        active: Option<usize>,
        pipeline: &str,
        input: Option<usize>,
    ) -> Result<Value> {
        let mut s = self.session.recover();
        if let Some(cur) = s.as_ref() {
            bail!(
                "la chaîne {} est déjà en maintenance : terminez-la d'abord",
                cur.pipeline
            );
        }
        let p = cfg
            .pipelines
            .iter()
            .find(|p| p.id == pipeline)
            .with_context(|| format!("chaîne {pipeline} inconnue"))?;
        let idx = input
            .or(active.filter(|i| {
                p.inputs
                    .get(*i)
                    .is_some_and(|x| x.role() == InputRole::Receiver)
            }))
            .or_else(|| {
                p.inputs
                    .iter()
                    .position(|i| i.role() == InputRole::Receiver)
            })
            .context("aucune entrée de récepteur")?;
        let inp = p
            .inputs
            .get(idx)
            .with_context(|| format!("entrée {idx} inconnue"))?;
        let target = target_of(inp).context(
            "cette entrée n'est pas un récepteur raccordé (port série ou TCP) : rien à régler ici",
        )?;
        // Chaîne suspendue : son port est déjà libre, rien à mettre en pause.
        match InputCtl::find(pipeline, idx) {
            Some(ctl) => ctl.pause(),
            None if !p.enabled => {}
            None => bail!("entrée introuvable dans la station"),
        }
        let token = crate::setup::new_setup_code();
        self.setup.set(Some((token.clone(), target.clone())));
        let label = inp.label();
        tracing::warn!(
            "maintenance du récepteur ouverte : chaîne {pipeline}, {label} (lecture suspendue)"
        );
        *s = Some(Session {
            pipeline: pipeline.to_string(),
            input_idx: idx,
            target: target.clone(),
            label: label.clone(),
            token: token.clone(),
            deadline: Instant::now() + TIMEOUT,
            opened_at_utc: horodate::Horodate::now().to_rfc3339_secs(),
            flash: None,
        });
        Ok(json!({
            "token": token, "pipeline": pipeline, "input_index": idx, "input": target,
            "label": label, "expires_in_s": TIMEOUT.as_secs(),
        }))
    }

    /// Le jeton de la maintenance ouverte, comparé en temps constant.
    pub fn token_ok(&self, given: &str) -> bool {
        let s = self.session.recover();
        let Some(cur) = s.as_ref() else {
            return false;
        };
        let (a, b) = (
            crate::setup::normalize_code(given),
            crate::setup::normalize_code(&cur.token),
        );
        a.len() == b.len() && a.bytes().zip(b.bytes()).fold(0u8, |x, (p, q)| x | (p ^ q)) == 0
    }

    /// Une opération longue est en cours (assistant ou firmware) : pas de fermeture.
    pub fn busy(&self) -> bool {
        self.setup.busy()
            || self
                .session
                .recover()
                .as_ref()
                .and_then(|s| s.flash.as_ref())
                .is_some_and(|f| f["state"] == "running")
    }

    pub fn extend(&self) -> Option<u64> {
        let mut s = self.session.recover();
        let cur = s.as_mut()?;
        cur.deadline = Instant::now() + TIMEOUT;
        Some(TIMEOUT.as_secs())
    }

    /// Ferme la maintenance et relance l'entrée. `why` : journal.
    pub fn close(&self, why: &str) -> Result<()> {
        if self.busy() {
            bail!("une opération sur le récepteur est en cours : attendez sa fin");
        }
        let Some(cur) = self.session.recover().take() else {
            bail!("aucune maintenance ouverte");
        };
        self.setup.set(None);
        if let Some(ctl) = InputCtl::find(&cur.pipeline, cur.input_idx) {
            ctl.resume();
        }
        tracing::warn!(
            "maintenance du récepteur terminée ({why}) : chaîne {}, lecture reprise",
            cur.pipeline
        );
        Ok(())
    }

    pub fn status(&self) -> Value {
        let s = self.session.recover();
        match s.as_ref() {
            None => json!({ "open": false }),
            Some(c) => json!({
                "open": true, "pipeline": c.pipeline, "input_index": c.input_idx,
                "label": c.label, "opened_at_utc": c.opened_at_utc,
                "remaining_s": c.deadline.saturating_duration_since(Instant::now()).as_secs(),
                "flash": c.flash,
            }),
        }
    }

    /// Ferme d'elle-même une maintenance oubliée (jamais pendant une opération).
    pub async fn watchdog(self: Arc<Self>) {
        loop {
            tokio::time::sleep(Duration::from_secs(5)).await;
            let expired = self
                .session
                .recover()
                .as_ref()
                .is_some_and(|c| Instant::now() > c.deadline);
            if expired && !self.busy() {
                let _ = self.close("délai écoulé");
            }
        }
    }

    /// Mise à jour du firmware du récepteur en maintenance (tâche de fond ; suivi par `status`).
    pub fn flash(
        self: &Arc<Self>,
        file_name: &str,
        bytes: Vec<u8>,
        expect_version: Option<String>,
    ) -> Result<Value> {
        let lower = file_name.to_ascii_lowercase();
        let brand = if lower.ends_with(".suf") {
            "septentrio"
        } else if lower.ends_with(".pkg") {
            "unicore"
        } else {
            bail!("fichier .suf (Septentrio) ou .pkg (Unicore) attendu ; u-blox : u-center pour l'instant");
        };
        if file_name.contains('/') || file_name.contains("..") || bytes.is_empty() {
            bail!("fichier invalide");
        }
        let (target, baud) = {
            let mut s = self.session.recover();
            let cur = s.as_mut().context("aucune maintenance ouverte")?;
            if cur.flash.as_ref().is_some_and(|f| f["state"] == "running") {
                bail!("une mise à jour est déjà en cours");
            }
            let (t, b) = match &cur.target {
                SetupInput::Serial { device, baud } => (device.clone(), baud.unwrap_or(115_200)),
                SetupInput::Tcp { address } => (format!("tcp:{address}"), 0),
            };
            // Un flash est long (plusieurs minutes) : la maintenance est prolongée d'autant.
            cur.deadline = Instant::now() + TIMEOUT;
            cur.flash = Some(json!({
                "state": "running", "file": file_name, "size": bytes.len(),
                "sha256": crate::firmware::sha256_hex(&bytes), "brand": brand,
                "started_at_utc": horodate::Horodate::now().to_rfc3339_secs(),
            }));
            (t, b)
        };
        // Produit annoncé par le paquet Unicore (en-tête) : affiché avant l'envoi.
        let product = (brand == "unicore")
            .then(|| crate::firmware_unicore::pkg_product(&bytes))
            .flatten();
        let me = self.clone();
        let name = file_name.to_string();
        let dir = self.config_dir.clone();
        tokio::spawn(async move {
            let r = crate::receiver_job::flash_local(
                brand,
                &name,
                bytes,
                &target,
                baud,
                expect_version,
                &dir,
            )
            .await;
            let mut s = me.session.recover();
            if let Some(cur) = s.as_mut() {
                let mut f = cur.flash.take().unwrap_or_else(|| json!({}));
                match r {
                    Ok(v) => {
                        f["state"] = v["state"].clone();
                        f["result"] = v;
                    }
                    Err(e) => {
                        f["state"] = json!("refused");
                        f["result"] = json!({ "reason": format!("{e:#}") });
                    }
                }
                f["finished_at_utc"] = json!(horodate::Horodate::now().to_rfc3339_secs());
                cur.flash = Some(f);
            }
        });
        Ok(json!({ "started": true, "brand": brand, "product": product }))
    }
}

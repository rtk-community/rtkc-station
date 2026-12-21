use super::*;

/// Génération de source connue (status ou generations), pour `If-Match`.
pub(super) fn source_generation(st: &HubHandle) -> Option<i64> {
    let s = st.recover();
    let g = s.resources.get("generations").and_then(|r| {
        r.body["source_generation"]
            .as_i64()
            .or_else(|| r.body["source"]["generation"].as_i64())
    });
    g.or_else(|| {
        s.resources
            .get("status")
            .and_then(|r| r.body["source"]["source_generation"].as_i64())
    })
}

/// Déclaration de l'antenne réelle et du récepteur (`PUT /station/metadata`, document 12).
pub(super) async fn send_metadata(
    client: &Client,
    doc: &Value,
    st: &HubHandle,
) -> std::result::Result<(), CallError> {
    let Some(gen) = source_generation(st) else {
        return Ok(());
    };
    let mut body = doc.clone();
    body["api_version"] = "1.0".into();
    body["generation"] = gen.into();
    body["time_scale"] = "UTC".into();
    if let Some(mp) = st
        .recover()
        .resources
        .get("status")
        .and_then(|r| r.body["mountpoint"].as_str().map(str::to_string))
    {
        body["mountpoint"] = Value::String(mp);
    }
    let r = client
        .call(
            reqwest::Method::PUT,
            "/api/v1/station/metadata",
            Some(&body),
            &[
                ("Idempotency-Key", uuid::Uuid::new_v4().to_string()),
                ("If-Match", format!("\"{gen}\"")),
            ],
            Duration::from_secs(15),
        )
        .await;
    let mut s = st.recover();
    match r {
        Ok((_, v)) => {
            s.metadata_state = "sent";
            s.metadata_revision = v["revision"].as_i64();
            s.resources.remove("metadata");
            Ok(())
        }
        Err(e) => {
            if matches!(e.http, Some(403))
                || e.code == "antenna_unknown"
                || e.code == "antenna_format"
            {
                // Portée absente ou antenne refusée : pas de nouvel essai avant redémarrage ;
                // l'erreur reste visible dans l'interface.
                s.metadata_state = "refused";
                tracing::warn!(
                    "hub : déclaration de l'antenne refusée ({}) : {}",
                    e.code,
                    e.message
                );
                return Ok(());
            }
            s.metadata_state = "error";
            if e.code == "generation_mismatch" {
                s.resources.remove("generations");
            }
            Err(e)
        }
    }
}

pub(super) async fn send_telemetry(
    client: &Client,
    shared: &Shared,
    pidx: usize,
    st: &HubHandle,
) -> std::result::Result<(), CallError> {
    let Some(gen) = source_generation(st) else {
        // Pas encore de génération connue : rien à envoyer.
        return Ok(());
    };
    let sample = uuid::Uuid::new_v4();
    let mut body = telemetry_body(shared, pidx, &sample.to_string());
    if hub_has(st, "agents") {
        if let Some(a) = crate::agents::telemetry_summary() {
            body["agents"] = a;
        }
    }
    // Le jeton est lié à un point de montage : celui que le hub rend dans `status` fait foi.
    if let Some(mp) = st
        .recover()
        .resources
        .get("status")
        .and_then(|r| r.body["mountpoint"].as_str().map(str::to_string))
    {
        body["mountpoint"] = Value::String(mp);
    }
    let r = client
        .call(
            reqwest::Method::POST,
            "/api/v1/station/telemetry",
            Some(&body),
            &[
                ("Idempotency-Key", sample.to_string()),
                ("If-Match", format!("\"{gen}\"")),
            ],
            Duration::from_secs(15),
        )
        .await;
    let mut s = st.recover();
    match r {
        Ok(_) => {
            s.telemetry_sent += 1;
            Ok(())
        }
        Err(e) => {
            s.telemetry_refused += 1;
            if e.code == "generation_mismatch" {
                // Nouvelle génération : relire `generations` au plus tôt ; l'échantillon est abandonné.
                s.resources.remove("generations");
            }
            Err(e)
        }
    }
}

/// Corps de télémétrie (document 8) : jamais de coordonnée, d'adresse publique ni de secret.
pub fn telemetry_body(shared: &Shared, pidx: usize, sample_id: &str) -> Value {
    let now = now_ms();
    // Contrôle croisé calculé avant de verrouiller la chaîne (il verrouille toutes les chaînes).
    let pipeline_id = shared.pipelines.get(pidx).map(|p| p.recover().id.clone());
    let crosscheck_findings = pipeline_id
        .as_deref()
        .map(|id| shared.crosscheck_for(id))
        .unwrap_or_default();
    let (mount, receiver, net) = match shared.pipelines.get(pidx) {
        Some(p) => {
            let p = p.recover();
            let inp = p.active_input.and_then(|i| p.inputs.get(i));
            let out = p.outputs.iter().find(|o| o.label.starts_with("ntrip"));
            let mount = out
                .and_then(|o| o.label.rsplit('/').next())
                .unwrap_or("")
                .to_string();
            // Récepteurs : l'entrée active par son rang et sa nature (jamais son adresse), les
            // bascules (total et dernière heure) et les constats du contrôle croisé du groupe
            // d'antenne (nature et niveau ; le message ne nomme que des satellites et des bandes).
            let kind_of = |i: &crate::state::InputStatus| {
                i.label.split_whitespace().next().unwrap_or("").to_string()
            };
            let crosscheck: Vec<Value> = crosscheck_findings
                .iter()
                .map(|f| serde_json::json!({ "kind": f.kind, "level": f.level, "message": f.message }))
                .collect();
            let receiver = serde_json::json!({
                "last_byte_age_s": inp.and_then(|i| i.last_frame_ms).map(|t| (now - t) as f64 / 1000.0),
                "crc_errors": inp.map(|i| i.crc_errors),
                "connections": inp.map(|i| i.connections),
                "active_input": p.active_input,
                "active_kind": inp.map(kind_of),
                "inputs": p.inputs.len(),
                "switches": p.switches,
                "switches_last_hour": p.switches_last_hour(now),
                "crosscheck": crosscheck,
                // État matériel publié par le récepteur actif (antenne, température, charge,
                // brouillage), s'il date de moins de 2 min.
                "health": inp
                    .filter(|i| i.rx_health_ms.is_some_and(|t| now - t < crate::monitor::RX_HEALTH_FRESH_MS))
                    .and_then(|i| i.rx_health.map(|h| (h, i.antenna_seen_ok)))
                    .map(|(h, seen)| {
                        let mut v = serde_json::to_value(h).unwrap_or(Value::Null);
                        v["antenna_seen_ok"] = Value::Bool(seen);
                        v
                    }),
            });
            // Tous les casters de la chaîne (multi-casters) : état seulement, jamais d'adresse
            // ni d'identifiant ; le nom court déclaré sert de repère.
            let outputs: Vec<Value> = p
                .outputs
                .iter()
                .enumerate()
                .filter(|(_, o)| o.label.starts_with("ntrip"))
                .map(|(i, o)| {
                    serde_json::json!({
                        "name": o.name.clone().unwrap_or_else(|| format!("sortie {}", i + 1)),
                        "state": o.state,
                        "connected": o.connected_since_ms.is_some(),
                        "sessions": o.sessions,
                        "uplink_bytes": o.bytes_sent,
                        "antenna": o.antenna,
                    })
                })
                .collect();
            let net = serde_json::json!({
                "source_sessions": out.map(|o| o.sessions),
                "uplink_bytes": out.map(|o| o.bytes_sent),
                "outputs": outputs,
            });
            (mount, receiver, net)
        }
        None => (String::new(), Value::Null, Value::Null),
    };
    serde_json::json!({
        "api_version": "1.0",
        "mountpoint": mount,
        "sample_id": sample_id,
        "observed_at_utc": horodate::Horodate::now().to_rfc3339_millis(),
        "time_scale": "UTC",
        "host": host_info(),
        "network": net,
        "receiver": receiver,
        "services": { "rtkc_station": "running", "edition": shared.edition.code() },
    })
}

fn host_info() -> Value {
    let read = |p: &str| std::fs::read_to_string(p).ok();
    let uptime = read("/proc/uptime")
        .and_then(|s| s.split_whitespace().next()?.parse::<f64>().ok())
        .map(|v| v as u64);
    let load = read("/proc/loadavg").and_then(|s| s.split_whitespace().next()?.parse::<f64>().ok());
    let mem = read("/proc/meminfo").and_then(|s| {
        let get = |k: &str| {
            s.lines()
                .find(|l| l.starts_with(k))?
                .split_whitespace()
                .nth(1)?
                .parse::<f64>()
                .ok()
        };
        let (t, a) = (get("MemTotal:")?, get("MemAvailable:")?);
        Some(((t - a) / t * 100.0).round())
    });
    let temp = read("/sys/class/thermal/thermal_zone0/temp")
        .and_then(|s| s.trim().parse::<f64>().ok())
        .map(|v| (v / 100.0).round() / 10.0);
    serde_json::json!({ "uptime_s": uptime, "load_1": load, "mem_used_pct": mem, "cpu_temp_c": temp })
}

use super::*;

/// Vue des réglages pour la page : tout sauf les secrets (ni valeur, ni chemin).
pub fn view(cfg: &Config, edition: Edition, base: &Path) -> Value {
    let used: Vec<String> = cfg
        .pipelines
        .iter()
        .flat_map(|p| p.inputs.iter())
        .filter_map(|i| match i {
            Input::Serial { device, .. } => Some(device.clone()),
            _ => None,
        })
        .collect();
    let ports: Vec<Value> = crate::setup::serial_candidates()
        .into_iter()
        .map(|mut p| {
            let taken = ["path", "device"]
                .iter()
                .filter_map(|k| p[*k].as_str())
                .any(|d| used.iter().any(|u| u == d));
            p["used"] = json!(taken);
            p
        })
        .collect();
    let pipelines: Vec<Value> = cfg
        .pipelines
        .iter()
        .map(|p| {
            let inputs: Vec<Value> = p
                .inputs
                .iter()
                .map(|i| {
                    let mut v = match i {
                        Input::Serial { device, baud, .. } => {
                            json!({"kind": "serial", "device": device, "baud": baud})
                        }
                        Input::Tcp { address, .. } => json!({"kind": "tcp", "address": address}),
                        Input::File { path, .. } => json!({"kind": "file", "path": path}),
                        Input::Ntrip {
                            host,
                            port,
                            mountpoint,
                            tls,
                            ..
                        } => json!({"kind": "ntrip", "host": host, "port": port,
                                    "mountpoint": mountpoint, "tls": tls}),
                        Input::Chain { id } => json!({"kind": "chain", "chain": id}),
                    };
                    v["label"] = json!(i.label());
                    v["role"] = json!(format!("{:?}", i.role()).to_lowercase());
                    v
                })
                .collect();
            let outputs: Vec<Value> = p
                .outputs
                .iter()
                .enumerate()
                .map(|(k, o)| {
                    let mut v = match o {
                        Output::Ntrip {
                            host,
                            port,
                            mountpoint,
                            version,
                            user,
                            secret,
                            name,
                            tls,
                            antenna,
                            drop_types,
                            keep_types,
                            ..
                        } => json!({
                            "kind": "ntrip", "host": host, "port": port, "mountpoint": mountpoint,
                            "version": version, "user": user, "name": name, "tls": tls,
                            "has_password": secret.is_set(),
                            "antenna": format!("{antenna:?}").to_lowercase(),
                            "drop_types": drop_types, "keep_types": keep_types,
                        }),
                        Output::TcpServer {
                            listen,
                            max_clients,
                            ..
                        } => json!({"kind": "tcp_server", "listen": listen, "max_clients": max_clients}),
                        Output::NtripCaster {
                            listen,
                            mountpoint,
                            user,
                            secret,
                            max_clients,
                            ..
                        } => json!({"kind": "ntrip_caster", "listen": listen, "mountpoint": mountpoint,
                                    "user": user, "has_password": secret.is_set(), "max_clients": max_clients}),
                        Output::Serial { device, baud, .. } => {
                            json!({"kind": "serial", "device": device, "baud": baud})
                        }
                        Output::File { dir, keep_days, .. } => {
                            json!({"kind": "file", "dir": dir, "keep_days": keep_days})
                        }
                        Output::Rinex {
                            dir,
                            version,
                            period,
                            interval_s,
                            keep_days,
                            gzip,
                            hatanaka,
                            marker,
                            push,
                            ..
                        } => json!({
                            "kind": "rinex", "dir": dir, "version": version,
                            "period": format!("{period:?}").to_lowercase(),
                            "interval_s": interval_s, "keep_days": keep_days, "gzip": gzip,
                            "hatanaka": hatanaka, "marker": marker, "push": push,
                        }),
                    };
                    v["index"] = json!(k);
                    v["label"] = json!(o.label());
                    v["enabled"] = json!(o.enabled());
                    v
                })
                .collect();
            let st = p.station.as_ref();
            let link = cfg.hub.iter().find(|h| {
                h.pipeline.as_deref() == Some(p.id.as_str())
                    || (h.pipeline.is_none()
                        && cfg.pipelines.first().map(|f| f.id.as_str()) == Some(p.id.as_str()))
            });
            json!({
                "id": p.id,
                "enabled": p.enabled,
                "inputs": inputs,
                "outputs": outputs,
                "failover_after_s": p.failover_after_s,
                "station": {
                    "station_id": st.map(|s| s.station_id),
                    "has_position": st.is_some_and(|s| s.position_ecef().is_some()),
                    "frame": st.and_then(|s| s.frame.clone()),
                    "origin": st.and_then(|s| s.origin.clone()),
                    "antenna": st.and_then(|s| s.antenna.clone()),
                    "antenna_height_m": st.and_then(|s| s.antenna_height_m),
                    "receiver": st.and_then(|s| s.receiver.clone()),
                    "antenna_group": st.and_then(|s| s.antenna_group.clone()),
                    "antenna_serial": st.and_then(|s| s.antenna_serial.clone()),
                    "pco_l1_neu_mm": st.and_then(|s| s.antenna_pco_l1_neu_mm),
                },
                "hub": link.is_some(),
                // Liaison hub sans secret : adresse et options (le jeton reste dans secrets/).
                "hub_link": link.map(|h| json!({
                    "url": h.url, "telemetry": h.telemetry, "receiver_updates": h.receiver_updates,
                    "has_ca": h.ca_file.is_some(),
                    // Mises à jour de la Station par le hub (contrat 17) : accord et clé épinglée.
                    "update": h.update, "update_key_pinned": h.update_signing_key.is_some(),
                })),
                "secours": p.inputs.iter().filter_map(|i| match i {
                    Input::Chain { id } => Some(id.clone()),
                    _ => None,
                }).collect::<Vec<_>>(),
                "derived": matches!(p.inputs.first(), Some(Input::Chain { .. })),
                "complete": p.complete.as_ref().map(|c| c.from.clone()).unwrap_or_default(),
                "monitor": p.monitor.as_ref().map(|m| m.reference.clone()),
            })
        })
        .collect();
    json!({
        "edition": format!("{edition:?}").to_lowercase(),
        "mode": cfg.mode(edition).code(),
        "max_outputs": match cfg.mode(edition) {
            crate::mode::Mode::Simple => Some(crate::config::MAX_STATION_OUTPUTS),
            crate::mode::Mode::Pro => None,
        },
        "station": { "name": cfg.station.name, "tagline": cfg.station.tagline() },
        "pipelines": pipelines,
        "ports": ports,
        "journal": read_journal(base, 20),
        "detected": crate::hotplug::detected(),
        "devices": crate::devices::list(cfg),
        "auto_receivers": cfg.station.auto_receivers.unwrap_or(true),
        "notify": crate::notify::status(cfg.notify.as_ref()),
        "login": { "read_protected": cfg.api.user.is_some() },
        "copies": copies(&base.join("station.toml")),
    })
}

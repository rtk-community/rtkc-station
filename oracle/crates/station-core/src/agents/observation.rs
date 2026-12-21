use super::*;

/// C/N0 moyen par bande sur la vue du ciel (satellites au-dessus de 15° si l'élévation est
/// connue ; meilleur signal de chaque satellite sur la bande).
pub fn cn0_by_band(sky: &[crate::sky::SatView]) -> BTreeMap<String, f64> {
    let mut acc: BTreeMap<String, (f64, u32)> = BTreeMap::new();
    for s in sky {
        if s.el.is_some_and(|e| e < 15.0) {
            continue;
        }
        let mut best: BTreeMap<String, f64> = BTreeMap::new();
        for (sig, v) in &s.cnr {
            let b: String = sig.chars().take(1).collect();
            let e = best.entry(b).or_insert(f64::MIN);
            if *v > *e {
                *e = *v;
            }
        }
        for (b, v) in best {
            if v > 0.0 {
                let a = acc.entry(b).or_insert((0.0, 0));
                a.0 += v;
                a.1 += 1;
            }
        }
    }
    acc.into_iter()
        .filter(|(_, (_, n))| *n >= 3)
        .map(|(b, (s, n))| (b, (s / f64::from(n) * 10.0).round() / 10.0))
        .collect()
}

/// Nature et hôte d'une sortie d'après son libellé.
pub fn out_kind_host(label: &str) -> (&'static str, Option<String>) {
    if label.starts_with("ntrip") {
        let host = label
            .split_whitespace()
            .last()
            .and_then(|hp| hp.split('/').next())
            .and_then(|hp| hp.rsplit_once(':').map(|(h, _)| h.to_string()));
        ("ntrip", host)
    } else if label.starts_with("rinex") {
        ("rinex", None)
    } else if label.starts_with("fichiers") {
        ("file", None)
    } else if label.starts_with("serveur tcp") {
        ("tcp_server", None)
    } else if label.starts_with("caster local") {
        ("ntrip_caster", None)
    } else if label.starts_with("série") {
        ("serial", None)
    } else {
        ("other", None)
    }
}

pub fn collect(shared: &Shared) -> Obs {
    let now = now_ms();
    let (host, mon_pipes) = {
        let m = crate::monitor::STATE.recover();
        (m.host.clone(), m.pipes.clone())
    };
    let h = host.map(|h| HostObs {
        temp_c: h.temp_c,
        power: h.power.iter().map(|s| s.to_string()).collect(),
        disk_used_pct: h.disk_used_pct,
        cpu_pct: h.cpu_pct,
        rss_mb: h.station_rss_mb,
        clock_synced: h.clock_synced,
    });
    let chains = shared
        .pipelines
        .iter()
        .map(|p| {
            let p = p.recover();
            let inp = p.active_input.and_then(|i| p.inputs.get(i));
            let suspended = !p.inputs.is_empty() && p.inputs.iter().all(|i| i.state == "disabled");
            let mp = mon_pipes.iter().find(|m| m.id == p.id);
            ChainObs {
                id: p.id.clone(),
                group: p.antenna_group.clone(),
                suspended,
                input_state: inp.map(|i| i.state.to_string()),
                input_connections: p.inputs.iter().map(|i| i.connections).sum(),
                last_frame_age_s: inp
                    .and_then(|i| i.last_frame_ms)
                    .map(|t| (now - t) as f64 / 1000.0)
                    .or_else(|| mp.and_then(|m| m.last_frame_age_s.map(f64::from))),
                sats: p.obs.satellites.clone(),
                cn0: cn0_by_band(&p.sky),
                latency_ms: p.obs.latency_ms,
                receiver_offset_m: p.obs.receiver_offset_m,
                autonomous_position: p.autonomous_position.clone(),
                outputs: p
                    .outputs
                    .iter()
                    .map(|o| {
                        let (kind, host) = out_kind_host(&o.label);
                        OutObs {
                            kind: kind.into(),
                            label: o.label.clone(),
                            host,
                            state: o.state.to_string(),
                            last_error: o.last_error.clone(),
                        }
                    })
                    .collect(),
            }
        })
        .collect();
    let hub = match shared.hub.first() {
        None => HubObs::default(),
        Some(l) => {
            let s = l.handle.recover();
            let fleet = s
                .resources
                .get("fleet_context")
                .filter(|r| r.body.get("unavailable").is_none())
                .and_then(|r| serde_json::from_value::<FleetContext>(r.body.clone()).ok());
            HubObs {
                configured: true,
                linked: Some(s.state == "ok"),
                fleet,
                position_verdict: s
                    .resources
                    .get("position_check")
                    .and_then(|r| r.body["verdict"].as_str().map(str::to_string)),
            }
        }
    };
    Obs {
        t_ms: now,
        host: h.unwrap_or_default(),
        chains,
        hub,
    }
}

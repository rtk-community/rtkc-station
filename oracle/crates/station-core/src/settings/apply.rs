use super::*;

/// Applique un changement au document (en mémoire) ; rien n'est écrit ici.
pub fn apply(doc: &mut DocumentMut, change: &Change, current: &Config) -> Result<Applied> {
    match change {
        Change::CasterSet {
            pipeline,
            index,
            host,
            port,
            mountpoint,
            version,
            user,
            password,
            name,
            tls,
            drop_types,
            keep_types,
            antenna,
        } => {
            let antenna = match antenna.as_deref().map(str::trim) {
                None | Some("") => None,
                Some("declared") => Some("declared"),
                Some("null") => Some("null"),
                Some(o) => bail!("antenne présentée « {o} » inconnue (declared ou null)"),
            };
            let host = clean(host);
            let mountpoint = clean(mountpoint);
            if host.is_empty() || host.contains(['/', ' ', ':']) {
                bail!("adresse du caster invalide (nom d'hôte ou adresse IP, sans port)");
            }
            if mountpoint.is_empty() || mountpoint.contains(['/', ' ']) {
                bail!("point de montage invalide");
            }
            if *version != 1 && *version != 2 {
                bail!("version NTRIP {version} inconnue (1 ou 2)");
            }
            if *port == 0 {
                bail!("port invalide");
            }
            let user = user.as_deref().map(clean).filter(|u| !u.is_empty());
            let name = name.as_deref().map(clean).filter(|n| !n.is_empty());
            let password = password.as_deref().filter(|p| !p.is_empty());
            for t in drop_types.iter().chain(keep_types.iter()) {
                if !(1..=4095).contains(t) {
                    bail!("type RTCM {t} hors de 1 à 4095");
                }
            }
            if drop_types.iter().any(|t| keep_types.contains(t)) {
                bail!("un type ne peut pas être à la fois retiré et gardé");
            }
            // Deux sources vers le même point de montage du même caster se chasseraient l'une l'autre.
            let taken = current.pipelines.iter().any(|p| {
                p.outputs.iter().enumerate().any(|(k, o)| {
                    matches!(o, Output::Ntrip { host: h, port: pt, mountpoint: m, .. }
                        if *h == host && *pt == *port && *m == mountpoint)
                        && !(p.id == *pipeline && *index == Some(k))
                })
            });
            if taken {
                bail!("{host}:{port}/{mountpoint} est déjà alimenté par une autre sortie de cette station");
            }
            let secret_rel = PathBuf::from(format!(
                "secrets/caster-{}-{}-{}",
                slug(pipeline),
                slug(&host),
                slug(&mountpoint)
            ));
            let t = pipeline_mut(doc, pipeline)?;
            if t.get("output").is_none() {
                t.insert("output", Item::ArrayOfTables(ArrayOfTables::new()));
            }
            let outs = t
                .get_mut("output")
                .and_then(|o| o.as_array_of_tables_mut())
                .with_context(|| format!("chaîne {pipeline} : [[pipeline.output]] illisible"))?;
            let (what, secret) = match index {
                Some(i) => {
                    let o = outs
                        .get_mut(*i)
                        .with_context(|| format!("chaîne {pipeline} : sortie {i} introuvable"))?;
                    if o.get("kind").and_then(|v| v.as_str()) != Some("ntrip") {
                        bail!("chaîne {pipeline} : la sortie {i} n'est pas un caster NTRIP");
                    }
                    o.insert("host", value(host.as_str()));
                    o.insert("port", value(i64::from(*port)));
                    o.insert("mountpoint", value(mountpoint.as_str()));
                    o.insert("version", value(i64::from(*version)));
                    set_or_remove(o, "user", user.as_deref());
                    set_or_remove(o, "name", name.as_deref());
                    if *tls {
                        o.insert("tls", value(true));
                    } else {
                        o.remove("tls");
                    }
                    set_types(o, "drop_types", drop_types);
                    set_types(o, "keep_types", keep_types);
                    match antenna {
                        Some("null") => {
                            o.insert("antenna", value("null"));
                        }
                        Some(_) => {
                            o.remove("antenna");
                        }
                        None => {}
                    }
                    let secret = password.map(|p| {
                        o.insert(
                            "password_file",
                            value(secret_rel.to_string_lossy().as_ref()),
                        );
                        o.remove("password_env");
                        (secret_rel.clone(), p.to_string())
                    });
                    (
                        format!(
                            "caster {host}:{port}/{mountpoint} modifié dans la chaîne {pipeline}{}",
                            if secret.is_some() {
                                " (mot de passe changé)"
                            } else {
                                ""
                            }
                        ),
                        secret,
                    )
                }
                None => {
                    let Some(p) = password else {
                        bail!("mot de passe du caster requis pour un nouveau caster");
                    };
                    let mut o = Table::new();
                    o.insert("kind", value("ntrip"));
                    o.insert("host", value(host.as_str()));
                    o.insert("port", value(i64::from(*port)));
                    o.insert("mountpoint", value(mountpoint.as_str()));
                    o.insert("version", value(i64::from(*version)));
                    set_or_remove(&mut o, "user", user.as_deref());
                    o.insert(
                        "password_file",
                        value(secret_rel.to_string_lossy().as_ref()),
                    );
                    set_or_remove(&mut o, "name", name.as_deref());
                    if *tls {
                        o.insert("tls", value(true));
                    }
                    set_types(&mut o, "drop_types", drop_types);
                    set_types(&mut o, "keep_types", keep_types);
                    if antenna == Some("null") {
                        o.insert("antenna", value("null"));
                    }
                    outs.push(o);
                    (
                        format!("caster {host}:{port}/{mountpoint} ajouté à la chaîne {pipeline}"),
                        Some((secret_rel, p.to_string())),
                    )
                }
            };
            Ok(Applied::new(what, secret))
        }
        Change::CasterRemove { pipeline, index } => {
            let t = pipeline_mut(doc, pipeline)?;
            let outs = t
                .get_mut("output")
                .and_then(|o| o.as_array_of_tables_mut())
                .with_context(|| format!("chaîne {pipeline} : aucune sortie"))?;
            let label = outs
                .get(*index)
                .map(|o| {
                    format!(
                        "{} {}/{}",
                        o.get("kind").and_then(|v| v.as_str()).unwrap_or("?"),
                        o.get("host")
                            .or_else(|| o.get("listen"))
                            .or_else(|| o.get("dir"))
                            .and_then(|v| v.as_str())
                            .unwrap_or("?"),
                        o.get("mountpoint").and_then(|v| v.as_str()).unwrap_or("")
                    )
                })
                .with_context(|| format!("chaîne {pipeline} : sortie {index} introuvable"))?;
            outs.remove(*index);
            Ok(Applied::new(
                format!("sortie {label} retirée de la chaîne {pipeline}"),
                None,
            ))
        }
        Change::ReceiverAdd {
            id,
            input,
            station_id,
            antenna,
        } => {
            let id = match id.as_deref().map(clean).filter(|s| !s.is_empty()) {
                Some(i) => i,
                None => (2..)
                    .map(|n| format!("base{n}"))
                    .find(|c| !current.pipelines.iter().any(|p| p.id == *c))
                    .expect("suite infinie : un nom libre existe"),
            };
            check_id(&id)?;
            if current.pipelines.iter().any(|p| p.id == id) {
                bail!("la chaîne {id} existe déjà");
            }
            let mut inp = Table::new();
            let label = match input {
                SetupInput::Serial { device, baud } => {
                    let device = clean(device);
                    if device.is_empty() {
                        bail!("port série requis");
                    }
                    let used = current.pipelines.iter().find(|p| {
                        p.inputs
                            .iter()
                            .any(|i| matches!(i, Input::Serial { device: d, .. } if *d == device))
                    });
                    if let Some(p) = used {
                        bail!(
                            "{device} est déjà le port du récepteur de la chaîne {}",
                            p.id
                        );
                    }
                    let baud = baud.unwrap_or(115_200);
                    inp.insert("kind", value("serial"));
                    inp.insert("device", value(device.as_str()));
                    inp.insert("baud", value(i64::from(baud)));
                    format!("série {device} à {baud} bauds")
                }
                SetupInput::Tcp { address } => {
                    let address = clean(address);
                    if address
                        .rsplit_once(':')
                        .and_then(|(_, p)| p.parse::<u16>().ok())
                        .is_none()
                    {
                        bail!("adresse TCP invalide (hôte:port)");
                    }
                    inp.insert("kind", value("tcp"));
                    inp.insert("address", value(address.as_str()));
                    format!("tcp {address}")
                }
            };
            let mut t = Table::new();
            t.insert("id", value(id.as_str()));
            let mut inputs = ArrayOfTables::new();
            inputs.push(inp);
            t.insert("input", Item::ArrayOfTables(inputs));
            let antenna = antenna.as_deref().map(clean).filter(|a| !a.is_empty());
            if station_id.is_some() || antenna.is_some() {
                let mut st = Table::new();
                if let Some(s) = station_id {
                    if *s > 4095 {
                        bail!("station_id au-delà de 4095");
                    }
                    st.insert("station_id", value(i64::from(*s)));
                }
                if let Some(a) = &antenna {
                    st.insert("antenna", value(a.as_str()));
                }
                t.insert("station", Item::Table(st));
            }
            pipelines_mut(doc)?.push(t);
            Ok(Applied::new(
                format!("chaîne {id} ajoutée ({label}) ; casters à ajouter ensuite"),
                None,
            ))
        }
        Change::ReceiverRemove { id } => {
            let pipes = pipelines_mut(doc)?;
            let n = pipes.len();
            let Some(pos) = pipes
                .iter()
                .position(|t| t.get("id").and_then(|v| v.as_str()) == Some(id.as_str()))
            else {
                bail!("chaîne {id} introuvable");
            };
            if n == 1 {
                bail!(
                    "la dernière chaîne ne se retire pas : la station n'aurait plus de récepteur"
                );
            }
            pipes.remove(pos);
            // Liaison hub de cette chaîne : retirée avec elle.
            let mut hub_removed = false;
            match doc.get_mut("hub") {
                Some(Item::ArrayOfTables(a)) => {
                    let before = a.len();
                    a.retain(|t| t.get("pipeline").and_then(|v| v.as_str()) != Some(id.as_str()));
                    hub_removed = a.len() != before;
                    if a.is_empty() {
                        doc.remove("hub");
                    }
                }
                Some(Item::Table(t))
                    if t.get("pipeline").and_then(|v| v.as_str()) == Some(id.as_str()) =>
                {
                    doc.remove("hub");
                    hub_removed = true;
                }
                _ => {}
            }
            Ok(Applied::new(
                format!(
                    "chaîne {id} retirée{}",
                    if hub_removed {
                        " (et sa liaison hub)"
                    } else {
                        ""
                    }
                ),
                None,
            ))
        }
        Change::AntennaSet {
            pipeline,
            antenna,
            antenna_serial,
            antenna_height_m,
            antenna_group,
            pco_l1_neu_mm,
        } => {
            let text = |v: &Option<String>, what: &str| -> Result<Option<String>> {
                let v = v.as_deref().map(clean).filter(|x| !x.is_empty());
                if let Some(x) = &v {
                    if x.len() > 31 || !x.chars().all(|c| c.is_ascii_graphic() || c == ' ') {
                        bail!("{what} : 31 caractères ASCII au plus");
                    }
                }
                Ok(v)
            };
            let antenna = text(antenna, "type d'antenne")?.map(|a| a.to_ascii_uppercase());
            let serial = text(antenna_serial, "numéro de série de l'antenne")?;
            let group = antenna_group
                .as_deref()
                .map(clean)
                .filter(|x| !x.is_empty());
            if let Some(g) = &group {
                if g.len() > 32
                    || !g
                        .chars()
                        .all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_')
                {
                    bail!("groupe d'antenne : lettres, chiffres, - et _ (32 au plus)");
                }
            }
            if let Some(h) = antenna_height_m {
                if !(0.0..=100.0).contains(h) {
                    bail!("hauteur d'antenne hors de 0 à 100 m");
                }
            }
            if let Some(pco) = pco_l1_neu_mm {
                if pco.iter().any(|v| !v.is_finite() || v.abs() > 300.0) {
                    bail!("décalage du centre de phase hors de ±300 mm");
                }
            }
            let t = pipeline_mut(doc, pipeline)?;
            if t.get("station").is_none() {
                t.insert("station", Item::Table(Table::new()));
            }
            let st = t
                .get_mut("station")
                .and_then(|s| s.as_table_mut())
                .with_context(|| format!("chaîne {pipeline} : [pipeline.station] illisible"))?;
            set_or_remove(st, "antenna", antenna.as_deref());
            set_or_remove(st, "antenna_serial", serial.as_deref());
            set_or_remove(st, "antenna_group", group.as_deref());
            match antenna_height_m {
                Some(h) => {
                    st.insert("antenna_height_m", value((h * 1e4).round() / 1e4));
                }
                None => {
                    st.remove("antenna_height_m");
                }
            }
            match pco_l1_neu_mm {
                Some(p) => {
                    let mut a = toml_edit::Array::new();
                    for v in p {
                        a.push((v * 100.0).round() / 100.0);
                    }
                    st.insert("antenna_pco_l1_neu_mm", value(a));
                }
                None => {
                    st.remove("antenna_pco_l1_neu_mm");
                }
            }
            Ok(Applied::new(
                format!(
                    "antenne de la chaîne {pipeline} : {}{}",
                    antenna.as_deref().unwrap_or("non déclarée"),
                    group.map(|g| format!(", groupe {g}")).unwrap_or_default()
                ),
                None,
            ))
        }
        Change::OutputMove {
            pipeline,
            index,
            to,
        } => {
            if pipeline == to {
                bail!("la sortie est déjà sur la chaîne {to}");
            }
            pipeline_mut(doc, to)?;
            let o = {
                let t = pipeline_mut(doc, pipeline)?;
                let outs = t
                    .get_mut("output")
                    .and_then(|o| o.as_array_of_tables_mut())
                    .with_context(|| format!("chaîne {pipeline} : aucune sortie"))?;
                let Some(old) = outs.get(*index).cloned() else {
                    bail!("chaîne {pipeline} : sortie {index} introuvable");
                };
                outs.remove(*index);
                // Table neuve, sans position dans le fichier : écrite sous sa nouvelle chaîne.
                fresh(&old)
            };
            let label = format!(
                "{} {}",
                o.get("kind").and_then(|v| v.as_str()).unwrap_or("?"),
                o.get("mountpoint")
                    .or_else(|| o.get("listen"))
                    .or_else(|| o.get("dir"))
                    .or_else(|| o.get("device"))
                    .and_then(|v| v.as_str())
                    .unwrap_or("")
            );
            let t = pipeline_mut(doc, to)?;
            if t.get("output").is_none() {
                t.insert("output", Item::ArrayOfTables(ArrayOfTables::new()));
            }
            t.get_mut("output")
                .and_then(|o| o.as_array_of_tables_mut())
                .with_context(|| format!("chaîne {to} : [[pipeline.output]] illisible"))?
                .push(o);
            Ok(Applied::new(
                format!(
                    "sortie {} déplacée de la chaîne {pipeline} vers la chaîne {to}",
                    label.trim()
                ),
                None,
            ))
        }
        Change::SecoursSet { pipeline, from } => {
            let t = pipeline_mut(doc, pipeline)?;
            let ins = t
                .get_mut("input")
                .and_then(|o| o.as_array_of_tables_mut())
                .with_context(|| format!("chaîne {pipeline} : [[pipeline.input]] illisible"))?;
            ins.retain(|i| i.get("kind").and_then(|v| v.as_str()) != Some("chain"));
            for id in from {
                let mut i = Table::new();
                i.insert("kind", value("chain"));
                i.insert("id", value(clean(id).as_str()));
                ins.push(i);
            }
            Ok(Applied::new(
                if from.is_empty() {
                    format!("chaîne {pipeline} : plus de secours par une autre chaîne")
                } else {
                    format!("chaîne {pipeline} : secours par {}", from.join(", "))
                },
                None,
            ))
        }
        Change::CompleteSet { pipeline, from } => {
            let t = pipeline_mut(doc, pipeline)?;
            if from.is_empty() {
                t.remove("complete");
            } else {
                let mut c = Table::new();
                let mut a = toml_edit::Array::new();
                for id in from {
                    a.push(clean(id));
                }
                c.insert("from", value(a));
                t.insert("complete", Item::Table(c));
            }
            Ok(Applied::new(
                if from.is_empty() {
                    format!("chaîne {pipeline} : complément de constellations retiré")
                } else {
                    format!(
                        "chaîne {pipeline} : constellations manquantes complétées par {}",
                        from.join(", ")
                    )
                },
                None,
            ))
        }
        Change::ExperimentalAdd { id, source } => {
            let id = clean(id);
            if id.is_empty()
                || id.len() > 32
                || !id
                    .chars()
                    .all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_')
            {
                bail!("identifiant de chaîne : lettres, chiffres, - et _ (32 au plus)");
            }
            if current.pipelines.iter().any(|p| p.id == id) {
                bail!("la chaîne {id} existe déjà");
            }
            let src = current
                .pipelines
                .iter()
                .find(|p| p.id == *source)
                .with_context(|| format!("chaîne {source} introuvable"))?;
            if !src.inputs.iter().any(|i| !matches!(i, Input::Chain { .. })) {
                bail!("la chaîne {source} n'a pas de récepteur à elle : prenez celui qu'elle lit");
            }
            // Même déclaration de station que la source (position, antenne, groupe), copiée telle
            // quelle depuis le fichier : la position n'apparaît ni dans le journal ni ici.
            let station = pipelines_mut(doc)?
                .iter()
                .find(|t| t.get("id").and_then(|v| v.as_str()) == Some(source.as_str()))
                .and_then(|t| t.get("station").cloned());
            let mut t = Table::new();
            t.insert("id", value(id.as_str()));
            if let Some(Item::Table(st)) = station {
                t.insert("station", Item::Table(fresh(&st)));
            }
            let mut ins = ArrayOfTables::new();
            let mut i = Table::new();
            i.insert("kind", value("chain"));
            i.insert("id", value(source.as_str()));
            ins.push(i);
            t.insert("input", Item::ArrayOfTables(ins));
            pipelines_mut(doc)?.push(t);
            Ok(Applied::new(
                format!("chaîne expérimentale {id} ajoutée (récepteur de la chaîne {source})"),
                None,
            ))
        }
        Change::MonitorSet {
            pipeline,
            reference,
        } => {
            let t = pipeline_mut(doc, pipeline)?;
            match reference.as_deref().map(clean).filter(|x| !x.is_empty()) {
                None => {
                    t.remove("monitor");
                    Ok(Applied::new(
                        format!("chaîne {pipeline} : contrôle de position retiré"),
                        None,
                    ))
                }
                Some(r) => {
                    let mut m = Table::new();
                    m.insert("reference", value(r.as_str()));
                    t.insert("monitor", Item::Table(m));
                    Ok(Applied::new(
                        format!("chaîne {pipeline} : position de l'antenne contrôlée depuis la chaîne {r}"),
                        None,
                    ))
                }
            }
        }
        Change::NeighborAdd {
            id,
            host,
            port,
            mountpoint,
            user,
            password,
            tls,
        } => {
            let id = clean(id);
            let host = clean(host);
            let mountpoint = clean(mountpoint);
            if id.is_empty()
                || id.len() > 32
                || !id
                    .chars()
                    .all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_')
            {
                bail!("identifiant de chaîne : lettres, chiffres, - et _ (32 au plus)");
            }
            if current.pipelines.iter().any(|p| p.id == id) {
                bail!("la chaîne {id} existe déjà");
            }
            if host.is_empty() || host.contains(['/', ' ', ':']) {
                bail!("adresse du caster invalide (nom d'hôte ou adresse IP, sans port)");
            }
            if mountpoint.is_empty() || mountpoint.contains(['/', ' ']) {
                bail!("point de montage invalide");
            }
            let mut i = Table::new();
            i.insert("kind", value("ntrip"));
            i.insert("host", value(host.as_str()));
            i.insert("port", value(i64::from(*port)));
            i.insert("mountpoint", value(mountpoint.as_str()));
            let user = user.as_deref().map(clean).filter(|u| !u.is_empty());
            set_or_remove(&mut i, "user", user.as_deref());
            if *tls {
                i.insert("tls", value(true));
            }
            let mut secret = None;
            if let Some(pw) = password.as_deref().filter(|p| !p.is_empty()) {
                let rel = PathBuf::from(format!("secrets/voisine-{}", slug(&id)));
                i.insert("password_file", value(rel.to_string_lossy().as_ref()));
                secret = Some((rel, pw.to_string()));
            }
            let mut t = Table::new();
            t.insert("id", value(id.as_str()));
            let mut ins = ArrayOfTables::new();
            ins.push(i);
            t.insert("input", Item::ArrayOfTables(ins));
            pipelines_mut(doc)?.push(t);
            Ok(Applied::new(
                format!("base voisine {id} ajoutée ({host}:{port}/{mountpoint}, sans sortie)"),
                secret,
            ))
        }
        Change::AntennaGroupSet { pipelines, group } => {
            let group = group.as_deref().map(clean).filter(|x| !x.is_empty());
            if let Some(g) = &group {
                if g.len() > 32
                    || !g
                        .chars()
                        .all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_')
                {
                    bail!("groupe d'antenne : lettres, chiffres, - et _ (32 au plus)");
                }
            }
            for id in pipelines {
                let t = pipeline_mut(doc, id)?;
                if t.get("station").is_none() {
                    t.insert("station", Item::Table(Table::new()));
                }
                let st = t
                    .get_mut("station")
                    .and_then(|s| s.as_table_mut())
                    .with_context(|| format!("chaîne {id} : [pipeline.station] illisible"))?;
                set_or_remove(st, "antenna_group", group.as_deref());
            }
            Ok(Applied::new(
                match &group {
                    Some(g) => format!(
                        "chaînes {} sur la même antenne (groupe {g})",
                        pipelines.join(", ")
                    ),
                    None => format!(
                        "groupe d'antenne retiré des chaînes {}",
                        pipelines.join(", ")
                    ),
                },
                None,
            ))
        }
        Change::Model {
            model,
            a,
            b,
            group,
            id,
            priority,
        } => {
            if a == b {
                bail!("choisissez deux récepteurs différents");
            }
            for x in [a, b] {
                if !current.pipelines.iter().any(|p| p.id == *x) {
                    bail!("chaîne {x} introuvable");
                }
            }
            let steps: Vec<Change> = match model.as_str() {
                "secours" => vec![Change::SecoursSet {
                    pipeline: a.clone(),
                    from: vec![b.clone()],
                }],
                "complement" => {
                    let g = group
                        .clone()
                        .filter(|g| !g.trim().is_empty())
                        .or_else(|| {
                            current
                                .pipelines
                                .iter()
                                .find(|p| p.id == *a)
                                .and_then(|p| p.station.as_ref())
                                .and_then(|s| s.antenna_group.clone())
                        })
                        .unwrap_or_else(|| format!("antenne-{a}"));
                    let exp = id
                        .clone()
                        .filter(|x| !x.trim().is_empty())
                        .unwrap_or_else(|| format!("{a}-exp"));
                    vec![
                        Change::AntennaGroupSet {
                            pipelines: vec![a.clone(), b.clone()],
                            group: Some(g),
                        },
                        Change::ExperimentalAdd {
                            id: exp.clone(),
                            source: a.clone(),
                        },
                        Change::CompleteSet {
                            pipeline: exp,
                            from: vec![b.clone()],
                        },
                    ]
                }
                // Correction en temps réel : b complète les constellations manquantes de a et
                // prend son relais ; tous les casters de a reçoivent ce flux.
                "temps_reel" => {
                    let g = group
                        .clone()
                        .filter(|g| !g.trim().is_empty())
                        .or_else(|| {
                            current
                                .pipelines
                                .iter()
                                .find(|p| p.id == *a)
                                .and_then(|p| p.station.as_ref())
                                .and_then(|s| s.antenna_group.clone())
                        })
                        .unwrap_or_else(|| format!("antenne-{a}"));
                    vec![
                        Change::AntennaGroupSet {
                            pipelines: vec![a.clone(), b.clone()],
                            group: Some(g),
                        },
                        Change::SecoursSet {
                            pipeline: a.clone(),
                            from: vec![b.clone()],
                        },
                        Change::CompleteSet {
                            pipeline: a.clone(),
                            from: vec![b.clone()],
                        },
                    ]
                }
                // Base expérimentale SSR à deux récepteurs : a (UM982) pour Centipède, b
                // (mosaic-X5) pour le hub, le SSR et le RINEX ; même antenne. Pas de secours
                // croisé : si un récepteur tombe, seule la fonction prioritaire est reprise par
                // l'autre (Centipède par défaut).
                "ssr" => {
                    let (to, from) = match priority.as_deref().map(str::trim) {
                        None | Some("") | Some("centipede") => (a.clone(), b.clone()),
                        Some("ssr") => (b.clone(), a.clone()),
                        Some(o) => bail!("priorité « {o} » inconnue (centipede ou ssr)"),
                    };
                    let g = group
                        .clone()
                        .filter(|g| !g.trim().is_empty())
                        .or_else(|| {
                            current
                                .pipelines
                                .iter()
                                .find(|p| p.id == *a)
                                .and_then(|p| p.station.as_ref())
                                .and_then(|s| s.antenna_group.clone())
                        })
                        .unwrap_or_else(|| format!("antenne-{a}"));
                    // Les casters de Centipède (sorties NTRIP hors hub) rangés sur B passent sur A :
                    // B ne sert que le hub, le SSR et le RINEX. Du dernier au premier, pour que
                    // les rangs restent justes.
                    let first = current
                        .pipelines
                        .first()
                        .map(|p| p.id.as_str())
                        .unwrap_or("");
                    let hub_hosts: Vec<String> = current
                        .hub
                        .iter()
                        .filter(|h| h.pipeline.as_deref().unwrap_or(first) == b.as_str())
                        .filter_map(|h| {
                            reqwest::Url::parse(&h.url)
                                .ok()?
                                .host_str()
                                .map(str::to_owned)
                        })
                        .collect();
                    let mut moves: Vec<Change> = current
                        .pipelines
                        .iter()
                        .find(|p| p.id == *b)
                        .map(|p| {
                            p.outputs
                                .iter()
                                .enumerate()
                                // Sortie vers le hub : nommée « Hub de RTK Community » (appairage), ou
                                // sans nom vers l'hôte du hub.
                                .filter(|(_, o)| {
                                    matches!(o, Output::Ntrip { host, name, .. }
                                    if match name.as_deref() {
                                        Some(n) => n != "Hub de RTK Community",
                                        None => !hub_hosts.contains(host),
                                    })
                                })
                                .map(|(i, _)| Change::OutputMove {
                                    pipeline: b.clone(),
                                    index: i,
                                    to: a.clone(),
                                })
                                .collect()
                        })
                        .unwrap_or_default();
                    moves.reverse();
                    let mut steps = moves;
                    steps.extend(vec![
                        Change::AntennaGroupSet {
                            pipelines: vec![a.clone(), b.clone()],
                            group: Some(g),
                        },
                        Change::SecoursSet {
                            pipeline: from.clone(),
                            from: vec![],
                        },
                        Change::SecoursSet {
                            pipeline: to,
                            from: vec![from],
                        },
                        Change::RecordingSet {
                            pipeline: b.clone(),
                            index: None,
                            kind: rinex(),
                            version: v402(),
                            period: "daily".into(),
                            interval_s: 1.0,
                            keep_days: 30,
                            gzip: true,
                            hatanaka: false,
                            marker: None,
                            dir: None,
                            push: None,
                        },
                    ]);
                    steps
                }
                "rinex" => vec![Change::RecordingSet {
                    pipeline: b.clone(),
                    index: None,
                    kind: rinex(),
                    version: v402(),
                    period: "daily".into(),
                    interval_s: 1.0,
                    keep_days: 30,
                    gzip: true,
                    hatanaka: false,
                    marker: None,
                    dir: None,
                    push: None,
                }],
                o => bail!("modèle « {o} » inconnu (ssr, temps_reel, secours, complement, rinex)"),
            };
            let mut what = Vec::new();
            let mut secrets = Vec::new();
            for c in &steps {
                let cur = Config::parse(&doc.to_string())
                    .context("configuration intermédiaire illisible")?;
                let r = apply(doc, c, &cur)?;
                what.push(r.what);
                secrets.extend(r.secrets);
            }
            if model == "ssr" {
                let done =
                    Config::parse(&doc.to_string()).context("configuration finale illisible")?;
                let w = ssr_hub_checks(&done, b);
                if w.is_empty() {
                    what.push(format!(
                        "sortie hub de {b} vérifiée : flux complet, antenne réelle en 1033"
                    ));
                } else {
                    what.push(format!(
                        "pour Ginan, reste à faire : {} (bouton « Vérifier pour Ginan » ensuite)",
                        w.join(" ; ")
                    ));
                }
            }
            Ok(Applied {
                what: format!("modèle {model} : {}", what.join(" ; ")),
                secrets,
            })
        }
        Change::HubRotate {
            pipeline,
            expected_config,
            chain,
        } => {
            if crate::pairing::config_fingerprint(current)? != *expected_config {
                bail!("configuration modifiée depuis le démarrage");
            }
            let index = current
                .hub
                .iter()
                .position(|h| &h.pipeline == pipeline)
                .context("liaison de rotation absente")?;
            let (key, history) = crate::key_rotation_state::advance(
                &current.hub[index],
                chain,
                horodate::Horodate::now(),
            )?
            .context("aucune rotation nouvelle")?;
            let item = doc.get_mut("hub").context("liaison absente")?;
            let table = match item {
                Item::Table(t) if index == 0 => t,
                Item::ArrayOfTables(a) => a.get_mut(index).context("liaison absente")?,
                _ => bail!("forme de liaison invalide"),
            };
            table.insert("update_signing_key", value(key));
            table.insert("update_key_history", value(history));
            Ok(Applied::new(
                "rotation vérifiée de la clé de publication".into(),
                None,
            ))
        }
        Change::HubPaired {
            pipeline,
            url,
            token,
            ca_pem,
            signing_key,
            replace,
            expected_config,
            more,
            casters,
        } => {
            let actual = crate::pairing::config_fingerprint(current)?;
            if &actual != expected_config {
                bail!("configuration modifiée depuis la demande : recommencer");
            }
            if rtkc_pairing::parse_pub(signing_key).is_none() {
                bail!("clé de publication invalide");
            }
            let first = current
                .pipelines
                .first()
                .map(|p| p.id.as_str())
                .unwrap_or("");
            // Un récepteur ou plusieurs (même démarche, 11/11) : une liaison [[hub]] chacun.
            let all: Vec<(String, String)> = std::iter::once((pipeline.clone(), token.clone()))
                .chain(more.iter().cloned())
                .collect();
            let mut secrets = Vec::new();
            let mut done = Vec::new();
            for (pipeline, token) in &all {
                if !replace
                    && current
                        .hub
                        .iter()
                        .any(|h| h.pipeline.as_deref().unwrap_or(first) == pipeline)
                {
                    bail!("confirmation de remplacement de liaison requise");
                }
                let applied = apply(
                    doc,
                    &Change::HubSet {
                        pipeline: pipeline.clone(),
                        url: url.clone(),
                        token: Some(token.clone()),
                        ca_pem: Some(ca_pem.clone()),
                        telemetry: false,
                        receiver_updates: false,
                    },
                    current,
                )?;
                let link = doc
                    .get_mut("hub")
                    .and_then(Item::as_array_of_tables_mut)
                    .and_then(|a| {
                        a.iter_mut().find(|l| {
                            l.get("pipeline").and_then(Item::as_str) == Some(pipeline.as_str())
                        })
                    })
                    .context("liaison appairée introuvable")?;
                link.remove("update_key_history");
                link.insert("update_signing_key", value(signing_key));
                link.insert("receiver_updates", value(false));
                // Clé épinglée par l'appairage, mais aucune mise à jour à distance sans l'accord
                // explicite du propriétaire (Réglages › Station › Hub).
                if !link.contains_key("update") {
                    link.insert("update", value(false));
                }
                // Fresh files: failure before configuration commit must preserve the previous binding.
                let unique = uuid::Uuid::new_v4().simple().to_string();
                for (path, content) in applied.secrets {
                    let is_ca = path.extension().is_some_and(|e| e == "pem");
                    let path = PathBuf::from(format!(
                        "secrets/pairing-{unique}-{}",
                        if is_ca { "ca.pem" } else { "token" }
                    ));
                    link.insert(
                        if is_ca { "ca_file" } else { "token_file" },
                        value(path.to_string_lossy().as_ref()),
                    );
                    secrets.push((path, content));
                }
                done.push(pipeline.clone());
            }
            // Sortie vers le caster du hub, avec les identifiants générés par le hub : remplace
            // une sortie déjà tournée vers ce point de montage, sinon s'ajoute (l'appelant ne
            // propose que les sorties qui ont leur place dans l'édition).
            let mut outs = Vec::new();
            for c in casters {
                let Some(p) = current.pipelines.iter().find(|p| p.id == c.pipeline) else {
                    continue;
                };
                let index = p.outputs.iter().position(|o| {
                    matches!(o, Output::Ntrip { host, port, mountpoint, .. }
                        if *host == c.host && *port == c.port && *mountpoint == c.mountpoint)
                });
                let applied = apply(
                    doc,
                    &Change::CasterSet {
                        pipeline: c.pipeline.clone(),
                        index,
                        host: c.host.clone(),
                        port: c.port,
                        mountpoint: c.mountpoint.clone(),
                        version: 2,
                        user: Some(c.user.clone()),
                        password: Some(c.password.clone()),
                        name: Some("Hub de RTK Community".into()),
                        tls: false,
                        drop_types: vec![],
                        keep_types: vec![],
                        antenna: None,
                    },
                    current,
                )?;
                secrets.extend(applied.secrets);
                outs.push(format!("{} → {}", c.pipeline, c.mountpoint));
            }
            Ok(Applied {
                what: format!(
                    "liaison appairée {} {}{}",
                    if done.len() > 1 {
                        "des chaînes"
                    } else {
                        "de la chaîne"
                    },
                    done.join(", "),
                    if outs.is_empty() {
                        String::new()
                    } else {
                        format!(" ; caster du hub : {}", outs.join(", "))
                    }
                ),
                secrets,
            })
        }
        Change::HubSet {
            pipeline,
            url,
            token,
            ca_pem,
            telemetry,
            receiver_updates,
        } => {
            let url = clean(url).trim_end_matches('/').to_string();
            crate::hub::check_url(&url)?;
            if !current.pipelines.iter().any(|p| p.id == *pipeline) {
                bail!("chaîne {pipeline} introuvable");
            }
            let first = current
                .pipelines
                .first()
                .map(|p| p.id.clone())
                .unwrap_or_default();
            let token = token.as_deref().map(str::trim).filter(|x| !x.is_empty());
            if let Some(t) = token {
                if !t.starts_with("st1.") || t.len() > 4096 || t.contains(char::is_whitespace) {
                    bail!("jeton de station invalide (« st1.… », donné par l'opérateur du hub)");
                }
            }
            let ca = ca_pem.as_deref().map(str::trim).filter(|x| !x.is_empty());
            if let Some(c) = ca {
                if !c.contains("-----BEGIN CERTIFICATE-----") || c.len() > 65_536 {
                    bail!("AC du hub : certificat PEM attendu (-----BEGIN CERTIFICATE-----)");
                }
            }
            // Toutes les liaisons en [[hub]] nommées, l'ancienne forme [hub] comprise.
            let mut links: Vec<Table> = match doc.remove("hub") {
                Some(Item::ArrayOfTables(a)) => a.into_iter().collect(),
                Some(Item::Table(t)) => vec![t],
                _ => vec![],
            };
            for l in links.iter_mut() {
                if l.get("pipeline").is_none() {
                    l.insert("pipeline", value(first.as_str()));
                }
            }
            let pos = links.iter().position(|l| {
                l.get("pipeline").and_then(|v| v.as_str()) == Some(pipeline.as_str())
            });
            // A renewed credential must not overwrite the currently referenced file
            // before the configuration snapshot commits. Old backups keep their keys.
            let renewal_suffix = format!("-{}", uuid::Uuid::new_v4().simple());
            let mut secrets = Vec::new();
            let k = match pos {
                Some(k) => k,
                None => {
                    links.push(Table::new());
                    links.len() - 1
                }
            };
            let link = &mut links[k];
            link.insert("url", value(url.as_str()));
            link.insert("pipeline", value(pipeline.as_str()));
            let tok_rel = PathBuf::from(format!("secrets/hub-{}{renewal_suffix}", slug(pipeline)));
            match token {
                Some(t) => {
                    link.insert("token_file", value(tok_rel.to_string_lossy().as_ref()));
                    secrets.push((tok_rel, t.to_string()));
                }
                None if link.get("token_file").is_some() => {}
                None => bail!("jeton de station requis pour une nouvelle liaison"),
            }
            if let Some(c) = ca {
                let rel = PathBuf::from(format!(
                    "secrets/hub-ca-{}{renewal_suffix}.pem",
                    slug(pipeline)
                ));
                link.insert("ca_file", value(rel.to_string_lossy().as_ref()));
                secrets.push((rel, c.to_string()));
            }
            if *telemetry {
                link.insert("telemetry", value(true));
            } else {
                link.remove("telemetry");
            }
            if *receiver_updates {
                link.insert("receiver_updates", value(true));
            } else {
                link.remove("receiver_updates");
            }
            let mut a = ArrayOfTables::new();
            for l in links {
                a.push(l);
            }
            doc.insert("hub", Item::ArrayOfTables(a));
            Ok(Applied {
                what: format!(
                    "liaison hub de la chaîne {pipeline} : {url}{}",
                    if token.is_some() {
                        " (jeton changé)"
                    } else {
                        ""
                    }
                ),
                secrets,
            })
        }
        Change::HubRemove { pipeline } => {
            let first = current
                .pipelines
                .first()
                .map(|p| p.id.clone())
                .unwrap_or_default();
            let mine = |t: &Table| {
                t.get("pipeline")
                    .and_then(|v| v.as_str())
                    .unwrap_or(first.as_str())
                    == pipeline.as_str()
            };
            let removed = match doc.get_mut("hub") {
                Some(Item::ArrayOfTables(a)) => {
                    let before = a.len();
                    a.retain(|t| !mine(t));
                    let r = a.len() != before;
                    if a.is_empty() {
                        doc.remove("hub");
                    }
                    r
                }
                Some(Item::Table(t)) if mine(t) => {
                    doc.remove("hub");
                    true
                }
                _ => false,
            };
            if !removed {
                bail!("la chaîne {pipeline} n'a pas de liaison hub");
            }
            Ok(Applied::new(
                format!("liaison hub de la chaîne {pipeline} retirée"),
                None,
            ))
        }
        Change::HubStationUpdates { enabled } => {
            let Some(links) = doc.get_mut("hub").and_then(Item::as_array_of_tables_mut) else {
                bail!("station non reliée au hub");
            };
            if links.is_empty() {
                bail!("station non reliée au hub");
            }
            for l in links.iter_mut() {
                l.insert("update", value(*enabled));
            }
            Ok(Applied::new(
                if *enabled {
                    "mises à jour de la Station par le hub autorisées".into()
                } else {
                    "mises à jour de la Station par le hub refusées".into()
                },
                None,
            ))
        }
        Change::RecordingSet {
            pipeline,
            index,
            kind,
            version,
            period,
            interval_s,
            keep_days,
            gzip,
            hatanaka,
            marker,
            dir,
            push,
        } => {
            let push = push.as_deref().map(clean).filter(|v| !v.is_empty());
            if let Some(r) = &push {
                if kind != "rinex" {
                    bail!("envoi (push) : enregistrement RINEX seulement");
                }
                crate::backup::check_remote(r).context("envoi (push)")?;
            }
            if kind != "rinex" && kind != "rtcm" {
                bail!("enregistrement : rinex ou rtcm");
            }
            if kind == "rinex" && !matches!(version.as_str(), "3.04" | "3.05" | "4.02") {
                bail!("version RINEX : 3.04, 3.05 ou 4.02");
            }
            if period != "hourly" && period != "daily" {
                bail!("découpage : hourly (horaire) ou daily (quotidien)");
            }
            let dir = dir
                .as_deref()
                .map(clean)
                .filter(|d| !d.is_empty())
                .unwrap_or_else(|| format!("enregistrements/{}", slug(pipeline)));
            if dir.contains("..") {
                bail!("dossier d'enregistrement invalide");
            }
            let marker = marker.as_deref().map(clean).filter(|m| !m.is_empty());
            let t = pipeline_mut(doc, pipeline)?;
            if t.get("output").is_none() {
                t.insert("output", Item::ArrayOfTables(ArrayOfTables::new()));
            }
            let outs = t
                .get_mut("output")
                .and_then(|o| o.as_array_of_tables_mut())
                .with_context(|| format!("chaîne {pipeline} : [[pipeline.output]] illisible"))?;
            let mut o = Table::new();
            o.insert(
                "kind",
                value(if kind == "rinex" { "rinex" } else { "file" }),
            );
            o.insert("dir", value(dir.as_str()));
            if kind == "rinex" {
                o.insert("version", value(version.as_str()));
                o.insert("period", value(period.as_str()));
                o.insert("interval_s", value(*interval_s));
                if !*gzip {
                    o.insert("gzip", value(false));
                }
                if *hatanaka {
                    o.insert("hatanaka", value(true));
                }
                if let Some(m) = &marker {
                    o.insert("marker", value(m.as_str()));
                }
                if let Some(r) = &push {
                    o.insert("push", value(r.as_str()));
                }
            }
            o.insert("keep_days", value(i64::from(*keep_days)));
            let what = match index {
                Some(i) => {
                    let old = outs
                        .get(*i)
                        .with_context(|| format!("chaîne {pipeline} : sortie {i} introuvable"))?;
                    let k = old.get("kind").and_then(|v| v.as_str()).unwrap_or("");
                    if k != "rinex" && k != "file" {
                        bail!("chaîne {pipeline} : la sortie {i} n'est pas un enregistrement");
                    }
                    if let Some(slot) = outs.get_mut(*i) {
                        *slot = o;
                    }
                    format!("enregistrement {kind} modifié dans la chaîne {pipeline} ({dir})")
                }
                None => {
                    outs.push(o);
                    format!("enregistrement {kind} ajouté à la chaîne {pipeline} ({dir})")
                }
            };
            Ok(Applied::new(what, None))
        }
        Change::PositionSet {
            pipeline,
            lat,
            lon,
            h,
            ecef,
            antenna_height_m,
            frame,
            origin,
        } => {
            let t = pipeline_mut(doc, pipeline)?;
            if t.get("station").is_none() {
                t.insert("station", Item::Table(Table::new()));
            }
            let st = t
                .get_mut("station")
                .and_then(|s| s.as_table_like_mut())
                .with_context(|| format!("chaîne {pipeline} : [pipeline.station] illisible"))?;
            match (lat, lon, h, ecef) {
                (_, _, _, Some(e)) => {
                    let r = (e[0] * e[0] + e[1] * e[1] + e[2] * e[2]).sqrt();
                    if !e.iter().all(|v| v.is_finite()) || !(6_300_000.0..6_400_000.0).contains(&r)
                    {
                        bail!("position ECEF hors limites (à la surface de la Terre, en mètres)");
                    }
                    let mut arr = toml_edit::Array::new();
                    for v in e {
                        arr.push((v * 1e4).round() / 1e4);
                    }
                    st.remove("llh");
                    st.insert("ecef", value(arr));
                }
                (Some(lat), Some(lon), Some(h), None) => {
                    if !(-90.0..=90.0).contains(lat)
                        || !(-180.0..=180.0).contains(lon)
                        || !(-500.0..=9000.0).contains(h)
                    {
                        bail!("position hors limites");
                    }
                    let mut arr = toml_edit::Array::new();
                    arr.push((lat * 1e9).round() / 1e9);
                    arr.push((lon * 1e9).round() / 1e9);
                    arr.push((h * 1e4).round() / 1e4);
                    st.remove("ecef");
                    st.insert("llh", value(arr));
                }
                _ => bail!("position incomplète : latitude, longitude et hauteur, ou X, Y, Z"),
            }
            if let Some(a) = antenna_height_m {
                st.insert("antenna_height_m", value((a * 1e4).round() / 1e4));
            }
            for (key, v, max) in [("frame", frame, 32usize), ("origin", origin, 160)] {
                match v.as_deref().map(clean).filter(|v| !v.is_empty()) {
                    Some(v) if v.chars().count() > max => {
                        bail!("{key} : {max} caractères au plus")
                    }
                    Some(v) => {
                        st.insert(key, value(v.as_str()));
                    }
                    None if v.is_some() => {
                        st.remove(key);
                    }
                    None => {}
                }
            }
            // La position n'est pas écrite dans le journal (coordonnée de la station).
            Ok(Applied::new(
                format!("position déclarée de la chaîne {pipeline} remplacée"),
                None,
            ))
        }
        Change::LocalSet {
            pipeline,
            index,
            kind,
            listen,
            mountpoint,
            user,
            password,
            max_clients,
            device,
            baud,
        } => {
            let listen = listen.as_deref().map(clean).filter(|v| !v.is_empty());
            let mountpoint = mountpoint.as_deref().map(clean).filter(|v| !v.is_empty());
            let user = user.as_deref().map(clean).filter(|v| !v.is_empty());
            let password = password.as_deref().filter(|v| !v.is_empty());
            let mut o = Table::new();
            let mut secret = None;
            let what = match kind.as_str() {
                "ntrip_caster" => {
                    let l = listen.context("adresse d'écoute requise (0.0.0.0:2101)")?;
                    let m = mountpoint.context("point de montage requis")?;
                    o.insert("kind", value("ntrip_caster"));
                    o.insert("listen", value(l.as_str()));
                    o.insert("mountpoint", value(m.as_str()));
                    if let Some(u) = &user {
                        o.insert("user", value(u.as_str()));
                        let rel =
                            PathBuf::from(format!("secrets/local-{}-{}", slug(pipeline), slug(&m)));
                        o.insert("password_file", value(rel.to_string_lossy().as_ref()));
                        match password {
                            Some(p) => secret = Some((rel, p.to_string())),
                            None => {
                                // Modification sans nouveau mot de passe : celui en place reste.
                                let had = index.and_then(|i| {
                                    current
                                        .pipelines
                                        .iter()
                                        .find(|p| p.id == *pipeline)
                                        .and_then(|p| p.outputs.get(i))
                                        .and_then(|o| match o {
                                            Output::NtripCaster { secret, .. } => {
                                                secret.password_file.clone()
                                            }
                                            _ => None,
                                        })
                                });
                                match had {
                                    Some(f) => {
                                        o.insert(
                                            "password_file",
                                            value(f.to_string_lossy().as_ref()),
                                        );
                                    }
                                    None => bail!("mot de passe requis avec un utilisateur"),
                                }
                            }
                        }
                    }
                    if let Some(n) = max_clients {
                        o.insert("max_clients", value(*n as i64));
                    }
                    format!("caster local {l}/{m}")
                }
                "tcp_server" => {
                    let l = listen.context("adresse d'écoute requise (0.0.0.0:5016)")?;
                    o.insert("kind", value("tcp_server"));
                    o.insert("listen", value(l.as_str()));
                    if let Some(n) = max_clients {
                        o.insert("max_clients", value(*n as i64));
                    }
                    format!("serveur tcp {l}")
                }
                "serial" => {
                    let d = device
                        .as_deref()
                        .map(clean)
                        .filter(|v| !v.is_empty())
                        .context("port série requis")?;
                    let b = baud.unwrap_or(38_400);
                    o.insert("kind", value("serial"));
                    o.insert("device", value(d.as_str()));
                    o.insert("baud", value(i64::from(b)));
                    format!("série {d} à {b} bauds")
                }
                k => bail!("sortie locale inconnue : {k}"),
            };
            let t = pipeline_mut(doc, pipeline)?;
            if t.get("output").is_none() {
                t.insert("output", Item::ArrayOfTables(ArrayOfTables::new()));
            }
            let outs = t
                .get_mut("output")
                .and_then(|o| o.as_array_of_tables_mut())
                .with_context(|| format!("chaîne {pipeline} : [[pipeline.output]] illisible"))?;
            let what = match index {
                Some(i) => {
                    let old = outs
                        .get(*i)
                        .with_context(|| format!("chaîne {pipeline} : sortie {i} introuvable"))?;
                    let k = old.get("kind").and_then(|v| v.as_str()).unwrap_or("");
                    if !matches!(k, "ntrip_caster" | "tcp_server" | "serial") {
                        bail!("chaîne {pipeline} : la sortie {i} n'est pas une sortie locale");
                    }
                    if old.get("enabled").and_then(|v| v.as_bool()) == Some(false) {
                        o.insert("enabled", value(false));
                    }
                    if let Some(slot) = outs.get_mut(*i) {
                        *slot = o;
                    }
                    format!("{what} modifié dans la chaîne {pipeline}")
                }
                None => {
                    outs.push(o);
                    format!("{what} ajouté à la chaîne {pipeline}")
                }
            };
            Ok(Applied::new(what, secret))
        }
        Change::OutputEnable {
            pipeline,
            index,
            enabled,
        } => {
            let t = pipeline_mut(doc, pipeline)?;
            let outs = t
                .get_mut("output")
                .and_then(|o| o.as_array_of_tables_mut())
                .with_context(|| format!("chaîne {pipeline} : aucune sortie"))?;
            let o = outs
                .get_mut(*index)
                .with_context(|| format!("chaîne {pipeline} : sortie {index} introuvable"))?;
            let label = format!(
                "{} {}{}",
                o.get("kind").and_then(|v| v.as_str()).unwrap_or("?"),
                o.get("host")
                    .or_else(|| o.get("listen"))
                    .or_else(|| o.get("dir"))
                    .and_then(|v| v.as_str())
                    .unwrap_or("?"),
                o.get("mountpoint")
                    .and_then(|v| v.as_str())
                    .map(|m| format!("/{m}"))
                    .unwrap_or_default()
            );
            if *enabled {
                o.remove("enabled");
            } else {
                o.insert("enabled", value(false));
            }
            Ok(Applied::new(
                format!(
                    "sortie {label} de la chaîne {pipeline} {}",
                    if *enabled { "reprise" } else { "suspendue" }
                ),
                None,
            ))
        }
        Change::PipelineEnable { id, enabled } => {
            if !*enabled
                && current
                    .pipelines
                    .iter()
                    .filter(|p| p.enabled && p.id != *id)
                    .count()
                    == 0
            {
                bail!("la dernière chaîne en service ne se suspend pas : la station n'aurait plus rien à faire");
            }
            let t = pipeline_mut(doc, id)?;
            if *enabled {
                t.remove("enabled");
            } else {
                t.insert("enabled", value(false));
            }
            Ok(Applied::new(
                format!(
                    "chaîne {id} {}",
                    if *enabled { "reprise" } else { "suspendue" }
                ),
                None,
            ))
        }
        Change::InputBaud {
            pipeline,
            index,
            baud,
        } => {
            if ![
                9_600, 19_200, 38_400, 57_600, 115_200, 230_400, 460_800, 921_600,
            ]
            .contains(baud)
            {
                bail!("vitesse {baud} inconnue");
            }
            let t = pipeline_mut(doc, pipeline)?;
            let ins = t
                .get_mut("input")
                .and_then(|o| o.as_array_of_tables_mut())
                .with_context(|| format!("chaîne {pipeline} : aucune entrée"))?;
            let i = ins
                .get_mut(*index)
                .with_context(|| format!("chaîne {pipeline} : entrée {index} introuvable"))?;
            if i.get("kind").and_then(|v| v.as_str()) != Some("serial") {
                bail!("chaîne {pipeline} : l'entrée {index} n'est pas un port série");
            }
            i.insert("baud", value(i64::from(*baud)));
            Ok(Applied::new(
                format!("chaîne {pipeline} : port du récepteur à {baud} bauds"),
                None,
            ))
        }
        Change::NotifySet {
            ntfy,
            ntfy_token,
            webhook,
            webhook_token,
            telegram_chat_id,
            telegram_token,
            email_to,
            email_smtp,
            email_user,
            email_password,
            email_from,
            min_level,
            quiet_s,
            resolved,
        } => {
            let opt = |v: &Option<String>| v.as_deref().map(clean).filter(|x| !x.is_empty());
            let tok = |v: &Option<String>| {
                v.as_deref()
                    .map(str::trim)
                    .filter(|x| !x.is_empty())
                    .map(str::to_string)
            };
            let (ntfy, webhook, chat) = (opt(ntfy), opt(webhook), opt(telegram_chat_id));
            let had = current.notify.clone().unwrap_or_default();
            let email = opt(email_to);
            let mut n = crate::notify::NotifyConfig {
                ntfy: ntfy.clone(),
                webhook: webhook.clone(),
                telegram_chat_id: chat.clone(),
                email_to: email.clone(),
                email_smtp: email.as_ref().and(opt(email_smtp)),
                email_user: email.as_ref().and(opt(email_user)),
                email_from: email.as_ref().and(opt(email_from)),
                min_level: clean(min_level),
                quiet_s: *quiet_s,
                resolved: *resolved,
                ..Default::default()
            };
            let mut secrets = Vec::new();
            // Jeton : nouveau (écrit), sinon celui en place pour le même canal, sinon aucun.
            let mut keep = |given: Option<String>,
                            file: &str,
                            old: Option<PathBuf>,
                            on: bool|
             -> Option<PathBuf> {
                if !on {
                    return None;
                }
                match given {
                    Some(t) => {
                        let rel = PathBuf::from(file);
                        secrets.push((rel.clone(), t));
                        Some(rel)
                    }
                    None => old,
                }
            };
            n.ntfy_token_file = keep(
                tok(ntfy_token),
                "secrets/notify-ntfy",
                had.ntfy_token_file.clone(),
                ntfy.is_some(),
            );
            n.webhook_token_file = keep(
                tok(webhook_token),
                "secrets/notify-webhook",
                had.webhook_token_file.clone(),
                webhook.is_some(),
            );
            n.telegram_token_file = keep(
                tok(telegram_token),
                "secrets/notify-telegram",
                had.telegram_token_file.clone(),
                chat.is_some(),
            );
            n.email_password_file = keep(
                tok(email_password),
                "secrets/notify-smtp",
                had.email_password_file.clone(),
                n.email_user.is_some(),
            );
            n.validate()?;
            let mut t = Table::new();
            set_or_remove(&mut t, "ntfy", n.ntfy.as_deref());
            set_or_remove(
                &mut t,
                "ntfy_token_file",
                n.ntfy_token_file
                    .as_ref()
                    .map(|p| p.to_string_lossy().into_owned())
                    .as_deref(),
            );
            set_or_remove(&mut t, "webhook", n.webhook.as_deref());
            set_or_remove(
                &mut t,
                "webhook_token_file",
                n.webhook_token_file
                    .as_ref()
                    .map(|p| p.to_string_lossy().into_owned())
                    .as_deref(),
            );
            set_or_remove(&mut t, "telegram_chat_id", n.telegram_chat_id.as_deref());
            set_or_remove(
                &mut t,
                "telegram_token_file",
                n.telegram_token_file
                    .as_ref()
                    .map(|p| p.to_string_lossy().into_owned())
                    .as_deref(),
            );
            set_or_remove(&mut t, "email_to", n.email_to.as_deref());
            set_or_remove(&mut t, "email_smtp", n.email_smtp.as_deref());
            set_or_remove(&mut t, "email_user", n.email_user.as_deref());
            set_or_remove(
                &mut t,
                "email_password_file",
                n.email_password_file
                    .as_ref()
                    .map(|p| p.to_string_lossy().into_owned())
                    .as_deref(),
            );
            set_or_remove(&mut t, "email_from", n.email_from.as_deref());
            t.insert("min_level", value(n.min_level.as_str()));
            t.insert("quiet_s", value(n.quiet_s as i64));
            if !n.resolved {
                t.insert("resolved", value(false));
            }
            doc.insert("notify", Item::Table(t));
            let mut names = Vec::new();
            if n.ntfy.is_some() {
                names.push("ntfy");
            }
            if n.webhook.is_some() {
                names.push("webhook");
            }
            if n.telegram_chat_id.is_some() {
                names.push("Telegram");
            }
            if n.email_to.is_some() {
                names.push("courriel");
            }
            Ok(Applied {
                what: format!(
                    "alertes envoyées : {} (niveau {} et plus{})",
                    names.join(", "),
                    n.min_level,
                    if secrets.is_empty() {
                        ""
                    } else {
                        ", jeton changé"
                    }
                ),
                secrets,
            })
        }
        Change::NotifyRemove => {
            if doc.remove("notify").is_none() {
                bail!("aucune alerte envoyée n'est réglée");
            }
            Ok(Applied::new("alertes envoyées retirées".into(), None))
        }
        Change::UiPasswordSet { .. } => {
            bail!("le mot de passe se change par l'API de connexion, pas dans station.toml")
        }
        Change::UiReadProtect { enabled } => {
            if doc.get("api").is_none() {
                doc.insert("api", Item::Table(Table::new()));
            }
            let api = doc
                .get_mut("api")
                .and_then(|a| a.as_table_like_mut())
                .context("[api] illisible")?;
            // Anciens réglages du code d'action : retirés au passage.
            api.remove("admin_without_code");
            api.remove("local_without_code");
            if *enabled {
                if api.get("user").is_none() {
                    api.insert("user", value("admin"));
                }
            } else if api.remove("user").is_none() {
                bail!("la lecture est déjà libre");
            }
            Ok(Applied::new(
                if *enabled {
                    "lecture des pages réservée aux utilisateurs connectés".into()
                } else {
                    "lecture des pages libre ; les changements demandent toujours la connexion"
                        .into()
                },
                None,
            ))
        }
        Change::ConfigRestore { .. } => {
            // Traité par `rewrite` (il faut lire la copie à côté de station.toml).
            bail!("retour à une copie : par rewrite")
        }
        Change::StationName { name, tagline } => {
            let name: String = clean(name).chars().take(64).collect();
            if doc.get("station").is_none() {
                doc.insert("station", Item::Table(Table::new()));
            }
            let st = doc
                .get_mut("station")
                .and_then(|s| s.as_table_like_mut())
                .context("[station] illisible")?;
            st.insert("name", value(name.as_str()));
            if let Some(t) = tagline {
                let t: String = clean(t).chars().take(80).collect();
                if t.is_empty() {
                    st.remove("tagline");
                } else {
                    st.insert("tagline", value(t.as_str()));
                }
            }
            Ok(Applied::new(format!("nom de la station : {name}"), None))
        }
    }
}

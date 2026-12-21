use super::*;

// ---------------------------------------------------------------------------------------------
// Coordinateur

#[allow(clippy::too_many_arguments)]
fn diag(
    class: &str,
    chains: Vec<String>,
    level: &'static str,
    confidence: f64,
    title: String,
    cause: String,
    agents: Vec<&'static str>,
    evidence: Vec<String>,
    actions: Vec<&str>,
) -> Diagnosis {
    let key = if chains.is_empty() {
        class.to_string()
    } else {
        format!("{class}@{}", chains.join(","))
    };
    Diagnosis {
        key,
        class: class.to_string(),
        family: family_of(class),
        title,
        cause,
        level,
        confidence,
        agents,
        chains,
        evidence,
        actions: actions.into_iter().map(String::from).collect(),
        scope: "inconnu",
        fleet: None,
        since_utc: None,
    }
}

fn agents_of(fs: &[&Finding]) -> Vec<&'static str> {
    let mut v: Vec<&'static str> = fs.iter().map(|f| f.agent).collect();
    v.sort_unstable();
    v.dedup();
    v
}

fn texts(fs: &[&Finding]) -> Vec<String> {
    fs.iter()
        .map(|f| match &f.chain {
            Some(c) => format!("[{}] {} : {}", f.agent, c, f.text),
            None => format!("[{}] {}", f.agent, f.text),
        })
        .collect()
}

/// Rapproche les constats en diagnostics. Pure, testable.
pub fn coordinate(o: &Obs, f: &[Finding]) -> Vec<Diagnosis> {
    let mut used = vec![false; f.len()];
    let mut out = Vec::new();
    let pick = |pred: &dyn Fn(&Finding) -> bool| -> Vec<usize> {
        f.iter()
            .enumerate()
            .filter(|(_, x)| pred(x))
            .map(|(i, _)| i)
            .collect()
    };
    let refs = |ix: &[usize]| -> Vec<&Finding> { ix.iter().map(|i| &f[*i]).collect() };

    // 1. Alimentation : la sous-tension explique les décrochages du récepteur.
    let power = pick(&|x| x.class == "materiel.undervoltage");
    if !power.is_empty() {
        let rx = pick(&|x| {
            matches!(
                x.class.as_str(),
                "flux.input_flapping" | "flux.receiver_silent" | "flux.input_down"
            )
        });
        let mut ix = power.clone();
        ix.extend(&rx);
        let conf = if rx.is_empty() { 0.75 } else { 0.9 };
        out.push(diag(
            "diag.power",
            vec![],
            "critical",
            conf,
            "Alimentation insuffisante".into(),
            if rx.is_empty() {
                "la tension d'alimentation du micro-ordinateur passe sous le seuil".into()
            } else {
                "la sous-tension explique les décrochages du récepteur (alimenté par le port USB)".into()
            },
            agents_of(&refs(&ix)),
            texts(&refs(&ix)),
            vec![
                "Brancher une alimentation officielle (5,1 V 3 A pour un Pi 4, 5 V 5 A pour un Pi 5) et un câble court",
                "Alimenter le récepteur à part (hub USB alimenté) s'il tire sur le port du Pi",
            ],
        ));
        for i in ix {
            used[i] = true;
        }
    }

    // 2. Accès internet : toutes les sorties NTRIP injoignables (au moins deux casters différents
    //    ou le hub injoignable lui aussi) alors que le récepteur répond.
    let net = pick(&|x| matches!(x.class.as_str(), "flux.caster_unreachable" | "flux.dns"));
    if !net.is_empty() {
        let hosts: BTreeSet<String> = o
            .chains
            .iter()
            .flat_map(|c| c.outputs.iter())
            .filter(|s| s.kind == "ntrip" && s.state != "disabled")
            .filter_map(|s| s.host.clone())
            .collect();
        let down_hosts: BTreeSet<String> = o
            .chains
            .iter()
            .flat_map(|c| c.outputs.iter())
            .filter(|s| {
                s.kind == "ntrip"
                    && !matches!(s.state.as_str(), "connected" | "waiting_data" | "disabled")
            })
            .filter_map(|s| s.host.clone())
            .collect();
        let all_down = !hosts.is_empty() && down_hosts == hosts;
        let hub_down = o.hub.configured && o.hub.linked == Some(false);
        let hub_up = o.hub.configured && o.hub.linked == Some(true);
        if all_down && (hosts.len() >= 2 || hub_down) {
            out.push(diag(
                "diag.internet",
                vec![],
                "critical",
                if hub_down { 0.9 } else { 0.75 },
                "Accès internet de la station coupé".into(),
                format!(
                    "aucun caster ne répond ({}){}",
                    hosts.iter().cloned().collect::<Vec<_>>().join(", "),
                    if hub_down { ", le hub non plus" } else { "" }
                ),
                agents_of(&refs(&net)),
                texts(&refs(&net)),
                vec![
                    "Vérifier la box, le câble réseau ou le Wi-Fi de la station",
                    "Les enregistrements locaux continuent : rien ne sera perdu",
                ],
            ));
            for i in &net {
                used[*i] = true;
            }
        } else if hub_up || !all_down {
            for i in &net {
                let x = &f[*i];
                out.push(diag(
                    "diag.casters",
                    x.chain.clone().into_iter().collect(),
                    "warning",
                    if hub_up { 0.8 } else { 0.6 },
                    "Caster injoignable".into(),
                    format!(
                        "{} ; l'accès internet de la station fonctionne{}",
                        x.text,
                        if hub_up {
                            " (le hub répond)"
                        } else {
                            " (d'autres sorties sont reliées)"
                        }
                    ),
                    vec![x.agent],
                    texts(&[x]),
                    vec![
                        "Vérifier l'adresse et le port du caster (Réglages)",
                        "Le caster peut être en panne : consulter son exploitant",
                    ],
                ));
                used[*i] = true;
            }
        }
    }

    // 3. Refus des casters : cause sûre, geste précis.
    for i in pick(&|x| {
        matches!(
            x.class.as_str(),
            "flux.caster_auth" | "flux.caster_mount" | "flux.caster_mount_taken"
        )
    }) {
        let x = &f[i];
        let (title, actions): (&str, Vec<&str>) = match x.class.as_str() {
            "flux.caster_auth" => ("Identifiants refusés par le caster", vec!["Corriger l'utilisateur ou le mot de passe du caster (Réglages)", "Vérifier que le compte est actif chez l'exploitant du caster"]),
            "flux.caster_mount" => ("Point de montage inconnu du caster", vec!["Corriger le nom du point de montage (Réglages ; la casse compte)", "Déclarer le point de montage chez l'exploitant du caster"]),
            _ => ("Point de montage déjà alimenté par une autre source", vec!["Arrêter l'autre source (ancien RTKBase, autre Pi) ou choisir un autre point de montage", "Le contrôle de doublon du hub peut confirmer"]),
        };
        out.push(diag(
            x.class.as_str(),
            x.chain.clone().into_iter().collect(),
            "critical",
            0.95,
            title.into(),
            x.text.clone(),
            vec![x.agent],
            texts(&[x]),
            actions,
        ));
        used[i] = true;
    }

    // 4. Récepteur : muet, injoignable, décrochages.
    for class in [
        "flux.input_down",
        "flux.receiver_silent",
        "flux.input_flapping",
    ] {
        for i in pick(&|x| x.class == class) {
            if used[i] {
                continue;
            }
            let x = &f[i];
            let dclass = match class {
                "flux.input_down" => "diag.receiver_down",
                "flux.receiver_silent" => "diag.receiver_silent",
                _ => "diag.receiver_flapping",
            };
            let (title, cause, actions): (&str, &str, Vec<&str>) = match class {
                "flux.input_down" => ("Récepteur injoignable", "la station n'arrive plus à ouvrir l'entrée (port série, USB ou adresse TCP)", vec!["Vérifier le câble USB/série et l'alimentation du récepteur", "Maintenance > Écouter pour voir ce qu'il émet"]),
                "flux.receiver_silent" => ("Récepteur relié mais muet", "l'entrée est ouverte mais aucune trame n'arrive : vitesse série, messages désactivés ou récepteur figé", vec!["Maintenance > Écouter, puis Configurer pour remettre les messages", "Débrancher et rebrancher le récepteur s'il est figé"]),
                _ => ("Récepteur qui décroche", "reconnexions répétées : câble USB, connecteur, alimentation du récepteur ou port partagé", vec!["Changer le câble USB (court, blindé) ou le port", "Vérifier qu'aucun autre programme n'ouvre le même port (ancien str2str)"]),
            };
            out.push(diag(
                dclass,
                x.chain.clone().into_iter().collect(),
                x.level,
                0.7,
                title.into(),
                cause.into(),
                vec![x.agent],
                texts(&[x]),
                actions,
            ));
            used[i] = true;
        }
    }

    // 5. Signal : antenne commune (toutes les chaînes d'un groupe), récepteur ou câble propre à
    //    une chaîne, brouillage d'une bande, constellation absente, masque.
    let cn0 = pick(&|x| matches!(x.class.as_str(), "signal.cn0_low" | "signal.cn0_drop"));
    if !cn0.is_empty() {
        let hit: BTreeSet<String> = cn0.iter().filter_map(|i| f[*i].chain.clone()).collect();
        let mut groups: BTreeMap<String, Vec<String>> = BTreeMap::new();
        for c in o.chains.iter().filter(|c| !c.suspended) {
            if let Some(g) = &c.group {
                groups.entry(g.clone()).or_default().push(c.id.clone());
            }
        }
        let mut done: BTreeSet<String> = BTreeSet::new();
        for (g, members) in &groups {
            if members.len() < 2 {
                continue;
            }
            let n_hit = members.iter().filter(|m| hit.contains(*m)).count();
            if n_hit == members.len() {
                let ix: Vec<usize> = cn0
                    .iter()
                    .copied()
                    .filter(|i| f[*i].chain.as_ref().is_some_and(|c| members.contains(c)))
                    .collect();
                out.push(diag("diag.antenna_group", members.clone(), "warning", 0.85, format!("Antenne ou câble commun du groupe {g}"),
                    "toutes les chaînes branchées sur cette antenne perdent du signal en même temps : antenne, câble d'antenne, répartiteur ou neige/eau sur l'antenne".into(),
                    agents_of(&refs(&ix)), texts(&refs(&ix)),
                    vec!["Inspecter l'antenne (neige, eau, choc) et serrer les connecteurs", "Vérifier le répartiteur et son alimentation (préampli)"]));
                done.extend(members.iter().cloned());
            } else if n_hit > 0 {
                for m in members.iter().filter(|m| hit.contains(*m)) {
                    let ix: Vec<usize> = cn0
                        .iter()
                        .copied()
                        .filter(|i| f[*i].chain.as_deref() == Some(m.as_str()))
                        .collect();
                    out.push(diag("diag.receiver_rf", vec![m.clone()], "warning", 0.8, format!("Câble ou entrée antenne du récepteur {m}"),
                        "les autres récepteurs du même groupe d'antenne gardent leur signal : la perte est après le répartiteur".into(),
                        agents_of(&refs(&ix)), texts(&refs(&ix)),
                        vec!["Changer le câble entre le répartiteur et ce récepteur", "Vérifier le connecteur d'antenne du récepteur"]));
                    done.insert(m.clone());
                }
            }
        }
        for i in &cn0 {
            let x = &f[*i];
            if x.chain.as_ref().is_some_and(|c| done.contains(c)) {
                used[*i] = true;
                continue;
            }
            out.push(diag("diag.antenna", x.chain.clone().into_iter().collect(), x.level, 0.65, "Signal affaibli sur toutes les bandes".into(),
                "antenne, câble d'antenne ou connecteur (eau), neige sur l'antenne, ou nouvelle obstruction proche".into(),
                vec![x.agent], texts(&[x]),
                vec!["Inspecter l'antenne et son câble", "Comparer avec les autres bases du réseau (hub) : une baisse commune vient de l'ionosphère"]));
        }
        for i in cn0 {
            used[i] = true;
        }
    }
    for i in pick(&|x| x.class.starts_with("signal.band_drop:")) {
        let x = &f[i];
        let b = x.class.rsplit(':').next().unwrap_or("");
        out.push(diag(&format!("diag.interference:{b}"), x.chain.clone().into_iter().collect(), "warning", 0.6,
            format!("Brouillage probable sur {}", band_name(b)),
            "une seule bande perd du signal : émetteur proche sur cette fréquence (radio, répéteur, radar), préampli ou filtre de l'antenne".into(),
            vec![x.agent], texts(&[x]),
            vec!["Chercher un nouvel émetteur proche (antennes radio, LTE, radar) et éloigner l'antenne", "Une antenne avec filtre (SAW) protège des émetteurs voisins"]));
        used[i] = true;
    }
    for i in pick(&|x| x.class.starts_with("signal.sys_missing:")) {
        let x = &f[i];
        let s = x.class.rsplit(':').next().unwrap_or("");
        out.push(diag(&format!("diag.constellation:{s}"), x.chain.clone().into_iter().collect(), "warning", 0.7,
            format!("{} absent du flux", sys_name(s)),
            "signaux désactivés dans le récepteur (configuration, mise à jour du firmware) ou constellation indisponible".into(),
            vec![x.agent], texts(&[x]),
            vec!["Maintenance > Configurer : vérifier que la constellation et ses messages MSM sont activés", "Si d'autres bases la perdent aussi, c'est la constellation : rien à faire"]));
        used[i] = true;
    }
    for i in pick(&|x| matches!(x.class.as_str(), "signal.sats_low" | "signal.sats_drop")) {
        let x = &f[i];
        out.push(diag("diag.sky", x.chain.clone().into_iter().collect(), "warning", 0.5, "Moins de satellites que d'habitude".into(),
            "nouvelle obstruction (bâtiment, arbre, échafaudage), masque d'élévation changé dans le récepteur, ou constellation réduite".into(),
            vec![x.agent], texts(&[x]),
            vec!["Regarder la vue du ciel : un secteur vide indique une obstruction", "Vérifier le masque d'élévation du récepteur (10° conseillés)"]));
        used[i] = true;
    }

    // 6. Le reste, un diagnostic par constat, avec la cause et les gestes de sa classe.
    for (i, x) in f.iter().enumerate() {
        if used[i] {
            continue;
        }
        let (class, title, cause, conf, actions): (&str, &str, &str, f64, Vec<&str>) = match x.class.as_str() {
            "materiel.temp_rising" => ("diag.heat", "Surchauffe prévue", "la température monte régulièrement", 0.7, vec!["Aérer le boîtier, l'ombrer ou ajouter un dissipateur ou un ventilateur"]),
            "materiel.disk_forecast" => ("diag.disk", "Disque bientôt plein", "les enregistrements remplissent le disque plus vite qu'ils ne sont purgés", 0.8, vec!["Réduire la durée de conservation des enregistrements (Réglages)", "Envoyer les RINEX vers un dépôt (envoi) et garder moins de jours en local"]),
            "materiel.memory_growth" => ("diag.memory", "Mémoire de la station en hausse continue", "possible fuite de mémoire", 0.5, vec!["Télécharger le rapport de diagnostic (Diagnostics) pour le signaler", "Redémarrer la station si la mémoire devient critique"]),
            "materiel.cpu" => ("diag.cpu", "Processeur saturé", "trop de traitements pour ce micro-ordinateur", 0.6, vec!["Désactiver les sorties inutiles ou espacer les enregistrements", "Regarder Système › Machine : quel processus consomme"]),
            "materiel.clock" => ("diag.clock", "Horloge non synchronisée", "NTP n'a pas synchronisé l'horloge", 0.8, vec!["Vérifier l'accès au port UDP 123 ou le service systemd-timesyncd"]),
            "materiel.throttled" => ("diag.power", "Processeur bridé", "température ou alimentation", 0.6, vec!["Voir Système › Machine : température et alimentation"]),
            "materiel.undervoltage_past" => ("diag.power_past", "Sous-tension passée", "une baisse de tension a eu lieu depuis le démarrage", 0.6, vec!["Surveiller ; si elle revient, changer l'alimentation"]),
            "flux.latency" => ("diag.latency", "Latence du flux en hausse", "processeur chargé, débit série trop faible pour les messages demandés, ou réseau", 0.55, vec!["Augmenter la vitesse série du récepteur (Réglages > vitesse)", "Réduire les messages ou la cadence"]),
            "flux.unplugged_long" => ("diag.unplugged", "Récepteur débranché depuis longtemps", "le récepteur de cette chaîne n'est plus branché ; sa chaîne l'attend toujours", 0.6, vec!["Le rebrancher : la chaîne reprend seule", "S'il n'est plus là, retirer la chaîne (Réglages, Périphériques USB)"]),
            "flux.local_output" => ("diag.local_output", "Sortie locale en erreur", "port occupé, périphérique absent ou droits", 0.6, vec!["Vérifier le port ou le périphérique (Réglages)"]),
            "position.autonomous_offset" => ("diag.position_autonomous", "Écart de position autonome", "coordonnée déclarée à vérifier ou biais des observations de code", 0.6, vec!["Vérifier le repère et la coordonnée déclarée", "Confirmer par une mesure indépendante avant toute correction"]),
            "position.receiver_offset" => ("diag.position", "Position du récepteur différente de la position déclarée", "récepteur reconfiguré, coordonnée déclarée erronée ou antenne déplacée", 0.8, vec!["Comparer avec le contrôle de position du hub", "Maintenance : remettre la position de la station dans le récepteur, ou corriger la coordonnée déclarée"]),
            "position.hub_moved" => ("diag.position_hub", "Antenne déplacée selon le hub", "le hub mesure un écart soutenu à la position de référence", 0.85, vec!["Vérifier le support de l'antenne", "Ne rien corriger sans le rapport du hub : il propose la nouvelle coordonnée"]),
            "position.fix_changed" => ("diag.fix_changed", "Position fixe du récepteur changée", "quelqu'un a reprogrammé le récepteur, ou un relevé vient de se terminer", 0.6, vec!["S'assurer que ce changement était voulu"]),
            "archives.push_failed" => ("diag.push", "Envoi des enregistrements en échec", "dépôt rclone injoignable ou identifiants refusés", 0.7, vec!["Vérifier le dépôt avec « rclone lsd » sur la station", "Les fichiers restent en local jusqu'à leur purge"]),
            "archives.write_error" => ("diag.records", "Enregistrement arrêté", "dossier absent, disque plein ou droits", 0.8, vec!["Vérifier le disque et les droits du dossier d'enregistrement"]),
            _ => ("diag.other", "Constat", "", 0.4, vec![]),
        };
        out.push(diag(
            class,
            x.chain.clone().into_iter().collect(),
            x.level,
            conf,
            title.into(),
            if cause.is_empty() {
                x.text.clone()
            } else {
                cause.into()
            },
            vec![x.agent],
            texts(&[x]),
            actions,
        ));
        used[i] = true;
    }

    // 7. Contexte du réseau : une famille touchée sur d'autres bases a une cause extérieure.
    if let Some(fc) = &o.hub.fleet {
        for d in &mut out {
            match fc.events.iter().find(|e| e.family == d.family) {
                Some(e) if e.count >= 2 => {
                    d.scope = "commun";
                    let others = e.count.saturating_sub(u32::from(e.includes_you));
                    d.fleet = Some(format!(
                        "vu aussi sur {others} autre(s) base(s) du réseau sur {} : {}",
                        e.total,
                        if e.cause.is_empty() {
                            "cause probablement extérieure à la station"
                        } else {
                            e.cause.as_str()
                        }
                    ));
                    if matches!(
                        d.family.as_str(),
                        "signal.cn0"
                            | "signal.sats"
                            | "signal.band"
                            | "flux.caster"
                            | "flux.caster_refused"
                    ) || d.family.starts_with("signal.sys")
                    {
                        if d.level != "critical" || d.family != "flux.caster_refused" {
                            d.level = "info";
                        }
                        d.confidence = (d.confidence * 0.8 * 100.0).round() / 100.0;
                        d.actions.insert(
                            0,
                            "Cause commune à plusieurs bases : rien à faire sur cette station"
                                .into(),
                        );
                    }
                }
                _ if fc.reporting >= 3 => {
                    d.scope = "local";
                    d.fleet = Some(format!(
                        "propre à cette station ({} bases suivies par le hub n'ont rien de tel)",
                        fc.reporting.saturating_sub(1)
                    ));
                }
                _ => {}
            }
        }
    }
    out
}

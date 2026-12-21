/*
 * Station de RTK Community : « Les agents de la station » — six agents internes (signal, flux, matériel,
 * position, enregistrements, coordinateur), sans IA externe : diagnostics avec cause probable,
 * confiance, indices et gestes conseillés, contexte du réseau rendu par le hub.
 * Se dessine dans #agents ; lit GET api/agents toutes les 15 s.
 */
(function () {
  'use strict';
  const esc = (v) => String(v ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
  const root = () => document.getElementById("agents");
  const LV = { critical: ["error", "critique"], warning: ["warn", "attention"], info: ["info", "information"] };
  const ST = { ok: ["ok", "rien à signaler"], info: ["info", "information"], watch: ["warn", "attention"], alert: ["error", "alerte"] };
  const SCOPE = { commun: "commun à plusieurs bases", local: "propre à cette station", inconnu: "" };
  const CSS = `
  #agents .ag { display: grid; grid-template-columns: repeat(auto-fit, minmax(170px, 1fr)); gap: 8px; margin: 8px 0 12px; }
  #agents .ag div { border: 1px solid var(--line); border-radius: 10px; padding: 8px 10px; }
  #agents .ag b { display: flex; align-items: center; gap: 6px; }
  #agents .ag small { display: block; color: var(--muted); font-size: 13px; margin-top: 2px; }
  #agents .pill { display: inline-block; font-size: 13px; padding: 1px 8px; border-radius: 99px; border: 1px solid var(--line); color: var(--muted); margin-left: 6px; }
  #agents .pill.commun { border-color: var(--accent); color: var(--accent); }
  #agents .dg { border: 1px solid var(--line); border-left-width: 4px; border-radius: 10px; padding: 8px 12px; margin: 8px 0; }
  #agents .dg.error { border-left-color: var(--crit-ink); } #agents .dg.warn { border-left-color: var(--warn-ink); } #agents .dg.info { border-left-color: var(--accent); }
  #agents .dg h4 { margin: 0 0 4px; font-size: 1rem; display: flex; align-items: center; gap: 6px; flex-wrap: wrap; }
  #agents .dg p { margin: 2px 0; } #agents .dg ul { margin: 4px 0 2px 18px; padding: 0; }
  #agents .mut { color: var(--muted); font-size: .85rem; }
  #agents .who { font-weight: 700; padding: 1px 8px; border-radius: 6px; background: color-mix(in srgb, var(--accent) 16%, transparent); }
  #agents .lv { font-size: 13px; font-weight: 600; } #agents .lv.error { color: var(--crit-ink); } #agents .lv.warn { color: var(--warn-ink); } #agents .lv.info { color: var(--accent); }
  #agents .dot { width: 10px; height: 10px; border-radius: 50%; background: var(--muted); display: inline-block; flex: none; }
  #agents .dot.ok { background: var(--ok); } #agents .dot.warn { background: var(--warn); } #agents .dot.error { background: var(--err); } #agents .dot.info { background: var(--accent); }
  #agents ul.events { list-style: none; padding: 0; margin: 6px 0 0; } #agents ul.events li { padding: 4px 0; border-bottom: 1px solid var(--line); }
  #agents ul.events time { color: var(--muted); font-size: .85rem; margin-right: 8px; }
  #agents details { margin-top: 4px; } #agents details li { font-size: .85rem; }
  `;
  let LAST = null;
  function dot(cls) { return `<span class="dot ${cls}"></span>`; }
  function render() {
    const el = root(); if (!el || !LAST) return;
    const r = LAST;
    const cards = (r.agents || []).map((a) => {
      const [cls, txt] = ST[a.state] || ST.ok;
      return `<div><b>${dot(cls)}${esc(a.name)}</b><small>${esc(a.role)}</small><small>${a.findings ? `${a.findings} problème(s) relevé(s) — ${esc(txt)}` : esc(txt)}</small>${a.note ? `<small>${esc(a.note)}</small>` : ""}</div>`;
    }).join("");
    const diags = (r.diagnoses || []).map((d) => {
      const [cls, lv] = LV[d.level] || LV.info;
      const scope = SCOPE[d.scope] ? `<span class="pill ${d.scope === "commun" ? "commun" : ""}">${esc(SCOPE[d.scope])}</span>` : "";
      // Le récepteur concerné d'abord : on voit tout de suite de quel récepteur il s'agit.
      const who = (d.chains || []).length ? `<span class="who">${esc(d.chains.join(", "))}</span>` : "";
      return `<div class="dg ${cls}"><h4>${dot(cls)}${who}${esc(d.title)}<span class="lv ${cls}">${esc(lv)}</span>${scope}<span class="pill">confiance ${Math.round((d.confidence || 0) * 100)} %</span></h4>
        <p>${esc(d.cause)}</p>${d.fleet ? `<p class="mut">${esc(d.fleet)}</p>` : ""}
        ${(d.actions || []).length ? `<ul>${d.actions.map((x) => `<li>${esc(x)}</li>`).join("")}</ul>` : ""}
        <details><summary class="mut">Indices (${(d.evidence || []).length}) · contrôles : ${esc((d.agents || []).join(", "))}${d.since_utc ? ` · depuis ${esc(new Date(d.since_utc).toLocaleString())}` : ""}</summary><ul>${(d.evidence || []).map((x) => `<li>${esc(x)}</li>`).join("")}</ul></details></div>`;
    }).join("");
    const ev = (r.events || []).slice(0, 40).map((e) => {
      const what = e.event === "resolved" ? "résolu" : e.event === "changed" ? "changé" : "levé";
      return `<li><time>${esc(new Date(e.at_utc).toLocaleString())}</time>${esc(what)} — ${esc(e.title)}</li>`;
    }).join("");
    const fleet = r.fleet ? `<p class="mut">Réseau : ${r.fleet.reporting} base(s) envoient leurs diagnostics au hub ; ${(r.fleet.events || []).length ? (r.fleet.events || []).map((e) => `${esc(e.label)} (${e.count}/${e.total})`).join(", ") : "aucun mode commun en ce moment"}.</p>` : "";
    window.RtkcUI.morph(el.querySelector(".body"), `<div class="ag">${cards}</div>
      ${diags || `<p>${dot("ok")} Rien à signaler : aucun problème détecté.</p>`}
      ${fleet}
      <details><summary class="mut">Journal des diagnostics</summary><ul class="events">${ev || `<li class="mut">Aucun diagnostic levé depuis le démarrage.</li>`}</ul></details>
      <p class="mut">Les diagnostics conseillent : aucun geste n'est fait à votre place. Calcul sur la station même, toutes les ${r.step_s || 30} s, sans IA externe ni coût${r.at_utc ? ` · dernier pas ${esc(new Date(r.at_utc).toLocaleTimeString())}` : ""}.</p>`);
  }
  async function load() {
    try { const x = await fetch("api/agents", { cache: "no-store" }); if (x.ok) { LAST = await x.json(); render(); } }
    catch (e) { /* la page d'état signale déjà l'injoignabilité */ }
  }
  function init() {
    const el = root(); if (!el) return;
    const st = document.createElement("style"); st.textContent = CSS; document.head.appendChild(st);
    el.innerHTML = `<h3>Diagnostics de la station</h3><p class="mut">Six contrôles automatiques surveillent le récepteur, le signal, les flux, le matériel, la position et les enregistrements, et rapprochent leurs constats de ceux des autres bases du réseau.</p><p class="mut gloss" style="font-size:13px">Un « constat » est un problème relevé ; le Coordinateur rassemble les constats des autres agents et donne la cause la plus probable. C/N0 : force du signal reçu (en dB-Hz, plus c'est haut, mieux c'est). Jour sidéral : 23 h 56 min, le temps que les satellites GPS reviennent au même endroit du ciel.</p><div class="body">${window.RtkcUI.skeleton("tuiles")}</div>`;
    load(); setInterval(load, 15000);
  }
  if (window.RtkcI18n) window.RtkcI18n.add("en", {
    "Diagnostics de la station": "Station diagnostics",
    "Six contrôles automatiques surveillent le récepteur, le signal, les flux, le matériel, la position et les enregistrements, et rapprochent leurs constats de ceux des autres bases du réseau.": "Six automatic checks watch the receiver, the signal, the streams, the hardware, the position and the recordings, and match their findings against the other bases of the network.",
    "Rien à signaler : aucun problème détecté.": "Nothing to report: no problem detected.",
    "Journal des diagnostics": "Diagnosis log", "Aucun diagnostic levé depuis le démarrage.": "No diagnosis raised since start.",
    "rien à signaler": "nothing to report", "information": "information", "attention": "attention", "alerte": "alert", "critique": "critical",
    "commun à plusieurs bases": "shared by several bases", "propre à cette station": "specific to this station",
    "Signal": "Signal", "Flux": "Streams", "Matériel": "Hardware", "Position": "Position", "Enregistrements": "Recordings", "Coordinateur": "Coordinator", "Un « constat » est un problème relevé ; le Coordinateur rassemble les constats des autres agents et donne la cause la plus probable. C/N0 : force du signal reçu (en dB-Hz, plus c'est haut, mieux c'est). Jour sidéral : 23 h 56 min, le temps que les satellites GPS reviennent au même endroit du ciel.": "A “finding” is a problem detected; the Coordinator gathers the other agents' findings and gives the most probable cause. C/N0: received signal strength (dB-Hz, higher is better). Sidereal day: 23 h 56 min, the time for GPS satellites to come back to the same place in the sky.",
    "satellites et C/N0 par bande, comparés au même ciel les jours précédents": "satellites and C/N0 per band, compared with the same sky on previous days",
    "récepteur, latence, casters et sorties locales": "receiver, latency, casters and local outputs",
    "température et prévision, alimentation, disque, mémoire, horloge": "temperature and forecast, power, disk, memory, clock",
    "position fixe du récepteur et contrôle de position du hub": "receiver fixed position and hub position check",
    "RINEX et RTCM en écriture, envois": "RINEX and RTCM writing, uploads",
    "rapproche les constats, cause la plus probable, contexte du réseau": "matches findings, most likely cause, network context",
    "ciel appris sur tout le jour sidéral": "sky learned over the whole sidereal day",
    "contexte du réseau pas encore rendu par le hub": "network context not yet returned by the hub",
    "sans hub : diagnostics locaux seulement": "no hub: local diagnoses only",
    "résolu": "resolved", "changé": "changed", "levé": "raised", "Lecture…": "Reading…",
    "Alimentation insuffisante": "Insufficient power supply", "Accès internet de la station coupé": "Station internet access down",
    "Caster injoignable": "Caster unreachable", "Identifiants refusés par le caster": "Credentials refused by the caster",
    "Point de montage inconnu du caster": "Mountpoint unknown to the caster", "Point de montage déjà alimenté par une autre source": "Mountpoint already fed by another source",
    "Récepteur injoignable": "Receiver unreachable", "Récepteur relié mais muet": "Receiver connected but silent", "Récepteur qui décroche": "Receiver dropping out",
    "Signal affaibli sur toutes les bandes": "Weaker signal on all bands", "Moins de satellites que d'habitude": "Fewer satellites than usual",
    "Surchauffe prévue": "Overheating expected", "Disque bientôt plein": "Disk filling up", "Mémoire de la station en hausse continue": "Station memory growing steadily",
    "Processeur saturé": "CPU saturated", "Horloge non synchronisée": "Clock not synchronised", "Processeur bridé": "CPU throttled", "Sous-tension passée": "Past under-voltage",
    "Latence du flux en hausse": "Stream latency rising", "Sortie locale en erreur": "Local output error",
    "Écart de position autonome": "Autonomous position offset", "coordonnée déclarée à vérifier ou biais des observations de code": "declared coordinate to check or code observation biases", "Vérifier le repère et la coordonnée déclarée": "Check the reference frame and declared coordinate", "Confirmer par une mesure indépendante avant toute correction": "Confirm with an independent measurement before any correction", "Position du récepteur différente de la position déclarée": "Receiver position differs from the declared position",
    "Antenne déplacée selon le hub": "Antenna moved according to the hub", "Position fixe du récepteur changée": "Receiver fixed position changed",
    "Envoi des enregistrements en échec": "Recording upload failing", "Enregistrement arrêté": "Recording stopped",
    "la tension d'alimentation du micro-ordinateur passe sous le seuil": "the computer's supply voltage drops below the threshold",
    "la sous-tension explique les décrochages du récepteur (alimenté par le port USB)": "the under-voltage explains the receiver drop-outs (powered from the USB port)",
    "la station n'arrive plus à ouvrir l'entrée (port série, USB ou adresse TCP)": "the station can no longer open the input (serial port, USB or TCP address)",
    "l'entrée est ouverte mais aucune trame n'arrive : vitesse série, messages désactivés ou récepteur figé": "the input is open but no frame arrives: serial speed, messages disabled or frozen receiver",
    "reconnexions répétées : câble USB, connecteur, alimentation du récepteur ou port partagé": "repeated reconnections: USB cable, connector, receiver power or shared port",
    "tous les récepteurs branchés sur cette antenne perdent du signal en même temps : antenne, câble d'antenne, répartiteur ou neige/eau sur l'antenne": "all chains on this antenna lose signal at once: antenna, antenna cable, splitter or snow/water on the antenna",
    "les autres récepteurs du même groupe d'antenne gardent leur signal : la perte est après le répartiteur": "the other receivers on the same antenna keep their signal: the loss is after the splitter",
    "antenne, câble d'antenne ou connecteur (eau), neige sur l'antenne, ou nouvelle obstruction proche": "antenna, antenna cable or connector (water), snow on the antenna, or a new nearby obstruction",
    "une seule bande perd du signal : émetteur proche sur cette fréquence (radio, répéteur, radar), préampli ou filtre de l'antenne": "a single band loses signal: nearby transmitter on that frequency (radio, repeater, radar), antenna preamp or filter",
    "signaux désactivés dans le récepteur (configuration, mise à jour du firmware) ou constellation indisponible": "signals disabled in the receiver (configuration, firmware update) or constellation unavailable",
    "nouvelle obstruction (bâtiment, arbre, échafaudage), masque d'élévation changé dans le récepteur, ou constellation réduite": "new obstruction (building, tree, scaffolding), elevation mask changed in the receiver, or reduced constellation",
    "la température monte régulièrement": "the temperature keeps rising", "les enregistrements remplissent le disque plus vite qu'ils ne sont purgés": "recordings fill the disk faster than they are purged",
    "possible fuite de mémoire": "possible memory leak", "trop de traitements pour ce micro-ordinateur": "too much processing for this computer",
    "NTP n'a pas synchronisé l'horloge": "NTP has not synchronised the clock", "température ou alimentation": "temperature or power supply",
    "une baisse de tension a eu lieu depuis le démarrage": "a voltage drop occurred since start",
    "processeur chargé, débit série trop faible pour les messages demandés, ou réseau": "busy CPU, serial speed too low for the requested messages, or network",
    "port occupé, périphérique absent ou droits": "port busy, device missing or permissions",
    "récepteur reconfiguré, coordonnée déclarée erronée ou antenne déplacée": "receiver reconfigured, wrong declared coordinate or antenna moved",
    "le hub mesure un écart soutenu à la position de référence": "the hub measures a sustained offset from the reference position",
    "quelqu'un a reprogrammé le récepteur, ou un relevé vient de se terminer": "someone reprogrammed the receiver, or a survey just ended",
    "dépôt rclone injoignable ou identifiants refusés": "rclone remote unreachable or credentials refused", "dossier absent, disque plein ou droits": "missing folder, full disk or permissions",
    "Brancher une alimentation officielle (5,1 V 3 A pour un Pi 4, 5 V 5 A pour un Pi 5) et un câble court": "Use an official power supply (5.1 V 3 A for a Pi 4, 5 V 5 A for a Pi 5) and a short cable",
    "Alimenter le récepteur à part (hub USB alimenté) s'il tire sur le port du Pi": "Power the receiver separately (powered USB hub) if it draws on the Pi's port",
    "Vérifier la box, le câble réseau ou le Wi-Fi de la station": "Check the router, the network cable or the station's Wi-Fi",
    "Les enregistrements locaux continuent : rien ne sera perdu": "Local recordings go on: nothing will be lost",
    "Vérifier l'adresse et le port du caster (Réglages)": "Check the caster address and port (Settings)", "Le caster peut être en panne : consulter son exploitant": "The caster may be down: ask its operator",
    "Corriger l'utilisateur ou le mot de passe du caster (Réglages)": "Fix the caster user or password (Settings)", "Vérifier que le compte est actif chez l'exploitant du caster": "Check that the account is active with the caster operator",
    "Corriger le nom du point de montage (Réglages ; la casse compte)": "Fix the mountpoint name (Settings; case matters)", "Déclarer le point de montage chez l'exploitant du caster": "Register the mountpoint with the caster operator",
    "Arrêter l'autre source (ancien RTKBase, autre Pi) ou choisir un autre point de montage": "Stop the other source (old RTKBase, other Pi) or choose another mountpoint", "Le contrôle de doublon du hub peut confirmer": "The hub's duplicate check can confirm",
    "Vérifier le câble USB/série et l'alimentation du récepteur": "Check the USB/serial cable and the receiver's power", "Maintenance > Écouter pour voir ce qu'il émet": "Maintenance > Listen to see what it sends",
    "Maintenance > Écouter, puis Configurer pour remettre les messages": "Maintenance > Listen, then Configure to restore the messages", "Débrancher et rebrancher le récepteur s'il est figé": "Unplug and replug the receiver if it is frozen",
    "Changer le câble USB (court, blindé) ou le port": "Change the USB cable (short, shielded) or the port", "Vérifier qu'aucun autre programme n'ouvre le même port (ancien str2str)": "Check that no other program opens the same port (old str2str)",
    "Inspecter l'antenne (neige, eau, choc) et serrer les connecteurs": "Inspect the antenna (snow, water, impact) and tighten the connectors", "Vérifier le répartiteur et son alimentation (préampli)": "Check the splitter and its power (preamp)",
    "Changer le câble entre le répartiteur et ce récepteur": "Replace the cable between the splitter and this receiver", "Vérifier le connecteur d'antenne du récepteur": "Check the receiver's antenna connector",
    "Inspecter l'antenne et son câble": "Inspect the antenna and its cable", "Comparer avec les autres bases du réseau (hub) : une baisse commune vient de l'ionosphère": "Compare with the other bases of the network (hub): a shared drop comes from the ionosphere",
    "Chercher un nouvel émetteur proche (antennes radio, LTE, radar) et éloigner l'antenne": "Look for a new nearby transmitter (radio, LTE, radar) and move the antenna away", "Une antenne avec filtre (SAW) protège des émetteurs voisins": "An antenna with a SAW filter protects from nearby transmitters",
    "Maintenance > Configurer : vérifier que la constellation et ses messages MSM sont activés": "Maintenance > Configure: check that the constellation and its MSM messages are enabled", "Si d'autres bases la perdent aussi, c'est la constellation : rien à faire": "If other bases lose it too, it is the constellation: nothing to do",
    "Regarder la vue du ciel : un secteur vide indique une obstruction": "Look at the sky view: an empty sector means an obstruction", "Vérifier le masque d'élévation du récepteur (10° conseillés)": "Check the receiver's elevation mask (10° recommended)",
    "Aérer le boîtier, l'ombrer ou ajouter un dissipateur ou un ventilateur": "Ventilate or shade the case, or add a heatsink or fan",
    "Réduire la durée de conservation des enregistrements (Réglages)": "Reduce the recording retention (Settings)", "Envoyer les RINEX vers un dépôt (envoi) et garder moins de jours en local": "Upload RINEX to a remote and keep fewer days locally",
    "Télécharger le rapport de diagnostic (Diagnostics) pour le signaler": "Download the diagnostic report (Diagnostics) to report it", "Redémarrer la station si la mémoire devient critique": "Restart the station if memory becomes critical",
    "Désactiver les sorties inutiles ou espacer les enregistrements": "Disable unneeded outputs or space out recordings", "Regarder Système › Machine : quel processus consomme": "Look at System › Machine: which process consumes",
    "Vérifier l'accès au port UDP 123 ou le service systemd-timesyncd": "Check access to UDP port 123 or the systemd-timesyncd service", "Voir Système › Machine : température et alimentation": "See System › Machine: temperature and power",
    "Surveiller ; si elle revient, changer l'alimentation": "Keep watching; if it recurs, change the power supply",
    "Augmenter la vitesse série du récepteur (Réglages > vitesse)": "Increase the receiver's serial speed (Settings > speed)", "Réduire les messages ou la cadence": "Reduce the messages or the rate",
    "Vérifier le port ou le périphérique (Réglages)": "Check the port or the device (Settings)",
    "Comparer avec le contrôle de position du hub": "Compare with the hub's position check", "Maintenance : remettre la position de la station dans le récepteur, ou corriger la coordonnée déclarée": "Maintenance: put the station position back in the receiver, or fix the declared coordinate",
    "Vérifier le support de l'antenne": "Check the antenna mount", "Ne rien corriger sans le rapport du hub : il propose la nouvelle coordonnée": "Do not correct anything without the hub's report: it proposes the new coordinate",
    "S'assurer que ce changement était voulu": "Make sure this change was intended",
    "Vérifier le dépôt avec « rclone lsd » sur la station": "Check the remote with “rclone lsd” on the station", "Les fichiers restent en local jusqu'à leur purge": "Files stay local until purged",
    "Vérifier le disque et les droits du dossier d'enregistrement": "Check the disk and the recording folder permissions",
    "Cause commune à plusieurs bases : rien à faire sur cette station": "Cause shared by several bases: nothing to do on this station",
    "Récepteur débranché depuis longtemps": "Receiver unplugged for a long time",
    "ce récepteur n'est plus branché ; sa lecture l'attend toujours": "this chain's receiver is no longer plugged in; its chain is still waiting for it",
    "Le rebrancher : la lecture reprend seule": "Plug it back in: the chain resumes by itself",
    "S'il n'est plus là, retirer ce récepteur (Réglages, Périphériques USB)": "If it is gone, remove the chain (Settings, USB devices)",
  }, [
    [/^écart autonome médian E\/N\/H : (.+) m \((\d+) solutions\)$/, "autonomous median E/N/U offset: $1 m ($2 solutions)"],
    [/^récepteur débranché depuis (\d+) h$/, "receiver unplugged for $1 h"],
    [/^(\d+) constat\(s\) — (.+)$/, "$1 finding(s) — $2"],
    [/^confiance (\d+) %$/, "confidence $1 %"],
    [/^ciel appris sur (\d+) % du jour sidéral \(complet après (\d+) jours\) ; ruptures brusques suivies dès maintenant$/, "sky learned over $1 % of the sidereal day (complete after $2 days); sudden breaks watched from now"],
    [/^contexte du réseau : (\d+) base\(s\) suivie\(s\), (\d+) événement\(s\) commun\(s\)$/, "network context: $1 base(s) followed, $2 shared event(s)"],
    [/^Antenne ou câble commun du groupe (.+)$/, "Shared antenna or cable of group $1"],
    [/^Câble ou entrée antenne du récepteur (.+)$/, "Cable or antenna input of receiver $1"],
    [/^Brouillage probable sur (.+)$/, "Likely interference on $1"],
    [/^(.+) absent du flux$/, "$1 missing from the stream"],
    [/^vu aussi sur (\d+) autre\(s\) base\(s\) du réseau sur (\d+) : (.+)$/, "also seen on $1 other base(s) of the network out of $2: $3"],
    [/^propre à cette station \((\d+) bases suivies par le hub n'ont rien de tel\)$/, "specific to this station ($1 bases followed by the hub show nothing similar)"],
    [/^Indices \((\d+)\) · contrôles : (.+?) · depuis (.+)$/, "Evidence ($1) · checks: $2 · since $3"],
    [/^Indices \((\d+)\) · contrôles : (.+)$/, "Evidence ($1) · checks: $2"],
    [/^Les diagnostics conseillent : aucun geste n'est fait à votre place\. Calcul sur la station même, toutes les (\d+) s, sans IA externe ni coût(?: · dernier pas (.+))?\.$/, "The diagnostics advise: nothing is done in your place. Computed on the station itself, every $1 s, with no external AI and no cost · last step $2."],
    [/^Réseau : (\d+) base\(s\) envoient leurs diagnostics au hub ; aucun mode commun en ce moment\.$/, "Network: $1 base(s) send their diagnostics to the hub; no common mode right now."],
    [/^Réseau : (\d+) base\(s\) envoient leurs diagnostics au hub ; (.+)\.$/, "Network: $1 base(s) send their diagnostics to the hub; $2."],
    [/^le caster (.+) refuse les identifiants$/, "caster $1 refuses the credentials"],
    [/^le caster (.+) ne connaît pas ce point de montage$/, "caster $1 does not know this mountpoint"],
    [/^le point de montage est déjà alimenté sur (.+) \(autre source\)$/, "the mountpoint is already fed on $1 (another source)"],
    [/^caster (.+) injoignable depuis (\d+) s(.*)$/, "caster $1 unreachable for $2 s$3"],
    [/^aucun caster ne répond \((.+)\)(, le hub non plus)?$/, "no caster answers ($1)$2"],
  ]);
  if (document.readyState === "loading") document.addEventListener("DOMContentLoaded", init); else init();
})();

// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : l'assistant de mise en route (PAGE SANS DESSIN, composants de
// composants.js), servi par la Station en mode assistant (aucune configuration, ou ajout d'un
// récepteur : --add-receiver) à /vigie/mise-en-route.html (/vigie et /vigie/ y mènent dans ce mode).
// Fonctions de l'ancien assistant (crates/station-core/src/ui/setup.html et l'éditeur de position de
// position.js), toutes reprises :
//   0. connexion avec le mot de passe de la page (SM.connexion ; Station neuve : « admin »), puis
//      « Commencer à neuf », ou « J'ai déjà un fichier de réglages » (restauration.js) ;
//   1. récepteur : ports série (GET /api/setup/ports, « Actualiser la liste »), récepteur en réseau
//      (TCP), vitesse du port, « Écouter le récepteur » (POST /api/setup/detect), « Configurer mon
//      récepteur » (aperçu, confirmation, envoi, retour arrière, nouvelle écoute : composant commun
//      SM.configRx) ;
//   2. position : mesure par le récepteur (POST/GET/DELETE /api/setup/survey, durée, avancement),
//      rapport de calcul collé (POST /api/position/parse : ce que la Station a compris, repère,
//      origine), saisie à la main (latitude, longitude, hauteur, repère, origine), ou « Plus tard » ;
//   3. caster : adresse, port, point de montage, version NTRIP (TLS), utilisateur, mot de passe, nom,
//      identifiant RTCM, clé publique des mises à jour manuelles ; « Essayer la connexion »
//      (POST /api/setup/test-caster) ;
//   4. récapitulatif, « Enregistrer et démarrer » (POST /api/setup/save), puis attente du redémarrage
//      (GET /api/status jusqu'à la fin du mode assistant) et passage à l'accueil Vigie.
// Chaque appel demande la session ouverte. Le mot de passe du caster ne quitte la page que vers la
// Station.
(function () {
  "use strict";
  var T = {
    fr: {
      titre: "Mise en route", h1: "Mise en route de votre base", h1Ajout: "Ajouter un récepteur à votre station",
      lead: "Trois étapes : brancher le récepteur, fixer la position, se relier au caster.",
      nom: "Mise en route",
      intro: "Choisissez votre départ.", neuf: "Commencer à neuf", neufX: "Récepteur, position, puis caster : trois étapes.",
      fichier: "J'ai déjà un fichier de réglages", fichierX: "Fichier de la Station ou settings.conf de RTKBase. Vous vérifiez avant de restaurer.",
      etapes: ["Récepteur", "Position", "Caster", "Récapitulatif"], etapesAria: "Étapes de la mise en route",
      pied: "Choisissez une rubrique ou suivez les étapes avec « Suivant ».",
      enMesure: "Une mesure est en cours. Attendez la fin ou utilisez « Suivant » avant de changer de rubrique.",
      avantMesure: "Pour mesurer la position, faites d'abord reconnaître le récepteur à l'étape 1.",
      incomplet: "À compléter", bilan: "Récapitulatif", choixPos: "Choisissez une option pour la position de la base.",
      portMauvais: "Le port du caster doit être compris entre 1 et 65535.", cleMauvaise: "Clé publique de publication invalide.",
      e1: "1 · Brancher le récepteur",
      e1X: "Branchez le récepteur (USB, série) puis choisissez-le. La station écoute seulement : aucune commande n'est envoyée au récepteur sans votre accord.",
      source: "Récepteur", aucunPort: "Aucun port série trouvé : branchez le récepteur puis actualisez, ou utilisez un récepteur en réseau.",
      tcp: "Récepteur en réseau (TCP)", tcpX: "adresse:port d'un récepteur ou d'une passerelle", adresse: "Adresse du récepteur en réseau",
      adresseX: "par exemple l'adresse IP du récepteur suivie de « : » et du port",
      baud: "Vitesse du port série", auto: "automatique", actualiser: "Actualiser la liste", ecouter: "Écouter le récepteur", suivant: "Suivant", retour: "Retour",
      choisir: "Choisissez un port ou indiquez l'adresse du récepteur en réseau.",
      ecoute: function (lent) { return lent ? "Écoute du récepteur, vitesse par vitesse (jusqu'à 20 s)…" : "Écoute du récepteur…"; },
      reconnu: "Récepteur reconnu", aRegler: "Récepteur trouvé, à régler", rien: "Aucun flux reconnu.",
      protos: { ubx_brut: "UBX brut (converti en RTCM 3)", sbf_brut: "SBF brut (converti en RTCM 3)" },
      detail: function (p, b, m) { return p + (b ? " à " + b + " bauds" : "") + (m ? ", messages " + m : "") + "."; },
      config: "Configurer mon récepteur", configOuvrir: "Configurer mon récepteur", configFermer: "Refermer la configuration",
      e2: "2 · Fixer la position de la base", e2X: "Les rovers calculent leur position par rapport à celle de la base : elle doit être fixe et connue.",
      posQ: "Position de la base",
      mesurer: "Mesurer avec le récepteur", mesurerX: "moyenne de la position qu'il annonce ; quelques mètres de justesse, suffisant pour démarrer. Le contrôle du hub pourra la préciser ensuite.",
      connue: "Je connais la position", connueX: "rapport de calcul (IGN « Calcul GNSS en ligne », reçu par mail), géomètre, service PPP en ligne : collez le rapport, ou saisissez la hauteur ellipsoïdale de l'antenne (ARP)",
      plusTard: "Plus tard", plusTardX: "la position que le récepteur émet lui-même est relayée telle quelle",
      duree: "Durée", durees: [["300", "5 minutes"], ["1800", "30 minutes"], ["7200", "2 heures"], ["86400", "24 heures"]], demarrer: "Démarrer la mesure",
      avancement: function (p) { return "Avancement de la mesure : " + p + " %"; },
      echantillons: "Échantillons", dispersion: "Dispersion", ecoule: "Temps écoulé",
      sources: { "1005": "messages 1005", sbf: "positions SBF", ubx: "positions NAV-PVT", gga: "phrases GGA" }, positions: "positions",
      ecouleV: function (a, b) { return a + " min sur " + b; }, attente: "En attente des premières positions…",
      mesureFinie: "Mesure terminée : cette moyenne sera la position déclarée.",
      sansPos: "Le récepteur n'annonce pas de position (ni 1005, ni GGA) : mesure impossible.",
      plusTardNote: "Sans position déclarée, la base dépend de la position que le récepteur émet : vérifiez qu'elle est fixe (mode base).",
      rapportT: "Rapport de calcul",
      rapportX: "Le rapport de calcul arrive par mail : pour l'IGN, « Rapport de calcul en ligne » envoyé par rgpadmin@ign.fr (service « Calcul GNSS en ligne »). Copiez tout le texte du mail et collez-le ici. Autres services reconnus : OPUS (NGS), fichier .pos de RTKLIB ; pour CSRS-PPP, AUSPOS ou un autre, la Station repère X/Y/Z ou latitude/longitude/hauteur et vous demande de confirmer le repère.",
      rapport: "Texte du rapport", lire: "Lire le rapport", illisible: "Rapport illisible",
      compris: "Ce que la Station a compris", service: "Service", calculDu: function (d) { return "calcul du " + d; }, repereEpoque: "Repère · époque",
      nonIndique: "non indiqué", nonIndiquee: "non indiquée", llh: "Latitude · longitude · hauteur", ecef: "Cartésiennes (ECEF)", exactitude: "Exactitude (N · E · H)",
      solutions: "Solutions moyennées", antenneCalcul: "Antenne du calcul", hauteurArp: function (h) { return " · hauteur ARP " + h + " m"; }, convention: "Convention d'antenne", arp: "ARP déclarée",
      utiliser: "Utiliser cette position", annuler: "Annuler", reprise: "Position reprise du rapport : vérifiez-la ci-dessous, puis « Suivant ».",
      ecefSeul: "Saisie X/Y/Z : collez plutôt le rapport, ou donnez latitude, longitude et hauteur.",
      main: "Saisie à la main", lat: "Latitude (°)", lon: "Longitude (°)", h: "Hauteur ellipsoïdale (m)", hX: "hauteur ellipsoïdale, pas l'altitude",
      repere: "Repère", reperes: [["", "non précisé"], ["RGF93", "RGF93"], ["ETRS89", "ETRS89"], ["WGS84", "WGS84"], ["ITRF2020", "ITRF2020"]],
      origine: "Origine (facultatif)", origineX: "par exemple : calcul IGN, avec sa date",
      mainNote: "Si la position est celle d'un repère au sol, ajoutez la hauteur d'antenne pour obtenir l'ARP ; si elle a été calculée avec une antenne inconnue (NONE) et une hauteur nulle, c'est un centre de phase moyen : déclarez-la telle quelle.",
      lancez: "Lancez la mesure et attendez au moins quelques échantillons (ou choisissez une autre option).", troisNombres: "Vérifiez la latitude (−90 à 90°), la longitude (−180 à 180°) et la hauteur (−500 à 9000 m).",
      pasFinie: "La mesure n'est pas terminée", pasFinieX: "Garder la moyenne actuelle ?", garder: "Garder", continuer: "Continuer la mesure",
      e3: "3 · Se relier au caster", e3X: "Le caster diffuse vos corrections aux rovers : RTKC Hub ou tout autre caster NTRIP. Ces informations vous sont données par son opérateur.",
      hote: "Adresse du caster", port: "Port", montage: "Point de montage", ntrip: "NTRIP", versions: [["2", "version 2"], ["1", "version 1"], ["2tls", "version 2 sur TLS"]],
      util: "Utilisateur (si demandé)", mdp: "Mot de passe de la source", nomBase: "Nom de votre base (affiché ici seulement)", sid: "Identifiant RTCM (0–4095)", sidX: "facultatif",
      cle: "Clé publique des mises à jour manuelles (facultatif)",
      cleX: "Copiez la clé publique vérifiée auprès de l'éditeur. Sans clé, les mises à jour manuelles restent bloquées. Cette clé ne configure pas la confiance d'un Hub.",
      essayer: "Essayer la connexion", essai: "Essai de connexion…", necessaires: "Adresse, point de montage et mot de passe sont nécessaires.",
      sidMauvais: "Identifiant RTCM : un nombre de 0 à 4095.", essaiOk: "Connexion réussie", essaiErr: "Connexion refusée",
      e4: "Tout est prêt", e4X: "Vérifiez avant d'enregistrer. Le mot de passe est rangé à part, lisible par la station seule.",
      rRecepteur: "Récepteur", rPosition: "Position", rCaster: "Caster", rNom: "Nom", rCle: "Clé publique de publication", rSid: "Identifiant RTCM",
      reseau: function (a) { return "réseau " + a; }, serie: function (d, b) { return d + " à " + b + " bauds"; }, celleRx: "celle du récepteur", celuiRx: "celui du récepteur",
      surTls: " sur TLS", enregistrer: "Enregistrer et démarrer", enregistre: "Enregistré",
      enregistreX: "La station redémarre ; cette page s'ouvrira sur votre base dans quelques secondes. Si rien ne se passe, redémarrez la station.",
      refus: "Refusé"
    },
    en: {
      titre: "Setup", h1: "Setting up your base", h1Ajout: "Add a receiver to your station",
      lead: "Three steps: connect the receiver, fix the position, link to the caster.",
      nom: "Setup",
      intro: "Choose how to start.", neuf: "Start from scratch", neufX: "Receiver, position, then caster: three steps.",
      fichier: "I already have a settings file", fichierX: "Station file or RTKBase settings.conf. You check before restoring.",
      etapes: ["Receiver", "Position", "Caster", "Summary"], etapesAria: "Setup steps",
      pied: "Choose a section or follow the steps with Next.",
      enMesure: "A measurement is in progress. Wait for it to finish or use Next before switching sections.",
      avantMesure: "To measure the position, first detect the receiver in step 1.",
      incomplet: "Incomplete", bilan: "Summary", choixPos: "Choose an option for the base position.",
      portMauvais: "The caster port must be between 1 and 65535.", cleMauvaise: "Invalid publishing public key.",
      e1: "1 · Connect the receiver",
      e1X: "Connect the receiver (USB, serial) then choose it. The station only listens: no command is sent to the receiver without your agreement.",
      source: "Receiver", aucunPort: "No serial port found: connect the receiver then refresh, or use a network receiver.",
      tcp: "Network receiver (TCP)", tcpX: "address:port of a receiver or a gateway", adresse: "Network receiver address",
      adresseX: "for example the receiver's IP address followed by \":\" and the port",
      baud: "Serial port speed", auto: "automatic", actualiser: "Refresh the list", ecouter: "Listen to the receiver", suivant: "Next", retour: "Back",
      choisir: "Choose a port or give the address of the network receiver.",
      ecoute: function (lent) { return lent ? "Listening to the receiver, speed by speed (up to 20 s)…" : "Listening to the receiver…"; },
      reconnu: "Receiver recognised", aRegler: "Receiver found, needs adjusting", rien: "No stream recognised.",
      protos: { ubx_brut: "raw UBX (converted to RTCM 3)", sbf_brut: "raw SBF (converted to RTCM 3)" },
      detail: function (p, b, m) { return p + (b ? " at " + b + " baud" : "") + (m ? ", messages " + m : "") + "."; },
      config: "Configure my receiver", configOuvrir: "Configure my receiver", configFermer: "Close the configuration",
      e2: "2 · Fix the base position", e2X: "Rovers compute their position relative to the base: it must be fixed and known.",
      posQ: "Base position",
      mesurer: "Measure with the receiver", mesurerX: "average of the position it reports; a few metres of accuracy, enough to start. The hub check can refine it later.",
      connue: "I know the position", connueX: "computation report (IGN \"Calcul GNSS en ligne\", received by email), surveyor, online PPP service: paste the report, or enter the ellipsoidal height of the antenna (ARP)",
      plusTard: "Later", plusTardX: "the position the receiver sends itself is relayed as it is",
      duree: "Duration", durees: [["300", "5 minutes"], ["1800", "30 minutes"], ["7200", "2 hours"], ["86400", "24 hours"]], demarrer: "Start the measurement",
      avancement: function (p) { return "Measurement progress: " + p + "%"; },
      echantillons: "Samples", dispersion: "Spread", ecoule: "Elapsed time",
      sources: { "1005": "1005 messages", sbf: "SBF positions", ubx: "NAV-PVT positions", gga: "GGA sentences" }, positions: "positions",
      ecouleV: function (a, b) { return a + " min of " + b; }, attente: "Waiting for the first positions…",
      mesureFinie: "Measurement finished: this average will be the declared position.",
      sansPos: "The receiver does not report a position (neither 1005 nor GGA): measurement impossible.",
      plusTardNote: "Without a declared position, the base depends on the position the receiver sends: check that it is fixed (base mode).",
      rapportT: "Computation report",
      rapportX: "The computation report arrives by email: for IGN, \"Rapport de calcul en ligne\" sent by rgpadmin@ign.fr (\"Calcul GNSS en ligne\" service). Copy the whole text of the email and paste it here. Other recognised services: OPUS (NGS), RTKLIB .pos file; for CSRS-PPP, AUSPOS or another, the Station finds X/Y/Z or latitude/longitude/height and asks you to confirm the frame.",
      rapport: "Report text", lire: "Read the report", illisible: "Unreadable report",
      compris: "What the Station understood", service: "Service", calculDu: function (d) { return "computed on " + d; }, repereEpoque: "Frame · epoch",
      nonIndique: "not given", nonIndiquee: "not given", llh: "Latitude · longitude · height", ecef: "Cartesian (ECEF)", exactitude: "Accuracy (N · E · H)",
      solutions: "Averaged solutions", antenneCalcul: "Antenna of the computation", hauteurArp: function (h) { return " · ARP height " + h + " m"; }, convention: "Antenna convention", arp: "Declared ARP",
      utiliser: "Use this position", annuler: "Cancel", reprise: "Position taken from the report: check it below, then \"Next\".",
      ecefSeul: "X/Y/Z entry: rather paste the report, or give latitude, longitude and height.",
      main: "Manual entry", lat: "Latitude (°)", lon: "Longitude (°)", h: "Ellipsoidal height (m)", hX: "ellipsoidal height, not the altitude",
      repere: "Frame", reperes: [["", "not given"], ["RGF93", "RGF93"], ["ETRS89", "ETRS89"], ["WGS84", "WGS84"], ["ITRF2020", "ITRF2020"]],
      origine: "Origin (optional)", origineX: "for example: IGN computation, with its date",
      mainNote: "If the position is that of a ground mark, add the antenna height to get the ARP; if it was computed with an unknown antenna (NONE) and a zero height, it is a mean phase centre: declare it as it is.",
      lancez: "Start the measurement and wait for at least a few samples (or choose another option).", troisNombres: "Check latitude (−90 to 90°), longitude (−180 to 180°) and height (−500 to 9000 m).",
      pasFinie: "The measurement is not finished", pasFinieX: "Keep the current average?", garder: "Keep", continuer: "Continue the measurement",
      e3: "3 · Link to the caster", e3X: "The caster broadcasts your corrections to rovers: RTKC Hub or any other NTRIP caster. Its operator gives you this information.",
      hote: "Caster address", port: "Port", montage: "Mountpoint", ntrip: "NTRIP", versions: [["2", "version 2"], ["1", "version 1"], ["2tls", "version 2 over TLS"]],
      util: "User (if asked)", mdp: "Source password", nomBase: "Name of your base (shown here only)", sid: "RTCM identifier (0–4095)", sidX: "optional",
      cle: "Public key for manual updates (optional)",
      cleX: "Copy the public key checked with the publisher. Without a key, manual updates stay blocked. This key does not configure trust in a Hub.",
      essayer: "Try the connection", essai: "Trying the connection…", necessaires: "Address, mountpoint and password are needed.",
      sidMauvais: "RTCM identifier: a number from 0 to 4095.", essaiOk: "Connection succeeded", essaiErr: "Connection refused",
      e4: "All set", e4X: "Check before saving. The password is stored separately, readable by the station only.",
      rRecepteur: "Receiver", rPosition: "Position", rCaster: "Caster", rNom: "Name", rCle: "Publishing public key", rSid: "RTCM identifier",
      reseau: function (a) { return "network " + a; }, serie: function (d, b) { return d + " at " + b + " baud"; }, celleRx: "the receiver's", celuiRx: "the receiver's",
      surTls: " over TLS", enregistrer: "Save and start", enregistre: "Saved",
      enregistreX: "The station restarts; this page will open on your base in a few seconds. If nothing happens, restart the station.",
      refus: "Refused"
    }
  };
  var S = {
    etape: 0, connecte: false, ajout: false, ports: null, src: null, portLabel: "", tcp: "", baud: "", detect: null, entree: null,
    m: [null, null, null, null, null], cfgVisible: false, cfgOuvert: false,
    pos: null, duree: "1800", survey: null, minuterie: 0, lat: "", lon: "", h: "", repere: "", origine: "", rapport: "", compris: null, repereLu: "", origineLue: "",
    hote: "", portC: "2101", montage: "", ver: "2", util: "", mdp: "", nom: "", sid: "", cle: "", occupe: false, fini: false
  };
  // Session finie en route : la fenêtre de connexion revient, puis la demande repart.
  function appel(chemin, corps, methode) {
    return SM.api(chemin, { methode: methode || (corps === undefined ? "GET" : "POST"), corps: corps, fenetre: { fixe: true } });
  }
  var rx = SM.configRx({
    assistant: true,
    appel: function (c, b) { return appel(c, b); },
    entree: function () { return S.cfgEntree; },
    rendre: function () { coq.rendre(); },
    relancer: function () { S.cfgOuvert = false; ecouter(); },
    vitesse: function (b) {
      if (S.cfgEntree) { S.cfgEntree.baud = b; }
      if (S.entree && S.entree.kind === "serial") { S.entree.baud = b; }
      if (["115200", "230400", "460800", "921600", "57600", "38400", "9600"].indexOf(String(b)) >= 0) { S.baud = String(b); }
    }
  });
  function msg(k) { var m = S.m[k]; return '<div role="status" id="m' + k + '">' + (m ? SM.message(m[0], m[1], m[2] || "", m[3] || "") : "") + "</div>"; }
  function fx(v, n) { return Number(v).toFixed(n); }

  // ---- Étapes
  // Premier écran d'une Station neuve. L'ajout d'un récepteur va droit à l'étape 1.
  function depart(t) {
    if (!S.connecte || S.ajout) { return ""; }
    var gros = function (id, titre, petit, icone, couleurs) {
      return '<div class="c6"><button type="button" id="' + id + '" style="display:flex;align-items:center;gap:14px;width:100%;min-height:76px;padding:14px 16px;border-radius:12px;' +
        'text-align:left;cursor:pointer;font:inherit;' + couleurs + '">' + SM.icone(icone, 22, 1.7) +
        '<span style="flex:1;min-width:0"><span style="display:block;font-weight:600;font-size:15px">' + SM.esc(titre) +
        '</span><span style="display:block;margin-top:3px;font-size:13px;line-height:1.45">' + SM.esc(petit) + "</span></span>" + SM.icone("fleche", 18, 1.7) + "</button></div>";
    };
    return SM.grille(gros("neuf", t.neuf, t.neufX, "plus", "background:var(--ink);color:var(--onacc);border:1px solid var(--ink)") +
      gros("fichier", t.fichier, t.fichierX, "enregistrer", "background:var(--p2);color:var(--ink);border:1px solid var(--ink2)"));
  }
  function etapeRecepteur(t) {
    var h = SM.texte(SM.esc(t.e1X)), ch = "";
    (S.ports || []).forEach(function (p, k) {
      ch += SM.bascule({ id: "port-" + k, titre: p.label, petit: p.device || p.path, radio: true, icone: "boitier",
        actif: S.src && S.src.type === "port" && S.src.path === p.path, desactive: bloque(), attrs: { "data-port": String(k) } });
    });
    ch += SM.bascule({ id: "src-tcp", titre: t.tcp, petit: t.tcpX, radio: true, icone: "liaisons", actif: !!(S.src && S.src.type === "tcp"), desactive: bloque() });
    h += '<div style="margin-top:16px">' + SM.choix(t.source, ch, "src") + "</div>";
    if (S.ports && !S.ports.length) { h += SM.note(SM.esc(t.aucunPort)); }
    var opts = [["", t.auto]].concat(["115200", "230400", "460800", "921600", "57600", "38400", "9600"].map(function (b) { return [b, b]; }));
    h += SM.champs((S.src && S.src.type === "tcp" ? SM.champ({ id: "tcpaddr", label: t.adresse, valeur: S.tcp, hint: SM.esc(t.adresseX), desactive: bloque(), attrs: { inputmode: "url", autocomplete: "off" } }) : "") +
      SM.champ({ id: "baud", label: t.baud, options: opts, valeur: S.baud, desactive: bloque() }), 2, { style: "margin-top:16px" });
    h += '<div style="margin-top:16px">' + msg(1) + "</div>";
    var b = SM.bouton(t.actualiser, { id: "rescan", icone: "relancer", desactive: bloque() }) + SM.bouton(t.ecouter, { id: "detect", icone: "antenne", desactive: bloque() }) +
      (S.cfgVisible ? SM.bouton(S.cfgOuvert ? t.configFermer : t.configOuvrir, { id: "cfg-ouvrir", icone: "reglages", attrs: { "aria-expanded": S.cfgOuvert ? "true" : "false", "aria-controls": "p1c" } }) : "") +
      SM.bouton(t.suivant, { id: "next1", genre: "principal", desactive: bloque() || !reconnu() });
    h += '<div style="margin-top:16px">' + SM.boutons(b) + "</div>";
    var p = SM.panneau({ col: "c12", icone: "antenne", titre: t.e1, corps: h, id: "p1" });
    if (S.cfgVisible && S.cfgOuvert) { p += SM.panneau({ col: "c12", icone: "reglages", titre: t.config, corps: rx.html(SM.langue()), id: "p1c" }); }
    return SM.grille(p);
  }
  function reconnu() { return !!(S.entree && S.detect && S.detect.found); }
  function enMesure() { return !!(S.survey && S.survey.running); }
  function bloque() { return S.occupe || S.fini || rx.etat.occupe || enMesure(); }
  function panneauEtapes(t) {
    var boutons = t.etapes.map(function (nom, i) {
      var courant = i + 1 === S.etape;
      return SM.bouton((i + 1) + " · " + nom, { genre: courant ? "principal" : "secondaire", desactive: bloque(),
        attrs: { "data-etape": String(i + 1), "aria-current": courant ? "step" : null } });
    });
    function paire(i) {
      return '<div style="display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:10px">' + boutons[i] + boutons[i + 1] + "</div>";
    }
    return '<nav id="pe" aria-label="' + SM.esc(t.etapesAria) + '">' + SM.champs(paire(0) + paire(2), 2) +
      SM.note(SM.esc(enMesure() ? t.enMesure : t.pied)) + "</nav>";
  }
  function surveyHtml(t, lg) {
    var s = S.survey, h = "";
    if (!s) { return ""; }
    var frac = s.seconds ? s.elapsed_s / s.seconds : 0;
    h += SM.barre(frac, t.avancement(Math.round(Math.min(1, frac) * 100)));
    if (s.mean) {
      var sd = s.std_enu_m ? Math.hypot.apply(null, s.std_enu_m) : null;
      h += SM.kv([[t.echantillons, s.samples + " (" + (t.sources[s.from] || t.positions) + ")"], [t.dispersion, sd === null ? "—" : fx(sd, 2) + " m"],
        [t.ecoule, t.ecouleV(Math.round(s.elapsed_s / 60), Math.round(s.seconds / 60))]]);
    } else {
      h += SM.texte(SM.esc(s.error || t.attente));
    }
    return SM.pile(h);
  }
  function comprisHtml(t, p) {
    var deg = function (v) { return fx(v, 9) + "°"; };
    var llh = function (l) { return deg(l[0]) + " · " + deg(l[1]) + (l[2] === null ? "" : " · h " + fx(l[2], 4) + " m"); };
    var h = SM.kv([
      [t.service, p.service_name + (p.software ? " · " + p.software : "") + (p.computed_on ? " · " + t.calculDu(p.computed_on) : "")],
      [t.repereEpoque, (p.frame || t.nonIndique) + " · " + (p.epoch || t.nonIndiquee)],
      p.llh ? [t.llh, llh(p.llh)] : null,
      p.ecef ? [t.ecef, "X " + fx(p.ecef[0], 4) + " · Y " + fx(p.ecef[1], 4) + " · Z " + fx(p.ecef[2], 4) + " m"] : null,
      p.sigma_neu_m ? [t.exactitude, p.sigma_neu_m.map(function (s) { return fx(s * 1000, 1); }).join(" · ") + " mm"] : null,
      p.solutions ? [t.solutions, String(p.solutions)] : null,
      [t.antenneCalcul, (p.antenna || t.nonIndiquee) + (p.arp_height_m !== null && p.arp_height_m !== undefined ? t.hauteurArp(fx(p.arp_height_m, 4)) : "")],
      [t.convention, p.convention],
      p.arp_llh && p.point === "marker" ? [t.arp, llh(p.arp_llh)] : null
    ]);
    h += (p.warnings || []).map(function (w) { return SM.message("warn", "", SM.esc(w)); }).join("");
    h += SM.champs(SM.champ({ id: "pf-frame", label: t.repere, valeur: S.repereLu, attrs: { maxlength: "32" } }) +
      SM.champ({ id: "pf-origin", label: t.origine, valeur: S.origineLue, attrs: { maxlength: "160" } }), 2);
    h += SM.boutons(SM.bouton(t.utiliser, { id: "pf-use", genre: "principal" }) + SM.bouton(t.annuler, { id: "pf-cancel" }));
    return '<h3 style="margin:0;font-size:15.500px;font-weight:600">' + SM.esc(t.compris) + "</h3>" + h;
  }
  function etapePosition(t, lg) {
    var d = S.detect || {}, h = SM.texte(SM.esc(t.e2X));
    var ch = SM.bascule({ id: "pos-survey", titre: t.mesurer, petit: !reconnu() ? t.avantMesure : d.position ? t.mesurerX : t.sansPos, radio: true, icone: "antenne", actif: S.pos === "survey", desactive: S.occupe || !reconnu() || !d.position }) +
      SM.bascule({ id: "pos-manual", titre: t.connue, petit: t.connueX, radio: true, icone: "position", actif: S.pos === "manual", desactive: S.occupe }) +
      SM.bascule({ id: "pos-later", titre: t.plusTard, petit: t.plusTardX, radio: true, icone: "horloge", actif: S.pos === "later", desactive: S.occupe });
    h += '<div style="margin-top:16px">' + SM.choix(t.posQ, ch, "pos") + "</div>";
    var p = "";
    if (S.pos === "survey") {
      h += SM.champs(SM.champ({ id: "dur", label: t.duree, options: t.durees, valeur: S.duree, desactive: bloque() }), 2, { style: "margin-top:16px" }) +
        '<div style="margin-top:16px">' + SM.boutons(SM.bouton(t.demarrer, { id: "survey", icone: "horloge", desactive: bloque() || !reconnu() || !d.position })) + "</div>" +
        '<div style="margin-top:16px" id="sres">' + surveyHtml(t, lg) + "</div>";
    }
    h += '<div style="margin-top:16px">' + msg(2) + "</div>";
    h += '<div style="margin-top:16px">' + SM.boutons(SM.bouton(t.retour, { id: "back2", desactive: bloque() }) + SM.bouton(t.suivant, { id: "next2", genre: "principal", desactive: S.occupe })) + "</div>";
    p += SM.panneau({ col: "c12", icone: "position", titre: t.e2, corps: h, id: "p2" });
    if (S.pos === "manual") {
      var r = SM.texte(SM.esc(t.rapportX)) + '<div style="margin-top:16px">' +
        SM.champ({ id: "pf-text", label: t.rapport, zone: true, valeur: S.rapport, lignes: 8 }) + "</div>" +
        '<div style="margin-top:16px">' + SM.boutons(SM.bouton(t.lire, { id: "pf-read", icone: "loupe" })) + "</div>" +
        (S.compris ? '<div style="margin-top:18px;padding-top:14px;border-top:1px solid var(--line);display:flex;flex-direction:column;gap:8px">' + comprisHtml(t, S.compris) + "</div>" : "") +
        '<div style="margin-top:16px">' + msg(5) + "</div>";
      p += SM.panneau({ col: "c6", icone: "loupe", titre: t.rapportT, corps: r, id: "p2r" });
      var m = SM.champs(SM.champ({ id: "lat", label: t.lat, valeur: S.lat, attrs: { inputmode: "decimal" } }) +
        SM.champ({ id: "lon", label: t.lon, valeur: S.lon, attrs: { inputmode: "decimal" } }) +
        SM.champ({ id: "h", label: t.h, valeur: S.h, hint: SM.esc(t.hX), attrs: { inputmode: "decimal" } }) +
        SM.champ({ id: "repere", label: t.repere, options: t.reperes.concat(S.repere && !t.reperes.some(function (x) { return x[0] === S.repere; }) ? [[S.repere, S.repere]] : []), valeur: S.repere }) +
        SM.champ({ id: "origine", label: t.origine, valeur: S.origine, hint: SM.esc(t.origineX), attrs: { maxlength: "160" } }), 2) + SM.note(SM.esc(t.mainNote));
      p += SM.panneau({ col: "c6", icone: "position", titre: t.main, corps: m, id: "p2m" });
    }
    return SM.grille(p);
  }
  function etapeCaster(t) {
    var h = SM.texte(SM.esc(t.e3X)) + SM.champs(
      SM.champ({ id: "host", label: t.hote, valeur: S.hote, attrs: { autocomplete: "off", inputmode: "url" } }) +
      SM.champ({ id: "port", label: t.port, valeur: S.portC, attrs: { inputmode: "numeric" } }) +
      SM.champ({ id: "mount", label: t.montage, valeur: S.montage, attrs: { autocomplete: "off" } }) +
      SM.champ({ id: "ver", label: t.ntrip, options: t.versions, valeur: S.ver }) +
      SM.champ({ id: "user", label: t.util, valeur: S.util, attrs: { autocomplete: "off" } }) +
      SM.champ({ id: "pw", label: t.mdp, type: "password", valeur: S.mdp, attrs: { autocomplete: "new-password" } }) +
      SM.champ({ id: "name", label: t.nomBase, valeur: S.nom }) +
      SM.champ({ id: "sid", label: t.sid, valeur: S.sid, hint: SM.esc(t.sidX), attrs: { inputmode: "numeric" } }) +
      SM.champ({ id: "releaseKey", label: t.cle, valeur: S.cle, hint: SM.esc(t.cleX), attrs: { maxlength: "52", autocomplete: "off", spellcheck: "false" } }), 2, { style: "margin-top:16px" });
    h += '<div style="margin-top:16px">' + msg(3) + "</div>";
    h += '<div style="margin-top:16px">' + SM.boutons(SM.bouton(t.retour, { id: "back3", desactive: bloque() }) + SM.bouton(t.essayer, { id: "test", icone: "liaisons", desactive: S.occupe }) +
      SM.bouton(t.suivant, { id: "next3", genre: "principal", desactive: bloque() })) + "</div>";
    return SM.grille(SM.panneau({ col: "c12", icone: "liaisons", titre: t.e3, corps: h, id: "p3" }));
  }
  function casterCorps() {
    var v = S.ver;
    return { host: S.hote.trim(), port: Number(S.portC), mountpoint: S.montage.trim(), user: S.util.trim() || null, password: S.mdp,
      version: v === "1" ? 1 : 2, tls: v === "2tls" };
  }
  function etapeFin(t) {
    var inp = S.entree, p = positionChoisie(), c = casterCorps(), erreur = erreurCaster(t, c);
    var pret = reconnu() && p !== undefined && !erreur;
    var h = (pret ? SM.texte(SM.esc(t.e4X)) : "") + '<div style="font:500 14.5px \'IBM Plex Mono\',ui-monospace,monospace;color:var(--ink);overflow-wrap:anywhere">' + SM.kv([
      [t.rRecepteur, !reconnu() ? t.incomplet : inp.kind === "tcp" ? t.reseau(inp.address) : t.serie(inp.device, inp.baud)],
      [t.rPosition, p === undefined ? t.incomplet + " · " + erreurPosition(t) : p ? fx(p.lat, 7) + "°, " + fx(p.lon, 7) + "°, " + fx(p.h, 2) + " m" : t.celleRx],
      [t.rCaster, erreur ? t.incomplet + " · " + erreur : c.host + ":" + c.port + " / " + c.mountpoint + " (NTRIP " + c.version + (c.tls ? t.surTls : "") + ")"],
      [t.rNom, S.nom.trim() || "—"], [t.rCle, S.cle.trim() || "—"], [t.rSid, S.sid.trim() || t.celuiRx]]) + "</div>";
    h += '<div style="margin-top:16px">' + msg(4) + "</div>";
    h += '<div style="margin-top:16px">' + SM.boutons(SM.bouton(t.retour, { id: "back4", desactive: bloque() }) + SM.bouton(t.enregistrer, { id: "save", genre: "principal", desactive: bloque() || !pret })) + "</div>";
    return SM.grille(SM.panneau({ col: "c12", icone: pret ? "ok" : "oeil", titre: pret ? t.e4 : t.bilan, corps: h, id: "p4" }));
  }
  function contenu(lg) {
    if (resto.actif()) { return resto.html(lg); }
    var t = T[lg];
    var h = SM.entetePage(S.ajout ? t.h1Ajout : t.h1, SM.esc(S.etape || S.ajout ? t.lead : t.intro), "");
    return h + (S.etape ? panneauEtapes(t) : "") + [depart, etapeRecepteur, etapePosition, etapeCaster, etapeFin][S.etape](t, lg);
  }

  // ---- Actions
  function aller(n) {
    poser(4, null); S.etape = n; coq.rendre(); window.scrollTo(0, 0);
    var h = document.querySelector("[data-lang]:not([hidden]) main h1");
    if (h) { h.setAttribute("tabindex", "-1"); h.focus(); }
  }
  function poser(k, m) { S.m[k] = m; }
  function lister() {
    return appel("/api/setup/ports").then(function (r) { S.ports = r.ports || []; S.ajout = !!r.add; },
      function (e) { poser(1, ["err", e.message]); }).then(function () { if (S.etape === 1) { coq.rendre(); } });
  }
  function oublierDetection() {
    S.detect = null; S.entree = null; S.cfgVisible = false; S.cfgOuvert = false; S.cfgEntree = null;
    S.survey = null;
    if (S.pos === "survey") { S.pos = null; poser(2, null); }
    poser(1, null); rx.reset();
  }
  function choisirSource(src, label) {
    if (S.src && S.src.type === src.type && S.src.path === src.path) { return; }
    S.src = src; S.portLabel = label || ""; oublierDetection(); coq.rendre();
  }
  function entreeCourante() {
    if (S.src && S.src.type === "tcp") { return { kind: "tcp", address: S.tcp.trim() }; }
    if (!S.src) { return null; }
    return { kind: "serial", device: S.src.path, baud: S.baud ? Number(S.baud) : null };
  }
  function deviner(inp, r) {
    var l = (S.portLabel || "").toLowerCase(), p = (r && r.protocol) || "";
    var usbCdc = /ttyacm|usb-u-blox|septentrio/.test(l);
    if (l.indexOf("septentrio") >= 0 || p.indexOf("sbf") === 0) { return ["septentrio_mosaic", /-if0[2-9]/.test(l) ? "usb2" : "usb"]; }
    if (l.indexOf("u-blox") >= 0 || l.indexOf("ublox") >= 0 || p.indexOf("ubx") === 0) { return ["ublox_brut", usbCdc ? "usb" : "uart1"]; }
    return [null, inp.kind === "tcp" ? null : (usbCdc ? "usb" : "uart1")];
  }
  function proposer(inp, r, ok) {
    S.cfgEntree = Object.assign({}, inp);
    var g = deviner(inp, r);
    rx.choisir(g[0], g[1]);
    S.cfgVisible = true; S.cfgOuvert = !ok;
  }
  function ecouter() {
    var t = T[SM.langue()], inp = entreeCourante();
    if (!inp || (inp.kind === "tcp" && !inp.address)) { poser(1, ["warn", t.choisir]); coq.rendre(); return; }
    oublierDetection(); S.occupe = true; poser(1, ["info", t.ecoute(inp.kind === "serial" && !inp.baud)]); coq.rendre();
    appel("/api/setup/detect", inp).then(function (r) {
      S.detect = r;
      if (r.found) {
        if (inp.kind === "serial") { inp.baud = r.baud; }
        S.entree = inp;
        var ok = (r.protocol === "rtcm" || r.protocol === "ubx_brut" || r.protocol === "sbf_brut") && r.has_observations;
        var proto = t.protos[r.protocol] || String(r.protocol).toUpperCase();
        poser(1, [ok ? "ok" : "warn", ok ? t.reconnu : t.aRegler, SM.esc(t.detail(proto, r.baud, (r.rtcm_types || []).join(" ")) + " " + (r.advice || ""))]);
        proposer(inp, r, ok);
      } else {
        poser(1, ["err", t.rien, SM.esc([r.error || "", r.advice || ""].join(" ").trim())]);
        if (inp.kind === "tcp" || inp.baud) { proposer(inp, r, false); }
      }
    }, function (e) { poser(1, ["err", e.message]); }).then(function () { S.occupe = false; coq.rendre(); });
  }
  function sonder() {
    var minuterie = S.minuterie;
    appel("/api/setup/survey").then(function (s) {
      if (!enMesure() || S.minuterie !== minuterie) { return; }
      var t = T[SM.langue()];
      S.survey = s;
      if (!s.running) { clearInterval(S.minuterie); if (s.mean) { poser(2, ["ok", t.mesureFinie]); } coq.rendre(); return; }
      var z = document.querySelector("[data-lang]:not([hidden]) #sres");
      // Zone absente (autre choix de position, autre étape) : rien à redessiner.
      if (z) { z.innerHTML = surveyHtml(t, SM.langue()); }
    }, function (e) {
      if (!enMesure() || S.minuterie !== minuterie) { return; }
      clearInterval(S.minuterie); S.survey = null; poser(2, ["err", e.message]); coq.rendre();
    });
  }
  function choixPosition() {
    var t = T[SM.langue()];
    poser(2, S.pos === "later" ? ["info", "", SM.esc(t.plusTardNote)] : S.pos === "survey" && !(S.detect && S.detect.position) ? ["warn", "", SM.esc(t.sansPos)] : null);
    coq.rendre();
  }
  // null signifie « plus tard » explicitement choisi, undefined une étape à compléter.
  function positionChoisie() {
    if (S.pos === "later") { return null; }
    var p;
    if (S.pos === "survey" && reconnu() && S.detect.position && S.survey) { p = S.survey.mean; }
    if (S.pos === "manual") {
      var n = [S.lat, S.lon, S.h].map(function (v) {
        var s = v.trim().replace(",", ".");
        return /^[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:e[+-]?\d+)?$/i.test(s) ? Number(s) : NaN;
      });
      p = { lat: n[0], lon: n[1], h: n[2] };
    }
    if (p && [p.lat, p.lon, p.h].every(Number.isFinite) && Math.abs(p.lat) <= 90 && Math.abs(p.lon) <= 180 && p.h >= -500 && p.h <= 9000) { return p; }
    return undefined;
  }
  function erreurPosition(t) {
    return !S.pos ? t.choixPos : S.pos === "survey" ? t.lancez : t.troisNombres;
  }
  function suivant2() {
    var t = T[SM.langue()], p = positionChoisie();
    if (p === undefined) { poser(2, ["warn", "", SM.esc(erreurPosition(t))]); coq.rendre(); return; }
    var go = function () {
      if (S.survey && S.survey.running) { appel("/api/setup/survey", undefined, "DELETE").catch(function () { return null; }); clearInterval(S.minuterie); S.survey.running = false; }
      aller(3);
    };
    if (S.survey && S.survey.running && S.pos === "survey") {
      var app = document.querySelector("[data-lang]:not([hidden]) > .app");
      SM.confirmer(app, { titre: t.pasFinie, texte: t.pasFinieX, oui: t.garder, non: t.continuer }).then(function (oui) { if (oui) { go(); } });
      return;
    }
    go();
  }
  function lireRapport() {
    var t = T[SM.langue()];
    if (!S.rapport.trim()) { return; }
    appel("/api/position/parse", { text: S.rapport }).then(function (r) {
      S.compris = r; S.repereLu = r.frame || ""; S.origineLue = r.origin || ""; poser(5, null);
    },
      function (e) { S.compris = null; poser(5, ["err", t.illisible, SM.esc(e.message)]); }).then(function () { coq.rendre(); });
  }
  function utiliserRapport() {
    var t = T[SM.langue()], p = S.compris, l = p.arp_llh || p.llh;
    if (!l) { poser(5, ["warn", "", SM.esc(t.ecefSeul)]); coq.rendre(); return; }
    S.lat = String(l[0]); S.lon = String(l[1]); S.h = l[2] === null ? "" : String(l[2]);
    S.repere = S.repereLu.trim(); S.origine = S.origineLue.trim();
    S.compris = null;
    poser(5, l[2] === null ? ["warn", SM.langue() === "fr" ? "Précisez seulement la hauteur ellipsoïdale." : "Only the ellipsoidal height is missing."] : ["ok", t.reprise]); coq.rendre();
  }
  function erreurCaster(t, c, essai) {
    if (!c.host || !c.mountpoint || !c.password) { return t.necessaires; }
    if (!/^\d+$/.test(S.portC.trim()) || c.port < 1 || c.port > 65535) { return t.portMauvais; }
    if (essai) { return null; }
    var sid = S.sid.trim(), cle = S.cle.trim();
    if (sid && (!/^\d+$/.test(sid) || Number(sid) > 4095)) { return t.sidMauvais; }
    // Même format que st_public_key_valid : base64 canonique de 32 octets.
    if (cle && !/^ed25519:[A-Za-z0-9+/]{42}[AEIMQUYcgkosw048]=$/.test(cle)) { return t.cleMauvaise; }
    return null;
  }
  function essayer() {
    var t = T[SM.langue()], c = casterCorps(), erreur = erreurCaster(t, c, true);
    if (erreur) { poser(3, ["warn", "", SM.esc(erreur)]); coq.rendre(); return; }
    S.occupe = true; poser(3, ["info", t.essai]); coq.rendre();
    appel("/api/setup/test-caster", c).then(function (r) { poser(3, [r.ok ? "ok" : "err", r.ok ? t.essaiOk : t.essaiErr, SM.esc(r.message || "")]); },
      function (e) { poser(3, ["err", t.essaiErr, SM.esc(e.message)]); }).then(function () { S.occupe = false; coq.rendre(); });
  }
  function suivant3() {
    var t = T[SM.langue()], erreur = erreurCaster(t, casterCorps());
    if (erreur) { poser(3, ["warn", "", SM.esc(erreur)]); coq.rendre(); return; }
    poser(3, null); aller(4);
  }
  function enregistrer() {
    var t = T[SM.langue()], sid = S.sid.trim(), manuel = S.pos === "manual", p = positionChoisie(), c = casterCorps();
    if (bloque() || !reconnu() || p === undefined || erreurCaster(t, c)) { return; }
    var corps = { name: S.nom.trim(), update_signing_key: S.cle.trim() || null, input: S.entree, position: p,
      frame: manuel && S.repere ? S.repere : null, origin: manuel && S.origine ? S.origine : null,
      station_id: sid ? Number(sid) : null, caster: c };
    S.occupe = true; coq.rendre();
    appel("/api/setup/save", corps).then(function () {
      S.fini = true; poser(4, ["ok", t.enregistre, SM.esc(t.enregistreX)]); coq.rendre();
      var t0 = Date.now();
      var attendre = function () {
        fetch("/api/status", { cache: "no-store" }).then(function (r) { return r.json(); }).then(function (s) {
          if (s && !s.setup) { location.assign("accueil.html"); return; }
          if (Date.now() - t0 < 120000) { setTimeout(attendre, 2000); }
        }, function () { if (Date.now() - t0 < 120000) { setTimeout(attendre, 2000); } });
      };
      setTimeout(attendre, 3000);
    }, function (e) { S.occupe = false; poser(4, ["err", t.refus, SM.esc(e.message)]); coq.rendre(); });
  }

  // ---- Liens
  function brancher(main) {
    if (resto.actif()) { resto.brancher(main); return; }
    var $ = function (i) { return main.querySelector("#" + i); };
    var lie = function (i, ev, f) { var e = $(i); if (e) { e.addEventListener(ev, f); } };
    var champ = function (i, k) { lie(i, "input", function (ev) { S[k] = ev.target.value; }); lie(i, "change", function (ev) { S[k] = ev.target.value; }); };
    if (S.etape === 0) {
      lie("neuf", "click", function () { aller(1); lister(); });
      lie("fichier", "click", function () { resto.choisir(); });
      return;
    }
    main.querySelectorAll("#pe [data-etape]").forEach(function (b) {
      b.addEventListener("click", function () {
        var n = Number(b.getAttribute("data-etape"));
        if (!bloque() && n !== S.etape) { aller(n); }
      });
    });
    main.querySelectorAll("[data-port]").forEach(function (b) {
      b.addEventListener("click", function () { var p = S.ports[Number(b.getAttribute("data-port"))]; choisirSource({ type: "port", path: p.path }, p.label + " " + (p.device || "")); });
    });
    lie("src-tcp", "click", function () { choisirSource({ type: "tcp" }, ""); var a = document.querySelector("[data-lang]:not([hidden]) #tcpaddr"); if (a) { a.focus(); } });
    champ("tcpaddr", "tcp");
    lie("tcpaddr", "input", function () {
      if (S.detect || S.cfgVisible) { oublierDetection(); coq.rendre(); }
    });
    lie("baud", "change", function (ev) { S.baud = ev.target.value; oublierDetection(); coq.rendre(); });
    lie("rescan", "click", lister);
    lie("detect", "click", ecouter);
    lie("cfg-ouvrir", "click", function () { S.cfgOuvert = !S.cfgOuvert; coq.rendre(); });
    lie("next1", "click", function () {
      if (!S.pos) { S.pos = S.detect.position ? "survey" : "manual"; }
      aller(2);
    });
    if (S.cfgOuvert) { rx.brancher(main); }
    lie("pos-survey", "click", function () { S.pos = "survey"; choixPosition(); });
    lie("pos-manual", "click", function () { S.pos = "manual"; choixPosition(); });
    lie("pos-later", "click", function () { S.pos = "later"; choixPosition(); });
    champ("dur", "duree");
    lie("survey", "click", function () {
      S.occupe = true; poser(2, null); coq.rendre();
      appel("/api/setup/survey", { input: S.entree, seconds: Number(S.duree) }).then(function () {
        S.occupe = false; S.survey = { running: true, seconds: Number(S.duree), elapsed_s: 0 }; coq.rendre();
        clearInterval(S.minuterie); S.minuterie = setInterval(sonder, 2000); sonder();
      }, function (e) { S.occupe = false; poser(2, ["err", e.message]); coq.rendre(); });
    });
    champ("pf-text", "rapport"); lie("pf-read", "click", lireRapport);
    champ("pf-frame", "repereLu"); champ("pf-origin", "origineLue");
    lie("pf-use", "click", utiliserRapport); lie("pf-cancel", "click", function () { S.compris = null; coq.rendre(); });
    ["lat", "lon", "h", "origine"].forEach(function (k) { champ(k, k); }); champ("repere", "repere");
    lie("back2", "click", function () { aller(1); }); lie("next2", "click", suivant2);
    [["host", "hote"], ["port", "portC"], ["mount", "montage"], ["ver", "ver"], ["user", "util"], ["pw", "mdp"], ["name", "nom"], ["sid", "sid"], ["releaseKey", "cle"]]
      .forEach(function (x) { champ(x[0], x[1]); });
    lie("back3", "click", function () { aller(2); }); lie("test", "click", essayer); lie("next3", "click", suivant3);
    lie("back4", "click", function () { aller(3); }); lie("save", "click", enregistrer);
  }
  var resto = VigieResto.creer({ neuf: true, langue: SM.langue, rendre: function () { coq.rendre(); }, fenetre: { fixe: true } });
  var coq = SM.autonome({ titre: { fr: "RTKC Station — " + T.fr.titre, en: "RTKC Station — " + T.en.titre },
    nom: function (lg) { return T[lg].nom; }, contenu: contenu, brancher: brancher });
  // La session d'abord : mot de passe de la page (« admin » sur une Station neuve), ou son choix à
  // l'ajout d'un récepteur à une Station qui n'en a pas.
  function ouvrir() {
    SM.brut("/api/login").then(function (l) {
      return l.logged_in ? true : SM.connexion(l.configured ? "login" : "setup", { fixe: true });
    }).then(function () { return appel("/api/setup/ports"); }).then(function (r) {
      S.connecte = true; S.ports = r.ports || []; S.ajout = !!r.add;
      if (S.ajout) { aller(1); } else { coq.rendre(); }
    }, function () { setTimeout(ouvrir, 2000); });
  }
  ouvrir();
})();

// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « État », sous-onglet « Vue d'ensemble » (accueil).
// Design : dessin accueil.html et ses états -alerte, -panne, -injoignable ; les éléments reprennent
// les styles du générateur du dessin (generateur/gen.py : chipc, panel_head, btn, kv, node,
// alert_card, journal, skyplot, bars, chart, chart_block, target), passés ensuite par les mêmes
// règles que lui (inks : encre des mots d'état ; svgvars : couleurs des dessins dans « style »).
//
// Règle : les textes et les valeurs sont ceux de la Station ; ce
// qu'elle ne sait pas s'écrit « inconnu » ou « non disponible », avec la raison (D7). Sources :
//   /api/status (chaînes, entrées, sorties, ciel, débit), /api/vigie (identité, mode, matériel),
//   /api/agents (alertes), /api/vigie/24h (dernières 24 heures par 5 min, disponibilité),
//   /api/vigie/hub/moyenne (demande de moyenne au hub, tant que la position reste à régler),
//   /api/position, /api/pilier et /api/pilier/history (contrôle de position), /api/hub/history
//   (temps de réponse du hub), /api/journal/etats (journal récent), /api/update (logiciel),
//   /api/monitor (le boîtier).
/* global VigieVue, Vigie */
(function () {
  "use strict";

  var MONO = "'IBM Plex Mono',ui-monospace,monospace";
  var DISP = "'Bricolage Grotesque','IBM Plex Sans',sans-serif";
  var SEUIL_CN0 = 35; // dB-Hz : signal faible (seuil affiché par la page, comme le dessin)
  var BAISSE_CN0 = 2; // dB-Hz : quart d'heure « signal affaibli » (sous la médiane des 24 h de la chaîne)
  var DIFFUSION = { ntrip: 1, ntrip_caster: 1, tcp_server: 1, serial: 1 };
  var ACTIVES = { connected: 1, listening: 1, writing: 1 };
  var SYS = { G: "G", E: "E", R: "R", C: "B" };
  var NOM_SYS = { G: "GPS", E: "Galileo", R: "GLONASS", C: "BeiDou", J: "QZSS", I: "NavIC", S: "SBAS" };
  var ORDRE_SYS = ["G", "E", "R", "C", "J", "I", "S"];

  var choix = 0, nbChaines = 0, rendre; // récepteur détaillé (rang dans la liste des chaînes)
  function selection() {
    var m = /^#r([1-9][0-9]?)$/.exec(location.hash);
    var k = m ? Number(m[1]) - 1 : location.hash ? choix : 0;
    return k < nbChaines ? k : 0;
  }
  function montrerDetail() {
    if (location.hash !== "#r" + (choix + 1) || !nbChaines) { return; }
    // Une sélection répétée peut arriver pendant que le dialogue se ferme.
    function atteindre() {
      var detail = document.querySelector("main [data-detail-rx]");
      if (!detail || location.hash !== "#r" + (choix + 1)) { return; }
      detail.scrollIntoView({ block: "center", behavior: "instant" });
      detail.focus({ preventScroll: true });
    }
    if (document.querySelector("dialog[open]")) { requestAnimationFrame(atteindre); }
    else { atteindre(); }
  }
  window.addEventListener("hashchange", function () {
    if (rendre && selection() !== choix) { rendre(); }
    montrerDetail();
  });
  var INTERVALLE = 5000, debit = null;

  var ICON = {
    flux: '<path d="M3 12h4l2.5-7 5 14 2.5-7h4"/>',
    chip: '<rect x="6" y="6" width="12" height="12" rx="2"/><path d="M9.5 2.5v3.5M14.5 2.5v3.5M9.5 18v3.5M14.5 18v3.5M2.5 9.5H6M2.5 14.5H6M18 9.5h3.5M18 14.5h3.5"/>',
    bell: '<path d="M6 16.5V11a6 6 0 0 1 12 0v5.5l1.5 2h-15z"/><path d="M10 21h4"/>',
    check: '<circle cx="12" cy="12" r="9"/><path d="m8 12.5 2.8 2.8L16.2 9.5"/>',
    warn: '<path d="M12 3.5 22 20H2z"/><path d="M12 10v4.5M12 17.2v.3"/>',
    stop: '<path d="M8.2 3h7.6L21 8.2v7.6L15.8 21H8.2L3 15.800V8.2z"/><path d="m9 9 6 6M15 9l-6 6"/>',
    antenna: '<path d="M12 21V11"/><circle cx="12" cy="9" r="2"/><path d="M7.5 13a6 6 0 0 1 0-8M16.500 5a6 6 0 0 1 0 8M4.500 15.500a10 10 0 0 1 0-13M19.500 2.500a10 10 0 0 1 0 13"/><path d="M8 21h8"/>',
    box: '<rect x="3" y="7" width="18" height="10" rx="2"/><path d="M7 12h.01M10.500 12h.01M15 12h3"/>',
    hub: '<circle cx="12" cy="12" r="3"/><circle cx="4.500" cy="5" r="1.800"/><circle cx="19.500" cy="5" r="1.800"/><circle cx="4.500" cy="19" r="1.800"/><circle cx="19.500" cy="19" r="1.800"/><path d="m6 6.300 3.700 3.500M18 6.300l-3.700 3.500M6 17.700l3.700-3.500M18 17.700l-3.700-3.500"/>',
    cast: '<path d="M12 20V12"/><path d="M8.500 15.500a5 5 0 1 1 7 0M5.500 18.500a9 9 0 1 1 13 0"/>',
    pin: '<circle cx="12" cy="12" r="3"/><path d="M12 2v4M12 18v4M2 12h4M18 12h4"/>',
    down: '<path d="M12 4v11M7.500 11 12 15.500 16.500 11"/><path d="M4.500 20h15"/>',
    retry: '<path d="M20 12a8 8 0 1 1-2.600-5.900"/><path d="M20 4v5h-5"/>',
    arrow: '<path d="M5 12h14M13.500 6.500 19 12l-5.500 5.500"/>',
    clock: '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3.500 2"/>',
    plus: '<path d="M12 5v14M5 12h14"/>'
  };

  // ---- textes
  var T = {
    fr: {
      enService: "En service", aSurveiller: "À surveiller", arretee: "Diffusion arrêtée",
      enDirect: function (h) { return "en direct · relevé à " + h; },
      h1ok: "La station diffuse.",
      h1warn: function (n) { return n > 1 ? "La station diffuse, " + n + " points à surveiller." : "La station diffuse, un point à surveiller."; },
      h1err: "La station ne diffuse plus.",
      h1saut: "La station diffuse, mais une antenne a bougé.", aVerifier: "À vérifier",
      ecartMes: function (h, v) { return h + " mm à plat et " + v + " mm en hauteur"; },
      ecartTexte: function (nom, e, q) { return nom + " : la position mesurée s’écarte de " + e + (q ? ", depuis " + q : "") + "."; },
      sautTexte: function (nom, e, q) { return nom + " : l’antenne a bougé d’un coup, de " + e + (q ? " (" + q + ")" : "") + ". La diffusion continue avec la position déclarée."; },
      ecartFaire: "Vérifiez la fixation de l’antenne, puis la position déclarée.",
      subOk: function (n, duree) {
        return (n > 1 ? "Les " + n + " récepteurs envoient leurs corrections." : "Le récepteur envoie ses corrections.") + " Programme en marche depuis " + duree + ".";
      },
      subWarn: function (n, titres) {
        return (n > 1 ? "Les " + n + " récepteurs diffusent. " : "Le récepteur diffuse. ") + titres;
      },
      subPartiel: function (k, n) { return k + " récepteur" + (k > 1 ? "s" : "") + " sur " + n + " diffuse" + (k > 1 ? "nt" : "") + "."; },
      subErr: function (n, sans) {
        return sans ? "Aucune sortie de diffusion n'est réglée : les rovers ne reçoivent aucune correction de cette base."
          : "Arrêt sur " + (n > 1 ? "les " + n + " récepteurs" : "le récepteur") + ". Les rovers ne reçoivent plus aucune correction de cette base.";
      },
      voirAlertes: function (n) { return n > 1 ? "Voir les " + n + " alertes" : "Voir l'alerte"; },
      relancer: "Relancer la liaison", diagReseau: "Diagnostic réseau", relance: "Relance demandée.",
      relanceEchec: function (e) { return "Relance refusée : " + e; },
      kRx: "Récepteurs qui diffusent", sur: function (n) { return "sur " + n; }, auMax: function (n) { return n + " au maximum"; },
      kClients: "Clients locaux", enCeMoment: "en ce moment", sansServeur: "Aucun serveur local",
      externe: "Rovers à vérifier sur le caster extérieur.",
      kDebit: "Débit envoyé", lesRx: function (n) { return n > 1 ? "les " + n + " récepteurs" : "le récepteur"; },
      kDispo: "Disponibilité 24 h", mesurees: function (h) { return h ? "sur " + h + " mesurées" : "pas encore mesurée"; },
      bandeAria: "Diffusion sur les dernières 24 heures, par quart d'heure",
      hier: function (h) { return "hier " + h; }, maintenant: "maintenant",
      bandeVide: "Pas encore de relevé : la bande se remplit par 5 min.",
      bandeOk: "Aucune coupure sur les quarts d'heure mesurés.",
      bandeFaible: function (h) { return "Signal affaibli depuis " + h + "."; },
      bandeCoupures: function (n, h) { return n + " quart" + (n > 1 ? "s" : "") + " d'heure avec coupure, le dernier à " + h + "."; },
      recepteurs: "Récepteurs", choisir: "choisissez celui à détailler",
      diffuse: "Diffuse", surveiller: "À surveiller", arrete: "Arrêté", sansSortie: "Sans diffusion",
      modeleInconnu: "matériel non annoncé (1033)", sat: "sat.",
      ajouter: "Ajouter un récepteur", branches: function (n, m) { return n + " sur " + m + " branchés"; },
      detail: "Détail", recepteur: function (k, l) { return "Récepteur " + k + (l ? " · " + l : ""); },
      pointMontage: function (m, mp) { return m + ", point de montage " + mp; }, sansPoint: "sans point de montage",
      ciel: "Carte du ciel", cielAria: "Carte du ciel : position des satellites au-dessus de l'antenne",
      utilisesVus: function (u, v) { return u + " avec signal reçu · " + v + " vus"; },
      cielNote: "Centre : zénith. Cercles : 60° et 30° de hauteur. Pointillé : masque à 10°. Contour vide : satellite vu, sans signal reçu.",
      cielSansPos: function (n) { return "Position de " + n + " satellite" + (n > 1 ? "s" : "") + " inconnue : il faut les éphémérides et la position de la base."; },
      faibles: function (n) { return n + " satellite" + (n > 1 ? "s" : "") + " sous " + SEUIL_CN0 + " dB-Hz."; },
      zone: function (a, b, e) { return "Zone hachurée : signal plus faible que dans les autres directions à la même hauteur, entre " + a + "° et " + b + "°, sous " + e + "° de hauteur."; },
      signal: "Force du signal", seuil: "seuil " + SEUIL_CN0 + " dB-Hz", utilises: function (n) { return n + " avec signal reçu"; },
      moy: function (v) { return "moy. " + v + " dB-Hz"; }, sousSeuil: function (n) { return "sous le seuil : " + n; },
      nonUtilise: function (n) { return "sans signal reçu : " + n; }, aucunSignal: "Aucun signal reçu de ce récepteur pour le moment.",
      position: "Position", figee: "Référence figée", nonDeclaree: "Position non déclarée",
      lat: "Latitude", lon: "Longitude", haut: "Hauteur sur l'ellipsoïde", inconnue: "inconnue", masquee: "masquée (connectez-vous)",
      ecartDirect: "Écart en direct", posAria: "Écart entre la position mesurée en direct et la position de référence, sur 24 heures",
      etatPilier: { ok: "contrôle de position : stable", drift: "contrôle de position : écart à vérifier", moved: "contrôle de position : antenne déplacée" },
      sansControle: "aucun contrôle de position réglé", calculAutonome: "calcul autonome, précision métrique",
      precH: "Précision horizontale", precV: "Précision verticale", moyenne: "Moyenne", hAnt: "Hauteur d'antenne",
      fenetre: function (m) { return "médiane sur " + m + " min"; }, nonDispo: "non disponible", nonDeclaree2: "non déclarée",
      h24: "Dernières 24 heures", unPoint: "un point toutes les 5 min",
      satUtil: "Satellites avec signal reçu", sigMoy: "Signal moyen",
      miniMaxi: function (a, b) { return "mini " + a + " · maxi " + b; }, pasDeRelevé: "aucun relevé",
      bandes: function (n) { return n ? "Bandes colorées : périodes signalées (" + n + " coupure" + (n > 1 ? "s" : "") + " de la réception)." : "Bandes colorées : périodes signalées (aucune sur 24 heures)."; },
      h24Vide: "Pas encore de relevé : un point s'ajoute toutes les 5 minutes, après 5 minutes de marche.",
      h24Off: "Historiques désactivés dans les réglages : rien n'est gardé.",
      liaisons: "Liaisons", antenneAuxRovers: "de l'antenne aux rovers",
      antenne: "Antenne et récepteur", recoit: "Reçoit", muet: "Ne reçoit rien",
      antenneFaits: function (n, k, l, e) { return n + (n === 1 ? " satellite, " : " satellites, ") + k + " constellation" + (k > 1 ? "s" : "") + (l !== null ? ", " + l + " ms de latence" : "") + (e ? ", entrée " + e : "") + "."; },
      antenneMuette: function (e) { return "Aucune donnée du récepteur" + (e ? " : " + e : "") + "."; },
      boitier: "Ce boîtier", enMarche: "En marche",
      boitierFaits: function (j, cpu, t, libre) { return "Allumé depuis " + j + ". Processeur " + cpu + ", " + t + ", stockage libre " + libre + "."; },
      tempInconnue: "température inconnue",
      hub: "Hub", relie: "Relié", injoignable: "Injoignable", refuse: "Refusé", demarre: "En attente", sansHub: "Aucun hub",
      hubSeul: "Aucun hub réglé : la Station fonctionne seule.",
      hubOk: function (rtt, rev) { return (rtt !== null ? "Réponse en " + rtt + " ms." : "Temps de réponse pas encore mesuré.") + (rev !== null ? " Réglages révision " + rev + "." : ""); },
      hubErr: function (e, s) { return (e ? e + "." : "Plus de réponse.") + (s !== null ? " Prochain essai dans " + s + " s." : ""); },
      caster: "Caster", sorties: "Sorties", sansDiffusion: "Aucune sortie de diffusion réglée pour ce récepteur.",
      clients: function (n) { return n + (n > 1 ? " clients locaux connectés." : " client local connecté."); },
      montage: function (mp) { return "Point de montage " + mp + ". "; },
      sortieErr: function (e) { return e ? e + "." : "Rien ne part."; },
      etatsSortie: { connected: "Connecté", listening: "En écoute", writing: "Écriture en cours", connecting: "Connexion", error: "Injoignable" }, enRetard: "En retard",
      rtcmObserves: "Messages RTCM observés sur cette chaîne", aucunMessage: "aucun message reçu",
      alertes: "Alertes", enCours: function (n) { return n + " en cours"; },
      aucuneAlerte: "Aucune alerte en cours", rienAttention: "Rien ne demande votre attention.",
      alertesInconnues: "inconnu", alertesInconnuesTitre: "Alertes inconnues",
      alertesInconnuesPourquoi: "La Station n'a pas donné la liste de ses alertes (/api/agents sans réponse lisible) : rien ne dit qu'il n'y en a pas.",
      derniereClose: function (h) { return " Dernier retour à la normale : " + h + "."; },
      depuis: function (h, d) { return "depuis " + h + " · " + d; }, voirDetail: "Voir le détail", voirDisques: "Disques et données", voirCiel: "Voir le ciel en détail", tester: "Tester la liaison",
      testReseau: function (b, n, p) { return "Réseau : " + b + " vérification" + (b > 1 ? "s" : "") + " bonne" + (b > 1 ? "s" : "") + " sur " + n + "." + (p ? " À voir : " + p + "." : ""); },
      testEchec: function (e) { return "Test impossible : " + e; },
      journal: "Journal récent", journalVide: "Aucun changement d'état noté.",
      logiciel: "Logiciel", versionInstallee: "Version installée", majDispo: "Mise à jour disponible", aJour: "Aucune mise à jour en attente",
      majTexte: function (v) { return "Version " + v + " reçue du hub, prête à installer."; },
      aJourTexte: "Les mises à jour arrivent par le hub, ou par un fichier envoyé depuis Système › Mises à jour.",
      installer: function (v) { return "Installer la " + v; }, nouveautes: "Lire les nouveautés",
      offreTexte: function (v, n) { return "Version " + v + (n ? " : " + n : ", proposée par le hub."); },
      source: function (h) { return "Source des mises à jour : le hub " + h; },
      fenetreMaj: function (a, b) { return a && b ? "Installation permise du " + a + " au " + b + "." : a ? "Installation permise à partir du " + a + "." : "Installation quand vous le décidez."; },
      verifImpossible: "Vérification impossible", sansHubMaj: "Sans liaison au hub, le boîtier ne peut pas recevoir de mise à jour.",
      aJourSans: "Aucun hub réglé : les mises à jour s'installent par un fichier.", allerMaj: "Système › Mises à jour : installer depuis un fichier, revenir à la version d'avant.",
      instable: "Instable", hubInstable: function (f, rtt, hab) { return f + " échange" + (f > 1 ? "s" : "") + " sans réponse en 1 h." + (rtt !== null ? " Réponse en " + rtt + " ms" + (hab !== null ? " au lieu de " + hab + " ms d'habitude." : ".") : ""); },
      sansInternet: "Sans Internet", sansInternetFaits: "Ni le hub ni le caster ne répondent. Les mesures restent gardées sur le boîtier.",
      installeeLe: "Installée le", microRx: function (k) { return "Micrologiciel récepteur " + k; },
      serie: "Numéro de série", serieAbsente: "non disponible (aucun numéro lisible)", nonAnnonce: "non annoncé",
      pageMuette: "Station injoignable",
      dernierRelevé: function (h, d) { return "dernier relevé reçu à " + h + ", il y a " + d; },
      h1Muet: "Cette page ne reçoit plus rien de la station.",
      subMuet: "La station diffuse peut-être encore : c’est le lien entre cet écran et le boîtier qui est coupé. Les valeurs plus bas sont les dernières reçues, elles ne bougent plus.",
      reessayer: "Réessayer maintenant", essaiAuto: "Nouvel essai automatique toutes les 2 secondes.",
      queFaire: "Que faire",
      faire: ["Vérifiez que cet appareil est sur le même réseau que la station (Wi-Fi ou câble).",
        "Regardez le boîtier : voyant allumé, câble réseau branché.",
        "Si le boîtier est éteint, rebranchez-le et attendez 2 minutes."],
      pasPanne: "Ce n’est pas l’état « Diffusion arrêtée » : celui-là, c’est la station elle-même qui le dit.",
      staleAria: function (h) { return "Dernières valeurs reçues à " + h + ", peut-être dépassées"; },
      stale: function (h) { return "Dernières valeurs reçues à " + h + ". Elles sont peut-être dépassées."; },
      jours: function (n) { return n + (n > 1 ? " jours" : " jour"); }, hierA: "hier ", O: "O"
    },
    en: {
      enService: "Running", aSurveiller: "Watch", arretee: "Broadcast stopped",
      enDirect: function (h) { return "live · read at " + h; },
      h1ok: "The station is broadcasting.",
      h1warn: function (n) { return n > 1 ? "The station is broadcasting, " + n + " things to watch." : "The station is broadcasting, one thing to watch."; },
      h1err: "The station is no longer broadcasting.",
      h1saut: "The station is broadcasting, but an antenna has moved.", aVerifier: "Check now",
      ecartMes: function (h, v) { return h + " mm horizontally and " + v + " mm vertically"; },
      ecartTexte: function (nom, e, q) { return nom + ": the measured position is off by " + e + (q ? ", since " + q : "") + "."; },
      sautTexte: function (nom, e, q) { return nom + ": the antenna moved suddenly, by " + e + (q ? " (" + q + ")" : "") + ". Broadcasting continues with the declared position."; },
      ecartFaire: "Check the antenna mount, then the declared position.",
      subOk: function (n, duree) {
        return (n > 1 ? "All " + n + " receivers are sending corrections." : "The receiver is sending corrections.") + " Program running for " + duree + ".";
      },
      subWarn: function (n, titres) {
        return (n > 1 ? "All " + n + " receivers are broadcasting. " : "The receiver is broadcasting. ") + titres;
      },
      subPartiel: function (k, n) { return k + " of " + n + " receivers broadcasting."; },
      subErr: function (n, sans) {
        return sans ? "No broadcast output is set: rovers get no corrections from this base."
          : "Stopped on " + (n > 1 ? "all " + n + " receivers" : "the receiver") + ". Rovers no longer get any corrections from this base.";
      },
      voirAlertes: function (n) { return n > 1 ? "See the " + n + " alerts" : "See the alert"; },
      relancer: "Restart the link", diagReseau: "Network diagnosis", relance: "Restart requested.",
      relanceEchec: function (e) { return "Restart refused: " + e; },
      kRx: "Receivers broadcasting", sur: function (n) { return "of " + n; }, auMax: function (n) { return n + " at most"; },
      kClients: "Local clients", enCeMoment: "right now", sansServeur: "No local server",
      externe: "Check the external caster for its rovers.",
      kDebit: "Data sent", lesRx: function (n) { return n > 1 ? "all " + n + " receivers" : "the receiver"; },
      kDispo: "24 h availability", mesurees: function (h) { return h ? "over " + h + " measured" : "not measured yet"; },
      bandeAria: "Broadcast over the last 24 hours, per quarter hour",
      hier: function (h) { return "yesterday " + h; }, maintenant: "now",
      bandeVide: "No readings yet: the strip fills every 5 min.",
      bandeOk: "No outage over the measured quarter hours.",
      bandeFaible: function (h) { return "Weak signal since " + h + "."; },
      bandeCoupures: function (n, h) { return n + " quarter hour" + (n > 1 ? "s" : "") + " with an outage, the last at " + h + "."; },
      recepteurs: "Receivers", choisir: "pick one to see its details",
      diffuse: "Broadcasting", surveiller: "Watch", arrete: "Stopped", sansSortie: "Not broadcasting",
      modeleInconnu: "hardware not announced (1033)", sat: "sats",
      ajouter: "Add a receiver", branches: function (n, m) { return n + " of " + m + " connected"; },
      detail: "Details", recepteur: function (k, l) { return "Receiver " + k + (l ? " · " + l : ""); },
      pointMontage: function (m, mp) { return m + ", mountpoint " + mp; }, sansPoint: "no mountpoint",
      ciel: "Sky plot", cielAria: "Sky plot: satellite positions above the antenna",
      utilisesVus: function (u, v) { return u + " with signal received · " + v + " seen"; },
      cielNote: "Centre: zenith. Rings: 60° and 30° elevation. Dotted: 10° mask. Hollow outline: satellite seen, no signal received.",
      cielSansPos: function (n) { return "Position of " + n + " satellite" + (n > 1 ? "s" : "") + " unknown: ephemerides and the base position are needed."; },
      faibles: function (n) { return n + " satellite" + (n > 1 ? "s" : "") + " below " + SEUIL_CN0 + " dB-Hz."; },
      zone: function (a, b, e) { return "Hatched area: signal weaker than in the other directions at the same elevation, between " + a + "° and " + b + "°, below " + e + "° elevation."; },
      signal: "Signal strength", seuil: "threshold " + SEUIL_CN0 + " dB-Hz", utilises: function (n) { return n + " with signal received"; },
      moy: function (v) { return "avg. " + v + " dB-Hz"; }, sousSeuil: function (n) { return "below threshold: " + n; },
      nonUtilise: function (n) { return "no signal received: " + n; }, aucunSignal: "No signal received from this receiver yet.",
      position: "Position", figee: "Fixed reference", nonDeclaree: "Position not declared",
      lat: "Latitude", lon: "Longitude", haut: "Ellipsoidal height", inconnue: "unknown", masquee: "hidden (sign in)",
      ecartDirect: "Live offset", posAria: "Offset between the live position and the reference position, over 24 hours",
      etatPilier: { ok: "position check: steady", drift: "position check: offset to check", moved: "position check: antenna moved" },
      sansControle: "no position check set", calculAutonome: "standalone fix, metre accuracy",
      precH: "Horizontal accuracy", precV: "Vertical accuracy", moyenne: "Averaging", hAnt: "Antenna height",
      fenetre: function (m) { return "median over " + m + " min"; }, nonDispo: "not available", nonDeclaree2: "not declared",
      h24: "Last 24 hours", unPoint: "one point every 5 min",
      satUtil: "Satellites with signal received", sigMoy: "Mean signal",
      miniMaxi: function (a, b) { return "min " + a + " · max " + b; }, pasDeRelevé: "no readings",
      bandes: function (n) { return n ? "Coloured bands: flagged periods (" + n + " reception outage" + (n > 1 ? "s" : "") + ")." : "Coloured bands: flagged periods (none over 24 hours)."; },
      h24Vide: "No readings yet: a point is added every 5 minutes, after 5 minutes of running.",
      h24Off: "History turned off in the settings: nothing is kept.",
      liaisons: "Links", antenneAuxRovers: "from antenna to rovers",
      antenne: "Antenna and receiver", recoit: "Receiving", muet: "Receiving nothing",
      antenneFaits: function (n, k, l, e) { return n + (n === 1 ? " satellite, " : " satellites, ") + k + " constellation" + (k > 1 ? "s" : "") + (l !== null ? ", " + l + " ms latency" : "") + (e ? ", input " + e : "") + "."; },
      antenneMuette: function (e) { return "No data from the receiver" + (e ? ": " + e : "") + "."; },
      boitier: "This unit", enMarche: "Running",
      boitierFaits: function (j, cpu, t, libre) { return "Up for " + j + ". CPU " + cpu + ", " + t + ", " + libre + " storage free."; },
      tempInconnue: "temperature unknown",
      hub: "Hub", relie: "Connected", injoignable: "Unreachable", refuse: "Refused", demarre: "Waiting", sansHub: "No hub",
      hubSeul: "No hub set: the Station works on its own.",
      hubOk: function (rtt, rev) { return (rtt !== null ? "Replies in " + rtt + " ms." : "Response time not measured yet.") + (rev !== null ? " Settings revision " + rev + "." : ""); },
      hubErr: function (e, s) { return (e ? e + "." : "No reply.") + (s !== null ? " Next attempt in " + s + " s." : ""); },
      caster: "Caster", sorties: "Outputs", sansDiffusion: "No broadcast output set for this receiver.",
      clients: function (n) { return n + (n === 1 ? " local client connected." : " local clients connected."); },
      montage: function (mp) { return "Mountpoint " + mp + ". "; },
      sortieErr: function (e) { return e ? e + "." : "Nothing goes out."; },
      etatsSortie: { connected: "Connected", listening: "Listening", writing: "Writing", connecting: "Connecting", error: "Unreachable" }, enRetard: "Late",
      rtcmObserves: "Observed RTCM messages", aucunMessage: "no message received",
      alertes: "Alerts", enCours: function (n) { return n + " active"; },
      aucuneAlerte: "No active alerts", rienAttention: "Nothing needs your attention.",
      alertesInconnues: "unknown", alertesInconnuesTitre: "Alerts unknown",
      alertesInconnuesPourquoi: "The Station did not give its list of alerts (/api/agents without a readable answer): nothing says there are none.",
      derniereClose: function (h) { return " Last return to normal: " + h + "."; },
      depuis: function (h, d) { return "since " + h + " · " + d; }, voirDetail: "See details", voirDisques: "Disks and data", voirCiel: "See the sky in detail", tester: "Test the link",
      testReseau: function (b, n, p) { return "Network: " + b + " of " + n + " checks passed." + (p ? " To look at: " + p + "." : ""); },
      testEchec: function (e) { return "Test impossible: " + e; },
      journal: "Recent log", journalVide: "No state change logged.",
      logiciel: "Software", versionInstallee: "Installed version", majDispo: "Update available", aJour: "No update waiting",
      majTexte: function (v) { return "Version " + v + " received from the hub, ready to install."; },
      aJourTexte: "Updates come from the hub, or from a file sent from System › Updates.",
      installer: function (v) { return "Install " + v; }, nouveautes: "Read what's new",
      offreTexte: function (v, n) { return "Version " + v + (n ? ": " + n : ", offered by the hub."); },
      source: function (h) { return "Update source: hub " + h; },
      fenetreMaj: function (a, b) { return a && b ? "Installation allowed from " + a + " to " + b + "." : a ? "Installation allowed from " + a + "." : "Installation whenever you decide."; },
      verifImpossible: "Cannot check", sansHubMaj: "Without the hub link the unit cannot receive updates.",
      aJourSans: "No hub set: updates are installed from a file.", allerMaj: "System › Updates: install from a file, roll back to the previous version.",
      instable: "Unstable", hubInstable: function (f, rtt, hab) { return f + " exchange" + (f > 1 ? "s" : "") + " without reply in 1 h." + (rtt !== null ? " Replies in " + rtt + " ms" + (hab !== null ? " instead of the usual " + hab + " ms." : ".") : ""); },
      sansInternet: "No Internet", sansInternetFaits: "Neither the hub nor the caster answers. Measurements stay stored on the unit.",
      installeeLe: "Installed on", microRx: function (k) { return "Receiver " + k + " firmware"; },
      serie: "Serial number", serieAbsente: "not available (no readable number)", nonAnnonce: "not announced",
      pageMuette: "Station unreachable",
      dernierRelevé: function (h, d) { return "last reading received at " + h + ", " + d + " ago"; },
      h1Muet: "This page no longer hears from the station.",
      subMuet: "The station may still be broadcasting: it is the link between this screen and the unit that is cut. The values below are the last ones received; they no longer change.",
      reessayer: "Try again now", essaiAuto: "Automatic retry every 2 seconds.",
      queFaire: "What to do",
      faire: ["Check that this device is on the same network as the station (Wi-Fi or cable).",
        "Look at the unit: light on, network cable plugged in.",
        "If the unit is off, plug it back in and wait 2 minutes."],
      pasPanne: "This is not the “Broadcast stopped” state: that one is reported by the station itself.",
      staleAria: function (h) { return "Last values received at " + h + ", possibly out of date"; },
      stale: function (h) { return "Last values received at " + h + ". They may be out of date."; },
      jours: function (n) { return n + (n > 1 ? " days" : " day"); }, hierA: "yesterday ", O: "W"
    }
  };
  // ---- éléments du dessin (generateur/gen.py)
  var esc = Vigie.esc;
  function a(col, pct) { return "color-mix(in srgb," + col + " " + pct + "%,transparent)"; }
  // Une décimale, arrondi des milieux exacts au pair (comme le générateur du dessin).
  function f1(x) {
    var m = /^(-?)(\d+)\.(\d)50*$/.exec(x.toFixed(30));
    if (m && Number(m[3]) % 2 === 0) { return (m[1] === "-" ? "-" : "") + m[2] + "." + m[3]; }
    return x.toFixed(1);
  }
  function ico(n, s, col, sw) {
    return '<svg aria-hidden="true" width="' + (s || 20) + '" height="' + (s || 20) + '" viewBox="0 0 24 24" fill="none" stroke="' + (col || "currentColor") +
      '" stroke-width="' + (sw || 1.7) + '" stroke-linecap="round" stroke-linejoin="round" style="flex:none">' + ICON[n] + "</svg>";
  }
  function chipc(kind, text) {
    var col = { ok: "var(--ok)", warn: "var(--warn)", err: "var(--err)", mut: "var(--ink2)" }[kind];
    var ic = { ok: "check", warn: "warn", err: "stop", mut: "clock" }[kind];
    return '<span style="display:inline-flex;align-items:center;gap:6px;padding:4px 10px 4px 7px;border-radius:999px;border:1px solid ' + a(col, 33) +
      ";background:" + a(col, 10) + ";color:" + col + ';font-size:12.500px;font-weight:600;white-space:nowrap">' + ico(ic, 14, col, 2) + esc(text) + "</span>";
  }
  function panelHead(icon, title, meta) {
    var m = meta ? '<span style="margin-left:auto;font-family:' + MONO + ';font-size:12px;color:var(--mut);text-align:right">' + esc(meta) + "</span>" : "";
    return '<div style="display:flex;align-items:center;gap:10px;margin-bottom:18px"><span style="color:var(--mut);display:flex">' + ico(icon, 18) + "</span>" +
      '<h2 style="margin:0;font-family:' + DISP + ';font-size:18px;font-weight:600;letter-spacing:-.01em">' + esc(title) + "</h2>" + m + "</div>";
  }
  function btn(text, icon, kind, col, attr) {
    var st = kind === "solid" ? "background:" + col + ";color:var(--onacc);border:1px solid " + col
      : "background:transparent;color:var(--ink);border:1px solid var(--line)";
    return '<button type="button"' + (attr || "") + ' style="display:inline-flex;align-items:center;justify-content:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;' +
      "font:600 14px 'IBM Plex Sans',sans-serif;cursor:pointer;" + st + '">' + (icon ? ico(icon, 16, "currentColor", 2) : "") + esc(text) + "</button>";
  }
  function kv(k, v, col) {
    return '<div style="display:flex;justify-content:space-between;gap:12px;align-items:baseline;padding:9px 0;border-top:1px solid var(--line)">' +
      '<span style="font-size:13px;color:var(--mut)">' + esc(k) + '</span><span style="font-family:' + MONO + ";font-size:13.500px;color:" + (col || "var(--ink)") +
      ';text-align:right">' + esc(v) + "</span></div>";
  }
  function node(icon, title, host, chip, facts, col, last, broken) {
    var linec = "border-left:2px " + (broken ? "dashed" : "solid") + " " + (broken ? col : "var(--line)");
    var tail = last ? "" : '<div aria-hidden="true" style="flex:1;min-height:14px;' + linec + '"></div>';
    var h = host ? '<span style="font-family:' + MONO + ';font-size:12px;color:var(--mut);overflow-wrap:anywhere">' + esc(host) + "</span>" : "";
    return '<div style="display:flex;gap:14px"><div style="display:flex;flex-direction:column;align-items:center;gap:6px">' +
      '<div style="width:40px;height:40px;border-radius:11px;background:var(--p2);border:1px solid ' + a(col, 40) + ";color:" + col +
      ';display:flex;align-items:center;justify-content:center">' + ico(icon, 20) + "</div>" + tail + "</div>" +
      '<div style="flex:1;min-width:0;padding-bottom:' + (last ? 0 : 18) + 'px;display:flex;flex-direction:column;gap:6px">' +
      '<div style="display:flex;align-items:center;gap:8px 10px;flex-wrap:wrap"><span style="font-size:15px;font-weight:600">' + esc(title) + "</span>" + chip + "</div>" + h +
      '<p style="margin:0;font-size:13.500px;line-height:1.5;color:var(--ink2)">' + esc(facts) + "</p></div></div>";
  }
  function alertCard(kind, title, body, since, actions) {
    var col = "var(--" + kind + ")", ic = kind === "warn" ? "warn" : "stop";
    return '<div style="display:flex;gap:14px;padding:16px;border-radius:12px;background:' + a(col, 8) + ";border:1px solid " + a(col, 35) + '">' +
      '<span style="color:' + col + ';display:flex;padding-top:1px">' + ico(ic, 22, col, 1.9) + '</span><div style="flex:1;min-width:0;display:flex;flex-direction:column;gap:8px">' +
      '<div style="display:flex;gap:6px 12px;flex-wrap:wrap;align-items:baseline"><h3 style="margin:0;font-size:15.500px;font-weight:600">' + esc(title) + "</h3>" +
      '<span style="font-family:' + MONO + ';font-size:12px;color:var(--ink2)">' + esc(since) + "</span></div>" +
      '<p style="margin:0;font-size:14px;line-height:1.55;color:var(--ink2)">' + esc(body) + '</p><div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:4px">' + actions + "</div></div></div>";
  }
  function journal(rows) {
    return rows.map(function (r) {
      var col = { ok: "var(--ok)", warn: "var(--warn)", err: "var(--err)", mut: "var(--mut)" }[r[2]];
      return '<div style="display:flex;gap:12px;align-items:baseline;padding:10px 0;border-top:1px solid var(--line)">' +
        '<span style="font-family:' + MONO + ';font-size:12px;color:var(--mut);flex:0 0 82px">' + esc(r[0]) + "</span>" +
        '<span aria-hidden="true" style="width:8px;height:8px;border-radius:50%;background:' + col + ';flex:none;position:relative;top:-1px"></span>' +
        '<span style="font-size:13.500px;line-height:1.5;color:var(--ink2)">' + esc(r[1]) + "</span></div>";
    }).join("");
  }
  function shape(s, x, y, r, fill, stroke, sw) {
    var st = 'fill="' + fill + '" stroke="' + (stroke || "none") + '" stroke-width="' + (sw || 0) + '"';
    if (s === "G") { return '<circle cx="' + f1(x) + '" cy="' + f1(y) + '" r="' + r + '" ' + st + "/>"; }
    if (s === "E") { return '<path d="M' + f1(x) + " " + f1(y - r * 1.25) + "l" + f1(r * 1.25) + " " + f1(r * 1.25) + "l" + f1(-r * 1.25) + " " + f1(r * 1.25) + "l" + f1(-r * 1.25) + " " + f1(-r * 1.25) + 'z" ' + st + "/>"; }
    if (s === "R") { return '<path d="M' + f1(x) + " " + f1(y - r * 1.2) + "l" + f1(r * 1.15) + " " + f1(r * 2.05) + "h" + f1(-r * 2.3) + 'z" ' + st + "/>"; }
    return '<rect x="' + f1(x - r * 0.95) + '" y="' + f1(y - r * 0.95) + '" width="' + f1(r * 1.9) + '" height="' + f1(r * 1.9) + '" rx="1" ' + st + "/>";
  }
  function forme(sys) { return SYS[sys] || "B"; }
  function couleur(sys) { return SYS[sys] ? "var(--" + SYS[sys] + ")" : "var(--ink2)"; }
  function legendShape(sys) {
    return '<svg aria-hidden="true" width="14" height="14" viewBox="-7 -7 14 14" style="flex:none">' + shape(forme(sys), 0, 0, 4.2, couleur(sys)) + "</svg>";
  }
  // Mêmes règles que le générateur : encre des mots d'état, couleurs des dessins SVG dans « style ».
  function inks(html) { return html.replace(/(^|[^\w-])color:var\(--(ok|warn|err|G|E)\)/g, "$1color:var(--$2t)"); }
  function svgvars(html) {
    return html.replace(/<(circle|path|rect|text)\b[^>]*>/g, function (tag) {
      var found = [], re = / (fill|stroke)="(var\(--[A-Za-z0-9]+\))"/g, m;
      while ((m = re.exec(tag))) { found.push(m[1] + ":" + m[2]); }
      if (!found.length) { return tag; }
      tag = tag.replace(/ (fill|stroke)="var\(--[A-Za-z0-9]+\)"/g, "");
      var end = /\/>$/.test(tag) ? "/>" : ">";
      return tag.slice(0, -end.length) + ' style="' + found.join(";") + '"' + end;
    });
  }

  // ---- lecture des données
  function nb(v) { return typeof v === "number" && isFinite(v) ? v : null; }
  function meilleur(cnr) {
    var b = null;
    Object.keys(cnr || {}).forEach(function (k) { var v = nb(cnr[k]); if (v !== null && (b === null || v > b)) { b = v; } });
    return b;
  }
  function sats(p) {
    return (p && Array.isArray(p.sky) ? p.sky : []).map(function (s) {
      var cn = meilleur(s.cnr), sat = String(s.sat || "");
      return { sys: String(s.sys || sat.charAt(0)), prn: sat.slice(1), nom: sat, az: nb(s.az), el: nb(s.el), cn: cn, used: cn !== null };
    });
  }
  function entreeActive(p) {
    var e = p && Array.isArray(p.inputs) ? p.inputs : [];
    return e[nb(p && p.active_input) || 0] || e[0] || null;
  }
  function diffusions(p) { return (p && Array.isArray(p.outputs) ? p.outputs : []).filter(function (o) { return DIFFUSION[o.kind]; }); }
  function recoit(p) { var e = entreeActive(p); return !!(e && e.state === "receiving"); }
  // État d'une chaîne : diffuse (entrée qui reçoit, au moins une sortie de diffusion active), à
  // surveiller (une alerte la concerne, ou une de ses sorties de diffusion est coupée), arrêtée.
  function etatChaine(p, al) {
    var d = diffusions(p);
    if (!d.length) { return "mut"; }
    var actives = d.filter(function (o) { return ACTIVES[o.state]; }).length;
    if (!recoit(p) || !actives) { return "err"; }
    var vise = al.some(function (x) { return Array.isArray(x.chains) && x.chains.indexOf(p.id) >= 0; });
    return vise || actives < d.length ? "warn" : "ok";
  }
  function serveurLocal(o) { return o.kind === "ntrip_caster" || o.kind === "tcp_server"; }
  function clientsLocaux(sorties) {
    var locaux = sorties.filter(serveurLocal);
    if (!locaux.length || locaux.some(function (o) { return nb(o.clients) === null; })) { return null; }
    return locaux.reduce(function (s, o) { return s + o.clients; }, 0);
  }
  function faitsSortie(t, s) {
    if (s.kind === "serial") { return ""; }
    var point = s.kind === "ntrip" || s.kind === "ntrip_caster" ? s.mountpoint : "";
    var texte = s.kind === "ntrip" ? t.externe : nb(s.clients) === null ? t.nonDispo : t.clients(s.clients);
    return (point ? t.montage(point) : "") + texte;
  }

  function duree(s, lg) {
    s = Math.max(0, Math.floor(s));
    if (s >= 2 * 86400) { return T[lg].jours(Math.floor(s / 86400)); }
    var h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60);
    if (h) { return h + " h " + m + " min"; }
    return m ? m + " min" : s + " s";
  }
  function deux(n) { return String(n).padStart(2, "0"); }
  function heureMinute(d) { return deux(d.getHours()) + ":" + deux(d.getMinutes()); }
  function heureSeconde(d) { return heureMinute(d) + ":" + deux(d.getSeconds()); }
  // « 10:29 », « hier 18:40 », « 3 déc. » (heure de l'appareil).
  function quand(ms, lg) {
    if (nb(ms) === null || !Number.isFinite(new Date(ms).getTime())) return "—";
    var d = new Date(ms), n = new Date(), j = new Date(n.getFullYear(), n.getMonth(), n.getDate()).getTime();
    if (ms >= j) { return heureMinute(d); }
    if (ms >= j - 86400000) { return T[lg].hierA + heureMinute(d); }
    return d.toLocaleDateString(lg === "en" ? "en-GB" : "fr-FR", { day: "numeric", month: "short" });
  }
  function date(ms, lg) { return new Date(ms).toLocaleDateString(lg === "en" ? "en-GB" : "fr-FR", { day: "numeric", month: "short", year: "numeric" }); }
  function nombre(n, lg, dec) { return Vigie.nombre(n, lg, dec); }
  function kbps(octetsParS, lg) { return octetsParS === null ? "—" : nombre(octetsParS * 8 / 1000, lg, octetsParS === 0 ? 0 : 1); }
  function degres(v, pos, neg, lg) {
    if (v === null) { return T[lg].inconnue; }
    var s = Math.abs(v).toFixed(8).split("."), dec = s[1].replace(/(\d{3})(?=\d)/g, "$1 ");
    return s[0] + (lg === "en" ? "." : ",") + dec + "° " + (v >= 0 ? pos : neg);
  }

  // Même identité que l'historique 24 h. Le total peut masquer le recul d'un compteur.
  function octetsDepuis(avant, sorties) {
    if (!avant || !sorties || !sorties.length || avant.length !== sorties.length) { return null; }
    var somme = 0;
    for (var i = 0; i < sorties.length; i++) {
      var a = avant[i], b = sorties[i];
      if (!a || !b || a.kind !== b.kind || a.label !== b.label || a.name !== b.name ||
          !Number.isSafeInteger(a.bytes_sent) || !Number.isSafeInteger(b.bytes_sent) ||
          a.bytes_sent < 0 || b.bytes_sent < a.bytes_sent) { return null; }
      somme += b.bytes_sent - a.bytes_sent;
    }
    return Number.isSafeInteger(somme) ? somme : null;
  }
  function majDebit(chs, st, recu) {
    // Changer de vue ou de langue redessine le même relevé.
    if (debit && debit.recu === recu) { return; }
    var t = nb(st.now_ms) === null ? recu.getTime() : st.now_ms, uptime = nb(st.uptime_s);
    var ms = debit && t - debit.t;
    // uptime_s est tronqué à la seconde. Après redémarrage ou interruption, repartir du relevé courant.
    var comparable = debit && ms >= 2000 && ms <= 3 * INTERVALLE &&
      (uptime === null || debit.uptime === null || Math.abs(ms - 1000 * (uptime - debit.uptime)) < 1000);
    var par = Object.create(null), parBps = Object.create(null), total = null;
    var complet = comparable && chs.length === debit.nombre;
    chs.forEach(function (p) {
      var avant = comparable && debit.par[p.id], sorties = Array.isArray(p.outputs) ? p.outputs : null;
      par[p.id] = sorties;
      var delta = octetsDepuis(avant, sorties);
      parBps[p.id] = delta === null ? null : delta * 1000 / ms;
      if (delta !== null) { total = (total || 0) + delta; }
      else if (!(avant && sorties && !avant.length && !sorties.length)) { complet = false; }
    });
    debit = { recu: recu, t: t, uptime: uptime, nombre: chs.length, par: par, parBps: parBps,
      premier: !debit, bps: complet && Number.isSafeInteger(total) ? total * 1000 / ms : null };
  }
  // Dernier point des 24 h uniquement au chargement, jamais pour combler une mesure invalide.
  // Une chaîne en quarantaine n'envoie rien : ni le dernier point des 24 h, ni ce qu'écrivent ses enregistrements.
  var muettes = [];
  function bpsChaine(id, pts) {
    if (muettes.indexOf(id) >= 0) { return 0; }
    if (debit && !debit.premier) { return nb(debit.parBps[id]); }
    for (var k = pts.length - 1; k >= 0; k--) { if (pts[k].chain === id && nb(pts[k].out_bps) !== null) { return pts[k].out_bps; } }
    return null;
  }

  // L’heure de la Station sert à fermer une journée UTC et à donner une
  // échéance. Seules les époques réellement lues comptent dans les 24 h.
  var controleJour = null;
  function jourUtc(ms) { return new Date(ms).toISOString().slice(0, 10).replace(/-/g, ""); }
  function journee(recordings, id, maintenant) {
    var auj = jourUtc(maintenant), etat = { maintenant: maintenant };
    recordings.forEach(function (r) {
      if (r.pipeline !== id || r.kind !== "rinex" || r.unavailable || !Number.isInteger(r.index)) return;
      (r.days || []).forEach(function (j) {
        if (!/^\d{8}$/.test(j.day) || j.day > auj) return;
        (j.files || []).forEach(function (f) {
          if (!/^[^/\\]+_01D_30S_MO\.rnx(?:\.gz)?$/.test(f.name)) return;
          var fichier = { jour: j.day, f: f, param: new URLSearchParams({
            pipeline: id, index: String(r.index), path: j.day + "/" + f.name
          }).toString() };
          if (j.day === auj) etat.actuel = fichier;
          else if (!etat.clos || j.day > etat.clos.jour) etat.clos = fichier;
        });
      });
    });
    return etat;
  }
  async function releverJour(lire, vg, st, pos) {
    if (!vg || !vg.demarrage || vg.demarrage.masque !== false || !st || !Array.isArray(st.pipelines)) return null;
    var rx = st.pipelines.find(function (p) { return !p.derived; });
    if (!rx || (pos && (pos.pipelines || []).some(function (p) { return p.id === rx.id && p.declared; }))) return null;
    var bilan = await lire("/api/records");
    var recordings = bilan && Array.isArray(bilan.recordings) ? bilan.recordings : [];
    var jour = journee(recordings, rx.id, nb(st.now_ms) || Date.now()), clos = jour.clos;
    // Le fichier quotidien n’existe pas encore. Le compteur de la période
    // ouverte porte sur les époques reçues, sans extrapolation depuis l’heure.
    var ouverte = (vg.recording_days || []).find(function (x) {
      return x.pipeline === rx.id && Number.isInteger(x.epochs) && x.epochs > 0 && x.epochs <= 2880 &&
        nb(x.start_ms) > 0 && x.start_ms <= jour.maintenant && jourUtc(x.start_ms) === jourUtc(jour.maintenant);
    });
    if (ouverte) jour.actuel = { f: ouverte, ouvert: true };
    // L’inventaire récent fournit déjà les nombres. Pour les anciens fichiers,
    // mémoriser une seule vérification, jamais sur une journée encore en cours.
    if (clos && !Number.isInteger(clos.f.epochs)) {
      var cle = JSON.stringify([clos.param, clos.f.size, clos.f.modified_utc]);
      if (!controleJour || controleJour.cle !== cle) {
        controleJour = { cle: cle, resultat: lire("/api/records/check?" + clos.param).catch(function () { return null; }) };
      }
      var q = await controleJour.resultat;
      if (q && !q.error && q.conform !== false && (!q.interval_s || q.interval_s === 30)) {
        clos.f = Object.assign({}, clos.f, { epochs: q.epochs });
      }
    }
    return jour;
  }

  // Demande de moyenne au hub (contrat 23, page État › Position). Lue seulement tant que « Pour
  // commencer » attend une position. Une réponse vaut une minute. Pendant que la Station relit le hub
  // (busy), sa réponse est l'état d'avant : elle est relue au relevé suivant. La Station, elle,
  // n'interroge le hub qu'une fois toutes les 20 s au plus.
  var moyenne = null;
  function releverMoyenne(lire, vg, st, pos) {
    var rx = premierRecepteurDe(st, vg);
    var p = rx && ((pos || {}).pipelines || []).find(function (x) { return x.id === rx.id; });
    if (!vg || !p || p.declared || !vg.demarrage || vg.demarrage.masque !== false ||
      !(st.hub || (st.hubs || []).length)) { moyenne = null; return null; }
    if (moyenne && moyenne.id === rx.id && Date.now() - moyenne.lu < 60000) return moyenne.lien;
    return lire("/api/vigie/hub/moyenne").then(function (r) {
      var l = (r && Array.isArray(r.links) ? r.links : []).find(function (x) { return x.pipeline === rx.id; }) || null;
      moyenne = l && l.linked && !l.busy && (l.known || l.error) ? { id: rx.id, lu: Date.now(), lien: l } : null;
      return l;
    });
  }
  function premierRecepteurDe(st, vg) {
    return ((st || {}).pipelines || []).find(function (p) {
      return !p.derived && !((vg || {}).pipelines || []).some(function (x) { return x.id === p.id && x.derived; });
    });
  }

  // ---- page
  function charger(api, outils, identite, statut) {
    var lire = function (c) { return api(c).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); };
    var pos = lire("/api/position");
    var jour = Promise.all([identite, statut, pos]).then(function (r) { return releverJour(lire, r[0], r[1], r[2]); });
    var demande = Promise.all([identite, statut, pos]).then(function (r) { return releverMoyenne(lire, r[0], r[1], r[2]); });
    var entree = Promise.all([identite, statut]).then(function (r) {
      var vg = r[0], st = r[1];
      if (!vg || !st || !(st.pipelines || []).some(function (p) {
        return !p.suspended && !p.derived && (!mesures(p) || (vg.receiver_pending || []).length || relance ||
          (vg.receiver_inputs || []).some(function (x) { return x.pipeline === p.id && !x.observations; }));
      })) return { entrees: [], remplacements: [] };
      return lire("/api/settings").then(function (s) {
        return { entrees: entreesReglage(vg, st, s), remplacements: remplacements(vg, st, s),
          cible: s && relance && reglageRx && serie(vg, st, s, reglageRx.pipeline, reglageRx.index) };
      });
    });
    return Promise.all([lire("/api/vigie/24h"), pos, lire("/api/pilier"), lire("/api/pilier/history"),
      lire("/api/hub/history"), lire("/api/journal/etats"), lire("/api/update"), lire("/api/monitor"), lire("/api/vigie/rtcm"), jour, entree, demande])
      .then(function (r) {
        return { j24: r[0], position: r[1], pilier: r[2], pilierH: r[3], hubH: r[4], journal: r[5], update: r[6], monitor: r[7], rtcm: r[8], jour: r[9], entrees: r[10].entrees, cible: r[10].cible, remplacements: r[10].remplacements, moyenne: r[11] };
      });
  }

  function lienDebut(href, libelle) {
    return '<a class="repere-lien" href="' + esc(href) + '">' + esc(libelle) + '</a>';
  }
  function suivi(lg, p) {
    var fr = lg === "fr", c = reglageRx && p && p.id === reglageRx.pipeline ? reglageRx : null;
    // Le premier relevé après la maintenance peut encore décrire l’entrée
    // suspendue. Une reprise ou une déconnexion ultérieure garde son propre état.
    if (c && c.transition > Date.now()) {
      if (c.etape === "retabli") return fr ? "Réglages d’avant rétablis." : "Previous settings restored.";
      if (c.etape === "ok") return fr ? "Récepteur réglé" : "Receiver configured";
    }
    if (p && (maintenance(p) || (c && ["envoi", "retour", "relance"].includes(c.etape)))) {
      return fr ? "Réglage en cours…" : "Configuring receiver…";
    }
    return "";
  }
  function sansDiffuser(lg, rx, infos, choixRx, donneesRx) {
    var fr = lg === "fr", nom = infos && ((infos.receiver || {}).model || infos.label || rx.id);
    var titre = suivi(lg, rx);
    if (!titre && !rx && choixRx.length) {
      titre = choixRx.every(function (x) { return x.reason === "nothing"; }) ?
        (fr ? "Appareil branché." : "Device connected.") :
        (fr ? "Récepteur trouvé : choisissez ci-dessous." : "Receiver found. Choose below.");
    }
    if (!titre && donneesRx) titre = fr ? "Le récepteur n’envoie pas de mesures." : "The receiver is not sending observations.";
    if (!titre) titre = !rx ? (fr ? "Station prête. Branchez un récepteur." : "Station ready. Plug in a receiver.") :
      recoit(rx) ? (fr ? "Récepteur reçu. Rien n'est envoyé pour l'instant." : "Receiver connected. Nothing is being sent yet.") :
      (nom ? nom + " · " : "") + (fr ? "Le récepteur n’envoie rien. Vérifiez son câble et son alimentation." :
        "The receiver is silent. Check its cable and power.");
    return '<section class="p reponse reponse-neutre" data-debut><h1 class="h1">' + esc(titre) + '</h1></section>';
  }
  function appareils(vg) {
    var series = new Set();
    return (Array.isArray(vg.detectes) ? vg.detectes : []).filter(function (x) {
      if (!x || typeof x.path !== "string" || !x.path || x.state === "same_device") return false;
      // Deux interfaces USB du même appareil silencieux ne font qu’un choix.
      var m = !x.observations && (x.reason === "nothing" || x.state === "not_gnss") && /\/(usb-.+_[^/]+)-if\d{2}(?:-port\d+)?$/.exec(x.path);
      if (!m) return true;
      if (series.has(m[1])) return false;
      series.add(m[1]); return true;
    });
  }
  // Réutiliser une entrée absente conserve la position et les sorties déjà réglées.
  function remplacements(vg, st, s) {
    var choix = [];
    if (!s) return choix;
    (st.pipelines || []).forEach(function (p) {
      (p.inputs || []).forEach(function (e, k) {
        if (e.state !== "absent") return;
        var c = serie(vg, st, s, p.id, k);
        if (!c || c.mesures) return;
        appareils(vg).forEach(function (x) {
          // Un port non reconnu peut être un récepteur à une autre vitesse.
          // Elle est cherchée après l’accord, à partir de 115200 si elle manque.
          var muet = x.state === "not_gnss", baud = muet ? x.baud || 115200 : x.baud;
          if ((muet || x.state === "to_configure") && typeof x.observations === "boolean" &&
              x.path !== c.path && Number.isInteger(baud) && baud > 0) {
            choix.push({ pipeline: c.pipeline, index: k, avant: c.path, device: x.path, baud: baud, regler: !x.observations });
          }
        });
      });
    });
    return choix;
  }
  function sansDonnee(lg) {
    return lg === "fr" ? "Appareil branché, aucune donnée. Si c'est votre récepteur :" :
      "Device connected, no data. If this is your receiver:";
  }
  function proposer(lg, vg, choix) {
    var fr = lg === "fr";
    return appareils(vg).filter(function (x) {
      return (x.state === "to_configure" && x.observations === true) || choix.some(function (c) { return c.device === x.path; });
    }).map(function (x, _, liste) {
      var texte = x.state === "not_gnss" ? (liste.length > 1 ? x.path.split("/").pop() + " · " : "") + sansDonnee(lg) :
        fr ? "Nouveau récepteur trouvé sur " + x.path + ". Il n'est pas utilisé." :
        "New receiver found on " + x.path + ". It is not in use.";
      var utiliser = choix.map(function (e, k) {
        if (e.device !== x.path) return "";
        var libelle = e.regler ? (fr ? "Utiliser et régler ce récepteur pour " : "Use and configure this receiver for ") :
          (fr ? "Utiliser ce récepteur pour " : "Use this receiver for ");
        return btn(libelle + e.pipeline, "arrow", "solid", "var(--ink)", ' data-remplacer="' + k + '"');
      }).join("");
      if (!utiliser) utiliser = lienDebut("reglages-station.html?port=" + encodeURIComponent(x.path) +
        "#ajout-recepteur", fr ? "Ajouter" : "Add");
      return '<div class="p proposition">' + esc(texte) + " " + utiliser + (x.observations ? "" : avertir(lg)) + "</div>";
    }).join("");
  }
  function sortiesCoupees(st) {
    var coupures = [];
    (st.pipelines || []).forEach(function (p) {
      (p.outputs || []).forEach(function (s, k) {
        if (!DIFFUSION[s.kind]) return;
        coupures.push({ pipeline: p.id, index: Number.isInteger(s.index) ? s.index : k, kind: s.kind,
          nom: s.name || s.mountpoint || p.id, coupee: !p.suspended && s.state === "disabled" });
      });
    });
    return coupures.every(function (s) { return s.coupee; }) ? coupures : [];
  }
  function envoiCoupe(lg, sorties) {
    var fr = lg === "fr";
    return '<section class="p reponse reponse-neutre" data-debut><h1 class="h1">' +
      (fr ? "L’envoi est coupé dans les réglages." : "Broadcasting is turned off in settings.") + '</h1>' +
      sorties.map(function (s, k) {
        return btn((fr ? "Rallumer la sortie" : "Turn output back on") + (sorties.length > 1 ? " · " + s.nom : ""),
          "arrow", "solid", "var(--ink)", ' data-rallumer="' + k + '"');
      }).join("") + '</section>';
  }
  var actionStation = null;
  function messageAction(lg) {
    if (!actionStation) return "";
    var fr = lg === "fr", erreur = actionStation === "erreur";
    var texte = erreur ? (fr ? "Les réglages n’ont pas été confirmés. Vérifiez le récepteur et réessayez." :
      "Settings not confirmed. Check the receiver and try again.") :
      actionStation === "relance" ? (fr ? "La Station redémarre…" : "The Station is restarting…") :
      (fr ? "Enregistrement…" : "Saving…");
    return '<p data-action-station role="' + (erreur ? "alert" : "status") + '">' + texte + '</p>';
  }
  async function modifierStation(o, cible, remplacer) {
    if (!cible || o.muet() || relance || (actionStation && actionStation !== "erreur") || (reglageRx && reglageRx.occupe)) return;
    actionStation = "envoi";
    o.rendre();
    try {
      if (remplacer && cible.regler && !(await Vigie.session())) { actionStation = null; o.rendre(); return; }
      var r = await Promise.all([o.api("/api/vigie"), o.api("/api/status"), o.api("/api/settings")]);
      var p = cherche(r[2].pipelines, cible.pipeline);
      if (actionStation !== "envoi") return;
      if (!p || p.enabled === false || o.muet()) throw new Error();
      var resultat;
      if (remplacer) {
        var valable = remplacements(r[0], r[1], r[2]).some(function (c) {
          return c.pipeline === cible.pipeline && c.index === cible.index && c.device === cible.device &&
            c.baud === cible.baud && c.avant === cible.avant && c.regler === cible.regler;
        });
        if (!valable) throw new Error();
        resultat = await o.api("/api/vigie/settings/apply", { methode: "POST", corps: { changes: [
          { op: "input_set", pipeline: cible.pipeline, index: cible.index, device: cible.device },
          { op: "input_baud", pipeline: cible.pipeline, index: cible.index, baud: cible.baud }
        ] } });
      } else {
        var sortie = (p.outputs || []).find(function (x) { return x.index === cible.index; });
        if (!sortie || sortie.kind !== cible.kind || sortie.enabled !== false ||
            !sortiesCoupees(r[1]).some(function (x) { return x.pipeline === cible.pipeline && x.index === cible.index; })) throw new Error();
        resultat = await o.api("/api/settings/apply", { methode: "POST", corps: { change: {
          op: "output_enable", pipeline: cible.pipeline, index: cible.index, enabled: true
        } } });
      }
      if (actionStation !== "envoi") return;
      if (!resultat || resultat.applied !== true) throw new Error();
      if (remplacer && cible.regler) {
        actionStation = null;
        reglageRx = { pipeline: cible.pipeline, index: cible.index, path: cible.device, baud: cible.baud, regler: true };
        attendreRelance(reglageRx);
      } else actionStation = "relance";
    } catch (_) { actionStation = "erreur"; }
    o.rendre();
  }
  // L’accord reste en mémoire dans cet onglet seulement, jamais dans l’adresse ni le stockage du navigateur.
  var enregMesures = true; // case de l'ajout d'un récepteur
  var reglageRx = null, relance = null, ecoute = false, perteEcoute = 0;
  function principal(x) {
    return x.state === "to_configure" && x.observations === true && x.reason === "several" && x.baud > 0;
  }
  function aRegler(x) {
    return !x.observations && ["to_configure", "not_gnss"].includes(x.state) &&
      ["nmea_only", "no_observations", "nothing"].includes(x.reason);
  }
  function mesures(p) {
    var obs = p.obs || {};
    return p.observations === true || nb(obs.latency_ms) !== null ||
      Object.values(obs.satellites || {}).some(function (n) { return n > 0; }) ||
      Object.keys(p.types || {}).some(function (k) { return /^(100[1-49]|101[0-2]|10[789][1-7]|11[0-3][1-7])$/.test(k) && p.types[k].count > 0; }) ||
      sats(p).some(function (s) { return s.used; });
  }
  function cherche(liste, id) {
    return (liste || []).find(function (x) { return x.id === id; });
  }
  function maintenance(p) {
    return (p.inputs || []).some(function (e) { return e.state === "maintenance"; });
  }
  function donnees(e) {
    return e && e.bytes > 0 && !["absent", "disabled", "maintenance", "error"].includes(e.state);
  }
  function pending(vg, id, index, baud) {
    return (vg.receiver_pending || []).some(function (x) {
      return x.pipeline === id && x.index === index && x.baud === baud;
    });
  }
  // L'état vivant dit si la Station reçoit. Les réglages servent à retrouver
  // le port exact, jamais à déduire qu'un appareil est encore branché.
  function serie(vg, st, s, id, index) {
    var p = cherche(st.pipelines, id), i = cherche(vg.pipelines, id), q = cherche(s.pipelines, id);
    var e = q && q.inputs && q.inputs[index], entree = p && p.inputs && p.inputs[index];
    if (!p || !i || p.derived || i.derived || p.suspended || !q || q.derived || q.enabled === false ||
        !entree || ["maintenance", "disabled"].includes(entree.state) || !e || e.enabled === false ||
        e.kind !== "serial" || !e.device || !Number.isInteger(e.baud) || e.baud <= 0) return null;
    var recu = (vg.receiver_inputs || []).find(function (x) { return x.pipeline === id && x.index === index; });
    return { pipeline: id, index: index, path: e.device, baud: e.baud, nom: i.label || id,
      absente: entree.state === "absent", donnees: donnees(entree) && (!recu || recu.data), mesures: recu ? recu.observations : mesures(p),
      attente: pending(vg, id, index, e.baud), modele: (i.receiver || {}).model };
  }
  function entreesReglage(vg, st, s) {
    var liste = [];
    if (!s) return liste;
    (st.pipelines || []).forEach(function (p) {
      (p.inputs || []).forEach(function (_, index) {
        var c = serie(vg, st, s, p.id, index);
        if (!c || c.absente || (c.mesures && (!c.attente || (p.active_input != null && p.active_input !== index)))) return;
        c.enregistrer = c.mesures && c.attente;
        liste.push(c);
      });
    });
    return liste;
  }
  function memeEntree(c, e) { return e && e.kind === "serial" && e.device === c.path && e.baud === c.baud; }
  function avertir(lg) {
    return '<span class="note-reglage">' + (lg === "fr" ?
      "Ses réglages actuels seront remplacés, y compris une position fixe." :
      "Its current settings will be replaced, including a fixed position.") + '</span>';
  }
  function nomModele(modele) {
    if (!modele) return "";
    return { ublox_f9p: "u-blox F9P", ublox_x20p: "u-blox X20P", ublox_brut: "u-blox",
      unicore_um980: "UM980", unicore_um982: "UM982", septentrio_mosaic: "mosaic" }[modele] || modele;
  }
  function choixInitial(lg, vg) {
    var fr = lg === "fr", liste = appareils(vg);
    if (!liste.length) return (fr ?
      "Branchez votre récepteur en USB : il sera trouvé tout seul. Un port série libre est aussi écouté." :
      "Plug in your receiver by USB: it will be found automatically. A free serial port is checked too.") + " " +
      lienDebut("reglages-station.html#ajout-recepteur", fr ? "Ajouter à la main" : "Add manually");
    var plusieurs = liste.some(principal);
    var texte = plusieurs ? (fr ? "Plusieurs récepteurs trouvés. Lequel est le principal ?" :
      "Several receivers found. Which one is the main one?") : "";
    texte += liste.map(function (x, i) {
      if (reglageRx && reglageRx.path === x.path) return esc(nomModele(reglageRx.modele) || (fr ? "Réglage en cours…" : "Configuring receiver…"));
      var quel = principal(x), regler = aRegler(x);
      var libelle = quel ? (fr ? "Utiliser ce récepteur" : "Use this receiver") :
        (fr ? "Régler le récepteur" : "Configure receiver");
      var chaine = liste.length > 1 ? esc(x.path.split("/").pop()) + " · " : "";
      var ligne = quel ? esc(x.path) : !regler ? esc(VigieVue.detection(lg, x)) : chaine +
        (x.reason === "nothing" ? sansDonnee(lg) :
          (fr ? "Récepteur trouvé, il reste à le régler" : "Receiver found, ready to configure"));
      if (quel || regler) ligne += '<button type="button" data-utiliser="' + i + '" aria-label="' +
        esc(libelle + " · " + x.path) + '"' + (regler ? ' title="' + esc(VigieVue.detection(lg, x)) + '"' : '') +
        (reglageRx ? ' disabled' : '') + '>' + esc(libelle) + '</button>';
      return '<div class="port-detecte">' + ligne + (regler ? avertir(lg) : "") + '</div>';
    }).join("");
    if (liste.some(function (x) { return principal(x) || aRegler(x); })) {
      texte += '<label class="note-reglage" style="display:flex;align-items:flex-start;gap:10px;margin-top:12px;cursor:pointer"><input type="checkbox" data-mesures style="width:19px;height:19px;flex:none;margin:0"' +
        (enregMesures ? " checked" : "") + (reglageRx ? " disabled" : "") + "><span>" + (fr ? "Enregistrer les mesures (RINEX, environ 5 à 10 Mo par jour, gardées 30 jours). Vous pourrez arrêter ou reprendre dans Réglages." :
          "Record measurements (RINEX, about 5 to 10 MB a day, kept 30 days). You can stop or resume in Settings.") + "</span></label>";
    }
    return texte;
  }

  function guideRtcm(lg, ouvert) {
    var fr = lg === "fr";
    var etapes = fr ? [
      ["Sortie du récepteur", "Dans l’outil du fabricant, choisissez le mode base et une sortie RTCM 3. Les phrases NMEA seules ne suffisent pas."],
      ["Messages", "Envoyez la position (1005 ou 1006) et les observations MSM des constellations suivies, par exemple 1074 ou 1077 pour le GPS. Le message 1033 peut indiquer le modèle."],
      ["Vitesse", "Sur un port série, choisissez le même débit des deux côtés, par exemple 115200 bauds si le flux le permet."],
      ["Position", "Vérifiez que la position déclarée dans la Station et celle du récepteur correspondent au même point de référence de l’antenne avant de diffuser."],
      ["Contrôle", "Dans Liaisons, vérifiez les messages reçus puis transmis. Dans Enregistrements, vérifiez le fichier si l’enregistrement RTCM est activé."]
    ] : [
      ["Receiver output", "Use the manufacturer’s tool to set base mode and select RTCM 3 output. NMEA sentences alone are not enough."],
      ["Messages", "Send the position (1005 or 1006) and MSM observations for the tracked constellations, for example 1074 or 1077 for GPS. Message 1033 can identify the model."],
      ["Speed", "For a serial port, match the rate at both ends, for example 115200 baud if sufficient for the stream."],
      ["Position", "Before broadcasting, check that the position declared in the Station and the receiver coordinates refer to the same antenna reference point."],
      ["Check", "In Links, check the messages received and then those sent. In Recordings, check the file if RTCM recording is enabled."]
    ];
    return '<details data-guide-rtcm' + (ouvert ? ' open' : '') + '><summary>' +
      (fr ? "Autre récepteur en RTCM 3" : "Other RTCM 3 receiver") +
      '</summary><ol>' + etapes.map(function (e) {
        return '<li><strong>' + esc(e[0]) + '</strong> ' + esc(e[1]) + '</li>';
      }).join("") + '</ol></details>';
  }

  function panneauReglage(lg, d) {
    var fr = lg === "fr", c = reglageRx;
    var bouton = function (action, titre, rang) {
      return '<button type="button" data-reglage="' + action + '"' +
        (rang === undefined ? "" : ' data-cible="' + rang + '"') + '>' + esc(titre) + '</button>';
    };
    var titre = fr ? "Régler le récepteur" : "Configure receiver";
    var sauver = fr ? "Enregistrer dans le récepteur" : "Save to receiver";
    var liste = (d.page && d.page.entrees) || [];
    var contenu = "", suite = "", erreur = false;
    function panneau(texte, actions, alerte) {
      return '<section class="p reglage-rx"><p role="' + (alerte ? "alert" : "status") + '">' + texte + '</p>' + actions + '</section>';
    }
    if (!c) {
      return liste.map(function (e, k) {
        var plusieurs = (d.status.pipelines || []).length > 1 || liste.length > 1;
        var nom = plusieurs ? esc(e.nom) + " · " : "";
        if (e.enregistrer) return panneau(nom + (fr ? "Réglage à enregistrer dans le récepteur." : "Settings still need to be saved to the receiver."),
          bouton("enregistrer", sauver, k));
        var texte = e.donnees ? (fr ? "Récepteur trouvé, il reste à le régler" : "Receiver found, ready to configure") :
          (fr ? "Si votre récepteur est branché, vous pouvez le régler." : "If the receiver is connected, you can configure it.");
        return panneau(nom + texte, bouton("commencer", titre, k) + avertir(lg));
      }).join("");
    }
    var rx = cherche(d.status && d.status.pipelines, c.pipeline);
    var lien = lienDebut("systeme-entretien.html?recepteur=" + encodeURIComponent(c.pipeline) + "#mopen",
      fr ? "Dans Entretien, choisissez « Ouvrir la maintenance »" : "In Maintenance, choose “Open maintenance”");
    if (c.etape === "port") {
      var options = [["uart1", "UART1 / COM1"], ["uart2", "UART2 / COM2"]];
      if (/^ublox/.test(c.modele)) options.unshift(["usb", "USB"]);
      if (/^(unicore|um98)/.test(c.modele)) options.push(["usb", "COM3"]);
      if (/mosaic/.test(c.modele)) options.unshift(["usb", "USB1"], ["usb2", "USB2"]);
      var question = fr ? "Quel port du récepteur est branché ?" : "Which receiver port is connected?";
      contenu = esc(question);
      suite = '<select id="reglage-choix" aria-label="' + esc(question) + '"><option value="">' +
        (fr ? "Choisir" : "Choose") + '</option>' + options.map(function (x) {
          return '<option value="' + x[0] + '"' + (c.choix === x[0] ? ' selected' : '') + '>' + x[1] + '</option>';
        }).join("") + '</select>' + bouton("continuer", titre) + lien;
    } else if (c.etape === "identifiants") {
      erreur = c.refus;
      contenu = c.refus ? (fr ? "Utilisateur ou mot de passe refusé. Réessayez." : "Username or password rejected. Try again.") :
        (fr ? "Le mosaic demande ses identifiants. Ils ne seront pas enregistrés." : "The mosaic requires sign-in. These details will not be saved.");
      suite = '<label>' + (fr ? "Utilisateur" : "User") + '<input id="reglage-user" autocomplete="off"></label>' +
        '<label>' + (fr ? "Mot de passe" : "Password") + '<input type="password" id="reglage-mdp" autocomplete="off"></label>' +
        bouton("continuer", c.enregistrer ? sauver : titre) + lien;
    } else if (c.etape === "deja") {
      contenu = fr ? "Le récepteur envoie déjà des mesures. Aucun réglage nécessaire." : "The receiver is already sending observations. No changes needed.";
    } else if (c.etape === "ok") {
      contenu = fr ? "Récepteur réglé" : "Receiver configured";
      var nombre = sats(rx).length || c.satellites;
      if (nombre) contenu += (fr ? " : " : ": ") + nombre + (nombre === 1 ? " satellite" : " satellites");
      if (c.sauvegarde) suite = bouton("retour", fr ? "Revenir aux réglages d'avant" : "Restore previous settings");
    } else if (c.etape === "retabli") {
      contenu = fr ? "Réglages d’avant rétablis et vérifiés." : "Previous settings restored and verified.";
    } else if (c.etape === "non-verifie") {
      erreur = true;
      contenu = fr ? "Récepteur ou réglages non confirmés. Rien n’a été enregistré." :
        "Receiver or settings not verified. Nothing was saved.";
      suite = lien;
    } else if (c.etape === "echec") {
      erreur = true;
      if (c.code === "slow_link") contenu = fr ? "Cette liaison est trop lente. Branchez le récepteur en USB." :
        "This connection is too slow. Connect the receiver via USB.";
      else if (c.code === "fixed_position") contenu = fr ? "Le récepteur a une position fixe. Aucun réglage envoyé." :
        "The receiver has a fixed position. No settings sent.";
      else if (c.code === "unknown_mode") contenu = fr ? "Mode du récepteur non reconnu. Aucun réglage envoyé." :
        "Receiver mode not recognised. No settings sent.";
      else if (c.code === "unknown_model") contenu = fr ? "Modèle non pris en charge pour le réglage automatique. La Station peut lire un flux RTCM 3 déjà configuré." :
        "Model not supported for automatic setup. The Station can read an existing RTCM 3 stream.";
      else if (c.code === "no_measurements") contenu = fr ? "Aucune mesure reçue. Rien n’a été enregistré. Vérifiez l’antenne et sa vue du ciel." :
        "No observations received. Nothing was saved. Check the antenna and its view of the sky.";
      else if (c.code === "no_response" || c.code === "receiver") contenu = fr ? "Aucune réponse. Vérifiez le câble et l’alimentation du récepteur." :
        "No response. Check the receiver cable and power.";
      else contenu = fr ? "Aucune confirmation du récepteur. Vérifiez le branchement." : "No confirmation from the receiver. Check its connection.";
      suite = bouton("reessayer", fr ? "Réessayer" : "Retry") + lien;
      if (c.code === "unknown_model") suite = guideRtcm(lg, c.guide) + suite;
    } else {
      contenu = c.etape === "retour" ? (fr ? "Retour aux réglages d’avant…" : "Restoring previous settings…") :
        (fr ? "Réglage en cours…" : "Configuring receiver…");
    }
    return panneau(contenu, suite, erreur);
  }

  function echecRx(c, code) { c.etape = "echec"; c.code = code || "interrupted"; }
  function reponseRx(c, r, retour) {
    if (!r) { echecRx(c); return; }
    // Le service a retiré la marque. Ni nouvelle tentative ni restauration
    // de la copie d’un appareil dont l’identité n’est plus confirmée.
    if (r.code === "receiver_changed") {
      c.sauvegarde = null;
      c.etape = "non-verifie";
      return;
    }
    if (r.model) c.modele = r.model;
    if (!retour && typeof r.backup === "string" && r.backup) c.sauvegarde = r.backup;
    if (retour) {
      if (r.completed && r.conform) { c.etape = "retabli"; c.sauvegarde = null; c.transition = Date.now() + 2 * INTERVALLE; }
      else echecRx(c, "restore");
    } else if (r.already && !c.enregistrer) c.etape = "deja";
    else if (r.unauthorized || r.code === "login_required_mosaic" || r.code === "login_refused_mosaic") {
      c.etape = "identifiants";
      c.refus = r.code === "login_refused_mosaic";
      if (r.save_only === true) c.enregistrer = true;
    } else if (r.code === "port_required" && r.model) c.etape = "port";
    else if (r.completed === true && r.persist === true && (!r.verification || r.verification.ok === true)) {
      c.etape = "ok";
      c.transition = Date.now() + 2 * INTERVALLE;
      c.satellites = Number.isInteger(r.satellites) && r.satellites > 0 ? r.satellites : null;
    } else echecRx(c, r.code || "not_confirmed");
  }
  function attendreRelance(c) {
    c.etape = "relance";
    c.ajout = false;
    relance = { regler: c.regler, debut: Date.now() };
  }
  async function relancerAvec(c, o, change) {
    // Mesures refusées à l'ajout : l'enregistrement est réglé comme d'habitude, mais arrêté. Il suffit de le reprendre.
    var r = change.op === "receiver_add" && !c.noter ?
      await o.api("/api/vigie/settings/apply", { methode: "POST", corps: { changes: [change,
        { op: "output_enable", pipeline: c.pipeline, index: 0, enabled: false }] } }) :
      await o.api("/api/settings/apply", { methode: "POST", corps: { change: change } });
    if (!r || r.applied !== true) { echecRx(c); return; }
    if (!c.abandon) {
      c.baud = change.baud || c.baud;
      attendreRelance(c);
    }
  }
  async function verifierEntree(c, o) {
    var etat = await Promise.all([o.api("/api/vigie"), o.api("/api/status"), o.api("/api/settings")]);
    var e = serie(etat[0], etat[1], etat[2], c.pipeline, c.index);
    if (reglageRx !== c || c.abandon || o.muet() || !e || e.absente || e.path !== c.path || e.baud !== c.baud) {
      echecRx(c, "changed"); return null;
    }
    return e;
  }
  // Régler un récepteur demande la session, avant toute autre étape. Renoncer laisse l'Accueil comme avant.
  async function sessionRx(c, o, avant) {
    var ok = await Vigie.session();
    if (ok || c.abandon) return ok && !c.abandon;
    if (!avant || avant === "relance") reglageRx = null;
    else c.etape = avant;
    return false;
  }
  async function configurer(c, o, retour, login) {
    var avant = c.etape;
    c.occupe = true;
    c.etape = retour ? "retour" : "envoi";
    c.retour = retour;
    o.rendre();
    var token, reponse, confie = false;
    try {
      if (!(await sessionRx(c, o, avant))) return;
      var cible = await verifierEntree(c, o);
      if (!cible) return;
      if (!retour && c.enregistrer && !(cible.mesures && cible.attente)) { echecRx(c, "changed"); return; }
      if (!retour && !c.enregistrer && cible.mesures) { c.etape = "deja"; return; }
      var r = await o.api("/api/maintenance/open", {
        methode: "POST", corps: { pipeline: c.pipeline, input: c.index, quick: true }
      });
      token = r && r.token;
      if (!token || c.abandon || o.muet() || !memeEntree(c, r.input) ||
          (r.pipeline !== undefined && r.pipeline !== c.pipeline) || (r.input_index !== undefined && r.input_index !== c.index)) {
        echecRx(c, "changed"); return;
      }
      var corps = { input: r.input, confirm: true };
      if (retour) { corps.backup = c.sauvegarde; corps.persist = true; }
      else {
        if (c.enregistrer) corps.save_only = true;
        else if (c.port) corps.port = c.port;
        if (login) corps.login = login;
      }
      // Le service reprend la lecture même si cet onglet disparaît en cours de réglage.
      confie = !retour;
      try {
        reponse = await o.api("/api/setup/receiver/" + (retour ? "restore" : "configure"),
          { methode: "POST", codeMaintenance: token, corps: corps });
      } catch (e) {
        reponse = e.corps && e.code ? Object.assign({}, e.corps, { code: e.code, completed: false }) : null;
      }
      if (c.abandon) return;
      if (!retour && !c.enregistrer && reponse && reponse.code === "baud_found") {
        // Une seule reprise, après confirmation du débit par le récepteur ou
        // par ses mesures (modèle alors inconnu), et relecture de l’entrée de
        // la Station. Aucune commande de vitesse.
        if (c.corrige || !Number.isInteger(reponse.baud) || reponse.baud <= 0 ||
            reponse.baud === c.baud) { echecRx(c); return; }
        cible = await verifierEntree(c, o);
        if (!cible) return;
        if (cible.mesures) { c.etape = "deja"; return; }
        c.corrige = true;
        c.modele = reponse.model || c.modele;
        await relancerAvec(c, o, { op: "input_baud", pipeline: c.pipeline, index: c.index, baud: reponse.baud });
        return;
      }
      reponseRx(c, reponse, retour);
      if (c.transition) c.releve = o.recu();
    } catch (_) { echecRx(c); }
    finally {
      if (token && !confie) {
        try { await o.api("/api/maintenance/close", { methode: "POST", corps: { token: token } }); }
        catch (_) { echecRx(c); }
      }
      c.occupe = false;
      if (!c.abandon) {
        o.rendre();
        if (["ok", "retabli", "deja", "non-verifie"].includes(c.etape)) o.rafraichir();
      }
    }
  }

  async function ajouter(c, o) {
    var avant = c.etape;
    c.etape = "ajout";
    o.rendre();
    try {
      if (c.regler && !(await sessionRx(c, o, avant))) return;
      var etat = await Promise.all([o.api("/api/vigie"), o.api("/api/status")]);
      var vg = etat[0], st = etat[1];
      var x = vg && appareils(vg).find(function (x) { return x.path === c.path; });
      if (o.muet() || c.abandon || !x || !vg.demarrage || !st || !Array.isArray(st.pipelines) || st.pipelines.length ||
          !Array.isArray(vg.pipelines) || vg.pipelines.length || (x.baud && x.baud !== c.baud) ||
          !(c.regler ? aRegler(x) : principal(x))) { echecRx(c, "changed"); return; }
      await relancerAvec(c, o, { op: "receiver_add",
        input: { kind: "serial", device: c.path, baud: c.baud }, rinex: true });
    } catch (_) { echecRx(c); }
    finally { if (!c.abandon) o.rendre(); }
  }

  window.addEventListener("pagehide", function () {
    if (reglageRx) reglageRx.abandon = true;
    reglageRx = null;
    relance = null;
    actionStation = null;
  });
  function ajouterRecepteur(main, d, o) {
    main.querySelectorAll("[data-utiliser]").forEach(function (b) {
      b.addEventListener("click", function () {
        var x = appareils(d.vigie)[Number(b.dataset.utiliser)];
        if (!x || reglageRx || relance || o.muet() || d.vigie.pipelines.length || d.status.pipelines.length) return;
        if (!aRegler(x) && !principal(x)) return;
        var c = reglageRx = { pipeline: "base", index: 0, path: x.path, baud: x.baud || 115200, regler: aRegler(x), ajout: true, noter: enregMesures };
        ajouter(c, o);
      });
    });
    var mesures = main.querySelector("[data-mesures]");
    if (mesures) mesures.addEventListener("change", function () { enregMesures = mesures.checked; });
    var liste = main.querySelector("#reglage-choix");
    if (liste) liste.addEventListener("change", function () {
      if (reglageRx) reglageRx.choix = liste.value;
    });
    main.querySelectorAll("[data-reglage]").forEach(function (b) {
      b.addEventListener("click", function () {
        if (o.muet() || relance || (reglageRx && reglageRx.occupe)) return;
        var action = b.dataset.reglage, c = reglageRx;
        if ((action === "commencer" || action === "enregistrer") && !c) {
          var entree = d.page.entrees[Number(b.dataset.cible)];
          if (!entree || !!entree.enregistrer !== (action === "enregistrer")) return;
          reglageRx = Object.assign({ regler: true }, entree);
          configurer(reglageRx, o, false);
        } else if (action === "reessayer" && c && c.etape === "echec") {
          if (c.ajout) ajouter(c, o);
          else configurer(c, o, c.retour);
        } else if (action === "retour" && c && c.sauvegarde && c.etape === "ok") configurer(c, o, true);
        else if (action === "continuer" && c) {
          if (c.etape === "identifiants") {
            var utilisateur = main.querySelector("#reglage-user"), secret = main.querySelector("#reglage-mdp");
            if (!utilisateur.value.trim() || !secret.value) { (!utilisateur.value.trim() ? utilisateur : secret).focus(); return; }
            var login = { user: utilisateur.value.trim(), password: secret.value };
            utilisateur.value = secret.value = "";
            configurer(c, o, false, login);
          } else if (c.etape === "port") {
            var choix = main.querySelector("#reglage-choix");
            if (!choix.value) { choix.focus(); return; }
            c.choix = null;
            c.port = choix.value; configurer(c, o, false);
          }
        }
      });
    });
  }
  function premierRecepteur(lg, rx, vg) {
    var fr = lg === "fr";
    if (!rx) return choixInitial(lg, vg);
    var progression = suivi(lg, rx);
    if (progression) return esc(progression);
    if (!recoit(rx)) return fr ? "Vérifiez son câble et son alimentation." : "Check its cable and power.";
    var n = sats(rx).length;
    return (fr ? "Récepteur reçu : " : "Receiver connected: ") + n + (n === 1 ? " satellite. " : " satellites. ") +
      lienDebut("etat-ciel.html", fr ? "Voir le ciel" : "View the sky");
  }
  // Enregistrement RINEX du récepteur : null sans enregistrement réglé, sinon arrêté par l'utilisateur ou non.
  function rinexArrete(rx) {
    var l = (rx && rx.outputs || []).filter(function (s) { return s.kind === "rinex"; });
    return l.length ? l.every(function (s) { return s.state === "disabled" || !!s.stopping; }) : null;
  }
  // La phrase sur sa ligne, les liens dessous : sur téléphone, une phrase ne finit pas au milieu des liens.
  function dit(texte) { return '<span class="dit">' + esc(texte) + "</span>"; }
  // Le hub relié calcule la position s'il connaît la demande de moyenne et si son opérateur
  // l'accepte. Rien n'est proposé avant qu'il ait répondu, ni s'il refuse cet accès à la Station
  // (la Station garde ce refus jusqu'à un envoi réussi).
  function positionHub(lg, l, rang, connecte) {
    if (!l || !l.linked || !l.known || [401, 403, 404, 405, 501].indexOf(l.http) >= 0) return "";
    var fr = lg === "fr", etat = l.request && l.request.state, page = "etat-position.html#";
    var voir = lienDebut(page + "demande-r" + rang, fr ? "Voir la demande" : "View the request");
    var cible = page + "moyenne-r" + rang;
    var demander = connecte ? lienDebut(cible, fr ? "Demander une nouvelle moyenne au hub" : "Ask the hub for a new average") :
      lienDebut("connexion.html?retour=" + encodeURIComponent(cible), fr ? "Se connecter pour demander une moyenne au hub" : "Sign in to ask the hub for an average");
    if (etat === "pending") return dit(fr ? "Moyenne demandée au hub. Elle attend l’accord de son opérateur." :
      "Average requested from the hub. It is waiting for the hub operator’s approval.") + voir;
    if (etat === "accepted") {
      var decidee = Date.parse(l.request.decided_at_utc), le = Number.isFinite(decidee) ? date(decidee, lg) : "";
      var finie = le && Date.now() - decidee >= 86400000;
      return dit((fr ? "Moyenne acceptée par l’opérateur du hub" + (le ? " le " + le : "") + ". " :
        "Average accepted by the hub operator" + (le ? " on " + le : "") + ". ") +
        (finie ? (fr ? "Demandez-lui la position calculée." : "Ask them for the computed position.") :
          (fr ? "Demandez-lui la position calculée après 24 h." : "Ask them for the computed position after 24 h."))) +
        voir + (finie ? demander : "");
    }
    return dit((etat === "refused" ? (fr ? "L’opérateur du hub a refusé la dernière demande. " : "The hub operator refused the last request. ") : "") +
      (fr ? "Votre hub peut calculer la position sur 24 h. Son opérateur doit donner son accord, puis vous communiquer le résultat." :
        "Your hub can compute the position over 24 h. Its operator must approve, then give you the result.")) +
      demander + (etat === "refused" ? voir : "");
  }
  function positionDebut(lg, pg, rx) {
    var fr = lg === "fr", jour = pg.jour, texte = "", arrete = rinexArrete(rx);
    var lien = lienDebut("reglages.html#position", fr ? "Je connais déjà la position" : "I already know the position");
    var arret = (fr ? "Enregistrement des mesures arrêté par vous. " : "Measurement recording stopped by you. ") +
      lienDebut("reglages.html#enregistrement", fr ? "Le reprendre" : "Resume it") + " " + lien;
    if (arrete && (!jour || !jour.clos)) return arret;
    if (!jour || (!jour.clos && !jour.actuel)) return lien;
    var langue = fr ? "fr-FR" : "en-GB";
    var a = jour.actuel && jour.actuel.f, c = jour.clos && jour.clos.f;
    // Fichier 01D à 30 s, soit 2880 époques. Un décompte partiel ou
    // incompatible n’est pas assimilé à une journée entière.
    function attendu(f) { return f.expected_epochs === undefined || f.expected_epochs === 2880; }
    function compte(f) {
      return f && attendu(f) && Number.isInteger(f.epochs) && f.epochs >= 0 && f.epochs <= 2880;
    }
    if (compte(c) && c.complete !== false && c.epochs * 100 >= 95 * 2880) {
      return dit(fr ? "Fichier de 24 h prêt. Faites-le calculer par un service de calcul, puis collez ici son rapport." :
        "24-hour file ready. Have it processed by a computation service, then paste its report here.") +
        '<a class="repere-lien" download href="/api/records/file?' + esc(jour.clos.param) + '">' +
        (fr ? "Télécharger le fichier" : "Download the file") + "</a> " +
        '<a class="repere-lien" href="https://rgp.ign.fr/" target="_blank" rel="noopener noreferrer">' +
        (fr ? "Voir si le calcul de l’IGN est ouvert" : "See if the IGN service (France) is open") + '</a> ' +
        lienDebut("reglages.html#position", fr ? "Coller le rapport" : "Paste the report");
    }
    if (arrete) return arret;
    // Le compteur de la période ouverte repart au redémarrage du service.
    // Seul le fichier clos permet de confirmer qu’une journée est complète.
    if (compte(c) && c.epochs * 100 < 95 * 2880) {
      var d = jour.clos.jour;
      var avant = new Date(Date.UTC(+d.slice(0, 4), +d.slice(4, 6) - 1, +d.slice(6)));
      var libelle = avant.toLocaleDateString(langue, { timeZone: "UTC", day: "numeric", month: "long" });
      var dureeClose = (c.epochs / 120).toLocaleString(langue, { maximumFractionDigits: 1 });
      texte = fr ? "La journée du " + libelle + " n’est pas complète (" + dureeClose + " h). " :
        "The " + libelle + " file is incomplete (" + dureeClose + " h). ";
    }
    if (compte(a) && arrete === false) {
      var heures = (Math.floor(a.epochs / 12) / 10).toLocaleString(langue);
      if (a.epochs && a.epochs < 12) heures = fr ? "moins de 0,1" : "less than 0.1";
      texte += fr ? "Enregistrement en cours pour le calcul de la position : " + heures + " h sur 24" :
        "Recording for the position computation: " + heures + " of 24 h";
      if (jour.actuel.ouvert) texte += fr ? " depuis le dernier démarrage du service" : " since the last service restart";
      texte += ". ";
    }
    if (!texte) texte = fr ? "Durée enregistrée indisponible." : "Recorded duration unavailable.";
    return esc(texte) + " " + lien;
  }
  function casterDebut(lg, sortie, rx) {
    var fr = lg === "fr";
    if (sortie) {
      // Ne jamais recopier un libellé complet susceptible de contenir un identifiant.
      var nom = String(sortie.label || "").replace(/^.*@/, "").replace(/^ntrip(?: v[12])? /i, "").split("/");
      var hote = String(sortie.host || nom[0]).replace(/^.*@/, ""), montage = sortie.mountpoint || nom[1];
      return (fr ? "Caster réglé" : "Caster set") + (hote && montage ? " : " + esc(hote) + " / " + esc(montage) : "") + ".";
    }
    return (fr ? "Aucun caster réglé : rien n'est envoyé." : "No caster set: nothing is sent.") +
      (rx ? " " + lienDebut("reglages.html#ajouter", fr ? "Régler un caster" : "Set up a caster") +
        " " + lienDebut("reglages-appairage.html", fr ? "Relier à un hub" : "Link to a hub") : "");
  }
  var masquage = false, refusMasquage = false;
  function pourCommencer(lg, d, rx) {
    var fr = lg === "fr", pg = d.page || {};
    var pos = rx && pg.position && (pg.position.pipelines || []).find(function (x) { return x.id === rx.id; });
    var sortie = diffusions(rx).find(function (x) { return x.kind === "ntrip" || x.kind === "ntrip_caster"; });
    if (rx && pos && pos.declared && sortie) return "";
    var rang = (d.status.pipelines || []).indexOf(rx) + 1;
    var hub = rx && rang <= 4 ? positionHub(lg, pg.moyenne, rang, !!(pg.position && pg.position.precise)) : "";
    function ligne(nom, contenu, fait) {
      return '<div><dt>' + (fait ? ico("check", 18, "var(--ok)") : "") + esc(nom) + '</dt><dd>' + contenu + '</dd></div>';
    }
    var reglage = rx && (pg.entrees || []).find(function (c) { return c.pipeline === rx.id && c.donnees && !c.mesures; });
    var nom = reglage && (nomModele(reglage.modele) || (fr ? "Récepteur à régler" : "Receiver needs configuration"));
    var attente = !!reglage || appareils(d.vigie).some(function (x) { return principal(x) || aRegler(x); });
    var envoiRegle = (d.status.pipelines || []).some(function (p) { return diffusions(p).length > 0; });
    var introduction = fr ? "Dans l'ordre que vous voulez." : "In any order.";
    if (!envoiRegle) introduction += fr ? " Rien n'est envoyé tant qu'aucun caster n'est réglé." :
      " Nothing is sent until a caster is set up.";
    return '<section class="p demarrage"><h2>' + (fr ? "Pour commencer" : "Getting started") + '</h2><p>' + introduction + '</p><dl>' +
      ligne(fr ? "Récepteur" : "Receiver", nom && !suivi(lg, rx) ? esc(nom) : premierRecepteur(lg, rx, d.vigie), !!rx && recoit(rx) && !reglage) +
      ligne("Position", !rx ? (attente ? (fr ? "En attente du récepteur." : "Waiting for the receiver.") :
        (fr ? "Branchez d'abord un récepteur." : "Plug in a receiver first.")) :
        pos && pos.declared ? (fr ? "Position réglée." : "Position set.") : hub ? "<p>" + hub + "</p><p>" + positionDebut(lg, pg, rx) + "</p>" : positionDebut(lg, pg, rx), pos && pos.declared) +
      ligne("Caster", casterDebut(lg, sortie, rx), sortie) + '</dl><footer>' +
      lienDebut("systeme-sauvegardes.html#choisirFichier", fr ? "J'ai déjà un fichier de réglages" : "I already have a settings file") +
      '<button type="button" data-masquer-debut' + (masquage ? " disabled" : "") + '>' + (fr ? "Masquer" : "Hide") + '</button></footer>' +
      (refusMasquage ? '<p role="alert">' + (fr ? "La liste n’a pas pu être masquée." : "The list could not be hidden.") + '</p>' : "") + '</section>';
  }

  // Contrôle de position (constats « pilier.… » de la Station) : l'écart, depuis quand et quoi vérifier. Orange pour un
  // écart, rouge pour un saut ; la diffusion continue dans les deux cas.
  function ecartDe(al, id) {
    return al.filter(function (x) { return /^pilier\./.test(String(x["class"] || "")) && (x.chains || []).indexOf(id) >= 0; })[0] || null;
  }
  function estSaut(x) { return !!x && x["class"] === "pilier.saut"; }
  function texteEcart(lg, d, x) {
    var t = T[lg], id = (x.chains || [])[0], saut = estSaut(x), nom = (cherche((d.vigie || {}).pipelines, id) || {}).label || id;
    var c = cherche(((d.page || {}).pilier || {}).chains, id) || {}, m = saut ? c.jump_enu_m : c.median_enu_m;
    var vu = saut && nb(c.jump_at_ms) !== null ? c.jump_at_ms : Date.parse(x.since_utc || ""), mm = function (v) { return Math.round(v * 1000); };
    var e = Array.isArray(m) ? t.ecartMes(mm(Math.hypot(m[0], m[1])), mm(Math.abs(m[2]))) : null;
    return e ? (saut ? t.sautTexte : t.ecartTexte)(nom, e, isFinite(vu) ? quand(vu, lg) : "") : nom + (lg === "fr" ? " : " : ": ") + x.title + ".";
  }

  // Le bilan n'effectue aucune lecture supplémentaire. Un seul échantillon par rafraîchissement,
  // même si la coquille dessine les deux langues ou si l'utilisateur change de vue.
  var bilanSite = null;
  function bilanInstallation(d, o, chs) {
    var b = bilanSite, st = d.status || {}, now = st.now_ms;
    if (!b || b.fini || (b.recu === o.recu() && b.muet === o.muet())) { return; }
    b.recu = o.recu(); b.muet = o.muet();
    var age = performance.now() - b.debut, rtcm = (d.page || {}).rtcm || {};
    var vivant = !b.muet && chs.length > 0 && Number.isSafeInteger(now) && now > 0;
    var actuel = vivant && b.avant && st.uptime_s >= b.avant.uptime_s && now > b.avant.now_ms &&
      now - b.avant.now_ms <= 3 * INTERVALLE;
    b.noms = chs.map(function (p) { return p.id; });
    var lignes = chs.map(function (p, i) {
      var precedente = actuel && cherche(b.avant.pipelines, p.id);
      var entree = entreeActive(p);
      var observation = !!(precedente && !p.suspended && (p.derived || (entree && entree.state === "receiving")) &&
        Object.keys(p.types || {}).some(function (k) {
          var x = p.types[k], y = (precedente.types || {})[k];
          return /^(100[1-49]|101[0-2]|10[789][1-7]|11[0-3][1-7])$/.test(k) &&
            x && x.count > (y ? y.count : 0) && x.last_ms > b.avant.now_ms && x.last_ms <= now;
        }));
      var preuves = [{ type: "gnss", ok: observation }];
      if ((p.outputs || []).some(function (x) { return x.state !== "disabled" && ["ntrip_caster", "tcp_server", "serial"].includes(x.kind); })) {
        var positionEntree = ["1005", "1006"].some(function (type) {
          var msg = (p.types || {})[type];
          return msg && msg.count > 0 && msg.last_ms <= now && now - msg.last_ms <= Math.min(120000, age);
        });
        preuves.push({ type: "position_entree", ok: observation && positionEntree });
      }
      (p.outputs || []).forEach(function (x, j) {
        if (x.state === "disabled") { return; }
        var fichier = x.kind === "file" || x.kind === "rinex";
        if (!fichier && DIFFUSION[x.kind] !== 1) { return; }
        var a = precedente && (precedente.outputs || [])[j];
        var avance = a && octetsDepuis([a], [x]) > 0;
        var mesure = rtcm.known && (rtcm.corrections || []).find(function (r) { return r.chain === p.id && r.index === j; });
        var frais = actuel && mesure && Number.isFinite(mesure.correction_age_ms) &&
          mesure.correction_age_ms >= 0 && mesure.correction_age_ms < now - b.avant.now_ms;
        var client = x.kind !== "ntrip_caster" && x.kind !== "tcp_server" || x.clients > 0;
        // La progression d'un fichier RINEX prouve une écriture, pas la validité d'une journée.
        var ok = !!(observation && ACTIVES[x.state] && avance && client && (x.kind === "rinex" || frais));
        preuves.push({ type: x.kind, sortie: j + 1, ok: ok });
        if (x.kind === "ntrip") {
          var sortie = rtcm.known && (rtcm.outputs || []).find(function (r) { return r.chain === p.id && r.index === j; });
          var pos = sortie && sortie.base_position;
          preuves.push({ type: "position", sortie: j + 1, ok: !!(ok && pos && pos.sent === true &&
            (pos.type === 1005 || pos.type === 1006) && Number.isFinite(pos.age_ms) && pos.age_ms >= 0 &&
            pos.age_ms <= Math.min(120000, age)) });
        }
      });
      // Une réponse HTTP ou un cache relu après une coupure ne constitue pas une nouvelle réception.
      var hubs = (st.hubs || []).filter(function (h) { return h.pipeline === p.id; });
      if (!hubs.length) { preuves.push({ type: "hub", ok: false }); }
      hubs.forEach(function (h, j) {
        var res = h.resources && h.resources.status, rep = res && res.body || {};
        var vue = Date.parse(rep.observed_at_utc), trame = Date.parse((rep.stream || {}).last_frame_at_utc);
        var limite = Math.min(30, res && res.stale_after_s || rep.stale_after_s || 30) * 1000;
        var lien = JSON.stringify([p.id, h.url, j]), mem = b.hubs.get(lien) || { seuil: 0 };
        var valide = rep.stream && rep.source && rep.source.connected === true && rep.stream.epochs > 0 &&
          trame <= vue && vue - trame < limite;
        if (vivant && valide && trame <= now && (!mem.date || trame > mem.date)) { mem.date = trame; }
        var confirme = !!(vivant && res && h.state === "ok" && valide && vue <= now && now - trame < limite &&
          Number.isFinite(res.fetched_ms) && res.fetched_ms <= now && now - res.fetched_ms < limite && trame > mem.seuil);
        if (!confirme && mem.date) { mem.seuil = Math.max(mem.seuil, mem.date); }
        b.hubs.set(lien, mem);
        preuves.push({ type: "hub", liaison: j + 1, ok: confirme,
          age_s: vivant && mem.date && now >= mem.date ? Math.floor((now - mem.date) / 1000) : null });
      });
      preuves.forEach(function (x) {
        var cle = JSON.stringify([p.id, x.type, x.sortie, x.liaison]);
        var n = (b.constats.get(cle) || 0) + (x.ok ? 1 : 0);
        b.constats.set(cle, n);
        x.releves_positifs = n;
      });
      return { chaine: i + 1, preuves: preuves };
    });
    b.avant = vivant && age < 120000 ? st : null;
    b.releves++;
    b.rapport = { date_utc: new Date().toISOString(), duree_s: Math.floor(age / 1000), releves: b.releves, chaines: lignes };
    b.fini = age >= 120000;
  }

  function panneauInstallation(lg, d, o, chs) {
    var fr = lg === "fr", b = bilanSite;
    var noms = fr ? { gnss: "Observations GNSS", position_entree: "Position 1005/1006 en entrée", ntrip_caster: "Caster local", tcp_server: "TCP local",
      serial: "Série", file: "Fichier RTCM", rinex: "Fichier RINEX", ntrip: "Émission NTRIP", position: "Position 1005/1006", hub: "Hub" } :
      { gnss: "GNSS observations", position_entree: "Input 1005/1006 position", ntrip_caster: "Local caster", tcp_server: "Local TCP",
        serial: "Serial", file: "RTCM file", rinex: "RINEX file", ntrip: "NTRIP transmission", position: "1005/1006 position", hub: "Hub" };
    bilanInstallation(d, o, chs);
    var html = '<section class="p" data-installation style="margin-top:16px;overflow-wrap:anywhere"><h2>' +
      (fr ? "Bilan avant de quitter le site" : "Before leaving the site") + "</h2><p>" +
      (fr ? "Pendant deux minutes, laissez cette page ouverte. Le dernier relevé distingue les écritures locales des observations confirmées par le hub. Un fichier sans nouvelle écriture reste non vérifié." :
        "Keep this page open for two minutes. The latest sample separates local writes from observations confirmed by the hub. Files with no new writes remain unverified.") + "</p>";
    if (!b || b.fini) {
      html += btn(fr ? "Lancer le bilan" : "Start check", "", "ghost", null, " data-bilan-debut") + " ";
    }
    if (b) {
      html += btn(fr ? "Exporter le relevé JSON" : "Export JSON report", "", "ghost", null, " data-bilan-export") +
        '<p role="status">' + (b.fini ? (fr ? "Terminé" : "Completed") : (fr ? "En cours" : "In progress")) +
        " · " + b.rapport.duree_s + " s · " + (fr ? "dernier relevé : " : "latest sample: ") + esc(quand(Date.parse(b.rapport.date_utc), lg)) + "</p><p>" +
        (fr ? "Les fractions indiquent les relevés positifs sur le total, premier relevé de référence compris." :
          "Fractions count positive samples out of all readings, including the initial baseline.") + "</p>";
      b.rapport.chaines.forEach(function (p) {
        html += "<h3>" + (fr ? "Chaîne " : "Pipeline ") + p.chaine + " · " + esc(b.noms[p.chaine - 1] || "") + "</h3><ul>";
        p.preuves.forEach(function (x) {
          var statut = !x.ok ? (fr ? "non vérifié" : "unverified") : x.type === "hub" ?
            (fr ? "confirmé à distance" : "confirmed remotely") : (fr ? "observé localement" : "observed locally");
          // Le numéro est celui de la sortie dans les réglages ; une liaison au hub n'est numérotée
          // que s'il y en a plusieurs.
          var numero = x.sortie ? " (" + (fr ? "sortie " : "output ") + x.sortie + ")" :
            x.liaison && p.preuves.filter(function (y) { return y.type === "hub"; }).length > 1 ?
              " (" + (fr ? "liaison " : "link ") + x.liaison + ")" : "";
          html += "<li>" + noms[x.type] + numero +
            " · <strong>" + statut + "</strong>" + (Number.isFinite(x.age_s) ? " · " + x.age_s + " s" : "") +
            " · " + x.releves_positifs + "/" + b.rapport.releves + "</li>";
        });
        html += "</ul>";
      });
    }
    return html + "</section>";
  }

  function brancherInstallation(main, o) {
    var debut = main.querySelector("[data-bilan-debut]"), exporter = main.querySelector("[data-bilan-export]");
    if (debut) debut.addEventListener("click", function () {
      bilanSite = { debut: performance.now(), hubs: new Map(), constats: new Map(), releves: 0 };
      o.rendre();
    });
    if (exporter) exporter.addEventListener("click", function () {
      // Liste fermée de nombres, états et libellés techniques. Aucun nom, chemin, URL, jeton ou corps du Hub.
      var blob = new Blob([JSON.stringify(bilanSite.rapport, null, 2)], { type: "application/json" });
      var a = document.createElement("a");
      a.href = URL.createObjectURL(blob); a.download = "station-installation.json"; a.click();
      setTimeout(function () { URL.revokeObjectURL(a.href); }, 1000);
    });
  }

  var DEPANNAGE = {
    fr: {
      titre: "Dépannage", recepteur: "Récepteur", recue: "Données reçues", sansDonnees: "Aucune donnée reçue",
      suspendu: "Suspendu", inconnu: "État inconnu", age: "Dernière observation RTCM écrite par la Station",
      aucune: "Aucune depuis le démarrage", ageInconnu: "Âge inconnu", pasDeSortie: "Aucune sortie de diffusion configurée",
      sortie: "Sortie", lien: "Détails des liaisons",
      etats: { connected: "Connecté", listening: "En écoute", writing: "Écriture en cours", connecting: "Connexion",
        waiting_data: "En attente de données", retry: "Nouvel essai prévu", disabled: "Désactivée", error: "En erreur",
        auth_refused: "Authentification refusée", conflict: "Montage occupé", not_found: "Montage inconnu" }
    },
    en: {
      titre: "Troubleshooting", recepteur: "Receiver", recue: "Data received", sansDonnees: "No data received",
      suspendu: "Paused", inconnu: "Unknown status", age: "Last RTCM observation written by the Station",
      aucune: "None since startup", ageInconnu: "Unknown age", pasDeSortie: "No broadcast output configured",
      sortie: "Output", lien: "Link details",
      etats: { connected: "Connected", listening: "Listening", writing: "Writing", connecting: "Connecting",
        waiting_data: "Waiting for data", retry: "Retry scheduled", disabled: "Disabled", error: "Error",
        auth_refused: "Authentication refused", conflict: "Mountpoint occupied", not_found: "Unknown mountpoint" }
    }
  };

  function depannageMobile(lg, chs, info, rtcm) {
    var p = chs[choix], t = DEPANNAGE[lg], e = entreeActive(p);
    var reception = p.suspended || (e && ["maintenance", "disabled"].includes(e.state)) ? t.suspendu :
      recoit(p) ? t.recue : e && e.state ? t.sansDonnees : t.inconnu;
    var ages = new Map();
    if (rtcm && rtcm.known === true && Array.isArray(rtcm.corrections)) {
      rtcm.corrections.forEach(function (x) { if (x && x.chain === p.id) { ages.set(x.index, x.correction_age_ms); } });
    }
    var sorties = [];
    (Array.isArray(p.outputs) ? p.outputs : []).forEach(function (o, k) {
      // L'indice est celui de l'API, y compris si un enregistrement précède cette sortie.
      if (!o || !Object.hasOwn(DIFFUSION, o.kind)) { return; }
      var age = ages.get(k), ms = nb(age), temps = t.ageInconnu;
      if (age === null) { temps = t.aucune; }
      else if (ms !== null && ms >= 0) { temps = ms < 60000 ? nombre(ms / 1000, lg, 1) + " s" : duree(ms / 1000, lg); }
      var retard = Object.hasOwn(ACTIVES, o.state) && o.freshness && o.freshness.late === true;
      var etat = retard ? T[lg].enRetard : (Object.hasOwn(t.etats, o.state) ? t.etats[o.state] : t.inconnu);
      sorties.push("<li><strong>" + esc(o.label || o.mountpoint || t.sortie + " " + (k + 1)) + "</strong><span>" +
        esc(etat) + "</span><small>" + esc(temps) + "</small></li>");
    });
    function nom(x) { return info(x).label || x.id; }
    var choisir = chs.length > 1 ? '<label for="depannage-rx">' + t.recepteur + '</label><select id="depannage-rx">' +
      chs.map(function (x, k) { return '<option value="' + k + '"' + (k === choix ? " selected" : "") + ">" + esc(nom(x)) + "</option>"; }).join("") + "</select>" :
      "<strong>" + esc(nom(p)) + "</strong>";
    return '<section class="p depannage-accueil" aria-labelledby="titre-depannage"><h2 id="titre-depannage">' + t.titre + "</h2>" +
      '<div class="depannage-reception">' + choisir + "<span>" + esc(reception) + "</span></div>" +
      (sorties.length ? "<p>" + t.age + "</p><ul>" + sorties.join("") + "</ul>" : "<p>" + t.pasDeSortie + "</p>") +
      lienDebut("etat-liaisons.html", t.lien) + "</section>";
  }

  function contenu(lg, d, o) {
    var t = T[lg], st = d.status || {}, pg = d.page || {}, vg = d.vigie || {}, al = o.alertes(d).map(function (x) {
      return /^pilier\./.test(String(x["class"] || "")) ? Object.assign({}, x, { cause: texteEcart(lg, d, x), actions: [T[lg].ecartFaire] }) : x;
    });
    var ids = o.chaines(d);
    var chs = (Array.isArray(st.pipelines) ? st.pipelines : []).slice(0, 64);
    if (!o.muet()) { majDebit(chs, st, o.recu()); }
    nbChaines = chs.length;
    choix = selection();
    var info = function (p) { return ids.filter(function (x) { return x.id === p.id; })[0] || {}; };
    // En quarantaine, les sorties sont arrêtées par la Station : elles ne se rallument pas d'ici.
    muettes = chs.map(function (p) { return p.id; }).filter(function (id) { return enQuarantaine(d, id); });
    var coupees = muettes.length ? [] : sortiesCoupees(st);
    var etats = chs.map(function (p) { return coupees.length || maintenance(p) ? "mut" : etatChaine(p, al); });
    var nDiff = etats.filter(function (e) { return e === "ok" || e === "warn"; }).length;
    var sansDiffusion = chs.every(function (p) { return !diffusions(p).length; });
    var conseil = ConseillerStation.resume(d, lg, o.muet());
    var nouvelle = !chs.length && Array.isArray(st.pipelines) && Array.isArray(vg.pipelines) && !vg.pipelines.length;
    var vigilance = (st.hub_notices || []).some(function (x) { return x.level === "critical" || x.level === "warning"; });
    var etat = !chs.length || !nDiff ? "panne" : (vigilance || conseil || al.length || etats.indexOf("warn") >= 0 || etats.indexOf("err") >= 0 ? "alerte" : "normal");
    var pts = pg.j24 && Array.isArray(pg.j24.points) ? pg.j24.points.filter(function (x) { return chs.some(function (p) { return p.id === x.chain; }); }) : [];
    var rel = o.recu() || new Date();

    var demarrage = vg.demarrage && typeof vg.demarrage.masque === "boolean" &&
      Array.isArray(st.pipelines) && Array.isArray(vg.pipelines);
    var premier = premierRecepteurDe({ pipelines: chs }, vg);
    if (reglageRx && reglageRx.transition && reglageRx.releve !== o.recu() &&
        recoit(cherche(chs, reglageRx.pipeline))) reglageRx.transition = 0;
    // Le service peut avoir redémarré entre les relevés « écoute » et « ajouté ».
    if (!o.muet()) {
      ecoute = nouvelle && appareils(vg).some(function (x) { return x.state === "probing"; });
      perteEcoute = 0;
    } else if (ecoute && !relance) {
      if (!perteEcoute) perteEcoute = Date.now();
      if (Date.now() - perteEcoute < 30000) return '<section class="p reponse reponse-neutre" data-relance><h1 class="h1">' +
        (lg === "fr" ? "La Station redémarre…" : "The Station is restarting…") + "</h1></section>";
    }
    // Une coupure attendue pendant la relance ne doit pas simuler une panne.
    if (!relance && !reglageRx && nouvelle && appareils(vg).some(function (x) { return x.state === "added"; })) {
      relance = { debut: Date.now() };
    }
    if (relance && Date.now() - relance.debut >= 120000) {
      if (reglageRx && reglageRx.etape === "relance") echecRx(reglageRx);
      relance = null;
    }
    var reprise = relance && reglageRx && reglageRx.regler;
    if (relance && (o.muet() || !premier || !info(premier).id ||
        (reprise && (!pg.cible || pg.cible.absente || pg.cible.path !== reglageRx.path || pg.cible.baud !== reglageRx.baud)))) {
      return '<section class="p reponse reponse-neutre" data-relance><h1 class="h1">' +
        esc(relance.regler ? (lg === "fr" ? "Réglage en cours…" : "Configuring receiver…") :
          VigieVue.detection(lg, { state: "added" })) + "</h1></section>";
    }
    var reglables = pg.entrees || [];
    if (reglageRx && !reglageRx.enregistrer && ["deja", "echec"].includes(reglageRx.etape) &&
        reglables.some(function (c) { return c.enregistrer && c.pipeline === reglageRx.pipeline && c.index === reglageRx.index; })) reglageRx = null;
    var donneesRx = premier && reglables.some(function (c) { return c.pipeline === premier.id && c.donnees && !c.mesures; });
    var choixRx = appareils(vg).filter(function (x) { return principal(x) || aRegler(x); });
    if (actionStation === "relance" && o.relance && !o.relance()) actionStation = null;
    if (o.muet() && o.relance && o.relance()) return '<section class="p reponse reponse-neutre"><h1 class="h1">' +
      (lg === "fr" ? "La Station redémarre…" : "The Station is restarting…") + "</h1></section>";
    var neutre = coupees.length > 0 || (demarrage && sansDiffusion) || (chs.length === 1 && (donneesRx || suivi(lg, premier)));
    var html = o.muet() ? heroMuet(lg, rel) :
      coupees.length ? envoiCoupe(lg, coupees) :
      neutre ? sansDiffuser(lg, premier, premier && info(premier), choixRx, donneesRx) :
      nouvelle ? VigieVue.sansRecepteur(lg, lg === "fr" ? "Accueil" : "Overview") :
      hero(lg, d, etat, chs, etats, nDiff, sansDiffusion, al, pts);
    if (!o.muet()) html += messageAction(lg);
    if (!o.muet() || (reglageRx && reglageRx.etape === "echec")) html += panneauReglage(lg, d);
    if (demarrage && !vg.demarrage.masque && !o.muet()) html += pourCommencer(lg, d, premier);
    if (nouvelle) {
      if (!o.muet() && (!demarrage || vg.demarrage.masque) && appareils(vg).length) {
        html += '<section class="p demarrage">' + choixInitial(lg, vg) + "</section>";
      } else if (!o.muet() && demarrage && vg.demarrage.masque) html += lienDebut("reglages-station.html#ajout-recepteur", t.ajouter);
      return inks(svgvars(o.muet() ? staleFin(html) : html));
    }
    if (!o.muet() && chs[choix]) { html += depannageMobile(lg, chs, info, pg.rtcm); }
    if (premier && !o.muet()) html += proposer(lg, vg, pg.remplacements || []);
    var avis = o.muet() ? [] : st.hub_notices || [];
    // Le bandeau et le panneau se partagent les avis du hub. Ne pas recompter
    // leurs diagnostics, ni masquer une alerte indépendante sur une autre chaîne.
    if (avis.length) al = al.filter(function (a) {
      if (a.hubNotice) return false;
      if (["hub.quarantine","position.hub_offset","position.hub_corrected","maj.importante"].indexOf(a.class) < 0) return true;
      return !avis.some(function (x) {
        if (a.class === "maj.importante") return x.kind === "update";
        return ["quarantine","moved","corrected","unknown","ppp","watch"].indexOf(x.kind) >= 0 &&
          (!a.chains || !a.chains.length || a.chains.indexOf(x.chain) >= 0);
      });
    });
    var haut = o.muet() ? "" : AvisStation.bandeau(lg, d);
    if (avis.length) haut = haut.replace('class="avis ', 'id="avis-hub" tabindex="-1" class="avis ');
    html = haut + conseil + html + "\n" + recepteurs(lg, chs, etats, info, vg, pts, neutre, al);
    var liens = Vigie.sortiesRtcm(d).filter(function (s) { return s.lien; }).map(function (s) {
      return '<a class="lien-rtcm" href="' + s.lien + '">' + (lg === "fr" ? "Messages RTCM" : "RTCM messages") +
        " · " + esc(s.titre) + "</a>";
    });
    if (liens.length) { html += '<div class="sorties-rtcm">' + liens.join("") + "</div>"; }
    var p = chs[choix], ss = sats(p);
    html += '\n<div class="g">' + ciel(lg, ss) + signal(lg, ss) + position(lg, p, pg) + "</div>";
    html += '\n<div class="g">' + courbes(lg, p, pts, pg.j24) + liaisons(lg, d, p, ss) + "</div>";
    html += '\n<div class="g">' + alertesPanneau(lg, al, pg.journal, etat === "panne" && !neutre && !o.muet(), o.alertesConnues(d), conseil, avis.length > 1 ? AvisStation.autres(lg, d) : "", avis.length) + logiciel(lg, st, vg, pg.update, chs, info) + "</div>";
    html += "\n<!-- vigie:ajouts -->\n" + panneauInstallation(lg, d, o, chs);
    if (o.muet()) { html = staleFin(html); }
    return inks(svgvars(html));
  }

  function diffusionPartielle(lg, d, chs, etats, nDiff) {
    var fr = lg === "fr", arrets = chs.filter(function (_, i) { return etats[i] === "err"; });
    if (arrets.length !== 1) return T[lg].subPartiel(nDiff, chs.length);
    var p = arrets[0], e = entreeActive(p);
    var i = ((d.vigie || {}).pipelines || []).find(function (x) { return x.id === p.id; }) || {};
    var nom = i.label || p.id;
    if (i.mountpoint && i.mountpoint !== nom) nom += " (" + i.mountpoint + ")";
    // Une sortie coupée, une suspension ou une maintenance ne prouvent pas une panne du récepteur.
    if (!e || p.derived || i.derived || p.suspended || e.state === "maintenance" || e.state === "disabled") {
      return nom + (fr ? " ne diffuse pas." : " is not broadcasting.");
    }
    if (((d.page || {}).entrees || []).some(function (c) { return c.pipeline === p.id && c.donnees && !c.mesures; })) {
      return nom + (fr ? " n’envoie pas de mesures : il reste à le régler." : " is not sending observations. Configure the receiver.");
    }
    if (recoit(p)) return nom + (fr ? " reçoit des données mais ne diffuse plus : vérifiez ses sorties." :
      " is receiving data but is not broadcasting — check its outputs.");
    var maintenant = nb(d.status.now_ms) || Date.now();
    var ms = nb(e.last_frame_ms);
    var depuis = "";
    if (ms > 0 && ms <= maintenant) {
      var dateArret = new Date(ms), jour = new Date(maintenant);
      var heure = fr ? dateArret.getHours() + " h " + deux(dateArret.getMinutes()) : heureMinute(dateArret);
      if (dateArret.toDateString() !== jour.toDateString()) {
        heure = (fr ? "le " : "") + date(ms, lg) + (fr ? " à " : " at ") + heure;
      }
      depuis = (fr ? " depuis " : " since ") + heure;
    }
    var usb = /usb|ttyACM/i.test(e.device || e.label || "");
    if (fr) return nom + " ne donne plus rien" + depuis + " : vérifiez " + (usb ? "son câble USB." : "sa connexion.");
    return nom + " has sent no data" + depuis + " — check its " + (usb ? "USB cable." : "connection.");
  }

  // Chaînes en quarantaine : le fichier refusé donne une autre position (/api/status, « rescue »). Rien à faire sur les sorties.
  function enQuarantaine(d, id) {
    var c = ((d.status || {}).rescue || {}).config;
    return !!c && Array.isArray(c.quarantine) && c.quarantine.some(function (x) { return x.pipeline === id; });
  }
  function texteQuarantaine(lg, d, l) {
    var noms = l.map(function (p) { return (cherche((d.vigie || {}).pipelines, p.id) || {}).label || p.id; }).join(", "), un = l.length === 1;
    return lg === "fr" ? noms + (un ? " est" : " sont") + " en quarantaine : la position de l’antenne est à confirmer, en haut de cette page." :
      noms + (un ? " is" : " are") + " in quarantine: the antenna position needs confirming, at the top of this page.";
  }

  function positionARegler(lg, d, chs, etats) {
    var position = d.page && d.page.position;
    if (!position || !Array.isArray(position.pipelines)) return null;
    var rang = 0;
    for (var k = 0; k < chs.length; k++) {
      var p = chs[k], i = cherche((d.vigie || {}).pipelines, p.id);
      if (p.derived || (i && i.derived)) continue;
      rang++;
      if (etats[k] !== "ok" && etats[k] !== "warn") continue;
      var pos = cherche(position.pipelines, p.id);
      if (!pos || pos.declared !== false) continue;
      var approx = ["1005", "1006"].some(function (type) { return p.types && p.types[type] && p.types[type].count > 0; });
      var texte = lg === "fr" ?
        (approx ? "Position approximative : les rovers peuvent être décalés de plusieurs mètres." :
          "Les corrections partent, mais la position de la base manque : les rovers ne peuvent pas s’en servir.") :
        (approx ? "Approximate position: rovers may be off by several metres." :
          "Corrections are being sent, but the base position is missing. Rovers cannot use them.");
      return { texte: (chs.length > 1 ? (i && i.label || p.id) + " · " : "") + texte,
        lien: lienDebut((rang === 1 ? "reglages" : "reglages-r" + rang) + ".html#position",
          lg === "fr" ? "Réglez la position" : "Set the position") };
    }
    return null;
  }

  function hero(lg, d, etat, chs, etats, nDiff, sans, al, pts) {
    var avertirPosition = positionARegler(lg, d, chs, etats);
    if (avertirPosition) etat = "alerte";
    var t = T[lg], st = d.status || {};
    var ecarts = chs.filter(function (p, k) { return etats[k] === "ok" || etats[k] === "warn"; }).map(function (p) { return ecartDe(al, p.id); }).filter(Boolean);
    var saut = etat !== "panne" && ecarts.some(estSaut);
    var col = saut ? "var(--err)" : { normal: "var(--ok)", alerte: "var(--warn)", panne: "var(--err)" }[etat];
    var kind = saut ? "err" : { normal: "ok", alerte: "warn", panne: "err" }[etat];
    var mot = saut ? t.aVerifier : { normal: t.enService, alerte: t.aSurveiller, panne: t.arretee }[etat];
    var n = chs.length;
    var h1, sub;
    if (nDiff > 0 && nDiff < n) {
      h1 = etat === "alerte" ? t.h1warn(Math.max(al.length, 1)) : t.h1ok;
      sub = diffusionPartielle(lg, d, chs, etats, nDiff);
    } else if (etat === "normal") { h1 = t.h1ok; sub = t.subOk(n, duree(nb(st.uptime_s) || 0, lg)); }
    else if (etat === "alerte") {
      var titres = al.map(function (x) { return String(x.title || "") + "."; }).join(" ");
      h1 = t.h1warn(Math.max(al.length, 1)); sub = t.subWarn(n, titres);
    } else { h1 = t.h1err; sub = t.subErr(n, sans); }
    var q = (st.hub_notices || []).find(function (x) { return x.kind === "quarantine"; });
    if (q) { sub = q.level === "unknown" ? (lg === "fr" ? "Diffusion par le hub inconnue." : "Hub service unknown.") :
      (lg === "fr" ? "Le hub ne sert plus cette base." : "The hub no longer serves this base."); }
    if (ecarts.length && etat !== "panne") {
      if (saut) { h1 = t.h1saut; }
      sub = ecarts.sort(function (x, y) { return estSaut(y) - estSaut(x); }).map(function (x) { return texteEcart(lg, d, x); }).join(" ") + " " + t.ecartFaire +
        (nDiff < n ? " " + diffusionPartielle(lg, d, chs, etats, nDiff) : "");
    }
    var quar = chs.filter(function (p) { return enQuarantaine(d, p.id); });
    var autres = chs.filter(function (p, k) { return etats[k] === "err" && quar.indexOf(p) < 0; }).length;
    if (quar.length) { sub = texteQuarantaine(lg, d, quar) + (ecarts.length && nDiff ? " " + sub : autres && nDiff ? " " + t.subPartiel(nDiff, n) : ""); }
    var actions = "";
    if (avertirPosition) {
      h1 = lg === "fr" ? "Position à régler" : "Set the base position";
      sub = avertirPosition.texte + (q || nDiff < n ? " " + sub : "");
      actions = avertirPosition.lien;
    }
    if (etat === "panne" && quar.length && !autres) {
      actions = "";
    } else if (etat === "panne") {
      actions = '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:6px">' + btn(t.relancer, "retry", "solid", "var(--err)", " data-relancer") +
        btn(t.diagReseau, "flux", "ghost", null, ' data-aller="diagnostics-reseau.html"') + "</div>";
    } else if (etat === "alerte") {
      var urgents = (st.hub_notices || []).filter(function (x) { return x.level === "warning" || x.level === "critical"; });
      if (urgents.length) {
        actions += '<a class="repere-lien" href="#avis-hub">' + esc(t.voirAlertes(urgents.length)) + "</a>";
      }
      if (al.length) {
        actions += '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:6px">' + btn(t.voirAlertes(al.length), "arrow", "solid", saut ? "var(--err)" : "var(--warn)", ' data-aller="diagnostics.html"') + "</div>";
      }
    }
    var panne = etat === "panne";
    var dispo = dispo24(pts);
    var sorties = chs.reduce(function (l, p) { return l.concat(diffusions(p)); }, []);
    var locaux = clientsLocaux(sorties), externe = sorties.some(function (s) { return s.kind === "ntrip"; });
    var detail = !sorties.some(serveurLocal) ? (externe ? t.externe : t.sansServeur) :
      locaux === null ? t.nonDispo + (externe ? ". " + t.externe : "") : externe ? t.externe :
      chs.map(function (p) { return clientsLocaux(diffusions(p)); }).filter(function (v) { return v !== null; }).join(" + ");
    var bps = debit.premier || muettes.length ? sommeDernier(chs, pts) : debit.bps;
    var kpis = kpi(t.kRx, String(nDiff), t.sur(n), panne ? "var(--err)" : "var(--ink)", t.auMax(nb((d.vigie || {}).max_receivers) || n)) + "\n" +
      kpi(t.kClients, locaux === null ? "—" : String(locaux), locaux === null ? "" : t.enCeMoment, "var(--ink)", detail) + "\n" +
      kpi(t.kDebit, kbps(bps, lg), "kb/s", bps === 0 ? "var(--err)" : "var(--ink)", t.lesRx(n)) + "\n" +
      kpi(t.kDispo, dispo.pct === null ? "—" : nombre(dispo.pct, lg, 2), "%", "var(--ink)", t.mesurees(dispo.h));
    var b = bande(lg, pts);
    return '<section class="p reponse reponse-' + kind + '" style="border-color:' + a(col, 40) + ';background:linear-gradient(0deg,var(--p),var(--p))">\n' +
      '<div class="g" style="align-items:center">\n' +
      '<div class="c7" style="display:flex;flex-direction:column;gap:14px;min-width:0">\n' +
      '<div style="display:flex;align-items:center;gap:10px">' + chipc(kind, mot) +
      '<span style="display:inline-flex;align-items:center;gap:8px;font-family:' + MONO + ';font-size:12px;color:var(--mut)"><span class="live" aria-hidden="true" style="width:8px;height:8px;border-radius:50%;background:var(--ink2)"></span>' +
      esc(t.enDirect(heureSeconde(new Date(nb(st.now_ms) || Date.now())))) + "</span></div>\n" +
      '<h1 class="h1" style="margin:0;font-family:' + DISP + ';font-weight:600;line-height:1.04;letter-spacing:-.025em;text-wrap:balance">' + esc(h1) + "</h1>\n" +
      '<p style="margin:0;font-size:16px;line-height:1.55;color:var(--ink2);max-width:56ch">' + esc(sub) + "</p>" + actions + "\n</div>\n" +
      '<div class="c5" style="display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:10px">\n' + kpis + "\n</div>\n" +
      '<div class="c12" style="display:flex;flex-direction:column;gap:8px;min-width:0">\n' + b + "\n</div>\n</div>\n</section>";
  }
  function kpi(label, val, unit, c, sub) {
    return '<div style="display:flex;flex-direction:column;gap:6px;padding:14px 16px;border-radius:12px;background:var(--p2);min-width:0">' +
      '<span style="font-size:12.500px;color:var(--mut)">' + esc(label) + "</span>" +
      '<div style="display:flex;align-items:baseline;gap:6px;flex-wrap:wrap"><span class="kpi" style="font-family:' + MONO + ";font-weight:500;letter-spacing:-.02em;color:" + c + ';line-height:1">' + esc(val) + "</span>" +
      '<span style="font-size:13px;color:var(--ink2)">' + esc(unit) + '</span></div><span style="font-size:12px;color:var(--mut)">' + esc(sub) + "</span></div>";
  }
  function sommeDernier(chs, pts) {
    var s = null;
    chs.forEach(function (p) { var v = bpsChaine(p.id, pts); if (v !== null) { s = (s || 0) + v; } });
    return s;
  }
  // Disponibilité 24 h : moyenne des parts de relevés où l'entrée a reçu, sur les seaux mesurés.
  function dispo24(pts) {
    var s = 0, n = 0, seaux = {};
    pts.forEach(function (x) { if (nb(x.up_pct) !== null) { s += x.up_pct; n++; seaux[x.t] = 1; } });
    var h = Object.keys(seaux).length * 5;
    return { pct: n ? s / n : null, h: h ? (h >= 60 ? Math.floor(h / 60) + " h" + (h % 60 ? " " + (h % 60) + " min" : "") : h + " min") : "" };
  }
  // Bande des 96 quarts d'heure : pire seau de 5 min de chaque quart d'heure (toutes chaînes).
  // Signal moyen de chaque chaîne : médiane sur les 24 heures.
  function medianes(pts) {
    var v = {}, m = {};
    pts.forEach(function (x) { if (nb(x.cn0) !== null) { (v[x.chain] = v[x.chain] || []).push(x.cn0); } });
    Object.keys(v).forEach(function (c) { var a = v[c].sort(function (x, y) { return x - y; }); m[c] = a.length % 2 ? a[(a.length - 1) / 2] : (a[a.length / 2 - 1] + a[a.length / 2]) / 2; });
    return m;
  }
  function bande(lg, pts) {
    var t = T[lg], now = Date.now(), q = 900000, fin = Math.ceil(now / q) * q, debut = fin - 96 * q;
    var pire = new Array(96).fill(null), faible = new Array(96).fill(false), coupures = 0, derniere = null, med = medianes(pts);
    pts.forEach(function (x) {
      var k = Math.floor((nb(x.t) - 1 - debut) / q);
      if (k >= 0 && k < 96 && nb(x.up_pct) !== null) { pire[k] = pire[k] === null ? x.up_pct : Math.min(pire[k], x.up_pct); }
      if (k >= 0 && k < 96 && nb(x.cn0) !== null && med[x.chain] !== undefined && x.cn0 <= med[x.chain] - BAISSE_CN0) { faible[k] = true; }
    });
    var premierFaible = null;
    var seg = pire.map(function (v, i) {
      var c = v === null ? "var(--line)" : v >= 99.5 ? (faible[i] ? "var(--warn)" : "var(--ok)") : v > 0 ? "var(--warn)" : "var(--err)";
      if (v !== null && v < 99.5) { coupures++; derniere = debut + (i + 1) * q; }
      if (i === 95 && v === null && now < fin) { /* quart d’heure incomplet */ }
      else if (!faible[i] || v === null || v < 99.5) { premierFaible = null; }
      else if (premierFaible === null) { premierFaible = i; }
      var cls = { "var(--warn)": "hw", "var(--err)": "he" }[c] || "";
      if (i === 95) { cls += " now"; }
      var vive = c === "var(--warn)" || c === "var(--err)";
      return '<div class="' + cls + '" style="flex:1 1 0;height:' + (vive ? 26 : 18) + "px;border-radius:2px;background:" + c + ";opacity:" + (vive ? "1" : ".55") + '"></div>';
    }).join("");
    var mesures = pire.some(function (v) { return v !== null; });
    var note = !mesures ? t.bandeVide : coupures ? t.bandeCoupures(coupures, heureMinute(new Date(Math.min(derniere, now)))) : t.bandeOk;
    if (mesures && premierFaible !== null) { note += " " + t.bandeFaible(heureMinute(new Date(debut + premierFaible * q))); }
    return '<div role="img" aria-label="' + esc(t.bandeAria) + '" style="display:flex;gap:2px;align-items:flex-end;height:26px">' + seg + "</div>\n" +
      '<div style="display:flex;justify-content:space-between;gap:12px;flex-wrap:wrap;font-size:12px;color:var(--mut)"><span style="font-family:' + MONO + '">' +
      esc(t.hier(heureMinute(new Date(debut + q > now - 86400000 ? debut : debut + q)))) + "</span><span>" + esc(note) + '</span><span style="font-family:' + MONO + '">' + esc(t.maintenant) + "</span></div>";
  }

  function recepteurs(lg, chs, etats, info, vg, pts, neutre, al) {
    var t = T[lg], mot = { ok: t.diffuse, warn: t.surveiller, err: t.arrete, mut: t.sansSortie };
    var derive = lg === "fr" ? "Flux dérivé" : "Derived stream";
    var nombre = 0, rangs = chs.map(function (p) { return info(p).derived || p.derived ? 0 : ++nombre; });
    var cartes = chs.map(function (p, k) {
      var on = k === choix, i = info(p), rx = i.receiver || {}, ss = sats(p), u = ss.filter(function (s) { return s.used; });
      var cn = u.length ? Math.round(u.reduce(function (s, x) { return s + x.cn; }, 0) / u.length) : null;
      var bps = bpsChaine(p.id, pts), e = etats[k];
      return '<a href="#r' + (k + 1) + '" data-rx="' + k + '" class="rxc"' + (on ? ' aria-current="true"' : "") + ' style="display:flex;flex-direction:column;gap:12px;padding:16px;border-radius:14px;border:1px solid ' +
        (on ? "var(--ink2)" : "var(--line)") + ";background:" + (on ? "var(--p2)" : "var(--p)") + ';color:var(--ink);min-width:0">\n' +
        '<div style="display:flex;align-items:center;gap:10px"><span style="width:28px;height:28px;border-radius:8px;flex:none;display:flex;align-items:center;justify-content:center;font:600 13px ' + MONO +
        ";background:" + (on ? "var(--ink)" : "var(--p2)") + ";color:" + (on ? "var(--bg)" : "var(--ink2)") + ';border:1px solid var(--line)">' + (rangs[k] || "↳") + "</span>\n" +
        '<span style="flex:1;min-width:0"><span style="display:block;font-size:15px;font-weight:600;white-space:nowrap;overflow:hidden;text-overflow:ellipsis">' + esc(i.label || p.id) +
        '</span><span style="display:block;font-size:12px;color:var(--mut);white-space:nowrap;overflow:hidden;text-overflow:ellipsis">' + esc(rangs[k] ? rx.model || t.modeleInconnu : derive) + "</span></span>" + (e === "warn" && estSaut(ecartDe(al, p.id)) ? chipc("err", t.aVerifier) : chipc(e, mot[e])) + "</div>\n" +
        '<div style="display:flex;gap:6px 16px;flex-wrap:wrap;align-items:baseline;font-size:12px;color:var(--mut)"><span style="font-family:' + MONO + ';font-size:12px;padding:2px 7px;border-radius:6px;border:1px solid var(--line);color:var(--ink2)">' + esc(i.mountpoint || p.id) + "</span>\n" +
        '<span><b style="font:500 15px ' + MONO + ';color:var(--ink)">' + u.length + "/" + ss.length + "</b> " + esc(t.sat) + "</span>" +
        '<span><b style="font:500 15px ' + MONO + ";color:" + (e === "warn" && !ecartDe(al, p.id) ? "var(--warn)" : "var(--ink)") + '">' + (cn === null ? "—" : cn) + "</b> dB-Hz</span>" +
        '<span><b style="font:500 15px ' + MONO + ";color:" + (bps === 0 && !neutre ? "var(--err)" : "var(--ink)") + '">' + esc(kbps(bps, lg)) + "</b> kb/s</span></div></a>";
    });
    var max = nb(vg.max_receivers) || nombre;
    if (nombre < max) {
      cartes.push('<a href="reglages-station.html#ajout-recepteur" class="rxc" style="display:flex;flex-direction:column;align-items:center;justify-content:center;gap:6px;padding:16px;border-radius:14px;border:1px dashed var(--line);color:var(--ink2);min-height:104px;text-align:center">\n' +
        '<span style="width:32px;height:32px;border-radius:50%;border:1px solid var(--line);display:flex;align-items:center;justify-content:center">' + ico("plus", 18) + '</span><span style="font-size:14px;font-weight:600;color:var(--ink)">' +
        esc(t.ajouter) + '</span><span style="font-size:12px;color:var(--mut)">' + esc(t.branches(nombre, max)) + "</span></a>");
    }
    var p = chs[choix], i = p ? info(p) : {}, rx = i.receiver || {};
    var titre = t.recepteur(rangs[choix] || 1, p ? i.label || p.id : "");
    var sous = p ? rx.model || t.modeleInconnu : "";
    if (i.mountpoint) sous = t.pointMontage(sous, i.mountpoint);
    if (p && !rangs[choix]) { titre = derive + " · " + (i.label || p.id); sous = i.mountpoint || ""; }
    return '<section aria-labelledby="rxh" style="display:flex;flex-direction:column;gap:12px">\n' +
      '<div style="display:flex;align-items:baseline;gap:10px"><h2 id="rxh" style="margin:0;font-family:' + DISP + ';font-size:18px;font-weight:600">' + esc(t.recepteurs) + '</h2><span style="font-size:13px;color:var(--mut)">' + esc(t.choisir) + "</span></div>\n" +
      '<div class="rx">' + cartes.join("") + "</div>\n" +
      '<div data-detail-rx tabindex="-1" role="heading" aria-level="2" style="display:flex;align-items:center;gap:12px;flex-wrap:wrap;margin-top:12px;padding-top:18px;border-top:1px solid var(--line)"><span style="font-size:12px;font-weight:600;letter-spacing:.12em;text-transform:uppercase;color:var(--mut)">' + esc(t.detail) + "</span>\n" +
      '<span style="font-family:' + DISP + ';font-size:24px;font-weight:600;letter-spacing:-.01em">' + esc(titre) + '</span><span style="font-size:13px;color:var(--ink2)">' + esc(sous) + "</span></div></section>";
  }

  function ciel(lg, ss) {
    var t = T[lg], u = ss.filter(function (s) { return s.used; }).length;
    var o = ['<svg role="img" aria-label="' + esc(t.cielAria) + '" viewBox="-124 -124 248 248" style="width:100%;max-width:440px;display:block;margin:0 auto">'];
    o.push('<circle r="100" fill="var(--p2)" stroke="var(--line)"/>');
    o.push('<defs><linearGradient id="sw" x1="0" y1="0" x2="1" y2="0"><stop offset="0" style="stop-color:var(--ink)" stop-opacity="0"/><stop offset="1" style="stop-color:var(--ink)" stop-opacity=".09"/></linearGradient></defs>');
    o.push('<g class="sweep"><circle r="100" fill="none"/><path d="M0 0L0 -100A100 100 0 0 1 50 -86.600z" fill="url(#sw)"/><path d="M0 0V-100" style="stroke:var(--ink)" stroke-opacity=".22"/></g>');
    var zone = zoneFaible(ss);
    if (zone) {
      var pt = function (az, r) { var g = az * Math.PI / 180; return f1(r * Math.sin(g)) + " " + f1(-r * Math.cos(g)); };
      var ri = Math.round((90 - zone.el) / 90 * 100), grand = (zone.fin - zone.debut + 360) % 360 > 180 ? 1 : 0;
      o.push('<path d="M' + pt(zone.debut, 100) + "A100 100 0 " + grand + " 1 " + pt(zone.fin, 100) + "L" + pt(zone.fin, ri) + "A" + ri + " " + ri + " 0 " + grand + " 0 " + pt(zone.debut, ri) +
        'z" fill="var(--warn)" fill-opacity=".14" stroke="var(--warn)" stroke-dasharray="3 3"/>');
    }
    [66.7, 33.3].forEach(function (r) { o.push('<circle r="' + r + '" fill="none" stroke="var(--line)"/>'); });
    o.push('<circle r="88.900" fill="none" stroke="var(--mut)" stroke-opacity=".55" stroke-dasharray="2 4"/>');
    o.push('<path d="M-100 0H100M0-100V100" stroke="var(--line)"/>');
    [["N", 0, -108], ["E", 112, 3.5], ["S", 0, 116], [t.O, -112, 3.5]].forEach(function (c) {
      o.push('<text x="' + c[1] + '" y="' + c[2] + '" text-anchor="middle" font-family="' + MONO + '" font-size="9" font-weight="600" fill="var(--ink2)">' + c[0] + "</text>");
    });
    var sansPos = 0;
    ss.forEach(function (d) {
      if (d.az === null || d.el === null || d.el < 0) { sansPos++; return; }
      var r = (90 - d.el) / 90 * 100, ang = d.az * Math.PI / 180, x = r * Math.sin(ang), y = -r * Math.cos(ang), col = couleur(d.sys), f = forme(d.sys);
      if (!d.used) { o.push(shape(f, x, y, 4, "var(--p2)", col, 1.2)); }
      else if (d.cn < SEUIL_CN0) { o.push(shape(f, x, y, 4.6, col, "var(--warn)", 1.8)); }
      else { o.push(shape(f, x, y, 4.6, col)); }
      var droite = x > 70;
      o.push('<text x="' + f1(x + (droite ? -7.5 : 7.5)) + '" y="' + f1(y + 2.6) + '" text-anchor="' + (droite ? "end" : "start") + '" font-family="' + MONO + '" font-size="7" fill="' +
        (d.used ? "var(--ink)" : "var(--mut)") + '">' + esc((SYS[d.sys] === "B" ? "C" : d.sys) + d.prn) + "</text>");
    });
    o.push("</svg>");
    var presents = ORDRE_SYS.filter(function (s) { return ["G", "E", "R", "C"].indexOf(s) >= 0 || ss.some(function (d) { return d.sys === s; }); });
    var legende = presents.map(function (s) {
      return '<span style="display:inline-flex;align-items:center;gap:6px;font-size:13px;color:var(--ink2)">' + legendShape(s) + NOM_SYS[s] + ' <span style="font-family:' + MONO + ';color:var(--ink)">' +
        ss.filter(function (d) { return d.sys === s && d.used; }).length + "</span></span>";
    }).join("");
    var faibles = ss.filter(function (d) { return d.used && d.cn < SEUIL_CN0; }).length;
    var note = zone ? '<p style="margin:0;font-size:13px;color:var(--warn);display:flex;gap:8px;align-items:flex-start">' + ico("warn", 16, "var(--warn)", 2) + "<span>" +
      esc(t.zone(zone.debut, zone.fin, zone.el)) + "</span></p>"
      : '<p style="margin:0;font-size:12.500px;color:var(--mut)">' + esc((sansPos ? t.cielSansPos(sansPos) + " " : "") + (faibles ? t.faibles(faibles) + " " : "") + t.cielNote) + "</p>";
    return '<section class="p c5">' + panelHead("antenna", t.ciel, t.utilisesVus(u, ss.length)) + "\n" +
      '<div style="display:flex;flex-direction:column;gap:16px">' + o.join("") + "\n" +
      '<div style="display:flex;gap:8px 18px;flex-wrap:wrap;justify-content:center">' + legende + "</div>" + note + "</div></section>";
  }

  // Un signal bas sur l'horizon est normalement plus faible : un satellite n'est « plus faible » que face
  // aux autres satellites à la même hauteur (10° près, 4 au moins), sous leur médiane d'au moins 8 dB-Hz.
  var ECART_CN0 = 8;
  function mediane(v) {
    v = v.slice().sort(function (x, y) { return x - y; });
    var m = Math.floor(v.length / 2);
    return v.length % 2 ? v[m] : (v[m - 1] + v[m]) / 2;
  }
  function plusFaible(d, ss) {
    var autres = ss.filter(function (x) { return x !== d && x.used && x.az !== null && x.el !== null && x.el >= 0 && Math.abs(x.el - d.el) <= 10; });
    return autres.length >= 4 && mediane(autres.map(function (x) { return x.cn; })) - d.cn >= ECART_CN0;
  }
  // Secteur où au moins 3 satellites sont sous le seuil et plus faibles que les autres à leur hauteur : plus petit arc qui les contient
  // (borné à 10° près), sous la plus haute de leurs hauteurs (arrondie à la dizaine au-dessus).
  function zoneFaible(ss) {
    var f = ss.filter(function (d) { return d.used && d.cn < SEUIL_CN0 && d.az !== null && d.el !== null && d.el >= 0 && plusFaible(d, ss); });
    if (f.length < 3) { return null; }
    var az = f.map(function (d) { return ((d.az % 360) + 360) % 360; }).sort(function (x, y) { return x - y; });
    var trou = 0, k0 = 0;
    for (var k = 0; k < az.length; k++) {
      var g = (k + 1 < az.length ? az[k + 1] : az[0] + 360) - az[k];
      if (g > trou) { trou = g; k0 = k; }
    }
    if (360 - trou > 180) { return null; }
    var debut = Math.floor(az[(k0 + 1) % az.length] / 5) * 5, fin = Math.ceil(az[k0] / 5) * 5;
    var el = Math.min(90, Math.ceil(Math.max.apply(null, f.map(function (d) { return d.el; })) / 10) * 10);
    return { debut: debut % 360, fin: fin % 360, el: el };
  }

  function signal(lg, ss) {
    var t = T[lg], o = [];
    var groupes = ORDRE_SYS.filter(function (s) { return ss.some(function (d) { return d.sys === s; }); });
    groupes.forEach(function (s) {
      var grp = ss.filter(function (d) { return d.sys === s; }).sort(function (x, y) { return x.prn < y.prn ? -1 : x.prn > y.prn ? 1 : 0; });
      var used = grp.filter(function (d) { return d.used; });
      var moy = used.length ? Math.round(used.reduce(function (z, d) { return z + d.cn; }, 0) / used.length) : null;
      var cols = grp.map(function (d) {
        var h = d.cn === null ? 6 : Math.max(6, Math.min(100, Math.round((d.cn - 20) / 35 * 100)));
        var fill = !d.used ? "background:transparent;border:1px dashed var(--mut);box-sizing:border-box"
          : d.cn < SEUIL_CN0 ? 'background:var(--warn)" class="hw' : "background:" + couleur(s);
        return '<div style="flex:1 1 0;max-width:26px;display:flex;flex-direction:column;align-items:center;gap:5px" title="' + esc((SYS[s] === "B" ? "C" : s) + d.prn) + " : " + (d.cn === null ? "—" : Math.round(d.cn)) + ' dB-Hz">' +
          '<div style="height:54px;width:100%;display:flex;align-items:flex-end"><div style="width:100%;height:' + h + "%;border-radius:3px 3px 1px 1px;" + fill + '"></div></div>' +
          '<span style="font-family:' + MONO + ";font-size:10.500px;color:" + (d.used ? "var(--ink2)" : "var(--mut)") + '">' + esc(d.prn) + "</span></div>";
      }).join("");
      o.push('<div style="display:flex;flex-direction:column;gap:8px">' +
        '<div style="display:flex;align-items:center;gap:8px;font-size:13px">' + legendShape(s) + '<span style="font-weight:600">' + NOM_SYS[s] + "</span>" +
        '<span style="color:var(--mut)">' + esc(t.utilises(used.length)) + '</span><span style="margin-left:auto;font-family:' + MONO + ';font-size:12.500px;color:var(--ink2)">' + esc(t.moy(moy === null ? "—" : moy)) + "</span></div>" +
        '<div style="position:relative;display:flex;gap:4px"><div aria-hidden="true" style="position:absolute;left:0;right:0;top:31px;border-top:1px dashed var(--mut);opacity:.6"></div>' + cols + "</div></div>");
    });
    if (!o.length) { o.push('<p style="margin:0;font-size:13.500px;line-height:1.5;color:var(--ink2)">' + esc(t.aucunSignal) + "</p>"); }
    var faibles = ss.filter(function (d) { return d.used && d.cn < SEUIL_CN0; }).length, nonU = ss.filter(function (d) { return !d.used; }).length;
    var pied = '<span style="display:inline-flex;align-items:center;gap:6px"><span aria-hidden="true" class="hw" style="width:12px;height:12px;border-radius:2px;background:var(--warn)"></span>' + esc(t.sousSeuil(faibles)) + "</span>" +
      '<span style="display:inline-flex;align-items:center;gap:6px"><span aria-hidden="true" style="width:10px;height:10px;border-radius:2px;border:1px dashed var(--mut)"></span>' + esc(t.nonUtilise(nonU)) + "</span>";
    return '<section class="p c4">' + panelHead("flux", t.signal, t.seuil) + "\n" +
      '<div style="display:flex;flex-direction:column;gap:18px">' + o.join("") + "\n" +
      '<div style="display:flex;gap:8px 18px;flex-wrap:wrap;font-size:12.500px;color:var(--ink2);padding-top:12px;border-top:1px solid var(--line)">' + pied + "</div></div></section>";
  }

  function position(lg, p, pg) {
    var t = T[lg], id = p && p.id;
    var pos = ((pg.position && pg.position.pipelines) || []).filter(function (x) { return x.id === id; })[0] || {};
    var pil = ((pg.pilier && pg.pilier.chains) || []).filter(function (x) { return x.id === id; })[0] || null;
    var llh = Array.isArray(pos.llh) ? pos.llh : [null, null, null];
    var lat = nb(llh[0]), lon = nb(llh[1]), h = nb(llh[2]);
    // Position déclarée mais coordonnées réservées aux sessions ouvertes (`llh` nul) : « masquée », pas « inconnue ».
    var cache = !!pos.declared && !Array.isArray(pos.llh);
    var med = pil && Array.isArray(pil.median_enu_m) ? pil.median_enu_m : null;
    var sig = pil && pil.last && Array.isArray(pil.last.sigma_enu_m) ? pil.last.sigma_enu_m : null;
    var ecart = med ? Math.round(Math.hypot(med[0], med[1]) * 1000) : null;
    var etatP = pil ? String(pil.state || "") : "";
    var colE = etatP === "moved" ? "var(--err)" : etatP === "drift" ? "var(--warn)" : "var(--ok)";
    var histo = ((pg.pilierH && pg.pilierH.points) || [])
      // Le calcul autonome (« spp », précision du mètre) n'a pas sa place sur une cible en millimètres.
      .filter(function (x) { return x.chain === id && x.src === "pilier" && Array.isArray(x.enu_m); });
    var mm = function (v) { return v === null ? t.nonDispo : "± " + Math.round(v * 1000) + " mm"; };
    var ligne = function (lab, val) {
      return '<div><div style="font-size:12.500px;color:var(--mut)">' + esc(lab) + '</div><div style="font-family:' + MONO + ';font-size:19px;font-weight:500">' + esc(val) + "</div></div>";
    };
    return '<section class="p c3">' + panelHead("pin", t.position) + "\n" +
      '<div style="display:flex;flex-direction:column;gap:16px">\n' +
      "<div>" + (pos.declared ? chipc("ok", t.figee) : chipc("mut", t.nonDeclaree)) + "</div>\n" +
      '<div style="display:flex;flex-direction:column;gap:10px">\n' +
      ligne(t.lat, cache ? t.masquee : degres(lat, "N", "S", lg)) + "\n" + ligne(t.lon, cache ? t.masquee : degres(lon, "E", t.O, lg)) + "\n" +
      ligne(t.haut, cache ? t.masquee : h === null ? t.inconnue : nombre(h, lg, 3) + " m") + "\n</div>\n" +
      '<div style="display:flex;gap:14px;align-items:center;flex-wrap:wrap">' + cible(lg, histo, med, colE) + "\n" +
      '<div style="flex:1 1 110px;display:flex;flex-direction:column;gap:2px"><span style="font-size:12.500px;color:var(--mut)">' + esc(t.ecartDirect) + "</span>" +
      '<span style="font-family:' + MONO + ";font-size:26px;font-weight:500;color:" + (ecart === null ? "var(--mut)" : colE) + ';line-height:1.1">' + (ecart === null ? "—" : ecart + " mm") + "</span>" +
      '<span style="font-size:12px;color:var(--mut)">' + esc(pil ? (t.etatPilier[etatP] || t.etatPilier.ok) : t.sansControle) + "</span></div></div>\n" +
      "<div>" + kv(t.precH, sig ? mm(Math.hypot(sig[0], sig[1])) : t.nonDispo) + kv(t.precV, sig ? mm(sig[2]) : t.nonDispo) +
      kv(t.moyenne, pil && nb(pil.window_s) ? t.fenetre(Math.round(pil.window_s / 60)) : t.nonDispo) +
      kv(t.hAnt, nb(pos.antenna_height_m) !== null ? nombre(pos.antenna_height_m, lg, 3) + " m" : t.nonDeclaree2) + "</div>\n</div></section>";
  }
  // Cible : écart est/nord des 24 dernières heures (1 mm = 1,3 unité : 30 mm au cercle extérieur).
  function cible(lg, histo, med, colE) {
    var o = ['<svg role="img" aria-label="' + esc(T[lg].posAria) + '" viewBox="-50 -50 100 100" style="width:148px;height:148px;flex:none">'];
    [39, 26, 13].forEach(function (r) { o.push('<circle r="' + r + '" fill="' + (r === 39 ? "var(--p2)" : "none") + '" stroke="var(--line)"/>'); });
    o.push('<path d="M-39 0H39M0-39V39" stroke="var(--line)"/>');
    var k = 1.3, borne = function (v) { return Math.max(-46, Math.min(46, v)); };
    histo.slice(-288).forEach(function (x) {
      o.push('<circle cx="' + f1(borne(x.enu_m[0] * 1000 * k)) + '" cy="' + f1(borne(-x.enu_m[1] * 1000 * k)) + '" r="1.300" fill="var(--ink2)" fill-opacity=".55"/>');
    });
    if (med) { o.push('<circle cx="' + f1(borne(med[0] * 1000 * k)) + '" cy="' + f1(borne(-med[1] * 1000 * k)) + '" r="3.200" fill="' + colE + '" stroke="var(--p)" stroke-width="1.200"/>'); }
    o.push('<path d="M-3.500 0h7M0-3.500v7" stroke="var(--ink)" stroke-width="1.400"/>');
    o.push('<text x="2" y="-27.500" font-family="' + MONO + '" font-size="6" fill="var(--mut)">20 mm</text><text x="2" y="-40.500" font-family="' + MONO + '" font-size="6" fill="var(--mut)">30 mm</text></svg>');
    return o.join("");
  }

  function courbes(lg, p, pts, j24) {
    var t = T[lg], id = p && p.id, now = Date.now(), pas = 300000, fin = Math.floor(now / pas) * pas, debut = fin - 287 * pas;
    var serie = { sats: new Array(288).fill(null), cn0: new Array(288).fill(null), out: new Array(288).fill(null), up: new Array(288).fill(null) };
    pts.forEach(function (x) {
      if (x.chain !== id) { return; }
      var i = Math.round((nb(x.t) - debut) / pas);
      if (i < 0 || i > 287) { return; }
      serie.sats[i] = nb(x.sats); serie.cn0[i] = nb(x.cn0); serie.up[i] = nb(x.up_pct);
      serie.out[i] = nb(x.out_bps) === null ? null : x.out_bps * 8 / 1000;
    });
    var zones = [], coupures = 0;
    serie.up.forEach(function (v, i) {
      if (v === null || v >= 99.5) { return; }
      var c = v > 0 ? "var(--warn)" : "var(--err)", z = zones[zones.length - 1];
      if (z && z[1] === i - 1 && z[2] === c) { z[1] = i; } else { zones.push([i, i, c]); coupures++; }
    });
    var heures = [0, 72, 144, 216].map(function (i) { return heureMinute(new Date(debut + i * pas)); }).concat([heureMinute(new Date(now))]);
    heures[0] = t.hier(heures[0]);
    var bloc = function (titre, vals, unite, col, dec) {
      var v = vals.filter(function (x) { return x !== null; });
      var lo = v.length ? Math.floor(Math.min.apply(null, v)) : 0, hi = v.length ? Math.ceil(Math.max.apply(null, v)) : 1;
      if (hi <= lo) { hi = lo + 1; }
      var der = null;
      for (var k = vals.length - 1; k >= 0 && der === null; k--) { der = vals[k]; }
      var sub = v.length ? t.miniMaxi(nombre(Math.min.apply(null, v), lg, dec), nombre(Math.max.apply(null, v), lg, dec)) : t.pasDeRelevé;
      return chartBlock(titre, der === null ? "—" : nombre(der, lg, der === 0 ? 0 : dec), unite, col, sub, chart(vals, lo, hi, col, zones), hi, lo, heures);
    };
    var vide = !pts.some(function (x) { return x.chain === id; });
    var note = j24 && j24.enabled === false ? t.h24Off : vide ? t.h24Vide : t.bandes(coupures);
    return '<section class="p c8">' + panelHead("clock", t.h24, t.unPoint) + "\n" +
      '<div class="g g3">\n' + bloc(t.satUtil, serie.sats, "", "var(--G)", 0) + "\n" + bloc(t.sigMoy, serie.cn0, "dB-Hz", "var(--E)", 0) + "\n" +
      bloc(t.kDebit, serie.out, "kb/s", "var(--B)", 1) + "\n</div>\n" +
      '<p style="margin:16px 0 0;font-size:12.500px;color:var(--mut)">' + esc(note) + "</p></section>";
  }
  function chart(vals, lo, hi, col, zones) {
    var W = 900, H = 120, N = vals.length;
    var X = function (i) { return i / (N - 1) * W; }, Y = function (v) { return H - 6 - (v - lo) / (hi - lo) * (H - 14); };
    var o = ['<svg aria-hidden="true" viewBox="0 0 ' + W + " " + H + '" preserveAspectRatio="none" style="width:100%;height:' + H + 'px;display:block">'];
    [0, 0.5, 1].forEach(function (f) { o.push('<path d="M0 ' + f1(8 + f * (H - 14)) + "H" + W + '" stroke="var(--line)" stroke-width="1" vector-effect="non-scaling-stroke"/>'); });
    zones.forEach(function (z) { o.push('<rect x="' + f1(X(z[0]) - 2) + '" y="2" width="' + f1(Math.max(5, X(z[1]) - X(z[0]) + 4)) + '" height="' + (H - 4) + '" fill="' + z[2] + '" fill-opacity=".2"/>'); });
    // Trait coupé là où il n'y a pas de relevé ; surface sous chaque morceau.
    var morceaux = [], cur = null;
    vals.forEach(function (v, i) {
      if (v === null) { cur = null; return; }
      if (!cur) { cur = []; morceaux.push(cur); }
      cur.push((cur.length ? "L" : "M") + f1(X(i)) + " " + f1(Y(v)));
    });
    morceaux.forEach(function (m) {
      var x0 = m[0].slice(1).split(" ")[0], x1 = m[m.length - 1].slice(1).split(" ")[0];
      if (m.length === 1) { // relevé isolé : un point
        o.push('<circle cx="' + x0 + '" cy="' + m[0].slice(1).split(" ")[1] + '" r="2.500" fill="' + col + '"/>');
        return;
      }
      o.push('<path d="' + m.join(" ") + "L" + x1 + " " + H + "L" + x0 + " " + H + 'z" fill="' + col + '" fill-opacity=".1"/>');
      o.push('<path d="' + m.join(" ") + '" fill="none" stroke="' + col + '" stroke-width="2.200" stroke-linejoin="round" vector-effect="non-scaling-stroke"/>');
    });
    o.push("</svg>");
    return o.join("");
  }
  function chartBlock(title, val, unit, col, sub, svg, hi, lo, heures) {
    return '<div style="display:flex;flex-direction:column;gap:10px;min-width:0">' +
      '<div style="display:flex;align-items:baseline;gap:8px;flex-wrap:wrap"><span style="font-size:13px;color:var(--ink2)">' + esc(title) + "</span>" +
      '<span style="margin-left:auto;font-family:' + MONO + ";font-size:22px;font-weight:500;color:" + col + '">' + esc(val) + '</span><span style="font-size:12.500px;color:var(--mut)">' + esc(unit) + "</span></div>" +
      '<div style="display:flex;gap:8px"><div style="display:flex;flex-direction:column;justify-content:space-between;font-family:' + MONO + ';font-size:10.500px;color:var(--mut);padding:2px 0"><span>' + hi + "</span><span>" + lo + '</span></div><div style="flex:1;min-width:0">' + svg + "</div></div>" +
      '<div style="display:flex;justify-content:space-between;font-family:' + MONO + ';font-size:10.500px;color:var(--mut);padding-left:26px">' + heures.map(function (h) { return "<span>" + esc(h) + "</span>"; }).join("") + "</div>" +
      '<p style="margin:0;font-size:12.500px;color:var(--mut)">' + esc(sub) + "</p></div>";
  }

  function liaisons(lg, d, p, ss) {
    var t = T[lg], st = d.status || {}, pg = d.page || {}, host = (pg.monitor && pg.monitor.host) || null;
    var e = entreeActive(p), vit = recoit(p), sysN = {};
    ss.forEach(function (s) { if (s.used) { sysN[s.sys] = 1; } });
    var attente = d.vigie && d.vigie.demarrage && !diffusions(p).length;
    var n0 = node("antenna", t.antenne, "", vit ? chipc("ok", t.recoit) : chipc(attente ? "mut" : "err", t.muet),
      vit ? t.antenneFaits(ss.filter(function (s) { return s.used; }).length, Object.keys(sysN).length, nb(p && p.obs && p.obs.latency_ms), e && e.label) :
        attente ? (lg === "fr" ? "Vérifiez le câble et l'alimentation." : "Check the cable and power.") : t.antenneMuette(e && e.last_error),
      vit ? "var(--ok)" : attente ? "var(--mut)" : "var(--err)", false, !vit && !attente);
    var suiviRx = suivi(lg, p);
    if (suiviRx || (pg.entrees || []).some(function (c) { return c.pipeline === p.id && c.donnees && !c.mesures; })) {
      n0 = node("antenna", t.antenne, "", chipc("mut", t.recepteur(choix + 1, p.id)),
        suiviRx || (lg === "fr" ? "Aucune mesure reçue." : "No observations received."), "var(--ink2)");
    }
    var n1;
    var pousses = diffusions(p).filter(function (x) { return x.kind === "ntrip"; });
    var horsLigne = !!(st.hub && st.hub.state === "error" && pousses.length && !pousses.some(function (x) { return ACTIVES[x.state]; }));
    if (host && horsLigne) {
      n1 = node("box", t.boitier, host.hostname || "", chipc("err", t.sansInternet), t.sansInternetFaits, "var(--err)", false, true);
    } else if (host) {
      var libre = nb(host.disk_total_gb) !== null && nb(host.disk_used_pct) !== null ? nombre(host.disk_total_gb * (100 - host.disk_used_pct) / 100, lg, 0) + (lg === "en" ? " GB" : " Go") : t.nonDispo;
      n1 = node("box", t.boitier, host.hostname || "", chipc("ok", t.enMarche),
        t.boitierFaits(duree(nb(host.uptime_s) || 0, lg), nb(host.cpu_pct) !== null ? Math.round(host.cpu_pct) + " %" : "—",
          nb(host.temp_c) !== null ? Math.round(host.temp_c) + " °C" : t.tempInconnue, libre), "var(--ok)");
    } else {
      n1 = node("box", t.boitier, "", chipc("mut", t.nonDispo), t.nonDispo, "var(--ink2)");
    }
    var hub = st.hub, n2;
    if (!hub) { n2 = node("hub", t.hub, "", chipc("mut", t.sansHub), t.hubSeul, "var(--ink2)"); }
    else {
      var rtt = pg.hubH && nb(pg.hubH.rtt_ms) !== null ? Math.round(pg.hubH.rtt_ms) : null;
      var suite = nb(hub.next_try_ms) !== null ? Math.max(0, Math.round((hub.next_try_ms - Date.now()) / 1000)) : null;
      var rev = nb(hub.metadata_revision);
      var url = hostUrl(hub.url);
      var hp = pg.hubH && Array.isArray(pg.hubH.points) ? pg.hubH.points.filter(function (x) { return nb(x.t) !== null && x.t > Date.now() - 3600000; }) : [];
      var echecs = hp.reduce(function (z, x) { return z + (nb(x.fail) || 0); }, 0), hab = pg.hubH && nb(pg.hubH.usual_ms) !== null ? Math.round(pg.hubH.usual_ms) : null;
      if (hub.state === "ok" && echecs) { n2 = node("hub", t.hub, url, chipc("warn", t.instable), t.hubInstable(echecs, rtt, hab), "var(--warn)", false, true); }
      else if (hub.state === "ok") { n2 = node("hub", t.hub, url, chipc("ok", t.relie), t.hubOk(rtt, rev), "var(--ok)"); }
      else if (hub.state === "starting") { n2 = node("hub", t.hub, url, chipc("mut", t.demarre), t.hubErr(hub.last_error, suite), "var(--ink2)", false, true); }
      else { n2 = node("hub", t.hub, url, chipc("err", hub.state === "refused" ? t.refuse : t.injoignable), t.hubErr(hub.last_error, suite), "var(--err)", false, true); }
    }
    var dif = diffusions(p), n3;
    if (dif.length && dif.every(function (x) { return x.state === "disabled"; })) {
      n3 = node("cast", t.sorties, "", chipc("mut", t.etatsSortie.disabled || t.arrete),
        enQuarantaine(d, p.id) ? texteQuarantaine(lg, d, [p]) :
        lg === "fr" ? "Envoi coupé dans les réglages." : "Broadcasting turned off in settings.", "var(--ink2)", true);
    } else if (!dif.length) { n3 = node("cast", t.sorties, "", chipc("mut", t.sansSortie), t.sansDiffusion, "var(--ink2)", true); }
    else {
      var s = dif.filter(function (x) { return ACTIVES[x.state]; })[0] || dif[0], act = !!ACTIVES[s.state];
      var titre = s.kind === "ntrip" || s.kind === "ntrip_caster" ? t.caster : t.sorties;
      // destination trop lente (`freshness` de /api/status, propre au C) : « en retard », pas « diffuse »
      var tard = act && s.freshness && s.freshness.late;
      n3 = node("cast", titre, s.label || "", chipc(tard ? "warn" : act ? "ok" : "err", tard ? t.enRetard : t.etatsSortie[s.state] || (act ? t.diffuse : t.arrete)),
        act ? faitsSortie(t, s) : t.sortieErr(s.last_error), tard ? "var(--warn)" : act ? "var(--ok)" : "var(--err)", true);
    }
    var types = Object.keys((p && p.types) || {}).sort(function (x, y) { return Number(x) - Number(y); });
    var rtcm = types.length ? types.map(function (m) {
      return '<span style="font-family:' + MONO + ';font-size:12px;padding:3px 8px;border-radius:6px;background:var(--p2);border:1px solid var(--line);color:var(--ink2)">' + esc(m) + "</span>";
    }).join("") : '<span style="font-size:12.500px;color:var(--mut)">' + esc(t.aucunMessage) + "</span>";
    return '<section class="p c4">' + panelHead("hub", t.liaisons, t.antenneAuxRovers) + "\n" +
      '<div style="display:flex;flex-direction:column">' + n0 + n1 + n2 + n3 + "</div>\n" +
      '<div style="margin-top:18px;padding-top:14px;border-top:1px solid var(--line);display:flex;flex-direction:column;gap:8px"><span style="font-size:12.500px;color:var(--mut)">' +
      esc(t.rtcmObserves) + '</span><div style="display:flex;gap:6px;flex-wrap:wrap">' + rtcm + "</div></div></section>";
  }
  function hostUrl(u) { var m = /^[a-z]+:\/\/([^/]+)/i.exec(String(u || "")); return m ? m[1] : String(u || ""); }

  // Action de la carte d'alerte selon la famille du diagnostic (station-diag : diag.*) : ciel (page Vigie
  // État › Ciel et signal, etat-ciel.html), test du réseau (GET /api/diagnostics,
  // vérifications du réseau lancées à la demande, résultat écrit à côté du bouton), détail.
  var CIEL = { "diag.sky": 1, "diag.antenna": 1, "diag.antenna_group": 1, "diag.interference": 1, "diag.constellation": 1, "diag.receiver_rf": 1 };
  var LIAISON = { "diag.internet": 1, "diag.casters": 1, "diag.push": 1, "diag.latency": 1 };
  var dernierTest = null;
  function bouton(t, cls) {
    if (/^place\./.test(cls)) { return btn(t.voirDisques, "arrow", "ghost", null, ' data-aller="systeme-disques.html"'); }
    if (CIEL[cls]) { return btn(t.voirCiel, "antenna", "ghost", null, ' data-aller="etat-ciel.html"'); }
    if (LIAISON[cls]) { return btn(t.tester, "retry", "ghost", null, " data-tester"); }
    return btn(t.voirDetail, "arrow", "ghost", null, ' data-aller="diagnostics.html"');
  }

  // Liste des alertes illisible (connues faux) : jamais « 0 en cours » ni « Aucune alerte » ; « inconnu »
  // et la raison (D6, D7).
  function alertesPanneau(lg, al, jr, panne, connues, conseil, suite, total) {
    var t = T[lg], body;
    var entrees = jr && Array.isArray(jr.entries) ? jr.entries.slice() : [];
    entrees.sort(function (x, y) { return String(y.at_utc).localeCompare(String(x.at_utc)); });
    if (!connues) {
      body = '<div style="display:flex;gap:14px;align-items:center;padding:16px;border-radius:12px;background:var(--p2)">' +
        '<span style="color:var(--mut);display:flex">' + ico("warn", 26, "var(--mut)", 1.8) + '</span><div><div style="font-size:15.500px;font-weight:600">' + esc(t.alertesInconnuesTitre) + "</div>" +
        '<div style="font-size:13.500px;color:var(--ink2)">' + esc(t.alertesInconnuesPourquoi) + "</div></div></div>";
    } else if (!al.length && conseil) {
      body = '<a href="diagnostics.html#conseiller">' + (lg === "fr" ? "Consulter le diagnostic assisté" : "View assisted diagnostics") + "</a>";
    } else if (!al.length && total) {
      body = "";
    } else if (!al.length) {
      var bonne = entrees.filter(function (x) { return x.level === "good"; })[0];
      body = '<div style="display:flex;gap:14px;align-items:center;padding:16px;border-radius:12px;background:var(--p2)">' +
        '<span style="color:var(--ok);display:flex">' + ico("check", 26, "var(--ok)", 1.8) + '</span><div><div style="font-size:15.500px;font-weight:600">' + esc(t.aucuneAlerte) + "</div>" +
        '<div style="font-size:13.500px;color:var(--ink2)">' + esc(t.rienAttention + (bonne ? t.derniereClose(quand(Date.parse(bonne.at_utc), lg)) : "")) + "</div></div></div>";
    } else {
      body = al.map(function (x) {
        var dep = Date.parse(x.since_utc || ""), kind = x.level === "critical" || x.level === "error" ? "err" : "warn";
        var since = isFinite(dep) ? t.depuis(heureMinute(new Date(dep)), duree((Date.now() - dep) / 1000, lg)) : "";
        var texte = [x.cause].concat(Array.isArray(x.actions) ? x.actions : []).filter(function (s) { return s; }).map(function (s) { return String(s).replace(/\.?$/, "."); }).join(" ");
        var actions = panne && kind === "err" && !/^place\./.test(String(x["class"] || "")) ? btn(t.relancer, "retry", "solid", "var(--err)", " data-relancer") + btn(t.diagReseau, "flux", "ghost", null, ' data-aller="diagnostics-reseau.html"')
          : bouton(t, String(x["class"] || x.family || ""));
        return alertCard(kind, String(x.title || ""), texte, since, actions);
      }).join("");
    }
    var rows = entrees.slice(0, 4).map(function (x) {
      var k = x.level === "good" ? "ok" : x.level === "warn" ? "warn" : x.level === "crit" ? "err" : "mut";
      return [quand(Date.parse(x.at_utc), lg), String(x.title || ""), k];
    });
    if (!rows.length) { rows = [["—", t.journalVide, "mut"]]; }
    if (total && connues && !al.length && !conseil) { body = ""; }
    return '<section class="p c7"' + (suite ? ' id="alertes" tabindex="-1"' : "") + '>' + panelHead("bell", t.alertes, connues ? (conseil && !total && !al.length ? (lg === "fr" ? "Diagnostic assisté" : "Assisted diagnostics") : t.enCours(al.length + total)) : t.alertesInconnues) + "\n" +
      '<div style="display:flex;flex-direction:column;gap:12px">' + suite + body + "</div>\n" +
      '<div style="margin-top:18px"><div style="font-size:12.500px;color:var(--mut);margin-bottom:6px">' + esc(t.journal) + "</div>" + journal(rows) + "</div></section>";
  }

  function logiciel(lg, st, vg, up, chs, info) {
    var t = T[lg], ver = (up && up.version) || st.version || "—", hub = st.hub, offre = hub && hub.update && hub.update.release;
    var chip, texte, bouton;
    if (offre && hub.state === "ok") {
      var pv = String(offre.version || "");
      chip = '<span style="display:inline-flex;align-items:center;gap:6px;padding:4px 10px 4px 7px;border-radius:999px;border:1px solid ' + a("var(--G)", 33) + ";background:" + a("var(--G)", 10) +
        ';color:var(--G);font-size:12.500px;font-weight:600">' + ico("down", 14, "var(--G)", 2) + esc(t.majDispo) + "</span>";
      texte = t.offreTexte(pv, offre.notes ? String(offre.notes) : "");
      var nb4 = Date.parse(hub.update.not_before_utc || ""), na4 = Date.parse(hub.update.not_after_utc || "");
      bouton = '<div style="display:flex;gap:10px;flex-wrap:wrap">' + btn(t.installer(pv), "down", "solid", "var(--G)", ' data-aller="systeme-maj.html"') +
        btn(t.nouveautes, null, "ghost", null, ' data-aller="systeme-maj.html"') + "</div>" +
        '<div style="font-size:12.500px;color:var(--mut)">' + esc(t.source(hostUrl(hub.url))) + "</div>" +
        '<div style="font-size:12.500px;color:var(--mut)">' + esc(t.fenetreMaj(isFinite(nb4) ? date(nb4, lg) : "", isFinite(na4) ? date(na4, lg) : "")) + "</div>";
    } else {
      chip = chipc("mut", hub && hub.state !== "ok" ? t.verifImpossible : t.aJour);
      texte = !hub ? t.aJourSans : hub.state !== "ok" ? t.sansHubMaj : t.aJourTexte;
      bouton = '<div style="font-size:13px;color:var(--mut)">' + esc(t.allerMaj) + "</div>";
    }
    var kvs = kv(t.installeeLe, nb(vg.installed_ms) !== null ? date(vg.installed_ms, lg) : t.nonDispo);
    chs.forEach(function (p, k) { var rx = info(p).receiver || {}; kvs += kv(t.microRx(k + 1), rx.firmware || t.nonAnnonce); });
    kvs += kv(t.serie, (vg.host && vg.host.serial) || t.serieAbsente);
    return '<section class="p c5">' + panelHead("chip", t.logiciel) + "\n" +
      '<div style="display:flex;flex-direction:column;gap:16px">\n' +
      '<div style="display:flex;align-items:flex-end;gap:14px;flex-wrap:wrap"><div><div style="font-size:12.500px;color:var(--mut)">' + esc(t.versionInstallee) + '</div><div style="font-family:' + MONO +
      ';font-size:34px;font-weight:500;letter-spacing:-.02em;line-height:1.1">' + esc(ver) + '</div></div><div style="padding-bottom:6px">' + chip + "</div></div>\n" +
      '<p style="margin:0;font-size:14px;line-height:1.55;color:var(--ink2)">' + esc(texte) + "</p>" + bouton + "\n" +
      "<div>" + kvs + "</div>\n</div></section>";
  }

  // État injoignable (dessin accueil-injoignable.html) : bandeau en tête, dernières valeurs en gris.
  function heroMuet(lg, rel) {
    var t = T[lg], h = heureSeconde(rel), il = duree((Date.now() - rel.getTime()) / 1000, lg);
    return '<section class="p" role="alert" style="border-color:var(--ink2)">\n<div class="g" style="align-items:start">\n' +
      '<div class="c7" style="display:flex;flex-direction:column;gap:14px;min-width:0">\n' +
      '<div style="display:flex;align-items:center;gap:10px;flex-wrap:wrap">' + chipc("mut", t.pageMuette) + '<span style="font-family:' + MONO + ';font-size:12px;color:var(--mut)">' + esc(t.dernierRelevé(h, il)) + "</span></div>\n" +
      '<h1 class="h1" style="margin:0;font-family:' + DISP + ';font-weight:600;line-height:1.04;letter-spacing:-.025em;text-wrap:balance">' + esc(t.h1Muet) + "</h1>\n" +
      '<p style="margin:0;font-size:16px;line-height:1.55;color:var(--ink2);max-width:56ch">' + esc(t.subMuet) + "</p>\n" +
      '<div style="display:flex;gap:10px 14px;flex-wrap:wrap;align-items:center;margin-top:6px">' + btn(t.reessayer, "retry", "solid", "var(--ink)", " data-reessayer") + '<span role="status" style="font-size:13px;color:var(--mut)">' + esc(t.essaiAuto) + "</span></div>\n</div>\n" +
      '<div class="c5" style="display:flex;flex-direction:column;gap:10px;padding:16px 18px;border-radius:12px;background:var(--p2);min-width:0">\n' +
      '<h2 style="margin:0;font-size:14px;font-weight:600">' + esc(t.queFaire) + "</h2>\n" +
      '<ol style="margin:0;padding-left:20px;display:flex;flex-direction:column;gap:8px;font-size:14px;line-height:1.5;color:var(--ink2)">\n' +
      t.faire.map(function (x) { return "<li>" + esc(x) + "</li>"; }).join("\n") + "\n</ol>\n" +
      '<p style="margin:0;font-size:12.500px;color:var(--mut)">' + esc(t.pasPanne) + "</p>\n</div>\n</div>\n</section>\n" +
      '<div class="stale" role="group" aria-label="' + esc(t.staleAria(h)) + '">\n' +
      '<p class="stalebar">' + ico("clock", 16, "var(--ink2)", 2) + "<span>" + esc(t.stale(h)) + "</span></p>";
  }
  function staleFin(html) { return html.replace(/en direct · |live · /g, "") + "\n</div>"; }

  function brancher(main, d, o) {
    brancherInstallation(main, o);
    AvisStation.brancher(main, d, o);
    if (!main) { return; }
    if (relance && !o.muet() && !main.querySelector("[data-relance]")) {
      var regler = relance.regler;
      relance = null;
      var c = reglageRx;
      if (c && c.etape === "relance") {
        if (regler) {
          Promise.resolve().then(function () { if (!c.abandon && reglageRx === c) configurer(c, o, false); });
        } else {
          reglageRx = null;
          Promise.resolve().then(o.rendre);
        }
      }
    }
    ajouterRecepteur(main, d, o);
    var guide = main.querySelector("[data-guide-rtcm]");
    if (guide) guide.addEventListener("toggle", function () {
      if (guide.isConnected && reglageRx && reglageRx.code === "unknown_model") reglageRx.guide = guide.open;
    });
    main.querySelectorAll("[data-remplacer]").forEach(function (b) {
      b.addEventListener("click", function () { modifierStation(o, d.page.remplacements[Number(b.dataset.remplacer)], true); });
    });
    main.querySelectorAll("[data-rallumer]").forEach(function (b) {
      b.addEventListener("click", function () { modifierStation(o, sortiesCoupees(d.status)[Number(b.dataset.rallumer)], false); });
    });
    var masquer = main.querySelector("[data-masquer-debut]");
    if (masquer) masquer.addEventListener("click", function () {
      if (masquage || o.muet()) return;
      masquage = true;
      masquer.disabled = true;
      o.api("/api/vigie/demarrage/masquer", { methode: "POST", corps: {} }).then(function () {
        masquage = refusMasquage = false;
        o.rafraichir();
      }, function () {
        masquage = false;
        refusMasquage = true;
        o.rendre();
      });
    });
    if (!rendre) { montrerDetail(); }
    rendre = o.rendre;
    main.querySelectorAll("[data-rx]").forEach(function (el) {
      el.addEventListener("click", function (ev) {
        ev.preventDefault();
        var lien = el.getAttribute("href");
        if (location.hash !== lien) { history.replaceState(history.state, "", lien); }
        if (selection() !== choix) { o.rendre(); }
        montrerDetail();
      });
    });
    var rxDepannage = main.querySelector("#depannage-rx");
    if (rxDepannage) {
      rxDepannage.addEventListener("change", function () {
        var k = Number(rxDepannage.value);
        if (!Number.isInteger(k) || k < 0 || k >= nbChaines || k === choix) { return; }
        history.replaceState(history.state, "", "#r" + (k + 1));
        o.rendre();
      });
    }
    main.querySelectorAll("[data-aller]").forEach(function (el) {
      el.addEventListener("click", function (ev) { ev.preventDefault(); location.assign(o.adresse(el.getAttribute("data-aller"))); });
    });
    var re = main.querySelector("[data-reessayer]");
    if (re) { re.addEventListener("click", function () { o.rafraichir(); }); }
    // Le résultat du test réseau reste affiché une minute : la page se redessine toutes les 5 s.
    function montrerTest(b) {
      if (!dernierTest || Date.now() - dernierTest.at > 60000) { return; }
      var t = T[o.langue()], r = dernierTest;
      b.insertAdjacentHTML("afterend", r.erreur !== null
        ? '<span role="alert" style="font-size:13px;color:var(--errt);align-self:center">' + esc(t.testEchec(r.erreur)) + "</span>"
        : '<span role="status" style="font-size:13px;color:var(--ink2);align-self:center">' + esc(t.testReseau(r.bons, r.n, r.pire)) + "</span>");
    }
    main.querySelectorAll("[data-tester]").forEach(function (b) {
      montrerTest(b);
      b.addEventListener("click", function () {
        b.disabled = true;
        o.api("/api/diagnostics").then(function (r) {
          var c = r && r.network && Array.isArray(r.network.checks) ? r.network.checks : [];
          var pire = c.filter(function (x) { return x.level === "error" || x.level === "critical" || x.level === "warning"; })[0];
          dernierTest = { at: Date.now(), erreur: null, n: c.length, bons: c.filter(function (x) { return x.level === "ok"; }).length,
            pire: pire ? String(pire.title || "") + (pire.detail ? " : " + pire.detail : "") : "" };
        }, function (e) {
          dernierTest = { at: Date.now(), erreur: e && e.message ? String(e.message) : "" };
        }).then(function () {
          b.disabled = false;
          var vieux = b.nextElementSibling;
          if (vieux && vieux.tagName === "SPAN") { vieux.remove(); }
          montrerTest(b);
        });
      });
    });
    main.querySelectorAll("[data-relancer]").forEach(function (rl) {
      rl.addEventListener("click", function () {
        var t = T[o.langue()];
        rl.disabled = true;
        o.api("/api/outputs/reconnect", { methode: "POST", corps: {} }).then(function () {
          rl.insertAdjacentHTML("afterend", '<span role="status" style="font-size:13px;color:var(--ink2);align-self:center">' + esc(t.relance) + "</span>");
          setTimeout(function () { o.rafraichir(); }, 2000);
        }, function (e) {
          rl.disabled = false;
          rl.insertAdjacentHTML("afterend", '<span role="alert" style="font-size:13px;color:var(--errt);align-self:center">' + esc(t.relanceEchec(e && e.message ? e.message : "")) + "</span>");
        });
      });
    });
  }

  Vigie.page({ onglet: "accueil.html", sous: "accueil.html", titre: { fr: "État", en: "Status" }, intervalle: INTERVALLE, injoignable: true,
    charger: charger, contenu: contenu, brancher: brancher });
})();

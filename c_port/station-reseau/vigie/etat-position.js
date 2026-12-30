// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « État », sous-onglet « Position ». Design : dessin
// etat-position.html (generateur/subpages.py, etat_position). Données réelles (D6) :
//   /api/position (position déclarée de chaque chaîne : coordonnées précises pour un utilisateur
//   connecté seulement, repère, origine, antenne, ce qu'en dit le hub, contrôle autonome) ;
//   /api/pilier/history (24 heures) : `src` « pilier » = écart mesuré par le contrôle de position (mm),
//   seul tracé ; `src` « spp » = calcul autonome (précision du mètre), dit en mètres et jamais tracé ;
//   /api/vigie/references (historique de la référence, codé en C23 : st_vigie_refs).
// Lambert-93 : calculé ici depuis la position déclarée (projection conique conforme de l'IGN, GRS80),
// seulement si le repère déclaré est RGF93 ou ETRS89. Altitude NGF-IGN69 : non disponible (il faut la
// grille de conversion RAF20 de l'IGN, que la Station n'a pas) (D7). Précision d'une référence : la
// Station ne la connaît pas (« — »). « Demander une nouvelle moyenne au hub » (décision du propriétaire
// du 17/12/2026, contrat docs/contrat-api/23-demande-moyenne.md) : la Station demande au hub un nouveau
// levé de 24 h en annonçant que l'antenne a été déplacée ou changée ; un opérateur du hub l'accepte ou la
// refuse, le hub ne lance rien seul. Routes codées en C23 : GET et POST /api/vigie/hub/moyenne. Bouton
// éteint, avec la raison, sans hub relié à la chaîne affichée ou sans connexion. Fenêtres « #moyenne »
// (motif et commentaire) et « #moyenne-resultat » : pas de dessin, elles reprennent les fenêtres de
// relance de la page Liaisons (E.fenetre, E.resultat, E.champ) ; l'état de la demande est montré dans la
// partie ajoutée.
// Partie ajoutée (ancien écran, position.js : repère, origine, antenne, point déclaré, ce qu'en dit
// le hub, contrôle autonome) : après <!-- vigie:ajouts -->.
/* global VigieVue, Vigie, VigieEtat */
(function () {
  "use strict";
  var E = VigieEtat, esc = E.esc;
  var choix = 0;
  var m = /^#(?:(?:moyenne|demande|verifier|correction)-)?r([1-4])$/.exec(location.hash);
  if (m) { choix = Number(m[1]) - 1; }
  var fen = /^#moyenne(?:-r[1-4])?$/.test(location.hash) ? "moyenne" : location.hash === "#moyenne-resultat" ? "resultat" : null;
  if (/^#verifier-r[1-4]$/.test(location.hash)) { fen = "verifier"; }
  var actualiser;
  window.addEventListener("hashchange", function () {
    var cible = /^#(moyenne-|demande-)?r([1-4])$/.exec(location.hash);
    if (!cible || !actualiser) { return; }
    choix = Number(cible[2]) - 1;
    fen = cible[1] === "moyenne-" ? "moyenne" : null;
    actualiser();
  });
  // Correction suggérée par le hub : fenêtre de confirmation (« correction »), envoi (« corr-attente »),
  // résultat (« corr-resultat ») ; corr = {chaine, delta, ok, texte}.
  var corr = null;
  var saisie = { motif: null, mot: "" }; // motif null : pas encore choisi ; gardée quand la page se redessine (toutes les 10 s)
  var envoi = null, minuterie = null; // demande en cours : {asked_ms, fin} ; refus de la Station : {erreur}
  var MOTIFS = ["antenna_moved", "antenna_replaced", "receiver_replaced", "other"];
  var SEUIL_H = 15, SEUIL_V = 25; // mm : écart qui déclenche l'alerte du contrôle de position (ge_motion.h)
  var AUTO_H = 5, AUTO_V = 10; // m : écart anormal du calcul autonome, seuils de l'avis de la Station (st_state.c, st_auto_view_warning)

  var T = {
    fr: {
      titre: "Position", intro: "Position de référence de l'antenne et écart mesuré en direct. La référence est la position déclarée dans les réglages de la Station.",
      ref: "Position de référence", figee: "Référence figée", nonDeclaree: "Position non déclarée",
      repere: function (f) { return f ? "Repère déclaré : " + f : "Repère non précisé"; },
      lat: "Latitude", lon: "Longitude", h: "Hauteur sur l'ellipsoïde", O: "O",
      connecte: "affichée une fois connecté", nonDecl: "non déclarée",
      l93: "RGF93, Lambert-93 (calculé ici)", est: "Est", nord: "Nord", ngf: "Altitude NGF-IGN69",
      ngfNon: "non disponible (grille RAF20 absente)",
      l93Non: function (f) { return "non disponible (repère " + (f || "non précisé") + ", pas RGF93)"; },
      ecef: "Cartésiennes (ECEF)",
      ecart: "Écart à la référence", mm24: "mm, 24 heures", N: "Nord", Ee: "Est", U: "Haut",
      autoSeul: "calcul autonome, précision du mètre",
      autoSeul1: "Le contrôle de position n'a donné aucune mesure sur les dernières 24 heures : pas de courbe en millimètres.",
      autoSeul2: "La Station n'a que son calcul autonome, précis à un mètre environ.",
      autoNormal: "Un écart de cet ordre est normal : il ne montre pas un mouvement de l'antenne.",
      autoGrand: "L'écart du calcul autonome dépasse sa précision normale (plus de " + AUTO_H + " m à l'horizontale ou " + AUTO_V + " m en hauteur). S'il dure, vérifiez la position déclarée, son repère et le récepteur branché.",
      autoDernier: "Dernier calcul autonome",
      autoNonTrace: "Le calcul autonome, précis à un mètre environ, remplace par moments le contrôle de position ; il n'est pas tracé ici.",
      derniereMesure: function (q) { return "Dernière mesure du contrôle de position : " + q + "."; },
      aria: "Écart nord, est et haut sur 24 heures", horiz: "Horizontal", vert: "Vertical", alerte: "Alerte à",
      histo: "Historique de la référence", cols: ["Date", "Méthode", "Précision", "Statut"],
      enAttente: "relevé à 5 min de marche", methodeInconnue: "non précisée", enService: "En service", remplacee: "Remplacée",
      moyenne: "Demander une nouvelle moyenne au hub",
      moyNonHub: "Non disponible : aucun hub n'est réglé pour ce récepteur. La demande passe par la liaison au hub (Réglages › Appairage).",
      moyNonRelie: function (e) { return "Non disponible pour l'instant : la Station n'est pas reliée au hub (état : " + e + "). La demande pourra partir quand la liaison sera rétablie."; },
      moyNonConnecte: "Connectez-vous (mot de passe de la Station) pour demander une nouvelle moyenne au hub.",
      moyInconnu: "État de la liaison au hub inconnu : la demande ne peut pas partir.",
      moyTitre: "Nouvelle moyenne demandée au hub",
      moyAucune: "Aucune demande connue. Si l'antenne va être, ou a été, déplacée ou changée, demandez au hub une nouvelle moyenne de 24 h : un opérateur du hub l'accepte ou la refuse, rien n'est lancé sans son accord.",
      moyEtats: { pending: "En attente de l'opérateur du hub", accepted: "Acceptée : le hub a lancé le levé de 24 h", refused: "Refusée par l'opérateur du hub", replaced: "Remplacée par une demande plus récente" },
      motifs: { antenna_moved: "Antenne déplacée", antenna_replaced: "Antenne changée", receiver_replaced: "Récepteur changé", other: "Autre motif" },
      moyMotif: "Motif", moyMot: "Commentaire", moyDemandee: "Demandée le", moyDecidee: "Décidée le", moyRefus: "Motif du refus", moyRefusSans: "aucun motif donné", moyRefusCache: "affiché une fois connecté",
      moyLeve: "Levé du hub", moyLeveN: function (n) { return "n° " + n; },
      moyErreur: function (e) { return "Dernier échange avec le hub refusé : " + e; },
      dlgTitre: "Demander une nouvelle moyenne au hub",
      dlgP1: "La Station annonce au hub que l'antenne va être, ou a été, modifiée ou déplacée, et lui demande un nouveau levé de 24 heures de sa position.",
      dlgP1Premiere: "La Station demande au hub un levé de 24 heures pour calculer la position de l'antenne.", dlgConnexion: "Se connecter",
      dlgP2: "Rien n'est lancé sans l'accord d'un opérateur du hub. Une nouvelle demande remplace celle qui attend encore ; trois demandes par heure au plus.",
      champMotif: "Motif", champMot: "Commentaire (facultatif)", aideMot: "Une ligne, 280 caractères au plus, montrée à l'opérateur du hub.",
      annuler: "Annuler", envoyer: "Envoyer la demande", enCours: "Envoi en cours…", fermer: "Fermer",
      okTitre: "Demande envoyée au hub",
      okTxt: function (r) { return "Le hub a reçu la demande" + (r ? " ; elle remplace la demande n° " + r + " qui attendait encore" : "") + ". Elle attend maintenant l'accord d'un opérateur du hub ; son état s'affiche sur cette page."; },
      errTitre: "La demande n'a pas pu être envoyée",
      errTxt: function (e, s) { return e + (s !== null ? " Nouvel essai possible dans " + s + " s." : ""); },
      delai: "pas de réponse du hub en 15 secondes", injoignable: "Station injoignable",
      blocs: {
        ecart: { titre: "Écart à la référence", icone: "pin", vide: "La courbe de l'écart sur 24 heures apparaîtra ici une fois le contrôle de position réglé et après une heure de mesures.",
          fonction: "historiques", reglage: "Réglages › Données", raison: "L'historique du contrôle de position ne se lit pas." },
        histo: { titre: "Historique de la référence", icone: "list", vide: "Les références successives apparaîtront ici dès la première référence déclarée.",
          raison: "Le fichier des références ne se lit pas." }
      },
      declaree: "Position déclarée", repereK: "Repère", origine: "Origine", antenne: "Antenne", point: "Point déclaré",
      repereNon: "non précisé (à indiquer dans Réglages)", origineNon: "non précisée", antenneNon: "non déclarée", hauteur: function (v) { return " · hauteur " + v + " m"; },
      pasDeclaree: "Aucune position déclarée : la position que le récepteur émet est relayée telle quelle. Déclarez celle de votre rapport de calcul dans Réglages, « Position et antenne ».",
      seConnecter: "Se connecter pour voir les coordonnées",
      hub: "Ce qu'en dit le hub", hubNon: "La Station n'est pas reliée au hub (ou le hub n'a pas encore contrôlé la position) : pas de position calculée par le hub.",
      hubSans: function (v) { return "Contrôle du hub sans résultat pour l'instant (verdict : " + (v || "inconnu") + ")."; },
      enu: function (d) { return "est " + sg(d[0], 1, "fr") + " · nord " + sg(d[1], 1, "fr") + " · haut " + sg(d[2], 1, "fr") + " mm"; },
      ecartHub: function (s) { return "écart à la position déclarée : " + s; }, sigma: function (v) { return " · incertitude verticale " + v + " mm"; },
      suggere: function (s) { return "Le hub suggère de corriger la position déclarée de " + s + "."; },
      // Correction suggérée par le hub (ancienne page Rust, document 9) : même texte, même confirmation.
      corrBouton: "Appliquer la correction", corrTitre: "Appliquer la correction ?",
      corrAide: "Appliquer : la station déclare le changement au hub, ajoute cet écart à la coordonnée de station.toml (copie gardée), puis redémarre quelques secondes. Il faut être connecté (mot de passe de la station).",
      corrQuestion: function (d, id) { return "Ajouter " + d + " à la coordonnée déclarée de la base " + id + ", le déclarer au hub et redémarrer la station ?"; },
      corrSansDecl: "Ce récepteur n'a pas de coordonnée déclarée dans station.toml : corrigez-la dans le récepteur.",
      corrM: function (d) { return "est " + fm(d[0], "fr") + " m, nord " + fm(d[1], "fr") + " m, haut " + fm(d[2], "fr") + " m"; },
      corrBase: { network: "d'après les lignes de base avec les stations voisines", hub_reference: "d'après la référence que le hub a retenue pour votre base (adoption PPP ou correction réseau)", "network+hub_reference": "d'après le réseau et la référence retenue par le hub" },
      corrRepere: function (hub, station) { return "Repère du hub : " + (hub || "non indiqué") + ". Repère de la Station : " + (station || "non indiqué") + ". S'ils diffèrent, la base se décalerait, jusqu'à près d'un mètre en Europe entre ITRF2020 et RGF93."; },
      corrRepereOui: "J'ai vérifié que le hub et la Station utilisent le même repère",
      corrFaite: function (q, d) { return "Correction appliquée le " + q + " (" + d + ")."; },
      corrFaiteSuite: function (b) { return "Le hub la prend en compte à son prochain contrôle ; l'ancienne configuration est gardée dans " + (b || "une copie") + "."; },
      corrEnCours: "Déclaration au hub et réécriture de la configuration…",
      corrOk: function (n) { return "Correction appliquée (déclaration n° " + (n === null || n === undefined ? "?" : n) + "). La station redémarre…"; },
      corrRefus: { frame_mismatch: "Les repères sont différents. Vérifiez ceux de la Station et du hub.",
        correction_pending: "Une correction est déjà en cours. Attendez un nouveau contrôle du hub.",
        delta_mismatch: "Le hub ne propose plus cet écart. Rechargez la page pour voir sa dernière mesure." },
      corrLoin: function () { return "L'écart dépasse 5 m. Refaites une mesure au lieu d'appliquer une correction."; },
      corrAutre: function (code, m) {
        return { hub_observation_stale: "Le contrôle de position du hub est trop ancien ou daté dans le futur. La position est gardée.",
          config_changed: "Les réglages de la Station ont changé entre-temps. Rechargez la page et recommencez.",
          no_declared_position: "Ce récepteur n'a pas de position déclarée dans station.toml." }[code] || m; // sinon, la raison précise donnée par le hub ou la Station
      },
      corrOkTitre: "Correction appliquée", corrErrTitre: "La correction n'a pas été appliquée",
      corrConnexion: "Connectez-vous (mot de passe de la Station) pour appliquer la correction.",
      relier: "Relier au hub (Réglages › Appairage)",
      auto: "Contrôle autonome",
      autoTxt: "La station calcule seule sa position avec les mesures de code du récepteur, sans correction : précision de l'ordre du mètre. Elle la compare à la position déclarée pour repérer une grosse erreur (saisie, repère, mauvais récepteur). Ce n'est pas une mesure précise : seul le hub (PPP, réseau) mesure au centimètre.",
      autoEcart: function (d) { return "Écart est " + sg(d[0], 2, "fr") + " · nord " + sg(d[1], 2, "fr") + " · haut " + sg(d[2], 2, "fr") + " m. "; }
    },
    en: {
      titre: "Position", intro: "Reference position of the antenna and offset measured live. The reference is the position declared in the Station settings.",
      ref: "Reference position", figee: "Reference fixed", nonDeclaree: "Position not declared",
      repere: function (f) { return f ? "Declared frame: " + f : "Frame not given"; },
      lat: "Latitude", lon: "Longitude", h: "Ellipsoidal height", O: "W",
      connecte: "shown once signed in", nonDecl: "not declared",
      l93: "RGF93, Lambert-93 (computed here)", est: "Easting", nord: "Northing", ngf: "NGF-IGN69 altitude",
      ngfNon: "not available (RAF20 grid missing)",
      l93Non: function (f) { return "not available (frame " + (f || "not given") + ", not RGF93)"; },
      ecef: "Cartesian (ECEF)",
      ecart: "Offset from the reference", mm24: "mm, 24 hours", N: "North", Ee: "East", U: "Up",
      autoSeul: "standalone fix, metre-level precision",
      autoSeul1: "The position check gave no measurement over the last 24 hours: no curve in millimetres.",
      autoSeul2: "The Station only has its standalone fix, good to about one metre.",
      autoNormal: "An offset of that size is normal: it does not show a movement of the antenna.",
      autoGrand: "The standalone fix offset is beyond its normal precision (more than " + AUTO_H + " m horizontally or " + AUTO_V + " m in height). If it lasts, check the declared position, its frame and the connected receiver.",
      autoDernier: "Last standalone fix",
      autoNonTrace: "The standalone fix, good to about one metre, replaces the position check at times; it is not plotted here.",
      derniereMesure: function (q) { return "Last measurement of the position check: " + q + "."; },
      aria: "North, east and up offset over 24 hours", horiz: "Horizontal", vert: "Vertical", alerte: "Alert at",
      histo: "Reference history", cols: ["Date", "Method", "Precision", "Status"],
      enAttente: "recorded after 5 min of running", methodeInconnue: "not given", enService: "In service", remplacee: "Replaced",
      moyenne: "Ask the hub for a new average",
      moyNonHub: "Not available: no hub is set for this receiver. The request goes through the hub link (Settings › Pairing).",
      moyNonRelie: function (e) { return "Not available for now: the Station is not linked to the hub (state: " + e + "). The request can be sent once the link is back."; },
      moyNonConnecte: "Sign in (Station password) to ask the hub for a new average.",
      moyInconnu: "Hub link state unknown: the request cannot be sent.",
      moyTitre: "New average asked from the hub",
      moyAucune: "No known request. If the antenna is going to be, or has been, moved or replaced, ask the hub for a new 24 h average: a hub operator accepts or refuses it, nothing is started without their approval.",
      moyEtats: { pending: "Waiting for the hub operator", accepted: "Accepted: the hub started the 24 h survey", refused: "Refused by the hub operator", replaced: "Replaced by a newer request" },
      motifs: { antenna_moved: "Antenna moved", antenna_replaced: "Antenna replaced", receiver_replaced: "Receiver replaced", other: "Other reason" },
      moyMotif: "Reason", moyMot: "Comment", moyDemandee: "Requested on", moyDecidee: "Decided on", moyRefus: "Refusal reason", moyRefusSans: "no reason given", moyRefusCache: "shown once signed in",
      moyLeve: "Hub survey", moyLeveN: function (n) { return "no. " + n; },
      moyErreur: function (e) { return "Last exchange with the hub refused: " + e; },
      dlgTitre: "Ask the hub for a new average",
      dlgP1: "The Station tells the hub that the antenna is going to be, or has been, changed or moved, and asks it for a new 24-hour survey of its position.",
      dlgP1Premiere: "The Station asks the hub for a 24-hour survey to compute the position of the antenna.", dlgConnexion: "Sign in",
      dlgP2: "Nothing is started without the approval of a hub operator. A new request replaces the one still waiting; at most three requests per hour.",
      champMotif: "Reason", champMot: "Comment (optional)", aideMot: "One line, 280 characters at most, shown to the hub operator.",
      annuler: "Cancel", envoyer: "Send the request", enCours: "Sending…", fermer: "Close",
      okTitre: "Request sent to the hub",
      okTxt: function (r) { return "The hub received the request" + (r ? "; it replaces request no. " + r + " that was still waiting" : "") + ". It now waits for the approval of a hub operator; its state is shown on this page."; },
      errTitre: "The request could not be sent",
      errTxt: function (e, s) { return e + (s !== null ? " New attempt possible in " + s + " s." : ""); },
      delai: "no answer from the hub within 15 seconds", injoignable: "Station unreachable",
      blocs: {
        ecart: { titre: "Offset from the reference", icone: "pin", vide: "The 24-hour offset curve will appear here once the position check is set and after one hour of measurements.",
          fonction: "history", reglage: "Settings › Data", raison: "The position check history cannot be read." },
        histo: { titre: "Reference history", icone: "list", vide: "The successive references will appear here as soon as the first reference is declared.",
          raison: "The reference file cannot be read." }
      },
      declaree: "Declared position", repereK: "Frame", origine: "Origin", antenne: "Antenna", point: "Declared point",
      repereNon: "not given (set it in Settings)", origineNon: "not given", antenneNon: "not declared", hauteur: function (v) { return " · height " + v + " m"; },
      pasDeclaree: "No declared position: the position the receiver sends is relayed as is. Declare the one from your processing report in Settings, “Position and antenna”.",
      seConnecter: "Sign in to see the coordinates",
      hub: "What the hub says", hubNon: "The Station is not linked to the hub (or the hub has not checked the position yet): no position computed by the hub.",
      hubSans: function (v) { return "Hub check without a result for now (verdict: " + (v || "unknown") + ")."; },
      enu: function (d) { return "east " + sg(d[0], 1, "en") + " · north " + sg(d[1], 1, "en") + " · up " + sg(d[2], 1, "en") + " mm"; },
      ecartHub: function (s) { return "offset from the declared position: " + s; }, sigma: function (v) { return " · vertical uncertainty " + v + " mm"; },
      suggere: function (s) { return "The hub suggests correcting the declared position by " + s + "."; },
      corrBouton: "Apply the correction", corrTitre: "Apply the correction?",
      corrAide: "Apply: the station declares the change to the hub, adds this offset to the coordinate in station.toml (copy kept), then restarts for a few seconds. You must be signed in (station password).",
      corrQuestion: function (d, id) { return "Add " + d + " to the declared coordinate of base " + id + ", declare it to the hub and restart the station?"; },
      corrSansDecl: "This receiver has no declared coordinate in station.toml: correct it in the receiver.",
      corrM: function (d) { return "east " + fm(d[0], "en") + " m, north " + fm(d[1], "en") + " m, up " + fm(d[2], "en") + " m"; },
      corrBase: { network: "from the baselines with the neighbouring stations", hub_reference: "from the reference the hub kept for your base (PPP adoption or network correction)", "network+hub_reference": "from the network and the reference kept by the hub" },
      corrRepere: function (hub, station) { return "Hub reference frame: " + (hub || "not given") + ". Station reference frame: " + (station || "not given") + ". If they differ, the base would shift, by nearly one metre in Europe between ITRF2020 and RGF93."; },
      corrRepereOui: "I have checked that the hub and the Station use the same reference frame",
      corrFaite: function (q, d) { return "Correction applied on " + q + " (" + d + ")."; },
      corrFaiteSuite: function (b) { return "The hub takes it into account at its next check; the previous configuration is kept in " + (b || "a copy") + "."; },
      corrEnCours: "Declaring to the hub and rewriting the configuration…",
      corrOk: function (n) { return "Correction applied (declaration no. " + (n === null || n === undefined ? "?" : n) + "). The station restarts…"; },
      corrRefus: { frame_mismatch: "The reference frames differ. Check the Station and hub settings.",
        correction_pending: "A correction is already in progress. Wait for a new hub check.",
        delta_mismatch: "The hub no longer suggests this offset. Reload the page to see its latest measurement." },
      corrLoin: function () { return "The offset is more than 5 m. Take a new measurement instead of applying a correction."; },
      corrAutre: function (code) {
        return { hub_observation_stale: "The hub position check is too old or dated in the future. The position is kept.",
          correction_refused: "The hub refused this correction. The position is kept.",
          config_changed: "The Station settings changed in the meantime. Reload the page and try again.",
          no_declared_position: "This receiver has no declared position in station.toml.",
          hub_unreachable: "The hub cannot be reached. The position is kept." }[code] ||
          "The Station could not complete the correction. Check the position before trying again.";
      },
      corrOkTitre: "Correction applied", corrErrTitre: "The correction was not applied",
      corrConnexion: "Sign in (Station password) to apply the correction.",
      relier: "Link to the hub (Settings › Pairing)",
      auto: "Standalone check",
      autoTxt: "The station computes its own position from the receiver code measurements, without corrections: metre-level precision. It compares it with the declared position to catch a gross error (typo, frame, wrong receiver). It is not a precise measurement: only the hub (PPP, network) measures to the centimetre.",
      autoEcart: function (d) { return "Offset east " + sg(d[0], 2, "en") + " · north " + sg(d[1], 2, "en") + " · up " + sg(d[2], 2, "en") + " m. "; }
    }
  };

  function sg(v, n, lg) { return (v >= 0 ? "+" : "−") + Vigie.nombre(Math.abs(v), lg, n); }
  // Mètres signés à 3 décimales (fmtM de l'ancienne page).
  function fm(v, lg) { return sg(v, 3, lg); }
  // Degrés à 8 décimales groupées par 3 (« 45,500 000 00° N »).
  function degres(v, pos, neg, lg) {
    var s = Math.abs(v).toFixed(8).split("."), dec = s[1].replace(/(\d{3})(?=\d)/g, "$1 ");
    return s[0] + (lg === "en" ? "." : ",") + dec + "° " + (v >= 0 ? pos : neg);
  }
  function metres(v, lg) { return Vigie.nombre(v, lg, 3) + " m"; }
  // Lambert-93 (IGN, ALG0003 et paramètres de la projection, ellipsoïde GRS80).
  function lambert93(lat, lon) {
    var e = 0.0818191910428158, n = 0.7256077650532670, C = 11754255.426096, xs = 700000, ys = 12655612.049876;
    var phi = lat * Math.PI / 180, lam = lon * Math.PI / 180, lam0 = 3 * Math.PI / 180, es = e * Math.sin(phi);
    var L = Math.log(Math.tan(Math.PI / 4 + phi / 2) * Math.pow((1 - es) / (1 + es), e / 2));
    var r = C * Math.exp(-n * L), g = n * (lam - lam0);
    return [xs + r * Math.sin(g), ys - r * Math.cos(g)];
  }
  function rgf93(frame) { return !!frame && /^(RGF93|ETRS89|ETRF)/i.test(String(frame).trim()); }

  function titreSec(t) { return '<div style="font-size:12.5px;color:var(--mut);margin:16px 0 4px">' + esc(t) + "</div>"; }

  function reference(lg, pos, precise) {
    var t = T[lg], decl = !!pos.declared, llh = Array.isArray(pos.llh) ? pos.llh : null, ecef = Array.isArray(pos.ecef) ? pos.ecef : null;
    var vis = decl && precise && llh;
    var val = function (f) { return !decl ? t.nonDecl : !precise ? t.connecte : f(); };
    var h = '<div style="display:flex;flex-direction:column;gap:6px">' + (decl ? E.chipc("ok", t.figee) : E.chipc("warn", t.nonDeclaree)) + "</div>";
    h += titreSec(t.repere(decl ? pos.frame : null));
    h += E.kv(t.lat, val(function () { return llh ? degres(llh[0], "N", "S", lg) : t.connecte; })) +
      E.kv(t.lon, val(function () { return llh ? degres(llh[1], "E", t.O, lg) : t.connecte; })) +
      E.kv(t.h, val(function () { return llh ? metres(llh[2], lg) : t.connecte; }));
    h += titreSec(t.l93);
    var l93 = vis && rgf93(pos.frame) ? lambert93(llh[0], llh[1]) : null;
    var l93v = function (k) { return function () { return l93 ? metres(l93[k], lg) : t.l93Non(pos.frame); }; };
    h += E.kv(t.est, val(l93v(0))) + E.kv(t.nord, val(l93v(1))) + E.kv(t.ngf, val(function () { return t.ngfNon; }));
    h += titreSec(t.ecef);
    h += ["X", "Y", "Z"].map(function (k, i) { return E.kv(k, val(function () { return ecef ? metres(ecef[i], lg) : t.connecte; })); }).join("");
    return E.card("pin", t.ref, "", h, "c5");
  }

  function bloc(lg, cle, etat, cls, o) {
    var b = T[lg].blocs[cle];
    var c = E.carte(lg, { icone: b.icone, titre: b.titre, vide: b.vide, fonction: b.fonction, reglage: b.fonction ? [b.reglage, o.adresse("reglages-donnees.html")] : null, raison: b.raison },
      etat, "etat-position.html");
    return '<section class="p ' + cls + '">' + c.tete + c.corps + "</section>";
  }

  // Aucune mesure du contrôle de position : la valeur du calcul autonome en mètres, sans courbe.
  function autoGrand(x) { return Math.hypot(x.enu_m[0], x.enu_m[1]) > AUTO_H || Math.abs(x.enu_m[2]) > AUTO_V; }
  function ecartAutonome(lg, x) {
    var t = T[lg], m = function (v) { return sg(v, 1, lg) + " m"; };
    return E.card("clock", t.ecart, t.autoSeul, para(t.autoSeul1) + para(t.autoSeul2) + (autoGrand(x) ? para(t.autoGrand, "var(--warnt)") : para(t.autoNormal)) + E.kv(t.autoDernier, E.date(x.t, lg) + " " + E.heureMinute(x.t)) +
      E.kv(t.Ee, m(x.enu_m[0])) + E.kv(t.N, m(x.enu_m[1])) + E.kv(t.U, m(x.enu_m[2])), "c7");
  }

  function ecart(lg, id, pg, now, o) {
    var t = T[lg], hist = pg.pilierH;
    if (!hist) { return bloc(lg, "ecart", "inconnu", "c7", o); }
    if (hist.enabled === false) { return bloc(lg, "ecart", "coupe", "c7", o); }
    var debut = now - 86400000, max = 0;
    var tous = (Array.isArray(hist.points) ? hist.points : []).filter(function (x) {
      return x.chain === id && Array.isArray(x.enu_m) && x.enu_m.length === 3 && x.enu_m.every(function (v) { return E.nb(v) !== null; }) && E.nb(x.t) !== null && x.t >= debut;
    }).sort(function (x, y) { return x.t - y.t; });
    // Deux précisions dans le même historique : seul le contrôle de position se trace en millimètres.
    var pts = tous.filter(function (x) { return x.src === "pilier"; }), auto = tous.filter(function (x) { return x.src === "spp"; });
    if (!pts.length) { return auto.length ? ecartAutonome(lg, auto[auto.length - 1]) : bloc(lg, "ecart", "vide", "c7", o); }
    var serie = function (k) {
      var prec = null;
      return pts.map(function (x) {
        var v = x.enu_m[k] * 1000, saut = prec !== null && x.t - prec > 15 * 60000;
        prec = x.t;
        max = Math.max(max, Math.abs(v));
        return [(x.t - debut) / 86400000, v, saut];
      });
    };
    var sN = serie(1), sE = serie(0), sU = serie(2);
    var lim = Math.max(15, Math.ceil(max / 5) * 5);
    var fin = pts[pts.length - 1], der = fin.enu_m, notes = [];
    if (now - fin.t > 15 * 60000) { notes.push(t.derniereMesure(E.date(fin.t, lg) + " " + E.heureMinute(fin.t))); }
    if (auto.length) { notes.push(t.autoNonTrace); }
    var da = auto[auto.length - 1], grand = da && da.t > fin.t && autoGrand(da);
    var hz = Math.round(Math.hypot(der[0], der[1]) * 1000), vt = Math.round(der[2] * 1000);
    var tuile = function (l, v) {
      return '<div style="padding:12px 14px;border-radius:12px;background:var(--p2)"><div style="font-size:12.5px;color:var(--mut)">' + esc(l) +
        '</div><div style="font-family:' + E.MONO + ';font-size:22px;font-weight:500">' + esc(v) + "</div></div>";
    };
    return E.card("clock", t.ecart, t.mm24, E.lineChart([{ nom: t.N, points: sN, col: "var(--G)", dash: "" }, { nom: t.Ee, points: sE, col: "var(--E)", dash: "7 4" },
      { nom: t.U, points: sU, col: "var(--B)", dash: "2 4" }], -lim, lim, 220, E.axe24(lg, now), ["+" + lim, "0", "-" + lim], t.aria) +
      '<div style="display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:10px;margin-top:16px">' +
      tuile(t.horiz, hz + " mm") + tuile(t.vert, (vt > 0 ? "+" : "") + vt + " mm") + tuile(t.alerte, SEUIL_H + " / " + SEUIL_V + " mm") + "</div>" +
      (notes.length ? '<div style="margin-top:14px">' + para(notes.join(" ")) + (grand ? para(t.autoGrand, "var(--warnt)") : "") + "</div>" : ""), "c7");
  }

  function historique(lg, id, pg, o) {
    var t = T[lg], r = pg.refs;
    if (!r || !Array.isArray(r.entries)) { return bloc(lg, "histo", "inconnu", "c12", o); }
    var e = r.entries.filter(function (x) { return x.chain === id; });
    if (!e.length) { return bloc(lg, "histo", "vide", "c12", o); }
    var rows = e.map(function (x) {
      var d = E.nb(x.t) === null ? t.enAttente : E.date(x.t, lg);
      return '<tr><td class="m">' + esc(d) + "</td><td>" + esc(x.origin || t.methodeInconnue) + '</td><td class="m">—</td><td>' + esc(x.current ? t.enService : t.remplacee) + "</td></tr>";
    });
    var non = moyNon(lg, id, pg);
    return E.card("retry", t.histo, "", E.tbl(t.cols, rows, 520) + '<div style="margin-top:14px">' +
      moyBouton(lg, non) + "</div>", "c12");
  }

  // ---- demande de nouvelle moyenne (GET /api/vigie/hub/moyenne : une entrée par liaison au hub)
  function lien(id, pg) {
    var l = pg.moyenne && Array.isArray(pg.moyenne.links) ? pg.moyenne.links : null;
    return l ? l.filter(function (x) { return x.pipeline === id; })[0] || null : undefined;
  }
  // Raison pour laquelle le bouton est éteint, ou null s'il est permis.
  function moyNon(lg, id, pg) {
    var t = T[lg], x = lien(id, pg);
    if (x === undefined) { return t.moyInconnu; }
    if (!x) { return t.moyNonHub; }
    if (!x.linked) { return t.moyNonRelie(x.state || "—"); }
    if (!(pg.position && pg.position.precise)) { return t.moyNonConnecte; }
    return null;
  }
  // Le bouton du dessin est dans l'historique de la référence ; sans historique (aucune référence
  // encore, ou fichier illisible), il est mis dans cette carte (partie ajoutée).
  function histoBouton(id, pg) {
    var r = pg.refs;
    return !!(r && Array.isArray(r.entries) && r.entries.some(function (x) { return x.chain === id; }));
  }
  function moyBouton(lg, non) {
    return E.btn(T[lg].moyenne, "retry", "ghost", null, " data-moyenne" + (non ? ' disabled title="' + esc(non) + '"' : ""));
  }
  function moyCarte(lg, id, pg) {
    var t = T[lg], x = lien(id, pg), non = moyNon(lg, id, pg), q = x && x.request, h = "";
    if (q && q.state) {
      var col = { pending: "var(--warnt)", accepted: "var(--okt)", refused: "var(--errt)" }[q.state] || "var(--ink2)";
      h += para(t.moyEtats[q.state] || String(q.state), col);
      h += E.kv(t.moyMotif, t.motifs[q.reason] || String(q.reason || "—"));
      if (q.comment) { h += E.kv(t.moyMot, q.comment); }
      if (q.requested_at_utc) { h += E.kv(t.moyDemandee, E.date(Date.parse(q.requested_at_utc), lg) + " " + E.heureSeconde(Date.parse(q.requested_at_utc))); }
      if (q.decided_at_utc) { h += E.kv(t.moyDecidee, E.date(Date.parse(q.decided_at_utc), lg) + " " + E.heureSeconde(Date.parse(q.decided_at_utc))); }
      if (q.state === "refused") { h += E.kv(t.moyRefus, q.refusal_reason || (pg.position && pg.position.precise ? t.moyRefusSans : t.moyRefusCache)); }
      if (E.nb(q.survey_id) !== null) { h += E.kv(t.moyLeve, t.moyLeveN(q.survey_id)); }
    } else {
      h += para(t.moyAucune);
    }
    if (x && x.error) { h += para(t.moyErreur(x.error), "var(--errt)"); }
    if (non) { h += para(non, "var(--mut)"); }
    if (!histoBouton(id, pg)) { h += '<div style="margin-top:14px">' + moyBouton(lg, non) + "</div>"; }
    // Ancre de « Voir la demande » (Accueil) : presentation.js ouvre le volet et y mène.
    return E.card("retry", t.moyTitre, "", h, "c6", ' id="demande-r' + (choix + 1) + '"');
  }

  function para(txt, col) { return '<p style="margin:0 0 8px;font-size:13.500px;line-height:1.55;color:' + (col || "var(--ink2)") + '">' + esc(txt) + "</p>"; }

  // ---- correction suggérée par le hub (ancienne page Rust : renderFix ; POST /api/correction/apply)
  // La liaison au hub de ce récepteur : celle qui le nomme, sinon la seule d'une station à un
  // récepteur (comme l'ancienne page).
  function hubDe(st, id) {
    var hs = Array.isArray(st.hubs) ? st.hubs : [];
    return hs.filter(function (h) { return h.pipeline === id; })[0] || ((st.pipelines || []).length < 2 ? st.hub || null : null);
  }
  // Écart suggéré tel que le hub l'a écrit (mètres, est/nord/haut) : c'est lui qui est envoyé.
  function suggestion(st, id) {
    var h = hubDe(st, id), r = h && h.resources && h.resources.position_check, pc = r && r.body;
    var d = pc && Array.isArray(pc.suggested_delta_enu_m) && pc.suggested_delta_enu_m.length === 3 &&
      pc.suggested_delta_enu_m.every(function (v) { return E.nb(v) !== null; }) ? pc.suggested_delta_enu_m : null;
    var notice = (st.hub_notices || []).find(function (x) { return x.chain === id && x.kind === "corrected"; });
    if (pc && (h.alignment_blocked || pc.suggested_delta_basis === "network+hub_reference" || (notice && !notice.align))) { return null; }
    return d ? { delta: d, base: pc.suggested_delta_basis, grand: !!(h.alignment_large || (notice && notice.large)),
      repere: h.alignment_frame_check || (notice && notice.frame_check ? { hub: notice.ref_frame } : null) } : null;
  }
  // Correction appliquée depuis moins de 30 min (journal corrections.jsonl de la Station).
  function recente(st, id) {
    return (Array.isArray(st.corrections) ? st.corrections : []).filter(function (c) {
      return c.pipeline === id && Date.now() - Date.parse(c.at_utc) < 30 * 60000;
    }).pop() || null;
  }
  function blocCorrection(lg, st, id, pos) {
    var t = T[lg], fait = recente(st, id), sug = suggestion(st, id);
    if (fait) {
      var q = Date.parse(fait.at_utc);
      return para(t.corrFaite(E.date(q, lg) + " " + E.heureSeconde(q), Array.isArray(fait.delta_enu_m) ? t.corrM(fait.delta_enu_m) : "—"), "var(--okt)") +
        para(t.corrFaiteSuite(fait.backup), "var(--mut)");
    }
    if (!sug) { return ""; }
    var h = para(t.suggere(t.corrM(sug.delta)) + (t.corrBase[sug.base] ? " " + t.corrBase[sug.base] + "." : ""), "var(--warnt)") + para(t.corrAide, "var(--mut)");
    var dejaEnvoyee = corr && corr.chaine === id && corr.ok;
    h += pos.declared === false ? para(t.corrSansDecl, "var(--mut)")
      : '<div style="margin-top:8px">' + E.btn(t.corrBouton, "check", "solid", "var(--ink)", ' data-corriger="' + esc(id) + '"' + (dejaEnvoyee ? " disabled" : "")) + "</div>";
    return h;
  }

  function ajouts(lg, pos, precise, id, pg, st, outils) {
    var t = T[lg], o = [];
    var h = "";
    if (!pos.declared) { h += para(t.pasDeclaree); }
    else {
      var ant = (pos.antenna || t.antenneNon) + (E.nb(pos.antenna_height_m) !== null ? t.hauteur(Vigie.nombre(pos.antenna_height_m, lg, 4)) : "");
      h += E.kv(t.repereK, pos.frame || t.repereNon) + E.kv(t.origine, pos.origin || t.origineNon) + E.kv(t.antenne, ant);
      h += para(t.point + " : " + (pos.convention || "—"));
      if (!precise) { h += '<div style="margin-top:8px">' + E.lienBtn(t.seConnecter, outils.connexion(), "user", null) + "</div>"; }
    }
    o.push(E.card("pin", t.declaree, "", h, "c6"));
    var hub = pos.hub, hh = "";
    if (!hub) { hh = para(t.hubNon); }
    else if (!(hub.methods || []).length) { hh = para(t.hubSans(hub.verdict)); }
    else {
      hh = hub.methods.map(function (mm) {
        var s = t.ecartHub(t.enu(mm.offset_enu_mm || [0, 0, 0])) + (E.nb(mm.sigma_u_mm) !== null ? t.sigma(Vigie.nombre(mm.sigma_u_mm, lg, 1)) : "");
        return E.kv(String(mm.label || mm.method || "") + (mm.status ? " (" + mm.status + ")" : ""), s);
      }).join("");
      if (hub.suggested_delta_enu_mm && !suggestion(st, id) && !recente(st, id)) {
        hh += para(t.suggere(t.enu(hub.suggested_delta_enu_mm)), "var(--warnt)");
        // Sans bouton, dire pourquoi. Pour les autres origines, l'avis en tête de page le dit déjà.
        var lien = hubDe(st, id), res = lien && lien.resources && lien.resources.position_check, base = res && res.body && res.body.suggested_delta_basis;
        if (base === "network" && lien.alignment_blocked) { hh += para(t.corrRefus[lien.alignment_frame_differs ? "frame_mismatch" : "correction_pending"], "var(--mut)"); }
      }
    }
    hh += blocCorrection(lg, st, id, pos);
    if (!hub && !hubDe(st, id)) { hh += '<div style="margin:4px 0 8px">' + E.lienBtn(t.relier, outils.adresse("reglages-appairage.html"), "hub", null) + "</div>"; }
    var a = pos.autonomous;
    hh += '<h3 style="margin:16px 0 6px;font-size:15px;font-weight:600">' + esc(t.auto) + "</h3>" +
      para((a && Array.isArray(a.median_enu_m) ? t.autoEcart(a.median_enu_m) : "") + t.autoTxt);
    o.push(E.card("hub", t.hub, "", hh, "c6"));
    o.push(moyCarte(lg, id, pg));
    return '<div class="g">' + o.join("") + "</div>";
  }

  function charger(api) {
    var lire = function (c) { return api(c).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); };
    return Promise.all([lire("/api/position"), lire("/api/pilier/history"), lire("/api/vigie/references"), lire("/api/vigie/hub/moyenne")])
      .then(function (r) { return { position: r[0], pilierH: r[1], refs: r[2], moyenne: r[3] }; });
  }

  function contenu(lg, d, o) {
    var t = T[lg], st = d.status || {}, pg = d.page || {}, chs = E.chaines(d, o), info = E.infos(d, o);
    if (Array.isArray(st.pipelines) && !chs.length) { return VigieVue.sansRecepteur(lg, t.titre); }
    if (choix >= chs.length) { choix = 0; }
    var p = chs[choix] || {}, id = p.id;
    var ps = pg.position && Array.isArray(pg.position.pipelines) ? pg.position.pipelines : [];
    var pos = ps.filter(function (x) { return x.id === id; })[0] || {};
    var precise = !!(pg.position && pg.position.precise);
    var now = E.nb(st.now_ms) || Date.now();
    var noms = chs.map(function (c, k) { return E.nomRx(c, info, k); });
    var html = E.pageHead(t.titre, t.intro, chs.length ? E.rxpick(lg, noms, choix) : "") + "\n" +
      '<div class="g">' + reference(lg, pos, precise) + ecart(lg, id, pg, now, o) + historique(lg, id, pg, o) + "</div>\n<!-- vigie:ajouts -->\n" +
      ajouts(lg, pos, precise, id, pg, st, o);
    return E.finir(html);
  }

  // ---- fenêtres (sans dessin : celles de la relance, page Liaisons)
  function chaineChoisie(d, o) { var chs = E.chaines(d, o); return (chs[choix] || chs[0] || {}).id; }
  function dlgHtml(lg, d, o) {
    var t = T[lg], pg = d.page || {}, id = chaineChoisie(d, o), x = lien(id, pg), non = moyNon(lg, id, pg);
    var fermer = function (solide) { return E.btn(t.fermer, null, solide ? "solid" : "ghost", solide ? "var(--ink)" : null, " data-fermer"); };
    if (fen === "verifier") { return AvisStation.suite(lg, d, id); }
    if (fen === "correction" || fen === "corr-attente") {
      var q = "<p>" + esc(t.corrQuestion(t.corrM(corr.delta), corr.chaine)) + "</p><p>" + esc(t.corrAide) + "</p>";
      if (corr.grand) { q += "<p>" + esc(AvisStation.tx("avis", lg)("corr_grand")) + "</p>"; }
      if (corr.repere) {
        q += "<p>" + esc(t.corrRepere(corr.repere.hub, corr.repere.station)) + '</p><label style="display:flex;align-items:center;gap:10px;min-height:44px;font-size:14px"><input type="checkbox" data-corr-repere' +
          (corr.verifie ? " checked" : "") + (fen === "corr-attente" ? " disabled" : "") + "><span>" + esc(t.corrRepereOui) + "</span></label>";
      }
      var oui = fen === "corr-attente" ? E.btn(t.corrEnCours, "retry", "solid", "var(--ink)", " data-corr-oui disabled")
        : E.btn(t.corrBouton, "check", "solid", "var(--ink)", " data-corr-oui" + (corr.repere && !corr.verifie ? " disabled" : ""));
      return E.fenetre(t.corrTitre, q, E.btn(t.annuler, null, "ghost", null, " data-fermer") + oui);
    }
    if (fen === "corr-resultat") {
      return corr && corr.ok ? E.resultat("ok", t.corrOkTitre, corr.texte, fermer(true)) : E.resultat("err", t.corrErrTitre, corr ? corr.texte : "", fermer(false));
    }
    if (fen === "moyenne" || fen === "attente") {
      // Aucune position déclarée : c'est une première mesure, pas une antenne déplacée.
      var premiere = (pg.position && pg.position.pipelines || []).some(function (y) { return y.id === id && y.declared === false; });
      var corps = "<p>" + esc(premiere ? t.dlgP1Premiere : t.dlgP1) + "</p><p>" + esc(t.dlgP2) + "</p>" + (non ? "<p>" + esc(non) + "</p>" : "") +
        (non === t.moyNonConnecte ? "<p>" + E.lienBtn(t.dlgConnexion, "connexion.html?retour=" + encodeURIComponent("etat-position.html#moyenne-r" + (choix + 1)), "user", null) + "</p>" : "") +
        '<div style="display:flex;flex-direction:column;gap:14px;margin-top:14px">' +
        E.champ("moy-motif", t.champMotif, MOTIFS.map(function (k) { return [k, t.motifs[k]]; }), saisie.motif || (premiere ? "other" : "antenna_moved"), fen === "attente" ? " disabled" : "") +
        '<div class="fd "><label for="moy-mot">' + esc(t.champMot) + '</label><input id="moy-mot" type="text" maxlength="280" autocomplete="off" aria-describedby="moy-moth"' +
        ' value="' + esc(saisie.mot) + '"' + (fen === "attente" ? " disabled" : "") + '><span class="hint" id="moy-moth">' + esc(t.aideMot) + "</span></div></div>";
      var go = fen === "attente" ? E.btn(t.enCours, "retry", "solid", "var(--ink)", " data-confirmer disabled") :
        E.btn(t.envoyer, "retry", "solid", "var(--ink)", " data-confirmer" + (non ? " disabled" : ""));
      return E.fenetre(t.dlgTitre, corps, E.btn(t.annuler, null, "ghost", null, " data-fermer") + go);
    }
    if (envoi && envoi.erreur !== undefined) { return E.resultat("err", t.errTitre, t.errTxt(envoi.erreur, envoi.attente), fermer(false)); }
    if (x && x.error) {
      return E.resultat("err", t.errTitre, t.errTxt(x.error, E.nb(x.retry_after_s)), fermer(false));
    }
    if (x && x.request && x.request.state === "pending") { return E.resultat("ok", t.okTitre, t.okTxt(envoi && envoi.remplace), fermer(true)); }
    return E.resultat("err", t.errTitre, t.errTxt(t.delai, null), fermer(false));
  }

  function montrer(main, d, o) {
    var app = main && main.parentNode;
    if (!app) { return; }
    var vieux = app.querySelector(".voile");
    if (vieux) { vieux.remove(); }
    if (!fen) { return; }
    app.insertAdjacentHTML("beforeend", E.finir(dlgHtml(o.langue(), d, o)));
    var v = app.querySelector(".voile");
    var fermer = function () {
      if (fen === "resultat") { saisie = { motif: null, mot: "" }; }
      if (fen === "correction" || fen === "corr-resultat") { if (corr && !corr.ok) { corr = null; } }
      fen = null; envoi = null; clearTimeout(minuterie);
      history.replaceState(null, "", location.pathname + location.search + (choix ? "#r" + (choix + 1) : ""));
      v.remove();
      var b = main.querySelector("[data-moyenne]");
      if (b) { b.focus(); }
      o.rafraichir();
    };
    v.querySelectorAll("[data-fermer]").forEach(function (b) { b.addEventListener("click", fermer); });
    v.addEventListener("keydown", function (ev) { if (ev.key === "Escape" && fen !== "attente" && fen !== "corr-attente") { fermer(); } });
    var ask = v.querySelector("[data-ask]");
    if (ask) { ask.focus(); ask.onclick = function () { fen = "moyenne"; saisie.motif = "antenna_moved"; montrer(main, d, o); }; }
    var oui = v.querySelector("[data-corr-oui]");
    var rep = v.querySelector("[data-corr-repere]");
    if (rep && fen === "correction") { rep.addEventListener("change", function () { corr.verifie = rep.checked; oui.disabled = !rep.checked; }); }
    if (oui && fen === "correction") {
      oui.addEventListener("click", function () {
        fen = "corr-attente";
        montrer(main, d, o);
        var lg = o.langue(), t = T[lg];
        o.api("/api/correction/apply", { methode: "POST", corps: corr.repere ? { pipeline: corr.chaine, delta_enu_m: corr.delta, frame_checked: true } : { pipeline: corr.chaine, delta_enu_m: corr.delta } }).then(function (r) {
          corr.ok = true; corr.texte = t.corrOk(r && r.declaration_id);
        }, function (e) {
          corr.ok = false;
          var c409 = e && e.statut === 409 ? e.code : "";
          if (c409 === "frame_unconfirmed" && !corr.repere) {
            // Repère devenu incertain depuis l'affichage : poser la question au lieu d'un refus.
            corr.repere = { hub: (e.corps || {}).hub_frame, station: corr.declare };
            corr.verifie = false;
            return true;
          }
          var message = e && e.message ? String(e.message) : "";
          // Au-delà de 5 m, recharger ne change rien : il faut une nouvelle mesure.
          var loin = c409 === "delta_mismatch" && corr.delta && Math.hypot(corr.delta[0], corr.delta[1], corr.delta[2]) > 5;
          corr.texte = loin ? t.corrLoin(message) : t.corrRefus[c409] ? t.corrRefus[c409] : e instanceof Vigie.Muet ? t.injoignable :
            e && e.statut === 401 ? t.corrConnexion : message ? t.corrAutre(e.code, message) : "";
        }).then(function (question) {
          fen = question ? "correction" : "corr-resultat";
          if (!question) history.replaceState(null, "", location.pathname + location.search + (choix ? "#r" + (choix + 1) : ""));
          montrer(main, d, o);
        });
      });
    }
    var sm = v.querySelector("#moy-motif"), sc = v.querySelector("#moy-mot");
    if (sm) { sm.addEventListener("change", function () { saisie.motif = sm.value; }); }
    if (sc) { sc.addEventListener("input", function () { saisie.mot = sc.value; }); }
    var go = v.querySelector("[data-confirmer]");
    if (go && fen === "moyenne") {
      go.addEventListener("click", function () {
        saisie.motif = sm.value; saisie.mot = sc.value;
        fen = "attente"; envoi = null;
        montrer(main, d, o);
        var corps = { pipeline: chaineChoisie(d, o), reason: saisie.motif };
        if (saisie.mot.trim()) { corps.comment = saisie.mot.trim(); }
        o.api("/api/vigie/hub/moyenne", { methode: "POST", corps: corps }).then(function (r) {
          envoi = { asked_ms: r && E.nb(r.asked_ms), fin: Date.now() + 15000 };
          suivre(main, d, o);
        }, function (e) {
          envoi = { erreur: e instanceof Vigie.Muet ? T[o.langue()].injoignable : e && e.message ? String(e.message) : "", attente: null };
          fen = "resultat";
          history.replaceState(null, "", "#moyenne-resultat");
          montrer(main, d, o);
        });
      });
    }
    var focus = v.querySelector("#moy-motif:not([disabled]), [data-confirmer]:not([disabled]), [data-corr-oui]:not([disabled]), [data-corr-repere], [data-fermer]");
    if (focus) { focus.focus(); }
  }

  // Attente de la réponse du hub : relecture de /api/vigie/hub/moyenne chaque seconde, 15 s au plus.
  function suivre(main, d, o) {
    clearTimeout(minuterie);
    o.api("/api/vigie/hub/moyenne").then(function (r) {
      var id = chaineChoisie(d, o);
      var x = r && Array.isArray(r.links) ? r.links.filter(function (y) { return y.pipeline === id; })[0] : null;
      var fini = x && !x.busy && E.nb(x.at_ms) !== null && (!envoi.asked_ms || x.at_ms >= envoi.asked_ms);
      if (!fini && Date.now() < envoi.fin) { minuterie = setTimeout(function () { suivre(main, d, o); }, 1000); return; }
      d.page = d.page || {};
      d.page.moyenne = r;
      envoi = fini ? null : { erreur: T[o.langue()].delai, attente: null };
      fen = "resultat";
      history.replaceState(null, "", "#moyenne-resultat");
      montrer(main, d, o);
      o.rafraichir();
    }, function () {
      if (Date.now() < envoi.fin) { minuterie = setTimeout(function () { suivre(main, d, o); }, 1000); return; }
      envoi = { erreur: T[o.langue()].delai, attente: null };
      fen = "resultat";
      montrer(main, d, o);
    });
  }

  function brancher(main, d, o) {
    if (!main) { return; }
    actualiser = o.rendre;
    var b = main.querySelector("[data-moyenne]");
    if (b) {
      b.addEventListener("click", function () {
        fen = "moyenne"; envoi = null;
        history.replaceState(null, "", "#moyenne");
        montrer(main, d, o);
      });
    }
    // Liaison par identifiant : le bouton porte sa chaîne ; l'écart est relu dans l'état à jour.
    main.querySelectorAll("[data-corriger]").forEach(function (bc) {
      bc.addEventListener("click", function () {
        var id = bc.getAttribute("data-corriger"), sug = suggestion(d.status || {}, id);
        if (!sug) { o.rafraichir(); return; }
        var decl = ((((d.page || {}).position || {}).pipelines || []).find(function (x) { return x.id === id; }) || {}).frame;
        corr = { chaine: id, delta: sug.delta, grand: sug.grand, ok: false, texte: "", declare: decl, repere: sug.repere && { hub: sug.repere.hub, station: decl }, verifie: false };
        fen = "correction";
        montrer(main, d, o);
      });
    });
    if (!fen && /^#correction-r[1-4]$/.test(location.hash)) {
      var btn = main.querySelector("[data-corriger]:not([disabled])");
      if (btn) { btn.click(); }
    }
    montrer(main, d, o);
    main.querySelectorAll("[data-rx]").forEach(function (el) {
      el.addEventListener("click", function (ev) {
        ev.preventDefault();
        choix = Number(el.getAttribute("data-rx")) || 0;
        history.replaceState(null, "", "#r" + (choix + 1));
        o.rendre();
      });
    });
  }

  Vigie.page({ onglet: "accueil.html", sous: "etat-position.html", titre: { fr: "Position", en: "Position" }, intervalle: 10000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

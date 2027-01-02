// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Réglages », sous-onglets « Récepteur 1 » à « Récepteur 4 »
// (reglages.html, reglages-r2.html, reglages-r3.html, reglages-r4.html : même script, le récepteur
// vient du nom de la page). Design : dessins reglages.html, reglages-r2.html, reglages-r3.html
// (générateur pages.py, reglages). Données : /api/settings (station.toml lu par la Station),
// /api/status (état des sorties), /api/vigie (libellés), /api/position, /api/antennes/liste (liste des
// antennes de l'IGS, si téléchargée). Écritures : barre « Enregistrer » (un seul envoi, un seul
// redémarrage) et formulaires de la partie ajoutée (fonctions de l'ancien écran : sorties,
// enregistrement complet, position, antenne, chaînes, récepteur).
/* global VigieVue, Vigie, VR, VigieCalcul */
(function () {
  "use strict";
  var esc = VR.esc;
  var BAUDS = [9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600];
  var rang = (function () { var m = /reglages-r(\d)\.html$/.exec(location.pathname); return m ? Number(m[1]) - 1 : 0; })();
  var page = rang ? "reglages-r" + (rang + 1) + ".html" : "reglages.html";
  var ouvert = null; // formulaire ouvert dans la partie ajoutée : "out:<index>", "add", "pos", "chaines", "rx"
  var saisieSortie = null; // propre au formulaire ouvert, jamais stockée dans le navigateur
  var essaiCaster = false;
  var envoi = false;
  var suivi = null; // relecture pendant la fermeture d'un fichier
  function destination() { return /^#(?:(messages|sortie)-(\d+)|ajouter|enregistrement|position)$/.exec(location.hash); }
  var cible = destination();
  var redessiner;
  window.addEventListener("hashchange", function () {
    cible = destination();
    if (cible && redessiner) { redessiner(); }
  });

  var T = {
    fr: {
      titre: "Réglages", h1: function (n) { return "Réglages du récepteur " + n; },
      sous: function (l, m, hub) { return l + (m ? ", " + m : "") + ". Réglages du récepteur" + (hub ? ", relié au Hub " + hub : "") + ". Comptez environ 10 s pour le redémarrage de la Station, nécessaire pour la plupart des réglages."; },
      pasDeRx: function (n) { return "La station n'a pas de récepteur " + n + "."; },
      nChg: function (n) { return n > 1 ? n + " changements non enregistrés" : "1 changement non enregistré"; },
      modifSortie: "Sortie non enregistrée",
      connexion: "Connexion au récepteur", usb: "branché en USB", serie: "branché sur le port série", tcp: "relié en TCP", autre: function (k) { return "entrée " + k; },
      dejaPris: "utilisé par", port: "Port série", tcpChoix: "— adresse TCP —", vitesse: "Vitesse (bauds)", adresse: "Ou adresse TCP", adresseHint: "Laissez vide pour un récepteur branché au boîtier.",
      ident: "Identifiant du récepteur", identHint: "Identifiant du récepteur : nom de la chaîne dans station.toml ; il ne se change pas ici.",
      sid: "Identifiant de station RTCM", sidHint: "De 0 à 4095, unique sur le réseau.", debit: "Débit des mesures", debitOpt: "réglé dans le récepteur",
      antenne: "Antenne", igs: "code IGS", type: "Type d'antenne IGS et radôme", typeHint: "Tel qu'écrit dans le fichier ANTEX de l'IGS.", serieAnt: "Numéro de série",
      hauteur: "Hauteur de l'ARP (m)", hauteurHint: function (av) { return "Mesurée du repère au bas de l'antenne." + (av !== null ? " Avant : " + av + "." : ""); },
      pcoN: "Centre de phase L1 : nord (mm)", pcoE: "est (mm)", pcoU: "haut (mm)",
      sorties: "Sorties", nSorties: function (n, k) { return n + (n > 1 ? " sorties, " : " sortie, ") + k + (k > 1 ? " actives" : " active"); },
      sortie: "Sortie", active: "activé", coupee: "coupé", modifier: function (x) { return "Modifier la sortie " + x; }, ajouter: "Ajouter une sortie",
      aucuneSortie: "Aucune sortie de diffusion : ajoutez un caster ou une sortie locale.",
      ntrip: function (v, tls, m) { return "NTRIP " + (v === 1 ? "1.0" : "2.0") + (tls ? " chiffré" : "") + " · point de montage " + m; },
      local: function (m) { return "caster local · point de montage " + m; }, tcpServeur: "TCP, réseau local", serieSortie: function (b) { return "port série, " + b + " bauds"; },
      rovers: function (n) { return n + (n > 1 ? " rovers" : " rover"); }, etat: { connected: "reliée", listening: "en écoute", writing: "écrit", connecting: "connexion…", retrying: "nouvel essai", error: "erreur", disabled: "coupée", idle: "en attente" },
      enreg: "Enregistrement", rinexF: "fichiers RINEX", rtcmF: "fichiers RTCM", aucunEnreg: "aucun enregistrement", format: "Format", rtcmBrut: "RTCM brut",
      enregMesures: "Enregistrer les mesures", enregArrete: "arrêté par vous", enregUnArrete: function (n) { return n + " arrêté par vous"; }, enregFin: function (n) { return n + " : arrêt en cours"; },
      enregMuet: "Le disque des enregistrements ne répond plus : les mesures attendent en mémoire. La diffusion continue.",
      enregOn: "En marche. Arrêter ferme le fichier en cours et garde tous les fichiers. La diffusion des corrections continue, sans redémarrage.",
      enregOff: function (j, depot, rinex) { return "Arrêté par vous. Aucun fichier n’est effacé, les réglages sont gardés. À la reprise, les fichiers de plus de " + j + " jours seront supprimés" + (depot ? " (sauf envoi en attente)" : "") + (rinex ? " et la suite ira dans un nouveau fichier." : " et la suite de l’heure ira dans le même fichier."); },
      ferme: { file: "Arrêt en cours. Le fichier en cours se ferme.", clock: "Arrêté par vous. Les dernières mesures attendent que l’heure de la Station soit sûre, puis seront publiées. Laissez la Station allumée jusque-là.", space: "Arrêté par vous. Plus de place : les dernières mesures sont gardées, mais pas encore publiées. Elles le seront dès que la place revient.", silent: "Arrêté par vous. Le disque des enregistrements ne répond plus : les dernières mesures attendent en mémoire et seront écrites dès son retour. Laissez la Station allumée jusque-là.", error: "Arrêté par vous. Le disque refuse l’écriture : le dernier fichier n’est pas publié. Ses mesures sont gardées sur le disque. Nouvel essai chaque minute.", unreadable: "Arrêté par vous. Le dernier fichier n’a pas pu être publié et ses mesures ne se lisent plus sur le disque. Vérifiez ce disque. Nouvel essai chaque minute." },
      enregPremier: function (n) { return "Les réglages ci-dessous sont ceux de " + n + "."; },
      pretVif: "Seul l’enregistrement change : la diffusion continue, sans redémarrage.", enregStop: "arrêt de l’enregistrement demandé, la diffusion continue", enregReprise: "l’enregistrement des mesures a repris",
      preparerEnreg: "Préparer l’enregistrement", enregBrouillon: "en attente de validation",
      decoupage: "Découpage", horaire: "toutes les heures", quotidien: "tous les jours", pas: "Pas", tout: "toutes les mesures",
      racTitre: "Raccourcir la durée ?", racOui: "Raccourcir et supprimer", racTexte: function (a, b, susp, depot) {
        return "Cet enregistrement garde aujourd’hui " + a + " jours. Ses fichiers de plus de " + b + " jours seront supprimés du boîtier" +
          (susp ? " à sa reprise (il est suspendu)" : "") + ", sans retour possible." +
          (depot ? " Les jours pas encore envoyés au dépôt sont gardés, sauf si vous avez choisi d’effacer les plus anciens quand la place manque." : ""); },
      repriseQ: "Reprendre l’enregistrement ?", repriseOui: "Reprendre et supprimer", repriseDetail: function (nom, j, n, depot) {
        return nom + ". La règle des " + j + " jours gardés s’applique de nouveau : " + (n === null ? "les fichiers plus vieux seront supprimés" : n > 1 ? n + " jours de fichiers plus vieux seront supprimés" : "1 jour de fichiers plus vieux sera supprimé") +
          " du boîtier." + (depot ? " Ce qui n’est pas encore envoyé au dépôt est gardé, sauf si vous avez choisi d’effacer les jours les plus anciens quand la place manque." : ""); },
      ailleurs: "Cet enregistrement a été remplacé entre-temps. Rien n’a été envoyé : relisez ses réglages, puis recommencez.",
      jours: "Jours gardés", joursHint: "De 1 à 3650 jours. Avec un dépôt, un jour jamais envoyé reste plus longtemps.", joursBad: function (v) { return v + " : de 1 à 3650 jours."; },
      controle: "Contrôle de la position", controleDepuis: "Contrôler la position de l'antenne depuis", pasControle: "ne pas contrôler",
      ecart: "Écart qui déclenche une alerte (mm)", ecartHint: "Écart d'alerte fixé par la station : 30 mm d'un coup (alerte critique) ; 15 mm en plan ou 25 mm en hauteur sur 10 min (avertissement).",
      enregistrer: "Enregistrer les changements", aucun: "Rien à enregistrer", annuler: "Annuler les changements", envoyer: "Enregistrer",
      dernier: function (j) { return j ? "Dernier changement enregistré : " + j + "." : "Aucun changement enregistré depuis la page."; },
      corriger: function (l) { return "Corrigez « " + l + " » avant d'enregistrer."; }, pret: "Les changements partent ensemble, la station redémarre une fois.",
      nombre: function (l) { return l + " : nombre attendu."; },
      // partie ajoutée
      plus: "Autres réglages du récepteur", msg: "Message",
      editTitre: function (x) { return "Sortie : " + x; }, addTitre: "Ajouter une sortie", addCaster: "Ajouter un caster", fermer: "Annuler", kind: "Sortie",
      kCaster: "caster NTRIP (Centipède, hub, autre)", kLocal: "caster NTRIP local (rovers du site)", kTcp: "serveur TCP (RTCM brut)", kSerie: "port série (radio, câble)",
      essayer: "Essayer la connexion", essai: "Essai en cours…", okCaster: "Connexion acceptée.",
      essaiErreur: "La connexion a échoué.", essaiChamps: "Indiquez le serveur, le point de montage et le mot de passe de la source.",
      provisoire: "Position approximative. Les rovers peuvent être décalés de plusieurs mètres.",
      sansBase: "La position de la base manque. Les rovers ne peuvent pas utiliser les corrections.",
      reglerPosition: "Régler la position",
      portInvalide: "Le port du caster doit être compris entre 1 et 65535.",
      mdpManque: "Il manque le mot de passe de la source. Il est donné par le caster que vous ajoutez. Ce n’est pas celui de votre connexion à la Station.",
      pcoNulle: function (v) { return "Cette antenne décale de " + v + " mm en hauteur la position envoyée aux casters en ADVNULLANTENNA. Si votre position vient d’un calcul fait avec ADVNULLANTENNA, videz le centre de phase L1."; },
      noteNulle: "Choix habituel de Centipède : la position déclarée part telle quelle. C’est juste si elle vient d’un calcul fait avec ADVNULLANTENNA. Sinon, renseignez le centre de phase L1 de l’antenne, pour éviter plusieurs centimètres d’erreur en hauteur.",
      raisonsCaster: { auth_refused: "Identifiants refusés.", not_found: "Point de montage introuvable.", conflict: "Point de montage déjà occupé.",
        timeout: "Le caster n'a pas répondu à temps.", network: "Le caster est injoignable.", caster_busy: "Un essai est déjà en cours." },
      hote: "Adresse du caster", portC: "Port", mp: "Point de montage", user: "Utilisateur", mdp: "Mot de passe de la source", mdpGarde: "inchangé si vide",
      version: "Version NTRIP", nom: "Nom court", tlsL: "TLS (chiffré)", oui: "oui", non: "non",
      envMsm: "Messages envoyés", envOrigine: "Flux d’origine", envCadence: "Cadence", envToutes: "Toutes les époques", envSeconde: "Une par seconde au plus",
      envRover: "Rover de contrôle", envRoverAide: "La Station relit son point de montage sans mot de passe et vérifie que ses trames y arrivent.",
      envDesc: "Description automatique du flux local", envDescAide: "La liste des flux décrit les messages réellement envoyés.",
      messages: "Messages RTCM", principe: "Cochez les messages que cette sortie peut transmettre si la Station les produit.",
      materiel: "Position et matériel", base: "Position de la base", hauteurMessage: "Position et hauteur d’antenne", equipement: "Antenne et récepteur",
      eph: "Éphémérides", autres: "Autres types", futurs: "Transmettre aussi les types non listés, y compris les nouveaux",
      numero: "Autre numéro (1 à 4095)", afficherType: "Afficher la case", invalide: "Indiquez un seul numéro entier de 1 à 4095.",
      aucunType: "Aucun type sélectionné. Une liste vide autorise tous les messages sauf exclusions. Cochez au moins un type ou confirmez ce choix.",
      tous: "Enregistrer tous les types sauf les exclusions existantes",
      conflit: "Certains types figurent aussi dans les exclusions. Ils restent bloqués tant que leur case est décochée.",
      manque: "1005 exclue de la sélection", sansPosition: "La 1006 est aussi exclue. Si le rover attend la position de la base, vérifiez ces deux cases.",
      annoncee: "Antenne présentée à ce caster", declaree: "antenne déclarée", nulle: "ADVNULLANTENNA (Centipède)",
      ecoute: "Adresse d'écoute", maxC: "Clients au plus", device: "Port série", baud: "Vitesse (bauds)",
      enregistrerSortie: "Enregistrer la sortie", ajouterSortie: "Ajouter la sortie", retirer: "Retirer la sortie", deplacer: "Déplacer vers", deplacerB: "Déplacer",
      couperRx: "Suspendre le récepteur", reprendreRx: "Reprendre le récepteur", retirerRx: "Retirer le récepteur",
      rxTitre: "Le récepteur", rxNote: function (s) { return s ? "Suspendu : il n'est plus lu et aucune sortie n'est alimentée ; tout reste dans station.toml." : "Suspendre arrête la lecture et les sorties de ce récepteur sans rien effacer. Retirer l'efface de station.toml (les fichiers de mots de passe restent)."; },
      confirmer: function (x) { return "Confirmer : " + x + " ?"; },
      posTitre: "Position de l'antenne", posNote: function (pos) { return pos; }, lat: "Latitude (°)", lon: "Longitude (°)", h: "Hauteur ellipsoïdale (m)", cadre: "Repère (ITRF2020, ETRF2000, RGF93…)", origine: "Origine (rapport IGN, calcul PPP…)",
      posEnr: "Enregistrer la position", posAucune: "Aucune position déclarée : celle que donne le récepteur est relayée telle quelle.",
      posInvalide: "Position illisible : latitude (−90 à 90), longitude (−180 à 180) et hauteur en mètres (−500 à 9000), en nombres. Rien n'a été envoyé.",
      posDisparu: "Ce récepteur n'est plus dans les réglages de la station. Rien n'a été envoyé : rechargez la page.",
      posQ: "Enregistrer cette position ?", posOui: "Enregistrer la position",
      posPremiere: "Aucune position n'était déclarée : c'est la première, il n'y a pas d'écart à comparer.",
      posAvant: function (x) { return "Position actuelle : " + x; }, posApres: function (x) { return "Nouvelle position : " + x; },
      posEcart: function (m, h) { return "Écart : " + m + " m à l'horizontale, " + h + " m en hauteur."; },
      posRepere: "Le repère change : l'écart compare les coordonnées telles quelles, sans conversion.",
      posOrigine: function (a, b) { return "Origine : " + (a || "aucune") + " → " + (b || "aucune"); },
      posRelance: "La station redémarre : la diffusion de tous ses récepteurs s'interrompt quelques secondes.",
      posDeclaree: function (llh, f) { return "Position déclarée : " + llh + (f ? " (" + f + ")" : "") + "."; }, posCache: "Position déclarée ; connectez-vous pour voir les coordonnées.",
      groupe: "Groupe d'antenne", groupeHint: "Même nom = même antenne (séparateur) : les récepteurs sont comparés et peuvent se compléter.", antEnr: "Enregistrer le groupe",
      chTitre: "Secours et complément", secours: "Secours : prend le relais si ce récepteur se tait", complete: "Complète les constellations manquantes",
      chNote: "Cochez les autres récepteurs. Le complément demande la même antenne (même groupe d'antenne).", chEnr: "Enregistrer",
      rienAChanger: "Rien à enregistrer : aucun changement, la station n'est pas redémarrée.", aucunAutre: "Aucun autre récepteur.",
      suspQ: "Suspendre ce récepteur ?", suspOui: "Suspendre",
      suspSecours: function (n) { return n + " n'aura plus ce secours"; }, suspComplete: function (n) { return n + " n'aura plus ce complément de constellations"; },
      suspMontage: function (n) { return "le montage " + n + " s'arrête"; }, suspControle: function (n) { return "la position de " + n + " n'est plus contrôlée"; },
      suspTexte: function (l) { return "Tant qu'il est suspendu : " + l + "."; }, listeIgs: function (n) { return n ? "Liste des antennes de l'IGS : " + n + " antennes." : "Liste des antennes de l'IGS non téléchargée (Réglages › Station) : saisie libre."; }
    },
    en: {
      titre: "Settings", h1: function (n) { return "Receiver " + n + " settings"; },
      sous: function (l, m, hub) { return l + (m ? ", " + m : "") + ". Receiver settings" + (hub ? ", linked to Hub " + hub : "") + ". Allow about 10 seconds for the Station to restart, needed for most settings."; },
      pasDeRx: function (n) { return "The station has no receiver " + n + "."; },
      nChg: function (n) { return n > 1 ? n + " unsaved changes" : "1 unsaved change"; },
      modifSortie: "Unsaved output",
      connexion: "Receiver connection", usb: "connected over USB", serie: "connected to the serial port", tcp: "linked over TCP", autre: function (k) { return k + " input"; },
      dejaPris: "used by", port: "Serial port", tcpChoix: "— TCP address —", vitesse: "Speed (baud)", adresse: "Or TCP address", adresseHint: "Leave empty for a receiver plugged into the unit.",
      ident: "Receiver ID", identHint: "Receiver ID: chain name in station.toml; it cannot be changed here.",
      sid: "RTCM station ID", sidHint: "0 to 4095, unique on the network.", debit: "Measurement rate", debitOpt: "set in the receiver",
      antenne: "Antenna", igs: "IGS code", type: "IGS antenna type and radome", typeHint: "As written in the IGS ANTEX file.", serieAnt: "Serial number",
      hauteur: "ARP height (m)", hauteurHint: function (av) { return "Measured from the marker to the antenna base." + (av !== null ? " Before: " + av + "." : ""); },
      pcoN: "L1 phase centre: north (mm)", pcoE: "east (mm)", pcoU: "up (mm)",
      sorties: "Outputs", nSorties: function (n, k) { return n + (n > 1 ? " outputs, " : " output, ") + k + " active"; },
      sortie: "Output", active: "on", coupee: "off", modifier: function (x) { return "Edit output " + x; }, ajouter: "Add an output",
      aucuneSortie: "No broadcast output: add a caster or a local output.",
      ntrip: function (v, tls, m) { return "NTRIP " + (v === 1 ? "1.0" : "2.0") + (tls ? " encrypted" : "") + " · mountpoint " + m; },
      local: function (m) { return "local caster · mountpoint " + m; }, tcpServeur: "TCP, local network", serieSortie: function (b) { return "serial port, " + b + " baud"; },
      rovers: function (n) { return n + (n === 1 ? " rover" : " rovers"); }, etat: { connected: "linked", listening: "listening", writing: "writing", connecting: "connecting…", retrying: "retrying", error: "error", disabled: "off", idle: "pending" },
      enreg: "Recording", rinexF: "RINEX files", rtcmF: "RTCM files", aucunEnreg: "no recording", format: "Format", rtcmBrut: "Raw RTCM",
      enregMesures: "Record measurements", enregArrete: "stopped by you", enregUnArrete: function (n) { return n + " stopped by you"; }, enregFin: function (n) { return n + ": stopping"; },
      enregMuet: "The recordings disk has stopped responding: the measurements are waiting in memory. Broadcasting continues.",
      enregOn: "On. Stopping closes the current file and keeps every file. Corrections keep being broadcast, with no restart.",
      enregOff: function (j, depot, rinex) { return "Stopped by you. No file is deleted and the settings are kept. When resumed, files older than " + j + " days will be deleted" + (depot ? " (except pending uploads)" : "") + (rinex ? " and recording continues in a new file." : " and the rest of the hour goes into the same file."); },
      ferme: { file: "Stopping. The current file is being closed.", clock: "Stopped by you. The latest measurements are waiting for a reliable Station time, then will be published. Leave the Station on until then.", space: "Stopped by you. No room left: the latest measurements are kept, but not published yet. They will be as soon as there is room again.", silent: "Stopped by you. The recordings disk has stopped responding: the latest measurements are waiting in memory and will be written as soon as it is back. Leave the Station on until then.", error: "Stopped by you. The disk refuses to be written: the last file is not published. Its measurements are kept on the disk. New attempt every minute.", unreadable: "Stopped by you. The last file could not be published and its measurements can no longer be read on the disk. Check that disk. New attempt every minute." },
      enregPremier: function (n) { return "The settings below are those of " + n + "."; },
      pretVif: "Only the recording changes: broadcasting continues, with no restart.", enregStop: "stop of the recording requested, broadcasting continues", enregReprise: "measurement recording has resumed",
      preparerEnreg: "Prepare recording", enregBrouillon: "pending confirmation",
      decoupage: "Split", horaire: "hourly", quotidien: "daily", pas: "Interval", tout: "every epoch",
      racTitre: "Shorten the period?", racOui: "Shorten and delete", racTexte: function (a, b, susp, depot) {
        return "This recording is kept " + a + " days today. Its files older than " + b + " days will be deleted from the box" +
          (susp ? " when it resumes (it is suspended)" : "") + " and cannot be recovered." +
          (depot ? " Days not yet uploaded are kept, unless you chose to delete the oldest ones when space runs out." : ""); },
      repriseQ: "Resume recording?", repriseOui: "Resume and delete", repriseDetail: function (nom, j, n, depot) {
        return nom + ". The " + j + "-day retention applies again: " + (n === null ? "older files" : n + " older day" + (n > 1 ? "s" : "") + " of files") + " will be deleted from the unit." +
          (depot ? " Files not yet uploaded are kept, unless you chose to delete the oldest days when space runs out." : ""); },
      ailleurs: "This recording was replaced in the meantime. Nothing was sent: check its settings, then try again.",
      jours: "Days kept", joursHint: "1 to 3650 days. With a storage destination, a day never uploaded is kept longer.", joursBad: function (v) { return v + ": 1 to 3650 days."; },
      controle: "Position check", controleDepuis: "Check the antenna position against", pasControle: "do not check",
      ecart: "Offset that triggers an alert (mm)", ecartHint: "Alert offset set by the station: 30 mm at once (critical alert); 15 mm horizontally or 25 mm vertically over 10 min (warning).",
      enregistrer: "Save changes", aucun: "Nothing to save", annuler: "Discard changes", envoyer: "Save",
      dernier: function (j) { return j ? "Last saved change: " + j + "." : "No change saved from the page."; },
      corriger: function (l) { return "Fix “" + l + "” before saving."; }, pret: "The changes are sent together; the station restarts once.",
      nombre: function (l) { return l + ": a number is expected."; },
      plus: "Other receiver settings", msg: "Message",
      editTitre: function (x) { return "Output: " + x; }, addTitre: "Add an output", addCaster: "Add a caster", fermer: "Cancel", kind: "Output",
      essayer: "Test connection", essai: "Testing connection…", okCaster: "Connection accepted.",
      essaiErreur: "Connection failed.", essaiChamps: "Enter the server, mountpoint and source password.",
      provisoire: "Approximate position. Rover positions may be off by several metres.",
      sansBase: "The base position is missing. Rovers cannot use the corrections.",
      reglerPosition: "Set the position",
      portInvalide: "The caster port must be between 1 and 65535.",
      mdpManque: "The source password is missing. It is given by the caster you are adding. It is not the one you use to sign in to the Station.",
      pcoNulle: function (v) { return "This antenna shifts by " + v + " mm in height the position sent to the casters using ADVNULLANTENNA. If your position comes from a computation made with ADVNULLANTENNA, clear the L1 phase centre."; },
      noteNulle: "Usual choice for Centipède: the declared position is sent as it is. This is right if it comes from a computation made with ADVNULLANTENNA. Otherwise, enter the L1 phase centre of the antenna, to avoid an error of several centimetres in height.",
      raisonsCaster: { auth_refused: "Credentials refused.", not_found: "Mountpoint not found.", conflict: "Mountpoint already in use.",
        timeout: "The caster did not reply in time.", network: "The caster could not be reached.", caster_busy: "A test is already running." },
      kCaster: "NTRIP caster (Centipède, hub, other)", kLocal: "local NTRIP caster (on-site rovers)", kTcp: "TCP server (raw RTCM)", kSerie: "serial port (radio, cable)",
      hote: "Caster address", portC: "Port", mp: "Mountpoint", user: "User", mdp: "Source password", mdpGarde: "unchanged if empty",
      version: "NTRIP version", nom: "Short name", tlsL: "TLS (encrypted)", oui: "yes", non: "no",
      envMsm: "Messages sent", envOrigine: "Original stream", envCadence: "Rate", envToutes: "Every epoch", envSeconde: "At most one per second",
      envRover: "Check rover", envRoverAide: "The Station reads its mount point back without a password and checks that its frames arrive.",
      envDesc: "Automatic description of the local stream", envDescAide: "The source table describes the messages actually sent.",
      messages: "RTCM messages", principe: "Select the messages this output can forward if the Station produces them.",
      materiel: "Position and equipment", base: "Base position", hauteurMessage: "Position and antenna height", equipement: "Antenna and receiver",
      eph: "Ephemerides", autres: "Other types", futurs: "Also forward unlisted types, including new ones",
      numero: "Other number (1 to 4095)", afficherType: "Show checkbox", invalide: "Enter one whole number between 1 and 4095.",
      aucunType: "No type selected. An empty list allows all messages except exclusions. Select at least one type or confirm this choice.",
      tous: "Save all types except existing exclusions",
      conflit: "Some selected types also appear in the exclusions. They remain blocked while unchecked.",
      manque: "1005 excluded by selection", sansPosition: "1006 is also excluded. If the rover needs the base position, review these two checkboxes.",
      annoncee: "Antenna announced to this caster", declaree: "declared antenna", nulle: "ADVNULLANTENNA (Centipède)",
      ecoute: "Listen address", maxC: "Clients at most", device: "Serial port", baud: "Speed (baud)",
      enregistrerSortie: "Save the output", ajouterSortie: "Add the output", retirer: "Remove the output", deplacer: "Move to", deplacerB: "Move",
      couperRx: "Suspend the receiver", reprendreRx: "Resume the receiver", retirerRx: "Remove the receiver",
      rxTitre: "The receiver", rxNote: function (s) { return s ? "Suspended: it is no longer read and no output is fed; everything stays in station.toml." : "Suspend stops reading this receiver and its outputs without erasing anything. Remove erases it from station.toml (password files stay)."; },
      confirmer: function (x) { return "Confirm: " + x + "?"; },
      posTitre: "Antenna position", posNote: function (pos) { return pos; }, lat: "Latitude (°)", lon: "Longitude (°)", h: "Ellipsoidal height (m)", cadre: "Frame (ITRF2020, ETRF2000, RGF93…)", origine: "Origin (IGN report, PPP solution…)",
      posEnr: "Save the position", posAucune: "No declared position: the receiver's own position is relayed as is.",
      posInvalide: "Unreadable position: latitude (−90 to 90), longitude (−180 to 180) and height in metres (−500 to 9000), as numbers. Nothing was sent.",
      posDisparu: "This receiver is no longer in the station settings. Nothing was sent: reload the page.",
      posQ: "Save this position?", posOui: "Save the position",
      posPremiere: "No position was declared: this is the first one, there is no offset to compare.",
      posAvant: function (x) { return "Current position: " + x; }, posApres: function (x) { return "New position: " + x; },
      posEcart: function (m, h) { return "Offset: " + m + " m horizontally, " + h + " m in height."; },
      posRepere: "The frame changes: the offset compares the coordinates as they are, without conversion.",
      posOrigine: function (a, b) { return "Origin: " + (a || "none") + " → " + (b || "none"); },
      posRelance: "The station restarts: broadcasting from all its receivers stops for a few seconds.",
      posDeclaree: function (llh, f) { return "Declared position: " + llh + (f ? " (" + f + ")" : "") + "."; }, posCache: "Position declared; sign in to see the coordinates.",
      groupe: "Antenna group", groupeHint: "Same name = same antenna (splitter): receivers are compared and can complete each other.", antEnr: "Save the group",
      chTitre: "Backup and completion", secours: "Backup: takes over if this receiver goes silent", complete: "Completes the missing constellations",
      chNote: "Tick the other receivers. Completion needs the same antenna (same antenna group).", chEnr: "Save",
      rienAChanger: "Nothing to save: no change, the station is not restarted.", aucunAutre: "No other receiver.",
      suspQ: "Suspend this receiver?", suspOui: "Suspend",
      suspSecours: function (n) { return n + " will have no backup from it"; }, suspComplete: function (n) { return n + " will no longer be completed by it"; },
      suspMontage: function (n) { return "setup " + n + " stops"; }, suspControle: function (n) { return "the position of " + n + " is no longer checked"; },
      suspTexte: function (l) { return "While it is suspended: " + l + "."; }, listeIgs: function (n) { return n ? "IGS antenna list: " + n + " antennas." : "IGS antenna list not downloaded (Settings › Station): free entry."; }
    }
  };

  // ---- lecture
  function rxDe(d) {
    var l = VR.recepteurs(d.page.set);
    return l[rang] || null;
  }
  function entree(q) { return (q.inputs || []).filter(function (i) { return i.role !== "chain"; })[0] || (q.inputs || [])[0] || null; }
  function statutSortie(d, q, i) {
    var s = (d.status && d.status.pipelines || []).filter(function (x) { return x.id === q.id; })[0];
    return s && s.outputs ? s.outputs[i] : null;
  }
  function diffusion(o) { return o.kind === "ntrip" || o.kind === "ntrip_caster" || o.kind === "tcp_server" || o.kind === "serial"; }
  function enregistrements(q) { return (q.outputs || []).filter(function (o) { return o.kind === "rinex" || o.kind === "file"; }); }
  function enregistrement(q) { return enregistrements(q)[0] || null; }
  // Rien d'autre que l'arrêt ou la reprise d'enregistrements : la Station l'applique sans redémarrer.
  function sansRelance(q, c) {
    return c.length > 0 && c.every(function (x) { return x.op === "output_enable" && enregistrements(q).some(function (o) { return o.index === x.index; }); });
  }
  function nomSortie(o) {
    return o.kind === "ntrip" ? o.mountpoint + " · R" + (rang + 1) : o.kind === "serial" ? o.device : o.listen || o.label;
  }
  function detailSortie(t, o) {
    return o.kind === "ntrip" ? t.ntrip(o.version, o.tls, o.mountpoint) + " · " + o.host + ":" + o.port : o.kind === "ntrip_caster" ? t.local(o.mountpoint)
      : o.kind === "tcp_server" ? t.tcpServeur : o.kind === "serial" ? t.serieSortie(o.baud) : o.label;
  }

  // ---- champs du dessin (clés du brouillon : "<chaîne>:<champ>")
  function avecValeur(liste, v, unite) {
    var s = String(v);
    if (!s || liste.some(function (op) { return String(op[0]) === s; })) { return liste; }
    return [[s, s + unite]].concat(liste);
  }
  function champsConnexion(t, d, q, k) {
    var e = entree(q) || {}, serial = e.kind === "serial", tcp = e.kind === "tcp", modif = !serial && !tcp;
    var ports = (d.page.set.ports || []).map(function (p) { return p.path; });
    var dev = VR.val(k + "device", serial ? e.device : "");
    if (dev && ports.indexOf(dev) < 0) { ports.unshift(dev); }
    // le choix « adresse TCP » n'est montré que pour une entrée TCP (sans port) ; pour passer en TCP,
    // il suffit de remplir « Ou adresse TCP » (changements).
    var opts = ports.map(function (p) {
      var pris = (d.page.set.pipelines || []).find(function (autre) {
        return autre.enabled !== false && (autre.inputs || []).some(function (i) {
          return i.kind === "serial" && i.device === p && (autre.id !== q.id || i !== e);
        });
      });
      return [p, pris ? p + " · " + t.dejaPris + " " + pris.id : p];
    }).concat(dev ? [] : [["", t.tcpChoix]]);
    var baud = VR.val(k + "baud", serial ? String(e.baud || 115200) : "");
    var sid = q.station && q.station.station_id !== null && q.station.station_id !== undefined ? String(q.station.station_id) : "";
    var sidv = VR.val(k + "station_id", sid), sidn = VR.lireNombre(sidv);
    var sidBad = !VR.vide(sidv) && !(sidn !== null && sidn >= 0 && sidn <= 4095 && Math.floor(sidn) === sidn);
    return [
      VR.fd({ label: t.port, ctl: "select", value: dev, options: opts, k: k + "device", mod: VR.modifie(k + "device", serial ? e.device : ""), ro: modif }),
      VR.fd({ label: t.vitesse, ctl: "select", value: baud, options: avecValeur((serial ? [] : [["", "—"]]).concat(BAUDS.map(function (b) { return [String(b), String(b)]; })), baud, ""), k: k + "baud", mod: VR.modifie(k + "baud", serial ? String(e.baud || 115200) : ""), ro: !serial }),
      VR.fd({ label: t.adresse, value: VR.val(k + "address", tcp ? e.address : ""), k: k + "address", hint: t.adresseHint, mod: VR.modifie(k + "address", tcp ? e.address : ""), ro: modif }),
      VR.fd({ label: t.ident, value: q.id, ro: true }),
      VR.fd({ label: t.sid, value: sidv, k: k + "station_id", hint: sidBad ? t.sidHint : t.sidHint, bad: sidBad, mod: VR.modifie(k + "station_id", sid) }),
      VR.fd({ label: t.debit, ctl: "select", value: "", options: [["", t.debitOpt]], ro: true })
    ].join("");
  }
  function champsAntenne(t, lg, q, k, err) {
    var st = q.station || {}, pco = st.pco_l1_neu_mm || [null, null, null];
    var h0 = st.antenna_height_m === null || st.antenna_height_m === undefined ? "" : VR.num(st.antenna_height_m, lg);
    var f = function (key, label, reel, hint, cls) {
      var v = VR.val(k + key, reel), bad = err[k + key];
      return VR.fd({ label: label, value: v, k: k + key, hint: bad || hint, bad: !!bad, mod: VR.modifie(k + key, reel), attrs: cls || "" });
    };
    // Centre de phase changé : il s'ajoute à la position déclarée des sorties en ADVNULLANTENNA.
    var haut0 = pco[2] === null || pco[2] === undefined ? "" : VR.num(pco[2], lg), haut = VR.lireNombre(VR.val(k + "pco_u", haut0));
    var avis = VR.modifie(k + "pco_u", haut0) && Number.isFinite(haut) && haut !== 0 && st.has_position &&
      (q.outputs || []).some(function (x) { return x.kind === "ntrip" && x.antenna === "null"; }) ?
      '<p data-pco-nulle role="note" style="margin:14px 0 0;padding:10px 14px;border:1px solid var(--warn);border-radius:10px;font-size:14px;line-height:1.55;color:var(--ink)">' +
        esc(t.pcoNulle(VR.num(haut, lg))) + "</p>" : "";
    return '<div class="fg fg3">' + [
      f("antenna", t.type, st.antenna || "", t.typeHint, ' list="antennes-igs" autocomplete="off"'),
      f("antenna_serial", t.serieAnt, st.antenna_serial || ""),
      f("antenna_height_m", t.hauteur, h0, t.hauteurHint(VR.modifie(k + "antenna_height_m", h0) && h0 !== "" ? h0 : null)),
      f("pco_n", t.pcoN, pco[0] === null || pco[0] === undefined ? "" : VR.num(pco[0], lg)),
      f("pco_e", t.pcoE, pco[1] === null || pco[1] === undefined ? "" : VR.num(pco[1], lg)),
      f("pco_u", t.pcoU, haut0)
    ].join("") + "</div>" + avis;
  }
  function ligneSortie(t, d, q, o, premier) {
    var k = q.id + ":out" + o.index, on = String(VR.val(k, o.enabled !== false)) === "true";
    var s = statutSortie(d, q, o.index), droite;
    if (!on) { droite = t.etat.disabled; } else if (s && (o.kind === "ntrip_caster" || o.kind === "tcp_server")) { droite = t.rovers(s.clients || 0); } else { droite = s ? (t.etat[s.state] || s.state) : "—"; }
    return '<div style="display:flex;align-items:center;gap:14px;padding:14px 0;border-top:' + (premier ? "0" : "1px solid var(--line)") + ';flex-wrap:wrap">\n' +
      VR.sw(on, (o.kind === "ntrip" ? nomSortie(o) : t.sortie) + " : " + (on ? t.active : t.coupee), ' data-sortie="' + o.index + '"') +
      '<div style="flex:1 1 220px;min-width:0"><div style="font:500 14.5px ' + VR.MONO + ';color:var(--ink);overflow-wrap:anywhere">' + esc(nomSortie(o)) + "</div>\n" +
      '<div style="font-size:13px;color:var(--mut);overflow-wrap:anywhere">' + esc(detailSortie(t, o)) + "</div></div>\n" +
      '<span style="font-size:13px;color:var(--ink2)">' + esc(droite) + '</span><button type="button" class="ib" data-edit="' + o.index + '" aria-label="' + esc(t.modifier(nomSortie(o))) + '">' +
      VR.ico("sliders", 18) + "</button></div>";
  }
  // Le premier rapport de position utilise un fichier RINEX quotidien au pas de 30 s.
  // Une sortie déjà réglée garde ses propres valeurs.
  function valeursEnreg(q, rec) {
    var r = rec || {}, rapport = !rec && !(q.station && q.station.has_position);
    return {
      format: rec && rec.kind !== "rinex" ? "rtcm" : r.version || (rapport ? "3.04" : "4.02"),
      periode: r.period || (rapport ? "daily" : "hourly"),
      pas: String(r.interval_s == null ? (rapport ? 30 : 1) : r.interval_s),
      jours: String(r.keep_days || 30)
    };
  }
  function memeFormat(l, o) { return l.filter(function (x) { return x.kind === o.kind; }).length > 1; }
  // Carte repliée : les enregistrements en marche, puis ceux arrêtés par l'utilisateur.
  function resumeEnreg(t, q, d) {
    var l = enregistrements(q), marche = [], arret = [], ferme = false;
    l.forEach(function (o) {
      var arrete = o.enabled === false, fin = arrete && (statutSortie(d, q, o.index) || {}).stopping === "file", m = arrete ? (fin ? t.enregFin : t.enregUnArrete)((o.kind === "rinex" ? "RINEX" : t.rtcmBrut) +
        (memeFormat(l, o) ? " (" + o.dir + ")" : "")) : o.kind === "rinex" ? t.rinexF : t.rtcmF;
      ferme = ferme || fin;
      if (!arrete && marche.indexOf(m) < 0) { marche.push(m); }
      if (arrete) { arret.push(m); }
    });
    return marche.length || ferme ? marche.concat(arret).join(" · ") : t.enregArrete;
  }
  // Un interrupteur par enregistrement (RINEX, RTCM brut), comme les autres sorties.
  function interrupteursEnreg(t, q, k, d) {
    var l = enregistrements(q), nom = function (o) { return (o.kind === "rinex" ? "RINEX" : t.rtcmBrut) + (memeFormat(l, o) ? " · " + o.dir : ""); };
    return l.map(function (o, i) {
      var on = String(VR.val(k + "out" + o.index, o.enabled !== false)) === "true", titre = t.enregMesures + (l.length > 1 ? " · " + nom(o) : "");
      var fin = o.enabled === false && t.ferme[(statutSortie(d, q, o.index) || {}).stopping]; // arrêt pas encore fini
      var off = t.enregOff(o.keep_days, !!(o.push || o.push_masked), o.kind === "rinex");
      return VR.swRow(titre, on ? (o.enabled !== false && (statutSortie(d, q, o.index) || {}).disk_silent ? t.enregMuet : t.enregOn) : fin ? fin + off.replace(/^[^.]*[.]/, "") : off, VR.sw(on, titre, ' data-enreg="' + o.index + '"')).replace("border-top:1px", "border-top:" + (i ? "1px" : "0"));
    }).join("") + (l.length > 1 ? VR.p(t.enregPremier(nom(l[0])), "margin:0 0 14px;font-size:13.5px;color:var(--ink2)") : "");
  }
  function champsEnreg(t, lg, q, k, rec, err, d) {
    var def = valeursEnreg(q, rec), fmt0 = def.format, per0 = def.periode, int0 = def.pas;
    var j0 = def.jours, jv = VR.val(k + "keep_days", j0);
    var perOpts = [["hourly", t.horaire], ["daily", t.quotidien]];
    return interrupteursEnreg(t, q, k, d) + '<div class="fg fg2">' + [
      VR.fd({ label: t.format, ctl: "select", value: VR.val(k + "format", fmt0), options: [["3.04", "RINEX 3.04"], ["3.05", "RINEX 3.05"], ["4.02", "RINEX 4.02"], ["rtcm", t.rtcmBrut]], k: k + "format", mod: VR.modifie(k + "format", fmt0) }),
      VR.fd({ label: t.decoupage, ctl: "select", value: VR.val(k + "period", per0), options: perOpts, k: k + "period", mod: VR.modifie(k + "period", per0) }),
      VR.fd({ label: t.pas, ctl: "select", value: VR.val(k + "interval_s", int0), options: avecValeur([["1", "1 s"], ["5", "5 s"], ["15", "15 s"], ["30", "30 s"], ["0", t.tout]], VR.val(k + "interval_s", int0), " s"), k: k + "interval_s", mod: VR.modifie(k + "interval_s", int0) }),
      VR.fd({ label: t.jours, value: jv, k: k + "keep_days", hint: err[k + "keep_days"] || t.joursHint, bad: !!err[k + "keep_days"], mod: VR.modifie(k + "keep_days", j0) })
    ].join("") + "</div>";
  }

  // ---- changements du brouillon pour ce récepteur ; erreurs de saisie par clé
  function verifier(t, lg, q) {
    var k = q.id + ":", err = {}, lab = {};
    var nombre = function (key, label, min, max, entier) {
      if (!Object.prototype.hasOwnProperty.call(VR.brouillon, k + key)) { return; }
      var v = VR.brouillon[k + key];
      if (VR.vide(v)) { return; }
      var n = VR.lireNombre(v);
      if (n === null || (min !== null && n < min) || (max !== null && n > max) || (entier && Math.floor(n) !== n)) { err[k + key] = key === "keep_days" ? t.joursBad(v) : t.nombre(label); lab[k + key] = label; }
    };
    nombre("station_id", t.sid, 0, 4095, true);
    nombre("antenna_height_m", t.hauteur, 0, 100, false);
    nombre("pco_n", t.pcoN, -1000, 1000, false);
    nombre("pco_e", t.pcoE, -1000, 1000, false);
    nombre("pco_u", t.pcoU, -1000, 1000, false);
    var st = q.station || {}, avant = st.pco_l1_neu_mm || [];
    var axes = ["pco_n", "pco_e", "pco_u"];
    var vides = axes.filter(function (x, i) { return VR.vide(VR.val(k + x, avant[i])); });
    if (vides.length && vides.length < 3) {
      vides.forEach(function (x) {
        err[k + x] = lg === "fr" ? "Renseignez les trois décalages ou videz-les ensemble." :
          "Enter all three offsets or clear all three.";
        lab[k + x] = { pco_n: t.pcoN, pco_e: t.pcoE, pco_u: t.pcoU }[x];
      });
    }
    nombre("keep_days", t.jours, 1, 3650, true);
    if (Object.prototype.hasOwnProperty.call(VR.brouillon, k + "keep_days") && VR.vide(VR.brouillon[k + "keep_days"])) { err[k + "keep_days"] = t.joursBad("—"); lab[k + "keep_days"] = t.jours; }
    return { err: err, lab: lab };
  }
  function changements(lg, d, q) {
    var k = q.id + ":", b = VR.brouillon, c = [], e = entree(q) || {}, ei = (q.inputs || []).indexOf(e);
    var has = function (x) { return Object.prototype.hasOwnProperty.call(b, k + x); };
    var mod = function (x, reel) { return VR.modifie(k + x, reel); };
    // connexion
    var serial = e.kind === "serial", tcp = e.kind === "tcp";
    if (serial || tcp) {
      var dev = has("device") ? b[k + "device"] : (serial ? e.device : ""), adr = has("address") ? String(b[k + "address"]).trim() : (tcp ? e.address : "");
      if (mod("device", serial ? e.device : "") && dev) { c.push({ op: "input_set", pipeline: q.id, index: ei, device: dev }); }
      else if ((mod("address", tcp ? e.address : "") || (mod("device", serial ? e.device : "") && !dev)) && adr) { c.push({ op: "input_set", pipeline: q.id, index: ei, address: adr }); }
      if (serial && mod("baud", String(e.baud || 115200)) && b[k + "baud"]) { c.push({ op: "input_baud", pipeline: q.id, index: ei, baud: Number(b[k + "baud"]) }); }
    }
    var st = q.station || {};
    var sid = st.station_id === null || st.station_id === undefined ? "" : String(st.station_id);
    if (mod("station_id", sid) && !VR.vide(b[k + "station_id"])) { c.push({ op: "station_id_set", pipeline: q.id, station_id: Number(VR.lireNombre(b[k + "station_id"])) }); }
    // antenne (antenna_set remplace les champs donnés ; les autres sont repris tels quels)
    var pco = st.pco_l1_neu_mm || [null, null, null];
    var reel = { antenna: st.antenna || "", antenna_serial: st.antenna_serial || "", antenna_height_m: st.antenna_height_m === null || st.antenna_height_m === undefined ? "" : VR.num(st.antenna_height_m, lg),
      pco_n: pco[0] === null || pco[0] === undefined ? "" : VR.num(pco[0], lg), pco_e: pco[1] === null || pco[1] === undefined ? "" : VR.num(pco[1], lg), pco_u: pco[2] === null || pco[2] === undefined ? "" : VR.num(pco[2], lg) };
    if (Object.keys(reel).some(function (x) { return mod(x, reel[x]); })) {
      var v = function (x) { return has(x) ? b[k + x] : reel[x]; };
      var ch = { op: "antenna_set", pipeline: q.id, antenna: VR.txt(v("antenna")), antenna_serial: VR.txt(v("antenna_serial")),
        antenna_height_m: VR.lireNombre(v("antenna_height_m")), antenna_group: st.antenna_group || null };
      var n = [VR.lireNombre(v("pco_n")), VR.lireNombre(v("pco_e")), VR.lireNombre(v("pco_u"))];
      ch.pco_l1_neu_mm = n.every(function (x) { return x !== null; }) ? n : null;
      c.push(ch);
    }
    // sorties
    (q.outputs || []).forEach(function (o) {
      var key = "out" + o.index;
      if (has(key) && String(b[k + key]) !== String(o.enabled !== false)) { c.push({ op: "output_enable", pipeline: q.id, index: o.index, enabled: String(b[k + key]) === "true" }); }
    });
    // enregistrement (recording_set remplace la sortie : dossier, marqueur, envoi et compression repris)
    var rec = enregistrement(q), r = rec || {};
    var def = valeursEnreg(q, rec), fmt0 = def.format, per0 = def.periode, int0 = def.pas, j0 = def.jours;
    if ((!rec && has("nouvelEnreg")) || mod("format", fmt0) || mod("period", per0) || mod("interval_s", int0) || mod("keep_days", j0)) {
      var fmt = has("format") ? b[k + "format"] : fmt0;
      var rc = { op: "recording_set", pipeline: q.id, kind: fmt === "rtcm" ? "rtcm" : "rinex", version: fmt === "rtcm" ? "4.02" : fmt,
        period: has("period") ? b[k + "period"] : per0, interval_s: Number(has("interval_s") ? b[k + "interval_s"] : int0),
        keep_days: Number(VR.lireNombre(has("keep_days") ? b[k + "keep_days"] : j0)), gzip: r.gzip !== false, hatanaka: !!r.hatanaka,
        marker: r.marker || null, dir: r.dir || null, push: fmt === "rtcm" ? null : (r.push || null) };
      if (rec) { rc.index = rec.index; }
      if (r.push_masked && fmt !== "rtcm") { rc.keep_push = true; } // dépôt masqué sans session : la Station garde le sien
      c.push(rc);
    }
    // contrôle de la position
    if (mod("monitor", q.monitor || "")) { c.push({ op: "monitor_set", pipeline: q.id, reference: VR.txt(b[k + "monitor"]) }); }
    return c;
  }
  function pastilles(t, n) {
    return (n ? VR.chipc("warn", t.nChg(n)) : "") + (saisieSortie ? VR.chipc("warn", t.modifSortie) : "");
  }

  // ---- partie ajoutée
  var ajoutes = [];
  function autorise(x, n) {
    return (!x.keep_types || !x.keep_types.length || x.keep_types.includes(n)) && !(x.drop_types || []).includes(n);
  }
  function messages(t, x, dansOptions) {
    var vus = new Set(), garder = x.keep_types || [], retirer = x.drop_types || [];
    function caseType(n, texte, coche) {
      return '<label style="display:flex;align-items:center;gap:10px;min-height:44px;cursor:pointer">' +
        '<input type="checkbox" style="width:19px;height:19px;flex:none" data-f="rtcm-' + n + '"' + (coche ? " checked" : "") + '>' +
        '<span>' + esc(texte) + '</span></label>';
    }
    function groupe(titre, types, suite) {
      return '<fieldset style="min-width:0;margin:0;padding:8px 14px;border:1px solid var(--line);border-radius:12px">' +
        '<legend style="font-weight:600">' + esc(titre) + '</legend>' + types.map(function (ligne) {
          vus.add(ligne[0]);
          return caseType(ligne[0], ligne.join(" · "), autorise(x, ligne[0]));
        }).join("") + (suite || "") + "</fieldset>";
    }
    var rapides = groupe(t.materiel, [[1005, t.base], [1006, t.hauteurMessage], [1033, t.equipement]],
      '<label style="display:flex;align-items:center;gap:10px;min-height:44px"><input type="checkbox" data-msm style="width:19px;height:19px">Observations (MSM4 / MSM7)</label>');
    var html = groupe(t.materiel, [[1230, "GLONASS"]]);
    var systemes = ["GPS", "GLONASS", "Galileo", "SBAS", "QZSS", "BeiDou", "NavIC"];
    [7, 4].forEach(function (m) {
      html += groupe("Observations MSM" + m, systemes.map(function (s, i) { return [1070 + i * 10 + m, s]; }));
    });
    html += groupe(t.eph, [[1019, "GPS"], [1020, "GLONASS"], [1042, "BeiDou"], [1044, "QZSS"], [1045, "Galileo F/NAV"], [1046, "Galileo I/NAV"]]);
    // Garder visibles et modifiables les types absents de la liste des familles.
    var autres = Array.from(new Set(garder.concat(retirer, ajoutes))).filter(function (n) { return !vus.has(n); });
    html += groupe(t.autres, autres.map(function (n) { return [n]; }), caseType("autres", t.futurs, !garder.length) +
      '<div style="display:flex;gap:8px;align-items:end;flex-wrap:wrap;margin:8px 0"><label class="fd">' +
      esc(t.numero) + '<input data-numero inputmode="numeric" size="8"></label>' + VR.btn(t.afficherType, "plus", "sec", ' data-ra="type"') + '</div>');
    var conflit = garder.some(function (n) { return retirer.includes(n); });
    return '<div data-messages tabindex="-1" style="margin-top:20px;scroll-margin:16px"><h3>' + esc(t.messages) +
      (x.mountpoint ? " · " + esc(nomSortie(x)) : "") + "</h3><p>" + esc(t.principe) + "</p>" +
      (conflit ? VR.p(t.conflit, "color:var(--warnt)") : "") +
      rapides + '<p data-position-rtcm aria-live="polite" style="color:var(--warnt)"></p>' +
      (dansOptions ? "" : '<details class="types"><summary>' + esc(t.messages) + '</summary>') +
      '<div class="fg fg2">' + html + '</div>' + (dansOptions ? "" : "</details>") +
      '<div data-vide hidden><p role="alert"></p>' +
      VR.btn(t.tous, "", "sec", ' data-ra="tous"') + "</div></div>";
  }
  function filtres(x, f) {
    var garder = x.keep_types || [], retirer = x.drop_types || [], ouvertAuxAutres = f["rtcm-autres"];
    var types = Object.keys(f).filter(function (k) { return /^rtcm-\d+$/.test(k); }).map(function (k) { return Number(k.slice(5)); });
    function coche(n) { return f["rtcm-" + n]; }
    // Sortie non retouchée : préserver aussi l’ordre, les doublons et les chevauchements historiques.
    if (ouvertAuxAutres === !garder.length && types.every(function (n) { return coche(n) === autorise(x, n); })) {
      return { keep_types: garder, drop_types: retirer };
    }
    var keep = ouvertAuxAutres ? [] : types.filter(coche);
    if (!ouvertAuxAutres && !keep.length) { return null; }
    var drop = ouvertAuxAutres ? types : retirer;
    return { keep_types: keep, drop_types: drop.filter(function (n) { return !coche(n); }) };
  }
  function sortieInchangee(ancienne, ch) {
    if (!ancienne || ancienne.kind !== "ntrip" || ch.op !== "caster_set" ||
        Object.prototype.hasOwnProperty.call(ch, "user") || ch.password !== null || "msm" in ch || "rover_check" in ch) return false;
    return ["host", "port", "mountpoint", "version", "name", "tls"].every(function (cle) {
      return ancienne[cle] === ch[cle];
    }) && ancienne.antenna === (ch.antenna || "declared") &&
      ["keep_types", "drop_types"].every(function (cle) {
        return Array.isArray(ancienne[cle]) && ancienne[cle].length === ch[cle].length &&
          ancienne[cle].every(function (type, i) { return type === ch[cle][i]; });
      });
  }
  function avertirPosition(t, d, q) {
    var position = (d.page.pos && d.page.pos.pipelines || []).find(function (x) { return x.id === q.id; });
    if (position ? position.declared !== false : !q.station || q.station.has_position !== false) return "";
    var etat = (d.status && d.status.pipelines || []).find(function (x) { return x.id === q.id; });
    var types = etat && etat.types || {};
    var recue = [1005, 1006].some(function (type) { return types[type] && types[type].count > 0; });
    return '<p data-position-caster style="margin:14px 0 0;color:var(--warnt);line-height:1.55">' +
      esc(recue ? t.provisoire : t.sansBase) + ' <a href="#position" style="color:inherit;text-decoration:underline">' +
      esc(t.reglerPosition) + "</a></p>";
  }

  // Messages envoyés et cadence tiennent dans un seul réglage de station.toml (`msm`).
  function msmChoisi(f) {
    return f.msm === "msm4" ? (f.cadence === "1hz" ? "msm4_1hz" : "msm4") : f.cadence === "1hz" ? "1hz" : "original";
  }
  function champsEnvoi(t, x, s) {
    var v = x.msm || "original";
    return s("msm", t.envMsm, v.indexOf("msm4") === 0 ? "msm4" : "", [["", t.envOrigine], ["msm4", "MSM4"]]) +
      s("cadence", t.envCadence, v.indexOf("1hz") >= 0 ? "1hz" : "", [["", t.envToutes], ["1hz", t.envSeconde]]);
  }
  function interrupteurEnvoi(cle, titre, aide, actif) {
    return '<div style="margin-top:16px">' + VR.swRow(titre, aide, VR.sw(!!actif, titre, ' data-f="' + cle + '"')) + '</div>';
  }
  // Seul ce qui change part : sans choix, le réglage en place reste.
  function poserEnvoi(ch, f, origine) {
    var msm = msmChoisi(f);
    if (msm !== (origine.msm || "original")) ch.msm = msm;
    ["rover_check", "auto_description"].forEach(function (cle) {
      if (f[cle] !== undefined && f[cle] !== !!origine[cle]) ch[cle] = f[cle];
    });
  }

  function formSortie(t, d, q, o) {
    var kind = o ? o.kind : (VR.brouillon["_add:kind"] || "ntrip");
    var f = function (key, label, value, extra) { return VR.fd({ label: label, value: value === null || value === undefined ? "" : value, attrs: ' data-f="' + key + '"' + (extra || "") }); };
    var s = function (key, label, value, opts) { return VR.fd({ label: label, ctl: "select", value: value, options: opts, attrs: ' data-f="' + key + '"' }); };
    var champs = "";
    if (!o) { champs += VR.fd({ label: t.kind, ctl: "select", value: kind, k: "_add:kind", options: [["ntrip", t.kCaster], ["ntrip_caster", t.kLocal], ["tcp_server", t.kTcp], ["serial", t.kSerie]] }); }
    var x = o || {}, choix = champs, options = "";
    function utilisateur() {
      return f("user", t.user, x.user_masked ? "" : x.user, x.user_masked ?
        ' autocomplete="off" placeholder="' + esc(t.mdpGarde) + '"' : '');
    }
    if (kind === "ntrip") {
      champs = f("host", t.hote, x.host) + f("port", t.portC, x.port || 2101) + f("mountpoint", t.mp, x.mountpoint) + utilisateur() +
        VR.fd({ label: t.mdp, type: "password", value: "", attrs: ' data-f="password" autocomplete="new-password" placeholder="' + (o && o.has_password ? esc(t.mdpGarde) : "") + '"' });
      options = choix + s("version", t.version, String(x.version || 2), [["2", "2"], ["1", "1"]]) + f("name", t.nom, x.name) +
        s("tls", t.tlsL, x.tls ? "1" : "", [["", t.non], ["1", t.oui]]) +
        s("antenna", t.annoncee, x.antenna === "null" ? "null" : "declared", [["declared", t.declaree], ["null", t.nulle]]) +
        champsEnvoi(t, x, s);
    } else if (kind === "ntrip_caster" || kind === "tcp_server") {
      champs += f("listen", t.ecoute, x.listen) + (kind === "ntrip_caster" ? f("mountpoint", t.mp, x.mountpoint) + utilisateur() +
        VR.fd({ label: t.mdp, type: "password", value: "", attrs: ' data-f="password" autocomplete="new-password"' }) : "") + f("max_clients", t.maxC, x.max_clients || 8) +
        (kind === "ntrip_caster" ? champsEnvoi(t, x, s) : "");
    } else if (kind === "serial") {
      champs += f("device", t.device, x.device) + s("baud", t.baud, String(x.baud || 38400), BAUDS.map(function (b) { return [String(b), String(b)]; }));
    }
    var autres = VR.recepteurs(d.page.set).filter(function (r) { return r.id !== q.id; });
    var libelle = o && kind === "ntrip" ? " · " + nomSortie(o) : "";
    var boutons = VR.btn(o ? t.enregistrerSortie + libelle : t.ajouterSortie, "check", "pri", ' data-ra="sortie" data-kind="' + kind + '"' + (o ? ' data-index="' + o.index + '"' : ""));
    if (kind === "ntrip") {
      boutons = VR.btn(t.essayer, "", "sec", ' data-ra="essayer-caster"' + (essaiCaster ? ' disabled' : '')) + boutons;
    }
    var complement = "", st = q.station || {}, noteNulle = "";
    // ADVNULLANTENNA sans centre de phase L1 : accepté, avec ce qui part vraiment.
    if (kind === "ntrip" && st.has_position && !st.pco_l1_neu_mm) {
      noteNulle = '<p data-note-nulle' + (x.antenna === "null" ? "" : " hidden") +
        ' style="margin:14px 0 0;font-size:13px;line-height:1.55;color:var(--ink2)">' + esc(t.noteNulle) + "</p>";
    }
    if (!o) boutons += VR.btn(t.fermer, "", "sec", ' data-ra="fermer-sortie"');
    if (kind === "ntrip") {
      var rover = interrupteurEnvoi("rover_check", t.envRover, t.envRoverAide, x.rover_check);
      if (o) {
        champs += options;
        complement = noteNulle + noteNulle + rover + messages(t, x);
      } else {
        complement = '<details class="types" data-options><summary>Options</summary><div class="fg fg2">' +
          options + "</div>" + noteNulle + rover + messages(t, x, true) + "</details>";
      }
    } else if (kind === "ntrip_caster") {
      complement = interrupteurEnvoi("auto_description", t.envDesc, t.envDescAide, x.auto_description);
    }
    if (o) {
      boutons += VR.btn(t.retirer, "x", "sec", ' data-ra="retirer" data-index="' + o.index + '" data-kind="' + o.kind + '"');
      if (autres.length) {
        champs += VR.fd({ label: t.deplacer, ctl: "select", value: autres[0].id, options: autres.map(function (r) { return [r.id, r.id]; }), attrs: ' data-f="to"' });
        boutons += VR.btn(t.deplacerB, "arrow", "sec", ' data-ra="deplacer" data-index="' + o.index + '"');
      }
    }
    return VR.formulaire({ titre: o ? t.editTitre(nomSortie(o)) : kind === "ntrip" ? t.addCaster : t.addTitre, icone: "cast", champs: champs, boutons: boutons,
      html: complement +
        (!o && (kind === "ntrip" || kind === "ntrip_caster") ? avertirPosition(t, d, q) : "") +
        (kind === "ntrip" ? VR.zoneMessage("essai-caster") : "") + VR.zoneMessage("sortie"), attrs: ' data-form="sortie"' });
  }
  // Ce brouillon est propre à l’onglet. La lecture du rapport ne modifie
  // ni les réglages ni la position actuellement déclarée à la Station.
  var rapport = { texte: "", lu: null, lecture: false, erreur: "" };
  function sansTable(q) { return !q.station || q.station.station_id === null || q.station.station_id === undefined; }
  function identifiantRecu(q) {
    var id = q.msm_station_id;
    return Number.isInteger(id) && id >= 0 && id <= 4095 ? String(id) : "";
  }
  function angle(lg, x, i) {
    var sens = lg === "fr" ? ["Nord", "Sud", "Est", "Ouest"] : ["North", "South", "East", "West"];
    return VR.num(Math.abs(x), lg, 9) + "° " + sens[i + (x < 0 ? 1 : 0)];
  }
  function ligneRapport(label, valeur) {
    return '<div><span>' + esc(label) + '</span><span>' + esc(valeur) + '</span></div>';
  }
  // Phrases de la lecture du rapport (st_position_report.c), en français dans le programme. Une phrase
  // inconnue ici reste telle quelle : mieux vaut un conseil en français qu'aucun conseil.
  var CONSEILS_EN = [
    [/^repère non indiqué : précisez-le \(RGF93 pour le réseau Centipède\)$/, "Frame not given: enter it (RGF93 for the Centipede network)."],
    [/^repère ([^]*) : le réseau Centipède attend RGF93 \/ ETRS89\. La Station ne convertit pas : [^]*$/,
      "Frame $1: the Centipede network expects RGF93 / ETRS89. The Station does not convert: have the position computed in that frame, otherwise the error can reach several decimetres."],
    [/^époque des coordonnées non indiquée : à confirmer$/, "Epoch of the coordinates not given: please confirm it."],
    [/^les coordonnées cartésiennes et géographiques du rapport diffèrent de ([\d.]+) m : [^]*$/,
      "The Cartesian and geographic coordinates of the report differ by $1 m: check the frame and the ellipsoid."],
    [/^hauteur d'antenne (-?[\d.]+) m avec une antenne inconnue : vérifiez la convention$/, "Antenna height of $1 m with an unknown antenna: check the convention."],
    [/^aucune solution fixée : moyenne de solutions flottantes, à vérifier$/, "No fixed solution: average of float solutions, to be checked."],
    [/^RTKLIB écrit « WGS84 » : [^]*$/, "RTKLIB writes “WGS84”: the actual frame is that of the reference base or of the products used."],
    [/^Latitude et longitude conservées\. Seule la hauteur ellipsoïdale reste à préciser\.$/, "Latitude and longitude kept. Only the ellipsoidal height is still missing."],
    [/^rapport d'un service non reconnu : confirmez le repère et l'époque$/, "Report from an unknown service: confirm the frame and the epoch."],
    [/^Calcul fait avec l'antenne « ([^]*) » et une hauteur ARP nulle : [^]*$/,
      "Computed with antenna “$1” and a zero ARP height: the position obtained is a mean phase centre, not the ARP. The Station declares it as is and adds no offset (ADVNULLANTENNA convention of the Centipede network)."],
    [/^Calcul fait avec l'antenne calibrée « ([^]*) » et une hauteur ARP de (-?[\d.]+) m : [^]*$/,
      "Computed with calibrated antenna “$1” and an ARP height of $2 m: the position in the report is that of the ground marker. The Station derives the ARP by adding this height (ellipsoidal height + $2 m)."],
    [/^Calcul fait avec l'antenne calibrée « ([^]*) » sans hauteur : [^]*$/, "Computed with calibrated antenna “$1” without a height: the position is that of the ARP, declared as is."],
    [/^Antenne et hauteur du calcul inconnues : [^]*$/,
      "Antenna and height used in the computation unknown: the position is declared as is; check whether it refers to the ARP, a ground marker or a phase centre."]
  ];
  function conseilRapport(lg, texte) {
    var c = lg === "en" && CONSEILS_EN.find(function (x) { return x[0].test(texte); });
    return c ? String(texte).replace(c[0], c[1]) : texte;
  }
  function rapportHtml(lg) {
    var fr = lg === "fr", r = rapport.lu;
    var h = '<div class="rapport-position"><label for="pf-text">' +
      (fr ? "Coller un rapport de calcul" : "Paste a computation report") + '</label>' +
      '<textarea id="pf-text" rows="5" spellcheck="false" autocomplete="off">' + esc(rapport.texte) + '</textarea>' +
      '<div>' + VR.btn(fr ? "Lire le rapport" : "Read the report", "", "sec", ' id="pf-read"' + (rapport.lecture ? ' disabled' : '')) + '</div>';
    if (rapport.erreur) h += '<p role="alert">' + esc(rapport.erreur) + '</p>';
    if (r) {
      function llh(l) {
        return angle(lg, l[0], 0) + ", " + angle(lg, l[1], 2) +
          (l[2] == null ? (fr ? ". Précisez la hauteur ellipsoïdale." : ". Enter the ellipsoidal height.") : ", " + VR.num(l[2], lg, 4) + " m");
      }
      h += '<div id="pf-resultat" role="status"><h3>' + (fr ? "Ce que la Station a compris" : "What the Station read") + '</h3>' +
        ligneRapport(fr ? "Calcul" : "Computation", [r.service_name, r.software, r.computed_on].filter(Boolean).join(" · ") || "—") +
        ligneRapport(fr ? "Repère et époque" : "Frame and epoch", (r.frame || "—") + " · " + (r.epoch || "—"));
      if (r.llh) h += ligneRapport("Position", llh(r.llh));
      if (r.ecef) h += ligneRapport("X, Y, Z", r.ecef.map(function (v) { return VR.num(v, lg, 4); }).join(" · ") + " m");
      if (r.sigma_neu_m) h += ligneRapport(fr ? "Précision (N, E, U)" : "Precision (N, E, U)",
        r.sigma_neu_m.map(function (v) { return VR.num(v * 1000, lg, 1); }).join(" · ") + " mm");
      if (r.solutions) h += ligneRapport("Solutions", String(r.solutions));
      h += ligneRapport(fr ? "Antenne" : "Antenna", (r.antenna || "—") + (r.arp_height_m == null ? "" : " · ARP " + VR.num(r.arp_height_m, lg, 4) + " m"));
      if (r.convention) h += '<p>' + esc(conseilRapport(lg, r.convention)) + '</p>';
      if (r.arp_llh && r.point === "marker") h += ligneRapport("ARP", llh(r.arp_llh));
      h += (r.warnings || []).map(function (w) { return '<p>' + esc(conseilRapport(lg, w)) + '</p>'; }).join("") + '</div>';
      h += '<div>' + VR.btn(fr ? "Annuler la reprise du rapport" : "Undo report import", "", "sec", ' id="pf-cancel"') + '</div>';
    }
    return h + '</div>';
  }
  function brancherRapport(main, o, q, lg) {
    var fr = lg === "fr", champ = main.querySelector("#pf-text"), op = VR.pour(o, "position");
    if (!champ) return;
    var k = "pos:" + q.id + ":", cles = ["lat", "lon", "h", "frame", "origin"];
    function annuler() {
      // Ne pas effacer une correction saisie à la main depuis la lecture du rapport.
      if (rapport.lu) cles.forEach(function (cle) {
        if (VR.brouillon[k + cle] !== rapport.propose[cle]) return;
        if (rapport.avant[cle] === undefined) delete VR.brouillon[k + cle];
        else VR.brouillon[k + cle] = rapport.avant[cle];
      });
      rapport.lu = null;
      rapport.erreur = "";
      VR.annoncer(op, "", "");
    }
    champ.addEventListener("input", function () {
      rapport.texte = champ.value;
      if (rapport.lu || rapport.erreur) annuler();
    });
    if (rapport.lu) main.querySelector("#pf-cancel").addEventListener("click", annuler);
    main.querySelector("#pf-read").addEventListener("click", async function () {
      if (rapport.lecture) return;
      if (rapport.lu) annuler();
      var texte = rapport.texte, avant = {};
      cles.forEach(function (cle) { avant[cle] = VR.brouillon[k + cle]; });
      rapport.erreur = "";
      if (!texte.trim()) {
        rapport.erreur = fr ? "Collez d’abord le rapport." : "Paste the report first.";
        o.rendre();
        return;
      }
      rapport.lecture = true;
      o.rendre();
      try {
        var r = await o.api("/api/position/parse", { methode: "POST", corps: { text: texte } });
        if (texte !== rapport.texte) return;
        var l = r.arp_llh || r.llh;
        if (!l) {
          rapport.erreur = fr ? "Saisissez latitude, longitude et hauteur." : "Enter latitude, longitude and height.";
          return;
        }
        if (cles.some(function (cle) { return avant[cle] !== VR.brouillon[k + cle]; })) {
          rapport.erreur = fr ? "La position a changé pendant la lecture. Relisez le rapport." : "The position changed during parsing. Read the report again.";
          return;
        }
        rapport.lu = r;
        rapport.avant = avant;
        rapport.propose = {
          lat: VR.num(l[0], lg, 9), lon: VR.num(l[1], lg, 9), h: l[2] == null ? "" : VR.num(l[2], lg, 4),
          frame: (r.frame || "").trim(), origin: (r.origin || "").trim()
        };
        cles.forEach(function (cle) { VR.brouillon[k + cle] = rapport.propose[cle]; });
        VR.annoncer(op, l[2] == null ? (fr ? "Précisez la hauteur ellipsoïdale." : "Enter the ellipsoidal height.") :
          (fr ? "Vérifiez la position avant de l’enregistrer." : "Check the position before saving."), "");
      } catch (e) {
        if (texte === rapport.texte) rapport.erreur = VR.erreurTexte(lg, e);
      } finally {
        rapport.lecture = false;
        o.rendre();
      }
    });
  }

  function formPosition(t, lg, d, q) {
    var st = q.station || {}, pos = (d.page.pos && d.page.pos.pipelines || []).filter(function (x) { return x.id === q.id; })[0], llh = pos && pos.llh;
    var note = !st.has_position ? t.posAucune : llh ? t.posDeclaree(VR.num(llh[0], lg, 7) + "°, " + VR.num(llh[1], lg, 7) + "°, " + VR.num(llh[2], lg, 3) + " m", st.frame) : t.posCache;
    var f = function (key, label, value) { return VR.fd({ label: label, value: value, attrs: ' data-f="' + key + '"' }); };
    // La saisie passe par le brouillon : un refus, une annulation ou un autre rendu ne l'effacent pas.
    var g = function (key, label, value) {
      var c = "pos:" + q.id + ":" + key;
      return VR.fd({ label: label, value: VR.val(c, value), k: c, mod: VR.modifie(c, value), attrs: ' data-note data-f="' + key + '"' +
        (key === "station_id" ? ' required inputmode="numeric"' : key === "frame" ? ' maxlength="32"' : key === "origin" ? ' maxlength="160"' : "") });
    };
    var sid = lg === "fr" ? "Identifiant de station (0 à 4095) : le numéro que les rovers verront." :
      "Station ID (0 to 4095): the number rovers will see.";
    return VR.formulaire({ titre: t.posTitre, icone: "pin", note: note, html: rapportHtml(lg) + '<div class="fg fg2">' +
      (sansTable(q) ? g("station_id", sid, identifiantRecu(q)) : "") +
      g("lat", t.lat, llh ? VR.num(llh[0], lg, 9) : "") + g("lon", t.lon, llh ? VR.num(llh[1], lg, 9) : "") + g("h", t.h, llh ? VR.num(llh[2], lg, 4) : "") +
      g("frame", t.cadre, st.frame || "") + g("origin", t.origine, st.origin || "") + "</div>" + VR.zoneMessage("position"),
      boutons: VR.btn(t.posEnr, "check", "pri", ' data-ra="position"'), attrs: ' id="position" tabindex="-1" data-form="position"' }) +
      VR.formulaire({ titre: t.groupe, icone: "antenna", note: t.groupeHint, champs: f("antenna_group", t.groupe, st.antenna_group || ""),
        boutons: VR.btn(t.antEnr, "check", "sec", ' data-ra="groupe"'), attrs: ' data-form="groupe"' });
  }
  // Distance (m) entre deux points [lat, lon, h] ramenés à la surface de l'ellipsoïde GRS80, en ligne droite.
  function ecartHorizontal(a, b) {
    var xyz = function (l) {
      var f = l[0] * Math.PI / 180, g = l[1] * Math.PI / 180, e2 = 0.00669438002290, n = 6378137 / Math.sqrt(1 - e2 * Math.sin(f) * Math.sin(f));
      return [n * Math.cos(f) * Math.cos(g), n * Math.cos(f) * Math.sin(g), n * (1 - e2) * Math.sin(f)];
    };
    var p = xyz(a), q = xyz(b);
    return Math.hypot(p[0] - q[0], p[1] - q[1], p[2] - q[2]);
  }
  // Ce que montre la confirmation : ancienne position `a` (celle de /api/position), nouvelle `b`, écart.
  function comparerPosition(t, lg, a, b) {
    function ecrire(x) {
      return angle(lg, x.llh[0], 0) + ", " + angle(lg, x.llh[1], 2) + ", " +
        VR.num(x.llh[2], lg, 4) + " m" + (x.frame ? " (" + x.frame + ")" : "");
    }
    var l = a.llh ? [t.posAvant(ecrire(a))] : [t.posPremiere];
    l.push(t.posApres(ecrire(b)));
    if (b.station_id !== undefined) l.push(t.sid + " · " + b.station_id);
    if (a.llh) {
      var m = ecartHorizontal(a.llh, b.llh), dh = Math.round((b.llh[2] - a.llh[2]) * 1e4) / 1e4;
      l.push(t.posEcart(VR.num(m, lg, m < 1000 ? 4 : 0), (dh >= 0 ? "+" : "−") + VR.num(Math.abs(dh), lg, 4)));
      if ((a.frame || "") !== b.frame) { l.push(t.posRepere); }
      if ((a.origin || "") !== b.origin) { l.push(t.posOrigine(a.origin, b.origin)); }
    }
    return l.concat(t.posRelance).join("\n");
  }
  function formChaines(t, d, q) {
    var autres = VR.recepteurs(d.page.set).filter(function (r) { return r.id !== q.id; });
    var coche = function (key, liste) {
      return autres.map(function (r) {
        var on = (liste || []).indexOf(r.id) >= 0;
        return '<label style="display:flex;align-items:center;gap:10px;min-height:44px;font-size:14px;color:var(--ink)"><input type="checkbox" data-f="' + key + ":" + esc(r.id) + '"' + (on ? " checked" : "") + "> " +
          esc(VR.libelle(d, r.id)) + ((r.station || {}).antenna_group ? " · " + esc(r.station.antenna_group) : "") + "</label>";
      }).join("") || VR.p(t.aucunAutre, "margin:0;font-size:14px;color:var(--mut)");
    };
    return VR.formulaire({ titre: t.chTitre, icone: "sliders", note: t.chNote,
      html: '<div class="fg fg2"><div><div style="font-weight:600;font-size:14.5px;margin-bottom:6px">' + esc(t.secours) + "</div>" + coche("secours", q.secours) +
        '</div><div><div style="font-weight:600;font-size:14.5px;margin-bottom:6px">' + esc(t.complete) + "</div>" + coche("complete", q.complete) + "</div></div>",
      boutons: autres.length ? VR.btn(t.chEnr, "check", "sec", ' data-ra="chaines"') : "", attrs: ' data-form="chaines"' });
  }
  // Chaînes en service qui comptent sur ce récepteur : montages qui le lisent (chaînes dérivées), secours,
  // complément, contrôle de position. Le suspendre les en prive.
  function dependants(t, d, id) {
    var l = [];
    (d.page.set.pipelines || []).forEach(function (r) {
      if (r.id === id || r.enabled === false) { return; }
      if (r.derived && (r.secours || [])[0] === id) { l.push(t.suspMontage(VR.libelle(d, r.id))); }
      else if ((r.secours || []).indexOf(id) >= 0) { l.push(t.suspSecours(VR.libelle(d, r.id))); }
      if ((r.complete || []).indexOf(id) >= 0) { l.push(t.suspComplete(VR.libelle(d, r.id))); }
      if (r.monitor === id) { l.push(t.suspControle(VR.libelle(d, r.id))); }
    });
    return l;
  }
  function formRecepteur(t, q) {
    var susp = q.enabled === false;
    return VR.formulaire({ titre: t.rxTitre, icone: "chip", note: t.rxNote(susp),
      boutons: VR.btn(susp ? t.reprendreRx : t.couperRx, "power", "sec", ' data-ra="suspendre"') + VR.btn(t.retirerRx, "x", "danger", ' data-ra="retirerRx"'), attrs: ' data-form="rx"' });
  }

  function contenu(lg, d, o) {
    var t = T[lg], q = rxDe(d);
    if (!q) {
      if (Array.isArray(d.page.set && d.page.set.pipelines) && !VR.recepteurs(d.page.set).length) {
        return VigieVue.sansRecepteur(lg, t.titre);
      }
      var debut = '<a class="repere-lien" href="reglages-station.html#ajout-recepteur">' +
        (lg === "fr" ? "Ajouter un récepteur" : "Add a receiver") + "</a>";
      return VR.ph(t.h1(rang + 1), t.pasDeRx(rang + 1), debut) + "\n<!-- vigie:ajouts -->\n" + VR.zoneMessage();
    }
    var k = q.id + ":", e = entree(q) || {}, v = verifier(t, lg, q), err = v.err;
    var n = VR.compter(k);
    if (n || saisieSortie) VR.effacerSucces();
    var hub = q.hub_link && q.hub_link.url;
    var droite = '<span data-modifs style="display:flex;flex-wrap:wrap;gap:8px">' + pastilles(t, n) + "</span>";
    var meta = e.kind === "serial" ? (/ttyACM|ttyUSB|by-id/.test(e.device || "") ? t.usb : t.serie) : e.kind === "tcp" ? t.tcp : t.autre(e.kind || "?");
    var diff = (q.outputs || []).filter(diffusion), actives = diff.filter(function (x) { return String(VR.val(k + "out" + x.index, x.enabled !== false)) === "true"; }).length;
    var rec = enregistrement(q);
    var creation = !rec && ["nouvelEnreg", "format", "period", "interval_s", "keep_days"].some(function (cle) {
      return Object.prototype.hasOwnProperty.call(VR.brouillon, k + cle);
    });
    var etatEnreg = rec ? resumeEnreg(t, q, d) : (creation ? t.enregBrouillon : t.aucunEnreg);
    var refs = VR.recepteurs(d.page.set).filter(function (r) { return r.id !== q.id; }).map(function (r) { return [r.id, VR.libelle(d, r.id)]; });
    (d.page.set.pipelines || []).forEach(function (r) { if (r.derived && r.id !== q.id) { refs.push([r.id, r.id]); } });
    if (q.monitor && !refs.some(function (r) { return r[0] === q.monitor; })) { refs.push([q.monitor, q.monitor]); }
    var mon = VR.val(k + "monitor", q.monitor || "");
    var nb = Object.keys(err);
    var liste = d.page.set.journal || [], journal = liste[liste.length - 1];
    var saveBar = n
      ? '<div class="save" role="region" aria-label="' + esc(t.enregistrer) + '">' + VR.ico("warn", 20, "var(--warn)", 2) + '\n<div style="flex:1 1 220px"><div style="font-weight:600">' + esc(t.nChg(n)) +
        '</div><div style="font-size:13px;color:var(--ink2)">' + esc(nb.length ? t.corriger(v.lab[nb[0]]) : sansRelance(q, changements(lg, d, q)) ? t.pretVif : t.pret) + "</div>" + VR.zoneMessage() + "</div>\n" +
        VR.btn(t.annuler, "", "sec", ' data-ra="annuler"') + (nb.length ? VR.btn(t.envoyer, "check", "off") : VR.btn(t.envoyer, "check", "pri", ' data-ra="enregistrer"')) + "</div>"
      : '<div class="save" role="region" aria-label="' + esc(t.enregistrer) + '" style="border-color:var(--line);box-shadow:none">' + VR.ico("check", 20, "var(--ok)", 2) +
        '<div style="flex:1 1 220px"><div style="font-weight:600">' + esc(t.aucun) + '</div><div style="font-size:13px;color:var(--ink2)">' +
        esc(t.dernier(journal ? VR.changement(journal.what, lg) + " (" + VR.dateJournal(journal.at_utc, lg) + ")" : "")) + "</div>" + VR.zoneMessage() + "</div></div>";
    var antennes = d.page.ant && d.page.ant.antennes ? d.page.ant.antennes : null;
    if (cible && cible[0] !== "#position" && cible[0] !== "#enregistrement" && (!cible[1] || diff.some(function (x) { return (cible[1] === "sortie" || x.kind === "ntrip") && x.index === Number(cible[2]); }))) {
      var nouveau = cible[1] ? "out" + Number(cible[2]) : "add";
      if (ouvert !== nouveau) { saisieSortie = null; ajoutes = []; }
      ouvert = nouveau;
    }
    var html = VR.ph(t.h1(rang + 1), t.sous(VR.libelle(d, q.id), (q.station || {}).receiver, hub), droite) + '<div class="g">' +
      VR.card("c12", VR.panelHead("chip", t.connexion, meta) + '<div class="fg fg2">' + champsConnexion(t, d, q, k) + "</div>") +
      VR.card("c12", VR.panelHead("antenna", t.antenne, t.igs) + champsAntenne(t, lg, q, k, err)) +
      VR.card("c7", VR.panelHead("cast", t.sorties, t.nSorties(diff.length, actives)) +
        (diff.length ? diff.map(function (x, i) { return ligneSortie(t, d, q, x, i === 0) + "<!-- sortie-" + x.index + " -->"; }).join("") : VR.p(t.aucuneSortie, "margin:0;font-size:14px;color:var(--mut)")) +
        (ouvert === "add" ? "" : '<div style="margin-top:12px">' + VR.btn(t.ajouter, "plus", "sec", ' data-ra="ajouter"') + "</div>") + "<!-- ajout-sortie -->") +
      VR.card("c5", VR.panelHead("db", t.enreg, etatEnreg) + champsEnreg(t, lg, q, k, rec, err, d) +
        (!rec && !creation ? '<div style="margin-top:12px">' + VR.btn(t.preparerEnreg, "plus", "sec", ' data-ra="preparerEnreg"') + "</div>" : ""), ' id="enregistrement" tabindex="-1"') +
      VR.card("c12", VR.panelHead("pin", t.controle) + '<div class="fg fg2">' +
        VR.fd({ label: t.controleDepuis, ctl: "select", value: mon, options: [["", t.pasControle]].concat(refs), k: k + "monitor", mod: VR.modifie(k + "monitor", q.monitor || "") }) +
        VR.fd({ label: t.ecart, value: "30", ro: true }) + "</div>") +
      "</div>";
    // partie ajoutée : formulaires de l'ancien écran les deux explications quittent le dessin
    // (indice en plus qui la déformait) pour la partie ajoutée.
    var plus = '<div class="g">' + VR.card("c12", VR.panelHead("sliders", t.plus) +
      VR.p(t.identHint + " " + t.ecartHint, "margin:8px 0 0;font-size:13px;color:var(--mut)") +
      VR.p(t.listeIgs(antennes ? Object.keys(antennes).length : 0), "margin:8px 0 0;font-size:13px;color:var(--mut)") +
      (antennes ? '<datalist id="antennes-igs">' + Object.keys(antennes).slice(0, 5000).map(function (a) { return '<option value="' + esc(a) + '"></option>'; }).join("") + "</datalist>" : ""));
    if (ouvert === "add") html = html.replace("<!-- ajout-sortie -->", function () { return formSortie(t, d, q, null); });
    var oi = ouvert && /^out(\d+)$/.exec(ouvert);
    if (oi) {
      var oo = (q.outputs || []).filter(function (x) { return x.index === Number(oi[1]); })[0];
      if (oo) {
        var emplacement = "<!-- sortie-" + oo.index + " -->";
        if (!html.includes(emplacement)) emplacement = "<!-- ajout-sortie -->";
        html = html.replace(emplacement, function () { return formSortie(t, d, q, oo); });
      }
    }
    plus += VigieCalcul.carte() + formPosition(t, lg, d, q) + formChaines(t, d, q) + formRecepteur(t, q) + "</div>";
    return VR.inks(html) + "\n<!-- vigie:ajouts -->\n" + plus + saveBar;
  }

  function brancher(main, d, o) {
    var lg = o.langue(), t = T[lg], q = rxDe(d);
    if (!q) { return; }
    var k = q.id + ":";
    VigieCalcul.monter(main, o, q.id);
    // Fichier en cours qui se ferme : page relue jusqu'à la fin, sauf pendant une saisie.
    clearTimeout(suivi);
    if (!VR.compter(k) && enregistrements(q).some(function (x) { return (statutSortie(d, q, x.index) || {}).stopping === "file"; })) { suivi = setTimeout(o.rafraichir, 3000); }
    var edition = main.querySelector('[data-form="sortie"]');
    if (edition && edition.closest("details")) edition.closest("details").open = true;
    // Antenne connue de la liste de l'IGS : son centre de phase L1 (nord, est, haut, mm) remplit les
    // trois champs (comme l'ancien écran) ; les valeurs restent modifiables avant « Enregistrer ».
    var liste = d.page.ant && d.page.ant.antennes ? d.page.ant.antennes : null, champAnt = main.querySelector('[data-k="' + k + 'antenna"]');
    if (champAnt) {
      champAnt.addEventListener("change", function () {
        var nom = champAnt.value.trim().replace(/\s+/g, " ");
        var exact = Object.keys(liste || {}).filter(function (x) { return x.trim().replace(/\s+/g, " ") === nom; });
        var pco = exact.length === 1 ? liste[exact[0]] : null;
        if (Array.isArray(pco) && pco.length === 3 && pco.every(Number.isFinite)) {
          VR.brouillon[k + "pco_n"] = VR.num(pco[0], lg); VR.brouillon[k + "pco_e"] = VR.num(pco[1], lg); VR.brouillon[k + "pco_u"] = VR.num(pco[2], lg);
        } else {
          ["pco_n", "pco_e", "pco_u"].forEach(function (axe) { VR.brouillon[k + axe] = ""; });
        }
      });
    }
    // Marquer la saisie sans redessiner le champ en cours de frappe.
    function marquer() {
      var n = VR.compter(k);
      if (n || saisieSortie) VR.effacerSucces(main);
      main.querySelector("[data-modifs]").innerHTML = VR.inks(pastilles(t, n));
    }
    VR.brancherChamps(main, o, marquer);
    brancherRapport(main, o, q, lg);
    // La barre groupée et l'éditeur de sortie ne sauvegardent pas les mêmes réglages.
    // Garder les champs de l'éditeur pendant un rendu ou un refus. Le mot de passe reste
    // une propriété du champ, jamais un attribut dans le balisage.
    var sortie = main.querySelector('[data-form="sortie"]');
    redessiner = o.rendre;
    var zone = sortie && sortie.querySelector("[data-messages]");
    var msm = zone && zone.querySelector("[data-msm]");
    var types = zone ? Array.from(zone.querySelectorAll("input[data-f]")).filter(function (x) {
      return /^rtcm-(10[789]|11[0123])[47]$/.test(x.dataset.f);
    }) : [];
    function indiquerPosition() {
      if (!zone) { return; }
      var choix = types.filter(function (x) { return x.checked; }).length;
      msm.indeterminate = choix > 0 && choix < types.length;
      msm.checked = choix === types.length;
      var a = zone.querySelector('[data-f="rtcm-1005"]').checked;
      var b = zone.querySelector('[data-f="rtcm-1006"]').checked;
      zone.querySelector("[data-position-rtcm]").textContent = a ? "" : t.manque + (b ? "" : ". " + t.sansPosition);
    }
    if (sortie) {
      sortie.querySelectorAll("[data-f]").forEach(function (el) {
        var cle = el.getAttribute("data-f");
        if (saisieSortie && Object.prototype.hasOwnProperty.call(saisieSortie, cle)) {
          if (el.getAttribute("role") === "switch") { el.setAttribute("aria-checked", String(saisieSortie[cle])); }
          else if (el.type === "checkbox") { el.checked = saisieSortie[cle]; }
          else { el.value = saisieSortie[cle]; }
        }
      });
      sortie.querySelectorAll('[role="switch"][data-f]').forEach(function (el) {
        var basculer = function () {
          el.setAttribute("aria-checked", el.getAttribute("aria-checked") === "true" ? "false" : "true");
          saisieSortie = VR.lire(sortie);
          marquer();
        };
        el.addEventListener("click", basculer);
        el.addEventListener("keydown", function (ev) {
          if (ev.key === " " || ev.key === "Enter") { ev.preventDefault(); basculer(); }
        });
      });
      sortie.addEventListener("input", function (ev) {
        if (ev.target === msm) {
          types.forEach(function (x) { x.checked = msm.checked; });
          saisieSortie = VR.lire(sortie);
        } else if (ev.target.hasAttribute("data-k")) { saisieSortie = null; ajoutes = []; }
        else if (ev.target.hasAttribute("data-f")) { saisieSortie = VR.lire(sortie); }
        if (zone) {
          zone.querySelector("[data-vide]").hidden = true;
          zone.querySelector("[data-vide] [role=alert]").textContent = "";
          indiquerPosition();
        }
        marquer();
      });
      indiquerPosition();
    }
    if (!cible) VR.montrerReprise(main, o);
    if (cible) {
      var bloc = cible[0] === "#position" ? main.querySelector("#position") : cible[0] === "#enregistrement" ? main.querySelector("#enregistrement") :
        (zone && cible[1] === "messages" ? zone : sortie);
      if (bloc) {
        VigieVue.montrer(bloc);
        bloc.setAttribute("tabindex", "-1");
        bloc.focus({ preventScroll: true });
        bloc.scrollIntoView({ block: "start" });
      }
    }
    cible = null;
    function sauver(changements, apres, libelleSortie, outils) {
      if (envoi) { return; }
      envoi = true;
      VR.appliquer(outils || o, lg, changements, function () {
        envoi = false;
        return apres();
      }, libelleSortie).catch(function () { envoi = false; o.rendre(); });
    }
    // Pas « disabled » : le bouton garde le focus du clavier pendant l'envoi (un second clic est ignoré).
    if (envoi) {
      main.querySelectorAll('[data-ra="enregistrer"], [data-ra="sortie"], [data-ra="annuler"], [data-ra="preparerEnreg"], [data-ra="position"]').forEach(function (el) {
        el.setAttribute("aria-disabled", "true");
      });
    }
    main.querySelectorAll("[data-sortie], [data-enreg]").forEach(function (el) {
      VR.brancherSwitch(el, function () {
        var i = el.getAttribute("data-sortie") || el.getAttribute("data-enreg"), x = (q.outputs || []).filter(function (y) { return String(y.index) === i; })[0];
        var cur = String(VR.val(k + "out" + i, x.enabled !== false)) === "true";
        if (String(!cur) === String(x.enabled !== false)) { delete VR.brouillon[k + "out" + i]; } else { VR.brouillon[k + "out" + i] = String(!cur); }
        o.rendre();
      });
    });
    var ouvrir = function (x) {
      saisieSortie = null;
      ajoutes = [];
      ouvert = ouvert === x ? null : x; o.rendre();
      var f = document.querySelector("[data-lang]:not([hidden]) [data-form=sortie]"); if (f && ouvert) { f.scrollIntoView({ block: "start" }); }
    };
    main.querySelectorAll("[data-edit]").forEach(function (b) { b.addEventListener("click", function () { ouvrir("out" + b.getAttribute("data-edit")); }); });
    var on = function (act, fn) { main.querySelectorAll('[data-ra="' + act + '"]').forEach(function (b) { b.addEventListener("click", function () { fn(b); }); }); };
    on("ajouter", function () { ouvrir("add"); });
    on("fermer-sortie", function () {
      if (envoi) return;
      VR.oublier("_add:");
      ouvrir("add");
      VR.annoncer(o, "", "");
      main.querySelector('[data-ra="ajouter"]').focus();
    });
    // Le premier enregistrement peut reprendre les quatre valeurs proposées.
    // La création reste dans le brouillon de ce récepteur jusqu'à la validation groupée.
    on("preparerEnreg", function () {
      if (envoi || enregistrement(q)) { return; }
      VR.brouillon[k + "nouvelEnreg"] = true;
      o.rendre();
    });
    on("annuler", function () { if (envoi) { return; } VR.oublier(k); o.rendre(); });
    on("enregistrer", function () {
      if (envoi) { return; }
      var c = changements(lg, d, q), soumis = Object.assign({}, VR.brouillon);
      if (!c.length) { VR.oublier(k); o.rendre(); return; }
      var rec = enregistrement(q), rc = c.filter(function (x) { return x.op === "recording_set"; })[0];
      if (!rc) { avantReprise(q); return; }
      // recording_set remplace tout l'enregistrement et cette page ne se relit pas seule : les réglages sont relus
      // avant l'envoi, et seuls les champs saisis ici s'y ajoutent. Si l'enregistrement n'est plus le même, rien ne part.
      envoi = true;
      o.rendre();
      o.api("/api/settings").then(function (set) {
        var frais = VR.recepteurs(set).filter(function (x) { return x.id === q.id; })[0];
        var actuel = frais && enregistrement(frais);
        envoi = false;
        if (!frais || !actuel !== !rec || (rec && (actuel.index !== rec.index || actuel.dir !== rec.dir))) {
          VR.annoncer(o, t.ailleurs, "err");
          o.rafraichir();
          return;
        }
        o.rendre();
        // Champ resté modifiable pendant la relecture : une valeur devenue mauvaise n'est pas envoyée (la page la montre).
        if (Object.keys(verifier(t, lg, frais).err).length) { return; }
        soumis = Object.assign({}, VR.brouillon);
        c = changements(lg, d, frais);
        rc = c.filter(function (x) { return x.op === "recording_set"; })[0];
        if (!c.length) { VR.oublier(k); o.rafraichir(); return; }
        // Une durée raccourcie fait supprimer des fichiers : dit et confirmé avant tout envoi.
        var reprise = rc && c.some(function (x) { return x.op === "output_enable" && x.enabled && x.index === rc.index; });
        if (rc && actuel && rc.keep_days < actuel.keep_days && !reprise) {
          var susp = frais.enabled === false || actuel.enabled === false;
          Vigie.confirmer(main, t.racTitre, t.racTexte(actuel.keep_days, rc.keep_days, susp, rc.kind === "rinex" && !!(rc.push || rc.keep_push)), t.racOui, function () { avantReprise(frais); });
        } else { avantReprise(frais); }
      }).catch(function (e) { envoi = false; VR.annoncer(o, VR.erreurTexte(lg, e), "err"); });
      // Reprise : la règle des jours gardés s'applique de nouveau, dit et confirmé avant s'il y a de quoi supprimer.
      function avantReprise(rx) {
        var repris = enregistrements(rx).filter(function (x) { return c.some(function (y) { return y.op === "output_enable" && y.enabled && y.index === x.index; }); });
        if (!repris.length) { partir(); return; }
        envoi = true;
        o.rendre();
        o.api("/api/records").catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }).then(function (r) {
          envoi = false;
          o.rendre();
          var textes = [];
          repris.forEach(function (x) {
            var s = (r && !r.partial && r.recordings || []).filter(function (y) { return y.pipeline === rx.id && y.index === x.index && !y.unavailable; })[0];
            var j = rc && rc.index === x.index ? rc.keep_days : x.keep_days, limite = new Date(Date.now() - j * 86400e3).toISOString().slice(0, 10).replace(/-/g, "");
            var vieux = s ? (s.days || []).filter(function (y) { return y.day < limite; }).length : null; // null : liste incomplète ou illisible
            if (vieux !== 0) { textes.push(t.repriseDetail((x.kind === "rinex" ? "RINEX" : t.rtcmBrut) + (memeFormat(enregistrements(rx), x) ? " · " + x.dir : ""), j, vieux, !!(x.push || x.push_masked))); }
          });
          if (textes.length) { Vigie.confirmer(main, t.repriseQ, textes.join(" "), t.repriseOui, partir); } else { partir(); }
        }).catch(function (e) { envoi = false; VR.annoncer(o, VR.erreurTexte(lg, e), "err"); });
      }
      function partir() {
        sauver(c, function () {
          Object.keys(soumis).forEach(function (cle) {
            if (cle.indexOf(k) === 0 && soumis[cle] === VR.brouillon[cle]) { delete VR.brouillon[cle]; }
          });
          return VR.compter(k) === 0;
        }, !sansRelance(q, c) ? undefined : c.some(function (x) { return x.enabled; }) ? t.enregReprise : t.enregStop);
      }
    });
    on("type", function () {
      var numero = zone.querySelector("[data-numero]"), val = numero.value.trim();
      if (!/^\d{1,4}$/.test(val) || Number(val) < 1 || Number(val) > 4095) {
        numero.setCustomValidity(t.invalide);
        numero.reportValidity();
        return;
      }
      numero.setCustomValidity("");
      numero.value = "";
      var selecteur = '[data-messages] [data-f="rtcm-' + Number(val) + '"]';
      if (!main.querySelector(selecteur)) {
        ajoutes.push(Number(val));
        o.rendre();
      }
      main.querySelector(selecteur).focus();
    });
    main.querySelectorAll('[data-form="sortie"] [data-f="antenna"]').forEach(function (el) {
      var note = el.closest("section").querySelector("[data-note-nulle]");
      if (note) { el.addEventListener("change", function () { note.hidden = el.value !== "null"; }); }
    });
    on("essayer-caster", async function (b) {
      if (essaiCaster || envoi) return;
      var op = VR.pour(o, "essai-caster"), f = VR.lire(b.closest("section"));
      var corps = { host: f.host.trim(), port: Number(f.port), mountpoint: f.mountpoint.trim(), user: VR.txt(f.user),
        password: f.password, version: Number(f.version), tls: f.tls === "1" };
      if (!corps.host || !corps.mountpoint || !corps.password) { VR.annoncer(op, t.essaiChamps, "err"); return; }
      if (!/^\d+$/.test(f.port.trim()) || corps.port < 1 || corps.port > 65535) { VR.annoncer(op, t.portInvalide, "err"); return; }
      var edition = ouvert, saisie = saisieSortie;
      essaiCaster = true;
      VR.annoncer(op, t.essai, "");
      var ok = false, erreur;
      try {
        var resultat = await o.api("/api/setup/test-caster", { methode: "POST", corps: corps });
        ok = resultat && resultat.ok === true;
        erreur = resultat && resultat.code;
      } catch (e) { erreur = e.code; }
      essaiCaster = false;
      if (saisie !== saisieSortie || edition !== ouvert) { VR.annoncer(op, "", ""); return; }
      VR.annoncer(op, ok ? t.okCaster : t.raisonsCaster[erreur] || t.essaiErreur, ok ? "ok" : "err");
    });
    on("sortie", function (b) { enregistrerSortie(b, false); });
    on("tous", function () { enregistrerSortie(sortie.querySelector('[data-ra="sortie"]'), true); });
    function enregistrerSortie(b, confirmerTous) {
      if (envoi) return;
      var f = VR.lire(b.closest("section")), kind = b.getAttribute("data-kind"), idx = b.getAttribute("data-index");
      var ch, ancien;
      if (kind === "ntrip") {
        var origine = idx === null ? {} : q.outputs.find(function (x) { return x.index === Number(idx); });
        var filtre = filtres(origine, f);
        if (!filtre) {
          if (!confirmerTous) {
            var choix = zone.querySelector("[data-vide]");
            var volet = zone.closest("[data-options]");
            if (volet) volet.open = true;
            choix.hidden = false;
            choix.querySelector("[role=alert]").textContent = t.aucunType;
            choix.querySelector("button").focus();
            return;
          }
          filtre = { keep_types: [], drop_types: origine.drop_types || [] };
        }
        ch = { op: "caster_set", pipeline: q.id, host: (f.host || "").trim(), port: Number(f.port) || 2101, mountpoint: (f.mountpoint || "").trim(), version: Number(f.version) || 2,
          user: VR.txt(f.user), password: VR.txt(f.password), name: VR.txt(f.name), tls: f.tls === "1", drop_types: filtre.drop_types, keep_types: filtre.keep_types,
          antenna: f.antenna === "null" ? "null" : null };
        poserEnvoi(ch, f, origine);
      } else if (kind === "serial") {
        ch = { op: "local_set", pipeline: q.id, kind: "serial", device: VR.txt(f.device), baud: Number(f.baud) || 38400 };
      } else {
        ch = { op: "local_set", pipeline: q.id, kind: kind, listen: VR.txt(f.listen), max_clients: Number(f.max_clients) || 8 };
        if (kind === "ntrip_caster") {
          ch.mountpoint = VR.txt(f.mountpoint); ch.user = VR.txt(f.user); ch.password = VR.txt(f.password);
          poserEnvoi(ch, f, idx === null ? {} : q.outputs.find(function (x) { return x.index === Number(idx); }) || {});
        }
      }
      if (idx === null && !ch.user) delete ch.user;
      if (idx !== null) {
        ch.index = Number(idx);
        ancien = q.outputs.find(function (x) { return x.index === ch.index; });
        if (ancien && (ancien.user_masked ? !ch.user : (ancien.user || null) === ch.user)) delete ch.user;
        else if (ancien && ancien.user && ch.user === null) ch.user = "";
      }
      var soumise = saisieSortie, edition = ouvert, retour = VR.pour(o, "sortie");
      if (sortieInchangee(ancien, ch)) {
        VR.annoncer(retour, t.rienAChanger, "ok");
        return;
      }
      // Adresse et point de montage d'abord : leur refus vient de la Station.
      if (kind === "ntrip" && ch.host && ch.mountpoint && idx === null && !ch.password) {
        VR.annoncer(retour, t.mdpManque, "err");
        return;
      }
      sauver([ch], function () {
        if (soumise !== saisieSortie || edition !== ouvert) { return false; }
        saisieSortie = null;
        ajoutes = [];
        ouvert = null;
        delete VR.brouillon["_add:kind"];
        retour.carte = ""; // Après ajout, le formulaire fermé laisse la place à la barre d'enregistrement.
      }, kind === "ntrip" ? ch.mountpoint + " · R" + (rang + 1) : "", retour);
    }
    var confirmer = function (b, texte, fn) {
      if (b.getAttribute("data-confirme") !== "1") { b.setAttribute("data-confirme", "1"); b.lastChild.nodeValue = t.confirmer(texte); return; }
      fn();
    };
    on("retirer", function (b) {
      var i = Number(b.getAttribute("data-index")), kd = b.getAttribute("data-kind");
      confirmer(b, t.retirer, function () {
        VR.appliquer(o, lg, [kd === "ntrip" ? { op: "caster_remove", pipeline: q.id, index: i } : { op: "caster_remove", pipeline: q.id, index: i }], function () { saisieSortie = null; ouvert = null; }).catch(function () { /* affiché */ });
      });
    });
    on("deplacer", function (b) {
      var f = VR.lire(b.closest("section"));
      VR.appliquer(o, lg, [{ op: "output_move", pipeline: q.id, index: Number(b.getAttribute("data-index")), to: f.to }], function () { saisieSortie = null; ouvert = null; }).catch(function () { /* affiché */ });
    });
    // La position est relue avant l'envoi (cette page ne se relit pas seule) : rien ne part si rien ne
    // change ; sinon l'ancienne, la nouvelle et l'écart sont montrés, et rien ne part sans un oui.
    on("position", function (b) {
      if (envoi) { return; }
      var op = VR.pour(o, "position");
      var f = VR.lire(b.closest("section")), llh = [VR.lireNombre(f.lat), VR.lireNombre(f.lon), VR.lireNombre(f.h)];
      if (llh.indexOf(null) >= 0 || Math.abs(llh[0]) > 90 || Math.abs(llh[1]) > 180 || llh[2] < -500 || llh[2] > 9000) { VR.annoncer(op, t.posInvalide, "err"); return; }
      var neuve = { llh: llh, frame: f.frame.trim(), origin: f.origin.trim() }, soumis = Object.assign({}, VR.brouillon);
      if (sansTable(q)) {
        var sid = (f.station_id || "").trim();
        if (!/^\d+$/.test(sid) || Number(sid) > 4095) { VR.annoncer(op, t.sid + ". " + t.sidHint, "err"); return; }
        neuve.station_id = Number(sid);
      }
      envoi = true;
      o.api("/api/position").then(function (r) {
        envoi = false;
        var a = (r.pipelines || []).filter(function (x) { return x.id === q.id; })[0];
        if (!a) { VR.annoncer(op, t.posDisparu, "err"); return; }
        if (a.declared && !a.llh) { VR.annoncer(op, t.posCache, "err"); return; }
        // Position en service : la page la montre sans attendre la relecture.
        var enService = function (frame, origin) {
          rapport.lu = null;
          d.page.pos = r;
          q.station = Object.assign({}, q.station, { has_position: true, frame: frame, origin: origin });
          return VR.ranger(soumis, "pos:" + q.id + ":");
        };
        var pareil = a.llh && [9, 9, 4].every(function (n, i) { return a.llh[i].toFixed(n) === llh[i].toFixed(n); });
        if (neuve.station_id === undefined && pareil && (a.frame || "") === neuve.frame && (a.origin || "") === neuve.origin) {
          enService(a.frame, a.origin);
          VR.annoncer(op, t.rienAChanger, "ok");
          return;
        }
        Vigie.confirmer(main, t.posQ, comparerPosition(t, lg, a, neuve), t.posOui, function () {
          // Repère et origine vidés : "" les efface (null les laisserait).
          var changement = { op: "position_set", pipeline: q.id, lat: llh[0], lon: llh[1], h: llh[2], frame: neuve.frame, origin: neuve.origin };
          if (neuve.station_id !== undefined) changement.station_id = neuve.station_id;
          sauver([changement], function () {
            if (neuve.station_id !== undefined) q.station = Object.assign({}, q.station, { station_id: neuve.station_id });
            a.declared = true; a.llh = llh;
            return enService(neuve.frame, neuve.origin);
          }, "", op);
        });
      }).catch(function (e) { envoi = false; VR.annoncer(op, VR.erreurTexte(lg, e), "err"); });
    });
    on("groupe", function (b) {
      var f = VR.lire(b.closest("section")), st = q.station || {};
      VR.appliquer(o, lg, [{ op: "antenna_set", pipeline: q.id, antenna: st.antenna || null, antenna_serial: st.antenna_serial || null, antenna_height_m: st.antenna_height_m === undefined ? null : st.antenna_height_m,
        antenna_group: VR.txt(f.antenna_group), pco_l1_neu_mm: st.pco_l1_neu_mm || null }]).catch(function () { /* affiché */ });
    });
    on("chaines", function (b) {
      var f = VR.lire(b.closest("section")), sec = [], com = [];
      Object.keys(f).forEach(function (x) { var m = /^(secours|complete):(.*)$/.exec(x); if (m && f[x]) { (m[1] === "secours" ? sec : com).push(m[2]); } });
      // Seulement ce qui change (l'ordre des secours déjà réglés est gardé) ; rien du tout : rien
      // n'est envoyé et la station ne redémarre pas.
      var pareil = function (a, x) { return a.length === x.length && a.every(function (y) { return x.indexOf(y) >= 0; }); };
      var c = [];
      // Un récepteur de la station passe avant un flux NTRIP (VR.ordreSecours), même si une ancienne
      // configuration les a dans l'autre sens.
      var avant = q.secours || [];
      var suite = VR.ordreSecours(d.page.set, q.id, avant.filter(function (y) { return sec.indexOf(y) >= 0; }).concat(sec.filter(function (y) { return avant.indexOf(y) < 0; })));
      if (suite.join("\n") !== avant.join("\n")) { c.push({ op: "secours_set", pipeline: q.id, from: suite }); }
      if (!pareil(com, q.complete || [])) { c.push({ op: "complete_set", pipeline: q.id, from: (q.complete || []).filter(function (y) { return com.indexOf(y) >= 0; }).concat(com.filter(function (y) { return (q.complete || []).indexOf(y) < 0; })) }); }
      if (!c.length) { VR.annoncer(o, t.rienAChanger, "ok"); return; }
      VR.appliquer(o, lg, c).catch(function () { /* affiché */ });
    });
    on("suspendre", function () {
      var envoyer = function () { VR.appliquer(o, lg, [{ op: "pipeline_enable", id: q.id, enabled: q.enabled === false }]).catch(function () { /* affiché */ }); };
      var liens = q.enabled === false ? [] : dependants(t, d, q.id);
      if (q.enabled === false) { envoyer(); return; }
      if (!liens.length) liens.push(lg === "fr" ? "ce récepteur ne diffusera plus" : "this receiver will stop broadcasting");
      Vigie.confirmer(main, t.suspQ, t.suspTexte(liens.join(" ; ")), t.suspOui, envoyer);
    });
    on("retirerRx", function (b) { confirmer(b, t.retirerRx, function () { VR.appliquer(o, lg, [{ op: "receiver_remove", id: q.id }]).catch(function () { /* affiché */ }); }); });
  }

  Vigie.page({
    onglet: "reglages.html", sous: page, titre: { fr: "Réglages", en: "Settings" }, intervalle: 0,
    charger: function (api) {
      var lire = function (c) { return api(c).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); };
      // La liste de l'IGS n'est demandée que si la Station l'a (/api/antennes : fichier) : pas de 404.
      var liste = lire("/api/antennes").then(function (v) { return v && v.fichier ? lire("/api/antennes/liste") : null; });
      return Promise.all([api("/api/settings"), lire("/api/position"), liste])
        .then(function (r) { return { set: r[0], pos: r[1], ant: r[2] }; });
    },
    contenu: contenu, brancher: brancher
  });
})();

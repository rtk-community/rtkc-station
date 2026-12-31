// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Enregistrements », sous-onglets « Tous les récepteurs »
// (enregistrements.html) et « Récepteur N » (enregistrements-rN.html, N de 1 à 4). Design : dessins
// enregistrements.html, -r1, -r2, -r3 et -etats-vides, mêmes éléments que leur générateur
// (generateur/pages.py : enregistrements, page_head, card, field ; generateur/etats.py : carte).
//
// Règle (décision D6 du 16/12/2026) : les textes et les valeurs sont ceux de la Station ; ce qu'elle
// ne sait pas s'écrit « inconnu » ou « non disponible », avec la raison (D7). Sources :
//   /api/records (fichiers des sorties « file » et « rinex », par jour), /api/records/push (journal
//   des envois au dépôt, push.jsonl), /api/config (réglages des sorties : période, dépôt),
//   /api/monitor (disque de la Station), /api/vigie (récepteurs, libellés, points de montage).
// Actions : téléchargement d'un fichier ou de la journée (/api/records/file), « Réessayer »
// (POST /api/records/push/retry, propre au C), et les fonctions de l'ancien écran
// (crates/station-core/src/ui/records.js) après <!-- vigie:ajouts --> : jours par sortie, contrôle
// RINEX (/api/records/check), suppression d'un fichier, d'un jour ou d'une sélection
// (POST /api/records/delete), « Faire de la place » (POST /api/records/purge).
/* global Vigie */
(function () {
  "use strict";

  var MONO = "'IBM Plex Mono',ui-monospace,monospace";
  var DISP = "'Bricolage Grotesque','IBM Plex Sans',sans-serif";
  var LIGNES_MAX = 200; // lignes du tableau des fichiers (au-delà : compte seulement)
  var m = /enregistrements-r(\d)\.html$/.exec(location.pathname);
  var RX = m ? Number(m[1]) : 0; // 0 : tous les récepteurs ; sinon rang du récepteur (1 à 4)
  var SOUS = RX ? "enregistrements-r" + RX + ".html" : "enregistrements.html";

  var ICON = {
    disk: '<ellipse cx="12" cy="6" rx="7.5" ry="3"/><path d="M4.5 6v12c0 1.7 3.4 3 7.5 3s7.5-1.3 7.5-3V6"/><path d="M4.5 12c0 1.7 3.4 3 7.5 3s7.5-1.3 7.5-3"/>',
    down: '<path d="M12 4v11M7.500 11 12 15.500 16.500 11"/><path d="M4.500 20h15"/>',
    cast: '<path d="M12 20V12"/><path d="M8.500 15.500a5 5 0 1 1 7 0M5.500 18.500a9 9 0 1 1 13 0"/>',
    check: '<circle cx="12" cy="12" r="9"/><path d="m8 12.5 2.8 2.8L16.2 9.5"/>',
    warn: '<path d="M12 3.5 22 20H2z"/><path d="M12 10v4.5M12 17.2v.3"/>',
    stop: '<path d="M8.2 3h7.6L21 8.2v7.6L15.8 21H8.2L3 15.800V8.2z"/><path d="m9 9 6 6M15 9l-6 6"/>',
    clock: '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3.500 2"/>',
    retry: '<path d="M20 12a8 8 0 1 1-2.600-5.900"/><path d="M20 4v5h-5"/>',
    off: '<path d="M12 3v8"/><path d="M6.300 6.800a8 8 0 1 0 11.400 0"/>',
    help: '<circle cx="12" cy="12" r="9"/><path d="M9.500 9.500a2.500 2.500 0 1 1 3.500 2.300c-.700.300-1 .900-1 1.600v.600"/><path d="M12 17.200v.3"/>',
    sliders: '<path d="M4 7h9M17 7h3M4 17h3M11 17h9"/><circle cx="15" cy="7" r="2"/><circle cx="9" cy="17" r="2"/>',
    trash: '<path d="M4 7h16M9.500 7V4.500h5V7"/><path d="M6 7l1 13h10l1-13"/><path d="M10 11v6M14 11v6"/>'
  };

  // ---- textes
  var T = {
    fr: {
      titre: "Enregistrements", titreRx: function (k) { return "Enregistrements du récepteur " + k; },
      fichiersDe: function (n, sortes) { return "Fichiers " + sortes + " de" + (n > 1 ? "s " + n + " récepteurs" : " " + (n ? "1 récepteur" : "aucun récepteur")) + "."; },
      rxDe: function (lab, mp) { return lab + (mp ? ", point de montage " + mp : "") + "."; },
      parHeure: "Une heure par fichier.", parJour: "Un jour par fichier.", periodesMixtes: "Une heure ou un jour par fichier.",
      partent: "Les fichiers RINEX partent ensuite vers le dépôt de sauvegarde.",
      restent: "Aucun dépôt de sauvegarde réglé : les fichiers restent sur le boîtier.",
      aucunEnr: "Aucun enregistrement réglé pour ce récepteur.", absent: function (k, n) { return "Le récepteur " + k + " n'est pas branché (" + n + " récepteur" + (n > 1 ? "s" : "") + " réglé" + (n > 1 ? "s" : "") + ")."; },
      journee: "Télécharger la journée", journeeEnCours: function (k, n) { return "Téléchargement " + k + " sur " + n + "…"; },
      journeeFaite: function (n) { return n + " fichier" + (n > 1 ? "s" : "") + " téléchargé" + (n > 1 ? "s" : "") + "."; },
      journeeVide: "Aucun fichier aujourd'hui.", journeeEchec: function (f, e) { return "Arrêt sur " + f + " : " + e; },
      stockage: "Stockage du boîtier", utilises: function (u, t) { return u + " utilisés sur " + t; }, disqueInconnu: "occupation du disque inconnue",
      rinex: "RINEX", rtcm: "RTCM brut", autres: "autres fichiers",
      place: function (j) { return "Place pour " + j + " jour" + (j > 1 ? "s" : "") + " au rythme actuel"; },
      placeInconnue: "Rythme pas encore connu : il faut un jour complet d'enregistrement",
      fichiersAuj: "Fichiers aujourd'hui", parRx: function (n) { return "sur " + n + " récepteurs"; }, unParHeure: "un par heure", unParJour: "un par jour",
      envoyes: "Envoyés au dépôt", dernierA: function (h) { return "dernier à " + h; }, aucunEnvoi: "aucun envoi encore", sansDepot: "aucun dépôt réglé",
      attente: "En attente", essaiChaque: function (p) { return p === "daily" ? "nouvel essai chaque heure" : "nouvel essai dans 1 à 30 min"; }, rienAttente: "rien en attente",
      echec: "Échec d'envoi", aReessayer: "à réessayer", aucun: "aucun",
      fichiers: "Fichiers", auj: function (n, k) { return n + " aujourd'hui · " + k + " affiché" + (k > 1 ? "s" : ""); },
      chercher: "Chercher un fichier", chercherPh: "nom, point de montage…", recepteur: "Récepteur", tous: "Tous",
      periode: "Période", periodes: ["Aujourd'hui", "7 derniers jours", "30 derniers jours"],
      cFichier: "Fichier", cRecepteur: "Récepteur", cDebut: function (p) { return p === "daily" ? "Début (1 j)" : "Début (1 h)"; }, cTaille: "Taille", cEnvoi: "Envoi", cAction: "Action",
      envoye: "Envoyé", enAttente: "En attente", echoue: "Échec", pasEnvoi: "Pas d'envoi", pasEnvoye: "Pas envoyé", inconnu: "Inconnu",
      telecharger: function (lab, h) { return "Télécharger le fichier de " + lab + ", " + h; },
      aucunePeriode: "Aucun fichier sur cette période.",
      depot: "Dépôt de sauvegarde", destination: "Destination", methode: "Méthode", rclone: "rclone, un fichier à la fois",
      dernierOk: "Dernier envoi réussi", jamais: "aucun",
      historiqueDepot: "L’historique regroupe toutes les destinations. Après un changement de dépôt, un ancien succès ne confirme pas la réception par le nouveau dépôt.",
      unEchec: "Un envoi a échoué", echecs: function (n) { return n + " envois ont échoué"; },
      echecTexte: function (lab, h, e) { return "Fichier du " + lab + ", " + h + ". Le dépôt a répondu « " + e + " ». Le fichier reste sur le boîtier."; },
      sansMotif: "sans motif", reessayer: "Réessayer",
      relance: function (n) { return n ? "Nouvel essai lancé." : "Aucune sortie RINEX avec dépôt en marche : rien à relancer."; },
      refus: function (e) { return "Refusé : " + e; },
      // états sans donnée (dessin enregistrements-etats-vides.html)
      vide: "Vide", coupe: "Désactivé", inconnuEtq: "Inconnu", rienEncore: "Rien encore enregistré", donneeInconnue: "Donnée inconnue",
      quotidienVide: "Les fichiers enregistrés apparaîtront ici à la fin de la journée (minuit UTC).",
      videFichiers: "Les fichiers enregistrés apparaîtront ici à la fin de la première heure d'enregistrement.",
      videDepot: "Les envois vers le dépôt apparaîtront ici au premier envoi.",
      coupeFichiers: "Désactivé : enregistrement RINEX", coupeDepot: "Désactivé : envoi vers le dépôt",
      coupeTexte: "Rien n'est enregistré tant que ce réglage est coupé.",
      activerRx: function (k) { return "Activer dans Réglages › Récepteur " + k; },
      marche: "Enregistrer les mesures", enMarche: "En marche", muet: "Le disque des enregistrements ne répond plus : les mesures attendent en mémoire. La diffusion continue.", arrete: "Arrêté par vous", rxSuspendu: "Récepteur suspendu : rien n’est enregistré",
      marcheNote: "Arrêter ferme le fichier en cours et garde tous les fichiers. La diffusion des corrections continue, sans redémarrage.",
      arreteNote: "Aucun fichier n’est effacé pendant l’arrêt. Format, jours gardés et dépôt restent réglés.",
      ferme: { file: "Arrêt en cours. Le fichier en cours se ferme.", clock: "Arrêté par vous. Les dernières mesures attendent que l’heure de la Station soit sûre, puis seront publiées. Laissez la Station allumée jusque-là.", space: "Arrêté par vous. Plus de place : les dernières mesures sont gardées, mais pas encore publiées. Elles le seront dès que la place revient.", silent: "Arrêté par vous. Le disque des enregistrements ne répond plus : les dernières mesures attendent en mémoire et seront écrites dès son retour. Laissez la Station allumée jusque-là.", error: "Arrêté par vous. Le disque refuse l’écriture : le dernier fichier n’est pas publié. Ses mesures sont gardées sur le disque. Nouvel essai chaque minute.", unreadable: "Arrêté par vous. Le dernier fichier n’a pas pu être publié et ses mesures ne se lisent plus sur le disque. Vérifiez ce disque. Nouvel essai chaque minute." },
      arreteTitre: "Arrêté par vous : enregistrement des mesures", attenteReprise: "à la reprise de l’enregistrement",
      arretQ: "Arrêter l’enregistrement ?", arretOui: "Arrêter", repriseQ: "Reprendre l’enregistrement ?", repriseOui: "Reprendre et supprimer",
      arretDetail: function (n, depot) { return n + ". Le fichier en cours est fermé et gardé" + (depot ? ", puis envoyé au dépôt" : "") + ". La diffusion des corrections continue, sans redémarrage. Vous pourrez reprendre quand vous voulez, avec les mêmes réglages."; },
      repriseDetail: function (n, j, k, depot) { return n + ". La règle des " + j + " jours gardés s’applique de nouveau : " + (k > 1 ? k + " jours de fichiers plus vieux seront supprimés" : "1 jour de fichiers plus vieux sera supprimé") + " du boîtier." + (depot ? " Ce qui n’est pas encore envoyé au dépôt est gardé, sauf si vous avez choisi d’effacer les jours les plus anciens quand la place manque." : ""); },
      arretDemande: "Arrêt demandé. La diffusion continue.", arretFait: "Enregistrement arrêté. La diffusion continue.", repriseFaite: "Enregistrement repris. La suite de la période va dans un nouveau fichier.", repriseRtcm: "Enregistrement repris. La suite de l’heure va dans le même fichier.",
      basculeRelance: "Réglage enregistré. La Station redémarre, environ 10 s.", basculeEnvoi: "Envoi à la Station…",
      accesMarche: "Connectez-vous pour arrêter ou reprendre l’enregistrement.",
      aideDepot: "Les fichiers restent sur la Station. Réglez le dépôt ci-dessous pour y envoyer une copie de vos fichiers RINEX.",
      configurer: "Configurer le dépôt", transfert: "Transfert des fichiers RINEX",
      commandeTransfert: "Installez rclone sur la Station. Lancez cette commande pour le compte du service.",
      aideTransfert: "Ce formulaire ne vérifie ni la présence de rclone ni l’accès au dépôt. Indiquez le nom du dépôt puis le dossier, par exemple archives:rinex. Ne saisissez aucun mot de passe, lien ou jeton.",
      choisirRinex: "Choisissez d’abord le format RINEX dans les réglages du récepteur. Modifier un enregistrement RTCM existant remplacera cette sortie.",
      reglerRinex: "Régler l’enregistrement", sansRinex: "Aucune sortie RINEX disponible.", configIllisible: "Réglages indisponibles. Rechargez la page.",
      validerDepot: "Enregistrer le dépôt", retirerDepot: "Désactiver l’envoi", arretDepot: "L’enregistrement local est conservé.",
      depotMasque: "Un dépôt est réglé. Connectez-vous pour voir son nom ; une nouvelle adresse le remplace.",
      accesDepot: "Connectez-vous pour modifier le dépôt.", memeDepot: "Cette destination est déjà enregistrée.",
      horsFormatDepot: "Une destination est déjà enregistrée. Ce champ ne peut pas afficher son format. Enregistrer une nouvelle destination remplacera l’ancienne.",
      invalideDepot: "Utilisez nom:dossier, avec un nom rclone simple et des dossiers séparés par des barres obliques.",
      confirmeDepot: "La Station redémarrera. Si la sortie est active, elle tentera d’envoyer les fichiers RINEX à cette destination, y compris les enregistrements déjà en attente.",
      confirmeArret: "La Station redémarrera et cessera d’envoyer les fichiers de cette sortie.", inactive: "Sortie désactivée",
      attenteDepot: "Vérification et enregistrement…", modifieDepot: "La sortie a changé. Rechargez la page avant de continuer.",
      okDepot: "Réglage enregistré. La Station redémarre. Le transfert reste à vérifier dans le journal.",
      relectureDepot: "Destination enregistrée, pas encore relue sur la Station. Vérifiez le réglage après le redémarrage.",
      nonConfirmeDepot: "Enregistrement non confirmé. Vérifiez le réglage avant de recommencer.",
      inconnuFichiers: "Le disque des enregistrements ne répond pas. La valeur n'est pas zéro : elle n'est pas connue.",
      inconnuDepot: "Le dépôt ne dit pas ce qu'il a reçu. La valeur n'est pas zéro : elle n'est pas connue.",
      // fonctions de l'ancien écran
      jours: "Jours enregistrés", sortieRinex: "RINEX", sortieRtcm: "RTCM brut", numeroSortie: "sortie n° ",
      sortieMeta: function (dir, t, j) { return dir + " · " + t + " · gardé " + j + " j"; },
      dossierIndispo: "Dossier indisponible", rienEncoreJour: "rien encore",
      partielle: "Liste partielle : les tailles et nombres ne concernent que les fichiers affichés. La suppression d'un jour entier est désactivée.",
      listeEchec: function (e) { return e + " Dernière liste conservée, suppression désactivée."; },
      toutSel: "Tout sélectionner", selJour: function (j) { return "Sélectionner le jour " + j; },
      supprSel: function (n, t) { return "Supprimer la sélection (" + n + " jour" + (n > 1 ? "s" : "") + ", " + t + ")"; },
      cSel: "Choix", cJour: "Jour", cFichiers: "Fichiers", cTaille2: "Taille", cActions: "Actions",
      nFichiers: function (n) { return n + " fichier" + (n > 1 ? "s" : ""); },
      ouvrir: function (j) { return "Voir les fichiers du " + j; }, fermer: function (j) { return "Masquer les fichiers du " + j; },
      supprJour: "Supprimer le jour", jourEnCours: "Jour en cours d'enregistrement (UTC) : suppression impossible avant demain.",
      controler: "Contrôler", masquer: "Masquer le contrôle", supprimer: "Supprimer",
      telechargerF: "Télécharger",
      manquantes: function (n, l) { return n + " h manquante" + (n > 1 ? "s" : "") + " : " + l + " UTC"; },
      ecrit: function (h) { return "écrit à " + h; }, plage24: "24 h (UTC)",
      plage: function (a, b, la, lb) { return a + "–" + b + " UTC (" + la + "–" + lb + " heure locale)"; },
      controleEnCours: "contrôle en cours…",
      conforme: function (v, w) { return "Conforme au format RINEX " + v + (w ? " · " + w + " remarque(s)" : ""); },
      nonConforme: function (v, e, w) { return "Non conforme au format RINEX " + v + " : " + e + " erreur(s)" + (w ? ", " + w + " remarque(s)" : ""); },
      faits: function (q) {
        return q.epochs + " époques" + (q.first ? " de " + q.first + " à " + q.last : "") + (q.interval_s ? " · intervalle " + q.interval_s + " s" : "") +
          " · " + (q.gaps ? q.gaps + " trou(s), " + q.missing_epochs + " époque(s) manquante(s)" : "aucun trou") + " · systèmes " + (q.systems || []).join(" ");
      },
      ligne: function (n) { return "ligne " + n + " : "; }, parSat: function (n) { return "Par satellite (" + n + ")"; },
      cSat: "Sat.", cEpoques: "Époques", cPresence: "Présence", cSauts: "Sauts", cObs: "Observations",
      confSupprF: function (f) { return "Supprimer " + f + " ?"; }, confSupprJ: function (j) { return "Supprimer le jour " + j + " ?"; },
      confSupprSel: function (n) { return "Supprimer " + n + " jour" + (n > 1 ? "s" : "") + " d'enregistrement ?"; },
      definitif: "Cette suppression est définitive. Les fichiers déjà envoyés restent au dépôt.",
      annuler: "Annuler", confirmer: "Supprimer",
      supprime: function (p, t) { return p + " supprimé (" + t + ")."; },
      joursSupprimes: function (n, t) { return n + " jour(s) supprimé(s) (" + t + ")."; },
      joursPuisArret: function (n, t, e) { return n + " jour(s) supprimé(s) (" + t + "), puis arrêt : " + e; },
      place2: "Faire de la place", placeTexte: "Supprime, sur toutes les sorties, les jours d'enregistrement plus vieux que la durée choisie. Le jour en cours n'est jamais touché ; chaque purge est notée au journal.",
      placeJours: "Jours plus vieux que", placeAide: "De 1 à 3650 jours.", placeBouton: "Faire de la place",
      placeConf: function (j) { return "Supprimer les jours plus vieux que " + j + " jour" + (j > 1 ? "s" : "") + " ?"; },
      placeFaite: function (n, t) { return n + " jour(s) supprimé(s), " + t + " libérés."; }, placeInvalide: "Nombre de jours de 1 à 3650.",
      injoignable: "station injoignable"
    },
    en: {
      titre: "Recordings", titreRx: function (k) { return "Receiver " + k + " recordings"; },
      fichiersDe: function (n, sortes) { return sortes + " files from " + (n === 1 ? "1 receiver" : n ? n + " receivers" : "no receiver") + "."; },
      rxDe: function (lab, mp) { return lab + (mp ? ", mountpoint " + mp : "") + "."; },
      parHeure: "One hour per file.", parJour: "One day per file.", periodesMixtes: "One hour or one day per file.",
      partent: "RINEX files are then uploaded to backup storage.",
      restent: "No backup storage set: files stay on the unit.",
      aucunEnr: "No recording set for this receiver.", absent: function (k, n) { return "Receiver " + k + " is not connected (" + n + " receiver" + (n === 1 ? "" : "s") + " set)."; },
      journee: "Download the day", journeeEnCours: function (k, n) { return "Downloading " + k + " of " + n + "…"; },
      journeeFaite: function (n) { return n + " file" + (n === 1 ? "" : "s") + " downloaded."; },
      journeeVide: "No file today.", journeeEchec: function (f, e) { return "Stopped at " + f + ": " + e; },
      stockage: "Unit storage", utilises: function (u, t) { return u + " used of " + t; }, disqueInconnu: "disk usage unknown",
      rinex: "RINEX", rtcm: "raw RTCM", autres: "other files",
      place: function (j) { return "Room for " + j + " day" + (j === 1 ? "" : "s") + " at the current rate"; },
      placeInconnue: "Rate not known yet: one full day of recording is needed",
      fichiersAuj: "Files today", parRx: function (n) { return "from " + n + " receivers"; }, unParHeure: "one per hour", unParJour: "one per day",
      envoyes: "Uploaded", dernierA: function (h) { return "last at " + h; }, aucunEnvoi: "no upload yet", sansDepot: "no storage set",
      attente: "Pending", essaiChaque: function (p) { return p === "daily" ? "new try every hour" : "new try in 1 to 30 min"; }, rienAttente: "nothing pending",
      echec: "Upload failed", aReessayer: "to retry", aucun: "none",
      fichiers: "Files", auj: function (n, k) { return n + " today · " + k + " shown"; },
      chercher: "Search files", chercherPh: "name, mountpoint…", recepteur: "Receiver", tous: "All",
      periode: "Period", periodes: ["Today", "Last 7 days", "Last 30 days"],
      cFichier: "File", cRecepteur: "Receiver", cDebut: function (p) { return p === "daily" ? "Start (1 d)" : "Start (1 h)"; }, cTaille: "Size", cEnvoi: "Upload", cAction: "Action",
      envoye: "Uploaded", enAttente: "Pending", echoue: "Failure", pasEnvoi: "No upload", pasEnvoye: "Not uploaded", inconnu: "Unknown",
      telecharger: function (lab, h) { return "Download the " + lab + " file, " + h; },
      aucunePeriode: "No file in this period.",
      depot: "Backup repository", destination: "Destination", methode: "Method", rclone: "rclone, one file at a time",
      dernierOk: "Last successful upload", jamais: "none",
      historiqueDepot: "The upload history covers all destinations. After a change, an earlier success does not confirm delivery to the new destination.",
      unEchec: "An upload failed", echecs: function (n) { return n + " uploads failed"; },
      echecTexte: function (lab, h, e) { return lab + " file, " + h + ". The storage replied “" + e + "”. The file stays on the unit."; },
      sansMotif: "no reason given", reessayer: "Try again",
      relance: function (n) { return n ? "New try started." : "No RINEX output with storage running: nothing to retry."; },
      refus: function (e) { return "Refused: " + e; },
      vide: "Empty", coupe: "Turned off", inconnuEtq: "Unknown", rienEncore: "Nothing recorded yet", donneeInconnue: "Data unknown",
      quotidienVide: "Recorded files will appear here at the end of the day (midnight UTC).",
      videFichiers: "The recorded files will appear here at the end of the first recording hour.",
      videDepot: "The uploads to the repository will appear here at the first upload.",
      coupeFichiers: "Turned off: RINEX recording", coupeDepot: "Turned off: upload to the repository",
      coupeTexte: "Nothing is recorded while this setting is off.",
      activerRx: function (k) { return "Turn on in Settings › Receiver " + k; },
      marche: "Record measurements", enMarche: "On", muet: "The recordings disk has stopped responding: the measurements are waiting in memory. Broadcasting continues.", arrete: "Stopped by you", rxSuspendu: "Receiver suspended: nothing is recorded",
      marcheNote: "Stopping closes the current file and keeps every file. Corrections keep being broadcast, with no restart.",
      arreteNote: "No file is deleted while stopped. Format, days kept and upload settings are unchanged.",
      ferme: { file: "Stopping. The current file is being closed.", clock: "Stopped by you. The latest measurements are waiting for a reliable Station time, then will be published. Leave the Station on until then.", space: "Stopped by you. No room left: the latest measurements are kept, but not published yet. They will be as soon as there is room again.", silent: "Stopped by you. The recordings disk has stopped responding: the latest measurements are waiting in memory and will be written as soon as it is back. Leave the Station on until then.", error: "Stopped by you. The disk refuses to be written: the last file is not published. Its measurements are kept on the disk. New attempt every minute.", unreadable: "Stopped by you. The last file could not be published and its measurements can no longer be read on the disk. Check that disk. New attempt every minute." },
      arreteTitre: "Stopped by you: measurement recording", attenteReprise: "when recording resumes",
      arretQ: "Stop recording?", arretOui: "Stop", repriseQ: "Resume recording?", repriseOui: "Resume and delete",
      arretDetail: function (n, depot) { return n + ". The current file is closed and kept" + (depot ? ", then uploaded" : "") + ". Corrections keep being broadcast, with no restart. You can resume whenever you like, with the same settings."; },
      repriseDetail: function (n, j, k, depot) { return n + ". The " + j + "-day retention applies again: " + k + " older day" + (k > 1 ? "s" : "") + " of files will be deleted from the unit." + (depot ? " Files not yet uploaded are kept, unless you chose to delete the oldest days when space runs out." : ""); },
      arretDemande: "Stop requested. Broadcasting continues.", arretFait: "Recording stopped. Broadcasting continues.", repriseFaite: "Recording resumed. The rest of the period goes into a new file.", repriseRtcm: "Recording resumed. The rest of the hour goes into the same file.",
      basculeRelance: "Setting saved. The Station is restarting. Allow about 10 seconds.", basculeEnvoi: "Sending to the Station…",
      accesMarche: "Sign in to stop or resume recording.",
      aideDepot: "Files stay on the Station. Set up the repository below to send it a copy of your RINEX files.",
      configurer: "Configure destination", transfert: "RINEX file transfer",
      commandeTransfert: "Install rclone on the Station. Run this command for the service account.",
      aideTransfert: "This form does not check whether rclone is installed or whether the remote is accessible. Enter the remote name and folder, for example archives:rinex. Never enter a password, link or token.",
      choisirRinex: "First select RINEX in the receiver settings. Changing an existing RTCM recording will replace that output.",
      reglerRinex: "Recording settings", sansRinex: "No RINEX output available.", configIllisible: "Settings unavailable. Reload the page.",
      validerDepot: "Save destination", retirerDepot: "Disable upload", arretDepot: "Local recording will continue.",
      depotMasque: "A destination is set. Sign in to see its name; a new address replaces it.",
      accesDepot: "Sign in to edit the destination.", memeDepot: "This destination is already saved.",
      horsFormatDepot: "A destination is already saved. This field cannot display its format. Saving a new destination will replace the previous one.",
      invalideDepot: "Use name:folder with a simple rclone remote name and folders separated by slashes.",
      confirmeDepot: "The Station will restart. If the output is active, the Station will try to upload RINEX files to this destination, including any recordings already pending.",
      confirmeArret: "The Station will restart and stop uploading files from this output.", inactive: "Disabled output",
      attenteDepot: "Checking and saving…", modifieDepot: "The output has changed. Reload the page before continuing.",
      okDepot: "Settings saved. The Station is restarting. Check uploads in the log.",
      relectureDepot: "Upload setting saved, but not yet read back from the Station. Check it after the restart.",
      nonConfirmeDepot: "Save not confirmed. Check the settings before trying again.",
      inconnuFichiers: "The recordings disk does not answer. The value is not zero: it is not known.",
      inconnuDepot: "The repository does not say what it received. The value is not zero: it is not known.",
      jours: "Recorded days", sortieRinex: "RINEX", sortieRtcm: "Raw RTCM", numeroSortie: "output #",
      sortieMeta: function (dir, t, j) { return dir + " · " + t + " · kept " + j + " d"; },
      dossierIndispo: "Directory unavailable", rienEncoreJour: "nothing yet",
      partielle: "Partial list: sizes and counts cover displayed files only. Whole-day deletion is disabled.",
      listeEchec: function (e) { return e + " Last list retained; deletion disabled."; },
      toutSel: "Select all", selJour: function (j) { return "Select day " + j; },
      supprSel: function (n, t) { return "Delete selection (" + n + " day" + (n === 1 ? "" : "s") + ", " + t + ")"; },
      cSel: "Select", cJour: "Day", cFichiers: "Files", cTaille2: "Size", cActions: "Actions",
      nFichiers: function (n) { return n + " file" + (n === 1 ? "" : "s"); },
      ouvrir: function (j) { return "Show the files of " + j; }, fermer: function (j) { return "Hide the files of " + j; },
      supprJour: "Delete the day", jourEnCours: "Day being recorded (UTC): it cannot be deleted before tomorrow.",
      controler: "Check", masquer: "Hide the check", supprimer: "Delete",
      telechargerF: "Download",
      manquantes: function (n, l) { return n + " h missing: " + l + " UTC"; },
      ecrit: function (h) { return "written at " + h; }, plage24: "24 h (UTC)",
      plage: function (a, b, la, lb) { return a + "–" + b + " UTC (" + la + "–" + lb + " local time)"; },
      controleEnCours: "checking…",
      conforme: function (v, w) { return "Conformant to RINEX " + v + (w ? " · " + w + " remark(s)" : ""); },
      nonConforme: function (v, e, w) { return "Not conformant to RINEX " + v + ": " + e + " error(s)" + (w ? ", " + w + " remark(s)" : ""); },
      faits: function (q) {
        return q.epochs + " epochs" + (q.first ? " from " + q.first + " to " + q.last : "") + (q.interval_s ? " · interval " + q.interval_s + " s" : "") +
          " · " + (q.gaps ? q.gaps + " gap(s), " + q.missing_epochs + " missing epoch(s)" : "no gap") + " · systems " + (q.systems || []).join(" ");
      },
      ligne: function (n) { return "line " + n + ": "; }, parSat: function (n) { return "Per satellite (" + n + ")"; },
      cSat: "Sat.", cEpoques: "Epochs", cPresence: "Presence", cSauts: "Slips", cObs: "Observations",
      confSupprF: function (f) { return "Delete " + f + "?"; }, confSupprJ: function (j) { return "Delete day " + j + "?"; },
      confSupprSel: function (n) { return "Delete " + n + " recording day" + (n === 1 ? "" : "s") + "?"; },
      definitif: "This deletion is final. Files already uploaded stay in the repository.",
      annuler: "Cancel", confirmer: "Delete",
      supprime: function (p, t) { return p + " deleted (" + t + ")."; },
      joursSupprimes: function (n, t) { return n + " day(s) deleted (" + t + ")."; },
      joursPuisArret: function (n, t, e) { return n + " day(s) deleted (" + t + "), then stopped: " + e; },
      place2: "Free up space", placeTexte: "Deletes, on every output, the recording days older than the chosen age. The current day is never touched; each purge is written to the log.",
      placeJours: "Days older than", placeAide: "From 1 to 3650 days.", placeBouton: "Free up space",
      placeConf: function (j) { return "Delete the days older than " + j + " day" + (j === 1 ? "" : "s") + "?"; },
      placeFaite: function (n, t) { return n + " day(s) deleted, " + t + " freed."; }, placeInvalide: "Number of days from 1 to 3650.",
      injoignable: "station unreachable"
    }
  };

  // ---- éléments du dessin (generateur/gen.py, pages.py, etats.py)
  var esc = Vigie.esc;
  function a(col, pct) { return "color-mix(in srgb," + col + " " + pct + "%,transparent)"; }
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
    var mt = meta ? '<span style="margin-left:auto;font-family:' + MONO + ';font-size:12px;color:var(--mut);text-align:right">' + esc(meta) + "</span>" : "";
    return '<div style="display:flex;align-items:center;gap:10px;margin-bottom:18px"><span style="color:var(--mut);display:flex">' + ico(icon, 18) + "</span>" +
      '<h2 style="margin:0;font-family:' + DISP + ';font-size:18px;font-weight:600;letter-spacing:-.01em">' + esc(title) + "</h2>" + mt + "</div>";
  }
  var BTN = "display:inline-flex;align-items:center;justify-content:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;font:600 14px 'IBM Plex Sans',sans-serif;cursor:pointer;";
  function btn(text, icon, attr, rouge) {
    var st = rouge ? "background:var(--err);color:var(--onacc);border:1px solid var(--err)" : "background:transparent;color:var(--ink);border:1px solid var(--line)";
    return '<button type="button"' + (attr || "") + ' style="' + BTN + st + '">' + (icon ? ico(icon, 16, "currentColor", 2) : "") + esc(text) + "</button>";
  }
  function kv(k, v) {
    return '<div style="display:flex;justify-content:space-between;gap:12px;align-items:baseline;padding:9px 0;border-top:1px solid var(--line)">' +
      '<span style="font-size:13px;color:var(--mut)">' + esc(k) + '</span><span style="font-family:' + MONO + ';font-size:13.500px;color:var(--ink);text-align:right">' + esc(v) + "</span></div>";
  }
  function field(id, label, ctl) { return '<div class="fd "><label for="' + id + '">' + esc(label) + "</label>" + ctl + "</div>"; }
  function tile(label, val, c, sub) {
    return '<div class="p c3" style="display:flex;flex-direction:column;gap:6px;padding:18px"><span style="font-size:12.5px;color:var(--mut)">' + esc(label) + "</span>" +
      '<div><span class="kpi" style="font-family:' + MONO + ";font-weight:500;color:" + (c || "var(--ink)") + '">' + esc(val) + '</span> <span style="color:var(--ink2);font-size:13px"></span></div>' +
      '<span style="font-size:12px;color:var(--mut)">' + esc(sub) + "</span></div>";
  }
  // État sans donnée d'un bloc (generateur/etats.py, carte) : vide, coupé ou inconnu.
  function etatVide(lg, cls, icone, titre, etat, texte, action) {
    var t = T[lg];
    var e = { vide: ["clock", t.vide, t.rienEncore], coupe: ["off", t.coupe, null], inconnu: ["help", t.inconnuEtq, t.donneeInconnue] }[etat];
    return '<section class="p ' + cls + '"><div style="display:flex;align-items:center;gap:10px;margin-bottom:14px;min-width:0"><span style="color:var(--mut);display:flex">' + ico(icone, 18) + "</span>" +
      '<h3 style="margin:0;font-family:' + DISP + ';font-size:17px;font-weight:600;letter-spacing:-.01em;min-width:0">' + esc(titre) + "</h3>" +
      '<span class="etq" style="margin-left:auto">' + ico(e[0], 13, "currentColor", 2) + "<span>" + esc(e[1]) + "</span></span></div>" +
      '<div class="vide" role="status"><span class="vi">' + ico(e[0], 20) + '</span><div style="min-width:0"><p class="vt">' + esc(texte[0] || e[2]) + '</p><p class="vx">' + esc(texte[1]) + "</p>" +
      (action || "") + "</div></div></section>";
  }
  function va(href, icone, texte, attr) { return '<a class="va" href="' + esc(href) + '"' + (attr || "") + ">" + ico(icone, 16) + "<span>" + esc(texte) + "</span></a>"; }
  // Mêmes règles que le générateur : encre des mots d'état.
  function inks(html) { return html.replace(/(^|[^\w-])color:var\(--(ok|warn|err|G|E)\)/g, "$1color:var(--$2t)"); }
  function langue() { return document.documentElement.lang === "en" ? "en" : "fr"; }

  // ---- outils
  function nb(v) { return typeof v === "number" && isFinite(v) ? v : null; }
  function deux(n) { return String(n).padStart(2, "0"); }
  function hm(d) { return deux(d.getHours()) + ":" + deux(d.getMinutes()); }
  function hmUtc(d) { return deux(d.getUTCHours()) + ":" + deux(d.getUTCMinutes()); }
  function taille(n, lg) {
    if (nb(n) === null) { return "—"; }
    var u = lg === "en" ? ["B", "kB", "MB", "GB"] : ["o", "ko", "Mo", "Go"];
    var k = n >= 1e9 ? 3 : n >= 1e6 ? 2 : n >= 1e3 ? 1 : 0, v = n / Math.pow(1000, k);
    return Vigie.nombre(v, lg, k === 0 || v >= 10 ? 0 : 1) + " " + u[k];
  }
  function jourTexte(day) { return day.slice(0, 4) + "-" + day.slice(4, 6) + "-" + day.slice(6); }
  function jourUtc(ms) { var d = new Date(ms); return d.getUTCFullYear() + deux(d.getUTCMonth() + 1) + deux(d.getUTCDate()); }
  function dateCourte(ms, lg) {
    var d = new Date(ms), p = {};
    new Intl.DateTimeFormat(lg === "en" ? "en-GB" : "fr-FR", { day: "numeric", month: "short" }).formatToParts(d).forEach(function (x) { p[x.type] = x.value; });
    return p.day + " " + (lg === "en" ? String(p.month).slice(0, 3) : p.month) + " " + hm(d);
  }
  function quand(ms, lg) { return new Date(ms).toDateString() === new Date().toDateString() ? hm(new Date(ms)) : dateCourte(ms, lg); }
  // Période d'un fichier d'après son nom long IGS (…_R_AAAAJJJHHMM_01H_…) ou un fichier RTCM horaire
  // « HH.rtcm3 » dans son dossier du jour (UTC) ; null sinon.
  // « -2 », « -3 »… : parties suivantes de la même période (numéro de station ou antenne changés, reprise).
  function periodeDe(nom, day) {
    var x = /_[A-Z]_(\d{4})(\d{3})(\d{2})(\d{2})_(\d{2})([MHD])(?:-\d+)?_/.exec(nom);
    if (x) {
      var s = Date.UTC(+x[1], 0, +x[2], +x[3], +x[4]);
      return { start: s, end: s + (+x[5]) * { M: 60e3, H: 3600e3, D: 86400e3 }[x[6]], horaire: x[5] === "01" && x[6] === "H" };
    }
    var r = /^(\d{2})(?:-\d+)?\.rtcm3$/.exec(nom);
    if (r && /^\d{8}$/.test(day)) {
      var s2 = Date.UTC(+day.slice(0, 4), +day.slice(4, 6) - 1, +day.slice(6), +r[1]);
      return { start: s2, end: s2 + 3600e3, horaire: true };
    }
    return null;
  }

  // ---- données
  var etat = { cherche: "", periode: 1, open: {}, sel: {}, qc: {}, msg: null, busy: false, journee: null, relance: null, place: null };
  var viserJours = location.hash === "#enr-jours", viserDepot = location.hash === "#depot", outils, observerJours;
  window.addEventListener("hashchange", function () {
    viserJours = location.hash === "#enr-jours";
    viserDepot = location.hash === "#depot";
    etat.open = {};
    if (outils) { outils.rendre(); }
  });

  function charger(api) {
    var lireErr = function (c) {
      return api(c).then(function (v) { return { v: v }; }, function (e) { if (e instanceof Vigie.Muet) { throw e; } return { err: e && e.message ? String(e.message) : "?", code: e && e.code }; });
    };
    return Promise.all([lireErr("/api/records"), lireErr("/api/records/push?limit=500"), lireErr("/api/config"), lireErr("/api/monitor")])
      .then(function (r) { return { records: r[0], push: r[1], config: r[2], monitor: r[3] }; });
  }

  // Chaînes de la page : rang (1 à 4), identifiant, libellé, point de montage.
  function recepteurs(d, o) {
    var ids = o.chaines(d), st = d.status && Array.isArray(d.status.pipelines) ? d.status.pipelines : [];
    var l = ids.length ? ids : st, physique = 0;
    return l.map(function (x, k) {
      return { k: k + 1, reglage: x.derived ? 0 : ++physique, id: x.id, label: x.label || "", mp: x.mountpoint || "" };
    });
  }
  function derive(lg) { return lg === "fr" ? "Flux dérivé" : "Derived stream"; }
  function nomRx(lg, r) {
    return r ? (r.label || (r.reglage ? T[lg].cRecepteur + " " + r.reglage : r.id)) : "—";
  }
  function reglageSortie(cfg, pipeline, index) {
    var ps = cfg && Array.isArray(cfg.pipeline) ? cfg.pipeline : [];
    for (var i = 0; i < ps.length; i++) {
      if (ps[i].id === pipeline && Array.isArray(ps[i].output)) { return ps[i].output[index] || null; }
    }
    return null;
  }

  // Enregistrement arrêté par l'utilisateur, ou récepteur suspendu ; faux si les réglages ne sont pas lus.
  function arretee(x, s) { var r = reglageSortie(x.cfg, s.pipeline, s.index); return !!r && r.enabled === false; }
  // Arrêt pas encore fini : « file », le fichier en cours se ferme ; « clock », ses mesures attendent l'heure sûre.
  function etatSortie(x, s) {
    var p = x.chaines.filter(function (y) { return y.id === s.pipeline; })[0];
    return p && p.outputs && p.outputs[s.index];
  }
  function fermeture(x, s) {
    var e = etatSortie(x, s);
    return arretee(x, s) && e && T.fr.ferme[e.stopping] ? e.stopping : null;
  }
  function toutArrete(x) { return x.outs.length > 0 && x.outs.every(function (s) { return arretee(x, s); }); }

  // Analyse : sorties de la page, fichiers, état d'envoi de chaque fichier.
  function analyser(lg, d, o) {
    var pg = d.page || {}, rxs = recepteurs(d, o);
    var dans = RX ? rxs.filter(function (r) { return r.k === RX; }) : rxs;
    var parId = {};
    rxs.forEach(function (r) { parId[r.id] = r; });
    var rec = pg.records && pg.records.v, recErr = pg.records ? pg.records.err : null;
    var toutes = rec && Array.isArray(rec.recordings) ? rec.recordings : [];
    var outs = toutes.filter(function (x) { return dans.some(function (r) { return r.id === x.pipeline; }); });
    var cfg = pg.config && pg.config.v;
    var push = pg.push && pg.push.v && Array.isArray(pg.push.v.outputs) ? pg.push.v.outputs : [];
    var pushErr = pg.push ? pg.push.err : null;
    var envois = {}; // "pipeline|index" -> rapport
    push.forEach(function (p) { envois[p.pipeline + "|" + p.index] = p; });
    var aujourdhui = jourUtc(Date.now()), files = [];
    outs.forEach(function (x) {
      var rg = reglageSortie(cfg, x.pipeline, x.index) || {};
      var e = x.kind === "rinex" ? envois[x.pipeline + "|" + x.index] : null;
      var recent = e && e.report && Array.isArray(e.report.recent) ? e.report.recent : [];
      var dernier = {};
      recent.forEach(function (r) { if (r.file && !dernier[r.file]) { dernier[r.file] = r; } });
      var plusVieux = recent.length ? Date.parse(recent[recent.length - 1].at_utc) : null;
      var plein = e && e.report && recent.length >= 500;
      (Array.isArray(x.days) ? x.days : []).forEach(function (j) {
        (Array.isArray(j.files) ? j.files : []).forEach(function (f) {
          var p = periodeDe(f.name, j.day), mod = Date.parse(f.modified_utc);
          var s = "aucun";
          if (e && e.push) {
            var r = dernier[f.name];
            if (r) { s = r.state === "sent" ? "envoye" : "echec"; } else if (e.journal === "unreadable" || plein) { s = "inconnu"; } else if (plusVieux !== null && isFinite(mod) && mod < plusVieux) { s = "pasEnvoye"; } else { s = "attente"; }
          }
          files.push({ out: x, rx: parId[x.pipeline], day: j.day, name: f.name, size: f.size, mod: mod, debut: p ? p.start : (isFinite(mod) ? mod : null),
            periode: p, etat: s, envoi: s === "echec" ? dernier[f.name] : null, periodeReglee: rg.period || null });
        });
      });
    });
    files.sort(function (u, v) { return (v.debut || 0) - (u.debut || 0) || (u.rx ? u.rx.k : 9) - (v.rx ? v.rx.k : 9) || (u.name < v.name ? -1 : 1); });
    var pushs = push.filter(function (p) { return p.push && dans.some(function (r) { return r.id === p.pipeline; }); });
    return { rxs: rxs, dans: dans, outs: outs, toutes: toutes, rec: rec, recErr: recErr, recMuet: !!pg.records && pg.records.code === "disk_silent", files: files, aujourdhui: aujourdhui, cfg: cfg,
      chaines: d.status && Array.isArray(d.status.pipelines) ? d.status.pipelines : [],
      pushs: pushs, pushErr: pushErr, monitor: pg.monitor && pg.monitor.v, partial: !!(rec && rec.partial) };
  }

  // ---- page
  function contenu(lg, d, o) {
    var x = analyser(lg, d, o);
    if (!x.rxs.length && d.status && Array.isArray(d.status.pipelines)) return VigieVue.sansRecepteur(lg, T[lg].titre);
    var html = entete(lg, x) + '<div class="g">' + marche(lg, x) + stockage(lg, x) + tuiles(lg, x) + tableau(lg, x) + depot(lg, x) + "</div>";
    html += "\n<!-- vigie:ajouts -->\n" + '<div class="g">' + campagne(lg) + '</div>' + reglagesDepot(lg, x) + ajouts(lg, x);
    return inks(html);
  }

  function periodesDe(x) {
    var p = {};
    x.outs.forEach(function (s) { var r = reglageSortie(x.cfg, s.pipeline, s.index); p[s.kind === "rinex" ? (r && r.period) || "hourly" : "hourly"] = 1; });
    return Object.keys(p);
  }
  function entete(lg, x) {
    var t = T[lg], sortes = {}, txt;
    x.outs.forEach(function (s) { sortes[s.kind === "rinex" ? t.rinex : t.rtcm] = 1; });
    var ps = periodesDe(x), per = ps.length > 1 ? t.periodesMixtes : ps[0] === "daily" ? t.parJour : t.parHeure;
    var suite = toutArrete(x) ? t.arrete + "." : (x.outs.length ? per + " " : "") + (x.pushs.length ? t.partent : t.restent);
    if (RX) {
      var r = x.dans[0];
      txt = r ? t.rxDe(nomRx(lg, r), r.mp) + " " + (x.outs.length ? suite : t.aucunEnr) : t.absent(RX, x.rxs.length);
    } else {
      var n = x.rxs.length, so = Object.keys(sortes).join(lg === "en" ? " and " : " et ") || (lg === "en" ? "Recorded" : "enregistrés");
      txt = t.fichiersDe(n, so) + " " + suite;
    }
    var auj = x.files.filter(function (f) { return f.day === x.aujourdhui; });
    var titre = RX ? t.titreRx(r ? r.reglage : RX) : t.titre;
    if (RX && r && !r.reglage) { titre = lg === "fr" ? "Enregistrements du flux dérivé" : "Derived stream recordings"; }
    var ph = '<div class="ph"><div><h1>' + esc(titre) + "</h1><p>" + esc(txt) + '</p></div><div style="display:flex;gap:10px;flex-wrap:wrap;align-items:center">' +
      btn(t.journee, "down", ' data-journee' + (auj.length && !etat.journee ? "" : " disabled")) + "</div></div>";
    return ph;
  }

  // Un interrupteur par enregistrement : un récepteur peut en avoir plusieurs (RINEX, RTCM brut).
  function nomEnr(lg, x, s) {
    var rx = x.rxs.filter(function (r) { return r.id === s.pipeline; })[0];
    var freres = x.outs.filter(function (y) { return y.pipeline === s.pipeline && y.kind === s.kind; });
    return nomRx(lg, rx) + " · " + (s.kind === "rinex" ? T[lg].rinex : T[lg].rtcm) + (freres.length > 1 ? " · " + s.dir : "");
  }
  function marche(lg, x) {
    var t = T[lg], ps = x.cfg && Array.isArray(x.cfg.pipeline) ? x.cfg.pipeline : [];
    var lignes = x.outs.map(function (s, i) {
      if (!reglageSortie(x.cfg, s.pipeline, s.index)) { return ""; }
      var on = !arretee(x, s), fin = fermeture(x, s), nom = nomEnr(lg, x, s), m = etat.marche && etat.marche.cle === s.pipeline + "|" + s.index ? etat.marche : null;
      // « Arrêté » seulement une fois le fichier en cours fermé.
      if (m && m.demande && !on && !fin && (etatSortie(x, s) || {}).state === "disabled") { m = { text: t.arretFait }; }
      var susp = ps.some(function (p) { return p.id === s.pipeline && p.enabled === false; });
      return '<div style="display:flex;align-items:center;gap:14px;padding:14px 0;border-top:1px solid var(--line)"><div style="flex:1;min-width:0"><div style="font-weight:600;font-size:14.5px;overflow-wrap:anywhere">' + esc(nom) +
        '</div><div data-etat-enr style="font-size:13.5px;color:var(--ink2);line-height:1.5">' + esc(on ? (susp ? t.rxSuspendu : (etatSortie(x, s) || {}).disk_silent ? t.muet : t.enMarche) : fin ? t.ferme[fin] : t.arrete + ". " + t.arreteNote) + "</div>" + (m ? statut(m) : "") + "</div>" +
        '<span role="switch" tabindex="0" class="interrupteur" data-marche="' + i + '" aria-checked="' + on + '" aria-label="' + esc(t.marche + " · " + nom) + '"' +
        (etat.bascule ? ' aria-disabled="true"' : "") + "><span></span></span></div>";
    }).join("");
    return lignes && '<section class="p c12" id="enr-marche">' + panelHead("disk", t.marche, "") +
      '<p style="margin:0 0 14px;font-size:14px;line-height:1.55;color:var(--ink2)">' + esc(t.marcheNote) + "</p>" + lignes + "</section>";
  }
  function brancherMarche(main, lg, x, o) {
    var t = T[lg];
    clearTimeout(etat.suivi);
    if (x.outs.some(function (s) { return fermeture(x, s) === "file"; })) { etat.suivi = setTimeout(o.rafraichir, 3000); }
    main.querySelectorAll("[data-marche]").forEach(function (el) {
      var s = x.outs[Number(el.getAttribute("data-marche"))], r = reglageSortie(x.cfg, s.pipeline, s.index), on = r.enabled !== false;
      function dire(text, err, demande) {
        etat.marche = { cle: s.pipeline + "|" + s.index, text: text, err: err, demande: demande };
        o.rendre();
        var b = document.querySelector('[data-lang]:not([hidden]) main [data-marche="' + el.getAttribute("data-marche") + '"]');
        if (b) { b.focus({ preventScroll: true }); }
      }
      function envoyer() {
        etat.bascule = true;
        dire(t.basculeEnvoi);
        o.api("/api/config").then(function (cfg) {
          var a = reglageSortie(cfg, s.pipeline, s.index);
          if (!a || a.kind !== r.kind || a.dir !== r.dir || (a.enabled !== false) !== on) { throw new Error(t.modifieDepot); }
          return o.api("/api/settings/apply", { methode: "POST", corps: { change: { op: "output_enable", pipeline: s.pipeline, index: s.index, enabled: !on } } });
        }).then(function (rep) {
          if (!rep || rep.applied !== true) { throw new Error(t.nonConfirmeDepot); }
          etat.bascule = false;
          dire(rep.restart_in_s ? t.basculeRelance : on ? t.arretDemande : s.kind === "rinex" ? t.repriseFaite : t.repriseRtcm, false, on && !rep.restart_in_s);
          setTimeout(o.rafraichir, rep.restart_in_s ? 2500 : 0);
        }).catch(function (e) { etat.bascule = false; dire(e && e.statut === 401 ? t.accesMarche : t.refus(erreur(e)), true); });
      }
      function basculer() {
        if (etat.bascule) { return; }
        if (on) { Vigie.confirmer(main, t.arretQ, t.arretDetail(nomEnr(lg, x, s), !!(r.push || r.push_masked)), t.arretOui, envoyer); return; }
        // Reprise : la règle des jours gardés s'applique de nouveau, dit avant s'il y a de quoi supprimer.
        var limite = jourUtc(Date.now() - r.keep_days * 86400e3);
        var vieux = (s.days || []).filter(function (j) { return j.day < limite; }).length;
        if (vieux) { Vigie.confirmer(main, t.repriseQ, t.repriseDetail(nomEnr(lg, x, s), r.keep_days, vieux, !!(r.push || r.push_masked)), t.repriseOui, envoyer); } else { envoyer(); }
      }
      el.addEventListener("click", basculer);
      el.addEventListener("keydown", function (ev) { if (ev.key === " " || ev.key === "Enter") { ev.preventDefault(); basculer(); } });
    });
  }

  function stockage(lg, x) {
    var t = T[lg], h = x.monitor && x.monitor.host, tot = h ? nb(h.disk_total_gb) : null, pct = h ? nb(h.disk_used_pct) : null;
    var rin = 0, rtc = 0;
    x.toutes.forEach(function (s) { if (s.kind === "rinex") { rin += nb(s.size) || 0; } else { rtc += nb(s.size) || 0; } });
    var total = tot !== null ? tot * 1e9 : null, used = total !== null && pct !== null ? total * pct / 100 : null;
    var autres = used !== null ? Math.max(0, used - rin - rtc) : null;
    var w = function (v) { return total ? Math.max(0, Math.min(100, Math.round(v / total * 100))) : 0; };
    var lib = used !== null ? t.utilises(taille(used, lg), taille(total, lg)) : t.disqueInconnu;
    // Rythme : moyenne des jours complets (avant aujourd'hui, UTC) des 7 derniers jours, toutes sorties.
    var parJour = {};
    x.toutes.forEach(function (s) { (s.days || []).forEach(function (j) { if (j.day < x.aujourdhui) { parJour[j.day] = (parJour[j.day] || 0) + (nb(j.size) || 0); } }); });
    var js = Object.keys(parJour).sort().slice(-7), rythme = js.length ? js.reduce(function (s, k) { return s + parJour[k]; }, 0) / js.length : 0;
    var place = used !== null && rythme > 0 ? t.place(Math.floor((total - used) / rythme)) : t.placeInconnue;
    var leg = function (col, txt) {
      return '<span><span aria-hidden="true" style="display:inline-block;width:10px;height:10px;border-radius:2px;background:' + col + '"></span> ' + esc(txt) + "</span>";
    };
    return '<div class="p c12" style="display:flex;flex-direction:column;gap:10px"><div style="display:flex;justify-content:space-between;gap:12px;flex-wrap:wrap;font-size:13.5px"><span style="font-weight:600">' +
      esc(t.stockage) + '</span><span style="font-family:' + MONO + ';color:var(--ink2)">' + esc(lib) + "</span></div>\n" +
      '<div role="img" aria-label="' + esc(lib) + '" style="display:flex;height:12px;border-radius:6px;overflow:hidden;background:var(--p2)"><div style="width:' + w(rin) +
      '%;background:var(--G)"></div><div style="width:' + w(rtc) + '%;background:var(--E)"></div><div style="width:' + (autres !== null ? w(autres) : 0) + '%;background:var(--B)"></div></div>\n' +
      '<div style="display:flex;gap:6px 18px;flex-wrap:wrap;font-size:12.5px;color:var(--ink2)">' + leg("var(--G)", t.rinex + " " + taille(rin, lg)) + leg("var(--E)", t.rtcm + " " + taille(rtc, lg)) +
      leg("var(--B)", t.autres + " " + (autres !== null ? taille(autres, lg) : "—")) + '<span style="margin-left:auto;color:var(--mut)">' + esc(place) + "</span></div></div>";
  }

  // Prévision à la demande : toutes les chaînes partagent les mêmes volumes,
  // même dans l'onglet d'un seul récepteur. Un instantané, sans écriture.
  var C = {
    fr: {
      titre: "Capacité jusqu’à la fin du chantier", fin: "Fin de campagne à 00 h UTC", calcul: "Calculer", attente: "Calcul en cours…",
      aide: "Toutes les chaînes. Chaque journée entamée compte en entier. Aucun gain de place par effacement ou transfert.",
      date: "Choisissez une date après le jour UTC en cours sur la Station.", lecture: "Impossible de lire la prévision sur la Station.",
      montage: "Volume indisponible. Vérifiez la table de montages et les disques des enregistrements.",
      mesureAbsente: "Volume indisponible. La place libre ou la réserve n’a pas pu être mesurée.",
      partiel: "Liste des fichiers incomplète. Le rythme ne peut pas être estimé.", historique: "Historique insuffisant pour",
      journaux: "Journaux de la Station", jours: "jours prévus", releve: "Relevé", systeme: "système", marge: "Marge prévue", manque: "Il manque",
      finLe: "Fin le", unJour: "jour prévu", unReleve: "j observé",
      libre: "Libre", reserve: "Réserve", engage: "Fichiers à terminer", ecritures: "Écritures prévues", jour: "/jour", mesure: "j observés",
      depot: "Sans confirmation du dépôt", depotInconnu: "État des transferts incomplet", aucun: "Aucune sortie active.",
      presents: "Journaux disponibles", absents: "Seuls ces journaux sont comptés. Un journal absent peut n’avoir jamais reçu d’événement ou avoir été effacé.",
      methode: "Moyenne par sortie sur les jours enregistrés parmi les sept derniers jours UTC terminés. Les journaux Vigie sont comptés sur leur période observée. La réserve est déduite une fois par volume. L’état des dépôts couvre ces sept jours et aujourd’hui. Tous les fichiers en attente occupent déjà de la place."
    },
    en: {
      titre: "Storage through the end of fieldwork", fin: "Campaign end at 00:00 UTC", calcul: "Calculate", attente: "Calculating…",
      aide: "All receivers. Each partial day counts as a full day. No space reclaimed through deletion or transfer.",
      date: "Choose a date after the current UTC day on the Station.", lecture: "Could not read the forecast from the Station.",
      montage: "Volume unavailable. Check the mount table and recording drives.",
      mesureAbsente: "Volume unavailable. Free space or reserve could not be measured.",
      partiel: "Incomplete file list. The recording rate cannot be estimated.", historique: "Insufficient history for",
      journaux: "Station logs", jours: "days projected", releve: "Measured", systeme: "system", marge: "Projected margin", manque: "Shortfall",
      finLe: "End date", unJour: "day projected", unReleve: "day sampled",
      libre: "Free", reserve: "Reserve", engage: "Files to finish", ecritures: "Projected writes", jour: "/day", mesure: "days sampled",
      depot: "Not confirmed by the destination", depotInconnu: "Incomplete transfer status", aucun: "No active output.",
      presents: "Available logs", absents: "Only these logs are counted. A missing log may never have received an event or may have been deleted.",
      methode: "Each output uses its recorded days over the past seven completed UTC days. Vigie logs use their observed period. The reserve is deducted once per volume. Transfer status covers these seven days and today. All pending files already occupy disk space."
    }
  };
  var finCampagne = "", estimation = null;
  function prevision(rec, push, fin) {
    var c = rec && rec.campaign, jour = 86400e3, date = Date.parse(fin + "T00:00:00Z");
    if (!c || !Number.isSafeInteger(c.now_ms) || !Array.isArray(rec.recordings)) { return { erreur: "lecture" }; }
    if (!isFinite(date) || jourTexte(jourUtc(date)) !== fin || date <= c.now_ms) { return { erreur: "date" }; }
    var auj = jourUtc(c.now_ms), debut = jourUtc(c.now_ms - 7 * jour), jours = Math.ceil((date - c.now_ms) / jour);
    var parVolume = new Map(), inconnu = false, incomplet = false, actif = false;
    function octets(v) { return Number.isSafeInteger(v) && v >= 0; }
    function volume(s) {
      if (!s || !octets(s.volume)) { inconnu = true; return null; }
      if (![s.free, s.reserve, s.committed].every(octets)) { incomplet = true; return null; }
      var v = parVolume.get(s.volume);
      if (!v) {
        v = { id: s.volume, systeme: s.system, libre: s.free, reserve: s.reserve, engage: 0, taux: 0,
          lignes: [], manque: [], depot: false, attente: 0, incomplet: false };
        parVolume.set(s.volume, v);
      }
      v.libre = Math.min(v.libre, s.free);
      v.reserve = Math.max(v.reserve, s.reserve);
      v.engage += s.committed;
      return v;
    }
    function rythme(v, nom, tailleJours, n) {
      if (!octets(tailleJours) || !Number.isInteger(n) || n < 1 || n > 7) { v.manque.push(nom); return; }
      v.lignes.push({ nom: nom, taux: tailleJours / n, jours: n });
      v.taux += tailleJours / n;
    }
    rec.recordings.forEach(function (s) {
      var st = s.storage, v = volume(st);
      if (!v) { return; }
      var nom = (s.kind === "rinex" ? "RINEX" : "RTCM") + " · " + s.pipeline + " #" + (s.index + 1);
      var historique = (s.days || []).filter(function (j) { return j.day >= debut && j.day < auj; });
      if (typeof st.active !== "boolean") { incomplet = true; return; }
      if (st.active) {
        actif = true;
        var somme = historique.reduce(function (a, j) { return octets(j.size) && j.size > 0 ? a + j.size : NaN; }, 0);
        rythme(v, nom, s.unavailable ? null : somme, historique.length);
      }
      if (!st.push) { return; }
      v.depot = true;
      var p = push && Array.isArray(push.outputs) && push.outputs.find(function (x) { return x.pipeline === s.pipeline && x.index === s.index; });
      if (!p || !p.push || p.journal === "unreadable") { v.incomplet = true; return; }
      var recent = p.report && p.report.recent || [], dernier = new Map();
      recent.forEach(function (r) { if (!dernier.has(r.file)) { dernier.set(r.file, r.state); } });
      (s.days || []).forEach(function (j) {
        (j.files || []).forEach(function (f) {
          if (!dernier.has(f.name) && recent.length >= 500) { v.incomplet = true; }
          else if (dernier.get(f.name) !== "sent" && octets(f.size)) { v.attente += f.size; }
        });
      });
    });
    var logs = volume(c.storage);
    if (logs) {
      rythme(logs, null, c.logs && c.logs.bytes, c.logs && c.logs.days);
      if (c.logs && c.logs.available < c.logs.total) { logs.presents = c.logs.available + "/" + c.logs.total; }
    }
    if (inconnu || rec.partial) { return { erreur: inconnu ? "montage" : "partiel" }; }
    if (incomplet) { return { erreur: "mesureAbsente" }; }
    if (!actif) { return { erreur: "aucun" }; }
    var volumes = [];
    parVolume.forEach(function (v) {
      v.besoin = Math.ceil(v.taux * jours);
      v.marge = v.libre - v.reserve - v.engage - v.besoin;
      if (v.lignes.length || v.manque.length || v.engage || v.depot) { volumes.push(v); }
    });
    return { jours: jours, date: c.now_ms, fin: date, volumes: volumes };
  }

  function campagne(lg) {
    var t = C[lg], r = estimation, html = "";
    if (r && r.erreur) { html = '<p class="note err">' + esc(t[r.erreur]) + "</p>"; }
    if (r && r.volumes) {
      var fin = new Intl.DateTimeFormat(lg === "en" ? "en-GB" : "fr-FR", { day: "numeric", month: "long", year: "numeric", timeZone: "UTC" }).format(r.fin);
      html = '<p style="font-size:13px;color:var(--ink2)">' + esc(t.finLe + " " + fin + " · " + r.jours + " " + (r.jours === 1 ? t.unJour : t.jours) +
        " · " + t.releve + " " + new Date(r.date).toISOString().slice(0, 16).replace("T", " ") + " UTC") + "</p>";
      html += '<div style="display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,290px),1fr));gap:14px">';
      r.volumes.forEach(function (v) {
        html += '<div style="min-width:0;overflow-wrap:anywhere;border:1px solid var(--line);border-radius:12px;padding:14px"><strong>' +
          esc("Volume " + v.id + (v.systeme ? " · " + t.systeme : "")) + "</strong>";
        if (v.manque.length) {
          html += '<p class="note err">' + esc(t.historique + " " + v.manque.map(function (s) { return s || t.journaux; }).join(", ")) + "</p>";
        } else {
          html += '<p style="font-size:18px;font-weight:600;color:var(--' + (v.marge < 0 ? "err" : "ok") + ')">' +
            esc((v.marge < 0 ? t.manque : t.marge) + " · " + taille(Math.abs(v.marge), lg)) + "</p>";
        }
        html += kv(t.libre, taille(v.libre, lg)) + kv(t.reserve, taille(v.reserve, lg));
        if (v.engage) { html += kv(t.engage, taille(v.engage, lg)); }
        v.lignes.forEach(function (l) { html += kv((l.nom || t.journaux) + " · " + l.jours + " " + (l.jours === 1 ? t.unReleve : t.mesure), taille(l.taux, lg) + t.jour); });
        if (v.presents) { html += kv(t.presents, v.presents) + '<p style="font-size:13px;color:var(--ink2)">' + esc(t.absents) + "</p>"; }
        if (!v.manque.length) { html += kv(t.ecritures, taille(v.besoin, lg)); }
        if (v.depot) { html += kv(t.depot, v.incomplet ? t.depotInconnu : taille(v.attente, lg)); }
        html += "</div>";
      });
      html += '</div><p style="font-size:13px;line-height:1.55;color:var(--ink2)">' + esc(t.methode) + "</p>";
    }
    return '<section class="p c12" id="enr-campagne">' + panelHead("disk", t.titre, "") +
      '<p style="font-size:14px;line-height:1.55;color:var(--ink2)">' + esc(t.aide) + '</p><div style="display:flex;align-items:end;gap:12px;flex-wrap:wrap">' +
      field("enr-fin", t.fin, '<input type="date" id="enr-fin" value="' + esc(finCampagne) + '">') +
      btn(r && r.charge ? t.attente : t.calcul, null, " data-campagne" + (r && r.charge ? " disabled" : "")) +
      '</div><div role="status" data-prevision>' + html + "</div></section>";
  }

  function tuiles(lg, x) {
    var t = T[lg], auj = x.files.filter(function (f) { return f.day === x.aujourdhui; });
    var n = x.dans.length;
    var ps = periodesDe(x);
    var sub1 = n > 1 ? t.parRx(n) : ps.length === 1 && x.outs.length === 1 ? (ps[0] === "daily" ? t.unParJour : t.unParHeure) : "";
    var avecPush = x.pushs.length > 0;
    var envoyes = auj.filter(function (f) { return f.etat === "envoye"; }).length;
    var attente = x.files.filter(function (f) { return f.etat === "attente"; });
    var echecs = x.files.filter(function (f) { return f.etat === "echec"; }).length;
    var dernier = null;
    x.pushs.forEach(function (p) { var v = p.report && Date.parse(p.report.last_ok_utc); if (isFinite(v) && (dernier === null || v > dernier)) { dernier = v; } });
    var perP = {};
    x.pushs.forEach(function (p) { var r = reglageSortie(x.cfg, p.pipeline, p.index); perP[(r && r.period) || "hourly"] = 1; });
    return tile(t.fichiersAuj, Vigie.nombre(auj.length, lg), null, sub1) +
      tile(t.envoyes, avecPush ? Vigie.nombre(envoyes, lg) : "—", null, !avecPush ? t.sansDepot : dernier !== null ? t.dernierA(quand(dernier, lg)) : t.aucunEnvoi) +
      tile(t.attente, avecPush ? Vigie.nombre(attente.length, lg) : "—", null, !avecPush ? t.sansDepot : attente.length ? x.pushs.every(function (p) { return arretee(x, p); }) ? t.attenteReprise : t.essaiChaque(perP.daily && !perP.hourly ? "daily" : "hourly") : t.rienAttente) +
      tile(t.echec, avecPush ? Vigie.nombre(echecs, lg) : "—", echecs ? "var(--err)" : null, !avecPush ? t.sansDepot : echecs ? t.aReessayer : t.aucun);
  }

  function filtrer(x) {
    var n = [1, 7, 30][etat.periode] || 1, depuis = jourUtc(Date.now() - (n - 1) * 86400e3);
    return x.files.filter(function (f) { return f.day >= depuis; });
  }
  function correspond(f, q) {
    if (!q) { return true; }
    q = q.toLowerCase();
    return [f.name, f.rx ? f.rx.label : "", f.rx ? f.rx.mp : "", f.out.pipeline].some(function (s) { return String(s || "").toLowerCase().indexOf(q) >= 0; });
  }

  function tableau(lg, x) {
    var t = T[lg];
    if (!x.rec) { return etatVide(lg, "c8", "disk", t.fichiers, "inconnu", [null, x.recMuet ? t.muet : t.inconnuFichiers], va(SOUS, "retry", t.reessayer, " data-recharger")); }
    if (!x.outs.length) {
      var cible = x.dans.find(function (r) { return r.reglage; });
      var k = cible && cible.reglage;
      var lien = (k > 1 ? "reglages-r" + k : "reglages") + ".html";
      return etatVide(lg, "c8", "disk", t.fichiers, "coupe", [t.coupeFichiers, t.coupeTexte],
        k ? va(lien + "#enregistrement", "sliders", t.activerRx(k)) : "");
    }
    if (x.outs.every(function (s) { return s.unavailable; })) { return etatVide(lg, "c8", "disk", t.fichiers, "inconnu", [null, x.recMuet ? t.muet : t.inconnuFichiers], va(SOUS, "retry", t.reessayer, " data-recharger")); }
    if (!x.files.length && toutArrete(x)) { return etatVide(lg, "c8", "disk", t.fichiers, "coupe", [t.arreteTitre, t.coupeTexte]); }
    if (!x.files.length) {
      var periodes = periodesDe(x);
      return etatVide(lg, "c8", "disk", t.fichiers, "vide", [null,
        periodes.length === 1 && periodes[0] === "daily" ? t.quotidienVide : t.videFichiers]);
    }
    var liste = filtrer(x), montres = liste.slice(0, LIGNES_MAX);
    var auj = x.files.filter(function (f) { return f.day === x.aujourdhui; }).length;
    var etq = { envoye: ["ok", t.envoye], attente: ["mut", t.enAttente], echec: ["err", t.echoue], aucun: ["mut", t.pasEnvoi], pasEnvoye: ["mut", t.pasEnvoye], inconnu: ["mut", t.inconnu] };
    var per = periodesDe(x);
    var opts = ['<option' + (RX ? "" : " selected") + ' value="0">' + esc(t.tous) + "</option>"].concat(x.rxs.map(function (r) {
      return "<option" + (r.k === RX ? " selected" : "") + ' value="' + r.k + '">' + esc((r.reglage || derive(lg)) + " · " + nomRx(lg, r)) + "</option>";
    })).join("");
    var filt = '<div class="fg fg3" style="margin-bottom:14px">' +
      field("enr-cherche", t.chercher, '<input id="enr-cherche" value="' + esc(etat.cherche) + '" placeholder="' + esc(t.chercherPh) + '">') +
      field("enr-rx", t.recepteur, '<select id="enr-rx">' + opts + "</select>") +
      field("enr-periode", t.periode, '<select id="enr-periode">' + t.periodes.map(function (p, i) { return "<option" + (i === etat.periode ? " selected" : "") + ' value="' + i + '">' + esc(p) + "</option>"; }).join("") + "</select>") + "</div>";
    var trs = montres.map(function (f, i) {
      var h = f.debut !== null ? dateCourte(f.debut, lg) : "—", e = etq[f.etat];
      return '<tr data-ligne="' + i + '"' + (correspond(f, etat.cherche) ? "" : " hidden") + '><td class="m">' + esc(f.name) + "</td><td>" + esc(nomRx(lg, f.rx)) + '</td><td class="m">' + esc(h) +
        '</td><td class="m">' + esc(taille(f.size, lg)) + "</td><td>" + chipc(e[0], e[1]) + "</td>" +
        '<td><button type="button" class="ib" data-fichier="' + i + '" aria-label="' + esc(t.telecharger(nomRx(lg, f.rx), f.debut !== null ? hm(new Date(f.debut)) : f.name)) + '">' + ico("down", 18) + "</button></td></tr>";
    }).join("");
    if (!montres.length) { trs = '<tr><td colspan="6">' + esc(t.aucunePeriode) + "</td></tr>"; }
    var vus = montres.filter(function (f) { return correspond(f, etat.cherche); }).length;
    etat.montres = montres;
    return '<section class="p c8">' + panelHead("disk", t.fichiers, t.auj(Vigie.nombre(auj, lg), Vigie.nombre(vus, lg))) + filt +
      '<div class="tbl"><table><thead><tr><th>' + esc(t.cFichier) + "</th><th>" + esc(t.cRecepteur) + "</th><th>" + esc(t.cDebut(per.length === 1 ? per[0] : "hourly")) + "</th><th>" + esc(t.cTaille) +
      "</th><th>" + esc(t.cEnvoi) + '</th><th><span style="position:absolute;left:-9999px">' + esc(t.cAction) + "</span></th></tr></thead><tbody>" + trs + "</tbody></table></div></section>";
  }

  function depot(lg, x) {
    var t = T[lg];
    var regler = va("#depot", "sliders", t.configurer);
    if (x.pushErr && !x.pushs.length) { return etatVide(lg, "c4", "down", t.depot, "inconnu", [null, t.inconnuDepot], va(SOUS, "retry", t.reessayer, " data-recharger")); }
    if (!x.pushs.length) { return etatVide(lg, "c4", "down", t.depot, "coupe", [t.coupeDepot, t.aideDepot], regler); }
    if (x.pushs.every(function (p) { return p.journal === "unreadable"; })) { return etatVide(lg, "c4", "down", t.depot, "inconnu", [null, t.inconnuDepot], va(SOUS, "retry", t.reessayer, " data-recharger")); }
    if (x.pushs.every(function (p) { return p.journal === "absent" || !(p.report && p.report.recent && p.report.recent.length); })) { return etatVide(lg, "c4", "down", t.depot, "vide", [null, t.videDepot], regler); }
    var dest = {}, dernier = null;
    x.pushs.forEach(function (p) {
      dest[p.push] = 1;
      var v = p.report && Date.parse(p.report.last_ok_utc);
      if (isFinite(v) && (dernier === null || v > dernier)) { dernier = v; }
    });
    var body = kv(t.destination, Object.keys(dest).join(", ")) + kv(t.methode, t.rclone) + kv(t.dernierOk, dernier !== null ? quand(dernier, lg) : t.jamais);
    body += '<span style="font-size:13px;color:var(--ink2)">' + esc(t.historiqueDepot) + "</span>";
    var ech = x.files.filter(function (f) { return f.etat === "echec"; });
    if (ech.length) {
      var f = ech[0], er = f.envoi && f.envoi.error ? String(f.envoi.error) : t.sansMotif;
      body += '\n<div style="display:flex;gap:12px;padding:14px;border-radius:12px;background:' + a("var(--err)", 8) + ";border:1px solid " + a("var(--err)", 35) + '">' + ico("stop", 20, "var(--err)", 1.9) +
        '<div style="display:flex;flex-direction:column;gap:8px"><b style="font-size:14px">' + esc(ech.length > 1 ? t.echecs(ech.length) : t.unEchec) + "</b>\n" +
        '<span style="font-size:13.5px;line-height:1.5;color:var(--ink2)">' + esc(t.echecTexte(nomRx(lg, f.rx), f.debut !== null ? hm(new Date(f.debut)) : f.name, er)) + "</span>" +
        btn(t.reessayer, "retry", " data-reessayer" + (etat.relance && etat.relance.encours ? " disabled" : "")) + (etat.relance && !etat.relance.encours ? statut(etat.relance) : "") + "</div></div>";
    }
    return '<section class="p c4">' + panelHead("cast", t.depot, "") + '<div style="display:flex;flex-direction:column;gap:12px">' + body + regler + "</div></section>";
  }
  function statut(m) {
    return m.err ? '<span role="alert" style="font-size:13px;color:var(--errt)">' + esc(m.text) + "</span>"
      : '<span role="status" style="font-size:13px;color:var(--ink2)">' + esc(m.text) + "</span>";
  }

  // Le dépôt est un nom déjà déclaré dans rclone, jamais une commande ni une URL.
  // Restreindre la saisie aux chemins usuels. Les autres réglages existants restent intacts.
  var depots = Object.create(null), ecritureDepot = false;
  function destinationValide(v) {
    return /^(?!-)[a-zA-Z0-9._ -]+:(?!-)[\p{L}\p{M}\p{N}._ /-]*$/u.test(v) &&
      !v.includes("://") && !v.split(":")[1].split("/").includes("..");
  }
  function ciblesDepot(lg, x) {
    var liste = [];
    x.dans.forEach(function (rx) {
      var p = x.cfg.pipeline.find(function (q) { return q.id === rx.id; });
      if (!p || !Array.isArray(p.output)) { return; }
      p.output.forEach(function (r, i) {
        if (r.kind !== "rinex") { return; }
        var titre = (rx.reglage ? "R" + rx.reglage : derive(lg)) + " · " + rx.id + " · " + T[lg].numeroSortie + (i + 1);
        liste.push({ pipeline: rx.id, index: i, cle: rx.id + "|" + i, titre: titre, r: r });
      });
    });
    return liste;
  }
  function reglagesDepot(lg, x) {
    var t = T[lg], lisible = x.cfg && Array.isArray(x.cfg.pipeline);
    var liste = lisible ? ciblesDepot(lg, x) : [];
    var html = '<div class="g"><section class="p c12" id="depot" tabindex="-1" style="scroll-margin-top:16px;overflow-wrap:anywhere">' +
      panelHead("sliders", t.transfert, "rclone");
    if (!lisible) { html += statut({ err: true, text: t.configIllisible }); }
    else if (!liste.length) {
      var liens = x.dans.filter(function (rx) { return rx.reglage && rx.reglage <= 4; }).map(function (rx) {
        var page = rx.reglage === 1 ? "reglages.html" : "reglages-r" + rx.reglage + ".html";
        return va(page + "#enregistrement", "sliders", t.reglerRinex + " · R" + rx.reglage + " · " + rx.id);
      });
      html += esc(liens.length ? t.choisirRinex : t.sansRinex) + '<div style="display:flex;flex-wrap:wrap;gap:12px">' + liens.join("") + "</div>";
    } else {
      html += '<p id="aide-depot" style="margin:0 0 12px;color:var(--ink2)">' +
        esc(t.commandeTransfert) + '<code style="display:block;margin:10px 0;color:var(--ink);font-size:14px;white-space:pre-wrap;overflow-wrap:normal">' +
        'sudo -u rtkc -H rclone config</code>' + esc(t.aideTransfert) + "</p>";
      liste.forEach(function (c, n) {
        var r = c.r, ed = depots[c.cle] || {}, id = "depot-" + n;
        // Pendant le redémarrage /api/config peut encore donner l'ancienne destination.
        // Distinguer le réglage accepté (null pour un retrait) d'une saisie non enregistrée.
        if (ed.attendu !== undefined && (r.push_masked ? ed.attendu !== null : (r.push || null) === ed.attendu)) {
          delete ed.attendu;
          ed.msg = null;
        }
        var enAttente = ed.attendu !== undefined, push = enAttente ? ed.attendu : r.push;
        var horsFormat = push && !destinationValide(push);
        var valeur = ed.valeur === undefined ? (horsFormat ? "" : push || "") : ed.valeur;
        var aide = "aide-depot" + (horsFormat ? " " + id + "-format" : "");
        var bloque = ecritureDepot || enAttente ? " disabled" : "";
        var msg = enAttente && !ecritureDepot ? { err: true, text: t.relectureDepot } : ed.msg;
        html += '<div data-depot="' + n + '" style="padding:14px 0;border-top:1px solid var(--line)">' +
          field(id, c.titre + " · " + t.destination + (r.enabled === false ? " · " + t.inactive : ""),
            '<input id="' + id + '" autocomplete="off" spellcheck="false" aria-describedby="' + aide + '" value="' + esc(valeur) + '"' + bloque + ">") +
          (r.push_masked && !enAttente ? "<p>" + esc(t.depotMasque) + "</p>" : "") +
          (horsFormat ? '<p id="' + id + '-format" style="color:var(--ink2)">' + esc(t.horsFormatDepot) + "</p>" : "") +
          '<div style="display:flex;align-items:center;gap:10px;flex-wrap:wrap;margin-top:12px">' +
          btn(t.validerDepot, "check", " data-valider-depot" + bloque) +
          (push || (r.push_masked && !enAttente) ? btn(t.retirerDepot, "off", " data-retirer-depot" + bloque) : "") +
          '<div data-message-depot>' + (msg ? statut(msg) : "") + "</div></div></div>";
      });
    }
    return html + "</section></div>";
  }
  // Même réglage qu'au début de la saisie ; un dépôt masqué d'un côté (sans session) ne se compare pas.
  function memeSortie(u, v) {
    if (u && v && (u.push_masked || v.push_masked) && (u.push || u.push_masked) && (v.push || v.push_masked)) {
      u = Object.assign({}, u); v = Object.assign({}, v);
      [u, v].forEach(function (s) { delete s.push; delete s.push_masked; });
      var cles = function (s) { return Object.keys(s).sort().map(function (n) { return [n, s[n]]; }); };
      return JSON.stringify(cles(u)) === JSON.stringify(cles(v));
    }
    return JSON.stringify(u) === JSON.stringify(v);
  }
  function brancherDepot(main, lg, x, o) {
    if (!x.cfg || !Array.isArray(x.cfg.pipeline)) { return; }
    var liste = ciblesDepot(lg, x), t = T[lg];
    main.querySelectorAll("[data-depot]").forEach(function (bloc) {
      var c = liste[Number(bloc.getAttribute("data-depot"))], r = c.r;
      var champ = bloc.querySelector("input"), ed = depots[c.cle] || (depots[c.cle] = {});
      champ.addEventListener("input", function () {
        if (ed.valeur === undefined) { ed.reference = JSON.stringify(r); }
        ed.valeur = champ.value;
        ed.msg = null;
        bloc.querySelector("[data-message-depot]").textContent = "";
      });
      function annoncer(text, err) { ed.msg = { text: text, err: err }; o.rendre(); }
      function demander(retirer) {
        if (ecritureDepot || ed.attendu !== undefined) { return; }
        var adresse = retirer ? null : champ.value.trim();
        if (!retirer && !destinationValide(adresse)) { annoncer(t.invalideDepot, true); champ.focus(); return; }
        if (adresse === r.push) { annoncer(t.memeDepot); return; }
        var titre = retirer ? t.retirerDepot : t.validerDepot;
        var detail = c.titre + " · " + (retirer ? t.arretDepot : adresse) + ". " + (retirer ? t.confirmeArret : t.confirmeDepot);
        Vigie.confirmer(main, titre, detail, titre, function () {
          ecritureDepot = true;
          annoncer(t.attenteDepot);
          // recording_set remplace toute la sortie. Refuser une référence périmée
          // et conserver ses paramètres, y compris le cas d'une sortie désactivée.
          o.api("/api/config").then(function (cfg) {
            var actuel = reglageSortie(cfg, c.pipeline, c.index);
            if (!memeSortie(actuel, ed.reference ? JSON.parse(ed.reference) : r)) {
              ecritureDepot = false; annoncer(t.modifieDepot, true); return;
            }
            if (!r.dir || !r.version || !r.period || !Number.isFinite(r.interval_s) || !Number.isInteger(r.keep_days) ||
                typeof r.gzip !== "boolean" || r.dir.trim() !== r.dir || (r.marker && r.marker.trim() !== r.marker)) {
              ecritureDepot = false; annoncer(t.configIllisible, true); return;
            }
            var ch = { op: "recording_set", pipeline: c.pipeline, index: c.index, kind: "rinex", dir: r.dir,
              version: r.version, period: r.period, interval_s: r.interval_s, keep_days: r.keep_days,
              gzip: r.gzip, hatanaka: !!r.hatanaka, marker: r.marker || null, push: adresse };
            var suspendue = r.enabled === false;
            var corps = suspendue ? { changes: [ch, { op: "output_enable", pipeline: c.pipeline, index: c.index, enabled: false }] } : { change: ch };
            return o.api(suspendue ? "/api/vigie/settings/apply" : "/api/settings/apply", { methode: "POST", corps: corps }).then(function (rep) {
              if (!rep || rep.applied !== true) { ecritureDepot = false; annoncer(t.nonConfirmeDepot, true); return; }
              delete ed.valeur; delete ed.reference;
              ed.attendu = adresse;
              annoncer(t.okDepot);
              setTimeout(function () { ecritureDepot = false; o.rafraichir(); }, rep.restart_in_s ? 2500 : 0);
            });
          }).catch(function (e) { ecritureDepot = false; annoncer(e && e.statut === 401 ? t.accesDepot : t.nonConfirmeDepot, true); });
        });
      }
      bloc.querySelector("[data-valider-depot]").addEventListener("click", function () { demander(false); });
      var couper = bloc.querySelector("[data-retirer-depot]");
      if (couper) { couper.addEventListener("click", function () { demander(true); }); }
    });
  }

  // ---- fonctions de l'ancien écran (sans dessin) : jours par sortie, contrôle, suppression, place
  function heuresManquantes(o) {
    var h = {};
    (o.days || []).forEach(function (d) { (d.files || []).forEach(function (f) { if (f.name.indexOf("_MO.") < 0) { return; } var p = periodeDe(f.name, d.day); if (p && p.horaire) { h[p.start] = 1; } }); });
    var v = Object.keys(h).map(Number).sort(function (u, w) { return u - w; }), out = {};
    if (v.length < 2) { return out; }
    for (var s = v[0]; s < v[v.length - 1]; s += 3600e3) {
      if (h[s]) { continue; }
      var day = jourUtc(s), l = out[day] || (out[day] = []), last = l[l.length - 1];
      if (last && last[1] === s) { last[1] = s + 3600e3; } else { l.push([s, s + 3600e3]); }
    }
    return out;
  }
  function plageDe(lg, p) {
    if (p.end - p.start >= 86400e3) { return T[lg].plage24; }
    return T[lg].plage(hmUtc(new Date(p.start)), hmUtc(new Date(p.end)), hm(new Date(p.start)), hm(new Date(p.end)));
  }
  function qcHtml(lg, q) {
    var t = T[lg];
    if (q.loading) { return '<span style="color:var(--mut)">' + esc(t.controleEnCours) + "</span>"; }
    if (q.error) { return '<div role="alert" style="border-left:3px solid var(--err);padding:4px 10px">' + esc(q.error) + "</div>"; }
    var verdict = q.conform ? t.conforme(q.version, q.warnings) : t.nonConforme(q.version, q.errors, q.warnings);
    var list = (q.findings || []).map(function (f) { return '<li style="color:' + (f.level === "warning" ? "var(--mut)" : "var(--ink)") + '">' + (f.line ? esc(t.ligne(f.line)) : "") + esc(f.message) + "</li>"; }).join("");
    var sats = (q.sats || []).map(function (s) {
      return '<tr><td class="m">' + esc(s.sat) + '</td><td class="m">' + esc(s.epochs) + '</td><td class="m">' + esc(Math.round(100 * s.presence) + " %") + '</td><td class="m">' + esc(s.slips) + "</td><td>" +
        esc(Object.keys(s.obs || {}).map(function (k) { return k + " " + s.obs[k]; }).join(" · ")) + "</td></tr>";
    }).join("");
    return '<div data-qc-res style="border-left:3px solid ' + (q.conform ? "var(--ok)" : "var(--err)") + ';padding:4px 10px;white-space:normal"><b>' + esc(verdict) + '</b><br><span style="color:var(--mut)">' + esc(t.faits(q)) + "</span>" +
      (list ? '<ul style="margin:4px 0;padding-left:18px">' + list + "</ul>" : "") +
      "<details open><summary>" + esc(t.parSat((q.sats || []).length)) + '</summary><div class="tbl"><table><thead><tr><th>' + esc(t.cSat) + "</th><th>" + esc(t.cEpoques) + "</th><th>" + esc(t.cPresence) +
      "</th><th>" + esc(t.cSauts) + "</th><th>" + esc(t.cObs) + "</th></tr></thead><tbody>" + sats + "</tbody></table></div></details></div>";
  }
  var PETIT = "display:inline-flex;align-items:center;justify-content:center;gap:6px;min-height:36px;padding:0 12px;border-radius:10px;font:600 13px 'IBM Plex Sans',sans-serif;cursor:pointer;";
  function petit(text, attr, rouge) {
    return '<button type="button"' + attr + ' style="' + PETIT + "background:transparent;color:" + (rouge ? "var(--errt)" : "var(--ink)") + ";border:1px solid " + (rouge ? "var(--err)" : "var(--line)") + '">' + esc(text) + "</button>";
  }
  function ajouts(lg, x) {
    var t = T[lg], html = "";
    var direct = location.hash === "#enr-jours", nbFichiers = 0;
    var notes = (etat.dernier && x.recErr ? statut({ err: true, text: t.listeEchec(x.recErr) }) : "") + (x.partial ? statut({ err: true, text: t.partielle }) : "") + (etat.msg ? statut(etat.msg) : "");
    var rec = x.rec || (etat.dernier && etat.dernier.rec);
    var outs = rec ? (rec.recordings || []).filter(function (s) { return x.dans.some(function (r) { return r.id === s.pipeline; }); }) : [];
    if (x.rec) { etat.dernier = { rec: x.rec }; }
    var bloque = !!x.recErr || x.partial || etat.busy;
    var parId = {};
    x.rxs.forEach(function (r) { parId[r.id] = r; });
    var sorties = outs.map(function (o) {
      var cle = o.pipeline + "|" + o.index, gaps = o.kind === "rinex" ? heuresManquantes(o) : {};
      var rx = parId[o.pipeline], cible = (rx.reglage ? "R" + rx.reglage : derive(lg)) + " · " + o.pipeline + " · " + t.numeroSortie + (Number(o.index) + 1) +
        " · " + (o.kind === "rinex" ? t.sortieRinex : t.sortieRtcm);
      var jours = o.days || [];
      var choisis = jours.filter(function (j) { return etat.sel[cle + "|" + j.day]; });
      // Le jour en cours ne se supprime pas (la Station le refuse) : ni choix ni bouton.
      var supprimables = jours.filter(function (j) { return j.day !== x.aujourdhui; });
      var tout = supprimables.length > 0 && choisis.length === supprimables.length;
      var rows = jours.map(function (j) {
        var id = cle + "|" + j.day, jt = jourTexte(j.day), enCours = j.day === x.aujourdhui;
        var interdit = bloque || enCours ? " disabled" : "";
        // La liste peut compter des milliers de fichiers. En accès direct, préparer les
        // journées suivantes à l'approche de l'écran sans rouvrir celles repliées à la main.
        var auto = direct && etat.open[id] === undefined;
        var differer = auto && nbFichiers >= LIGNES_MAX && typeof IntersectionObserver !== "undefined";
        var ouvert = auto ? !differer : !!etat.open[id];
        nbFichiers += (j.files || []).length;
        var r = '<tr><td><input type="checkbox" data-sel="' + esc(id) + '" aria-label="' + esc(t.selJour(jt)) + '"' + (etat.sel[id] ? " checked" : "") + interdit + "></td>" +
          '<td class="m">' + petit((ouvert ? "▾ " : "▸ ") + jt, (differer ? " data-differer" : "") + ' data-ouvrir="' + esc(id) + '" aria-expanded="' + ouvert + '" aria-label="' + esc((ouvert ? t.fermer(jt) : t.ouvrir(jt)) + " · " + cible) + '"') +
          (gaps[j.day] ? '<br><span style="color:var(--warnt);font-size:12.5px">' + esc(t.manquantes(gaps[j.day].reduce(function (s, g) { return s + (g[1] - g[0]) / 3600e3; }, 0),
            gaps[j.day].map(function (g) { return hmUtc(new Date(g[0])) + "–" + hmUtc(new Date(g[1])); }).join(", "))) + "</span>" : "") + "</td>" +
          '<td class="m">' + esc(t.nFichiers((j.files || []).length)) + '</td><td class="m">' + esc(taille(j.size, lg)) + "</td><td>" + petit(t.supprJour, ' data-suppr="' + esc(cle + "|" + j.day) + '" aria-label="' + esc(t.supprJour + " " + jt + " · " + cible) + '"' + interdit, true) +
          (enCours ? '<br><span data-jour-en-cours style="color:var(--mut);font-size:12.5px">' + esc(t.jourEnCours) + "</span>" : "") + "</td></tr>";
        if (ouvert) {
          r += (j.files || []).map(function (f) {
            var fid = cle + "|" + j.day + "/" + f.name, p = periodeDe(f.name, j.day), mod = Date.parse(f.modified_utc);
            var quandTxt = p ? plageDe(lg, p) : isFinite(mod) ? t.ecrit(hm(new Date(mod))) : "";
            var url = "/api/records/file?" + new URLSearchParams({ pipeline: o.pipeline, index: String(o.index), path: j.day + "/" + f.name }).toString();
            var qc = etat.qc[fid];
            return '<tr><td></td><td class="m" style="white-space:normal;overflow-wrap:anywhere">' + esc(f.name) + "</td><td>" + esc(quandTxt) + '</td><td class="m">' + esc(taille(f.size, lg)) + '</td><td><div style="display:flex;gap:6px;flex-wrap:wrap">' +
              (f.name.indexOf("_MO.") >= 0 ? petit(qc ? t.masquer : t.controler, ' data-qc="' + esc(fid) + '"') : "") +
              '<a href="' + esc(url) + '" download style="' + PETIT + 'background:transparent;color:var(--ink);border:1px solid var(--line);text-decoration:none">' + esc(t.telechargerF) + "</a>" +
              petit(t.supprimer, ' data-suppr="' + esc(fid) + '"' + (x.recErr ? " disabled" : ""), true) + "</div></td></tr>" +
              (qc ? '<tr><td></td><td colspan="4">' + qcHtml(lg, qc) + "</td></tr>" : "");
          }).join("");
        }
        return r;
      }).join("");
      if (!rows) { rows = '<tr><td colspan="5" style="color:var(--mut)">' + esc(o.unavailable ? t.dossierIndispo : t.rienEncoreJour) + "</td></tr>"; }
      var tot = choisis.reduce(function (s, j) { return s + (nb(j.size) || 0); }, 0);
      var barre = jours.length ? '<div style="display:flex;gap:10px;align-items:center;flex-wrap:wrap;margin:0 0 10px;font-size:13.5px"><label style="display:inline-flex;gap:6px;align-items:center"><input type="checkbox" data-tout="' + esc(cle) + '"' +
        (tout ? " checked" : "") + (bloque || !supprimables.length ? " disabled" : "") + "><span>" + esc(t.toutSel) + "</span></label>" +
        (direct || choisis.length ? petit(t.supprSel(choisis.length, taille(tot, lg)), ' data-supprsel="' + esc(cle) + '"' + (bloque || !choisis.length ? " disabled" : ""), true) : "") + "</div>" : "";
      return '<div data-cible-enr="' + esc(cible) + '" style="padding:14px 0;border-top:1px solid var(--line)"><h3 style="margin:0 0 8px;font-size:15px;font-weight:600">' + esc((o.kind === "rinex" ? t.sortieRinex : t.sortieRtcm) + " · " + nomRx(lg, parId[o.pipeline])) +
        ' <span style="font-family:' + MONO + ';font-size:12px;font-weight:400;color:var(--mut)">' + esc(t.sortieMeta(o.dir, taille(o.size, lg), o.keep_days)) + "</span></h3>" + barre +
        '<div class="tbl"><table><thead><tr><th>' + esc(t.cSel) + "</th><th>" + esc(t.cJour) + "</th><th>" + esc(t.cFichiers) + "</th><th>" + esc(t.cTaille2) + "</th><th>" + esc(t.cActions) + "</th></tr></thead><tbody>" + rows + "</tbody></table></div></div>";
    }).join("");
    if (outs.length || notes || direct) {
      if (!outs.length && !notes) { notes = esc(x.recErr ? t.inconnuFichiers : t.aucunEnr); }
      html += '<div class="g"><section class="p c12" id="enr-jours" tabindex="-1" style="scroll-margin-top:16px">' + panelHead("disk", t.jours, "") + (notes ? '<div style="display:flex;flex-direction:column;gap:6px;margin-bottom:10px">' + notes + "</div>" : "") + sorties + "</section>";
    } else {
      html += '<div class="g">';
    }
    html += '<section class="p c12">' + panelHead("trash", t.place2, "") + '<p style="margin:0 0 14px;font-size:14px;line-height:1.55;color:var(--ink2)">' + esc(t.placeTexte) + "</p>" +
      '<div class="fg fg3">' + '<div class="fd "><label for="enr-place">' + esc(t.placeJours) + '</label><input id="enr-place" inputmode="numeric" value="' + esc(etat.placeJours || "") + '" aria-describedby="enr-place-h"><span class="hint" id="enr-place-h">' + esc(t.placeAide) + "</span></div></div>" +
      '<div style="display:flex;gap:10px;flex-wrap:wrap;align-items:center;margin-top:14px">' + btn(t.placeBouton, "trash", " data-place") + (etat.place ? statut(etat.place) : "") + "</div></section></div>";
    return html;
  }

  // ---- dialogue de confirmation (dessin systeme-place-confirmer.html : .voile, .dlg)
  function confirmer(main, titre, texte, bouton) {
    return new Promise(function (resoudre) {
      var t = T[langue()], app = main.closest(".app"), prec = document.activeElement;
      var div = document.createElement("div");
      div.className = "voile";
      div.innerHTML = '<div class="dlg" role="dialog" aria-modal="true" aria-labelledby="enr-dlg-t"><h2 id="enr-dlg-t">' + esc(titre) + "</h2><p>" + esc(texte) + '</p><div class="pied">' +
        btn(t.annuler, null, " data-non") + btn(bouton, "trash", " data-oui", true) + "</div></div>";
      app.appendChild(div);
      var fin = function (v) { document.removeEventListener("keydown", touche); div.remove(); if (prec && prec.focus) { prec.focus(); } resoudre(v); };
      var touche = function (ev) { if (ev.key === "Escape") { fin(false); } };
      document.addEventListener("keydown", touche);
      div.querySelector("[data-non]").addEventListener("click", function () { fin(false); });
      div.querySelector("[data-oui]").addEventListener("click", function () { fin(true); });
      div.querySelector("[data-non]").focus();
    });
  }

  function erreur(e) { return e instanceof Vigie.Muet ? T[langue()].injoignable : (e && e.message ? String(e.message) : "?"); }

  function brancher(main, d, o) {
    if (!main || main.querySelector("[data-sans-recepteur]")) { return; }
    outils = o;
    if (viserDepot) {
      viserDepot = false;
      var destination = main.querySelector("#depot");
      destination.focus({ preventScroll: true });
      destination.scrollIntoView({ block: "start" });
    }
    if (viserJours) {
      viserJours = false;
      var section = main.querySelector("#enr-jours");
      section.focus({ preventScroll: true });
      section.scrollIntoView({ block: "start" });
    }
    if (observerJours) { observerJours.disconnect(); observerJours = null; }
    if (main.querySelector("[data-differer]")) {
      observerJours = new IntersectionObserver(function (lignes, source) {
        if (source !== observerJours) { return; }
        var afficher = false;
        lignes.forEach(function (ligne) {
          if (ligne.isIntersecting) { etat.open[ligne.target.getAttribute("data-ouvrir")] = true; afficher = true; }
        });
        if (afficher) { o.rendre(); }
      }, { rootMargin: "400px" });
      main.querySelectorAll("[data-differer]").forEach(function (b) { observerJours.observe(b); });
    }
    var lg = langue(), t = T[lg], x = analyser(lg, d, o);
    brancherDepot(main, lg, x, o);
    brancherMarche(main, lg, x, o);
    var fin = main.querySelector("#enr-fin"), calcul = main.querySelector("[data-campagne]");
    if (fin && calcul) {
      fin.addEventListener("input", function () {
        finCampagne = fin.value; estimation = null;
        main.querySelector("[data-prevision]").textContent = "";
        calcul.disabled = false;
        calcul.textContent = C[lg].calcul;
      });
      calcul.addEventListener("click", function () {
        finCampagne = fin.value;
        if (!finCampagne) { estimation = { erreur: "date" }; o.rendre(); return; }
        var demande = { charge: true };
        estimation = demande;
        o.rendre();
        Promise.all([o.api("/api/records?campaign=1"), o.api("/api/records/push?limit=500").catch(function () { return null; })])
          .then(function (rep) { return prevision(rep[0], rep[1], finCampagne); })
          .catch(function () { return { erreur: "lecture" }; })
          .then(function (r) { if (estimation === demande) { estimation = r; o.rendre(); } });
      });
    }
    main.querySelectorAll("[data-recharger]").forEach(function (el) { el.addEventListener("click", function (ev) { ev.preventDefault(); o.rafraichir(); }); });
    var ch = main.querySelector("#enr-cherche");
    if (ch) {
      ch.addEventListener("input", function () {
        etat.cherche = ch.value;
        var vus = 0;
        main.querySelectorAll("tr[data-ligne]").forEach(function (tr) {
          var f = etat.montres[Number(tr.getAttribute("data-ligne"))], v = !!f && correspond(f, etat.cherche);
          tr.hidden = !v;
          if (v) { vus++; }
        });
        var meta = ch.closest("section").querySelector("h2 + span");
        if (meta) { meta.textContent = t.auj(Vigie.nombre(x.files.filter(function (f) { return f.day === x.aujourdhui; }).length, lg), Vigie.nombre(vus, lg)); }
      });
    }
    var srx = main.querySelector("#enr-rx");
    if (srx) {
      srx.addEventListener("change", function () {
        var k = Number(srx.value), page = k ? "enregistrements-r" + k + ".html" : "enregistrements.html";
        location.assign(o.adresse(page));
      });
    }
    var sp = main.querySelector("#enr-periode");
    if (sp) { sp.addEventListener("change", function () { etat.periode = Number(sp.value) || 0; o.rendre(); }); }
    main.querySelectorAll("[data-fichier]").forEach(function (b) {
      b.addEventListener("click", function () {
        var f = etat.montres[Number(b.getAttribute("data-fichier"))];
        if (!f) { return; }
        var el = document.createElement("a");
        el.href = "/api/records/file?" + new URLSearchParams({ pipeline: f.out.pipeline, index: String(f.out.index), path: f.day + "/" + f.name }).toString();
        el.download = f.name;
        document.body.appendChild(el);
        el.click();
        el.remove();
      });
    });
    // « Télécharger la journée » : les fichiers d'aujourd'hui, l'un après l'autre (la Station
    // refuse plus de quatre téléchargements à la fois).
    var bj = main.querySelector("[data-journee]");
    if (bj) {
      if (etat.journee) { bj.insertAdjacentHTML("afterend", statut(etat.journee)); }
      bj.addEventListener("click", function () {
        var auj = x.files.filter(function (f) { return f.day === x.aujourdhui; });
        if (!auj.length) { etat.journee = { text: t.journeeVide }; o.rendre(); return; }
        var k = 0;
        var suivant = function () {
          if (k >= auj.length) { etat.journee = { text: T[langue()].journeeFaite(auj.length), fini: true }; o.rendre(); return; }
          var f = auj[k++];
          etat.journee = { text: T[langue()].journeeEnCours(k, auj.length), encours: true };
          var s = document.querySelector("[data-journee] + span");
          if (s) { s.textContent = etat.journee.text; }
          var url = "/api/records/file?" + new URLSearchParams({ pipeline: f.out.pipeline, index: String(f.out.index), path: f.day + "/" + f.name }).toString();
          fetch(url, { credentials: "same-origin", cache: "no-store" }).then(function (r) {
            if (!r.ok) { return r.json().catch(function () { return {}; }).then(function (j) { throw new Error(j.error || ("HTTP " + r.status)); }); }
            return r.blob();
          }).then(function (b) {
            var u = URL.createObjectURL(b), el = document.createElement("a");
            el.href = u; el.download = f.name;
            document.body.appendChild(el); el.click(); el.remove();
            setTimeout(function () { URL.revokeObjectURL(u); }, 60000);
            suivant();
          }, function (e) {
            etat.journee = { err: true, text: T[langue()].journeeEchec(f.name, erreur(e)) };
            o.rendre();
          });
        };
        bj.disabled = true;
        etat.journee = { text: t.journeeEnCours(0, auj.length), encours: true };
        bj.insertAdjacentHTML("afterend", statut(etat.journee));
        suivant();
      });
    }
    var re = main.querySelector("[data-reessayer]");
    if (re) {
      re.addEventListener("click", function () {
        re.disabled = true;
        etat.relance = { encours: true };
        o.api("/api/records/push/retry", { methode: "POST", corps: {} }).then(function (r) {
          etat.relance = { text: T[langue()].relance(r && r.retried) };
        }, function (e) {
          etat.relance = { err: true, text: T[langue()].refus(erreur(e)) };
        }).then(function () { o.rendre(); setTimeout(function () { o.rafraichir(); }, 3000); });
      });
    }
    // Fonctions de l'ancien écran.
    main.querySelectorAll("[data-ouvrir]").forEach(function (b) {
      b.addEventListener("click", function () { etat.open[b.getAttribute("data-ouvrir")] = b.getAttribute("aria-expanded") !== "true"; o.rendre(); });
    });
    main.querySelectorAll("[data-sel]").forEach(function (c) {
      c.addEventListener("change", function () { var k = c.getAttribute("data-sel"); if (c.checked) { etat.sel[k] = true; } else { delete etat.sel[k]; } o.rendre(); });
    });
    main.querySelectorAll("[data-tout]").forEach(function (c) {
      c.addEventListener("change", function () {
        var cle = c.getAttribute("data-tout"), s = x.toutes.filter(function (r) { return r.pipeline + "|" + r.index === cle; })[0];
        (s ? s.days || [] : []).forEach(function (j) { if (c.checked && j.day !== x.aujourdhui) { etat.sel[cle + "|" + j.day] = true; } else { delete etat.sel[cle + "|" + j.day]; } });
        o.rendre();
      });
    });
    function supprimer(chemin) {
      var p = chemin.split("|");
      return o.api("/api/records/delete", { methode: "POST", corps: { pipeline: p[0], index: Number(p[1]), path: p.slice(2).join("|") } });
    }
    main.querySelectorAll("[data-suppr]").forEach(function (b) {
      b.addEventListener("click", function () {
        var id = b.getAttribute("data-suppr"), path = id.split("|").slice(2).join("|");
        var jour = path.indexOf("/") < 0;
        confirmer(main, jour ? t.confSupprJ(jourTexte(path)) : t.confSupprF(path), b.closest("[data-cible-enr]").getAttribute("data-cible-enr") + ". " + t.definitif, t.confirmer).then(function (oui) {
          if (!oui) { return; }
          supprimer(id).then(function (r) {
            etat.msg = { text: T[langue()].supprime(path, taille(r && r.bytes, langue())) };
          }, function (e) { etat.msg = { err: true, text: erreur(e) }; }).then(function () { o.rafraichir(); });
        });
      });
    });
    main.querySelectorAll("[data-supprsel]").forEach(function (b) {
      b.addEventListener("click", function () {
        var cle = b.getAttribute("data-supprsel"), ids = Object.keys(etat.sel).filter(function (k) { return k.indexOf(cle + "|") === 0; });
        if (!ids.length) { return; }
        confirmer(main, t.confSupprSel(ids.length), b.closest("[data-cible-enr]").getAttribute("data-cible-enr") + ". " + t.definitif, t.confirmer).then(function (oui) {
          if (!oui) { return; }
          etat.busy = true;
          o.rendre();
          var ok = 0, octets = 0, k = 0;
          var suivant = function () {
            if (k >= ids.length) { etat.busy = false; etat.msg = { text: T[langue()].joursSupprimes(ok, taille(octets, langue())) }; o.rafraichir(); return; }
            var id = ids[k++];
            supprimer(id).then(function (r) { ok++; octets += (r && r.bytes) || 0; delete etat.sel[id]; suivant(); }, function (e) {
              etat.busy = false;
              etat.msg = { err: true, text: T[langue()].joursPuisArret(ok, taille(octets, langue()), id.split("|")[2] + " : " + erreur(e)) };
              o.rafraichir();
            });
          };
          suivant();
        });
      });
    });
    main.querySelectorAll("[data-qc]").forEach(function (b) {
      b.addEventListener("click", function () {
        var id = b.getAttribute("data-qc");
        if (etat.qc[id]) { delete etat.qc[id]; o.rendre(); return; }
        var p = id.split("|");
        etat.qc[id] = { loading: true };
        o.rendre();
        o.api("/api/records/check?" + new URLSearchParams({ pipeline: p[0], index: p[1], path: p.slice(2).join("|") }).toString()).then(function (r) {
          etat.qc[id] = r || { error: "?" };
        }, function (e) { etat.qc[id] = { error: erreur(e) }; }).then(function () { o.rendre(); });
      });
    });
    var pl = main.querySelector("[data-place]"), pin = main.querySelector("#enr-place");
    if (pin) { pin.addEventListener("input", function () { etat.placeJours = pin.value; }); }
    if (pl && pin) {
      pl.addEventListener("click", function () {
        var j = Number(String(pin.value).trim());
        if (!/^\d+$/.test(String(pin.value).trim()) || j < 1 || j > 3650) { etat.place = { err: true, text: t.placeInvalide }; o.rendre(); return; }
        confirmer(main, t.placeConf(j), t.definitif, t.placeBouton).then(function (oui) {
          if (!oui) { return; }
          o.api("/api/records/purge", { methode: "POST", corps: { older_than_days: j, confirm: true } }).then(function (r) {
            etat.place = { text: T[langue()].placeFaite(r && Array.isArray(r.deleted) ? r.deleted.length : 0, taille(r && r.bytes, langue())) };
          }, function (e) { etat.place = { err: true, text: erreur(e) }; }).then(function () { o.rafraichir(); });
        });
      });
    }
  }

  Vigie.page({ onglet: "enregistrements.html", sous: SOUS, titre: { fr: "Enregistrements", en: "Recordings" }, intervalle: 30000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

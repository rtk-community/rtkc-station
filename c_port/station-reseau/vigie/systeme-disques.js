// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Système », sous-onglet « Disques et données ». Design : dessin
// systeme-disques.html (generateur/subpages.py sys_disques) et ses fenêtres systeme-place-confirmer, -faite, -echec
// (complements.py place). Sources : /api/system (disques, volumes, place des données), /api/diagnostics (disques USB),
// /api/records (taille des enregistrements par sortie), /api/settings (durées de conservation). « Durée de
// conservation » : un champ par enregistrement, avec le nom de son récepteur ; seuls les champs changés sont envoyés,
// et une durée raccourcie se confirme d'abord (elle fait supprimer des fichiers). Actions : « Enregistrer » les
// durées (POST /api/settings/apply recording_set, une sortie à la fois : la Station redémarre après chacune), « Faire
// de la place » (POST /api/records/purge, aperçu propre au C puis suppression confirmée). « Journaux (jours) » : durée de
// conservation des journaux de la Station (états, réglages, conseils, corrections, micrologiciel), propre au C (POST
// /api/vigie/settings journaux_jours, purge tout de suite puis chaque jour ; vide : sans limite de durée) ; les journaux
// du système (journald) se règlent sur la machine. Adresse « systeme-disques.html#place » : la page s'ouvre sur la
// fenêtre « Faire de la place ». Fonction de l'ancien écran (system.js) après <!-- vigie:ajouts --> : déplacement vers un
// SSD. « Quand la carte est presque pleine » : pause des enregistrements ou jours les plus anciens effacés (POST
// /api/vigie/settings enregistrements_plein). « Effacer » se confirme avec ce qui serait perdu maintenant (`prevu` de
// /api/vigie, relu au clic) ; son seuil (enregistrements_max_pct) se confirme quand il baisse sous le remplissage actuel.
/* global Vigie, VigieSys */
(function () {
  "use strict";
  var S = VigieSys, esc = S.esc, nb = S.nb;

  var T = {
    fr: {
      h1: "Disques et données", intro: "Où sont rangées les données et combien de temps elles restent.",
      disques: "Disques", cols: ["Disque", "Nom", "Taille", "Rôle", "Santé", "État"],
      carte: "Carte mémoire", emmc: "Mémoire intégrée", usb: "Disque USB", ssd: "SSD", disque: "Disque",
      systeme: "système", donnees: "données", enregistrements: "enregistrements", nonMonte: "non monté",
      sante: { passed: "bon état", failed: "défaut signalé", warning: "à surveiller", unknown: "inconnue" },
      bon: "Bon", plein: "Plein", presque: "Presque plein", defaut: "Défaut", horsLigne: "Non monté", lecture: "Lecture seule",
      volume: function (t) { return "Disque des données, " + t; }, volumeEnr: function (t, m) { return "Disque des enregistrements, " + t + " (" + m + ")"; }, utilises: function (u, t) { return u + " utilisés sur " + t; },
      rinex: "Fichiers RINEX", rtcm: "RTCM brut", autres: "Autres fichiers", libre: "Libre",
      volumeInconnu: "Le volume des données ne se lit pas.",
      conservation: "Durée de conservation", fRinex: "Fichiers RINEX (jours)", fRtcm: "RTCM brut (jours)", fJournaux: "Journaux (jours)",
      sansLimite: "sans limite", journauxNote: "Journaux de la Station : états, réglages, conseils, corrections, micrologiciel (vide : sans limite de durée). Les journaux du système (journald) se règlent sur la machine.",
      journauxMal: "Journaux : vide (sans limite) ou de 7 à 3650 jours.", journauxFait: function (n) { return n ? "Journaux de la Station gardés " + n + " jours ; les lignes plus vieilles sont ôtées." : "Journaux de la Station gardés sans limite de durée."; }, aucune: "aucune sortie", enregistrer: "Enregistrer", fairePlace: "Faire de la place maintenant",
      joursMal: "Entre 1 et 3650 jours.", rienChange: "Aucun changement.", enregistre: "Durées enregistrées",
      enregistreTexte: function (l) { return l.join(" ; ") + ". La Station a redémarré après chaque changement."; },
      suspendu: "suspendu", passe: function (nom, a, b) { return nom + " : " + a + " → " + b + " jours"; },
      racTitre: "Raccourcir la durée ?", racOui: "Raccourcir et supprimer",
      racTexte: "Les fichiers plus vieux que la nouvelle durée seront supprimés du boîtier, sans retour possible :",
      racPerdu: function (j, t) { return j ? j + " jour" + (j > 1 ? "s" : "") + " de fichiers à supprimer (" + t + ")" : "aucun jour aussi vieux aujourd'hui"; },
      racInconnu: "la quantité à supprimer ne se lit pas",
      racDepot: "les jours pas encore envoyés au dépôt sont gardés, sauf si vous avez choisi d’effacer les plus anciens quand la place manque",
      racSuspendu: "enregistrement suspendu : rien ne sera supprimé avant sa reprise",
      racJournaux: function (n) { return "Journaux de la Station : lignes de plus de " + n + " jours ôtées tout de suite"; },
      ailleurs: "Les réglages ont changé entre-temps. Rien n'a été envoyé : relisez les durées, puis recommencez.",
      enCours: function (k, n) { return "Sortie " + k + " sur " + n + " : la Station redémarre…"; }, refusEnr: "Durée non enregistrée",
      patience: "Un instant…", partiel: "Une partie seulement a été enregistrée",
      dejaFait: function (l) { return "Déjà enregistré : " + l.join(" ; ") + "."; },
      retourAbsent: "La Station n'est pas revenue après son redémarrage dans le temps prévu.",
      pTitre: "Faire de la place ?", pLecture: "Calcul de ce qui serait supprimé…",
      pTexte: function (j, n, t) { return "Les fichiers plus vieux que " + j + " jours (durée de conservation la plus courte), et déjà envoyés au dépôt pour les sorties qui envoient, seront supprimés du boîtier : " + n + " fichier" + (n > 1 ? "s" : "") + ", " + t + "."; },
      pRien: function (j) { return "Aucun fichier plus vieux que " + j + " jours à supprimer."; },
      pGardes: "Gardés : pas encore envoyés", pGardesTexte: function (n, t) { return "Ces " + n + " fichier" + (n > 1 ? "s" : "") + (t ? " (" + t + ")" : "") + " ne sont pas encore au dépôt. Ils ne seront pas supprimés."; },
      pCols: ["Fichier", "Récepteur", "Taille"], pSupprimer: function (n) { return "Supprimer " + n + " fichier" + (n > 1 ? "s" : ""); },
      pFaite: function (t) { return t + " libérés"; },
      pFaiteTexte: function (j, k, l) { return j + " jour" + (j > 1 ? "s" : "") + " de fichiers supprimé" + (j > 1 ? "s" : "") + " du boîtier." + (k ? " " + k + " jour" + (k > 1 ? "s" : "") + " gardé" + (k > 1 ? "s" : "") + " : leurs fichiers partiront au dépôt à la prochaine connexion." : "") + (l ? " " + l : ""); },
      pLibre: function (f, t) { return "Disque des données : " + f + " libres sur " + t + "."; },
      pEchec: "Rien n’a été supprimé", pPartiel: "Une partie seulement a été supprimée", pDiag: "Voir le diagnostic",
      ssdTitre: "Enregistrer sur un autre disque",
      ssdTexte: "Montez le disque (SSD, clé, disque USB) sur /var/lib/rtkc-station/enregistrements (guide d'installation). Rien n'est copié ni déplacé tout seul.",
      ssdLire: "Lire les destinations SSD", ssdAucune: "Aucune destination SSD proposée.", ssdIndispo: "Contrôleur de stockage indisponible ou connexion refusée.",
      ssdDonnees: "Données", ssdCible: "Destination", ssdApercu: "Préparer le déplacement", ssdFait: "Déplacement vérifié ; original conservé.",
      ssdIncertain: "Résultat incertain : consulter l’état sans répéter.", ssdRefus: "Préparation refusée ou contrôleur indisponible.",
      ssdConfTitre: "Déplacer les données ?", ssdConf: function (f, b) { return "Les écritures s'interrompent pendant la copie : " + f + " fichiers, " + b + ". Les données d'origine sont gardées."; }, ssdGo: "Déplacer",
      seuil: "Quand la carte est presque pleine", seuilChamp: "Effacer à partir de (% du disque rempli)",
      choixTemporaire: "Ce choix reste valable jusqu’au redémarrage de la Station. Enregistrez-le à nouveau une fois la place libérée.",
      reprendEffacer: "Attention : si la Station redémarre avant, elle recommencera à effacer les plus anciens. Libérez de la place, puis enregistrez à nouveau.",
      plein: "Que faire", pleinChoix: { pause: "Mettre en pause", effacer: "Effacer les plus anciens" },
      reserve: "1 à 2 Go selon la carte", sousInconnu: "1,5 à 3 Go, selon la carte,", reserveLibre: function (l, r) { return "Reste " + l + " ; " + r + " sont gardés pour le système et la Station."; },
      debit: function (x) { return "Débit mesuré : " + x + " par jour."; }, debitInconnu: "Débit pas encore mesuré : il faut un jour complet d'enregistrement.",
      possibles: function (n) { return "Avec ce disque : " + n + " jour" + (n > 1 ? "s" : "") + " d'enregistrements au plus."; },
      restants: function (n, efface) { return (n ? "Il reste " + n + " jour" + (n > 1 ? "s" : "") : "Il reste moins d'un jour") + (efface ? " avant d'effacer les jours les plus anciens." : " avant la mise en pause."); },
      courte: function (n, m) { return "La durée de conservation réglée (" + n + " jours) ne tient pas sur ce disque : " + m + " jour" + (m > 1 ? "s" : "") + " au plus. Réduisez-la, ou prenez un disque plus grand."; },
      depuis: function (x) { return "En pause depuis le " + x + "."; },
      tropTitre: "Durée trop longue pour ce disque", tropOui: "Enregistrer quand même",
      trop: function (n) { return "Au débit mesuré, ce disque garde " + n + " jour" + (n > 1 ? "s" : "") + " au plus avec ces durées. Ensuite, les enregistrements se mettront en pause, ou les jours les plus anciens seront effacés, selon votre choix."; },
      aPublier: function (x) { return "Il faut aussi " + x + " pour finir les fichiers RINEX déjà commencés."; },
      pauseTexte: "Aucun jour n'est effacé pour faire de la place. Les enregistrements se mettent en pause quand il reste moins de {r}, place gardée pour le système et la Station, et reprennent seuls quand la place revient. La diffusion continue. Seuls sont effacés les jours plus vieux que la durée de conservation et, au-delà de 512 Mio, les mesures d'un ancien démarrage impossibles à dater.",
      seuilTexte: function (s, x) { return "Quand le disque des enregistrements est rempli à " + s + " %, ou dès qu'il reste moins de " + x + " libres, les jours les plus anciens sont effacés, même plus récents que la durée de conservation, si cela suffit pour repasser dessous. Les jours jamais envoyés au dépôt partent en dernier. Un jour où vous avez rangé un autre fichier reste entier, la journée en cours et la veille aussi. Un avertissement s'affiche 5 points avant, et au moins 24 heures avant d'effacer."; },
      pauseFait: "Aucun jour ne sera effacé pour faire de la place. Les enregistrements se mettront en pause si le disque est presque plein.",
      effacerFait: function (s, x) { return "Les jours les plus anciens seront effacés quand le disque sera rempli à " + s + " %, ou dès qu'il restera moins de " + x + " libres, au plus tôt dans 24 heures."; },
      pleinRefus: "Choix non enregistré", effacerOui: "Effacer les jours anciens", effacerInconnu: "L'état du disque n'est pas encore connu. Réessayez dans une minute.",
      effacerPerdu: function (e) { return "Disque rempli à " + e.p + " %. D'après son état maintenant, " + e.n + " jour" + (e.n > 1 ? "s" : "") + " de fichiers (" + e.t + ") " + (e.n > 1 ? "seront effacés" : "sera effacé") + " du boîtier, " + (e.a === e.b ? "le " + e.a : "du " + e.a + " au " + e.b) + ", sans retour possible, après 24 heures d'avertissement."; },
      effacerAttente: function (n) { return n + " de ces jours " + (n > 1 ? "ont" : "a") + " des fichiers jamais envoyés au dépôt : ils partiront en dernier."; },
      effacerRien: function (e) { return "Disque rempli à " + e.p + " % : aucun jour à effacer maintenant."; },
      effacerTrop: function (e) { return "Disque rempli à " + e.p + " %, surtout par d'autres fichiers ou par des enregistrements arrêtés : effacer les anciens jours ne suffirait pas, ils restent pour l'instant."; },
      absent: function (x) { return "Enregistrements en pause : le disque de « " + x + " » est absent. Rien n'est écrit à sa place. La diffusion continue. Rebranchez-le : ils reprendront seuls."; },
      carteBouton: "Enregistrer sur le disque du système", carteTitre: "Enregistrer sur le disque du système ?",
      carteTexte: function (x) { return "Le disque de « " + x + " » n'est plus là. Les prochains enregistrements iront sur le disque du système (la carte), dans la limite de la place gardée. Les anciens restent sur le disque débranché."; },
      carteOui: "Enregistrer ici", carteFait: "Les enregistrements reprennent sur le disque du système dans quelques secondes.",
      lien: "Un dossier d'enregistrement est un lien, ou ne s'ouvre pas : la Station n'y efface rien. Réglez plutôt le vrai chemin, ou libérez de la place.",
      remplirLien: function (p) { return "Disque rempli à " + p + " % : effacer ce qui peut l'être ne suffirait pas."; },
      gain: { attendu: "La place des jours effacés n'est pas encore revenue : rien de plus n'est effacé pour l'instant.",
        nul: "Effacer ne rend pas de place sur ce disque : plus aucun jour n'est effacé. Libérez de la place autrement, ou refaites votre choix." },
      rempliSeul: function (p) { return "Disque rempli à " + p + " %."; },
      laisses: function (n) { return n + " ancien" + (n > 1 ? "s jours restent : ils contiennent" : " jour reste : il contient") + " des fichiers que la Station n'a pas écrits."; },
      effacerSuite: function (s, x) { return "Ensuite, à chaque fois que le disque sera rempli à " + s + " %, ou dès qu'il restera moins de " + x + " libres, les jours les plus anciens seront effacés, même plus récents que la durée de conservation. La journée en cours et la veille restent toujours."; },
      prevu: function (n, x) { return "Environ " + n + " jour" + (n > 1 ? "s" : "") + " de fichiers (" + x + ")."; },
      seuilMal: "Entre 50 et 95 %.", seuilFait: function (s, x) { return "Les plus anciens enregistrements seront effacés quand le disque sera rempli à " + s + " %, ou dès qu'il restera moins de " + x + " libres."; },
      seuilOui: "Baisser le seuil", seuilConf: function (s, p, x) { return "Le disque est rempli à " + p + " %. À " + s + " %, ou dès qu'il restera moins de " + x + " libres, les jours les plus anciens seront effacés du boîtier, sans retour possible, après 24 heures d'avertissement. Si cela ne suffit pas pour repasser sous " + s + " %, ils sont gardés."; },
      seuilEtat: { bien: function (e) { return "Disque rempli à " + e.p + " % : rien à effacer."; },
        proche: function (e) { return "Disque rempli à " + e.p + " % : les jours les plus anciens seront bientôt effacés. Copiez ce que vous voulez garder."; },
        efface: function (e) { return "Des jours anciens viennent d'être effacés. Disque rempli à " + e.p + " %."; },
        rempli: function (e) { return "Disque rempli à " + e.p + " %, surtout par d'autres fichiers ou par des enregistrements arrêtés : effacer les anciens jours ne suffirait pas, ils sont gardés. Libérez de la place ou montez le seuil."; },
        pause: function () { return "Enregistrements en pause : le disque est presque plein. La diffusion continue. Libérez de la place."; } },
      pauseEtat: { bien: function (e) { return "Disque rempli à " + e.p + " % : il reste de la place."; },
        proche: function (e) { return "Disque rempli à " + e.p + " % : les enregistrements se mettront bientôt en pause. Aucun jour n'est effacé pour faire de la place. Libérez de la place."; },
        pause: function () { return "Enregistrements en pause : le disque est presque plein. La diffusion continue. Aucun jour n'est effacé pour faire de la place. Libérez de la place : ils reprendront seuls."; } },
      seuilJours: function (n, j) { return n + " jour" + (n > 1 ? "s effacés" : " effacé") + " faute de place depuis le démarrage, le dernier : " + j + "."; },
      volumes: "Volumes", vCols: ["Point de montage", "Libre", "Taille", "Écriture", "Alerte"], oui: "oui", non: "lecture seule",
      alerte: { critical: "remplissage critique", warning: "presque plein" }, aucuneAlerte: "—",
      conseilDisque: "Pour limiter l’usure de la carte SD, nous conseillons un SSD sur le port USB 3 bleu ou un NVMe pour les enregistrements et les calculs de position.",
      masquerConseil: "Masquer ce conseil",
      ssdAlerte: function (d) { return d + " : données sur carte SD alors qu'un SSD est disponible."; }
    },
    en: {
      h1: "Disks and data", intro: "Where the data is stored and how long it stays.",
      disques: "Disks", cols: ["Disk", "Name", "Size", "Role", "Health", "State"],
      carte: "Memory card", emmc: "Built-in memory", usb: "USB disk", ssd: "SSD", disque: "Disk",
      systeme: "system", donnees: "data", enregistrements: "recordings", nonMonte: "not mounted",
      sante: { passed: "good", failed: "fault reported", warning: "to watch", unknown: "unknown" },
      bon: "Good", plein: "Full", presque: "Almost full", defaut: "Fault", horsLigne: "Not mounted", lecture: "Read-only",
      volume: function (t) { return "Data disk, " + t; }, volumeEnr: function (t, m) { return "Recordings disk, " + t + " (" + m + ")"; }, utilises: function (u, t) { return u + " used of " + t; },
      rinex: "RINEX files", rtcm: "Raw RTCM", autres: "Other files", libre: "Free",
      volumeInconnu: "The data volume cannot be read.",
      conservation: "Retention period", fRinex: "RINEX files (days)", fRtcm: "Raw RTCM (days)", fJournaux: "Logs (days)",
      sansLimite: "no limit", journauxNote: "Station logs: states, settings, advice, corrections, firmware (empty: no time limit). System logs (journald) are set on the machine.",
      journauxMal: "Logs: empty (no limit) or 7 to 3650 days.", journauxFait: function (n) { return n ? "Station logs kept " + n + " days; older lines are removed." : "Station logs kept with no time limit."; }, aucune: "no output", enregistrer: "Save", fairePlace: "Free up space now",
      joursMal: "Between 1 and 3650 days.", rienChange: "No change.", enregistre: "Periods saved",
      enregistreTexte: function (l) { return l.join("; ") + ". The Station restarted after each change."; },
      suspendu: "suspended", passe: function (nom, a, b) { return nom + ": " + a + " → " + b + " days"; },
      racTitre: "Shorten the period?", racOui: "Shorten and delete",
      racTexte: "Files older than the new period will be deleted from the box and cannot be recovered:",
      racPerdu: function (j, t) { return j ? j + " day" + (j > 1 ? "s" : "") + " of files to delete (" + t + ")" : "no day that old today"; },
      racInconnu: "the amount to delete cannot be read",
      racDepot: "days not yet uploaded are kept, unless you chose to delete the oldest ones when space runs out",
      racSuspendu: "suspended recording: nothing is deleted until it resumes",
      racJournaux: function (n) { return "Station logs: lines older than " + n + " days removed right away"; },
      ailleurs: "The settings changed in the meantime. Nothing was sent: check the periods, then try again.",
      enCours: function (k, n) { return "Output " + k + " of " + n + ": the Station restarts…"; }, refusEnr: "Period not saved",
      patience: "One moment…", partiel: "Only part was saved",
      dejaFait: function (l) { return "Already saved: " + l.join("; ") + "."; },
      retourAbsent: "The Station did not come back after its restart in the expected time.",
      pTitre: "Free up space?", pLecture: "Working out what would be deleted…",
      pTexte: function (j, n, t) { return "Files older than " + j + " days (shortest retention period), and already uploaded for the outputs that upload, will be deleted from the box: " + n + " file" + (n > 1 ? "s" : "") + ", " + t + "."; },
      pRien: function (j) { return "No file older than " + j + " days to delete."; },
      pGardes: "Kept: not uploaded yet", pGardesTexte: function (n, t) { return "These " + n + " file" + (n > 1 ? "s" : "") + (t ? " (" + t + ")" : "") + " are not in the repository yet. They will not be deleted."; },
      pCols: ["File", "Receiver", "Size"], pSupprimer: function (n) { return "Delete " + n + " file" + (n > 1 ? "s" : ""); },
      pFaite: function (t) { return t + " freed"; },
      pFaiteTexte: function (j, k, l) { return j + " day" + (j > 1 ? "s" : "") + " of files deleted from the box." + (k ? " " + k + " day" + (k > 1 ? "s" : "") + " kept: their files will go to the repository at the next connection." : "") + (l ? " " + l : ""); },
      pLibre: function (f, t) { return "Data disk: " + f + " free of " + t + "."; },
      pEchec: "Nothing was deleted", pPartiel: "Only part was deleted", pDiag: "See the diagnosis",
      ssdTitre: "Record on another disk",
      ssdTexte: "Mount the disk (SSD, USB stick or drive) on /var/lib/rtkc-station/enregistrements (installation guide). Nothing is copied or moved on its own.",
      ssdLire: "Read the SSD targets", ssdAucune: "No SSD target offered.", ssdIndispo: "Storage controller unavailable or connection refused.",
      ssdDonnees: "Data", ssdCible: "Target", ssdApercu: "Prepare the move", ssdFait: "Move checked; original kept.",
      ssdIncertain: "Uncertain result: check the state without repeating.", ssdRefus: "Preparation refused or controller unavailable.",
      ssdConfTitre: "Move the data?", ssdConf: function (f, b) { return "Writes pause during the copy: " + f + " files, " + b + ". The original data is kept."; }, ssdGo: "Move",
      seuil: "When the card is almost full", seuilChamp: "Delete from (% of the disk used)",
      choixTemporaire: "This choice only applies until the Station restarts. Save it again once space is available.",
      reprendEffacer: "Warning: if the Station restarts before then, it will start deleting the oldest days again. Free up space, then save again.",
      plein: "What to do", pleinChoix: { pause: "Pause the recordings", effacer: "Delete the oldest days" },
      reserve: "1 to 2 GB depending on the card", sousInconnu: "1.5 to 3 GB, depending on the card,", reserveLibre: function (l, r) { return l + " left; " + r + " are kept for the system and the Station."; },
      debit: function (x) { return "Measured rate: " + x + " per day."; }, debitInconnu: "Rate not measured yet: one full day of recording is needed.",
      possibles: function (n) { return "With this disk: " + n + " day" + (n > 1 ? "s" : "") + " of recordings at most."; },
      restants: function (n, efface) { return (n ? n + " day" + (n > 1 ? "s" : "") + " left" : "Less than a day left") + (efface ? " before the oldest days are deleted." : " before the pause."); },
      courte: function (n, m) { return "The retention period set (" + n + " days) does not fit on this disk: " + m + " day" + (m > 1 ? "s" : "") + " at most. Shorten it, or use a larger disk."; },
      depuis: function (x) { return "Paused since " + x + "."; },
      tropTitre: "Too long for this disk", tropOui: "Save anyway",
      trop: function (n) { return "At the measured rate, this disk holds " + n + " day" + (n > 1 ? "s" : "") + " at most with these periods. After that, the recordings will pause, or the oldest days will be deleted, depending on your choice."; },
      aPublier: function (x) { return x + " more are needed to finish the RINEX files already started."; },
      pauseTexte: "No day is deleted to make room. The recordings pause when less than {r} is left, space kept for the system and the Station, and resume on their own when there is space again. Streaming continues. The only things deleted are days older than the retention period and, beyond 512 MiB, measurements from an earlier startup that cannot be dated.",
      seuilTexte: function (s, x) { return "When the recordings disk is " + s + "% full, or as soon as less than " + x + " is free, the oldest days are deleted, even if they are more recent than the retention period, if that is enough to get back below it. Days never uploaded to the repository go last. A day where you stored another file stays whole, and so do today and yesterday. A warning appears 5 points before, and at least 24 hours before anything is deleted."; },
      pauseFait: "No day will be deleted to make room. The recordings will pause if the disk is almost full.",
      effacerFait: function (s, x) { return "The oldest days will be deleted when the disk is " + s + "% full, or as soon as less than " + x + " is free, in 24 hours at the earliest."; },
      pleinRefus: "Choice not saved", effacerOui: "Delete old days", effacerInconnu: "The state of the disk is not known yet. Try again in a minute.",
      effacerPerdu: function (e) { return "Disk " + e.p + "% full. As it stands now, " + e.n + " day" + (e.n > 1 ? "s" : "") + " of files (" + e.t + ") will be deleted from the box, " + (e.a === e.b ? "dated " + e.a : "from " + e.a + " to " + e.b) + ", after a 24-hour warning. They cannot be recovered."; },
      effacerAttente: function (n) { return n + " of these days " + (n > 1 ? "have" : "has") + " files never uploaded to the repository: they will go last."; },
      effacerRien: function (e) { return "Disk " + e.p + "% full: no day to delete now."; },
      effacerTrop: function (e) { return "Disk " + e.p + "% full, mostly with other files or stopped recordings: deleting the old days would not be enough, so they stay for now."; },
      absent: function (x) { return "Recordings paused: the disk of “" + x + "” is missing. Nothing is written in its place. Streaming continues. Reconnect it: they will resume on their own."; },
      carteBouton: "Record on the system disk", carteTitre: "Record on the system disk?",
      carteTexte: function (x) { return "The disk of “" + x + "” is no longer there. The next recordings will go to the system disk (the card), within the space kept free. The old ones stay on the disconnected disk."; },
      carteOui: "Record here", carteFait: "Recordings resume on the system disk in a few seconds.",
      lien: "A recording folder is a link, or cannot be opened: the Station deletes nothing in it. Set the real path instead, or free up space.",
      remplirLien: function (p) { return "Disk " + p + "% full: deleting what can be deleted would not be enough."; },
      gain: { attendu: "The space of the deleted days has not come back yet: nothing more is deleted for now.",
        nul: "Deleting does not free space on this disk: no more days are deleted. Free up space another way, or make your choice again." },
      rempliSeul: function (p) { return "Disk " + p + "% full."; },
      laisses: function (n) { return n + " old day" + (n > 1 ? "s stay: they contain" : " stays: it contains") + " files the Station did not write."; },
      effacerSuite: function (s, x) { return "After that, each time the disk is " + s + "% full, or as soon as less than " + x + " is free, the oldest days will be deleted, even if they are more recent than the retention period. Today and yesterday always stay."; },
      prevu: function (n, x) { return "About " + n + " day" + (n > 1 ? "s" : "") + " of files (" + x + ")."; },
      seuilMal: "Between 50 and 95%.", seuilFait: function (s, x) { return "The oldest recordings will be deleted when the disk is " + s + "% full, or as soon as less than " + x + " is free."; },
      seuilOui: "Lower the limit", seuilConf: function (s, p, x) { return "The disk is " + p + "% full. At " + s + "%, or as soon as less than " + x + " is free, the oldest days will be deleted from the box after a 24-hour warning and cannot be recovered. If that is not enough to get below " + s + "%, they are kept."; },
      seuilEtat: { bien: function (e) { return "Disk " + e.p + "% full: nothing to delete."; },
        proche: function (e) { return "Disk " + e.p + "% full: the oldest days will be deleted soon. Copy what you want to keep."; },
        efface: function (e) { return "Old days have just been deleted. Disk " + e.p + "% full."; },
        rempli: function (e) { return "Disk " + e.p + "% full, mostly with other files or stopped recordings: deleting the old days would not be enough, so they are kept. Free up space or raise the limit."; },
        pause: function () { return "Recordings paused: the disk is almost full. Streaming continues. Free up space."; } },
      pauseEtat: { bien: function (e) { return "Disk " + e.p + "% full: there is space left."; },
        proche: function (e) { return "Disk " + e.p + "% full: the recordings will pause soon. No day is deleted to make room. Free up space."; },
        pause: function () { return "Recordings paused: the disk is almost full. Streaming continues. No day is deleted to make room. Free up space: they will resume on their own."; } },
      seuilJours: function (n, j) { return n + " day" + (n > 1 ? "s" : "") + " deleted for lack of space since startup, the last one: " + j + "."; },
      volumes: "Volumes", vCols: ["Mount point", "Free", "Size", "Writing", "Alert"], oui: "yes", non: "read-only",
      alerte: { critical: "critical filling", warning: "almost full" }, aucuneAlerte: "—",
      conseilDisque: "To reduce SD card wear, we recommend an SSD on the blue USB 3 port or an NVMe drive for recordings and position calculations.",
      masquerConseil: "Hide this tip",
      ssdAlerte: function (d) { return d + ": data on an SD card while an SSD is available."; }
    }
  };

  var dejaOuverte = false; // #place : la fenêtre ne s'ouvre qu'une fois

  function lire(api, chemin) { return api(chemin).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); }
  function charger(api) {
    return Promise.all([lire(api, "/api/system"), lire(api, "/api/diagnostics"), lire(api, "/api/records"), lire(api, "/api/settings"), lire(api, "/api/vigie/settings")])
      .then(function (r) { return { sys: r[0], diag: r[1], rec: r[2], cfg: r[3], vg: r[4] }; });
  }

  function base(dev) { return String(dev || "").replace(/^\/dev\//, ""); }
  function usbs(p) {
    var u = {};
    (p.diag && p.diag.host && Array.isArray(p.diag.host.disks) ? p.diag.host.disks : []).forEach(function (x) { if (x.usb) { u[x.device] = true; } });
    return u;
  }
  function stock(p) { return p.sys && p.sys.storage; }
  function sorties(p) {
    var out = [];
    (p.cfg && Array.isArray(p.cfg.pipelines) ? p.cfg.pipelines : []).forEach(function (c) {
      (Array.isArray(c.outputs) ? c.outputs : []).forEach(function (o) {
        if (o.kind === "rinex" || o.kind === "file") { out.push({ pipeline: c.id, o: o, suspendu: c.enabled === false || o.enabled === false }); }
      });
    });
    return out;
  }
  // Volume d'un dossier : celui dont le point de montage le contient, le plus long. Sans dossier : celui des données.
  function volumeDonnees(p, dossier) {
    var st = stock(p), dir = (p.sys && p.sys.state_dir) || "", best = null, disk = null;
    if (dossier) { dir = dossier.charAt(0) === "/" ? dossier : dir.replace(/\/$/, "") + "/" + dossier; }
    (st && Array.isArray(st.disks) ? st.disks : []).forEach(function (d) {
      (d.volumes || []).forEach(function (v) {
        var m = String(v.mount || "");
        var dedans = m === "/" || dir === m || dir.indexOf(m.replace(/\/$/, "") + "/") === 0;
        if (dedans && (!best || m.length > best.mount.length)) { best = v; disk = d; }
      });
    });
    return best ? { v: best, d: disk } : null;
  }

  function disques(lg, p) {
    var t = T[lg], st = stock(p), e = S.etatBloc("disques", p);
    if (e !== "donnees") { return S.bloc("disques", e, lg, "systeme-disques.html"); }
    var ds = st.disks;
    var u = usbs(p), vd = volumeDonnees(p), enr = releves(p).map(function (r) { return volumeDonnees(p, r.dir); });
    var rows = ds.map(function (d) {
      var dev = String(d.device || ""), vols = Array.isArray(d.volumes) ? d.volumes : [];
      var nom = d.kind === "SD" ? t.carte : d.kind === "eMMC" ? t.emmc : u[dev] ? t.usb : d.kind === "SSD" ? t.ssd : t.disque;
      var roles = [];
      vols.forEach(function (v) { if (v.mount === "/") { roles.push(t.systeme); } });
      if (vd && vd.d === d) { roles.push(t.donnees); }
      if ((!vd || vd.d !== d) && enr.some(function (x) { return x && x.d === d; })) { roles.push(t.enregistrements); }
      var role = roles.length ? roles.join(", ") : vols.length ? vols.map(function (v) { return v.mount; }).slice(0, 2).join(", ") : t.nonMonte;
      var sante = t.sante[d.smart] || t.sante.unknown;
      // Un volume en lecture seule (image du système, par exemple) est plein par nature : il ne compte pas.
      var ecr = vols.filter(function (v) { return v.writable !== false; });
      var crit = ecr.some(function (v) { return v.alert === "critical"; }), warn = ecr.some(function (v) { return v.alert === "warning"; });
      var etat = d.smart === "failed" ? ["err", t.defaut] : !vols.length ? ["mut", t.horsLigne] : !ecr.length ? ["mut", t.lecture] : crit ? ["err", t.plein] : warn ? ["warn", t.presque] : ["ok", t.bon];
      return "<tr><td>" + esc(nom) + '</td><td class="m">' + esc(base(dev)) + '</td><td class="m">' + esc(S.taille(d.size_bytes, lg)) + "</td><td>" + esc(role) + "</td><td>" + esc(sante) + "</td><td>" + S.chipc(etat[0], etat[1]) + "</td></tr>";
    });
    return S.card("disk", t.disques, "", S.tbl(t.cols, rows, 600), "c7");
  }

  function releves(p) { return p.rec && Array.isArray(p.rec.recordings) ? p.rec.recordings : []; }
  // Même volume, monté à un ou deux endroits.
  function memeVolume(a, b) { return a === b || (a && b && a.d === b.d && a.v.total_bytes === b.v.total_bytes && a.v.free_bytes === b.v.free_bytes); }
  // Le volume des données, puis chaque autre volume où des enregistrements s'écrivent, avec ses fichiers à lui.
  function usage(lg, p) {
    var t = T[lg], vd = volumeDonnees(p);
    if (!vd || nb(vd.v.total_bytes) === null) { return S.carteVide({ lg: lg, icone: "chip", titre: t.volume("—"), etat: "inconnu", texte: t.volumeInconnu, cls: "c5" }); }
    var vols = [{ x: vd, rinex: 0, rtcm: 0 }];
    releves(p).forEach(function (r) {
      var x = r.dir ? volumeDonnees(p, String(r.dir)) : vd, v;
      if (!x || nb(x.v.total_bytes) === null) { x = vd; }
      v = vols.filter(function (y) { return memeVolume(y.x, x); })[0];
      if (!v) { v = { x: x, rinex: 0, rtcm: 0 }; vols.push(v); }
      v[r.kind === "rinex" ? "rinex" : "rtcm"] += nb(r.size) || 0;
    });
    return S.card("chip", t.volume(S.taille(vd.v.total_bytes, lg)), "", vols.map(function (v, k) {
      var tot = v.x.v.total_bytes, libre = nb(v.x.v.free_bytes) || 0, util = Math.max(0, tot - libre);
      var seg = [[t.rinex, v.rinex, "var(--G)"], [t.rtcm, v.rtcm, "var(--E)"], [t.autres, Math.max(0, util - v.rinex - v.rtcm), "var(--B)"], [t.libre, libre, "var(--line)"]];
      var bar = seg.map(function (s) { return '<div style="width:' + (tot ? Math.round(s[1] / tot * 100) : 0) + "%;background:" + s[2] + '"></div>'; }).join("");
      var lst = seg.map(function (s) { return S.kv(s[0], S.taille(s[1], lg)); }).join("");
      return (k ? '<p style="margin:16px 0 8px;font-weight:600">' + esc(t.volumeEnr(S.taille(tot, lg), v.x.v.mount)) + "</p>" : "") +
        '<div role="img" aria-label="' + esc(t.utilises(S.taille(util, lg), S.taille(tot, lg))) +
        '" class="draw" style="display:flex;height:14px;border-radius:7px;overflow:hidden;background:var(--p2);margin-bottom:12px">' + bar + "</div>" + lst;
    }).join(""), "c5");
  }

  // Un champ par enregistrement du genre, avec sa propre durée. Le nom du récepteur est écrit dès qu'il y en a
  // plusieurs, le dossier dès qu'un récepteur a deux enregistrements du même genre.
  function champsDuree(lg, d, rinex) {
    var t = T[lg], p = d.page || {}, base = rinex ? "garderRinex" : "garderRtcm", nom = rinex ? t.fRinex : t.fRtcm;
    var plusieurs = (p.cfg && Array.isArray(p.cfg.pipelines) ? p.cfg.pipelines : []).length > 1;
    var s = sorties(p).filter(function (x) { return (x.o.kind === "rinex") === rinex; });
    if (!s.length) { return S.field(nom, t.aucune, { id: base, attr: " disabled" }); }
    return s.map(function (x) {
      var freres = s.filter(function (y) { return y.pipeline === x.pipeline; }).length > 1;
      var titre = (plusieurs ? nomRecepteur(d, x.pipeline) + " · " : "") + nom + (freres ? " · " + x.o.dir : "") +
        (x.suspendu ? " · " + t.suspendu : "");
      // Identifiants tirés du récepteur et de la sortie : une saisie en cours reste au sien quand la liste change.
      var id = base + "-" + esc(x.pipeline) + "-" + x.o.index;
      return S.field(titre, String(x.o.keep_days), { id: id, bloc: id + "-bloc", attr: ' inputmode="numeric" data-rinex="' + (rinex ? 1 : 0) +
        '" data-pipeline="' + esc(x.pipeline) + '" data-index="' + x.o.index + '" data-dir="' + esc(x.o.dir) + '"' });
    }).join("");
  }
  function plusCourte(p) {
    var m = null;
    sorties(p).forEach(function (x) { var k = nb(x.o.keep_days); if (k !== null && (m === null || k < m)) { m = k; } });
    return m === null ? 30 : m;
  }
  function conservation(lg, d) {
    var t = T[lg], p = d.page || {}, jj = p.vg ? nb(p.vg.journaux_jours) : null;
    return S.card("clock", t.conservation, "", '<div class="fg fg3">' +
      champsDuree(lg, d, true) + champsDuree(lg, d, false) +
      S.field(t.fJournaux, jj ? String(jj) : "", { id: "garderJournaux", attr: p.vg ? ' inputmode="numeric" placeholder="' + esc(t.sansLimite) + '" title="' + esc(t.journauxNote) + '"' : ' disabled title="' + esc(t.journauxNote) + '"' }) + "</div>" +
      '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:14px">' + S.btn(t.enregistrer, "check", "ghost", null, " data-enregistrer") + S.btn(t.fairePlace, "stop", "ghost", null, " data-place") + "</div>", "c12");
  }

  function jourIso(x) { return String(x || "").replace(/^(\d{4})(\d\d)(\d\d)$/, "$1-$2-$3"); }
  var placeVue = null; // état de la place, au dernier affichage
  // Place libre sous laquelle l'effacement commence, même loin du seuil : donnée par la Station (`effacer_sous`).
  function sous(lg, e) { return e && nb(e.effacer_sous) ? S.taille(e.effacer_sous, lg) : T[lg].sousInconnu; }
  // Carte presque pleine (st_place.h) : réglages de /api/vigie/settings, état du dernier passage dans /api/vigie
  // (`place`). Aucun choix d'origine ici : la page montre celui que la Station applique.
  function cartePleine(lg, d) {
    var t = T[lg], p = d.page || {}, s = p.vg ? nb(p.vg.enregistrements_max_pct) : null, choix = p.vg && p.vg.enregistrements_plein;
    if (s === null || !t.pleinChoix[choix]) { return ""; }
    placeVue = d.vigie && d.vigie.place;
    var efface = choix === "effacer", e = d.vigie && d.vigie.place, absent = e && e.disque_absent ? String(e.disque_absent) : "", sansGain = efface && e && t.gain[e.gain] || "";
    var f = e && (absent ? function () { return t.absent(absent); } : sansGain && e.etat === "rempli" ? function (x) { return t.rempliSeul(x.p); } : e.dossier_lien && e.etat === "rempli" ? function (x) { return t.remplirLien(x.p); } : (efface ? t.seuilEtat : t.pauseEtat)[e.etat]), grave = e && (absent || e.etat === "pause" || e.etat === "rempli");
    var j = e ? jourIso(e.dernier_jour) : "";
    var ligne = function (x, c) { return '<p style="margin:0 0 12px;font-size:14px;line-height:1.55;color:var(' + c + ')">' + esc(x) + "</p>"; };
    return S.card("disk", t.seuil, "", (p.vg.place_temporary ? ligne(messageTemporaire(t, p.vg), "--warnt") : "") +
      ligne((efface ? t.seuilTexte(s, sous(lg, e)) : t.pauseTexte).replace("{r}", e && nb(e.reserve) ? S.taille(e.reserve, lg) : t.reserve), "--ink2") +
      (f ? ligne(f({ p: Math.round(nb(e.pct) || 0) }) + (efface && e.etat === "proche" && e.prevu ? " " + t.prevu(e.prevu.jours, S.taille(e.prevu.octets, lg)) : "") +
        (nb(e.libre) !== null && nb(e.reserve) ? " " + t.reserveLibre(S.taille(e.libre, lg), S.taille(e.reserve, lg)) : "") +
        (nb(e.pause_depuis_ms) ? " " + t.depuis(S.date(e.pause_depuis_ms, lg) + ", " + new Date(e.pause_depuis_ms).toLocaleTimeString(lg === "en" ? "en-GB" : "fr-FR", { hour: "2-digit", minute: "2-digit" })) : "") +
        (e.etat === "pause" && nb(e.a_publier) > 0 && nb(e.libre) >= nb(e.reserve) ? " " + t.aPublier(S.taille(e.a_publier, lg)) : "") +
        (sansGain ? " " + sansGain : "") + (efface && e.dossier_lien ? " " + t.lien : "") + (efface && nb(e.jours_laisses) > 0 ? " " + t.laisses(e.jours_laisses) : "") + (j ? " " + t.seuilJours(e.jours_effaces, j) : ""), grave ? "--errt" : e.etat === "bien" ? "--ink2" : "--warnt") : "") +
      (e && e.par_jour !== undefined ? ligne((nb(e.par_jour) === null ? t.debitInconnu : t.debit(S.taille(e.par_jour, lg)) + (nb(e.jours_possibles) !== null && e.jours_possibles < 3650 ? " " + t.possibles(e.jours_possibles) : "") +
        (nb(e.jours_restants) !== null && e.etat !== "pause" ? " " + t.restants(e.jours_restants, efface) : "")), nb(e.jours_restants) !== null && e.jours_restants <= 7 ? "--warnt" : "--ink2") : "") +
      (e && nb(e.jours_possibles) !== null && nb(e.jours_demandes) > e.jours_possibles ? ligne(t.courte(e.jours_demandes, e.jours_possibles), "--warnt") : "") +
      (absent ? '<p style="margin:0 0 12px">' + S.btn(t.carteBouton, "disk", "ghost", null, ' data-carte="' + esc(absent) + '"') + "</p>" : "") +
      '<div style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">' +
      S.field(t.plein, choix, { id: "pleinChoix", kind: "select", opts: ["pause", "effacer"].map(function (k) { return [k, t.pleinChoix[k]]; }), attr: (p.vg.place_temporary ? ' data-temporaire' : '') + ' data-avant="' + esc(choix) + '" style="padding-right:38px"' }) +
      (efface ? S.field(t.seuilChamp, String(s), { id: "seuilPlace", attr: (p.vg.place_temporary ? ' readonly' : '') + ' inputmode="numeric" data-avant="' + s + '"' + (e ? ' data-pct="' + esc(String(e.pct)) + '"' : "") }) : "") +
      S.btn(t.enregistrer, "check", "ghost", null, " data-seuil") + "</div>", "c12");
  }
  // Choix gardé en mémoire : prévenir quand le redémarrage remettrait l'effacement.
  function messageTemporaire(t, r) {
    return r.place_saved === "effacer" && r.enregistrements_plein === "pause" ? t.reprendEffacer : t.choixTemporaire;
  }
  function enregistrerPlein(o, main) {
    var lg = o.langue(), t = T[lg], c = main.querySelector("#pleinChoix"), choix = c.value, avant = c.getAttribute("data-avant");
    var rate = function (x) { S.ouvrir(o, S.resultatHtml("err", t.pleinRefus, x, S.fermerBtn(lg, true))); };
    if (choix === avant && !c.hasAttribute("data-temporaire")) {
      if (choix === "effacer") { enregistrerSeuil(o, main); } else { S.ouvrir(o, S.resultatHtml("ok", t.seuil, t.rienChange, S.fermerBtn(lg, true))); }
      return;
    }
    function envoyer(fait) {
      o.api("/api/vigie/settings", { methode: "POST", corps: { enregistrements_plein: choix } }).then(function (r) {
        if (r && r.place_temporary) { fait = messageTemporaire(t, r); }
        S.ouvrir(o, S.resultatHtml("ok", t.seuil, fait, S.fermerBtn(lg, true))); // relue à la fermeture
      }, function (e) { rate(S.message(e)); });
    }
    if (choix === "pause") { envoyer(t.pauseFait); return; }
    // Ce qui sera perdu, d'après l'état du moment : relu au clic, jamais celui de l'affichage.
    o.api("/api/vigie").then(function (v) {
      var e = v && v.place, s = e ? nb(e.seuil) : null;
      if (s === null || nb(e.pct) === null) { rate(t.effacerInconnu); return; }
      var x = { p: Math.round(e.pct) }, q = e.prevu, dit;
      if (q) {
        x.n = q.jours; x.t = S.taille(q.octets, lg); x.a = jourIso(q.premier); x.b = jourIso(q.dernier);
        dit = [t.effacerPerdu(x)].concat(q.jamais_envoyes ? [t.effacerAttente(q.jamais_envoyes)] : []);
      } else { dit = [e.pct >= s ? (e.dossier_lien ? t.remplirLien(x.p) : t.effacerTrop(x)) : t.effacerRien(x)]; }
      if (e.dossier_lien) { dit.push(t.lien); }
      if (nb(e.jours_laisses) > 0) { dit.push(t.laisses(e.jours_laisses)); }
      dit.push(t.effacerSuite(s, sous(lg, e)));
      S.ouvrir(o, S.fenetreHtml(t.pleinChoix.effacer, dit.map(function (y) { return "<p>" + esc(y) + "</p>"; }).join(""), S.annulerBtn(lg) + S.btn(t.effacerOui, "trash", "solid", "var(--err)", " data-ok")), function (dl) {
        var ok = dl.querySelector("[data-ok]");
        ok.addEventListener("click", function () { ok.disabled = true; envoyer(t.effacerFait(s, sous(lg, e))); });
      });
    }, function (e) { rate(S.message(e)); });
  }
  // Disque d'enregistrement absent : sur demande, enregistrer désormais sur celui du système.
  function accepterCarte(o, dossier) {
    var lg = o.langue(), t = T[lg];
    S.ouvrir(o, S.fenetreHtml(t.carteTitre, "<p>" + esc(t.carteTexte(dossier)) + "</p>", S.annulerBtn(lg) + S.btn(t.carteOui, "check", "solid", null, " data-ok")), function (dl) {
      var ok = dl.querySelector("[data-ok]");
      ok.addEventListener("click", function () {
        ok.disabled = true;
        o.api("/api/vigie/place/carte", { methode: "POST", corps: { confirm: true } }).then(function () {
          S.ouvrir(o, S.resultatHtml("ok", t.seuil, t.carteFait, S.fermerBtn(lg, true)));
        }, function (e) { S.ouvrir(o, S.resultatHtml("err", t.pleinRefus, S.message(e), S.fermerBtn(lg, true))); });
      });
    });
  }
  function enregistrerSeuil(o, main) {
    var lg = o.langue(), t = T[lg], c = main.querySelector("#seuilPlace"), txt = String(c.value).trim();
    var s = /^\d{1,3}$/.test(txt) ? Number(txt) : NaN, avant = Number(c.getAttribute("data-avant")), pct = Number(c.getAttribute("data-pct"));
    if (!(s >= 50 && s <= 95)) { S.ouvrir(o, S.resultatHtml("err", t.refusEnr, t.seuilMal, S.fermerBtn(lg, true))); return; }
    if (s === avant) { S.ouvrir(o, S.resultatHtml("ok", t.seuil, t.rienChange, S.fermerBtn(lg, true))); return; }
    function envoyer() {
      o.api("/api/vigie/settings", { methode: "POST", corps: { enregistrements_max_pct: s } }).then(function () {
        c.defaultValue = String(s);
        S.ouvrir(o, S.resultatHtml("ok", t.seuil, t.seuilFait(s, sous(lg, placeVue)), S.fermerBtn(lg, true)));
        o.rafraichir();
      }, function (e) { S.ouvrir(o, S.resultatHtml("err", t.refusEnr, S.message(e), S.fermerBtn(lg, true))); });
    }
    if (!(s < avant && pct >= s)) { envoyer(); return; }
    S.ouvrir(o, S.fenetreHtml(t.seuil, "<p>" + esc(t.seuilConf(s, Math.round(pct), sous(lg, placeVue))) + "</p>", S.annulerBtn(lg) + S.btn(t.seuilOui, "trash", "solid", "var(--err)", " data-ok")), function (dl) {
      var ok = dl.querySelector("[data-ok]");
      ok.addEventListener("click", function () { ok.disabled = true; envoyer(); });
    });
  }

  // Le choix reste dans ce navigateur. Si le stockage local est bloqué, le garder jusqu’au rechargement.
  var cleConseil = "rtkc.conseilDisqueMasque", conseilMasque = false;
  try { conseilMasque = localStorage.getItem(cleConseil) === "1"; } catch (e) { }

  function conseilDisque(lg, p) {
    var st = stock(p), t = T[lg];
    if (conseilMasque || !st || !st.available || !sorties(p).some(function (x) { return !x.suspendu; })) { return ""; }
    var racine = volumeDonnees(p, "/");
    if (!racine || racine.d.kind !== "SD") { return ""; }
    return '<div class="c12" data-conseil-disque style="display:flex;align-items:center;gap:12px;flex-wrap:wrap">' +
      '<p style="flex:1 1 32em;margin:0;color:var(--ink2);line-height:1.55">' + esc(t.conseilDisque) + "</p>" +
      S.btn(t.masquerConseil, null, "ghost", null, " data-masquer-conseil") + "</div>";
  }

  function ssd(lg, p) {
    var t = T[lg], st = stock(p) || {};
    var al = (st.placements || []).filter(function (x) { return x.sd_with_ssd_available; }).map(function (x) {
      return '<p role="alert" style="margin:0 0 12px;font-size:14px;color:var(--warnt)">' + esc(t.ssdAlerte(x.data)) + "</p>";
    }).join("");
    return S.card("disk", t.ssdTitre, "", al + '<p style="margin:0 0 14px;font-size:14px;line-height:1.55;color:var(--ink2)">' + esc(t.ssdTexte) + '</p><div id="ssd" tabindex="-1"></div>' + (st.migration_available !== true ? "" :
      '<div data-ssd style="display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end">' + S.btn(t.ssdLire, "search", "ghost", null, " data-ssd-lire") + "</div>" +
      '<p role="status" data-ssd-res style="margin:12px 0 0;font-size:13px;color:var(--ink2)"></p>'), "c12");
  }

  function volumes(lg, p) {
    var t = T[lg], st = stock(p), rows = [];
    (st && Array.isArray(st.disks) ? st.disks : []).forEach(function (d) {
      (d.volumes || []).forEach(function (v) {
        rows.push('<tr><td class="m">' + esc(v.mount) + " (" + esc(base(d.device)) + ')</td><td class="m">' + esc(S.taille(v.free_bytes, lg)) + '</td><td class="m">' + esc(S.taille(v.total_bytes, lg)) +
          "</td><td>" + esc(v.writable === false ? t.non : t.oui) + "</td><td>" + esc(v.writable === false ? t.aucuneAlerte : t.alerte[v.alert] || t.aucuneAlerte) + "</td></tr>");
      });
    });
    return rows.length ? S.card("disk", t.volumes, "", S.tbl(t.vCols, rows, 600), "c12") : "";
  }

  function contenu(lg, d) {
    var t = T[lg], p = d.page || {};
    var html = S.pageHead(t.h1, t.intro, "") + '<div class="g">' + conseilDisque(lg, p) + disques(lg, p) + usage(lg, p) + conservation(lg, d) + "</div>" +
      "\n<!-- vigie:ajouts -->\n" + '<div class="g" style="margin-top:16px">' + cartePleine(lg, d) + volumes(lg, p) + ssd(lg, p) + "</div>";
    return S.inks(S.svgvars(html));
  }

  // ---- Faire de la place
  function nomRecepteur(d, id) {
    var ch = d.vigie && Array.isArray(d.vigie.pipelines) ? d.vigie.pipelines : [];
    for (var k = 0; k < ch.length; k++) { if (ch[k].id === id) { return (k + 1) + " · " + (ch[k].label || id); } }
    return id;
  }
  function tailleFichier(p, pipeline, index, day, nom) {
    var r = (p.rec && Array.isArray(p.rec.recordings) ? p.rec.recordings : []).filter(function (x) { return x.pipeline === pipeline && x.index === index; })[0];
    var j = r && Array.isArray(r.days) ? r.days.filter(function (x) { return x.day === day; })[0] : null;
    var f = j && Array.isArray(j.files) ? j.files.filter(function (x) { return x.name === nom; })[0] : null;
    return f ? nb(f.size) : null;
  }
  function place(o, d) {
    var lg = o.langue(), t = T[lg], p = d.page || {}, jours = plusCourte(p);
    var dlg = S.ouvrir(o, S.fenetreHtml(t.pTitre, "<p>" + esc(t.pLecture) + "</p>", S.annulerBtn(lg)));
    if (!dlg) { return; }
    o.api("/api/records/purge", { methode: "POST", corps: { older_than_days: jours, preview: true } }).then(function (r) {
      var del = Array.isArray(r.deleted) ? r.deleted : [], kept = Array.isArray(r.kept) ? r.kept : [];
      var nf = 0;
      del.forEach(function (x) { nf += nb(x.files) || 0; });
      var gardes = [], tg = 0;
      kept.forEach(function (k) {
        (Array.isArray(k.unsent) ? k.unsent : []).forEach(function (n) {
          var sz = tailleFichier(p, k.pipeline, k.index, k.day, n);
          if (sz !== null) { tg += sz; }
          gardes.push('<tr><td class="m">' + esc(n) + "</td><td>" + esc(nomRecepteur(d, k.pipeline)) + '</td><td class="m">' + esc(sz !== null ? S.taille(sz, lg) : "—") + "</td></tr>");
        });
      });
      var corps = "<p>" + esc(nf ? t.pTexte(jours, nf, S.taille(r.bytes, lg)) : t.pRien(jours)) + "</p>";
      if (gardes.length) {
        corps += '<h3 style="margin:18px 0 6px;font-family:' + S.DISP + ';font-size:16px;font-weight:600">' + esc(t.pGardes) + "</h3>" +
          '<p style="margin:0 0 10px;font-size:13px">' + esc(t.pGardesTexte(gardes.length, tg ? S.taille(tg, lg) : "")) + "</p>" + S.tbl(t.pCols, gardes, 0);
      }
      var pied = nf ? S.annulerBtn(lg) + S.btn(t.pSupprimer(nf), "trash", "solid", "var(--err)", " data-ok") : S.fermerBtn(lg, true);
      S.ouvrir(o, S.fenetreHtml(t.pTitre, corps, pied), function (dl) {
        var ok = dl.querySelector("[data-ok]");
        if (ok) { ok.addEventListener("click", function () { ok.disabled = true; supprimer(o, d, jours); }); }
      });
    }, function (e) {
      S.ouvrir(o, S.resultatHtml("err", t.pEchec, S.message(e), S.fermerBtn(lg) + S.lienBtn(t.pDiag, o.adresse("diagnostics-machine.html"), "search", "var(--ink)")));
    });
  }
  function supprimer(o, d, jours) {
    var lg = o.langue(), t = T[lg];
    o.api("/api/records/purge", { methode: "POST", corps: { older_than_days: jours, confirm: true } }).then(function (r) {
      var del = Array.isArray(r.deleted) ? r.deleted : [], kept = Array.isArray(r.kept) ? r.kept : [];
      var bons = del.filter(function (x) { return x.error === null; }), mauvais = del.filter(function (x) { return x.error !== null; });
      return o.api("/api/system").then(function (s) { return s; }, function () { return null; }).then(function (s) {
        var vd = s ? volumeDonnees({ sys: s }) : null;
        var libre = vd ? t.pLibre(S.taille(vd.v.free_bytes, lg), S.taille(vd.v.total_bytes, lg)) : "";
        if (!bons.length && mauvais.length) {
          S.ouvrir(o, S.resultatHtml("err", t.pEchec, mauvais.map(function (x) { return x.day + " : " + x.error; }).join(" ; "),
            S.fermerBtn(lg) + S.lienBtn(t.pDiag, o.adresse("diagnostics-machine.html"), "search", "var(--ink)")));
        } else {
          S.ouvrir(o, S.resultatHtml(mauvais.length ? "warn" : "ok", mauvais.length ? t.pPartiel : t.pFaite(S.taille(r.bytes, lg)),
            t.pFaiteTexte(bons.length, kept.length, libre) + (mauvais.length ? " " + mauvais.map(function (x) { return x.day + " : " + x.error; }).join(" ; ") : ""), S.fermerBtn(lg, true)));
        }
      });
    }, function (e) {
      S.ouvrir(o, S.resultatHtml("err", t.pEchec, S.message(e), S.fermerBtn(lg) + S.lienBtn(t.pDiag, o.adresse("diagnostics-machine.html"), "search", "var(--ink)")));
    });
  }

  // ---- Enregistrer les durées : une sortie à la fois ; la Station redémarre après chacune.
  function attendreRetour() {
    var debut = Date.now(), parti = false;
    return new Promise(function (ok, ko) {
      (function essai() {
        fetch("/api/status", { cache: "no-store", credentials: "same-origin" }).then(function (r) {
          if (r.ok && parti) { ok(); return; }
          if (!r.ok) { parti = true; }
          suite();
        }, function () { parti = true; suite(); });
      })();
      function suite() {
        if (Date.now() - debut > 90000) { ko(new Error("")); return; }
        setTimeout(function () {
          fetch("/api/status", { cache: "no-store", credentials: "same-origin" }).then(function (r) {
            if (r.ok && (parti || Date.now() - debut > 6000)) { ok(); return; }
            if (!r.ok) { parti = true; }
            suite();
          }, function () { parti = true; suite(); });
        }, 1000);
      }
    });
  }
  // Jours d'une sortie que la purge supprimera : plus vieux que `jours`, en UTC, comme la Station.
  function perdus(rec, x, jours, lg) {
    var t = T[lg], limite = new Date(Date.now() - jours * 86400000).toISOString().slice(0, 10).replace(/-/g, "");
    var r = (rec && Array.isArray(rec.recordings) ? rec.recordings : []).filter(function (y) {
      return y.pipeline === x.pipeline && y.index === x.o.index;
    })[0];
    if (!r || r.unavailable || rec.partial || !Array.isArray(r.days)) { return t.racInconnu; }
    var vieux = r.days.filter(function (j) { return j.day < limite; }), somme = 0;
    vieux.forEach(function (j) { somme += nb(j.size) || 0; });
    return t.racPerdu(vieux.length, S.taille(somme, lg));
  }
  // Valeur acceptée par la Station : elle devient tout de suite celle de référence du champ. La relecture qui suit
  // peut tarder (fichiers longs à parcourir) ou attendre la fin d'une saisie ; sans cela, l'enregistrement suivant
  // renverrait cette valeur, ou la prendrait pour un changement fait ailleurs et refuserait tout.
  function accepte(id, valeur) {
    var f = document.getElementById(id);
    if (f) { f.defaultValue = valeur; }
  }
  var envoi = false; // un seul enregistrement à la fois, de la relecture au retour de la Station
  // Durées allongées qui ne tiennent pas sur le disque des enregistrements, au débit mesuré par la Station : nombre de jours
  // possibles ; null si elles tiennent, si rien ne s'allonge ou si le débit n'est pas connu.
  function tropLong(d, liste) {
    var e = d.vigie && d.vigie.place, x = e && Array.isArray(e.sorties) ? e.sorties : [];
    if (!liste.some(function (c) { return c.jours > c.avant; }) || !e || nb(e.par_jour) === null || !e.par_jour) { return null; }
    var place = nb(e.libre) - nb(e.reserve), besoin = 0, debit = 0, garder = {};
    sorties(d.page || {}).forEach(function (y) { garder[y.pipeline + "/" + y.o.index] = nb(y.o.keep_days); });
    liste.forEach(function (c) { garder[c.pipeline + "/" + c.index] = c.jours; });
    x.forEach(function (y) {
      var j = garder[y.pipeline + "/" + y.index];
      place += nb(y.octets) || 0;
      if (nb(y.par_jour) && j) { besoin += y.par_jour * j; debit += y.par_jour; }
    });
    return debit && besoin > place ? Math.max(0, Math.floor(place / debit)) : null;
  }
  function enregistrer(o, d, main) {
    if (envoi) { return; }
    var lg = o.langue(), t = T[lg], p = d.page || {};
    var refus = function (texte) { envoi = false; S.ouvrir(o, S.resultatHtml("err", t.refusEnr, texte, S.fermerBtn(lg, true))); };
    var attente = function (texte) { envoi = true; S.ouvrir(o, S.resultatHtml("warn", t.conservation, texte, ""), null, true); };
    var changes = [], mal = false;
    // Seuls les champs que la personne a changés (valeur différente de celle affichée par la Station).
    main.querySelectorAll("[data-rinex]").forEach(function (f) {
      var v = Number(f.value.trim());
      if (f.value === f.defaultValue) { return; }
      if (!(Number.isInteger(v) && v >= 1 && v <= 3650)) { mal = true; f.setAttribute("aria-invalid", "true"); return; }
      var x = { id: f.id, pipeline: f.getAttribute("data-pipeline"), index: Number(f.getAttribute("data-index")), dir: f.getAttribute("data-dir"),
        rinex: f.getAttribute("data-rinex") === "1", avant: Number(f.defaultValue), jours: v, nom: f.labels[0].textContent.trim() };
      if (x.avant !== v) { changes.push(x); }
    });
    if (mal) { refus(t.joursMal); return; }
    // Journaux de la Station (propre au C) : vide ou 0 = sans limite, sinon 7 à 3650 jours.
    var fj = main.querySelector("#garderJournaux"), jv = null, jav = 0;
    if (fj && !fj.disabled && p.vg && fj.value !== fj.defaultValue) {
      var js = fj.value.trim(), jn = js === "" ? 0 : Number(js);
      if (!(Number.isInteger(jn) && (jn === 0 || (jn >= 7 && jn <= 3650)))) { fj.setAttribute("aria-invalid", "true"); refus(t.journauxMal); return; }
      jav = Number(fj.defaultValue) || 0;
      if (jn !== jav) { jv = jn; }
    }
    if (!changes.length && jv === null) { S.ouvrir(o, S.resultatHtml("ok", t.enregistre, t.rienChange, S.fermerBtn(lg, true))); return; }
    if (!changes.length) { demander([], null); return; }
    // recording_set remplace toute la sortie : les réglages sont relus avant l'envoi, et rien ne part si l'enregistrement
    // n'est plus celui de la page. Les fichiers, longs à parcourir, ne sont lus que pour une durée raccourcie.
    attente(t.patience);
    o.api("/api/settings").then(function (cfg) {
      var s = sorties({ cfg: cfg });
      var pareils = changes.every(function (c) {
        var x = s.filter(function (y) { return y.pipeline === c.pipeline && y.o.index === c.index; })[0];
        c.sortie = x;
        return x && (x.o.kind === "rinex") === c.rinex && x.o.dir === c.dir && nb(x.o.keep_days) === c.avant;
      });
      if (!pareils) { refus(t.ailleurs); return; }
      if (!changes.some(function (c) { return c.jours < c.avant; })) { demander(changes, null); return; }
      return lire(o.api, "/api/records").then(function (rec) { demander(changes, rec); });
    }).catch(function (e) { refus(S.message(e)); });

    // Une durée raccourcie fait supprimer des fichiers (ou des lignes de journal) : dit et confirmé avant tout envoi.
    function demander(liste, rec) {
      var l = liste.filter(function (c) { return c.jours < c.avant; }).map(function (c) {
        return t.passe(c.nom, c.avant, c.jours) + ", " + perdus(rec, c.sortie, c.jours, lg) +
          (c.rinex && (c.sortie.o.push || c.sortie.o.push_masked) ? " ; " + t.racDepot : "") + (c.sortie.suspendu ? " ; " + t.racSuspendu : "");
      });
      if (jv && (!jav || jv < jav)) { l.push(t.racJournaux(jv)); }
      var long_ = tropLong(d, liste), trop = long_ === null ? "" : "<p>" + esc(t.trop(long_)) + "</p>";
      if (!l.length && !trop) { envoyer(liste); return; }
      envoi = false;
      var corps = l.length ? "<p>" + esc(t.racTexte) + "</p><ul>" + l.map(function (x) { return "<li>" + esc(x) + "</li>"; }).join("") + "</ul>" + trop : trop;
      S.ouvrir(o, S.fenetreHtml(l.length ? t.racTitre : t.tropTitre, corps, S.annulerBtn(lg) + (l.length ? S.btn(t.racOui, "trash", "solid", "var(--err)", " data-ok") : S.btn(t.tropOui, "check", "solid", null, " data-ok"))), function (dl) {
        var ok = dl.querySelector("[data-ok]");
        ok.addEventListener("click", function () { ok.disabled = true; envoyer(liste); });
      });
    }
    function envoyer(liste) {
      var k = 0, faits = [];
      // Un refus après des envois réussis dit aussi ce qui est déjà enregistré.
      function echec(texte) {
        if (!faits.length) { refus(texte); return; }
        envoi = false;
        var tout = faits.length === liste.length + (jv === null ? 0 : 1);
        S.ouvrir(o, S.resultatHtml("err", tout ? t.conservation : t.partiel, texte + " " + t.dejaFait(faits), S.fermerBtn(lg, true)));
      }
      function suivant() {
        if (k >= liste.length) {
          envoi = false;
          var dit = (jv === null ? [] : [t.journauxFait(jv)]).concat(liste.length ? [t.enregistreTexte(liste.map(function (c) { return t.passe(c.nom, c.avant, c.jours); }))] : []);
          S.ouvrir(o, S.resultatHtml("ok", t.enregistre, dit.join(" "), S.fermerBtn(lg, true)));
          return;
        }
        var c = liste[k], out = c.sortie.o;
        var ch = { op: "recording_set", pipeline: c.pipeline, index: c.index, kind: c.rinex ? "rinex" : "rtcm", keep_days: c.jours };
        ["version", "period", "interval_s", "gzip", "hatanaka", "marker", "dir", "push"].forEach(function (n) { if (out[n] !== undefined && out[n] !== null) { ch[n] = out[n]; } });
        if (out.push_masked) { ch.keep_push = true; } // dépôt masqué sans session : la Station garde le sien
        attente(t.enCours(k + 1, liste.length));
        o.api("/api/settings/apply", { methode: "POST", corps: { change: ch } }).then(function () {
          accepte(c.id, String(c.jours));
          faits.push(t.passe(c.nom, c.avant, c.jours));
          return attendreRetour().then(function () { k++; suivant(); }, function () { echec(t.retourAbsent); });
        }, function (e) { echec(S.message(e)); });
      }
      if (jv === null) { suivant(); return; }
      attente(t.patience);
      o.api("/api/vigie/settings", { methode: "POST", corps: { journaux_jours: jv } }).then(function () {
        accepte("garderJournaux", jv ? String(jv) : "");
        faits.push(t.journauxFait(jv).replace(/\.$/, ""));
        suivant();
      }, function (e) { refus(S.message(e)); });
    }
  }

  // ---- Déplacement vers un SSD (ancien écran, system.js) : POST /api/system/storage status,
  // preview, puis apply après confirmation ; une fois envoyé, jamais répété depuis la page.
  var ssdEnvoye = false;
  function ssdBrancher(main, o) {
    var b = main.querySelector("[data-ssd-lire]"), zone = main.querySelector("[data-ssd]"), res = main.querySelector("[data-ssd-res]");
    if (!b) { return; }
    b.addEventListener("click", function () {
      var lg = o.langue(), t = T[lg];
      b.disabled = true;
      o.api("/api/system/storage", { methode: "POST", corps: { request: { command: "status" } } }).then(function (r) {
        var cibles = r && Array.isArray(r.targets) ? r.targets : [], data = r && Array.isArray(r.datasets) ? r.datasets : [];
        res.textContent = r && r.phase ? String(r.phase) : "";
        b.disabled = false;
        if (!cibles.length || !data.length) { res.textContent += (res.textContent ? " · " : "") + t.ssdAucune; return; }
        var opt = function (l) { return l.map(function (x) { return '<option value="' + esc(x.id) + '">' + esc(x.id) + "</option>"; }).join(""); };
        var anc = zone.querySelectorAll(".fd,[data-ssd-apercu]");
        anc.forEach(function (x) { x.remove(); });
        zone.insertAdjacentHTML("beforeend", '<div class="fd "><label for="ssdData">' + esc(t.ssdDonnees) + '</label><select id="ssdData">' + opt(data) + "</select></div>" +
          '<div class="fd "><label for="ssdCible">' + esc(t.ssdCible) + '</label><select id="ssdCible">' + opt(cibles) + "</select></div>" +
          S.btn(t.ssdApercu, "arrow", "ghost", null, " data-ssd-apercu" + (r.available && !ssdEnvoye ? "" : " disabled")));
        zone.querySelector("[data-ssd-apercu]").addEventListener("click", function (ev) {
          var pb = ev.currentTarget;
          pb.disabled = true;
          o.api("/api/system/storage", { methode: "POST", corps: { request: { command: "preview", dataset: zone.querySelector("#ssdData").value, target: zone.querySelector("#ssdCible").value } } }).then(function (pv) {
            S.ouvrir(o, S.fenetreHtml(t.ssdConfTitre, "<p>" + esc(t.ssdConf(pv.files, S.taille(pv.bytes, lg))) + "</p>", S.annulerBtn(lg) + S.btn(t.ssdGo, "arrow", "solid", "var(--ink)", " data-ok")), function (dlg) {
              dlg.querySelector("[data-ok]").addEventListener("click", function (e2) {
                e2.currentTarget.disabled = true;
                ssdEnvoye = true;
                o.api("/api/system/storage", { methode: "POST", corps: { request: { command: "apply", plan_token: pv.plan_token, confirmed: true } } }).then(function (ap) {
                  var bon = ap && ap.phase === "applied" && ap.original_retained;
                  S.ouvrir(o, S.resultatHtml(bon ? "ok" : "warn", t.ssdTitre, bon ? t.ssdFait : t.ssdIncertain, S.fermerBtn(lg, true)));
                }, function () { S.ouvrir(o, S.resultatHtml("warn", t.ssdTitre, t.ssdIncertain, S.fermerBtn(lg, true))); });
              });
            });
            pb.disabled = ssdEnvoye;
          }, function () { res.textContent = t.ssdRefus; pb.disabled = false; });
        });
      }, function () { res.textContent = t.ssdIndispo; b.disabled = false; });
    });
  }

  function brancher(main, d, o) {
    if (!main) { return; }
    var masquer = main.querySelector("[data-masquer-conseil]");
    if (masquer) {
      masquer.addEventListener("click", function () {
        conseilMasque = true;
        try { localStorage.setItem(cleConseil, "1"); } catch (e) { }
        masquer.closest("[data-conseil-disque]").remove();
      });
    }
    var pl = main.querySelector("[data-place]");
    if (pl) { pl.addEventListener("click", function () { place(o, d); }); }
    var en = main.querySelector("[data-enregistrer]");
    if (en) { en.addEventListener("click", function () { enregistrer(o, d, main); }); }
    var ca = main.querySelector("[data-carte]");
    if (ca) { ca.addEventListener("click", function () { accepterCarte(o, ca.getAttribute("data-carte")); }); }
    var se = main.querySelector("[data-seuil]");
    if (se) { se.addEventListener("click", function () { enregistrerPlein(o, main); }); }
    // Champ passé à un autre récepteur par une relecture : une valeur tapée pour l'ancien ne le suit pas.
    main.querySelectorAll("[data-rinex]").forEach(function (f) {
      if (f.vigieDe && f.vigieDe !== f.id) { f.value = f.defaultValue; }
      f.vigieDe = f.id;
    });
    ssdBrancher(main, o);
    derniers = { o: o, d: d, main: main };
    if (!dejaOuverte) { atteindre(); }
  }
  // Adresse « #place » prise sans recharger la page (lien de la même page) : la fenêtre s'ouvre aussitôt ; la
  // page n'est plus rebranchée à chaque relecture (rendu partiel), elle ne l'attend donc pas.
  var derniers = null;
  function atteindre() {
    if (!derniers) { return; }
    if (location.hash === "#place") { dejaOuverte = true; place(derniers.o, derniers.d); }
    if (location.hash === "#ssd") {
      var lire = derniers.main.querySelector("[data-ssd-lire]");
      if (!lire) { VigieVue.montrer(derniers.main.querySelector("#ssd")); }
      if (lire) {
        dejaOuverte = true;
        VigieVue.montrer(lire);
        lire.focus();
        // Lire les destinations uniquement. Préparation et confirmation restent explicites.
        if (!derniers.main.querySelector("#ssdCible")) { lire.click(); }
      }
    }
  }
  window.addEventListener("hashchange", atteindre);

  Vigie.page({ onglet: "systeme.html", sous: "systeme-disques.html", titre: { fr: "Système", en: "System" }, intervalle: 15000, injoignable: false,
    charger: charger, contenu: contenu, brancher: brancher });
})();

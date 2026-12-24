// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Réglages », sous-onglet « Avancé ». Données :
// /api/settings (chaînes, groupes d'antenne, secours, complément, journal des réglages),
// /api/vigie/reglages (niveau du journal, fuseau horaire et serveurs de temps de la machine, lus par
// la Station C).
//   - Fonctions (offertes à toutes les Stations, décision du propriétaire du 16/12/2026 : plus de mode
//     simple ni pro) : contrôle croisé (même groupe d'antenne, antenna_group_set), entrée de secours
//     (base voisine en secours des récepteurs, secours_set), secours et complément des constellations
//     (secours_set, complete_set).
//   - Technique : valeurs de la machine, en lecture seule (elles se règlent sur la machine).
//   - Réglages en fichier : GET /api/vigie/settings/export, POST /api/vigie/settings/import (format
//     « rtkc-station-reglages », version 1, propre au C ; ancien nom du format accepté ; sans les secrets).
//   - Remise à zéro : POST /api/vigie/reset {"confirm": true} (réglages d'usine, premier récepteur
//     gardé, fichiers enregistrés gardés, secrets et liaison au hub effacés).
// Partie ajoutée : base voisine (neighbor_add), modèle du site (model),
// montage expérimental (experimental_add), journal des réglages.
/* global Vigie, VR */
(function () {
  "use strict";
  var zeroArme = false; // remise à zéro : premier clic fait, en attente de confirmation
  var esc = VR.esc;
  var aImporter = null; // {nom, corps}
  var croiseOuvert = false, croiseChoix = []; // récepteurs cochés, gardés si la Station refuse
  var chainesOuvert = false; // Le choix des récepteurs ne vaut pas activation du secours.
  var chainesChoix = { a: "", b: "", relais: true, complete: false }; // choix gardé si la Station refuse
  var modelePre = null; // {model, a, b} : « Modèle du site » prérempli par le panneau SSR (rien n'est envoyé)
  var ssrChk = null; // vérification du flux par le hub : {id, at, ok, findings} (relue toutes les 5 min)
  var ssrNote = null; // dernier niveau du mode SSR inscrit au journal de la station
  var T = {
    fr: {
      h1: "Réglages avancés", sous: "À ne changer qu'en connaissance de cause. Chaque changement est noté dans le journal.",
      fonctions: "Fonctions",
      croise: "Contrôle croisé des récepteurs",
      croiseTxt: function (g, n) { return g ? "Compare en continu les positions des " + n + " récepteurs du groupe d'antenne « " + g + " »." : "Compare les récepteurs branchés sur une même antenne (même groupe d'antenne) ; il en faut deux."; },
      secoursE: "Entrée de secours",
      secoursTxt: function (v) { return v ? "La base voisine « " + v + " » reprend la diffusion si tous les récepteurs tombent." : "Reprend les corrections d'une base voisine si tous les récepteurs tombent ; ajoutez d'abord une base voisine (plus bas)."; },
      chaines: "Secours et complément des constellations",
      chainesTxt: function (l) { return l.length ? l.join(" ; ") + "." : "Aucun récepteur ne complète ni ne relaie un autre : réglez-le sur la page de chaque récepteur ou avec le modèle du site (plus bas)."; },
      complete: function (a, b) { return a + " complété par " + b; }, relaye: function (a, b) { return a + " relayé par " + b; },
      actif: "activé", coupe: "coupé",
      technique: "Technique", journal: "Niveau du journal", fuseau: "Fuseau horaire", ntp: "Serveur de temps", inconnu: "inconnu",
      defaut: function (v) { return v + " (par défaut)"; },
      fichier: "Réglages en fichier", fichierTxt: "Pour copier les réglages sur une autre station ou les garder à part. Les mots de passe ne sont jamais dans le fichier.",
      exporter: "Exporter les réglages", importer: "Importer un fichier", confirmerImport: function (n) { return "Importer « " + n + " » : confirmer"; },
      importOk: "Réglages importés : la station redémarre (2 s).", lu: function (n) { return "Fichier « " + n + " » lu : cliquez encore pour l'importer (station.toml remplacé, accès à la page et liaison au hub de ce boîtier gardés ; une copie de l'ancien station.toml est gardée)."; },
      illisible: "Fichier illisible : il faut un fichier exporté par une station (JSON).", exportOk: "Fichier « reglages-station.json » téléchargé.",
      zero: "Remise à zéro", zeroTxt: "Efface tous les réglages de ce boîtier. Les fichiers enregistrés sont gardés. La station devra être réinscrite auprès du hub.",
      zeroB: "Remettre les réglages d'usine", zeroConfirmer: "Confirmer la remise à zéro", zeroAvant: "Cliquez encore pour confirmer : réglages d'usine (nom « Ma base », premier récepteur seul), mot de passe de la page et liaison au hub effacés.",
      zeroOk: "Réglages d'usine écrits : la station redémarre. Choisissez un nouveau mot de passe à la connexion.",
      // partie ajoutée
      plus: "Autres réglages avancés",
      techNote: function (t) { return "Valeurs de la machine, lues par la station : journal " + (t.log_source === "RUST_LOG" ? "réglé par la variable RUST_LOG du service" : "au niveau par défaut") + " ; fuseau " + (t.timezone_source ? "lu dans " + t.timezone_source : "inconnu") + " ; serveurs de temps " + (t.ntp_source ? "lus dans " + t.ntp_source : "introuvables dans la configuration de chrony, timesyncd ou ntpd") + ". Ils se changent sur la machine (service, timedatectl)."; },
      voisine: "Ajouter une base voisine", vId: "Identifiant de la base voisine", vHote: "Caster", vPort: "Port", vMp: "Point de montage de la base voisine", vUser: "Utilisateur", vMdp: "Mot de passe", vTls: "TLS",
      vNote: "Lue comme un récepteur sans sortie : elle sert de référence au contrôle de position et d'entrée de secours. Choisissez une base proche (moins de 20 km) dont la position est connue.",
      vAjouter: "Ajouter la base voisine", oui: "oui", non: "non",
      modele: "Modèle du site", modeleNote: "Deux récepteurs sur la même antenne (séparateur) : B complète les constellations que A n'émet pas et prend le relais si A se tait. SSR : A alimente Centipède, B le hub et le RINEX.",
      modeleL: "Modèle", mTr: "Correction en temps réel, deux récepteurs", mSsr: "Base expérimentale SSR", ra: "Récepteur A", rb: "Récepteur B", modeleEnr: "Mettre en place",
      exp: "Montage expérimental", expNote: "Le nouveau montage lit le même récepteur, pour un point de montage à part ; les casters du récepteur repris ne changent pas.",
      expSrc: "Récepteur repris", expId: "Identifiant du nouveau montage", expEnr: "Créer le montage",
      journalT: "Journal des réglages", journalVide: "Aucun changement noté.",
      // interrupteur « Contrôle croisé » coupé : choix des récepteurs de la même antenne, sur place
      crQui: "Cochez les récepteurs branchés sur la même antenne (séparateur), et seulement ceux-là.",
      crAide: "Une erreur ici fausse la comparaison et peut mélanger les mesures de deux antennes.",
      crGroupe: function (g) { return "groupe « " + g + " »"; }, crSuspendu: "suspendu", crNtrip: "lu par NTRIP", crManque: "Cochez au moins deux récepteurs.",
      crQ: "Remplacer les groupes d'antenne ?", crOui: "Mettre sur la même antenne",
      crTexte: function (g, l) { return "Ces récepteurs seront déclarés sur la même antenne (groupe « " + g + " ») et perdront leur groupe actuel : " + l + "."; },
      // interrupteur « Secours et complément » coupé : choix des récepteurs, sur place
      chA: "Récepteur secouru et complété", chB: "par le récepteur", choisir: "— choisir —",
      chRelais: "il prend le relais si le premier se tait", chCompl: "il complète les constellations manquantes (les deux sur la même antenne : même groupe d'antenne)",
      couperQ: "Désactiver tous les liens entre récepteurs ?", couperOui: "Désactiver les liens",
      couperTexte: "Les secours et les compléments ci-dessous seront retirés. Les bases voisines resteront disponibles.",
      chActiver: "Activer", chAnnuler: "Annuler", chManque: "Choisissez deux récepteurs différents.",
      chGroupe: function (a, b) { return "Le complément demande la même antenne : donnez d'abord à " + a + " et " + b + " le même groupe d'antenne (page de chaque récepteur, ou « Contrôle croisé » ci-dessus). Rien n'a été envoyé."; }, chRien: "Cochez au moins le relais ou le complément.",
      // SSR régional (ancienne page Rust : ssrPanel ; GET /api/settings/ssr-check, POST /api/settings/ssr-state)
      ssr: "SSR régional", ssrDetail: "Voir le détail",
      ssrEtats: { impossible: "Pas possible", incomplet: "À compléter", pret: "Prêt", interrompu: "Interrompu", service: "En service" },
      ssrQueFaire: "Que faire : ", ssrVoirDiag: "Voir dans Diagnostics",
      ssrDetailTxt: "En mode SSR, la base aide aussi le hub à calculer des corrections valables pour toute une région (SSR) et à connaître sa position au millimètre. Centipède garde son flux.",
      ssrFournis: "Ce que vous fournissez", ssrFait: "Ce que la station fait elle-même",
      rxnom: { x5: "mosaic-X5", um982: "UM982", um980: "UM980", x20p: "X20P", f9p: "ZED-F9P", autre: "récepteur" },
      um980: "refusé par le VBS de Centipède (RTK direct seulement)",
      pCompat: "Récepteur compatible", pAnt: "Modèle de l'antenne réelle", pHub: "Station reliée au hub",
      badB: function (b) { return b + " est un UM980 : défaut P(Y), il ne peut pas servir le SSR."; },
      roles: function (b, kb, a, ka) { return b + " (" + kb + ") pour le hub, " + a + " (" + ka + ") pour Centipède."; },
      aucunCompat: "Aucun récepteur compatible : il faut un mosaic-X5 ou un UM982.",
      antOk: function (n, b) { return n + " sur " + b + "."; }, antManque: function (b) { return "Le hub a besoin du modèle exact de l'antenne" + (b ? " de " + b : "") + "."; },
      lienOk: "Liaison en place.", lienManque: "Le hub calcule le SSR : la station doit lui être reliée.",
      todoBadB: "Mettre le mosaic-X5 en B avec « Activer ».", todoBrancher: "Brancher un mosaic-X5 (ou un UM982) sur la même antenne.",
      bChanger: "Changer les récepteurs", bAntenne: "Indiquer le modèle de l'antenne", bRelier: "Relier au hub", bActiver: "Activer", bVoirLiaison: "Voir la liaison",
      bAntenneDe: function (b) { return "Antenne de " + b; },
      pret: function (b, a) { return "Tout est prêt : « Activer » range les flux, " + b + " pour le hub, " + a + " pour Centipède."; },
      plusRien: function (b) { return "Le hub ne reçoit plus rien de " + b + "."; }, todoLiaison: "Vérifier la liaison au hub (réseau de la station, hub allumé).",
      incomplet: function (b) { return "Le flux de " + b + " n'est pas encore complet pour le calcul régional."; },
      verif: "Vérification du flux reçu par le hub…",
      service: function (b, a) { return "Le hub reçoit le flux de " + b + " et calcule le SSR régional ; Centipède reste sur " + a + "."; },
      dGroupe: "Même antenne et RINEX quotidien", dGroupeOk: function (a, b) { return a + " et " + b + " groupés, RINEX sur " + b + "."; }, dGroupeNon: "Fait par « Activer ».",
      dFlux: "Flux reçu et complet", dApres: "Après la liaison au hub.", dHubMuet: "Le hub ne répond pas.", dVerif: "Vérification…", dComplet: "Flux complet pour le calcul régional.",
      dGinan: "Calcul SSR régional du hub (Ginan)", dGinanOk: "En marche pour cette base.",
      gAttente: "En attente de la liaison au hub.", gInconnu: "Le hub ne dit pas encore s'il utilise ce flux pour le SSR régional.", gMaj: "Mettre le hub à jour.",
      gArret: "Le hub n'a pas encore le calcul SSR régional en marche.", gArretTodo: "Demander à l'administrateur du hub de le mettre en marche.",
      gEcarte: function (r) { return "Le hub écarte cette base du calcul régional : " + r + "."; }, gAntTodo: "Indiquer le modèle de l'antenne.", gAdmin: "Voir avec l'administrateur du hub.",
      gPasDonnee: "La base n'est pas encore donnée au calcul régional.", gPasDonneeTodo: "Elle le sera dès que le mode SSR est actif : la station le déclare au hub.",
      gOk: "Le hub utilise ce flux pour le SSR régional.", chkIndispo: "vérification indisponible", injoignable: "station injoignable",
      ssrBloque: function (mb) { return "Machine trop juste pour le mode base SSR : " + (mb ? mb + " Mo" : "mémoire insuffisante") + ", il faut 2 Go au moins (Orange Pi Zero 3 ou Raspberry Pi 4 conseillé)."; },
      ssrPrerempli: "Le formulaire « Modèle du site » est prérempli (base expérimentale SSR) : vérifiez A et B puis « Mettre en place ».",
    },
    en: {
      h1: "Advanced settings", sous: "Only change these if you know what you are doing. Every change is written to the log.",
      fonctions: "Features",
      croise: "Receiver cross-check",
      croiseTxt: function (g, n) { return g ? "Continuously compares the positions of the " + n + " receivers of antenna group “" + g + "”." : "Compares receivers connected to the same antenna (same antenna group); two are needed."; },
      secoursE: "Backup input",
      secoursTxt: function (v) { return v ? "The neighbouring base “" + v + "” takes over broadcasting if all receivers fail." : "Takes corrections from a neighbouring base if all receivers fail; first add a neighbouring base (below)."; },
      chaines: "Constellation backup and completion",
      chainesTxt: function (l) { return l.length ? l.join("; ") + "." : "No receiver completes or relays another: set it on each receiver's page or with the site model (below)."; },
      complete: function (a, b) { return a + " completed by " + b; }, relaye: function (a, b) { return a + " relayed by " + b; },
      actif: "on", coupe: "off",
      technique: "Technical", journal: "Log level", fuseau: "Time zone", ntp: "Time server", inconnu: "unknown",
      defaut: function (v) { return v + " (default)"; },
      fichier: "Settings file", fichierTxt: "To copy the settings to another station or keep them aside. Passwords are never in the file.",
      exporter: "Export settings", importer: "Import a file", confirmerImport: function (n) { return "Import “" + n + "”: confirm"; },
      importOk: "Settings imported: the station restarts (2 s).", lu: function (n) { return "File “" + n + "” read: click again to import it (station.toml replaced, this unit's page access and hub link kept; a copy of the old station.toml is kept)."; },
      illisible: "Unreadable file: a file exported by a station (JSON) is expected.", exportOk: "File “reglages-station.json” downloaded.",
      zero: "Factory reset", zeroTxt: "Erases all settings of this unit. Recorded files are kept. The station will have to be registered with the hub again.",
      zeroB: "Restore factory settings", zeroConfirmer: "Confirm the factory reset", zeroAvant: "Click again to confirm: factory settings (name “Ma base”, first receiver only), page password and hub link erased.",
      zeroOk: "Factory settings written: the station restarts. Choose a new password when signing in.",
      plus: "Other advanced settings",
      techNote: function (t) { return "Machine values, read by the station: log " + (t.log_source === "RUST_LOG" ? "set by the service's RUST_LOG variable" : "at the default level") + "; time zone " + (t.timezone_source ? "read from " + t.timezone_source : "unknown") + "; time servers " + (t.ntp_source ? "read from " + t.ntp_source : "not found in the chrony, timesyncd or ntpd configuration") + ". They are changed on the machine (service, timedatectl)."; },
      voisine: "Add a neighbouring base", vId: "Neighbouring base ID", vHote: "Caster", vPort: "Port", vMp: "Neighbouring base mountpoint", vUser: "User", vMdp: "Password", vTls: "TLS",
      vNote: "Read like a receiver without outputs: it serves as reference for the position check and as backup input. Choose a nearby base (under 20 km) with a known position.",
      vAjouter: "Add the neighbouring base", oui: "yes", non: "no",
      modele: "Site model", modeleNote: "Two receivers on the same antenna (splitter): B completes the constellations A lacks and takes over if A goes silent. SSR: A feeds Centipède, B the hub and RINEX.",
      modeleL: "Model", mTr: "Real-time correction, two receivers", mSsr: "Experimental SSR base", ra: "Receiver A", rb: "Receiver B", modeleEnr: "Set up",
      exp: "Experimental setup", expNote: "The new setup reads the same receiver, for a separate mountpoint; the casters of the reused receiver do not change.",
      expSrc: "Reused receiver", expId: "New setup ID", expEnr: "Create the setup",
      journalT: "Settings log", journalVide: "No change logged.",
      crQui: "Tick the receivers connected to the same antenna (splitter), and only those.",
      crAide: "A mistake here distorts the comparison and can mix the measurements of two antennas.",
      crGroupe: function (g) { return "group “" + g + "”"; }, crSuspendu: "suspended", crNtrip: "read over NTRIP", crManque: "Tick at least two receivers.",
      crQ: "Replace the antenna groups?", crOui: "Put on the same antenna",
      crTexte: function (g, l) { return "These receivers will be declared on the same antenna (group “" + g + "”) and will lose their current group: " + l + "."; },
      chA: "Receiver backed up and completed", chB: "by receiver", choisir: "— choose —",
      chRelais: "it takes over if the first one goes silent", chCompl: "it completes the missing constellations (both on the same antenna: same antenna group)",
      couperQ: "Turn off all links between receivers?", couperOui: "Turn off links",
      couperTexte: "The following backup and completion links will be removed. Neighbouring bases will remain available.",
      chActiver: "Turn on", chAnnuler: "Cancel", chManque: "Choose two different receivers.",
      chGroupe: function (a, b) { return "Completion needs the same antenna: first give " + a + " and " + b + " the same antenna group (each receiver page, or “Cross-check” above). Nothing was sent."; }, chRien: "Tick at least the takeover or the completion.",
      ssr: "Regional SSR", ssrDetail: "See the details",
      ssrEtats: { impossible: "Not possible", incomplet: "To complete", pret: "Ready", interrompu: "Interrupted", service: "In service" },
      ssrQueFaire: "What to do: ", ssrVoirDiag: "See in Diagnostics",
      ssrDetailTxt: "In SSR mode, the base also helps the hub compute corrections valid for a whole region (SSR) and know its position to the millimetre. Centipède keeps its stream.",
      ssrFournis: "What you provide", ssrFait: "What the station does itself",
      rxnom: { x5: "mosaic-X5", um982: "UM982", um980: "UM980", x20p: "X20P", f9p: "ZED-F9P", autre: "receiver" },
      um980: "refused by the Centipède VBS (direct RTK only)",
      pCompat: "Compatible receiver", pAnt: "Model of the real antenna", pHub: "Station linked to the hub",
      badB: function (b) { return b + " is a UM980: P(Y) defect, it cannot serve SSR."; },
      roles: function (b, kb, a, ka) { return b + " (" + kb + ") for the hub, " + a + " (" + ka + ") for Centipède."; },
      aucunCompat: "No compatible receiver: a mosaic-X5 or a UM982 is needed.",
      antOk: function (n, b) { return n + " on " + b + "."; }, antManque: function (b) { return "The hub needs the exact antenna model" + (b ? " of " + b : "") + "."; },
      lienOk: "Link in place.", lienManque: "The hub computes the SSR: the station must be linked to it.",
      todoBadB: "Put the mosaic-X5 as B with “Turn on”.", todoBrancher: "Connect a mosaic-X5 (or a UM982) to the same antenna.",
      bChanger: "Change the receivers", bAntenne: "Give the antenna model", bRelier: "Link to the hub", bActiver: "Turn on", bVoirLiaison: "See the link",
      bAntenneDe: function (b) { return "Antenna of " + b; },
      pret: function (b, a) { return "All ready: “Turn on” arranges the streams, " + b + " for the hub, " + a + " for Centipède."; },
      plusRien: function (b) { return "The hub no longer receives anything from " + b + "."; }, todoLiaison: "Check the hub link (station network, hub running).",
      incomplet: function (b) { return "The stream of " + b + " is not yet complete for the regional computation."; },
      verif: "Checking the stream received by the hub…",
      service: function (b, a) { return "The hub receives the stream of " + b + " and computes the regional SSR; Centipède stays on " + a + "."; },
      dGroupe: "Same antenna and daily RINEX", dGroupeOk: function (a, b) { return a + " and " + b + " grouped, RINEX on " + b + "."; }, dGroupeNon: "Done by “Turn on”.",
      dFlux: "Stream received and complete", dApres: "After the hub link.", dHubMuet: "The hub does not answer.", dVerif: "Checking…", dComplet: "Stream complete for the regional computation.",
      dGinan: "Regional SSR computation of the hub (Ginan)", dGinanOk: "Running for this base.",
      gAttente: "Waiting for the hub link.", gInconnu: "The hub does not say yet whether it uses this stream for regional SSR.", gMaj: "Update the hub.",
      gArret: "The hub does not run the regional SSR computation yet.", gArretTodo: "Ask the hub administrator to start it.",
      gEcarte: function (r) { return "The hub leaves this base out of the regional computation: " + r + "."; }, gAntTodo: "Give the antenna model.", gAdmin: "See with the hub administrator.",
      gPasDonnee: "The base is not yet given to the regional computation.", gPasDonneeTodo: "It will be as soon as SSR mode is active: the station declares it to the hub.",
      gOk: "The hub uses this stream for regional SSR.", chkIndispo: "check unavailable", injoignable: "station unreachable",
      ssrBloque: function (mb) { return "Machine too small for SSR base mode: " + (mb ? mb + " MB" : "not enough memory") + ", at least 2 GB is needed (Orange Pi Zero 3 or Raspberry Pi 4 advised)."; },
      ssrPrerempli: "The “Site model” form is filled in (experimental SSR base): check A and B then “Set up”.",
    }
  };

  var voisines = VR.voisines;
  // Une base voisine n'est pas une chaîne dérivée. Elle sert de source,
  // jamais de récepteur à secourir ni de candidat aux montages locaux.
  function locaux(set) {
    var vois = voisines(set);
    return VR.recepteurs(set).filter(function (q) { return vois.indexOf(q) < 0; });
  }
  function etat(d) {
    var set = d.page.set, rx = locaux(set), ids = rx.map(function (q) { return q.id; });
    var groupes = {};
    rx.forEach(function (q) { var g = (q.station || {}).antenna_group; if (g) { (groupes[g] = groupes[g] || []).push(q.id); } });
    var g = Object.keys(groupes).filter(function (k) { return groupes[k].length > 1; })[0] || null;
    var vs = voisines(set).map(function (q) { return q.id; });
    var vSec = null, liens = [];
    rx.forEach(function (q) {
      (q.secours || []).forEach(function (s) { if (vs.indexOf(s) >= 0) { vSec = s; } else if (ids.indexOf(s) >= 0) { liens.push(["r", q.id, s]); } });
      (q.complete || []).forEach(function (s) { if (ids.indexOf(s) >= 0) { liens.push(["c", q.id, s]); } });
    });
    return { rx: rx, groupe: g, membres: g ? groupes[g] : [], voisines: vs, vSec: vSec, liens: liens };
  }

  // ---- SSR régional (ancienne page Rust, ssrPanel) : rôles des récepteurs, prérequis, état.
  // Type de récepteur lu dans son modèle déclaré et son nom, puis son entrée (jamais un secours).
  function rxKind(q) {
    var kind = function (t) { return /mosaic|septentrio|\bx5\b|sbf/.test(t) ? "x5" : /um982/.test(t) ? "um982" : /um980/.test(t) ? "um980" : /x20p/.test(t) ? "x20p" : /f9p|u-?blox|zed/.test(t) ? "f9p" : "autre"; };
    var own = kind([(q.station || {}).receiver, q.id].join(" ").toLowerCase());
    if (own !== "autre") { return own; }
    return kind((q.inputs || []).filter(function (i) { return i.kind !== "chain" && !/^récepteur de la chaîne/.test(i.label || ""); }).map(function (i) { return i.label; }).join(" ").toLowerCase());
  }
  function ssrRoles(present) {
    var by = function (order, not) { return order.map(function (k) { return present.filter(function (q) { return rxKind(q) === k && q !== not; })[0]; }).filter(Boolean)[0] || null; };
    var b = by(["x5", "um982", "autre", "f9p"], null);
    return { a: by(["um982", "um980", "autre", "f9p"], b), b: b };
  }
  function presents(set) { return locaux(set).filter(function (q) { return q.enabled !== false; }); }
  function relie(q) { return !!(q && (q.hub || q.hub_link)); }
  // Page de réglages d'un récepteur (reglages.html, reglages-r2.html…) : son antenne s'y règle.
  function pageRx(set, id) {
    var i = VR.recepteurs(set).map(function (q) { return q.id; }).indexOf(id);
    return i <= 0 ? "reglages.html" : "reglages-r" + (i + 1) + ".html";
  }
  function ginanEtat(t, st, b, hubOk) {
    var h = ((st.hubs || []).filter(function (x) { return b && x.pipeline === b.id; })[0]) || {};
    var gn = ((((h.resources || {}).generations || {}).body) || {}).ginan;
    if (!hubOk) { return [false, t.gAttente, "", null]; }
    if (!gn) { return [false, t.gInconnu, t.gMaj, null]; }
    if (!gn.running) { return [false, t.gArret, t.gArretTodo, null]; }
    if (gn.skipped_reason) { var ant = /antenn/i.test(gn.skipped_reason); return [false, t.gEcarte(gn.skipped_reason), ant ? t.gAntTodo : t.gAdmin, ant ? "antenne" : null]; }
    if (!gn.base_enabled) { return [false, t.gPasDonnee, t.gPasDonneeTodo, null]; }
    return [true, t.gOk, "", null];
  }
  function ssrEtat(t, d) {
    var set = d.page.set, st = d.status || {}, present = presents(set), r = ssrRoles(present), a = r.a, b = r.b;
    var cfgB = present.filter(function (q) {
      return q.station && q.station.antenna_group && (q.outputs || []).some(function (o) { return o.kind === "rinex"; }) &&
        present.some(function (x) { return x !== q && x.station && x.station.antenna_group === q.station.antenna_group; });
    })[0];
    var badB = cfgB && rxKind(cfgB) === "um980" ? cfgB : null;
    var antenna = !!(b && b.station && b.station.antenna) && b.station.antenna !== "ADVNULLANTENNA";
    var linked = relie(b);
    var hubOk = linked && (((st.hubs || []).filter(function (h) { return h.pipeline === b.id; })[0]) || {}).state === "ok";
    var applied = !!(a && b && b.station && b.station.antenna_group && (a.station || {}).antenna_group === b.station.antenna_group && (b.outputs || []).some(function (o) { return o.kind === "rinex"; }));
    var chk = linked && ssrChk && ssrChk.id === b.id ? ssrChk : null;
    var gin = ginanEtat(t, st, b, hubOk);
    var was = !!(set.ssr_state && set.ssr_state.in_service);
    var nom = function (q) { return t.rxnom[rxKind(q)]; };
    var pre = [
      [!!(a && b) && !badB, t.pCompat, badB ? t.badB(badB.id) : a && b ? t.roles(b.id, nom(b), a.id, nom(a)) : t.aucunCompat],
      [antenna, t.pAnt, antenna ? t.antOk(b.station.antenna, b.id) : t.antManque(b ? b.id : "")],
      [linked, t.pHub, linked ? t.lienOk : t.lienManque]
    ];
    var cap = st.capacity || null, bloque = cap && cap.ssr_allowed === false ? t.ssrBloque(cap.machine && cap.machine.mem_total_mb) : null;
    var e;
    if (!pre[0][0]) { e = { key: "impossible", phrase: pre[0][2], todo: badB ? t.todoBadB : t.todoBrancher, btn: badB && a && b ? { ssr: "modele", txt: t.bChanger } : null }; }
    else if (!antenna) { e = { key: "incomplet", phrase: pre[1][2], btn: { lien: pageRx(set, b.id), txt: t.bAntenne } }; }
    else if (!linked) { e = { key: "incomplet", phrase: pre[2][2], btn: { lien: "reglages-appairage.html", txt: t.bRelier } }; }
    else if (!applied) { e = { key: "pret", phrase: t.pret(b.id, a.id), btn: { ssr: "modele", txt: t.bActiver, bloque: bloque } }; }
    else if (!hubOk) { e = { key: "interrompu", phrase: t.plusRien(b.id), todo: t.todoLiaison, btn: { lien: "etat-liaisons.html", txt: t.bVoirLiaison } }; }
    else if (chk && !chk.ok) { e = { key: was ? "interrompu" : "incomplet", phrase: t.incomplet(b.id), todo: (chk.findings || []).join(" ; "), btn: { lien: pageRx(set, b.id), txt: t.bAntenneDe(b.id) } }; }
    else if (!gin[0]) { e = { key: was ? "interrompu" : "incomplet", phrase: gin[1], todo: gin[2], btn: gin[3] ? { lien: pageRx(set, b.id), txt: t.bAntenne } : null }; }
    else if (!chk) { e = { key: "pret", phrase: t.verif, btn: null }; }
    else { e = { key: "service", phrase: t.service(b.id, a.id), btn: null }; }
    var done = [
      [applied, t.dGroupe, applied ? t.dGroupeOk(a ? a.id : "A", b ? b.id : "B") : t.dGroupeNon],
      [!!(hubOk && chk && chk.ok), t.dFlux, !linked ? t.dApres : !hubOk ? t.dHubMuet : !chk ? t.dVerif : chk.ok ? t.dComplet : (chk.findings || []).join(" ; ")],
      [gin[0], t.dGinan, gin[0] ? t.dGinanOk : gin[1]]
    ];
    return { a: a, b: b, e: e, pre: pre, done: done, was: was };
  }
  function ssrNiveau(key) { return { service: "good", pret: "info", interrompu: "crit", impossible: "crit" }[key] || "warn"; }
  function ssrPanneau(t, d, o) {
    if (!presents(d.page.set).length) { return ""; }
    var S = ssrEtat(t, d), e = S.e;
    var kind = { service: "ok", pret: "mut", incomplet: "warn", interrompu: "err", impossible: "err" }[e.key];
    var ligne = function (x) {
      return '<li style="display:flex;gap:10px;padding:6px 0;list-style:none"><span aria-hidden="true" style="flex:none;color:' + (x[0] ? "var(--okt)" : "var(--mut)") + '">' + (x[0] ? "✓" : "○") +
        '</span><div><b style="font-size:13.5px">' + esc(x[1]) + '</b><div style="font-size:13px;color:var(--ink2)">' + esc(x[2]) + "</div></div></li>";
    };
    var bouton = "";
    if (e.btn && e.btn.lien) { bouton = '<a href="' + esc(o.adresse(e.btn.lien)) + '" data-ssr-lien style="display:inline-flex;align-items:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;font:600 14px \'IBM Plex Sans\',sans-serif;color:var(--ink);border:1px solid var(--line)">' + esc(e.btn.txt) + "</a>"; }
    else if (e.btn && e.btn.ssr) { bouton = e.btn.bloque ? VR.btn(e.btn.txt, "check", "off", ' title="' + esc(e.btn.bloque) + '"') : VR.btn(e.btn.txt, "check", "pri", ' data-ssr="' + e.btn.ssr + '"'); }
    var h = VR.panelHead("cast", t.ssr) + '<div style="margin:-8px 0 10px">' + VR.chipc(kind, t.ssrEtats[e.key]) + "</div>" +
      VR.p(e.phrase, "margin:0 0 10px;font-size:14px;color:var(--ink2);line-height:1.55") +
      (e.todo ? '<p style="margin:0 0 10px;font-size:14px;line-height:1.55;color:' + (e.key === "interrompu" || e.key === "impossible" ? "var(--errt)" : "var(--warnt)") + '"><b>' + esc(t.ssrQueFaire) + "</b>" + esc(e.todo) +
        (S.was ? ' · <a href="' + esc(o.adresse("diagnostics-journaux.html")) + '">' + esc(t.ssrVoirDiag) + "</a>" : "") + "</p>" : "") +
      (bouton ? '<div style="display:flex;gap:10px;flex-wrap:wrap;margin:4px 0 12px">' + bouton + "</div>" : "") +
      '<details><summary style="cursor:pointer;min-height:32px;font-size:14px">' + esc(t.ssrDetail) + "</summary>" + VR.p(t.ssrDetailTxt, "margin:8px 0;font-size:13px;color:var(--mut);line-height:1.5") +
      '<p style="margin:8px 0 0;font-size:13.5px"><b>' + esc(t.ssrFournis) + '</b></p><ul style="margin:0;padding:0">' + S.pre.map(ligne).join("") + "</ul>" +
      '<p style="margin:8px 0 0;font-size:13.5px"><b>' + esc(t.ssrFait) + '</b></p><ul style="margin:0;padding:0">' + S.done.map(ligne).join("") + "</ul></details>";
    return VR.card("c12", h, ' data-ssr-panneau="' + e.key + '"');
  }

  // Aucun récepteur coché d'office : la Station ne sait pas lesquels partagent une antenne.
  function choixCroise(t, d, e) {
    return '<div data-form="croise-choix" style="padding:4px 0 14px">' + VR.p(t.crQui + " " + t.crAide, "margin:0 0 6px;font-size:14px;color:var(--ink2);line-height:1.5") +
      e.rx.map(function (q) {
        var g = (q.station || {}).antenna_group, x = [VR.libelle(d, q.id)];
        if (g) { x.push(t.crGroupe(g)); }
        if (VR.parNtrip(q)) { x.push(t.crNtrip); }
        if (q.enabled === false) { x.push(t.crSuspendu); }
        return '<label style="display:flex;align-items:center;gap:10px;min-height:44px;font-size:14px"><input type="checkbox" data-rx="' + esc(q.id) + '"' +
          (croiseChoix.indexOf(q.id) >= 0 ? " checked" : "") + "> " + esc(x.join(" · ")) + "</label>";
      }).join("") + VR.zoneMessage() +
      '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:8px">' + VR.btn(t.chAnnuler, "", "sec", ' data-ra="croise-annuler"') + VR.btn(t.chActiver, "check", "pri", ' data-ra="croise-activer"') + "</div></div>";
  }
  // Groupe des récepteurs choisis : le leur s'ils en ont un, sinon « antenne » ; jamais celui d'un autre.
  function groupeLibre(set, choisis) {
    var siens = [], pris = [], n = 1, nom = "antenne";
    (set.pipelines || []).forEach(function (q) {
      var g = (q.station || {}).antenna_group;
      if (g) { (choisis.indexOf(q.id) >= 0 ? siens : pris).push(g); }
    });
    var garde = siens.filter(function (g) { return pris.indexOf(g) < 0; })[0];
    if (garde) { return garde; }
    while (pris.indexOf(nom) >= 0) { n += 1; nom = "antenne-" + n; }
    return nom;
  }

  // Seul « Activer » envoie secours_set et complete_set après choix des deux récepteurs.
  function choixChaines(t, d, e) {
    var opts = [["", t.choisir]].concat(e.rx.map(function (q) { return [q.id, VR.libelle(d, q.id)]; }));
    var coche = function (k, txt, on) { return '<label style="display:flex;align-items:center;gap:10px;min-height:44px;font-size:14px"><input type="checkbox" data-f="' + k + '"' + (on ? " checked" : "") + "> " + esc(txt) + "</label>"; };
    var c = chainesChoix;
    return '<div data-form="chaines-choix" style="padding:4px 0 14px"><div class="fg fg2">' + VR.fd({ label: t.chA, ctl: "select", value: c.a, options: opts, attrs: ' data-f="a"' }) +
      VR.fd({ label: t.chB, ctl: "select", value: c.b, options: opts, attrs: ' data-f="b"' }) + "</div>" + coche("relais", t.chRelais, c.relais) + coche("complete", t.chCompl, c.complete) + VR.zoneMessage() +
      '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:8px">' + VR.btn(t.chAnnuler, "", "sec", ' data-ra="chaines-annuler"') + VR.btn(t.chActiver, "check", "pri", ' data-ra="chaines-activer"') + "</div></div>";
  }

  function contenu(lg, d, o) {
    var t = T[lg], e = etat(d), tech = (d.page.rg && d.page.rg.technique) || {};
    if (cible === "#secours") { chainesOuvert = !e.liens.length && e.rx.length >= 2; if (chainesOuvert) { croiseOuvert = false; } }
    if (e.groupe || e.rx.length < 2) { croiseOuvert = false; }
    var html = VR.ph(t.h1, t.sous, "") + '<div class="g">' +
      VR.card("c7", VR.panelHead("sliders", t.fonctions) +
        VR.swRow(t.croise, t.croiseTxt(e.groupe, e.membres.length), VR.sw(!!e.groupe, t.croise + " : " + (e.groupe ? t.actif : t.coupe), ' data-ra="croise"', e.rx.length < 2)) +
        (croiseOuvert ? choixCroise(t, d, e) : "") +
        VR.swRow(t.secoursE, t.secoursTxt(e.vSec), VR.sw(!!e.vSec, t.secoursE + " : " + (e.vSec ? t.actif : t.coupe), ' data-ra="secours"', !e.rx.length)) +
        VR.swRow(t.chaines, t.chainesTxt(e.liens.map(function (l) { return l[0] === "c" ? t.complete(VR.libelle(d, l[1]), VR.libelle(d, l[2])) : t.relaye(VR.libelle(d, l[1]), VR.libelle(d, l[2])); })),
          VR.sw(e.liens.length > 0, t.chaines + " : " + (e.liens.length ? t.actif : t.coupe), ' data-ra="chaines"', !e.liens.length && e.rx.length < 2)) +
        (chainesOuvert && !e.liens.length ? choixChaines(t, d, e) : "")) +
      VR.card("c5", VR.panelHead("chip", t.technique) + '<div class="fg">' +
        VR.fd({ label: t.journal, ctl: "select", ro: true, value: tech.log_level || "", options: [[tech.log_level || "", tech.log_level ? (tech.log_source === "RUST_LOG" ? tech.log_level : t.defaut(tech.log_level)) : t.inconnu]] }) +
        VR.fd({ label: t.fuseau, ctl: "select", ro: true, value: tech.timezone || "", options: [[tech.timezone || "", tech.timezone || t.inconnu]] }) +
        VR.fd({ label: t.ntp, ro: true, value: tech.ntp_servers && tech.ntp_servers.length ? tech.ntp_servers.join(", ") : t.inconnu }) + "</div>") +
      VR.card("c6", VR.panelHead("down", t.fichier) + VR.p(t.fichierTxt, "margin:0 0 14px;font-size:14px;color:var(--ink2);line-height:1.55") +
        '<div style="display:flex;gap:10px;flex-wrap:wrap">' + VR.btn(t.exporter, "down", "sec", ' data-ra="exporter"') +
        VR.btn(aImporter ? t.confirmerImport(aImporter.nom) : t.importer, "arrow", "sec", ' data-ra="importer"') + "</div>") +
      VR.card("c6", VR.panelHead("stop", t.zero) + VR.p(t.zeroTxt, "margin:0 0 14px;font-size:14px;color:var(--ink2);line-height:1.55") +
        VR.btn(zeroArme ? t.zeroConfirmer : t.zeroB, "stop", "danger", ' data-ra="zero"')) +
      "</div>";
    return VR.inks(html) + "\n<!-- vigie:ajouts -->\n" + ajouts(t, lg, d, e, tech, o);
  }

  function ajouts(t, lg, d, e, tech, o) {
    var set = d.page.set, f = function (key, label, value, extra) { return VR.fd({ label: label, value: value || "", attrs: ' data-f="' + key + '"' + (extra || "") }); };
    var h = '<div class="g">' + VR.card("c12", VR.panelHead("sliders", t.plus) + (croiseOuvert || (chainesOuvert && !e.liens.length) ? "" : VR.zoneMessage()) + VR.p(t.techNote(tech), "margin:8px 0 0;font-size:13px;color:var(--mut);line-height:1.5") +
      '<input type="file" accept="application/json,.json" data-fichier hidden>') + ssrPanneau(t, d, o);
    h += VR.formulaire({ titre: t.voisine, icone: "hub", note: t.vNote, attrs: ' data-form="voisine"', champs:
      f("id", t.vId, "", ' maxlength="32"') + f("host", t.vHote, "") + f("port", t.vPort, "2101", ' inputmode="numeric"') + f("mountpoint", t.vMp, "") + f("user", t.vUser, "") +
      VR.fd({ label: t.vMdp, type: "password", value: "", attrs: ' data-f="password" autocomplete="new-password"' }) +
      VR.fd({ label: t.vTls, ctl: "select", value: "", options: [["", t.non], ["1", t.oui]], attrs: ' data-f="tls"' }), boutons: VR.btn(t.vAjouter, "plus", "sec", ' data-ra="voisine"') });
    if (e.rx.length >= 2) {
      var opts = e.rx.map(function (q) { return [q.id, VR.libelle(d, q.id)]; });
      h += VR.formulaire({ titre: t.modele, icone: "antenna", note: t.modeleNote, attrs: ' data-form="modele"', champs:
        VR.fd({ label: t.modeleL, ctl: "select", value: modelePre ? modelePre.model : "temps_reel", options: [["temps_reel", t.mTr], ["ssr", t.mSsr]], attrs: ' data-f="model"' }) +
        VR.fd({ label: t.ra, ctl: "select", value: modelePre ? modelePre.a : opts[0][0], options: opts, attrs: ' data-f="a"' }) + VR.fd({ label: t.rb, ctl: "select", value: modelePre ? modelePre.b : opts[1][0], options: opts, attrs: ' data-f="b"' }),
        boutons: VR.btn(t.modeleEnr, "check", "sec", ' data-ra="modele"') });
    }
    h += VR.formulaire({ titre: t.exp, icone: "cast", note: t.expNote, attrs: ' data-form="exp"', champs:
      VR.fd({ label: t.expSrc, ctl: "select", value: e.rx.length ? e.rx[0].id : "", options: e.rx.map(function (q) { return [q.id, VR.libelle(d, q.id)]; }), attrs: ' data-f="source"' }) +
      f("id", t.expId, "", ' maxlength="32"'), boutons: VR.btn(t.expEnr, "plus", "sec", ' data-ra="exp"' + (e.rx.length ? "" : " disabled")) });
    var j = set.journal || [];
    h += VR.card("c12", VR.panelHead("clock", t.journalT, String(j.length)) + (j.length ? j.slice(0, 30).map(function (x, i) {
      return '<div style="display:flex;gap:12px;align-items:baseline;padding:10px 0;border-top:' + (i ? "1px solid var(--line)" : "0") + '"><span style="font-family:' + VR.MONO + ';font-size:12px;color:var(--mut);flex:0 0 150px">' +
        esc(new Date(x.at_utc).toLocaleString(lg === "fr" ? "fr-FR" : "en-GB")) + '</span><span style="font-size:13.500px;line-height:1.5;color:var(--ink2)">' + esc(x.what) + "</span></div>";
    }).join("") : VR.p(t.journalVide, "margin:0;font-size:14px;color:var(--mut)")));
    return h + "</div>";
  }

  function telecharger(lg, o) {
    return fetch("/api/vigie/settings/export", { credentials: "same-origin", cache: "no-store" }).then(function (r) {
      if (!r.ok) { return r.json().catch(function () { return {}; }).then(function (j) { var e = new Error(j.error || "HTTP " + r.status); e.statut = r.status; e.code = j.code; throw e; }); }
      return r.blob();
    }).then(function (b) {
      var u = URL.createObjectURL(b), a = document.createElement("a");
      a.href = u; a.download = "reglages-station.json"; document.body.appendChild(a); a.click(); a.remove();
      setTimeout(function () { URL.revokeObjectURL(u); }, 10000);
      VR.annoncer(o, T[lg].exportOk, "ok");
    }, function (e) { VR.annoncer(o, VR.erreurTexte(lg, e), "err"); });
  }

  // Une seule ouverture par arrivée. Une liaison déjà active reste intacte.
  var cible = location.hash, redessiner;
  window.addEventListener("hashchange", function () {
    cible = location.hash;
    if (redessiner && (cible === "#ssr" || cible === "#secours")) { redessiner(); }
  });
  function brancher(main, d, o) {
    redessiner = o.rendre;
    var viser;
    if (cible === "#ssr") {
      var detail = main.querySelector("[data-ssr-panneau] details");
      if (detail) { detail.open = true; viser = detail.querySelector("summary"); }
    } else if (cible === "#secours") {
      viser = main.querySelector('[data-form="chaines-choix"] select') || main.querySelector('[data-ra="chaines"]');
    }
    cible = "";
    if (viser) { viser.focus({ preventScroll: true }); viser.scrollIntoView({ block: "center" }); }
    var lg = o.langue(), t = T[lg], e = etat(d);
    var on = function (act, fn) { main.querySelectorAll('[data-ra="' + act + '"]').forEach(function (b) { b.addEventListener("click", function () { fn(b); }); }); };
    var sw = function (act, fn) { main.querySelectorAll('[role="switch"][data-ra="' + act + '"]').forEach(function (s) { VR.brancherSwitch(s, fn); }); };
    var mettre = function (c) { VR.appliquer(o, lg, c).catch(function () { /* affiché */ }); };
    sw("croise", function () {
      if (e.groupe) { mettre([{ op: "antenna_group_set", pipelines: e.membres, group: null }]); return; }
      croiseOuvert = !croiseOuvert; chainesOuvert = false; o.rendre();
      var c = document.querySelector('[data-lang]:not([hidden]) [data-form="croise-choix"] input'); if (c) { c.focus(); }
    });
    on("croise-annuler", function () { croiseOuvert = false; croiseChoix = []; o.rendre(); });
    on("croise-activer", function (b) {
      croiseChoix = Array.prototype.map.call(b.closest("[data-form]").querySelectorAll("input:checked"), function (x) { return x.getAttribute("data-rx"); });
      var ids = croiseChoix;
      if (ids.length < 2) { VR.annoncer(o, t.crManque, "err"); return; }
      var g = groupeLibre(d.page.set, ids);
      var perdus = e.rx.filter(function (q) { var x = (q.station || {}).antenna_group; return ids.indexOf(q.id) >= 0 && x && x !== g; });
      var envoyer = function () {
        VR.appliquer(o, lg, [{ op: "antenna_group_set", pipelines: ids, group: g }], function () { croiseOuvert = false; croiseChoix = []; }).catch(function () { /* affiché */ });
      };
      if (!perdus.length) { envoyer(); return; }
      Vigie.confirmer(main, t.crQ, t.crTexte(g, perdus.map(function (q) { return VR.libelle(d, q.id) + " (" + t.crGroupe(q.station.antenna_group) + ")"; }).join(", ")), t.crOui, envoyer);
    });
    sw("secours", function () {
      if (e.vSec) {
        mettre(e.rx.filter(function (q) { return (q.secours || []).indexOf(e.vSec) >= 0; }).map(function (q) { return { op: "secours_set", pipeline: q.id, from: q.secours.filter(function (x) { return e.voisines.indexOf(x) < 0; }) }; }));
      } else if (e.voisines.length) {
        mettre(e.rx.map(function (q) { return { op: "secours_set", pipeline: q.id, from: (q.secours || []).concat([e.voisines[0]]) }; }));
      } else {
        VR.annoncer(o, t.secoursTxt(null), "err");
        var f = document.querySelector('[data-lang]:not([hidden]) [data-form="voisine"]'); if (f) { f.scrollIntoView({ block: "start" }); }
      }
    });
    sw("chaines", function () {
      if (e.liens.length) {
        var liens = e.liens.map(function (l) {
          return l[0] === "c" ? t.complete(l[1], l[2]) : t.relaye(l[1], l[2]);
        });
        Vigie.confirmer(main, t.couperQ, t.couperTexte + " " + liens.join(" · "), t.couperOui, function () {
          mettre(e.rx.filter(function (q) { return (q.secours || []).length || (q.complete || []).length; }).map(function (q) {
            return [{ op: "secours_set", pipeline: q.id, from: (q.secours || []).filter(function (x) { return e.voisines.indexOf(x) >= 0; }) }, { op: "complete_set", pipeline: q.id, from: [] }];
          }).reduce(function (x, y) { return x.concat(y); }, []));
        });
      } else {
        // Montrer ou masquer le formulaire sans annoncer une activation prématurée.
        chainesOuvert = !chainesOuvert; croiseOuvert = false; o.rendre();
        var c = document.querySelector('[data-lang]:not([hidden]) [data-form="chaines-choix"] select'); if (c) { c.focus(); }
      }
    });
    on("chaines-annuler", function () { chainesOuvert = false; chainesChoix = { a: "", b: "", relais: true, complete: false }; o.rendre(); });
    on("chaines-activer", function (b) {
      var f = VR.lire(b.closest("[data-form]")), A = f.a, B = f.b;
      chainesChoix = { a: A, b: B, relais: !!f.relais, complete: !!f.complete };
      if (!A || !B || A === B) { VR.annoncer(o, t.chManque, "err"); return; }
      if (!f.relais && !f.complete) { VR.annoncer(o, t.chRien, "err"); return; }
      var q = e.rx.filter(function (x) { return x.id === A; })[0] || {}, qb = e.rx.filter(function (x) { return x.id === B; })[0] || {}, c = [];
      var ga = (q.station || {}).antenna_group, gb = (qb.station || {}).antenna_group;
      // Même règle que la Station (st_config_valid.c), dite ici avec sa raison : la Station ne la donne pas.
      if (f.complete && !(ga && ga === gb)) { VR.annoncer(o, t.chGroupe(VR.libelle(d, A), VR.libelle(d, B)), "err"); return; }
      if (f.relais) { c.push({ op: "secours_set", pipeline: A, from: VR.ordreSecours(d.page.set, A, (q.secours || []).filter(function (x) { return x !== B; }).concat([B])) }); }
      if (f.complete) { c.push({ op: "complete_set", pipeline: A, from: (q.complete || []).filter(function (x) { return x !== B; }).concat([B]) }); }
      VR.appliquer(o, lg, c, function () { chainesOuvert = false; chainesChoix = { a: "", b: "", relais: true, complete: false }; }).catch(function () { /* affiché */ });
    });
    // Panneau SSR : « Activer » / « Changer les récepteurs » préremplissent le modèle du site (rien n'est envoyé).
    main.querySelectorAll("[data-ssr]").forEach(function (b) {
      b.addEventListener("click", function () {
        var S = ssrEtat(t, d);
        if (!S.a || !S.b) { o.rafraichir(); return; }
        modelePre = { model: "ssr", a: S.a.id, b: S.b.id };
        VR.annoncer(o, t.ssrPrerempli, "");
        var f = document.querySelector('[data-lang]:not([hidden]) [data-form="modele"]');
        if (f) { f.scrollIntoView({ block: "start" }); var s0 = f.querySelector("select"); if (s0) { s0.focus(); } }
      });
    });
    // Changement d'état du mode SSR inscrit au journal de la station (seulement s'il a déjà servi).
    var S0 = ssrEtat(t, d), niv = ssrNiveau(S0.e.key);
    if ((S0.was || S0.e.key === "service") && ssrNote !== niv && presents(d.page.set).length) {
      ssrNote = niv;
      o.api("/api/settings/ssr-state", { methode: "POST", corps: { in_service: niv === "good", level: niv, title: t.ssrEtats[S0.e.key], reason: S0.e.phrase || "", cause: S0.e.phrase || "", todo: S0.e.todo || "" } }).catch(function () { /* journal seulement */ });
    }
    on("exporter", function () { telecharger(lg, o); });
    var fichier = main.querySelector("[data-fichier]");
    on("importer", function () {
      if (aImporter) {
        var c = aImporter; aImporter = null;
        VR.ecrire(o, lg, "/api/vigie/settings/import", c.corps).then(function () { VR.annoncer(o, t.importOk, "ok"); setTimeout(function () { o.rafraichir(); }, 2500); }, function () { /* affiché */ });
        return;
      }
      if (fichier) { fichier.click(); }
    });
    if (fichier) {
      fichier.addEventListener("change", function () {
        var fl = fichier.files && fichier.files[0];
        if (!fl) { return; }
        fl.text().then(function (s) {
          var j = null;
          try { j = JSON.parse(s); } catch (x) { j = null; }
          if (!j || typeof j !== "object" || Array.isArray(j)) { VR.annoncer(o, t.illisible, "err"); return; }
          aImporter = { nom: fl.name, corps: j };
          VR.annoncer(o, t.lu(fl.name), "");
        });
      });
    }
    on("zero", function (b) {
      // Premier clic : la page est redessinée avec le bouton « Confirmer » (l'état est gardé ici).
      if (!zeroArme) { zeroArme = true; VR.annoncer(o, t.zeroAvant, "err"); return; }
      zeroArme = false;
      VR.ecrire(o, lg, "/api/vigie/reset", { confirm: true }).then(function () { VR.annoncer(o, t.zeroOk, "ok"); setTimeout(function () { o.rafraichir(); }, 2500); }, function () { /* affiché */ });
    });
    on("voisine", function (b) {
      var f = VR.lire(b.closest("section"));
      mettre([{ op: "neighbor_add", id: (f.id || "").trim(), host: (f.host || "").trim(), port: Number(VR.lireNombre(f.port)) || 2101, mountpoint: (f.mountpoint || "").trim(), user: VR.txt(f.user), password: VR.txt(f.password), tls: f.tls === "1" }]);
    });
    on("modele", function (b) { var f = VR.lire(b.closest("section")); modelePre = null; mettre([{ op: "model", model: f.model, a: f.a, b: f.b }]); });
    on("exp", function (b) { var f = VR.lire(b.closest("section")); mettre([{ op: "experimental_add", id: (f.id || "").trim(), source: f.source }]); });
  }

  Vigie.page({
    onglet: "reglages.html", sous: "reglages-avance.html", titre: { fr: "Réglages", en: "Settings" }, intervalle: 0,
    charger: function (api) {
      var lire = function (c) { return api(c).catch(function (x) { if (x instanceof Vigie.Muet) { throw x; } return null; }); };
      return Promise.all([api("/api/settings"), lire("/api/vigie/reglages")]).then(function (r) {
        var pg = { set: r[0], rg: r[1] }, b = ssrRoles(presents(r[0])).b;
        // Vérification du flux de B par le hub (lecture seule), au chargement puis toutes les 5 min.
        if (!relie(b) || (ssrChk && ssrChk.id === b.id && Date.now() - ssrChk.at < 300000)) { return pg; }
        return api("/api/settings/ssr-check?pipeline=" + encodeURIComponent(b.id)).then(function (j) {
          ssrChk = { id: b.id, at: Date.now(), ok: !!(j && j.ok), findings: (j && j.findings) || [] };
        }, function (x) {
          if (x instanceof Vigie.Muet) { throw x; }
          ssrChk = { id: b.id, at: Date.now(), ok: false, findings: [(x && x.message) || T.fr.chkIndispo] };
        }).then(function () { return pg; });
      });
    },
    contenu: contenu, brancher: brancher
  });
})();

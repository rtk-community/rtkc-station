// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : carte « Calculer la position de la base » (Réglages › Position, #calcul).
// Données : GET /api/position/calcul (étape, résultat, contrôle PRIDE, chaînes) ; écritures :
// .../lancer, .../arreter, .../pride, .../pride/installer, .../appliquer, .../remettre. La page n'envoie jamais de
// coordonnées ; le bouton « Appliquer » n'existe que si la Station le permet (niveau 2).
// Un résultat présent passe en premier ; le formulaire ne revient qu'avec « Calculer à nouveau ».
// La carte se relit seule pendant un calcul, sans redessiner le reste de la page (les saisies en cours restent).
/* global Vigie, VR */
var VigieCalcul = (function () {
  "use strict";
  var esc = VR.esc;
  var etat = null, minuterie = null, envoi = false, message = null, coche = false;
  var savoir = false;
  var formulaire = false, detail = false, immobile = false, verifie = false, aConfirmer = false;

  var T = {
    fr: {
      titre: "Calculer la position de la base",
      explication: "La Station peut calculer sa position avec 24 h de mesures (12 h au moins). Vos mesures ne quittent pas la Station.",
      telecharge: "Elle télécharge environ 40 Mo la première fois, puis environ 6 Mo pour l'affinage : données de l'université de Berne et de l'IGS. Ces serveurs voient votre adresse internet et le jour demandé.",
      antenne: function (n, h) { return "Antenne posée : " + n + ", hauteur " + h + "\u00a0m."; },
      mauvaise: "Vérifiez bien le modèle : la Station ne peut pas voir si ce n'est pas le bon.",
      affiner: "Affiner le résultat quand les données définitives sont publiées (une à deux semaines).",
      calculer: "Calculer", arreter: "Arrêter", reessayer: "Calculer à nouveau",
      enPlace: function (j) { return "Cette antenne était-elle déjà en place le " + j + ", à cette hauteur ?"; },
      refus: {
        chaine_externe: "Ce récepteur reçoit les mesures d'une autre base : sa position ne se calcule pas ici.",
        antenne_absente: "Aucune antenne étalonnée n'est déclarée. Choisissez votre antenne plus haut : sans elle, la hauteur serait fausse de plusieurs centimètres.",
        enregistrement_absent: "Il faut un enregistrement quotidien des mesures. Ajoutez-le dans la carte « Enregistrement », puis revenez ici."
      },
      indispo: {
        unite_ancienne: "Relancez l'installateur une fois pour permettre ce calcul.",
        disque: "Le dossier du calcul n'est pas utilisable."
      },
      attente_fichier: function (j) { return "Enregistrement de la journée du " + j + ". Résultat au plus tôt le lendemain dans la soirée. Ne changez ni l'antenne ni sa hauteur."; },
      attente_produits: function (q) { return "Mesures prêtes. Les données précises ne sont pas encore publiées. Prochain essai : " + q + "."; },
      telechargement: function (n, t) { return t ? "Téléchargement des données précises : " + n + " sur " + t + "." : "Téléchargement des données précises."; },
      calcul: "Calcul en cours. Votre base continue d'émettre.",
      controle: "Notre calcul est fini. PRIDE PPP-AR le vérifie. Votre base continue d'émettre.",
      echec: function (r) { return "Calcul non terminé : " + r + " Vos mesures sont gardées."; },
      refuse: function (r) { return "Position non retenue : " + r + "."; },
      refusSeul: "Position non retenue.",
      confirmer: function (r) { return "À vérifier avant de s'y fier : " + r + "."; },
      pret: function (j) { return "Position calculée avec la journée du " + j + "."; },
      provisoire: "Résultat provisoire.", final: "Résultat affiné (données définitives).",
      essai: "Calcul à l'essai. Résultat à lire seulement. Comparez avec un point connu.",
      position: "Position calculée", latlon: "Latitude, longitude", hauteur: "Hauteur ellipsoïdale (bas de l'antenne)",
      repere: "Repère", satellites: "Satellites utilisés",
      pride: "Contrôle par PRIDE PPP-AR",
      prideDit: "Un second logiciel, venu de l'université de Wuhan, refait le calcul sur les mêmes mesures. Il n'est pas livré avec la Station.",
      prideAllume: "Vérifier par PRIDE",
      pridePret: "Prêt", prideAbsent: "Pas installé", prideEteint: "Éteint", prideEnCours: "Installation en cours",
      prideInstaller: "Installer PRIDE",
      prideBesoin: "Il faut un système 64 bits et 500 Mo de mémoire et de place libres. L'installation peut durer longtemps.",
      prideInstallation: "Installation de PRIDE en cours. Vous pouvez quitter la page.",
      prideRate: "L'installation de PRIDE n'a pas réussi. La Station marche comme avant.",
      prideAttente: "PRIDE attend une connexion à internet pour s'installer. Nouvel essai tout seul.",
      prideSans: "Le calcul reste possible, sans second avis.",
      prideAncien: "Relancez l'installateur de la Station une fois pour pouvoir installer PRIDE d'ici.",
      accord2: "Vérifiée par PRIDE", accord3: "PRIDE d'accord", accord3Texte: "PRIDE trouve la même position. Ce contrôle est encore à l'essai.",
      ecartTitre: "PRIDE pas d'accord",
      ecart: function (p, h) { return "PRIDE ne trouve pas la même position. Écart : " + p + "\u00a0cm à plat, " + h + "\u00a0cm en hauteur. Cette position n'est ni appliquée ni envoyée. Vérifiez l'antenne, sa hauteur, et refaites une journée."; },
      voirDetail: "Voir le détail",
      immobile: function (j) { return "L'antenne n'a pas bougé depuis le " + j + "."; },
      petit: "La Station ne peut pas voir un petit déplacement.",
      jaiVerifie: "J'ai vérifié l'antenne, sa hauteur et l'endroit.",
      prideLimite: "PRIDE ne voit pas une erreur de modèle ou de hauteur d'antenne : vérifiez-les avant d'appliquer.",
      voisines: function (p, h, n) { return "Comparaison avec les bases voisines, à titre d'information : " + p + "\u00a0cm d'écart à plat et " + h + "\u00a0cm en hauteur (" + n + (n > 1 ? " bases voisines" : " base voisine") + "). Ce contrôle est encore à l'essai."; },
      veille: "Surveillance de la position",
      veilleDit: "Chaque jour, la Station recalcule la position avec les mesures de la veille.",
      veilleJamais: "Elle ne change jamais la position.",
      veilleHub: "Elle envoie au hub la position calculée, jamais vos mesures.",
      veilleSansHub: "Reliez la base à un hub pour surveiller aussi un déplacement brusque.",
      veilleVieuxHub: "Votre hub ne reçoit pas encore la position calculée.",
      veillePas: "Elle ne signale pas encore de mouvement : les seuils sont à l'essai. Quand ce sera le cas, un mouvement lent sera signalé après une à deux semaines. Un mouvement brusque est surveillé par le hub, si la base y est reliée.",
      veilleNet: "Elle télécharge chaque jour les données de l'université de Berne et de l'IGS. Ces serveurs voient votre adresse internet et le jour demandé. Pour arrêter : éteignez l'interrupteur.",
      savoir: "En savoir plus",
      veilleStable: "Aucun mouvement vu", veilleBouge: "Mouvement possible", veillePeu: "Pas encore assez de journées",
      veilleAttente: "En attente", veillePlaque: "Mouvement non jugé à cet endroit",
      veilleVerifier: "La base continue d'émettre, rien n'est changé. Vérifiez l'antenne et son support.",
      veilleRien: "Aucune journée calculée pour l'instant.",
      veilleAllumer: "Surveiller la position",
      veilleRapide: "Plus rapide", veilleRapideTexte: "Résultat après deux jours au lieu de deux semaines. Environ 29 Mo par jour (875 Mo par mois) au lieu de 6 Mo (180 Mo par mois).",
      veilleAllumee: "Allumée", veilleEteinte: "Éteinte",
      veilleAttend: function (n) { return n === 1 ? "1 journée de mesures mise de côté." : n + " journées de mesures mises de côté."; },
      veilleManque: {
        antenne_absente: "En attente : aucune antenne étalonnée n'est déclarée.",
        enregistrement_absent: "En attente : il faut un enregistrement quotidien des mesures.",
        enregistrement_arrete: "En attente : l'enregistrement quotidien des mesures est arrêté.",
        chaine_externe: "Ce récepteur reçoit les mesures d'une autre base : il n'est pas surveillé.",
        unite_ancienne: "En attente : relancez l'installateur une fois."
      },
      veilleDernier: function (j) { return "Dernière journée calculée : " + j + "."; },
      veilleEcart: function (p, h) { return "Écart à la position diffusée : " + p + "\u00a0cm à plat, " + h + "\u00a0cm en hauteur."; },
      veilleNon: "Journée écartée : notre calcul ne la retient pas.", veillePride: "Journée écartée : PRIDE ne trouve pas la même position.",
      applique: "La base diffusera cette position. Les corrections s'arrêtent quelques secondes pendant le redémarrage.",
      versHub: "Elle sera aussi envoyée à votre hub, qui la compare aux bases voisines. Vos mesures restent ici.",
      appliquer: "Appliquer cette position", appliquee: function (q) { return "Position appliquée le " + q + "."; },
      remettre: "Remettre l'ancienne position",
      nonVerif: "Non vérifiée par PRIDE",
      raisonsPride: {
        pride_absent: "PRIDE n'est pas installé.", pride_eteint: "le contrôle est éteint.", diffusion: "la diffusion des corrections est passée d'abord.",
        produits_absents: "une donnée précise manquait.", memoire_insuffisante: "pas assez de mémoire libre.", disque_insuffisant: "pas assez de place sur la carte.",
        trop_court: "l'enregistrement est trop court.", antenne_non_etalonnee: "votre antenne n'a pas d'étalonnage.", duree: "il a duré trop longtemps.",
        calcul_echoue: "il n'a pas rendu de position.", resultat_refuse: "sa position n'a pas passé nos contrôles.", pride_non_comparable: "les deux calculs ne sont pas comparables."
      },
      raisonAutre: "il n'a pas pu finir.",
      chargement: "Lecture…"
    },
    en: {
      titre: "Compute the base position",
      explication: "The Station can compute its position from 24 h of measurements (at least 12 h). Your measurements never leave the Station.",
      telecharge: "It downloads about 40 MB the first time, then about 6 MB to refine: data from the University of Bern and the IGS. These servers see your internet address and the requested day.",
      antenne: function (n, h) { return "Installed antenna: " + n + ", height " + h + "\u00a0m."; },
      mauvaise: "Check the model carefully: the Station cannot tell if it is the wrong one.",
      affiner: "Refine the result when final data is published (one to two weeks).",
      calculer: "Compute", arreter: "Stop", reessayer: "Compute again",
      enPlace: function (j) { return "Was this antenna already in place on " + j + ", at this height?"; },
      refus: {
        chaine_externe: "This receiver gets another base's measurements: its position is not computed here.",
        antenne_absente: "No calibrated antenna is declared. Choose your antenna above: without it, the height would be wrong by several centimetres.",
        enregistrement_absent: "A daily recording of the measurements is needed. Add it in the “Recording” card, then come back."
      },
      indispo: {
        unite_ancienne: "Run the installer once to allow this computation.",
        disque: "The computation folder cannot be used."
      },
      attente_fichier: function (j) { return "Recording the day of " + j + ". Result on the next evening at the earliest. Do not change the antenna or its height."; },
      attente_produits: function (q) { return "Measurements ready. Precise data is not published yet. Next try: " + q + "."; },
      telechargement: function (n, t) { return t ? "Downloading precise data: " + n + " of " + t + "." : "Downloading precise data."; },
      calcul: "Computing. Your base keeps transmitting.",
      controle: "Our computation is done. PRIDE PPP-AR is checking it. Your base keeps transmitting.",
      echec: function (r) { return "Computation not finished: " + r + " Your measurements are kept."; },
      refuse: function (r) { return "Position not accepted: " + r + "."; },
      refusSeul: "Position not accepted.",
      confirmer: function (r) { return "Check before relying on it: " + r + "."; },
      pret: function (j) { return "Position computed from the day of " + j + "."; },
      provisoire: "Provisional result.", final: "Refined result (final data).",
      essai: "Trial computation. Result for reading only. Compare with a known point.",
      position: "Computed position", latlon: "Latitude, longitude", hauteur: "Ellipsoidal height (bottom of the antenna)",
      repere: "Frame", satellites: "Satellites used",
      pride: "Check by PRIDE PPP-AR",
      prideDit: "A second program, from Wuhan University, redoes the computation on the same measurements. It is not shipped with the Station.",
      prideAllume: "Check with PRIDE",
      pridePret: "Ready", prideAbsent: "Not installed", prideEteint: "Off", prideEnCours: "Installing",
      prideInstaller: "Install PRIDE",
      prideBesoin: "It needs a 64-bit system and 500 MB of free memory and space. Installing can take a long time.",
      prideInstallation: "Installing PRIDE. You can leave this page.",
      prideRate: "Installing PRIDE did not succeed. The Station works as before.",
      prideAttente: "PRIDE is waiting for an internet connection to install. It will try again by itself.",
      prideSans: "The computation still works, without a second opinion.",
      prideAncien: "Run the Station installer once to be able to install PRIDE from here.",
      accord2: "Checked by PRIDE", accord3: "PRIDE agrees", accord3Texte: "PRIDE finds the same position. This check is still on trial.",
      ecartTitre: "PRIDE disagrees",
      ecart: function (p, h) { return "PRIDE does not find the same position. Difference: " + p + "\u00a0cm horizontally, " + h + "\u00a0cm in height. This position is neither applied nor sent. Check the antenna, its height, and record another day."; },
      voirDetail: "Show details",
      immobile: function (j) { return "The antenna has not moved since " + j + "."; },
      petit: "The Station cannot see a small movement.",
      jaiVerifie: "I have checked the antenna, its height and the location.",
      prideLimite: "PRIDE cannot detect a wrong antenna model or height: check them before applying.",
      voisines: function (p, h, n) { return "Comparison with neighbouring bases, for information: " + p + "\u00a0cm apart horizontally and " + h + "\u00a0cm in height (" + n + (n > 1 ? " neighbouring bases" : " neighbouring base") + "). This check is still on trial."; },
      veille: "Position monitoring",
      veilleDit: "Every day, the Station computes the position again from the previous day's measurements.",
      veilleJamais: "It never changes the position.",
      veilleHub: "It sends the hub the computed position, never your measurements.",
      veilleSansHub: "Link the base to a hub to watch for a sudden movement too.",
      veilleVieuxHub: "Your hub does not receive the computed position yet.",
      veillePas: "It does not report movement yet: the thresholds are still on trial. Once it does, a slow movement will be reported after one to two weeks. A sudden movement is watched by the hub, if the base is linked to one.",
      veilleNet: "It downloads data from the University of Bern and the IGS every day. These servers see your internet address and the requested day. To stop: turn the switch off.",
      savoir: "Learn more",
      veilleStable: "No movement seen", veilleBouge: "Possible movement", veillePeu: "Not enough days yet",
      veilleAttente: "Waiting", veillePlaque: "Movement not judged at this place",
      veilleVerifier: "The base keeps broadcasting, nothing is changed. Check the antenna and its mount.",
      veilleRien: "No day computed yet.",
      veilleAllumer: "Monitor the position",
      veilleRapide: "Faster", veilleRapideTexte: "Result after two days instead of two weeks. About 29 MB a day (875 MB a month) instead of 6 MB (180 MB a month).",
      veilleAllumee: "On", veilleEteinte: "Off",
      veilleAttend: function (n) { return n === 1 ? "1 day of measurements set aside." : n + " days of measurements set aside."; },
      veilleManque: {
        antenne_absente: "Waiting: no calibrated antenna is declared.",
        enregistrement_absent: "Waiting: a daily recording of the measurements is needed.",
        enregistrement_arrete: "Waiting: the daily recording of measurements is stopped.",
        chaine_externe: "This receiver gets another base's measurements: it is not monitored.",
        unite_ancienne: "Waiting: run the installer once again."
      },
      veilleDernier: function (j) { return "Last day computed: " + j + "."; },
      veilleEcart: function (p, h) { return "Difference from the broadcast position: " + p + "\u00a0cm horizontally, " + h + "\u00a0cm in height."; },
      veilleNon: "Day discarded: our computation does not retain it.", veillePride: "Day discarded: PRIDE does not find the same position.",
      applique: "The base will broadcast this position. Corrections stop for a few seconds during the restart.",
      versHub: "It will also be sent to your hub, which compares it with neighbouring bases. Your measurements stay here.",
      appliquer: "Apply this position", appliquee: function (q) { return "Position applied on " + q + "."; },
      remettre: "Restore the previous position",
      nonVerif: "Not checked by PRIDE",
      raisonsPride: {
        pride_absent: "PRIDE is not installed.", pride_eteint: "the check is turned off.", diffusion: "sending corrections came first.",
        produits_absents: "some precise data was missing.", memoire_insuffisante: "not enough free memory.", disque_insuffisant: "not enough space on the card.",
        trop_court: "the recording is too short.", antenne_non_etalonnee: "your antenna has no calibration.", duree: "it took too long.",
        calcul_echoue: "it returned no position.", resultat_refuse: "its position did not pass our checks.", pride_non_comparable: "the two computations cannot be compared."
      },
      raisonAutre: "it could not finish.",
      chargement: "Reading…"
    }
  };

  var EN_COURS = ["attente_fichier", "attente_produits", "telechargement", "calcul", "controle"];
  function loc(lg) { return lg === "fr" ? "fr-FR" : "en-GB"; }
  function jourTexte(lg, j) {
    return j ? new Date(j + "T12:00:00Z").toLocaleDateString(loc(lg), { timeZone: "UTC", day: "numeric", month: "long", year: "numeric" }) : "";
  }
  function quand(lg, ms) {
    return ms ? new Date(ms).toLocaleString(loc(lg), { day: "numeric", month: "long", hour: "2-digit", minute: "2-digit" }) : "—";
  }
  function degres(lg, v, pos, neg) { return VR.num(Math.abs(v), lg, 8) + "° " + (v < 0 ? neg : pos); }
  function texteBi(o, lg) { return o && o[lg] ? o[lg] : ""; }
  function sansPoint(s) { return String(s).replace(/[.\s]+$/, ""); }
  function minuscule(s) { return s ? s.charAt(0).toLowerCase() + s.slice(1) : s; }
  function case_(cle, coche_, texte) {
    return '<label style="display:flex;gap:10px;align-items:flex-start;margin:0 0 12px;font-size:14px;line-height:1.5"><input type="checkbox" data-calc="' +
      cle + '"' + (coche_ ? " checked" : "") + ' style="width:20px;height:20px;flex:none">' + esc(texte) + "</label>";
  }
  function p(texte, style) { return VR.p(texte, "margin:0 0 12px;font-size:14px;line-height:1.55;" + (style || "color:var(--ink2)")); }
  function bande(genre, titre, texte) {
    var col = { ok: "var(--ok)", warn: "var(--warn)", err: "var(--err)", mut: "var(--ink2)" }[genre];
    return '<div data-pride-avis style="border:1px solid ' + VR.a(col, 33) + ";background:" + VR.a(col, 8) + ';border-radius:10px;padding:12px 14px;margin:0 0 12px">' +
      VR.chipc(genre, titre) + (texte ? '<p style="margin:8px 0 0;font-size:14px;line-height:1.55;color:var(--ink)">' + esc(texte) + "</p>" : "") + "</div>";
  }
  function bouton(texte, genre, acte, inactif) {
    return VR.btn(texte, "", genre, ' data-calc="' + acte + '"' + (inactif || envoi ? ' aria-disabled="true"' : ""));
  }

  // Le résultat à montrer : l'affinage s'il est là.
  function choisi(d) {
    var final = !!d.resultat_final;
    return { final: final, r: final ? d.resultat_final : d.resultat, c: final ? d.controle_final : d.controle,
      raison: final ? d.raison_pride_final : d.raison_pride };
  }

  function coordonnees(lg, t, r) {
    var pos = r.etrf2000 || r.itrf2020;
    if (!pos || !pos.arp_llh) return "";
    return '<h3 style="margin:16px 0 4px;font-size:15px">' + esc(t.position) + "</h3>" +
      VR.kv(t.latlon, degres(lg, pos.arp_llh[0], "N", "S") + ", " + degres(lg, pos.arp_llh[1], "E", lg === "fr" ? "O" : "W")) +
      // La hauteur et son unité restent sur la même ligne.
      VR.kv(t.hauteur, VR.num(pos.arp_llh[2], lg, 3) + "\u00a0m").replace('text-align:right">', 'text-align:right;white-space:nowrap;flex:none">') +
      VR.kv(t.repere, r.repere || "ITRF2020") +
      (r.systems ? VR.kv(t.satellites, r.systems) : "");
  }

  function appliquee(d, x) { return !!d.applique && d.applique.id === d.id && d.applique.final === x.final; }

  function resultat(lg, t, d) {
    var x = choisi(d), r = x.r, c = x.c;
    if (!r) return "";
    var h = p(t.pret(jourTexte(lg, r.jour)) + " " + (x.final ? t.final : t.provisoire), "color:var(--ink);font-weight:600");
    var desaccord = c && c.etat === "ecart";
    if (c && c.etat === "accord") {
      // « Vérifiée » : notre verdict « ok » et l'accord, seulement là où la limite de PRIDE est dite à côté.
      var verifiee = d.niveau <= 2 && r.verdict === "ok" && !appliquee(d, x);
      h += bande("ok", verifiee ? t.accord2 : t.accord3, d.niveau <= 2 ? "" : t.accord3Texte);
      // « Avant d'appliquer » : seulement tant que cette position-ci ne l'est pas.
      if (!appliquee(d, x)) h += p(t.prideLimite, "color:var(--warnt);font-size:13px");
    } else if (desaccord) h += bande("err", t.ecartTitre, t.ecart(VR.num(c.plat_m * 100, lg, 1), VR.num(c.haut_m * 100, lg, 1)));
    else if (d.etape !== "controle") h += bande("mut", t.nonVerif, x.raison ? (lg === "fr" ? "Raison : " : "Reason: ") + (t.raisonsPride[x.raison] || t.raisonAutre) : "");
    if (r.verdict === "confirm" && texteBi(d.jugement, lg)) h += bande("warn", lg === "fr" ? "À vérifier" : "To check", t.confirmer(sansPoint(texteBi(d.jugement, lg))));
    // En désaccord, les coordonnées sont repliées : personne ne doit les recopier sans le vouloir.
    if (desaccord) {
      h += '<details data-calc="detail"' + (detail ? " open" : "") + ' style="margin:0 0 4px"><summary style="cursor:pointer;min-height:44px;display:flex;align-items:center;font-size:14px;color:var(--ink);text-decoration:underline;text-underline-offset:3px">' +
        esc(t.voirDetail) + "</summary>" + coordonnees(lg, t, r) + "</details>";
    } else h += coordonnees(lg, t, r);
    if (d.niveau > 2) h += p(t.essai, "color:var(--warnt);margin-top:12px");
    return h;
  }

  // Écarts mesurés par le hub, sans verdict (contrat 24, « measured »), pour la position envoyée. Toute autre
  // valeur, connue ou non, n'affiche rien ici.
  function voisines(lg, t, d) {
    var v = d.envoi && d.envoi.controle, a = d.envoi && d.envoi.applique;
    if (!v || v.check !== "measured" || !a || v.computation_id !== a.id || a.id !== d.applique.id) return "";
    if (typeof v.horizontal_m !== "number" || typeof v.up_m !== "number" || !(v.neighbours_used >= 1)) return "";
    return p(t.voisines(VR.num(v.horizontal_m * 100, lg, 1), VR.num(Math.abs(v.up_m) * 100, lg, 1), v.neighbours_used), "color:var(--ink2)");
  }

  // Appliquer : seulement si la Station le permet, et jamais en désaccord.
  function application(lg, t, d) {
    var x = choisi(d), h = "";
    if (d.niveau > 2 || !d.gere || d.etape !== "pret" || !x.r || (x.c && x.c.etat === "ecart")) return "";
    if (appliquee(d, x)) {
      return '<div style="margin-top:12px">' + p(t.appliquee(quand(lg, d.applique.date_ms)), "color:var(--okt)") + voisines(lg, t, d) +
        (d.applique.avant ? bouton(t.remettre, "sec", "remettre") : "") + "</div>";
    }
    var confirmer = x.r.verdict === "confirm" || aConfirmer;
    h += '<div style="border-top:1px solid var(--line);margin-top:14px;padding-top:14px">' + case_("immobile", immobile, t.immobile(jourTexte(lg, x.r.jour))) +
      p(t.petit, "color:var(--mut);font-size:13px") + (confirmer ? case_("verifie", verifie, t.jaiVerifie) : "") +
      p(t.applique + (d.hub ? " " + t.versHub : ""), "color:var(--ink2)") +
      bouton(t.appliquer, "pri", "appliquer", !immobile || (confirmer && !verifie)) + "</div>";
    return h;
  }

  function formulaireHtml(lg, t, d, q) {
    if (q.raison) return p(t.refus[q.raison] || q.raison, "color:var(--warnt)");
    return p(t.explication, "color:var(--ink)") + p(t.telecharge, "color:var(--mut);font-size:13px") +
      p(t.antenne(q.antenne + (q.radome ? " " + q.radome : ""), VR.num(q.hauteur_m, lg, 3)), "color:var(--ink);font-weight:600;margin-bottom:4px") +
      p(t.mauvaise, "color:var(--warnt);font-size:13px") + case_("affiner", coche, t.affiner) + bouton(t.calculer, "pri", "lancer");
  }

  function corps(lg, d, chaine) {
    var t = T[lg];
    if (d.indisponible) return p(t.explication, "color:var(--ink)") + p(t.indispo[d.indisponible] || d.indisponible, "color:var(--warnt)");
    var q = (d.chaines || []).filter(function (x) { return x.id === chaine; })[0];
    var e = d.etape, encours = EN_COURS.indexOf(e) >= 0, sien = d.pipeline === chaine;
    if (d.pipeline && !sien && encours) return p(lg === "fr" ? "Un calcul est en cours pour le récepteur « " + d.pipeline + " »." : "A computation is running for receiver “" + d.pipeline + "”.") +
      (d.gere ? bouton(t.arreter, "sec", "arreter") : "");
    var j = jourTexte(lg, d.jour), raison = texteBi(d.raison_texte, lg), h = "";
    if (encours) {
      if (e === "attente_fichier") h = p((raison ? raison + " " : "") + t.attente_fichier(j), "color:var(--ink)");
      else if (e === "attente_produits") h = p((raison ? raison + " " : "") + t.attente_produits(quand(lg, d.prochain_ms)), "color:var(--ink)");
      else if (e === "telechargement") h = p(t.telechargement(d.avancement && d.avancement.n, d.avancement && d.avancement.total), "color:var(--ink)");
      else if (e === "calcul") h = p(t.calcul, "color:var(--ink)");
      else h = p(t.controle, "color:var(--ink)") + resultat(lg, t, d);
      return h + (d.gere ? '<div style="margin-top:4px">' + bouton(t.arreter, "sec", "arreter") + "</div>" : "");
    }
    var fini = sien && (e === "pret" || e === "echec" || e === "refuse");
    if (fini && !formulaire) {
      if (e === "pret") h = resultat(lg, t, d) + application(lg, t, d);
      else if (e === "echec") h = p(t.echec(minuscule(raison) || (lg === "fr" ? "panne." : "failure.")), "color:var(--errt)");
      else h = p(!d.jugement && !raison ? t.refusSeul : t.refuse(sansPoint(minuscule(texteBi(d.jugement, lg) || raison || d.raison))), "color:var(--errt)");
      return h + (d.gere && q ? '<div style="margin-top:14px">' + bouton(t.reessayer, "sec", "nouveau") + "</div>" : "");
    }
    if (!d.gere || !q) return p(t.explication, "color:var(--ink)");
    return formulaireHtml(lg, t, d, q);
  }

  function pride(lg, d) {
    var t = T[lg], pr = d.pride;
    if (!pr) return "";
    var encours = pr.installation === "en_cours" && !pr.installe;
    var chip = !pr.allume ? VR.chipc("mut", t.prideEteint) : pr.installe ? VR.chipc("ok", t.pridePret) : encours ? VR.chipc("mut", t.prideEnCours) : VR.chipc("warn", t.prideAbsent);
    var h = '<div style="border-top:1px solid var(--line);margin-top:16px;padding-top:14px"><div style="display:flex;gap:10px;align-items:center;flex-wrap:wrap;margin-bottom:8px">' +
      '<h3 style="margin:0;font-size:15px">' + esc(t.pride) + "</h3>" + chip + "</div>" + p(t.prideDit, "color:var(--mut);font-size:13px") +
      (d.gere ? VR.swRow(t.prideAllume, "", VR.sw(pr.allume, t.prideAllume, ' data-calc="pride"')) : "");
    if (!pr.allume) h += p(t.prideSans, "color:var(--ink2);margin-top:8px");
    else if (!pr.installe) {
      if (encours) h += p(t.prideInstallation, "color:var(--ink2);margin-top:8px");
      else if (pr.installation === "attente") h += p(t.prideAttente, "color:var(--ink2);margin-top:8px");
      else if (!pr.installable) h += p(t.prideAncien, "color:var(--mut);font-size:13px;margin-top:8px");
      else {
        if (pr.installation === "echec") h += p(t.prideRate, "color:var(--errt);margin-top:8px");
        h += p(t.prideBesoin, "color:var(--mut);font-size:13px;margin-top:8px") + (d.gere ? bouton(t.prideInstaller, "sec", "installer") : "");
      }
    }
    return h + "</div>";
  }

  // Carte à part : l'état d'abord, l'interrupteur, deux phrases, le reste derrière « En savoir plus ».
  function surveillance(lg, d) {
    var t = T[lg], v = d.surveillance;
    if (!v) return "";
    var x = v.dernier, bouge = v.etat === "moved_suspected";
    var puce = !v.allumee ? VR.chipc("mut", t.veilleEteinte) : v.manque ? VR.chipc("warn", t.veilleAttente) :
      bouge ? VR.chipc("warn", t.veilleBouge) : v.etat === "stable" ? VR.chipc("ok", t.veilleStable) :
      v.etat === "plate_unknown" ? VR.chipc("mut", t.veillePlaque) : VR.chipc("mut", t.veillePeu);
    var h = '<div style="display:flex;margin-bottom:10px">' + puce + "</div>";
    if (v.allumee && v.manque) h += p(t.veilleManque[v.manque] || v.manque, "color:var(--ink)");
    else if (v.allumee) {
      if (bouge) h += p(t.veilleVerifier, "color:var(--warnt)");
      if (x) {
        h += p(t.veilleDernier(jourTexte(lg, x.jour)) + " " + (!x.retenu ? (x.pride === "disagreed" ? t.veillePride : t.veilleNon) :
          x.plat_m == null ? "" : t.veilleEcart(VR.num(x.plat_m * 100, lg, 1), VR.num(x.haut_m * 100, lg, 1))), "color:var(--ink)");
      } else h += p(t.veilleRien, "color:var(--ink)");
      if (v.extraits) h += p(t.veilleAttend(v.extraits), "color:var(--mut);font-size:13px");
    }
    if (d.gere) h += VR.swRow(t.veilleAllumer, "", VR.sw(v.allumee, t.veilleAllumer, ' data-calc="veille"'));
    var relie = d.hub && d.envoi;
    h += p(t.veilleDit + " " + (relie && !d.envoi.hub_ancien ? t.veilleHub : d.hub ? t.veilleJamais : t.veilleSansHub), "color:var(--mut);font-size:13px");
    if (relie && d.envoi.hub_ancien) h += p(t.veilleVieuxHub, "color:var(--mut);font-size:13px");
    h += '<details data-calc="savoir"' + (savoir ? " open" : "") + '><summary style="cursor:pointer;font-size:13.5px;text-decoration:underline">' +
      esc(t.savoir) + "</summary>" + (relie || !d.hub ? p(t.veilleJamais, "color:var(--mut);font-size:13px;margin-top:10px") : "") +
      p(t.veillePas, "color:var(--mut);font-size:13px;margin-top:10px") + p(t.veilleNet, "color:var(--mut);font-size:13px") +
      (d.gere && v.allumee ? VR.swRow(t.veilleRapide, t.veilleRapideTexte, VR.sw(v.rapide, t.veilleRapide, ' data-calc="rapide"')) : "") + "</details>";
    return VR.panelHead("pin", t.veille) + h;
  }

  function dessiner(noeud, o, chaine) {
    var lg = o.langue(), t = T[lg];
    var contenu = etat ? corps(lg, etat, chaine) + pride(lg, etat) : p(t.chargement);
    noeud.innerHTML = VR.inks(VR.panelHead("pin", t.titre) + contenu +
      (message ? '<p role="alert" style="margin:12px 0 0;color:var(--errt);font-size:14px">' + esc(message[lg]) + "</p>" : ""));
    var carte = noeud.parentNode.querySelector("[data-surveillance]");
    if (carte) {
      var s = etat ? surveillance(lg, etat) : "";
      carte.innerHTML = VR.inks(s);
      carte.hidden = !s;
    }
    brancher(noeud, o, chaine);
  }

  function relire(noeud, o, chaine) {
    clearTimeout(minuterie);
    return o.api("/api/position/calcul").then(function (d) { etat = d; }, function () { /* Station muette : la coquille le dit */ }).then(function () {
      if (!noeud.isConnected) return;
      dessiner(noeud, o, chaine);
      if (etat && (EN_COURS.indexOf(etat.etape) >= 0 || (etat.pride && etat.pride.installation === "en_cours" && !etat.pride.installe))) minuterie = setTimeout(function () { relire(noeud, o, chaine); }, 5000);
    });
  }

  function envoyer(noeud, o, chaine, chemin, corps_) {
    if (envoi) return;
    envoi = true;
    message = null;
    o.api("/api/position/calcul/" + chemin, { methode: "POST", corps: corps_ }).then(function () { /* relu */ }, function (e) {
      var j = e && e.corps;
      // La Station ne sait pas si la base a bougé : elle demande une vérification de plus.
      if (j && j.code === "calcul_a_confirmer") aConfirmer = true;
      message = { fr: (j && j.error) || VR.erreurTexte("fr", e), en: (j && j.error_en) || VR.erreurTexte("en", e) };
    }).then(function () { envoi = false; return relire(noeud, o, chaine); });
  }

  function brancher(noeud, o, chaine) {
    var carte = noeud.parentNode.querySelector("[data-surveillance]");
    var un = function (cle) {
      var q = '[data-calc="' + cle + '"]';
      return noeud.querySelector(q) || (carte && carte.querySelector(q));
    };
    var sa = un("savoir");
    if (sa) sa.addEventListener("toggle", function () { savoir = sa.open; });
    var clic = function (cle, fn) { var b = un(cle); if (b) b.addEventListener("click", function () { if (b.getAttribute("aria-disabled") !== "true") fn(); }); };
    var c = un("affiner");
    if (c) c.addEventListener("change", function () { coche = c.checked; });
    var im = un("immobile"), ve = un("verifie");
    if (im) im.addEventListener("change", function () { immobile = im.checked; dessiner(noeud, o, chaine); });
    if (ve) ve.addEventListener("change", function () { verifie = ve.checked; dessiner(noeud, o, chaine); });
    var de = un("detail");
    if (de) de.addEventListener("toggle", function () { detail = de.open; });
    clic("lancer", function () { formulaire = false; envoyer(noeud, o, chaine, "lancer", { pipeline: chaine, final: coche }); });
    clic("nouveau", function () { formulaire = true; dessiner(noeud, o, chaine); });
    clic("arreter", function () { envoyer(noeud, o, chaine, "arreter", {}); });
    clic("installer", function () { envoyer(noeud, o, chaine, "pride/installer", {}); });
    clic("appliquer", function () {
      var x = choisi(etat);
      envoyer(noeud, o, chaine, "appliquer", { id: etat.id, final: x.final, antenne_immobile: immobile, confirm: verifie });
    });
    clic("remettre", function () { envoyer(noeud, o, chaine, "remettre", { id: etat.id }); });
    var regler = function (cle, champ) {
      var b = un(cle);
      if (b) VR.brancherSwitch(b, function () {
        var v = etat.surveillance, corps_ = { allumee: v.allumee, rapide: v.rapide };
        corps_[champ] = b.getAttribute("aria-checked") !== "true";
        envoyer(noeud, o, chaine, "surveillance", corps_);
      });
    };
    regler("veille", "allumee");
    regler("rapide", "rapide");
    var s = un("pride");
    if (s) VR.brancherSwitch(s, function () { envoyer(noeud, o, chaine, "pride", { allume: s.getAttribute("aria-checked") !== "true" }); });
  }

  return {
    // Carte vide, remplie après le rendu de la page.
    carte: function () {
      return VR.card("c12", "", ' id="calcul" data-calcul tabindex="-1"') + VR.card("c12", "", ' id="surveillance" data-surveillance tabindex="-1" hidden');
    },
    monter: function (main, o, chaine) {
      var noeud = main.querySelector("[data-calcul]");
      if (!noeud) { clearTimeout(minuterie); return; }
      if (etat) dessiner(noeud, o, chaine);
      relire(noeud, o, chaine);
    }
  };
})();

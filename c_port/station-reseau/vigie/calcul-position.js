// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : carte « Calculer la position de la base » (Réglages › Position, #calcul).
// Données : GET /api/position/calcul (étape, résultat, contrôle PRIDE, chaînes) ; écritures :
// .../lancer, .../arreter, .../pride. La page n'envoie jamais de coordonnées, et rien n'est appliqué ici.
// La carte se relit seule pendant un calcul, sans redessiner le reste de la page (les saisies en cours restent).
/* global Vigie, VR */
var VigieCalcul = (function () {
  "use strict";
  var esc = VR.esc;
  var etat = null, minuterie = null, envoi = false, message = null, coche = false;

  var T = {
    fr: {
      titre: "Calculer la position de la base",
      explication: "La Station peut calculer sa position avec 24 h de mesures. Aucune mesure ni position n'est envoyée.",
      telecharge: "Elle télécharge environ 40 Mo la première fois, puis environ 6 Mo pour l'affinage : données de l'université de Berne et de l'IGS. Ces serveurs voient votre adresse internet et le jour demandé.",
      antenne: function (n, h) { return "Antenne posée : " + n + ", hauteur " + h + " m. Est-ce exact ?"; },
      mauvaise: "Une mauvaise antenne choisie dans la liste ne peut pas être détectée.",
      affiner: "Affiner le résultat quand les données définitives sont publiées (une à deux semaines).",
      calculer: "Calculer", arreter: "Arrêter", reessayer: "Calculer à nouveau",
      enPlace: function (j) { return "Cette antenne était-elle déjà en place le " + j + ", à cette hauteur ?"; },
      refus: {
        chaine_externe: "Ce récepteur reçoit les mesures d'une autre base : sa position ne se calcule pas ici.",
        antenne_absente: "Aucune antenne étalonnée n'est déclarée. Choisissez votre antenne plus haut : sans elle, la hauteur serait fausse de plusieurs centimètres.",
        enregistrement_absent: "Il faut un enregistrement quotidien à 30 s. Ajoutez-le dans la carte « Enregistrement », puis revenez ici."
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
      confirmer: function (r) { return "À vérifier avant de s'y fier : " + r + "."; },
      pret: function (j) { return "Position calculée avec la journée du " + j + "."; },
      provisoire: "Résultat provisoire.", final: "Résultat affiné (données définitives).",
      essai: "Calcul à l'essai. Résultat à lire seulement. Comparez avec un point connu.",
      position: "Position calculée", latlon: "Latitude, longitude", hauteur: "Hauteur ellipsoïdale (bas de l'antenne)",
      repere: "Repère", satellites: "Satellites utilisés",
      pride: "Contrôle par PRIDE PPP-AR",
      prideDit: "Un second logiciel, venu de l'université de Wuhan, refait le calcul sur les mêmes mesures. Il n'est pas livré avec la Station.",
      prideAllume: "Vérifier par PRIDE",
      pridePret: "Prêt", prideAbsent: "Pas installé", prideEteint: "Éteint",
      prideInstaller: "Pour l'installer, tapez sur la Station : sudo rtkc-pride installer",
      accord2: "Vérifiée par PRIDE", accord3: "PRIDE d'accord", accord3Texte: "PRIDE trouve la même position. Ce contrôle est encore à l'essai.",
      ecartTitre: "PRIDE ne trouve pas la même position",
      ecart: function (p, h) { return "Écart : " + p + " cm à plat, " + h + " cm en hauteur. Cette position n'est ni appliquée ni envoyée. Vérifiez l'antenne, sa hauteur, et refaites une journée."; },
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
      explication: "The Station can compute its position from 24 h of measurements. No measurement or position is sent.",
      telecharge: "It downloads about 40 MB the first time, then about 6 MB to refine: data from the University of Bern and the IGS. These servers see your internet address and the requested day.",
      antenne: function (n, h) { return "Installed antenna: " + n + ", height " + h + " m. Is this correct?"; },
      mauvaise: "A wrong antenna chosen from the list cannot be detected.",
      affiner: "Refine the result when final data is published (one to two weeks).",
      calculer: "Compute", arreter: "Stop", reessayer: "Compute again",
      enPlace: function (j) { return "Was this antenna already in place on " + j + ", at this height?"; },
      refus: {
        chaine_externe: "This receiver gets another base's measurements: its position is not computed here.",
        antenne_absente: "No calibrated antenna is declared. Choose your antenna above: without it, the height would be wrong by several centimetres.",
        enregistrement_absent: "A daily 30 s recording is needed. Add it in the “Recording” card, then come back."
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
      confirmer: function (r) { return "Check before relying on it: " + r + "."; },
      pret: function (j) { return "Position computed from the day of " + j + "."; },
      provisoire: "Provisional result.", final: "Refined result (final data).",
      essai: "Trial computation. Result for reading only. Compare with a known point.",
      position: "Computed position", latlon: "Latitude, longitude", hauteur: "Ellipsoidal height (bottom of the antenna)",
      repere: "Frame", satellites: "Satellites used",
      pride: "Check by PRIDE PPP-AR",
      prideDit: "A second program, from Wuhan University, redoes the computation on the same measurements. It is not shipped with the Station.",
      prideAllume: "Check with PRIDE",
      pridePret: "Ready", prideAbsent: "Not installed", prideEteint: "Off",
      prideInstaller: "To install it, type on the Station: sudo rtkc-pride installer",
      accord2: "Checked by PRIDE", accord3: "PRIDE agrees", accord3Texte: "PRIDE finds the same position. This check is still on trial.",
      ecartTitre: "PRIDE does not find the same position",
      ecart: function (p, h) { return "Difference: " + p + " cm horizontally, " + h + " cm in height. This position is neither applied nor sent. Check the antenna, its height, and record another day."; },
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
  function p(texte, style) { return VR.p(texte, "margin:0 0 12px;font-size:14px;line-height:1.55;" + (style || "color:var(--ink2)")); }
  function bande(genre, titre, texte) {
    var col = { ok: "var(--ok)", warn: "var(--warn)", err: "var(--err)", mut: "var(--ink2)" }[genre];
    return '<div data-pride-avis style="border:1px solid ' + VR.a(col, 33) + ";background:" + VR.a(col, 8) + ';border-radius:10px;padding:12px 14px;margin:0 0 12px">' +
      VR.chipc(genre, titre) + (texte ? '<p style="margin:8px 0 0;font-size:14px;line-height:1.55;color:var(--ink)">' + esc(texte) + "</p>" : "") + "</div>";
  }
  function bouton(texte, genre, acte, inactif) {
    return VR.btn(texte, "", genre, ' data-calc="' + acte + '"' + (inactif || envoi ? ' aria-disabled="true"' : ""));
  }

  function resultat(lg, t, d) {
    var final = !!d.resultat_final, r = d.resultat_final || d.resultat;
    var c = final ? d.controle_final : d.controle, raison = final ? d.raison_pride_final : d.raison_pride;
    if (!r) return "";
    var h = p(t.pret(jourTexte(lg, r.jour)) + " " + (final ? t.final : t.provisoire), "color:var(--ink);font-weight:600");
    if (c && c.etat === "accord") h += bande("ok", d.niveau <= 2 ? t.accord2 : t.accord3, d.niveau <= 2 ? "" : t.accord3Texte);
    else if (c && c.etat === "ecart") h += bande("err", t.ecartTitre, t.ecart(VR.num(c.plat_m * 100, lg, 1), VR.num(c.haut_m * 100, lg, 1)));
    else if (d.etape !== "controle") h += bande("mut", t.nonVerif, raison ? (lg === "fr" ? "Raison : " : "Reason: ") + (t.raisonsPride[raison] || t.raisonAutre) : "");
    if (r.verdict === "confirm" && texteBi(d.jugement, lg)) h += bande("warn", lg === "fr" ? "À vérifier" : "To check", t.confirmer(sansPoint(texteBi(d.jugement, lg))));
    var pos = r.etrf2000 || r.itrf2020;
    if (pos && pos.arp_llh) {
      h += '<h3 style="margin:16px 0 4px;font-size:15px">' + esc(t.position) + "</h3>" +
        VR.kv(t.latlon, degres(lg, pos.arp_llh[0], "N", "S") + ", " + degres(lg, pos.arp_llh[1], lg === "fr" ? "E" : "E", lg === "fr" ? "O" : "W")) +
        VR.kv(t.hauteur, VR.num(pos.arp_llh[2], lg, 3) + " m") + VR.kv(t.repere, r.repere || "ITRF2020") + (r.systems ? VR.kv(t.satellites, r.systems) : "");
    }
    if (d.niveau > 2) h += p(t.essai, "color:var(--warnt);margin-top:12px");
    return h;
  }

  function corps(lg, d, chaine) {
    var t = T[lg], h = p(t.explication, "color:var(--ink)") + p(t.telecharge, "color:var(--mut);font-size:13px");
    if (d.indisponible) return h + p(t.indispo[d.indisponible] || d.indisponible, "color:var(--warnt)");
    var q = (d.chaines || []).filter(function (x) { return x.id === chaine; })[0];
    var e = d.etape, encours = EN_COURS.indexOf(e) >= 0;
    var autre = d.pipeline && d.pipeline !== chaine && encours;
    if (autre) return h + p(lg === "fr" ? "Un calcul est en cours pour le récepteur « " + d.pipeline + " »." : "A computation is running for receiver “" + d.pipeline + "”.") +
      (d.gere ? bouton(t.arreter, "sec", "arreter") : "");
    var j = jourTexte(lg, d.jour), raison = texteBi(d.raison_texte, lg);
    if (e === "attente_fichier") h += p((raison ? raison + " " : "") + t.attente_fichier(j), "color:var(--ink)");
    else if (e === "attente_produits") h += p((raison ? raison + " " : "") + t.attente_produits(quand(lg, d.prochain_ms)), "color:var(--ink)");
    else if (e === "telechargement") h += p(t.telechargement(d.avancement && d.avancement.n, d.avancement && d.avancement.total), "color:var(--ink)");
    else if (e === "calcul") h += p(t.calcul, "color:var(--ink)");
    else if (e === "controle") h += p(t.controle, "color:var(--ink)") + resultat(lg, t, d);
    else if (d.pipeline === chaine && e === "pret") h += resultat(lg, t, d);
    else if (d.pipeline === chaine && e === "echec") h += p(t.echec(raison || (lg === "fr" ? "panne." : "failure.")), "color:var(--errt)");
    else if (d.pipeline === chaine && e === "refuse") h += p(t.refuse(sansPoint(texteBi(d.jugement, lg) || raison || d.raison)), "color:var(--errt)");
    if (!d.gere) return h;
    if (encours) return h + '<div style="margin-top:4px">' + bouton(t.arreter, "sec", "arreter") + "</div>";
    if (!q) return h;
    if (q.raison) return h + p(t.refus[q.raison] || q.raison, "color:var(--warnt)");
    h += p(t.antenne(q.antenne + (q.radome ? " " + q.radome : ""), VR.num(q.hauteur_m, lg, 3)), "color:var(--ink)") +
      '<label style="display:flex;gap:10px;align-items:flex-start;margin:0 0 12px;font-size:14px;line-height:1.5"><input type="checkbox" data-calc="affiner"' +
      (coche ? " checked" : "") + ' style="width:20px;height:20px;flex:none">' + esc(t.affiner) + "</label>" + p(t.mauvaise, "color:var(--warnt);font-size:13px");
    return h + bouton(e === "inactif" ? t.calculer : t.reessayer, "pri", "lancer");
  }

  function pride(lg, d) {
    var t = T[lg], pr = d.pride;
    if (!pr) return "";
    var chip = !pr.allume ? VR.chipc("mut", t.prideEteint) : pr.installe ? VR.chipc("ok", t.pridePret) : VR.chipc("warn", t.prideAbsent);
    return '<div style="border-top:1px solid var(--line);margin-top:16px;padding-top:14px"><div style="display:flex;gap:10px;align-items:center;flex-wrap:wrap;margin-bottom:8px">' +
      '<h3 style="margin:0;font-size:15px">' + esc(t.pride) + "</h3>" + chip + "</div>" + p(t.prideDit, "color:var(--mut);font-size:13px") +
      (d.gere ? VR.swRow(t.prideAllume, "", VR.sw(pr.allume, t.prideAllume, ' data-calc="pride"')) : "") +
      (pr.allume && !pr.installe ? p(t.prideInstaller, "color:var(--mut);font-size:13px;margin-top:8px") : "") + "</div>";
  }

  function dessiner(noeud, o, chaine) {
    var lg = o.langue(), t = T[lg];
    var contenu = etat ? corps(lg, etat, chaine) + pride(lg, etat) : p(t.chargement);
    noeud.innerHTML = VR.inks(VR.panelHead("pin", t.titre) + contenu +
      (message ? '<p role="alert" style="margin:12px 0 0;color:var(--errt);font-size:14px">' + esc(message[lg]) + "</p>" : ""));
    brancher(noeud, o, chaine);
  }

  function relire(noeud, o, chaine) {
    clearTimeout(minuterie);
    return o.api("/api/position/calcul").then(function (d) { etat = d; }, function () { /* Station muette : la coquille le dit */ }).then(function () {
      if (!noeud.isConnected) return;
      dessiner(noeud, o, chaine);
      if (etat && EN_COURS.indexOf(etat.etape) >= 0) minuterie = setTimeout(function () { relire(noeud, o, chaine); }, 5000);
    });
  }

  function envoyer(noeud, o, chaine, chemin, corps_) {
    if (envoi) return;
    envoi = true;
    message = null;
    o.api("/api/position/calcul/" + chemin, { methode: "POST", corps: corps_ }).then(function () { /* relu */ }, function (e) {
      var j = e && e.corps;
      message = { fr: (j && j.error) || VR.erreurTexte("fr", e), en: (j && j.error_en) || VR.erreurTexte("en", e) };
    }).then(function () { envoi = false; return relire(noeud, o, chaine); });
  }

  function brancher(noeud, o, chaine) {
    var b = noeud.querySelector('[data-calc="lancer"]');
    var c = noeud.querySelector('[data-calc="affiner"]');
    if (c) c.addEventListener("change", function () { coche = c.checked; });
    if (b) b.addEventListener("click", function () { envoyer(noeud, o, chaine, "lancer", { pipeline: chaine, final: coche }); });
    var a = noeud.querySelector('[data-calc="arreter"]');
    if (a) a.addEventListener("click", function () { envoyer(noeud, o, chaine, "arreter", {}); });
    var s = noeud.querySelector('[data-calc="pride"]');
    if (s) VR.brancherSwitch(s, function () { envoyer(noeud, o, chaine, "pride", { allume: s.getAttribute("aria-checked") !== "true" }); });
  }

  return {
    // Carte vide, remplie après le rendu de la page.
    carte: function () { return VR.card("c12", "", ' id="calcul" data-calcul tabindex="-1"'); },
    monter: function (main, o, chaine) {
      var noeud = main.querySelector("[data-calcul]");
      if (!noeud) { clearTimeout(minuterie); return; }
      if (etat) dessiner(noeud, o, chaine);
      relire(noeud, o, chaine);
    }
  };
})();

// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : entretien et micrologiciel des récepteurs (PAGE SANS DESSIN,
// composants de composants.js), onglet « Système », sous-onglet « Récepteurs ». Fonctions de
// l'ancienne « Maintenance du récepteur » (crates/station-core/src/ui/receiver.js), toutes reprises :
//   - choisir le récepteur (jusqu'à 4), « Ouvrir la
//     maintenance » (POST /api/maintenance/open, utilisateur connecté) : la lecture de ce récepteur est
//     suspendue, les autres continuent ; jeton gardé dans la page seulement ;
//   - fermeture automatique (compte à rebours, GET /api/maintenance toutes les 3 s), « Prolonger »
//     (POST /api/maintenance/extend), « Terminer la maintenance » (POST /api/maintenance/close) ;
//     maintenance ouverte depuis une autre page : signalée, avec le temps restant ;
//   - 1. écouter le récepteur (POST /api/setup/detect) ;
//   - 2. configurer le récepteur (composant commun SM.configRx : aperçu, confirmation, envoi, retour
//     arrière ; nouvelle vitesse enregistrée dans station.toml : POST /api/settings/apply input_baud) ;
//   - 3. mettre à jour le micrologiciel (fichier .suf Septentrio ou .pkg Unicore, version attendue,
//     confirmation : POST /api/maintenance/firmware ; suivi par GET /api/maintenance) ;
//   - 4. mesurer la position (POST/GET/DELETE /api/setup/survey, durée, arrêt) et l'enregistrer comme
//     position du récepteur, avec la hauteur d'antenne (POST /api/settings/apply position_set).
// Les appels du récepteur portent le jeton dans l'en-tête X-Setup-Code. Une écriture refusée faute de
// connexion ouvre la fenêtre du mot de passe (SM.api). Essais : récepteurs simulés locaux seulement.
/* global VigieVue, Vigie */
(function () {
  "use strict";
  var T = {
    fr: {
      titre: "Entretien des récepteurs",
      apercu: "Aperçu des outils",
      condition: "La lecture continue. Pour utiliser ces outils, ouvrez la maintenance du récepteur choisi. Seule cette ouverture suspend sa lecture.",
      configX: "Vérifiez le modèle et la configuration proposée avant toute commande. Certains modèles ne permettent pas de revenir aux réglages d’avant.",
      absent: "Récepteur indisponible. Choisissez un récepteur.",
      intro: "Configurer le récepteur, mettre à jour son micrologiciel ou mesurer sa position, sans arrêter la station : la lecture du récepteur choisi est suspendue le temps de la maintenance (ses casters n'ont plus de données), les autres récepteurs continuent.",
      ouvrirQ: function (id) { return "Ouvrir la maintenance de " + id + " ?"; },
      ouvrirX: "La Station suspendra temporairement la lecture de ce récepteur. Les corrections qui en dépendent peuvent être interrompues.",
      ouvrirT: "Ouvrir la maintenance", recepteur: "Récepteur", ouvrir: "Ouvrir la maintenance", suspension: "Suspension de la lecture…",
      sansRx: "pas de récepteur raccordé", aucun: "Aucun récepteur dans les réglages de la station.",
      ailleurs: function (p, m) { return "Le récepteur " + p + " est en maintenance depuis une autre page ; elle se termine d'elle-même dans " + m + " min."; },
      enCours: "Maintenance en cours", suspendue: "Lecture suspendue", suspendueX: "Ce récepteur n'envoie rien aux casters pendant la maintenance.",
      reste: function (m, s) { return "fermeture automatique dans " + m + " min " + String(s).padStart(2, "0") + " s"; },
      prolonger: "Prolonger", terminer: "Terminer la maintenance", terminee: "Maintenance terminée : lecture reprise.",
      finie: "La maintenance s'est terminée (délai écoulé ou redémarrage) : lecture reprise.",
      rx: function (p, l) { return "Récepteur " + p + " · " + l; },
      e1: "1 · Écouter le récepteur", ecouter: "Écouter (15 s au plus)", ecoute: "Écoute du récepteur…", rien: "Rien de reconnu.",
      trouve: "Flux reconnu", detail: function (p, b, m) { return p + (b ? " à " + b + " bauds" : "") + " · " + m; },
      posDispo: function (s) { return "Position annoncée (" + s + ") disponible pour la mesure."; },
      e2: "2 · Configurer mon récepteur",
      e3: "3 · Mettre à jour le micrologiciel",
      e3X: "Septentrio (.suf) ou Unicore (.pkg). Le fichier est vérifié (produit, taille, empreinte) avant tout envoi ; la version est relue après. Plusieurs minutes : ne coupez pas l'alimentation.",
      fichier: "Fichier", fichierX: "fichier .suf ou .pkg du fabricant", choisi: function (n, k) { return "choisi : " + n + " (" + k + " ko)"; },
      version: "Version attendue (facultatif)", versionX: "par exemple 4.15.1 (Septentrio) ou R4.10Build20739 (Unicore)",
      confirme: "Je confirme la mise à jour", confirmeX: "le récepteur redémarre, ne coupez pas l'alimentation", maj: "Mettre à jour",
      envoi: function (n, k) { return "Envoi de " + n + " (" + k + " ko) à la station…"; },
      enCoursRx: function (b, p) { return "Mise à jour " + b + (p ? " " + p : "") + " en cours sur le récepteur : ne coupez pas l'alimentation…"; },
      flashCours: function (f, k, h) { return "Mise à jour en cours (" + f + ", " + k + " ko, SHA-256 " + h + "…) : ne coupez pas l'alimentation…"; },
      installe: "Micrologiciel installé", refuse: "Rien n'a été envoyé", incomplete: "Mise à jour incomplète",
      versions: function (a, b) { return "Version avant : " + a + " · après : " + b; },
      e4: "4 · Mesurer la position",
      e4X: "Moyenne de la position que le récepteur annonce (1005, NAV-PVT, SBF ou GGA) : quelques mètres de justesse, utile pour démarrer. Le contrôle du hub la précise ensuite.",
      duree: "Durée", durees: [["300", "5 minutes"], ["1800", "30 minutes"], ["7200", "2 heures"], ["86400", "24 heures"]],
      demarrer: "Démarrer la mesure", arreter: "Arrêter", avancement: function (p) { return "Avancement de la mesure : " + p + " %"; },
      echantillons: "Échantillons", dispersion: "Dispersion", ecoule: "Temps écoulé", latlon: "Latitude, longitude", hauteur: "Hauteur ellipsoïdale",
      sources: { "1005": "messages 1005", sbf: "positions SBF", ubx: "positions NAV-PVT", gga: "phrases GGA" }, positions: "positions",
      ecouleV: function (a, b) { return a + " min sur " + b; }, attente: "En attente des premières positions…",
      idStation: "Identifiant de station (0 à 4095) : le numéro que les rovers verront.",
      antenne: "Hauteur d'antenne (m, facultatif)", enregistrerPos: "Enregistrer comme position du récepteur",
      redemarre: function (w) { return w + " — la station redémarre (la maintenance se termine)."; }
    },
    en: {
      titre: "Receiver maintenance",
      apercu: "Tool preview",
      condition: "Reading continues. To use these tools, open maintenance for the selected receiver. Only opening maintenance pauses reading.",
      configX: "Check the model and proposed configuration before sending any command. Some models cannot restore previous settings.",
      absent: "Receiver unavailable. Choose a receiver.",
      intro: "Configure the receiver, update its firmware or measure its position, without stopping the station: reading of the chosen receiver is paused during maintenance (its casters get no data), the other receivers continue.",
      ouvrirQ: function (id) { return "Open maintenance for " + id + "?"; },
      ouvrirX: "The Station will temporarily stop reading this receiver. Corrections that depend on it may be interrupted.",
      ouvrirT: "Open maintenance", recepteur: "Receiver", ouvrir: "Open maintenance", suspension: "Pausing the reading…",
      sansRx: "no receiver connected", aucun: "No receiver in the station settings.",
      ailleurs: function (p, m) { return "Receiver " + p + " is in maintenance from another page; it ends by itself in " + m + " min."; },
      enCours: "Maintenance in progress", suspendue: "Reading paused", suspendueX: "This receiver sends nothing to the casters during maintenance.",
      reste: function (m, s) { return "automatic closing in " + m + " min " + String(s).padStart(2, "0") + " s"; },
      prolonger: "Extend", terminer: "End maintenance", terminee: "Maintenance ended: reading resumed.",
      finie: "Maintenance has ended (time elapsed or restart): reading resumed.",
      rx: function (p, l) { return "Receiver " + p + " · " + l; },
      e1: "1 · Listen to the receiver", ecouter: "Listen (15 s at most)", ecoute: "Listening to the receiver…", rien: "Nothing recognised.",
      trouve: "Stream recognised", detail: function (p, b, m) { return p + (b ? " at " + b + " baud" : "") + " · " + m; },
      posDispo: function (s) { return "Reported position (" + s + ") available for the measurement."; },
      e2: "2 · Configure my receiver",
      e3: "3 · Update the firmware",
      e3X: "Septentrio (.suf) or Unicore (.pkg). The file is checked (product, size, fingerprint) before anything is sent; the version is read back afterwards. Several minutes: do not cut the power.",
      fichier: "File", fichierX: ".suf or .pkg file from the manufacturer", choisi: function (n, k) { return "chosen: " + n + " (" + k + " kB)"; },
      version: "Expected version (optional)", versionX: "for example 4.15.1 (Septentrio) or R4.10Build20739 (Unicore)",
      confirme: "I confirm the update", confirmeX: "the receiver restarts, do not cut the power", maj: "Update",
      envoi: function (n, k) { return "Sending " + n + " (" + k + " kB) to the station…"; },
      enCoursRx: function (b, p) { return b + (p ? " " + p : "") + " update in progress on the receiver: do not cut the power…"; },
      flashCours: function (f, k, h) { return "Update in progress (" + f + ", " + k + " kB, SHA-256 " + h + "…): do not cut the power…"; },
      installe: "Firmware installed", refuse: "Nothing was sent", incomplete: "Incomplete update",
      versions: function (a, b) { return "Version before: " + a + " · after: " + b; },
      e4: "4 · Measure the position",
      e4X: "Average of the position the receiver reports (1005, NAV-PVT, SBF or GGA): a few metres of accuracy, useful to start. The hub check refines it afterwards.",
      duree: "Duration", durees: [["300", "5 minutes"], ["1800", "30 minutes"], ["7200", "2 hours"], ["86400", "24 hours"]],
      demarrer: "Start the measurement", arreter: "Stop", avancement: function (p) { return "Measurement progress: " + p + "%"; },
      echantillons: "Samples", dispersion: "Spread", ecoule: "Elapsed time", latlon: "Latitude, longitude", hauteur: "Ellipsoidal height",
      sources: { "1005": "1005 messages", sbf: "SBF positions", ubx: "NAV-PVT positions", gga: "GGA sentences" }, positions: "positions",
      ecouleV: function (a, b) { return a + " min of " + b; }, attente: "Waiting for the first positions…",
      idStation: "Station ID (0 to 4095): the number rovers will see.",
      antenne: "Antenna height (m, optional)", enregistrerPos: "Save as the receiver position",
      redemarre: function (w) { return w + " — the station restarts (maintenance ends)."; }
    }
  };
  var M = { token: null, open: null, choix: null, fichier: null, version: "", fwOk: false, duree: "1800", survey: null, antenne: "",
    m: {}, minuterie: 0, sondeur: 0, d: null, occupe: false };
  var outils = null;
  function rendre() { if (outils) { outils.rendre(); } }
  function appel(chemin, corps, o) {
    o = o || {};
    var e = Object.assign({}, o.entetes || {});
    if (M.token) { e["x-setup-code"] = M.token; }
    return SM.api(chemin, { methode: o.methode || "POST", corps: corps, brut: o.brut, entetes: e });
  }
  var rx = SM.configRx({
    appel: function (c, b) { return appel(c, b); },
    entree: function () { return M.open ? M.open.input : null; },
    rendre: rendre,
    vitesse: function (b) { if (M.open && M.open.input) { M.open.input.baud = b; } },
    enregistrerVitesse: function (b) {
      appel("/api/settings/apply", { change: { op: "input_baud", pipeline: M.open.pipeline, index: M.open.input_index, baud: b } }).then(function (r) {
        fini(); M.m.mnote = ["ok", "", T[SM.langue()].redemarre(r.what || "")]; rendre(); setTimeout(relire, 6000);
      }, function (e) { rx.etat.msg = ["err", e.message, ""]; rendre(); });
    }
  });
  function fx(v, n) { return Number(v).toFixed(n); }
  function msg(k) { var m = M.m[k]; return '<div role="status" id="' + k + '">' + (m ? SM.message(m[0], m[1], SM.esc(m[2] || "")) : "") + "</div>"; }
  function recepteurs(d, o) {
    return (d.page.settings && d.page.settings.pipelines) || [];
  }
  function libelle(p, t) {
    var l = (p.inputs || []).filter(function (i) { return i.kind === "serial" || i.kind === "tcp"; }).map(function (i) { return i.label; }).join(", ");
    return l || t.sansRx;
  }

  // Les raccourcis ne font que sélectionner une destination. L'ouverture de la
  // maintenance reste réservée au bouton prévu à cet effet.
  function destination() {
    if (location.hash === "#mopen") return { ouvrir: true, id: new URLSearchParams(location.search).get("recepteur") };
    var m = /^#(?:(micro|position|config|ecouter)-)?r([1-4])$/.exec(location.hash);
    return m ? { outil: m[1], rang: Number(m[2]) - 1 } : null;
  }
  var cible = destination();
  window.addEventListener("hashchange", function () {
    cible = destination();
    if (cible) { rendre(); }
  });
  function apercu(t) {
    // Aucun bouton ni gestionnaire des outils actifs dans cette vue.
    return SM.panneau({ col: "c12", titre: t.apercu, icone: "reglages", corps: SM.texte(SM.esc(t.condition)) }) +
      [["ecouter", t.e1, t.ecouter], ["config", t.e2, t.configX],
        ["micro", t.e3, t.e3X + " " + t.version + " · " + t.versionX], ["position", t.e4, t.e4X]].map(function (a) {
        return SM.panneau({ col: "c6", id: "apercu-" + a[0], titre: a[1], icone: "reglages", corps: SM.texte(SM.esc(a[2])) });
      }).join("");
  }

  // ---- Contenu
  function fermee(t, d, o) {
    var ch = recepteurs(d, o), h = "";
    if (!ch.length) { return SM.grille(SM.panneau({ col: "c7", icone: "antenne", titre: t.ouvrirT, corps: SM.message("info", "", SM.esc(t.aucun)) })); }
    // Récepteur demandé par l'adresse (« Ouvrir la page du récepteur » de Système › Récepteurs).
    if (cible) {
      M.adresseLue = true;
      var disponibles = ch.filter(function (p) { return !p.derived; });
      var rxCible = cible.ouvrir ? disponibles.find(function (p) { return p.id === cible.id; }) : disponibles[cible.rang];
      M.choix = rxCible ? rxCible.id : "";
    } else if (!M.choix && !M.adresseLue) {
      M.adresseLue = true;
      var q = new URLSearchParams(location.search).get("recepteur");
      if (q && ch.some(function (p) { return p.id === q; })) { M.choix = q; }
    }
    if (M.choix !== "" && !ch.some(function (p) { return p.id === M.choix; })) { M.choix = ch[0].id; }
    var options = ch.map(function (p) { return [p.id, p.id + " — " + libelle(p, t)]; });
    if (!M.choix) { options.unshift(["", t.absent]); }
    h += SM.champs(SM.champ({ id: "mpipe", label: t.recepteur, options: options, valeur: M.choix }), 0);
    var mt = d.page.maint;
    var autre = mt && mt.open && !M.token ? ["warn", "", t.ailleurs(mt.pipeline, Math.ceil((mt.remaining_s || 0) / 60))] : null;
    h += '<div style="margin-top:16px">' + SM.boutons(SM.bouton(t.ouvrir, { id: "mopen", attrs: { "aria-haspopup": "dialog" }, genre: "principal", icone: "reglages", desactive: !M.choix || M.occupe || !!autre })) + "</div>";
    if (autre && !M.m.mnote) { M.m.mnote = autre; }
    h += '<div style="margin-top:16px">' + msg("mnote") + "</div>";
    return SM.grille(SM.panneau({ col: "c7", icone: "antenne", titre: t.ouvrirT, corps: h, id: "p-ouvrir" }) + apercu(t));
  }
  function surveyHtml(t) {
    var s = M.survey;
    if (!s) { return ""; }
    var h = SM.barre(s.seconds ? s.elapsed_s / s.seconds : 0, t.avancement(Math.round(Math.min(1, s.seconds ? s.elapsed_s / s.seconds : 0) * 100)));
    if (s.mean) {
      var sd = s.std_enu_m ? Math.hypot.apply(null, s.std_enu_m) : null;
      h += SM.kv([[t.echantillons, s.samples + " (" + (t.sources[s.from] || t.positions) + ")"], [t.dispersion, sd === null ? "—" : fx(sd, 2) + " m"],
        [t.ecoule, t.ecouleV(Math.round(s.elapsed_s / 60), Math.round(s.seconds / 60))],
        [t.latlon, fx(s.mean.lat, 8) + "°, " + fx(s.mean.lon, 8) + "°"], [t.hauteur, fx(s.mean.h, 3) + " m"]]);
    } else {
      h += SM.texte(SM.esc(s.error || t.attente));
    }
    return SM.pile(h);
  }
  function flashMsg(t, f) {
    if (!f) { return null; }
    var r = f.result || {};
    if (f.state === "running") { return ["info", "", t.flashCours(f.file, Math.round(f.size / 1024), String(f.sha256).slice(0, 12))]; }
    // Versions ajoutées seulement si le compte rendu de la Station ne les donne pas déjà.
    var v = (r.before_version || r.after_version) && (r.reason || "").indexOf(r.after_version || r.before_version) < 0 ?
      " " + t.versions(r.before_version || "—", r.after_version || "—") : "";
    return [f.state === "installed" ? "ok" : f.state === "refused" ? "warn" : "err", f.state === "installed" ? t.installe : f.state === "refused" ? t.refuse : t.incomplete,
      (r.reason || "") + v];
  }
  function sansTable() {
    var p = recepteurs(M.d).find(function (x) { return x.id === M.open.pipeline; });
    return p && (!p.station || p.station.station_id === null || p.station.station_id === undefined) ? p : null;
  }
  function ouverte(t, lg) {
    var o = M.open, h = "";
    var g = SM.panneau({ col: "c12", icone: "antenne", titre: t.e1, id: "p-ecouter",
      corps: SM.boutons(SM.bouton(t.ecouter, { id: "mdetect", icone: "antenne", desactive: M.occupe })) + '<div style="margin-top:16px">' + msg("ndet") + "</div>" });
    g += SM.panneau({ col: "c12", icone: "reglages", titre: t.e2, corps: rx.html(lg), id: "p-config" });
    var fw = SM.texte(SM.esc(t.e3X)) + SM.champs(
      SM.champ({ id: "fwfile", label: t.fichier, type: "file", hint: SM.esc(M.fichier ? t.choisi(M.fichier.name, Math.round(M.fichier.size / 1024)) : t.fichierX), attrs: { accept: ".suf,.pkg" } }) +
      SM.champ({ id: "fwver", label: t.version, valeur: M.version, hint: SM.esc(t.versionX), attrs: { autocomplete: "off" } }), 0, { style: "margin-top:16px" }) +
      '<div style="margin-top:16px">' + SM.bascule({ id: "fwok", titre: t.confirme, petit: t.confirmeX, actif: M.fwOk, icone: "warn" }) + "</div>" +
      '<div style="margin-top:16px">' + SM.boutons(SM.bouton(t.maj, { id: "fwgo", genre: "danger", icone: "telecharger", desactive: !M.fwOk || !M.fichier || M.occupe })) + "</div>" +
      '<div style="margin-top:16px">' + msg("nfw") + "</div>";
    g += SM.panneau({ col: "c6", icone: "puce", titre: t.e3, corps: fw, id: "p-micro" });
    var running = !!(M.survey && M.survey.running);
    var sv = SM.texte(SM.esc(t.e4X)) + SM.champs(SM.champ({ id: "sdur", label: t.duree, options: t.durees, valeur: M.duree }), 0, { style: "margin-top:16px" }) +
      '<div style="margin-top:16px">' + SM.boutons(SM.bouton(t.demarrer, { id: "sgo", icone: "horloge", desactive: running }) + (running ? SM.bouton(t.arreter, { id: "sstop" }) : "")) + "</div>" +
      '<div style="margin-top:16px" id="sres">' + surveyHtml(t) + "</div>";
    if (M.survey && M.survey.mean) {
      var rxPos = sansTable();
      if (rxPos) {
        var msm = rxPos.msm_station_id;
        var id = M.idStation === undefined ? (Number.isInteger(msm) && msm >= 0 && msm <= 4095 ? String(msm) : "") : M.idStation;
        sv += SM.champs(SM.champ({ id: "sid-position", label: t.idStation, valeur: id, attrs: { inputmode: "numeric", required: "required" } }), 0, { style: "margin-top:16px" });
      }
      sv += SM.champs(SM.champ({ id: "sant", label: t.antenne, type: "number", valeur: M.antenne, attrs: { step: "0.001", min: "0", max: "20", inputmode: "decimal" } }), 0, { style: "margin-top:16px" }) +
        '<div style="margin-top:16px">' + SM.boutons(SM.bouton(t.enregistrerPos, { id: "ssavebtn", genre: "principal", icone: "position" })) + "</div>";
    }
    sv += '<div style="margin-top:16px">' + msg("nsv") + "</div>";
    g += SM.panneau({ col: "c6", icone: "position", titre: t.e4, corps: sv, id: "p-position" });
    h += SM.message("warn", t.suspendue, SM.esc(t.suspendueX)) + '<div role="status" id="mnote">' + (M.m.mnote ? SM.message(M.m.mnote[0], M.m.mnote[1], SM.esc(M.m.mnote[2] || "")) : "") + "</div>";
    return h + SM.grille(g);
  }
  function contenu(lg, d, o) {
    var t = T[lg];
    M.d = d;
    if (!M.token && Array.isArray(d.page.settings && d.page.settings.pipelines) && !recepteurs(d, o).length) {
      return VigieVue.sansRecepteur(lg, t.titre);
    }
    if (!M.token) { return SM.entetePage(t.titre, SM.esc(t.intro), "") + fermee(t, d, o); }
    var droite = SM.pastille("warn", t.enCours) + '<span style="font-family:\'IBM Plex Mono\',ui-monospace,monospace;font-size:12px;color:var(--mut)" id="mleft">' +
      SM.esc(M.reste !== undefined ? t.reste(Math.floor(M.reste / 60), M.reste % 60) : "") + "</span>" +
      SM.bouton(t.prolonger, { id: "mext", icone: "horloge" }) + SM.bouton(t.terminer, { id: "mclose", genre: "principal", icone: "ok" });
    return SM.entetePage(t.titre, SM.esc(t.rx(M.open.pipeline, M.open.label)), droite) + ouverte(t, lg);
  }

  // ---- Actions
  function fini() {
    M.idStation = undefined; M.token = null; M.open = null; M.survey = null; M.fichier = null; M.fwOk = false; clearInterval(M.minuterie); clearInterval(M.sondeur); rx.reset();
  }
  function relire() { if (outils) { outils.rafraichir(); } }
  function sonder() {
    clearInterval(M.minuterie);
    var tic = function () {
      SM.brut("/api/maintenance").then(function (s) {
        var t = T[SM.langue()];
        if (!s.open) { fini(); M.m.mnote = ["warn", "", t.finie]; relire(); return; }
        M.reste = s.remaining_s;
        var l = document.querySelector("[data-lang]:not([hidden]) #mleft");
        if (l) { l.textContent = t.reste(Math.floor(s.remaining_s / 60), s.remaining_s % 60); }
        if (s.flash) {
          M.m.nfw = flashMsg(t, s.flash);
          var z = document.querySelector("[data-lang]:not([hidden]) #nfw");
          if (z) { z.innerHTML = SM.message(M.m.nfw[0], M.m.nfw[1], SM.esc(M.m.nfw[2] || "")); }
          if (s.flash.state !== "running" && M.occupe) { M.occupe = false; rendre(); }
        }
      }, function () { /* station en redémarrage */ });
    };
    tic(); M.minuterie = setInterval(tic, 3000);
  }
  function sonderMesure() {
    SM.brut("/api/setup/survey", { entetes: { "x-setup-code": M.token || "" } }).then(function (s) {
      M.survey = s;
      if (!s.running) { clearInterval(M.sondeur); rendre(); return; }
      var z = document.querySelector("[data-lang]:not([hidden]) #sres");
      // Mise à jour de la zone seule, sauf à l'arrivée de la première moyenne (champ de la hauteur d'antenne).
      var champ = document.querySelector("[data-lang]:not([hidden]) #sant");
      if (z && (champ || !s.mean)) { z.innerHTML = surveyHtml(T[SM.langue()]); } else { rendre(); }
    }, function () { /* La lecture suivante reprend le suivi. */ });
  }
  function ouvrir() {
    var t = T[SM.langue()];
    M.occupe = true; M.m.mnote = ["info", "", t.suspension]; rendre();
    appel("/api/maintenance/open", { pipeline: M.choix }).then(function (r) {
      M.token = r.token; M.open = r; M.reste = r.expires_in_s; M.m = {}; M.occupe = false; rendre(); sonder();
    }, function (e) { M.occupe = false; M.m.mnote = ["err", "", e.message]; rendre(); });
  }
  function brancher(main, d, o) {
    outils = o;
    var $ = function (i) { return main.querySelector("#" + i); };
    var lie = function (i, ev, f) { var e = $(i); if (e) { e.addEventListener(ev, f); } };
    var t = T[SM.langue()];
    if (cible) {
      var section = cible.ouvrir && M.choix && !M.token ? $("mopen") : cible.outil && M.choix && !M.token ? $("apercu-" + cible.outil) : $("mpipe");
      cible = null;
      if (section) {
        VigieVue.montrer(section);
        if (section.tagName === "SECTION") { section.tabIndex = -1; }
        section.focus({ preventScroll: true });
        section.scrollIntoView({ block: "center" });
      }
    }
    lie("mpipe", "change", function (ev) { M.choix = ev.target.value; rendre(); });
    lie("mopen", "click", function () {
      var choix = M.choix;
      Vigie.confirmer(main, t.ouvrirQ(choix), t.ouvrirX, t.ouvrir, function () {
        if (M.choix === choix && !M.occupe && !M.token) { ouvrir(); }
      });
    });
    lie("mclose", "click", function () {
      appel("/api/maintenance/close", { token: M.token }).then(function () { fini(); M.m = { mnote: ["ok", "", T[SM.langue()].terminee] }; setTimeout(relire, 1500); rendre(); },
        function (e) { M.m.mnote = ["err", "", e.message]; rendre(); });
    });
    lie("mext", "click", function () {
      appel("/api/maintenance/extend", { token: M.token }).then(function (r) { if (r && typeof r.expires_in_s === "number") { M.reste = r.expires_in_s; } sonder(); rendre(); },
        function (e) { M.m.mnote = ["err", "", e.message]; rendre(); });
    });
    lie("mdetect", "click", function () {
      M.occupe = true; M.m.ndet = ["info", "", t.ecoute]; rendre();
      appel("/api/setup/detect", M.open.input).then(function (r) {
        if (!r.found) { M.m.ndet = ["warn", t.rien, r.advice || ""]; }
        else {
          M.m.ndet = ["ok", t.trouve, t.detail(r.protocol, r.baud, (r.rtcm_types || []).join(" ")) + (r.advice ? " " + r.advice : "") +
            (r.position ? " " + t.posDispo(r.position_from || "") : "")];
        }
      }, function (e) { M.m.ndet = ["err", "", e.message]; }).then(function () { M.occupe = false; rendre(); });
    });
    rx.brancher(main);
    lie("fwfile", "change", function (ev) { M.fichier = ev.target.files[0] || null; rendre(); });
    lie("fwver", "input", function (ev) { M.version = ev.target.value; });
    lie("fwok", "click", function () { M.fwOk = !M.fwOk; rendre(); });
    lie("fwgo", "click", function () {
      var f = M.fichier;
      if (!f || !M.fwOk) { return; }
      M.occupe = true; M.m.nfw = ["info", "", t.envoi(f.name, Math.round(f.size / 1024))]; rendre();
      f.arrayBuffer().then(function (b) {
        var q = new URLSearchParams({ name: f.name, version: M.version.trim(), confirm: "true" });
        return appel("/api/maintenance/firmware?" + q.toString(), undefined, { brut: b, entetes: { "content-type": "application/octet-stream" } });
      }).then(function (r) { M.fwOk = false; M.m.nfw = ["info", "", t.enCoursRx(r.brand, r.product)]; rendre(); },
        function (e) { M.occupe = false; M.m.nfw = ["err", "", e.message]; rendre(); });
    });
    lie("sdur", "change", function (ev) { M.duree = ev.target.value; });
    lie("sgo", "click", function () {
      appel("/api/setup/survey", { input: M.open.input, seconds: Number(M.duree) }).then(function () {
        M.survey = { running: true, seconds: Number(M.duree), elapsed_s: 0 }; M.m.nsv = null; rendre();
        clearInterval(M.sondeur); M.sondeur = setInterval(sonderMesure, 2000); sonderMesure();
      }, function (e) { M.m.nsv = ["err", "", e.message]; rendre(); });
    });
    lie("sstop", "click", function () { appel("/api/setup/survey", undefined, { methode: "DELETE" }).catch(function () { return null; }).then(sonderMesure); });
    lie("sid-position", "input", function (ev) { M.idStation = ev.target.value; });
    lie("sant", "input", function (ev) { M.antenne = ev.target.value; });
    lie("ssavebtn", "click", function () {
      var s = M.survey;
      if (!s || !s.mean) { return; }
      var a = M.antenne.trim();
      var changement = { op: "position_set", pipeline: M.open.pipeline, lat: s.mean.lat, lon: s.mean.lon, h: s.mean.h,
        frame: "", origin: "", antenna_height_m: a === "" ? null : Number(a) };
      if (sansTable()) {
        var id = $("sid-position").value.trim();
        if (!/^\d+$/.test(id) || Number(id) > 4095) {
          M.m.nsv = ["err", "", t.idStation]; rendre(); $("sid-position").focus(); return;
        }
        changement.station_id = Number(id);
      }
      appel("/api/settings/apply", { change: changement }).then(function (r) {
        fini(); M.m = { mnote: ["ok", "", T[SM.langue()].redemarre(r.what || "")] }; rendre(); setTimeout(relire, 6000);
      }, function (e) { M.m.nsv = ["err", "", e.message]; rendre(); });
    });
  }
  function charger(api) {
    var lire = function (c) { return api(c).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); };
    return Promise.all([lire("/api/settings"), lire("/api/maintenance"), lire("/api/login")])
      .then(function (r) { return { settings: r[0], maint: r[1], login: r[2] }; });
  }
  Vigie.page({ onglet: "systeme.html", sous: "systeme-recepteurs.html", titre: { fr: T.fr.titre, en: T.en.titre }, intervalle: 0,
    charger: charger, contenu: contenu, brancher: brancher });
})();

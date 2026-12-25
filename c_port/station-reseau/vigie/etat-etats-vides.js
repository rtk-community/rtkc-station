// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « État », page « états sans donnée ». Design : dessin
// etat-etats-vides.html (generateur : complements.py page_etats, etats.py carte et catalogue,
// etats_station.py B["etat"]). Chaque graphique et chaque tableau de l'onglet État, avec ses trois
// états sans donnée (vide, désactivé, inconnu), tels que les pages les montrent vraiment
// (VigieEtat.carte, la même fonction). Les textes sont ceux des pages, sans heure inventée (D6) ; à
// côté du nom de chaque bloc, son état réel en ce moment sur cette Station (lu sur les mêmes routes
// que ses pages).
/* global Vigie, VigieEtat */
(function () {
  "use strict";
  var E = VigieEtat, esc = E.esc;

  var T = {
    fr: {
      titre: "État : états sans donnée",
      intro: "Chaque graphique et chaque tableau a trois états sans donnée. Le bloc garde son titre et dit ce qui manque, pourquoi, et quoi faire. Aucun graphique vide n'est dessiné.",
      leg: "Vide : rien encore enregistré. Désactivé : la fonction est coupée dans les réglages. Inconnu : la donnée devrait exister mais n'est pas connue, ce qui n'est pas zéro.",
      maintenant: { donnees: "a des données", vide: "vide", coupe: "désactivé", inconnu: "inconnu" }, enCeMoment: " · en ce moment : ",
      vue: "État › Vue d'ensemble", ciel: "État › Ciel et signal", pos: "État › Position", liaisons: "État › Liaisons", journal: "État › Journal",
      apparaitra: function (q, w) { return q + " apparaîtra ici " + w + "."; },
      reglages: { r1: "Réglages › Récepteur 1", don: "Réglages › Données", sta: "Réglages › Station", app: "Réglages › Appairage" },
      blocs: [
        ["vue", "Bandeau des 24 heures", "clock", "L'état de la diffusion, quart d'heure par quart d'heure,", "après le premier quart d'heure de marche", "historiques", "don", "Le boîtier n'a pas pu relire son historique."],
        ["vue", "Carte du ciel", "antenna", "La position des satellites", "dès les premières mesures du récepteur", "récepteur 1", "r1", "Le récepteur ne dit pas où sont les satellites."],
        ["vue", "Force du signal", "flux", "La force du signal de chaque satellite", "dès les premières mesures du récepteur", "récepteur 1", "r1", "Le récepteur envoie ses mesures sans la force du signal."],
        ["vue", "Position", "pin", "L'écart entre la position mesurée et la référence", "une fois la référence figée", "récepteur 1", "r1", "Le récepteur ne donne plus de position."],
        ["ciel", "Tous les satellites", "list", "La liste des satellites suivis", "dès les premières mesures du récepteur", "récepteur 1", "r1", "Le récepteur ne répond plus."],
        ["pos", "Écart à la référence", "pin", "La courbe de l'écart sur 24 heures", "après une heure de mesures", "historiques", "don", "Trou dans l'historique : le boîtier était éteint."],
        ["pos", "Historique de la référence", "list", "Les références successives", "dès la première référence figée", null, null, "Le fichier des références ne se lit pas."],
        ["liaisons", "Sorties", "cast", "Les sorties de la station (hub, caster, fichiers)", "dès qu'une sortie est déclarée", null, null, "Le service de diffusion ne répond pas à la station."],
        ["liaisons", "Rovers connectés", "user", "Les rovers servis", "au premier rover connecté", "caster de la station", "sta", "Le caster ne dit plus qui est connecté."],
        ["liaisons", "Temps de réponse du hub", "hub", "Le temps de réponse du hub", "après les premières réponses du hub", "liaison au hub", "app", "Le hub ne répond plus."],
        ["journal", "Journal", "list", "Les événements de la station", "au premier événement", null, null, "Le journal ne se lit pas."]
      ]
    },
    en: {
      titre: "Status: no-data states",
      intro: "Every chart and every table has three no-data states. The block keeps its title and says what is missing, why, and what to do. No empty chart is drawn.",
      leg: "Empty: nothing recorded yet. Turned off: the feature is off in the settings. Unknown: the data should exist but is not known, which is not zero.",
      maintenant: { donnees: "has data", vide: "empty", coupe: "turned off", inconnu: "unknown" }, enCeMoment: " · right now: ",
      vue: "Status › Overview", ciel: "Status › Sky and signal", pos: "Status › Position", liaisons: "Status › Links", journal: "Status › Log",
      apparaitra: function (q, w) { return q + " will appear here " + w + "."; },
      reglages: { r1: "Settings › Receiver 1", don: "Settings › Data", sta: "Settings › Station", app: "Settings › Pairing" },
      blocs: [
        ["vue", "24-hour strip", "clock", "The broadcast state, quarter hour by quarter hour,", "after the first quarter hour of running", "history", "don", "The box could not read its history back."],
        ["vue", "Sky plot", "antenna", "The position of the satellites", "as soon as the receiver sends its first measurements", "receiver 1", "r1", "The receiver does not say where the satellites are."],
        ["vue", "Signal strength", "flux", "The signal strength of each satellite", "as soon as the receiver sends its first measurements", "receiver 1", "r1", "The receiver sends its measurements without the signal strength."],
        ["vue", "Position", "pin", "The offset between the measured position and the reference", "once the reference is fixed", "receiver 1", "r1", "The receiver no longer gives a position."],
        ["ciel", "All satellites", "list", "The list of tracked satellites", "as soon as the receiver sends its first measurements", "receiver 1", "r1", "The receiver no longer answers."],
        ["pos", "Offset from the reference", "pin", "The 24-hour offset curve", "after one hour of measurements", "history", "don", "Gap in the history: the box was off."],
        ["pos", "Reference history", "list", "The successive references", "as soon as the first reference is fixed", null, null, "The reference file cannot be read."],
        ["liaisons", "Outputs", "cast", "The station outputs (hub, caster, files)", "as soon as an output is declared", null, null, "The broadcast service does not answer the station."],
        ["liaisons", "Connected rovers", "user", "The rovers served", "when the first rover connects", "station caster", "sta", "The caster no longer says who is connected."],
        ["liaisons", "Hub response time", "hub", "The hub response time", "after the first answers from the hub", "hub link", "app", "The hub no longer answers."],
        ["journal", "Log", "list", "The station events", "at the first event", null, null, "The log cannot be read."]
      ]
    }
  };
  var PAGES = { r1: "reglages.html", don: "reglages-donnees.html", sta: "reglages-station.html", app: "reglages-appairage.html" };

  function charger(api) {
    var lire = function (c) { return api(c).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); };
    return Promise.all([lire("/api/vigie/24h"), lire("/api/position"), lire("/api/pilier/history"), lire("/api/vigie/references"), lire("/api/vigie/rovers"),
      lire("/api/hub/history"), lire("/api/journal/etats")])
      .then(function (r) { return { j24: r[0], position: r[1], pilierH: r[2], refs: r[3], rovers: r[4], hubH: r[5], journal: r[6] }; });
  }

  // État réel de chaque bloc en ce moment (même règle que sa page), pour le premier récepteur.
  function etats(d, o) {
    var pg = d.page || {}, st = d.status || {}, p = E.chaines(d, o)[0] || {}, ss = E.sats(p);
    var tab = function (x) { return x && Array.isArray(x.points) ? x.points : null; };
    var pts = function (x, f) { var l = tab(x); return l === null ? "inconnu" : x.enabled === false ? "coupe" : l.filter(f || function () { return true; }).length ? "donnees" : "vide"; };
    var pos = pg.position && Array.isArray(pg.position.pipelines) ? pg.position.pipelines.filter(function (x) { return x.id === p.id; })[0] : null;
    var hub = st.hub || (Array.isArray(st.hubs) ? st.hubs[0] : null);
    var outs = Array.isArray(p.outputs) ? p.outputs : null;
    var rv = pg.rovers;
    var refs = pg.refs && Array.isArray(pg.refs.entries) ? pg.refs.entries.filter(function (x) { return x.chain === p.id; }) : null;
    var j = pg.journal && Array.isArray(pg.journal.entries) ? pg.journal.entries : null;
    return [
      pts(pg.j24, function (x) { return x.chain === p.id; }),
      !ss.length ? "vide" : ss.some(function (s) { return s.az !== null && s.el !== null; }) ? "donnees" : "inconnu",
      !ss.length ? "vide" : ss.some(function (s) { return s.used; }) ? "donnees" : "inconnu",
      !pos ? "inconnu" : pos.declared ? "donnees" : "vide",
      !ss.length ? "vide" : "donnees",
      pts(pg.pilierH, function (x) { return x.chain === p.id && x.src === "pilier"; }),
      refs === null ? "inconnu" : refs.length ? "donnees" : "vide",
      outs === null ? "inconnu" : outs.length ? "donnees" : "vide",
      !rv || rv.known === false ? "inconnu" : !rv.local_casters ? "coupe" : rv.rovers.length ? "donnees" : "vide",
      !hub ? "coupe" : pts(pg.hubH),
      j === null ? "inconnu" : j.length ? "donnees" : "vide"
    ];
  }

  function contenu(lg, d, o) {
    var t = T[lg], ici = etats(d, o);
    var html = E.pageHead(t.titre, t.intro, "") + "\n" + '<p style="margin:0;font-size:13px;color:var(--mut);max-width:90ch">' + esc(t.leg) + "</p>\n";
    html += t.blocs.map(function (b, k) {
      var bloc = { icone: b[2], titre: b[1], vide: t.apparaitra(b[3], b[4]), fonction: b[5], reglage: b[5] ? [t.reglages[b[6]], o.adresse(PAGES[b[6]])] : null, raison: b[7] };
      return '<div class="cath"><h2>' + esc(b[1]) + "</h2><span>" + esc(t[b[0]] + t.enCeMoment + t.maintenant[ici[k]]) + "</span></div>" +
        '<div class="cat">' + ["vide", "coupe", "inconnu"].map(function (e) { return E.carte(lg, bloc, e, "etat-etats-vides.html").html; }).join("") + "</div>";
    }).join("\n");
    return E.finir(html);
  }

  Vigie.page({ onglet: "accueil.html", sous: "etat-etats-vides.html", titre: { fr: "États sans donnée", en: "No-data states" }, intervalle: 15000,
    charger: charger, contenu: contenu });
})();

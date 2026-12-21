// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Diagnostics », page « États sans donnée ». Design :
// dessin diagnostics-etats-vides.html (generateur/ complements.py, page_etats ; etats_station.py,
// blocs « diagnostics »). C'est le catalogue des trois états sans donnée (vide, désactivé, inconnu)
// de chaque bloc des pages Diagnostics, avec les textes que la Station affiche réellement dans ces
// pages (diagnostics-commun.js, BLOCS) : aucune valeur inventée. Les blocs « Tests », « Matériel et
// stockage » et « Messages » ne dépendent d'aucun réglage : leur état « désactivé » le dit au lieu
// d'un lien vers un réglage qui n'existe pas. <!-- vigie:ajouts --> : l'état réel de chaque bloc sur
// cette Station, maintenant, lu dans GET /api/diagnostics, /api/hub/history, /api/diagnostics/logs,
// /api/vigie/settings et /api/vigie/access (mot de passe de la Station).
/* global Vigie, VigieDiag */
(function () {
  "use strict";
  var V = VigieDiag, esc = V.esc;
  var ORDRE = ["tests", "hub", "materiel", "messages", "acces"];
  var T = {
    fr: {
      titre: "Diagnostics : états sans donnée",
      intro: "Chaque graphique et chaque tableau a trois états sans donnée. Le bloc garde son titre et dit ce qui manque, pourquoi, et quoi faire. Aucun graphique vide n'est dessiné.",
      leg: "Vide : rien encore enregistré. Désactivé : la fonction est coupée dans les réglages. Inconnu : la donnée devrait exister mais n'est pas connue, ce qui n'est pas zéro.",
      maint: "Sur cette Station, maintenant", maintMeta: "état réel de chaque bloc",
      cols: ["Bloc", "Page", "État"], donnees: "Données présentes", ouvrir: "Ouvrir",
      etats: { vide: "Vide", coupe: "Désactivé", inconnu: "Inconnu", login: "Mot de passe demandé" }
    },
    en: {
      titre: "Diagnostics: states without data",
      intro: "Every chart and every table has three states without data. The block keeps its title and says what is missing, why, and what to do. No empty chart is drawn.",
      leg: "Empty: nothing recorded yet. Turned off: the feature is off in the settings. Unknown: the data should exist but is not known, which is not zero.",
      maint: "On this Station, now", maintMeta: "actual state of each block",
      cols: ["Block", "Page", "Status"], donnees: "Data present", ouvrir: "Open",
      etats: { vide: "Empty", coupe: "Turned off", inconnu: "Unknown", login: "Password needed" }
    }
  };
  var PAGES = { tests: "diagnostics-reseau.html", hub: "diagnostics-reseau.html", materiel: "diagnostics-machine.html",
    messages: "diagnostics-journaux.html", acces: "diagnostics-acces.html" };

  function brut(chemin) {
    return fetch(chemin, { credentials: "same-origin", cache: "no-store", headers: { accept: "application/json" } })
      .then(function (r) {
        return r.text().then(function (t) {
          var j = null;
          try { j = t ? JSON.parse(t) : null; } catch (e) { j = null; }
          if ((r.status === 502 || r.status === 503 || r.status === 504) && !(j && typeof j.code === "string")) { throw new Vigie.Muet(r.status); }
          return { code: r.status, j: r.ok ? j : null };
        });
      }, function () { throw new Vigie.Muet(0); });
  }
  function charger() {
    return Promise.all([brut("/api/diagnostics"), brut("/api/hub/history"), brut("/api/diagnostics/logs?source=station&n=1"),
      brut("/api/vigie/settings"), brut("/api/vigie/access?days=30")])
      .then(function (r) { return { diag: r[0], hubH: r[1], logs: r[2], reglages: r[3], acces: r[4] }; });
  }

  // État réel d'un bloc : "donnees", "vide", "coupe", "inconnu" ou "login".
  function etat(cle, d) {
    var p = d.page || {}, st = d.status || {}, r = p.diag && p.diag.j, x;
    if (cle === "tests") {
      if (!r || !r.network) { return "inconnu"; }
      return (Array.isArray(r.network.checks) && r.network.checks.length) || (Array.isArray(r.network.probes) && r.network.probes.length) ? "donnees" : "vide";
    }
    if (cle === "hub") {
      if (!(st.hub || (Array.isArray(st.hubs) && st.hubs.length))) { return "coupe"; }
      x = p.hubH && p.hubH.j;
      if (!x || !Array.isArray(x.points)) { return "inconnu"; }
      return x.points.length ? "donnees" : "vide";
    }
    if (cle === "materiel") {
      if (!r || !r.host) { return "inconnu"; }
      return Array.isArray(r.host.checks) && r.host.checks.length ? "donnees" : "vide";
    }
    if (cle === "messages") {
      x = p.logs && p.logs.j;
      if (!x || x.available === false || !Array.isArray(x.lines)) { return "inconnu"; }
      return x.lines.length ? "donnees" : "vide";
    }
    x = p.reglages && p.reglages.j;
    if (x && x.journal_acces === false) { return "coupe"; }
    if (p.acces && p.acces.code === 401) { return "login"; }
    x = p.acces && p.acces.j;
    if (!x || !Array.isArray(x.entries)) { return "inconnu"; }
    if (x.enabled === false) { return "coupe"; }
    return x.entries.length ? "donnees" : "vide";
  }

  function contenu(lg, d, o) {
    var x = T[lg];
    var h = V.pageHead(x.titre, x.intro, "") + '<p style="margin:0;font-size:13px;color:var(--mut);max-width:90ch">' + esc(x.leg) + "</p>";
    ORDRE.forEach(function (cle) {
      var b = V.BLOCS[cle];
      h += '<div class="cath"><h2>' + esc(b.titre[lg]) + "</h2><span>" + esc(b.ou[lg]) + "</span></div>" +
        '<div class="cat">' + ["vide", "coupe", "inconnu"].map(function (e) { return V.carte(cle, e, lg, o, null, o.adresse("diagnostics-etats-vides.html")); }).join("") + "</div>";
    });
    var rows = ORDRE.map(function (cle) {
      var e = etat(cle, d), b = V.BLOCS[cle];
      var chip = e === "donnees" ? V.chipc("ok", x.donnees) : e === "inconnu" ? V.chipc("unk", x.etats.inconnu) : V.chipc("mut", x.etats[e]);
      return "<tr><td>" + esc(b.titre[lg]) + '</td><td><a href="' + esc(o.adresse(PAGES[cle])) + '">' + esc(b.ou[lg]) + "</a></td><td>" + chip + "</td></tr>";
    });
    var aj = '<div class="g">' + V.card("list", x.maint, x.maintMeta, V.tbl(x.cols, rows, 420), "c12") + "</div>";
    return V.fin(h) + "\n<!-- vigie:ajouts -->\n" + V.fin(aj);
  }

  function brancher(main, d, o) { if (main) { V.brancherRelance(main, o); } }

  Vigie.page({ onglet: "diagnostics.html", sous: "diagnostics-etats-vides.html", titre: { fr: "Diagnostics", en: "Diagnostics" }, intervalle: 30000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

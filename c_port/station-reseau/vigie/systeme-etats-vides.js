// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Système », page « États sans donnée ».
// C'est le catalogue des trois états sans donnée (vide, désactivé, inconnu) des six blocs des pages Système qui en ont, avec les textes que la Station affiche
// réellement dans ces pages (systeme-commun.js, BLOCS) : aucune valeur inventée. Un état qui n'existe
// pas sur la Station le dit avec sa raison : « Jamais vide » (Le boîtier, Composants : rien n'est à
// attendre), « Ne peut pas être désactivé » (aucun bloc Système ne dépend d'un réglage).
// <!-- vigie:ajouts --> : l'état réel de chaque bloc sur cette Station, maintenant, lu dans
// GET /api/monitor, /api/diagnostics, /api/system, /api/vigie/maj, /api/settings et /api/backup.
/* global Vigie, VigieSys */
(function () {
  "use strict";
  var S = VigieSys, esc = S.esc;
  var T = {
    fr: {
      titre: "Système : états sans donnée",
      intro: "Chaque graphique et chaque tableau a trois états sans donnée. Le bloc garde son titre et dit ce qui manque, pourquoi, et quoi faire. Aucun graphique vide n'est dessiné.",
      leg: "Vide : rien encore enregistré. Désactivé : la fonction est coupée dans les réglages. Inconnu : la donnée devrait exister mais n'est pas connue, ce qui n'est pas zéro.",
      maint: "Sur cette Station, maintenant", maintMeta: "état réel de chaque bloc",
      cols: ["Bloc", "Page", "État"], donnees: "Données présentes",
      etats: { vide: "Vide", inconnu: "Inconnu" }
    },
    en: {
      titre: "System: no-data states",
      intro: "Every chart and every table has three no-data states. The block keeps its title and says what is missing, why, and what to do. No empty chart is drawn.",
      leg: "Empty: nothing recorded yet. Turned off: the feature is off in the settings. Unknown: the data should exist but is not known, which is not zero.",
      maint: "On this Station, now", maintMeta: "actual state of each block",
      cols: ["Block", "Page", "Status"], donnees: "Data present",
      etats: { vide: "Empty", inconnu: "Unknown" }
    }
  };

  function lire(api, chemin) { return api(chemin).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); }
  function charger(api) {
    return Promise.all([lire(api, "/api/monitor"), lire(api, "/api/diagnostics"), lire(api, "/api/system"), lire(api, "/api/vigie/maj"),
      lire(api, "/api/settings"), lire(api, "/api/backup")])
      .then(function (r) { return { mon: r[0], diag: r[1], sys: r[2], hist: r[3], cfg: r[4], bak: r[5] }; });
  }

  function contenu(lg, d, o) {
    var x = T[lg], p = d.page || {}, ici = o.adresse("systeme-etats-vides.html");
    var h = S.pageHead(x.titre, x.intro, "") + '<p style="margin:0;font-size:13px;color:var(--mut);max-width:90ch">' + esc(x.leg) + "</p>";
    S.ORDRE.forEach(function (cle) {
      var b = S.BLOCS[cle];
      h += '<div class="cath"><h2>' + esc(b.titre[lg]) + "</h2><span>" + esc(b.ou[lg]) + "</span></div>" +
        '<div class="cat">' + ["vide", "coupe", "inconnu"].map(function (e) { return S.bloc(cle, e, lg, ici, ""); }).join("") + "</div>";
    });
    var rows = S.ORDRE.map(function (cle) {
      var e = S.etatBloc(cle, p), b = S.BLOCS[cle];
      var chip = e === "donnees" ? S.chipc("ok", x.donnees) : e === "inconnu" ? S.chipc("unk", x.etats.inconnu) : S.chipc("mut", x.etats.vide);
      return "<tr><td>" + esc(b.titre[lg]) + '</td><td><a href="' + esc(o.adresse(b.page)) + '">' + esc(b.ou[lg]) + "</a></td><td>" + chip + "</td></tr>";
    });
    var aj = '<div class="g">' + S.card("list", x.maint, x.maintMeta, S.tbl(x.cols, rows, 420), "c12") + "</div>";
    return S.inks(S.svgvars(h)) + "\n<!-- vigie:ajouts -->\n" + S.inks(S.svgvars(aj));
  }

  Vigie.page({ onglet: "systeme.html", sous: "systeme-etats-vides.html", titre: { fr: "Système", en: "System" }, intervalle: 30000, injoignable: false,
    charger: charger, contenu: contenu });
})();

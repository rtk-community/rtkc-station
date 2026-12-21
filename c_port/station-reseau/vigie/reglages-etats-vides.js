// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : catalogue des états sans donnée des réglages. Design : dessin
// reglages-etats-vides.html. Le bloc « Récepteurs et hub » (page Réglages › Appairage) a trois
// états sans donnée ; chaque carte montre l'état tel que la Station l'affiche (mêmes textes que la
// page, VR.blocVide), sans valeur inventée. La partie ajoutée dit l'état actuel du bloc sur cette
// station (/api/settings, /api/vigie/reglages).
/* global Vigie, VR */
(function () {
  "use strict";
  var esc = VR.esc;
  var T = {
    fr: {
      h1: "Réglages : états sans donnée", sous: "Chaque graphique et chaque tableau a trois états sans donnée. Le bloc garde son titre et dit ce qui manque, pourquoi, et quoi faire. Aucun graphique vide n'est dessiné.",
      note: "Vide : rien encore enregistré. Désactivé : la fonction est coupée dans les réglages. Inconnu : la donnée devrait exister mais n'est pas connue, ce qui n'est pas zéro.",
      lieu: "Réglages › Appairage", actuel: "Sur cette station, maintenant", avec: "Le bloc a des données : il montre les récepteurs et leur liaison au hub.",
      est: function (e) { return "Le bloc est dans l'état « " + e + " »."; }, ouvrir: "Ouvrir Réglages › Appairage"
    },
    en: {
      h1: "Settings: states without data", sous: "Every chart and every table has three states without data. The block keeps its title and says what is missing, why, and what to do. No empty chart is drawn.",
      note: "Empty: nothing recorded yet. Off: the feature is turned off in the settings. Unknown: the data should exist but is not known, which is not zero.",
      lieu: "Settings › Pairing", actuel: "On this station, now", avec: "The block has data: it shows the receivers and their hub link.",
      est: function (e) { return "The block is in the “" + e + "” state."; }, ouvrir: "Open Settings › Pairing"
    }
  };
  function contenu(lg, d) {
    var t = T[lg], v = VR.VIDES[lg], e = VR.etatHub(d.page.set, d.page.rgErreur);
    var cartes = ["vide", "eteint", "inconnu"].map(function (k) { return VR.blocVide(k, lg, k === e ? d.page.rgErreur : null, "reglages-etats-vides.html"); }).join("");
    var page = VR.ph(t.h1, t.sous, "") + VR.p(t.note, "margin:0;font-size:13px;color:var(--mut);max-width:90ch") +
      '<div class="cath"><h2>' + esc(v.titre) + "</h2><span>" + esc(t.lieu) + '</span></div><div class="cat">' + cartes + "</div>";
    var aj = '<div class="g">' + VR.card("c12", VR.panelHead("link", t.actuel) + VR.p(e ? t.est(v[e]) : t.avec, "margin:0;font-size:14px;color:var(--ink2);line-height:1.55") +
      '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:14px"><a class="va" href="reglages-appairage.html" style="display:inline-flex;align-items:center;gap:8px;min-height:44px;padding:0 14px;border-radius:10px;border:1px solid var(--line);font:600 13.5px \'IBM Plex Sans\',sans-serif;color:var(--ink)">' +
      VR.ico("sliders", 16) + "<span>" + esc(t.ouvrir) + "</span></a></div>") + "</div>";
    return page + "\n<!-- vigie:ajouts -->\n" + aj;
  }
  Vigie.page({
    onglet: "reglages.html", sous: "", titre: { fr: "Réglages", en: "Settings" }, intervalle: 0,
    charger: function (api) {
      return Promise.all([api("/api/settings"), api("/api/vigie/reglages").then(function () { return null; }, function (x) {
        if (x instanceof Vigie.Muet) { throw x; }
        return x.message || x.code || String(x.statut || "?");
      })]).then(function (r) { return { set: r[0], rgErreur: r[1] }; });
    },
    contenu: contenu, brancher: function () { /* rien à brancher : liens simples */ }
  });
})();

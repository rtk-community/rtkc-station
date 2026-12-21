// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Diagnostics », sous-onglet « Récepteurs ». Design : dessin
// diagnostics-recepteurs.html (generateur/subpages.py, diag_recepteurs) : une carte par récepteur,
// chaque vérification de la Station. Données : GET /api/diagnostics (receivers[] : vérifications,
// événements, liaison USB), GET /api/vigie (nom réglé et modèle annoncé de chaque récepteur).
// « Relancer le bilan » : POST /api/diagnostics/run. Fonctions sans dessin, après <!-- vigie:ajouts
// --> : cause probable et « à vérifier » de chaque vérification qui ne va pas, événements de chaque
// récepteur, appareil USB.
/* global Vigie, VigieDiag */
(function () {
  "use strict";
  var V = VigieDiag, esc = V.esc;
  var T = {
    fr: {
      titre: "Diagnostics des récepteurs",
      intro: function (s) { return "Les vérifications faites sur chaque récepteur, toutes les " + s + " s."; },
      sansModele: "matériel non annoncé (1033)", aucun: "Aucun récepteur déclaré dans les réglages de la Station.",
      causes: "Causes probables et vérifications", causesMeta: function (n) { return n ? n + " à regarder" : "rien à regarder"; },
      rienAVoir: "Aucune vérification ne demande d'attention.", cause: function (c) { return "Cause probable : " + c; },
      evenements: "Événements des récepteurs", evVide: "Aucun événement noté depuis le démarrage.",
      usb: function (p, n) { return "USB " + p + (n ? " (" + n + ")" : ""); }, rx: function (k, l) { return k + " · " + l; },
      osnma: "Authentification Galileo (OSNMA)", osnmaTxt: "L’état d’authentification que le récepteur calcule lui-même, ses réglages et le blocage en option. Désactivé par défaut.",
      osnmaLien: "Ouvrir la page OSNMA"
    },
    en: {
      titre: "Receiver diagnostics",
      intro: function (s) { return "The checks run on each receiver, every " + s + " s."; },
      sansModele: "hardware not announced (1033)", aucun: "No receiver declared in the Station settings.",
      causes: "Likely causes and checks", causesMeta: function (n) { return n ? n + " to look at" : "nothing to look at"; },
      rienAVoir: "No check needs attention.", cause: function (c) { return "Likely cause: " + c; },
      evenements: "Receiver events", evVide: "No event noted since start.",
      usb: function (p, n) { return "USB " + p + (n ? " (" + n + ")" : ""); }, rx: function (k, l) { return k + " · " + l; },
      osnma: "Galileo authentication (OSNMA)", osnmaTxt: "The authentication state the receiver computes itself, its settings and the optional blocking. Off by default.",
      osnmaLien: "Open the OSNMA page"
    }
  };

  function charger(api) {
    return V.lireSans401(api, "/api/diagnostics").then(function (r) { return { diag: r }; });
  }

  function contenu(lg, d, o) {
    var x = T[lg], t = V.TXT[lg], r = V.rapport(d), rs = V.recepteurs(d, o);
    var head = V.pageHead(x.titre, r && r.at_utc ? x.intro(r.step_s || 30) : t.premier, V.btn(t.relancer, "retry", " data-relancer"));
    var cartes = rs.map(function (rx, k) {
      var n = V.nomRx(d, o, rx.id);
      var corps = V.trier(Array.isArray(rx.checks) ? rx.checks : []).map(function (c) { return V.ligne(c, lg, null, false); }).join("");
      return V.card("antenna", x.rx(k + 1, n.label || rx.label || rx.id), n.modele || x.sansModele, corps, "c4");
    }).join("");
    if (!rs.length) { cartes = V.card("antenna", t.onglet, "", V.check("mut", r && r.at_utc ? x.aucun : t.premier, "", null, t.quoi), "c4"); }
    return V.fin(head + '<div class="g">' + cartes + "</div>") + "\n<!-- vigie:ajouts -->\n" + V.fin(ajouts(lg, d, o, rs));
  }

  function ajouts(lg, d, o, rs) {
    var x = T[lg], t = V.TXT[lg], causes = "", evs = "", n = 0;
    rs.forEach(function (rx, k) {
      var nom = x.rx(k + 1, V.nomRx(d, o, rx.id).label || rx.id);
      (Array.isArray(rx.checks) ? rx.checks : []).forEach(function (c) {
        var lv = V.niveau(c.level);
        if (lv !== "warn" && lv !== "err") { return; }
        n++;
        causes += V.check(lv, nom + " · " + V.titre(c, lg), (c.cause ? x.cause(c.cause) : String(c.detail || "")),
          Array.isArray(c.check) ? c.check.map(String) : null, t.quoi);
      });
      var usb = rx.usb ? x.usb(rx.usb.port || "", rx.usb.product || "") : "";
      (Array.isArray(rx.events) ? rx.events : []).forEach(function (e) {
        var ms = typeof e.at_ms === "number" ? e.at_ms : null;
        evs += V.check("mut", nom + (ms !== null ? " · " + V.quand(ms, lg) : ""), String(e.text || "") + (usb ? " · " + usb : ""), null, t.quoi);
      });
    });
    return '<div class="g">' + V.card("search", x.causes, x.causesMeta(n), causes || V.check("ok", x.rienAVoir, "", null, t.quoi), "c6") +
      V.card("list", x.evenements, "", evs || '<p style="margin:0;font-size:13px;color:var(--ink2)">' + esc(x.evVide) + "</p>", "c6") +
      V.card("lock", x.osnma, "", '<p style="margin:0 0 14px;font-size:14px;line-height:1.55;color:var(--ink2)">' + esc(x.osnmaTxt) + "</p>" +
        V.lienBtn(x.osnmaLien, o.adresse("osnma.html"), "lock"), "c12") + "</div>";
  }

  function brancher(main, d, o) { if (main) { V.brancherRelance(main, o); } }

  Vigie.page({ onglet: "diagnostics.html", sous: "diagnostics-recepteurs.html", titre: { fr: "Diagnostics", en: "Diagnostics" }, intervalle: 10000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

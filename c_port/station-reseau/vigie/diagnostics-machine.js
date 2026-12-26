// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Diagnostics », sous-onglet « Micro-ordinateur ». Design :
// dessin diagnostics-machine.html (generateur/subpages.py, diag_machine) ; état sans donnée :
// diagnostics-etats-vides.html (bloc « Matériel et stockage »). Données : GET /api/diagnostics (host :
// vérifications du boîtier, appareils USB, disques, noyau, démarrages). « Relancer le bilan » : POST
// /api/diagnostics/run. Fonctions sans dessin, après <!-- vigie:ajouts --> : appareils USB,
// disques, journal du noyau par catégorie, démarrages.
/* global Vigie, VigieDiag */
var VigieMateriel = (function () {
  "use strict";
  var V = VigieDiag, esc = V.esc;
  var T = {
    fr: {
      titre: "Diagnostics du micro-ordinateur", intro: "Santé du boîtier lui-même : chaleur, alimentation, mémoire, disques.",
      materiel: "Matériel", stockage: "Stockage",
      usb: function (n) { return "Appareils USB (" + n + ")"; }, usbCols: ["Port", "Appareil", "Type", "Identifiant", "Vitesse", "Pilotes"],
      disques: function (n) { return "Disques (" + n + ")"; }, dCols: ["Disque", "Modèle", "Type", "Taille", "Monté sur"], nonMonte: "non monté",
      noyau: function (s) { return "Noyau depuis le démarrage" + (s ? " (" + s + ")" : ""); }, kCols: ["Catégorie", "Lignes", "Dernière", "Texte"], rien: "rien de notable",
      demarrages: "Démarrages", bCols: ["Démarré le", "Vu en marche jusqu'au", "Fin"], enCours: "en cours",
      go: function (b) { return Vigie.nombre(b / 1e9, "fr", 0) + " Go"; }, mbps: function (n) { return n + " Mb/s"; }
    },
    en: {
      titre: "Computer diagnostics", intro: "Health of the unit itself: heat, power, memory, disks.",
      materiel: "Hardware", stockage: "Storage",
      usb: function (n) { return "USB devices (" + n + ")"; }, usbCols: ["Port", "Device", "Type", "ID", "Speed", "Drivers"],
      disques: function (n) { return "Disks (" + n + ")"; }, dCols: ["Disk", "Model", "Type", "Size", "Mounted on"], nonMonte: "not mounted",
      noyau: function (s) { return "Kernel since boot" + (s ? " (" + s + ")" : ""); }, kCols: ["Category", "Lines", "Last", "Text"], rien: "nothing notable",
      demarrages: "Boots", bCols: ["Started on", "Seen running until", "End"], enCours: "current",
      go: function (b) { return Vigie.nombre(b / 1e9, "en", 0) + " GB"; }, mbps: function (n) { return n + " Mb/s"; }
    }
  };

  function charger(api) {
    return V.lireSans401(api, "/api/diagnostics").then(function (r) { return { diag: r }; });
  }
  function stockage(c) { return /disk/.test(String(c.key || "")); }

  function contenu(lg, d, o, integre) {
    var x = T[lg], t = V.TXT[lg], r = V.rapport(d);
    var head = V.pageHead(x.titre, x.intro, V.btn(t.relancer, "retry", " data-relancer"));
    if (integre) head = '<div id="materiel" class="rubrique" tabindex="-1"><div><h2>' +
      esc(x.titre) + '</h2><p>' + esc(x.intro) + '</p></div>' + V.btn(t.relancer, "retry", " data-relancer") + "</div>";
    var corps;
    if (!r) { corps = '<div class="c12">' + V.carte("materiel", "inconnu", lg, o) + "</div>"; }
    else if (!r.at_utc || !r.host || !Array.isArray(r.host.checks)) { corps = '<div class="c12">' + V.carte("materiel", "vide", lg, o) + "</div>"; }
    else {
      var cs = r.host.checks, m = V.trier(cs.filter(function (c) { return !stockage(c); })), s = V.trier(cs.filter(stockage));
      var ligne = function (c) { return V.ligne(c, lg, null, false); };
      corps = V.card("chip", x.materiel, t.verifs(m.length), m.map(ligne).join(""), "c6") + V.card("disk", x.stockage, t.verifs(s.length), s.map(ligne).join(""), "c6");
    }
    return V.fin(head + '<div class="g">' + corps + "</div>") + "\n<!-- vigie:ajouts -->\n" + V.fin(ajouts(lg, r && r.host));
  }

  function ajouts(lg, h) {
    var x = T[lg];
    h = h || {};
    var quand = function (ms) { return typeof ms === "number" ? V.quand(ms, lg) : "—"; };
    var vide = function (n) { return '<tr><td colspan="' + n + '">—</td></tr>'; };
    var usb = (h.usb || []).map(function (u) {
      return "<tr><td>" + esc(u.port) + "</td><td>" + esc(u.name || "—") + "</td><td>" + esc(u.kind) + '</td><td class="m">' + esc(u.id) + "</td><td>" +
        esc(u.speed_mbps ? x.mbps(u.speed_mbps) : "—") + "</td><td>" + esc((u.drivers || []).join(", ") || "—") + ((u.disks || []).length ? " → " + esc(u.disks.join(", ")) : "") + "</td></tr>";
    });
    var dis = (h.disks || []).map(function (k) {
      return '<tr><td class="m">' + esc(k.device) + "</td><td>" + esc(k.model || "—") + "</td><td>" + esc(k.kind + (k.usb ? " (USB)" : "")) + "</td><td>" +
        esc(k.size_bytes ? x.go(k.size_bytes) : "—") + "</td><td>" + esc((k.volumes || []).map(function (v) { return v.mount; }).join(", ") || x.nonMonte) + "</td></tr>";
    });
    var ker = (h.kernel || []).map(function (k) {
      return "<tr><td>" + esc(k.label) + '</td><td class="m">' + esc(k.count) + "</td><td>" + esc(quand(k.last_ms)) + "</td><td>" + esc(k.last) + "</td></tr>";
    });
    var boots = (h.boots || []).map(function (b) {
      return "<tr><td>" + esc(quand(b.started_ms)) + "</td><td>" + esc(quand(b.last_seen_ms)) + "</td><td>" + esc(b.end || x.enCours) + "</td></tr>";
    });
    return '<div class="g">' +
      V.card("chip", x.usb((h.usb || []).length), "", V.tbl(x.usbCols, usb.length ? usb : [vide(6)], 640), "c12") +
      V.card("disk", x.disques((h.disks || []).length), "", V.tbl(x.dCols, dis.length ? dis : [vide(5)], 560), "c12") +
      V.card("list", x.noyau(h.kernel_source || ""), "", V.tbl(x.kCols, ker.length ? ker : ['<tr><td colspan="4">' + esc(x.rien) + "</td></tr>"], 560), "c6") +
      V.card("clock", x.demarrages, "", V.tbl(x.bCols, boots.length ? boots : [vide(3)], 420), "c6") + "</div>";
  }

  function brancher(main, d, o) { if (main) { V.brancherRelance(main, o); } }

  if (!document.querySelector('script[src="systeme.js"]')) Vigie.page({ onglet: "diagnostics.html", sous: "diagnostics-machine.html", titre: { fr: "Diagnostics", en: "Diagnostics" }, intervalle: 10000,
    charger: charger, contenu: contenu, brancher: brancher });
  return { contenu: contenu, brancher: brancher };
})();

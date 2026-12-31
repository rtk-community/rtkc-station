// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Diagnostics », sous-onglet « Réseau ». Design : dessin
// diagnostics-reseau.html (generateur/subpages.py, diag_reseau) ; états sans donnée :
// diagnostics-etats-vides.html (blocs « Tests » et « Réponse du hub »). Données : GET /api/diagnostics
// (network : vérifications, essais de connexion aux casters, interfaces, sauts d'horloge), GET
// /api/hub/history (temps de réponse du hub, 24 heures), GET /api/status (hub réglé). « Lancer un test
// complet » : POST /api/diagnostics/run (bilan et essais de connexion tout de suite). Ancienne
// interface gardée après <!-- vigie:ajouts --> : interfaces, essais de connexion (nom et TCP), sauts
// d'horloge.
/* global Vigie, VigieDiag */
(function () {
  "use strict";
  var V = VigieDiag, esc = V.esc;
  var T = {
    fr: {
      titre: "Diagnostics du réseau", intro: "Les vérifications de la connexion Internet, du hub et des casters.",
      tests: "Tests", passage: function (h) { return "dernier passage à " + h; },
      cols: ["Test", "Cible", "Résultat", "État"], caster: function (n) { return "Caster " + n; },
      ms: function (n) { return n + " ms"; }, aucunCaster: "aucun caster configuré",
      bilan: "Bilan de liaison",
      portee: "Le test TCP vérifie l’accès au port du caster. Il ne vérifie ni le point de montage ni la transmission des corrections.",
      liaisons: "Voir les écritures RTCM par sortie",
      hub: "Réponse du hub", hubMeta: "ms, 24 heures", hubNom: "Hub", hubAria: "Temps de réponse du hub sur 24 heures",
      hubTxt: function (h, u, f) {
        return (h !== null ? "Dernière réponse en " + h + " ms" : "Pas de réponse récente") + (u !== null ? ", " + u + " ms d'habitude" : "") + "." +
          (f ? " " + f + " essai" + (f > 1 ? "s" : "") + " sans réponse sur 24 heures." : " Aucun essai sans réponse sur 24 heures.");
      },
      inc: "Le hub n'a pas encore répondu.",
      interfaces: "Interfaces et essais de connexion", ifCols: ["Interface", "État", "Adresses"], wifi: " (Wi-Fi)", actif: "active", inactif: "inactive",
      prCols: ["Caster", "Adresse", "Nom (DNS)", "Connexion TCP"],
      essai: "Essai toutes les minutes : ouverture d'une connexion TCP, aussitôt refermée ; aucun identifiant n'est envoyé.",
      sauts: "Sauts d'horloge", sautsVide: "Aucun saut de l'heure de la station depuis le démarrage."
    },
    en: {
      titre: "Network diagnostics", intro: "Checks of the Internet connection, the hub and the casters.",
      tests: "Tests", passage: function (h) { return "last run at " + h; },
      cols: ["Test", "Target", "Result", "Status"], caster: function (n) { return "Caster " + n; },
      ms: function (n) { return n + " ms"; }, aucunCaster: "no caster configured",
      bilan: "Link summary",
      portee: "The TCP test checks whether the caster port is reachable. It does not check the mountpoint or the flow of corrections.",
      liaisons: "View RTCM writes by output",
      hub: "Hub response", hubMeta: "ms, 24 hours", hubNom: "Hub", hubAria: "Hub response time over 24 hours",
      hubTxt: function (h, u, f) {
        return (h !== null ? "Last answer in " + h + " ms" : "No recent answer") + (u !== null ? ", usually " + u + " ms" : "") + "." +
          (f ? " " + f + " attempt" + (f > 1 ? "s" : "") + " without answer over 24 hours." : " No attempt without answer over 24 hours.");
      },
      inc: "The hub has not answered yet.",
      interfaces: "Interfaces and connection tests", ifCols: ["Interface", "State", "Addresses"], wifi: " (Wi-Fi)", actif: "up", inactif: "down",
      prCols: ["Caster", "Address", "Name (DNS)", "TCP connection"],
      essai: "Tested every minute: a TCP connection is opened and closed at once; no credentials are sent.",
      sauts: "Clock jumps", sautsVide: "No jump of the station time since start."
    }
  };

  function charger(api) {
    var lire = function (c) { return V.lireSans401(api, c); };
    return Promise.all([lire("/api/diagnostics"), lire("/api/hub/history")]).then(function (r) { return { diag: r[0], hubH: r[1] }; });
  }

  function cible(c, net) {
    if (c.key === "route" && net.route_v4 && net.route_v4.gateway) { return net.route_v4.gateway; }
    if (c.key === "dns" && Array.isArray(net.nameservers) && net.nameservers.length) { return net.nameservers.join(", "); }
    if (c.key === "interfaces" && Array.isArray(net.interfaces)) {
      var up = net.interfaces.filter(function (i) { return i.state === "up"; }).map(function (i) { return i.name; });
      if (up.length) { return up.join(", "); }
    }
    return "—";
  }

  function tests(lg, r, o) {
    var x = T[lg], t = V.TXT[lg], net = r && r.network;
    if (!r) { return '<div class="c7">' + V.carte("tests", "inconnu", lg, o) + "</div>"; }
    if (!r.at_utc || !net) { return '<div class="c7">' + V.carte("tests", "vide", lg, o) + "</div>"; }
    // Dans l'ordre des essais de la Station (comme le dessin), sans tri.
    var rows = (Array.isArray(net.checks) ? net.checks : []).map(function (c) {
      var caster = /^caster:/.test(c.key);
      var k = caster && c.level === "info" ? "warn" : V.niveau(c.level);
      var titre = (caster ? x.bilan + " · " : "") + V.titre(c, lg);
      return "<tr><td>" + esc(titre) + '</td><td class="m">' + esc(cible(c, net)) + '</td><td class="m">' + esc(c.detail || "—") + "</td><td>" +
        V.chipc(k, t.etats[k]) + "</td></tr>";
    });
    var probes = Array.isArray(net.probes) ? net.probes : [];
    probes.forEach(function (p) {
      // Même seuil que le bilan de st_diag_net.c. Sans mesure ni erreur, le résultat reste inconnu.
      var mesure = typeof p.tcp_ms === "number";
      var k = mesure ? (p.tcp_ms > 1000 ? "warn" : "ok") : (p.dns_error || p.tcp_error ? "err" : "unk");
      rows.push("<tr><td>" + esc("TCP · " + x.caster(p.name)) + '</td><td class="m">' + esc(p.host + ":" + p.port) + '</td><td class="m">' +
        esc(mesure ? x.ms(p.tcp_ms) : (p.dns_error || p.tcp_error || "—")) + "</td><td>" + V.chipc(k, t.etats[k]) + "</td></tr>");
    });
    var note = probes.length ? '<p style="margin:12px 0;color:var(--ink2)">' + esc(x.portee) + "</p>" +
      V.lienBtn(x.liaisons, o.adresse("etat-liaisons.html"), "flux") : "";
    return V.card("hub", x.tests, x.passage(V.hm(V.msDe(r.at_utc))), V.tbl(x.cols, rows, 600) + note, "c7");
  }

  function graduation(m) {
    var pas = [50, 100, 200, 250, 500, 1000, 2000, 5000, 10000, 20000, 50000];
    for (var i = 0; i < pas.length; i++) { if (m <= pas[i]) { return pas[i]; } }
    return Math.ceil(m / 10000) * 10000;
  }
  function reponseHub(lg, d, h, o) {
    var x = T[lg], t = V.TXT[lg], st = d.status || {};
    var avecHub = !!(st.hub || (Array.isArray(st.hubs) && st.hubs.length));
    if (!avecHub) { return '<div class="c5">' + V.carte("hub", "coupe", lg, o) + "</div>"; }
    if (!h || !Array.isArray(h.points)) { return '<div class="c5">' + V.carte("hub", "inconnu", lg, o) + "</div>"; }
    if (!h.points.length) { return '<div class="c5">' + V.carte("hub", "vide", lg, o) + "</div>"; }
    var pas = (h.step_s || 300) * 1000, heures = h.hours || 24, fin = Math.floor(Date.now() / pas) * pas, n = Math.round(heures * 3600000 / pas);
    var parT = {};
    h.points.forEach(function (p) { if (typeof p.t === "number") { parT[Math.floor(p.t / pas) * pas] = p; } });
    var vals = [], echecs = 0, max = 0;
    for (var i = n - 1; i >= 0; i--) {
      var p = parT[fin - i * pas];
      var v = p && typeof p.mean_ms === "number" ? p.mean_ms : null;
      vals.push(v);
      if (v !== null && v > max) { max = v; }
    }
    h.points.forEach(function (p) { echecs += typeof p.fail === "number" ? p.fail : 0; });
    var hi = graduation(Math.max(max, (h.usual_ms || 0) * 2, 1));
    var lab = [];
    for (var k = 4; k >= 0; k--) {
      var ms = fin - k * heures * 3600000 / 4;
      lab.push(k === 4 ? t.hier(V.hm(ms)) : V.hm(k === 0 ? Date.now() : ms));
    }
    var col = typeof h.rtt_ms === "number" && typeof h.usual_ms === "number" && h.rtt_ms > 2 * h.usual_ms ? "var(--warn)" : "var(--ok)";
    var rond = function (v) { return typeof v === "number" ? Math.round(v) : null; };
    var corps = V.courbe(vals, 0, hi, 180, col, x.hubNom, [String(hi), String(hi / 2), "0"], lab, x.hubAria) +
      '<p style="margin:12px 0 0;font-size:13px;color:var(--ink2)">' + esc(x.hubTxt(rond(h.rtt_ms), rond(h.usual_ms), echecs)) + "</p>";
    return V.card("clock", x.hub, x.hubMeta, corps, "c5");
  }

  function contenu(lg, d, o) {
    var x = T[lg], t = V.TXT[lg], r = V.rapport(d), pg = d.page || {};
    var head = V.pageHead(x.titre, x.intro, V.btn(t.testComplet, "retry", " data-relancer"));
    return V.fin(head + '<div class="g">' + tests(lg, r, o) + reponseHub(lg, d, pg.hubH, o) + "</div>") + "\n<!-- vigie:ajouts -->\n" + V.fin(ajouts(lg, r));
  }

  function ajouts(lg, r) {
    var x = T[lg], net = r && r.network ? r.network : {};
    var ifs = (Array.isArray(net.interfaces) ? net.interfaces : []).map(function (i) {
      return "<tr><td>" + esc(i.name + (i.wireless ? x.wifi : "")) + "</td><td>" + esc(i.state === "up" ? x.actif : x.inactif) + '</td><td class="m">' +
        esc((i.addresses || []).join(", ") || "—") + "</td></tr>";
    });
    var prs = (Array.isArray(net.probes) ? net.probes : []).map(function (p) {
      return "<tr><td>" + esc(p.name) + '</td><td class="m">' + esc(p.host + ":" + p.port) + '</td><td class="m">' +
        esc(typeof p.dns_ms === "number" ? x.ms(p.dns_ms) : (p.dns_error || "—")) + '</td><td class="m">' + esc(typeof p.tcp_ms === "number" ? x.ms(p.tcp_ms) : (p.tcp_error || "—")) + "</td></tr>";
    });
    if (!prs.length) { prs = ['<tr><td colspan="4">' + esc(x.aucunCaster) + "</td></tr>"]; }
    if (!ifs.length) { ifs = ['<tr><td colspan="3">—</td></tr>']; }
    var sauts = (Array.isArray(net.clock_jumps) ? net.clock_jumps : []).map(function (j) {
      var ms = typeof j.at_ms === "number" ? j.at_ms : null;
      return V.check("warn", ms !== null ? V.quand(ms, lg) : "—", String(j.text || ""), null, V.TXT[lg].quoi);
    }).join("");
    return '<div class="g">' + V.card("hub", x.interfaces, "", V.tbl(x.ifCols, ifs, 420) + '<div style="margin-top:14px">' + V.tbl(x.prCols, prs, 560) + "</div>" +
      '<p style="margin:12px 0 0;font-size:13px;color:var(--ink2)">' + esc(x.essai) + "</p>", "c7") +
      V.card("clock", x.sauts, "", sauts || '<p style="margin:0;font-size:13px;color:var(--ink2)">' + esc(x.sautsVide) + "</p>", "c5") + "</div>";
  }

  function brancher(main, d, o) { if (main) { V.brancherRelance(main, o); } }

  Vigie.page({ onglet: "diagnostics.html", sous: "diagnostics-reseau.html", titre: { fr: "Diagnostics", en: "Diagnostics" }, intervalle: 10000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

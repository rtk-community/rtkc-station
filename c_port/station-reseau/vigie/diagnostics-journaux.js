// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Diagnostics », sous-onglet « Journaux ». Design : dessin
// diagnostics-journaux.html (generateur/subpages.py, diag_journaux) ; état sans donnée :
// diagnostics-etats-vides.html (bloc « Messages »). Données : GET /api/diagnostics/logs (journal de la
// station, du service ou du noyau, niveau, texte cherché, nombre de lignes ; mots de passe et jetons
// masqués par la Station), GET /api/diagnostics/logs.txt (téléchargement), GET /api/journal/etats
// (changements d'état). Filtres du dessin : niveau et texte cherché (lus par la Station), module (sur
// les lignes reçues). Fonctions sans dessin, après <!-- vigie:ajouts --> : choix du journal
// (station, service, noyau), nombre de lignes, toutes les lignes du noyau, « suivre » (relecture toutes
// les 5 s), changements d'état de la liaison au hub et du mode SSR (incidents en cours et résolus
// seuls).
/* global Vigie, VigieDiag */
(function () {
  "use strict";
  var V = VigieDiag, esc = V.esc;
  var S = { source: "station", level: "info", q: "", n: 300, all: false, suivre: true, module: "", logs: null, cle: null };
  try { var g = JSON.parse(sessionStorage.getItem("rtkc.journaux") || "null"); if (g) { Object.assign(S, g, { logs: null, cle: null }); } } catch (e) { /* stockage indisponible */ }
  function garder() { try { sessionStorage.setItem("rtkc.journaux", JSON.stringify({ source: S.source, level: S.level, q: S.q, n: S.n, all: S.all, suivre: S.suivre, module: S.module })); } catch (e) { /* ignoré */ } }

  var T = {
    fr: {
      titre: "Journaux techniques", intro: "Les messages bruts du programme, pour l'assistance. Le journal de tous les jours est dans État › Journal.",
      acces: "Journal des accès", telecharger: "Télécharger le journal",
      messages: "Messages", meta: function (n, m) { return n + " sur " + m + " ligne" + (m > 1 ? "s" : "") + " lue" + (m > 1 ? "s" : ""); },
      niveau: "Niveau", niveaux: [["info", "Tout"], ["warn", "WARN et ERROR"], ["error", "ERROR"], ["debug", "Tout, avec le détail (DEBUG)"]],
      module: "Module", tous: "Tous", chercher: "Chercher", aucune: "Aucune ligne pour ces filtres.",
      choix: "Choix du journal", journal: "Journal",
      sources: [["station", "Station (depuis son démarrage)"], ["service", "Service (journal système)"], ["kernel", "Noyau"]],
      lignes: "Lignes", toutes: "toutes les lignes du noyau", suivre: "suivre (relu toutes les 5 s)",
      masque: "Mots de passe, jetons et codes masqués (« ••• »). Le noyau : lignes utiles seulement (USB, disques, alimentation, température, mémoire, erreurs), sauf « toutes les lignes ».",
      nonDispo: function (r) { return "Journal non disponible : " + r; },
      etats: "Changements d'état", etatsMeta: function (n) { return n ? n + " en cours" : "aucun en cours"; },
      sujets: { hub: "Liaison au hub", ssr: "Mode base SSR" }, depuis: function (h) { return "depuis " + h; },
      cause: function (c) { return "Cause probable : " + c + "."; }, faire: function (c) { return "Que faire : " + c + "."; }, brut: function (c) { return "Message brut : " + c; },
      aucunIncident: "Aucun incident : la liaison au hub et le mode SSR n'ont pas varié.",
      resolu: function (s, d) { return s + " : coupure de " + d + ", rétablie seule"; }
    },
    en: {
      titre: "Technical logs", intro: "Raw program messages, for support. The everyday log is in Status › Log.",
      acces: "Access log", telecharger: "Download the log",
      messages: "Messages", meta: function (n, m) { return n + " of " + m + " line" + (m > 1 ? "s" : "") + " read"; },
      niveau: "Level", niveaux: [["info", "All"], ["warn", "WARN and ERROR"], ["error", "ERROR"], ["debug", "All, with detail (DEBUG)"]],
      module: "Module", tous: "All", chercher: "Search", aucune: "No line for these filters.",
      choix: "Log choice", journal: "Log",
      sources: [["station", "Station (since its start)"], ["service", "Service (system journal)"], ["kernel", "Kernel"]],
      lignes: "Lines", toutes: "all kernel lines", suivre: "follow (read again every 5 s)",
      masque: "Passwords, tokens and codes are masked (“•••”). Kernel: relevant lines only (USB, disks, power, temperature, memory, errors), unless “all lines”.",
      nonDispo: function (r) { return "Log not available: " + r; },
      etats: "State changes", etatsMeta: function (n) { return n ? n + " active" : "none active"; },
      sujets: { hub: "Hub link", ssr: "SSR base mode" }, depuis: function (h) { return "since " + h; },
      cause: function (c) { return "Likely cause: " + c + "."; }, faire: function (c) { return "What to do: " + c + "."; }, brut: function (c) { return "Raw message: " + c; },
      aucunIncident: "No incident: the hub link and the SSR mode have not changed.",
      resolu: function (s, d) { return s + ": cut for " + d + ", restored on its own"; }
    }
  };

  function params(txt) {
    return "source=" + encodeURIComponent(S.source) + "&level=" + encodeURIComponent(S.level) + "&q=" + encodeURIComponent(S.q) + (S.all ? "&all=1" : "") + (txt ? "" : "&n=" + S.n);
  }
  function urlLogs() { return "/api/diagnostics/logs?" + params(false); }
  function urlTexte() { return "/api/diagnostics/logs.txt?" + params(true); }

  function charger(api) {
    var lire = function (c) { return V.lireSans401(api, c); };
    var cle = urlLogs();
    var logs = S.logs && S.cle === cle && !S.suivre ? Promise.resolve(S.logs) : lire(cle);
    return Promise.all([logs, lire("/api/journal/etats")]).then(function (r) {
      S.logs = r[0]; S.cle = r[0] ? cle : null;
      return { logs: r[0], etats: r[1] };
    });
  }

  function court(t) { var s = String(t || ""); return s === "station_core" ? "station" : s.replace(/^station_core::/, ""); }
  function modules(L) {
    var vu = {}, l = [];
    (L && Array.isArray(L.lines) ? L.lines : []).forEach(function (e) { var m = court(e.target); if (m && !vu[m]) { vu[m] = 1; l.push(m); } });
    if (S.module && !vu[S.module]) { l.push(S.module); }
    return l.sort();
  }
  function heure(e) {
    var ms = V.msDe(e.at_utc);
    return ms === null ? "—" : V.hms(ms);
  }
  function lignesHtml(lg, L) {
    var x = T[lg];
    var ls = (L && Array.isArray(L.lines) ? L.lines : []).filter(function (e) { return !S.module || court(e.target) === S.module; }).slice().reverse();
    var col = { warn: "var(--warn)", error: "var(--err)" };
    var html = ls.map(function (e) {
      var lv = String(e.level || "");
      return '<div style="display:flex;gap:14px;padding:7px 0;border-top:1px solid var(--line);font-family:' + V.MONO + ';font-size:12.5px;white-space:nowrap">' +
        '<span style="color:var(--mut)">' + esc(heure(e)) + '</span><span style="color:' + (col[lv] || "var(--mut)") + ';font-weight:600;flex:0 0 46px">' + esc(lv.toUpperCase()) + "</span>" +
        '<span style="color:var(--ink2);flex:0 0 54px">' + esc(court(e.target)) + '</span><span style="color:var(--ink)">' + esc(e.message) + "</span></div>";
    }).join("");
    return { html: html || '<p style="margin:0;font-size:13px;color:var(--ink2)">' + esc(x.aucune) + "</p>", n: ls.length,
      total: L && Array.isArray(L.lines) ? L.lines.length : 0 };
  }

  function contenu(lg, d, o) {
    // Lignes les plus récentes : relues à chaque changement de filtre (relire), sinon celles du chargement.
    var x = T[lg], pg = d.page || {}, L = S.logs && S.cle === urlLogs() ? S.logs : pg.logs;
    var head = V.pageHead(x.titre, x.intro, V.lienBtn(x.acces, o.adresse("diagnostics-acces.html"), "lock") + V.btn(x.telecharger, "down", " data-telecharger"));
    var bloc;
    var filtre = S.level !== "info" || S.q || S.module;
    if (!L) { bloc = '<div class="c12">' + V.carte("messages", "inconnu", lg, o) + "</div>"; }
    else if (L.available === false) { bloc = '<div class="c12">' + V.carte("messages", "inconnu", lg, o, x.nonDispo(String(L.reason || "")) + ".") + "</div>"; }
    else if (!(L.lines || []).length && !filtre) { bloc = '<div class="c12">' + V.carte("messages", "vide", lg, o) + "</div>"; }
    else {
      var l = lignesHtml(lg, L);
      var form = '<div class="fg fg3" style="margin-bottom:12px">' +
        V.champ("dgniveau", x.niveau, S.level, x.niveaux) +
        V.champ("dgmodule", x.module, S.module, [["", x.tous]].concat(modules(L).map(function (m) { return [m, m]; }))) +
        V.champ("dgq", x.chercher, S.q, null, ' data-chercher') + "</div>";
      bloc = V.card("search", x.messages, x.meta(l.n, l.total), form + '<div style="overflow-x:auto" data-lignes>' + l.html + "</div>", "c12");
    }
    return V.fin(head + '<div class="g">' + bloc + "</div>") + "\n<!-- vigie:ajouts -->\n" + V.fin(ajouts(lg, pg.etats));
  }

  // ---- partie ajoutée
  function duree(ms) { var s = Math.max(0, Math.round(ms / 1000)); return s < 90 ? s + " s" : s < 5400 ? Math.round(s / 60) + " min" : (s / 3600).toFixed(1) + " h"; }
  // Incidents (diag.js, incidents) : une coupure suivie de son retour au vert tient une ligne.
  function incidents(all) {
    var open = {}, done = [], now = [];
    var debut = function (e) { return e.since_utc || e.at_utc; };
    all.forEach(function (e) {
      if (e.level === "good" || e.level === "info") {
        var ou = open[e.subject];
        if (ou) { done.push({ subject: e.subject, first: ou.first, start: debut(ou.first), end: e.at_utc }); delete open[e.subject]; }
        else if (e.since_utc) { done.push({ subject: e.subject, first: e, start: e.since_utc, end: e.at_utc }); }
      } else if (!open[e.subject]) { open[e.subject] = { first: e, last: e }; }
      else { open[e.subject].last = e; }
    });
    Object.keys(open).forEach(function (k) { now.push(Object.assign({}, open[k].last, { since_utc: debut(open[k].first) })); });
    return { now: now, done: done.reverse() };
  }
  function ajouts(lg, et) {
    var x = T[lg], t = V.TXT[lg];
    var form = '<div class="fg fg3" style="margin-bottom:12px">' +
      V.champ("dgsource", x.journal, S.source, x.sources) +
      V.champ("dgn", x.lignes, String(S.n), [100, 300, 1000, 5000].map(function (v) { return [String(v), String(v)]; })) + "</div>" +
      '<div style="display:flex;gap:10px 20px;flex-wrap:wrap;align-items:center">' +
      (S.source === "kernel" ? '<label style="display:inline-flex;align-items:center;gap:8px;min-height:44px;font-size:13.5px;color:var(--ink2)"><input type="checkbox" id="dgall"' + (S.all ? " checked" : "") + ">" + esc(x.toutes) + "</label>" : "") +
      '<label style="display:inline-flex;align-items:center;gap:8px;min-height:44px;font-size:13.5px;color:var(--ink2)"><input type="checkbox" id="dgsuivre"' + (S.suivre ? " checked" : "") + ">" + esc(x.suivre) + "</label></div>" +
      '<p style="margin:12px 0 0;font-size:13px;color:var(--ink2)">' + esc(x.masque) + "</p>";
    var all = et && Array.isArray(et.entries) ? et.entries.slice() : []; // du plus ancien au plus récent
    var inc = incidents(all), etats;
    var lignes = inc.now.map(function (e) {
      var ms = V.msDe(e.since_utc);
      var det = [ms !== null ? x.depuis(V.quand(ms, lg)) : "", e.cause ? x.cause(e.cause) : "", e.todo ? x.faire(e.todo) : "", e.reason ? x.brut(e.reason) : ""].filter(Boolean).join(" ");
      return V.check(e.level === "crit" ? "err" : "warn", (x.sujets[e.subject] || e.subject || "") + " · " + (e.title || ""), det, null, t.quoi);
    }).join("") + inc.done.slice(0, 50).map(function (i) {
      var a = V.msDe(i.start), b = V.msDe(i.end);
      return V.check("ok", x.resolu(x.sujets[i.subject] || i.subject || "", a !== null && b !== null ? duree(b - a) : "—"), a !== null ? V.quand(a, lg) : "", null, t.quoi);
    }).join("");
    etats = lignes || V.check("ok", x.aucunIncident, "", null, t.quoi);
    return '<div class="g">' + V.card("sliders", x.choix, "", form, "c6") + V.card("list", x.etats, x.etatsMeta(inc.now.length), etats, "c6") + "</div>";
  }

  // Mise à jour des seules lignes (filtres du dessin) : la page n'est pas redessinée pendant la
  // saisie (coquille.js), les lignes et le compte suivent quand même.
  function majLignes(main, lg) {
    var box = main.querySelector("[data-lignes]");
    if (!box || !S.logs) { return; }
    var l = lignesHtml(lg, S.logs);
    box.innerHTML = V.fin(l.html);
    var meta = box.closest("section").querySelector("h2 + span");
    if (meta) { meta.textContent = T[lg].meta(l.n, l.total); }
  }
  function relire(main, o) {
    garder();
    var cle = urlLogs();
    o.api(cle).then(function (r) {
      if (cle !== urlLogs()) { return; }
      S.logs = r; S.cle = cle;
      if (o.muet()) { return; }
      if (Vigie.occupe()) { majLignes(main, o.langue()); } else { o.rendre(); }
    }, function () { /* la relecture suivante le dira */ });
  }

  function brancher(main, d, o) {
    if (!main) { return; }
    V.brancherRelance(main, o);
    var tl = main.querySelector("[data-telecharger]");
    if (tl) {
      tl.addEventListener("click", function () {
        var a = document.createElement("a");
        a.href = urlTexte(); a.download = ""; document.body.appendChild(a); a.click(); a.remove();
      });
    }
    var champ = function (id, f) { var el = main.querySelector("#" + id); if (el) { el.addEventListener("change", function () { f(el); }); } };
    champ("dgniveau", function (el) { S.level = el.value; relire(main, o); });
    champ("dgmodule", function (el) { S.module = el.value; garder(); majLignes(main, o.langue()); });
    champ("dgsource", function (el) { S.source = el.value; S.all = false; S.module = ""; S.logs = null; relire(main, o); });
    champ("dgn", function (el) { S.n = Number(el.value) || 300; relire(main, o); });
    champ("dgall", function (el) { S.all = el.checked; relire(main, o); });
    champ("dgsuivre", function (el) { S.suivre = el.checked; garder(); });
    var q = main.querySelector("#dgq"), minuterie = 0;
    if (q) {
      q.addEventListener("input", function () {
        clearTimeout(minuterie);
        minuterie = setTimeout(function () { S.q = q.value; relire(main, o); }, 300);
      });
    }
  }

  Vigie.page({ onglet: "diagnostics.html", sous: "diagnostics-journaux.html", titre: { fr: "Diagnostics", en: "Diagnostics" }, intervalle: 5000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Diagnostics », sous-onglet « Bilan ». Design : dessin
// diagnostics.html (generateur/pages.py, diagnostics). Données : GET /api/diagnostics (vérifications
// des récepteurs, du réseau et du micro-ordinateur, toutes les 30 s), GET /api/agents (constats des
// agents), GET /api/status (hub), GET /api/update (logiciel), GET /api/maintenance (accès de
// maintenance). « Relancer le bilan » : POST /api/diagnostics/run (propre au C). Fonctions sans
// dessin, après <!-- vigie:ajouts --> : agents et leurs constats (indices, confiance, portée), journal
// des diagnostics, contexte du réseau, rapport de diagnostic à télécharger (GET
// /api/diagnostics/report.txt).
/* global Vigie, VigieDiag */
(function () {
  "use strict";
  var V = VigieDiag, esc = V.esc;
  var MONTRES = 3; // lignes montrées par carte quand tout va bien (dessin) ; les problèmes, toujours

  var T = {
    fr: {
      titre: "Bilan de la station",
      intro: function (n, s, h, inc) {
        return "Le boîtier vérifie lui-même " + n + " point" + (n > 1 ? "s" : "") + " toutes les " + s + " s" + (inc ? ", dont " + inc + " non mesurable" + (inc > 1 ? "s" : "") + " ici" : "") +
          ". Dernier bilan à " + h + ".";
      },
      bonnes: "vérifications bonnes", surveiller: "à surveiller", panne: "en panne",
      recepteurs: "Récepteurs", reseau: "Réseau", machine: "Micro-ordinateur", hub: "Hub et logiciel",
      duRx: function (t, k) { return t + " (récepteur " + k + ")"; },
      rxs: function (ks) { return ks.length > 1 ? "Récepteurs " + ks.slice(0, -1).join(", ") + " et " + ks[ks.length - 1] : "Récepteur " + ks[0]; },
      caster: function (n) { return "Caster " + n; },
      casterOk: function (h, ms) { return h + " joignable, connexion en " + ms + " ms."; },
      casterErr: function (h, e) { return h + " : " + e; },
      casterCause: "nom inconnu, caster arrêté, pare-feu ou pas d'Internet",
      casterVerif: ["Diagnostics › Réseau : passerelle, noms (DNS) et accès à Internet", "Demander à l'exploitant du caster s'il est en service"],
      liaison: "Liaison au hub", sansHub: "Aucun hub réglé : la Station fonctionne seule.",
      hubOk: function (u) { return "Reliée à " + u + "."; }, hubErr: function (u, e) { return u + " : " + (e || "plus de réponse") + "."; },
      hubVerif: ["Diagnostics › Réseau : accès à Internet et noms (DNS)", "Si cela dure, prévenir l'équipe du hub"],
      reglages: "Réglages", regOk: function (r) { return "Reçus du hub, révision " + r + "."; }, regInc: "Révision des réglages du hub non connue (pas encore de réponse du hub).",
      regSans: "Réglages tenus sur la Station (aucun hub).",
      version: "Version", versionTxt: function (v, o) { return v + "." + (o ? " La " + o + " est disponible." : ""); },
      maj: "Mise à jour", majRien: "Aucune mise à jour en attente.", majAttente: function (v) { return "Version " + v + " en attente d'installation."; },
      majRetour: function (v) { return "Retour à la version " + v + " après un échec de mise à jour."; },
      maint: "Accès de maintenance", maintFerme: "Fermé : personne ne peut ouvrir une session de maintenance à distance.",
      maintOuvert: function (h) { return "Ouvert" + (h ? " jusqu'à " + h : "") + " : une session de maintenance à distance est possible."; },
      agents: "Agents de diagnostic", agentsOk: function (s) { return "En marche sur la Station, toutes les " + s + " s, sans IA externe."; },
      agentsArret: "Arrêtés : aucun constat des agents.",
      inconnu: "non disponible",
      // partie ajoutée
      constats: "Constats des agents", constatsMeta: function (n) { return n ? n + " en cours" : "aucun en cours"; },
      rien: "Aucun constat supplémentaire des agents.", indisponible: "État des agents indisponible.",
      etatsAg: { ok: "rien à signaler", info: "information", watch: "attention", alert: "alerte" },
      constatsAg: function (n, e) { return n ? n + " problème" + (n > 1 ? "s" : "") + " relevé" + (n > 1 ? "s" : "") + " — " + e : e; },
      portee: { commun: "commun à plusieurs bases", local: "propre à cette station" },
      confiance: function (c) { return "confiance " + c + " %"; }, depuis: function (h) { return "depuis " + h; },
      indices: function (l) { return "Indices : " + l + "."; }, controles: function (l) { return "Contrôles : " + l + "."; },
      flotte: function (n, l) { return "Réseau : " + n + " base(s) envoient leurs diagnostics au hub ; " + (l || "aucun mode commun en ce moment") + "."; },
      journal: "Journal des diagnostics", journalVide: "Aucun diagnostic levé depuis le démarrage.",
      ev: { raised: "levé", changed: "changé", resolved: "résolu" },
      conseil: function (s) { return "Les diagnostics conseillent : aucun geste n'est fait à votre place. Calcul sur la station même, toutes les " + s + " s, sans IA externe ni coût."; },
      rapport: "Télécharger le rapport de diagnostic", etatsVides: "États sans donnée de l'onglet"
    },
    en: {
      titre: "Station check-up",
      intro: function (n, s, h, inc) {
        return "The unit checks " + n + " point" + (n > 1 ? "s" : "") + " itself every " + s + " s" + (inc ? ", " + inc + " of them not measurable here" : "") + ". Last check-up at " + h + ".";
      },
      bonnes: "checks passed", surveiller: "to watch", panne: "failing",
      recepteurs: "Receivers", reseau: "Network", machine: "Computer", hub: "Hub and software",
      duRx: function (t, k) { return t + " (receiver " + k + ")"; },
      rxs: function (ks) { return ks.length > 1 ? "Receivers " + ks.slice(0, -1).join(", ") + " and " + ks[ks.length - 1] : "Receiver " + ks[0]; },
      caster: function (n) { return "Caster " + n; },
      casterOk: function (h, ms) { return h + " reachable, connected in " + ms + " ms."; },
      casterErr: function (h, e) { return h + ": " + e; },
      casterCause: "unknown name, caster stopped, firewall or no Internet",
      casterVerif: ["Diagnostics › Network: gateway, names (DNS) and Internet access", "Ask the caster operator whether it is running"],
      liaison: "Hub link", sansHub: "No hub set: the Station works on its own.",
      hubOk: function (u) { return "Linked to " + u + "."; }, hubErr: function (u, e) { return u + ": " + (e || "no more answer") + "."; },
      hubVerif: ["Diagnostics › Network: Internet access and names (DNS)", "If it lasts, tell the hub team"],
      reglages: "Settings", regOk: function (r) { return "Received from the hub, revision " + r + "."; }, regInc: "Hub settings revision not known (no answer from the hub yet).",
      regSans: "Settings kept on the Station (no hub).",
      version: "Version", versionTxt: function (v, o) { return v + "." + (o ? " Version " + o + " is available." : ""); },
      maj: "Update", majRien: "No update waiting.", majAttente: function (v) { return "Version " + v + " waiting to be installed."; },
      majRetour: function (v) { return "Back to version " + v + " after a failed update."; },
      maint: "Maintenance access", maintFerme: "Closed: nobody can open a remote maintenance session.",
      maintOuvert: function (h) { return "Open" + (h ? " until " + h : "") + ": a remote maintenance session is possible."; },
      agents: "Diagnosis agents", agentsOk: function (s) { return "Running on the Station, every " + s + " s, with no external AI."; },
      agentsArret: "Stopped: no finding from the agents.",
      inconnu: "not available",
      constats: "Agent findings", constatsMeta: function (n) { return n ? n + " active" : "none active"; },
      rien: "No additional findings from the agents.", indisponible: "Agent status unavailable.",
      etatsAg: { ok: "nothing to report", info: "information", watch: "attention", alert: "alert" },
      constatsAg: function (n, e) { return n ? n + " problem" + (n > 1 ? "s" : "") + " found — " + e : e; },
      portee: { commun: "common to several bases", local: "specific to this station" },
      confiance: function (c) { return "confidence " + c + " %"; }, depuis: function (h) { return "since " + h; },
      indices: function (l) { return "Evidence: " + l + "."; }, controles: function (l) { return "Checks: " + l + "."; },
      flotte: function (n, l) { return "Network: " + n + " base(s) send their diagnostics to the hub; " + (l || "no common mode right now") + "."; },
      journal: "Diagnosis log", journalVide: "No diagnosis raised since start.",
      ev: { raised: "raised", changed: "changed", resolved: "resolved" },
      conseil: function (s) { return "The diagnostics advise: nothing is done in your place. Computed on the station itself, every " + s + " s, with no external AI and no cost."; },
      rapport: "Download the diagnostic report", etatsVides: "No-data states of this tab"
    }
  };

  function charger(api) {
    var lire = function (c) { return V.lireSans401(api, c); };
    return Promise.all([lire("/api/diagnostics"), lire("/api/update"), lire("/api/maintenance")])
      .then(function (r) { return { diag: r[0], update: r[1], maint: r[2] }; });
  }

  // Une carte : problèmes d'abord (avec « Que faire »), puis le bon jusqu'à MONTRES lignes, le reste
  // résumé par un lien vers le sous-onglet.
  function carteVerifs(lg, icone, titre, items, page, o) {
    var t = V.TXT[lg];
    var pb = items.filter(function (x) { var k = V.niveau(x.c.level); return k === "warn" || k === "err"; });
    var reste = items.filter(function (x) { var k = V.niveau(x.c.level); return k !== "warn" && k !== "err"; });
    var vus = reste.slice(0, Math.max(0, MONTRES - pb.length)), caches = reste.slice(vus.length);
    var corps = pb.concat(vus).map(function (x) { return V.ligne(x.c, lg, x.titre, true); }).join("");
    if (caches.length) {
      var tousBons = caches.every(function (x) { return V.niveau(x.c.level) === "ok"; });
      corps += V.autres(tousBons ? t.autresBons(caches.length) : t.autresMix(caches.length), o.adresse(page));
    }
    return V.card(icone, titre, t.verifs(items.length), corps, "c6");
  }

  // Récepteurs : les problèmes de chaque récepteur, puis une ligne par vérification bonne.
  function itemsRecepteurs(lg, rs) {
    var x = T[lg], items = [], parCle = {}, ordre = [];
    rs.forEach(function (r, k) {
      (Array.isArray(r.checks) ? r.checks : []).forEach(function (c) {
        var n = V.niveau(c.level);
        if (n === "warn" || n === "err" || rs.length === 1) { items.push({ c: c, titre: rs.length > 1 ? x.duRx(V.titre(c, lg), k + 1) : null }); return; }
        if (!parCle[c.key]) { parCle[c.key] = []; ordre.push(c.key); }
        parCle[c.key].push({ c: c, k: k + 1 });
      });
    });
    ordre.forEach(function (cle) {
      var l = parCle[cle], c0 = l[0].c;
      var memes = l.every(function (y) { return y.c.detail === c0.detail; });
      var det = memes ? String(c0.detail || "") : l.map(function (y) { return y.k + " : " + (y.c.detail || ""); }).join(" ; ");
      var lvl = l.every(function (y) { return y.c.level === "ok"; }) ? "ok" : "unknown";
      items.push({ c: { level: lvl, title: c0.title, detail: x.rxs(l.map(function (y) { return y.k; })) + " : " + det }, titre: null });
    });
    return V.trier(items.map(function (i) { return i.c; })).map(function (c) { return items.filter(function (i) { return i.c === c; })[0]; });
  }
  function itemsReseau(lg, net) {
    var x = T[lg], items = (net && Array.isArray(net.checks) ? net.checks : []).map(function (c) { return { c: c, titre: null }; });
    (net && Array.isArray(net.probes) ? net.probes : []).forEach(function (p) {
      var hote = p.host + ":" + p.port, okTcp = typeof p.tcp_ms === "number";
      items.push({ titre: null, c: okTcp
        ? { level: "ok", title: x.caster(p.name), detail: x.casterOk(hote, p.tcp_ms) }
        : { level: "critical", title: x.caster(p.name), detail: x.casterErr(hote, p.dns_error || p.tcp_error || x.inconnu), cause: x.casterCause, check: x.casterVerif } });
    });
    return V.trier(items.map(function (i) { return i.c; })).map(function (c) { return items.filter(function (i) { return i.c === c; })[0]; });
  }
  function hote(u) { var m = /^[a-z]+:\/\/([^/]+)/i.exec(String(u || "")); return m ? m[1] : String(u || ""); }
  // Hub et logiciel : six vérifications tirées des réponses de la Station.
  function itemsHub(lg, d, pg) {
    var x = T[lg], st = d.status || {}, hubs = Array.isArray(st.hubs) && st.hubs.length ? st.hubs : (st.hub ? [st.hub] : []);
    var up = pg.update || null, ag = d.agents || null, mt = pg.maint || null, it = [];
    var h0 = hubs[0] || null;
    if (!hubs.length) {
      it.push({ level: "ok", title: x.liaison, detail: x.sansHub });
    } else {
      hubs.forEach(function (h) {
        it.push(h.state === "ok" ? { level: "ok", title: x.liaison, detail: x.hubOk(hote(h.url)) }
          : { level: "warning", title: x.liaison, detail: x.hubErr(hote(h.url), h.last_error), check: x.hubVerif });
      });
    }
    var rev = h0 && typeof h0.metadata_revision === "number" ? h0.metadata_revision : null;
    it.push(!h0 ? { level: "ok", title: x.reglages, detail: x.regSans } : rev !== null ? { level: "ok", title: x.reglages, detail: x.regOk(rev) }
      : { level: "unknown", title: x.reglages, detail: x.regInc });
    var offre = h0 && h0.state === "ok" && h0.update && h0.update.release ? String(h0.update.release.version || "") : "";
    var ver = (up && up.version) || st.version || null;
    it.push(ver ? { level: "ok", title: x.version, detail: x.versionTxt(ver, offre) } : { level: "unknown", title: x.version, detail: x.inconnu });
    if (!up) { it.push({ level: "unknown", title: x.maj, detail: x.inconnu }); }
    else if (up.rollback) { it.push({ level: "warning", title: x.maj, detail: x.majRetour(String(up.rollback.version || up.version || "")) }); }
    else if (up.pending) { it.push({ level: "ok", title: x.maj, detail: x.majAttente(String(up.pending.version || "")) }); }
    else { it.push({ level: "ok", title: x.maj, detail: x.majRien }); }
    if (!mt) { it.push({ level: "unknown", title: x.maint, detail: x.inconnu }); }
    else if (mt.open) {
      var fin = V.msDe(mt.until_utc || mt.expires_utc || null);
      it.push({ level: "warning", title: x.maint, detail: x.maintOuvert(fin !== null ? V.hm(fin) : "") });
    } else { it.push({ level: "ok", title: x.maint, detail: x.maintFerme }); }
    it.push(ag && ag.running ? { level: "ok", title: x.agents, detail: x.agentsOk(ag.step_s || 30) } : { level: "unknown", title: x.agents, detail: x.agentsArret });
    return V.trier(it).map(function (c) { return { c: c, titre: null }; });
  }

  function kpi(n, label, kind) {
    var col = "var(--" + kind + ")", ic = { ok: "check", warn: "warn", err: "stop" }[kind];
    return '<div class="p c4" style="display:flex;align-items:center;gap:16px"><span style="width:52px;height:52px;border-radius:14px;flex:none;display:flex;align-items:center;justify-content:center;background:' +
      V.a(col, 12) + ";color:" + col + '">' + V.ico(ic, 26, col, 1.9) + '</span><div><div class="kpi" style="font-family:' + V.MONO + ';font-weight:500;line-height:1">' +
      esc(Vigie.nombre(n, "fr")) + '</div><div style="font-size:13.5px;color:var(--ink2)">' + esc(label) + "</div></div></div>";
  }

  function contenu(lg, d, o) {
    var x = T[lg], t = V.TXT[lg], r = V.rapport(d), pg = d.page || {};
    var rs = V.recepteurs(d, o);
    var head;
    var bouton = V.btn(t.relancer, "retry", " data-relancer");
    var html;
    var iR = itemsRecepteurs(lg, rs), iN = itemsReseau(lg, r && r.network), iM = (r && r.host && Array.isArray(r.host.checks) ? V.trier(r.host.checks) : []).map(function (c) { return { c: c, titre: null }; });
    var iH = itemsHub(lg, d, pg);
    if (!r || !r.at_utc) {
      head = V.pageHead(x.titre, t.premier, bouton);
      var attente = V.check("mut", t.premier, "", null, t.quoi);
      html = head + '<div class="g">' + V.card("antenna", x.recepteurs, "", attente, "c6") + V.card("hub", x.reseau, "", attente, "c6") +
        V.card("chip", x.machine, "", attente, "c6") + carteVerifs(lg, "cast", x.hub, iH, "diagnostics.html", o) + "</div>";
    } else {
      // Les vérifications comptées sont celles de la Station (une par récepteur), plus celles du hub.
      var toutes = [];
      rs.forEach(function (rx) { toutes = toutes.concat(Array.isArray(rx.checks) ? rx.checks : []); });
      toutes = toutes.concat(iN.map(function (i) { return i.c; }), iM.map(function (i) { return i.c; }), iH.map(function (i) { return i.c; }));
      var nb = function (k) { return toutes.filter(function (c) { return V.niveau(c.level) === k; }).length; };
      head = V.pageHead(x.titre, x.intro(toutes.length, r.step_s || 30, V.hm(V.msDe(r.at_utc)), nb("unk")), bouton);
      html = head + '<div class="g">' + kpi(nb("ok"), x.bonnes, "ok") + kpi(nb("warn"), x.surveiller, "warn") + kpi(nb("err"), x.panne, "err") +
        carteVerifs(lg, "antenna", x.recepteurs, iR, "diagnostics-recepteurs.html", o) +
        carteVerifs(lg, "hub", x.reseau, iN, "diagnostics-reseau.html", o) +
        carteVerifs(lg, "chip", x.machine, iM, "diagnostics-machine.html", o) +
        carteVerifs(lg, "cast", x.hub, iH, "diagnostics.html", o) + "</div>";
    }
    return V.fin(html) + "\n<!-- vigie:ajouts -->\n" + ConseillerStation.bilan(d, lg, o.muet()) + V.fin(ajouts(lg, d, o));
  }

  // ---- partie ajoutée : fonctions sans dessin (agents et diagnostics de la Station)
  function ajouts(lg, d, o) {
    var x = T[lg], t = V.TXT[lg], ag = d.agents || {};
    var lignesAg = (Array.isArray(ag.agents) ? ag.agents : []).map(function (a) {
      var k = { ok: "ok", info: "unk", watch: "warn", alert: "err" }[a.state] || "unk";
      var e = x.etatsAg[a.state] || String(a.state || "");
      var det = x.constatsAg(a.findings || 0, e) + (a.role ? " · " + a.role : "") + (a.note ? " · " + a.note : "");
      return V.check(k, String(a.name || a.id || ""), det, null, t.quoi);
    }).join("");
    var diags = (Array.isArray(ag.diagnoses) ? ag.diagnoses : []).map(o.constat).map(function (g) {
      var k = V.niveau(g.level), since = V.msDe(g.since_utc);
      var det = [String(g.cause || "")];
      if (g.scope && x.portee[g.scope]) { det.push(x.portee[g.scope]); }
      if (typeof g.confidence === "number") { det.push(x.confiance(Math.round(g.confidence * 100))); }
      if (since !== null) { det.push(x.depuis(V.quand(since, lg))); }
      if (Array.isArray(g.chains) && g.chains.length) { det.push(g.chains.join(", ")); }
      if (g.fleet) { det.push(String(g.fleet)); }
      if (Array.isArray(g.evidence) && g.evidence.length) { det.push(x.indices(g.evidence.join(" ; "))); }
      if (Array.isArray(g.agents) && g.agents.length) { det.push(x.controles(g.agents.join(", "))); }
      return V.check(k === "unk" ? "mut" : k, String(g.title || ""), det.filter(Boolean).join(" · "), Array.isArray(g.actions) ? g.actions.map(String) : null, t.quoi);
    }).join("");
    var flotte = ag.fleet ? '<p style="margin:12px 0 0;font-size:13px;color:var(--ink2)">' + esc(x.flotte(ag.fleet.reporting,
      (ag.fleet.events || []).map(function (e) { return e.label + " (" + e.count + "/" + e.total + ")"; }).join(", "))) + "</p>" : "";
    var evs = (Array.isArray(ag.events) ? ag.events : []).slice(0, 40).map(function (e) {
      var ms = V.msDe(e.at_utc);
      return V.check(e.event === "resolved" ? "ok" : "mut", (ms !== null ? V.quand(ms, lg) + " · " : "") + (x.ev[e.event] || e.event || ""), String(e.title || ""), null, t.quoi);
    }).join("");
    var connus = !o.muet() && Array.isArray(ag.diagnoses);
    var n = connus ? ag.diagnoses.length : 0;
    var constats = connus && diags ? diags : V.check("mut", connus ? x.rien : x.indisponible, "", null, t.quoi);
    var liens = '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:14px">' + V.lienBtn(x.rapport, "/api/diagnostics/report.txt", "down") +
      (Array.isArray(ag.diagnoses) && ag.diagnoses.some(function (g) { return /^place\./.test(String(g["class"] || "")); }) ? V.lienBtn(lg === "en" ? "Disks and data" : "Disques et données", o.adresse("systeme-disques.html"), "") : "") +
      V.lienBtn(x.etatsVides, o.adresse("diagnostics-etats-vides.html"), "list") + "</div>";
    return '<div class="g">' +
      V.card("search", x.constats, connus ? x.constatsMeta(n) : "—", constats + (connus ? lignesAg + flotte : "") +
        '<p style="margin:12px 0 0;font-size:13px;color:var(--ink2)">' + esc(x.conseil(ag.step_s || 30)) + "</p>" + liens, "c6") +
      V.card("list", x.journal, "", evs || '<p style="margin:0;font-size:13px;color:var(--ink2)">' + esc(x.journalVide) + "</p>", "c6") + "</div>";
  }

  var premiere = true;
  function montrerConseiller() {
    var zone = document.getElementById("conseiller");
    if (location.hash !== "#conseiller" || !zone) { return; }
    zone.scrollIntoView({ block: "start" });
    zone.focus({ preventScroll: true });
  }
  window.addEventListener("hashchange", function () { requestAnimationFrame(montrerConseiller); });

  function brancher(main, d, o) {
    if (!main) { return; }
    V.brancherRelance(main, o);
    if (premiere) { premiere = false; montrerConseiller(); }
    // Le rapport se télécharge (fichier texte) : lien de téléchargement.
    main.querySelectorAll('a[href="/api/diagnostics/report.txt"]').forEach(function (l) { l.setAttribute("download", ""); });
  }

  Vigie.page({ onglet: "diagnostics.html", sous: "diagnostics.html", titre: { fr: "Diagnostics", en: "Diagnostics" }, intervalle: 10000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

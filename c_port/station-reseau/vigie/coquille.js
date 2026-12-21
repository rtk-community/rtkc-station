// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : coquille commune des pages. Écrit l'en-tête, les onglets et les
// sous-onglets des dessins (gabarits.js, tiré des dessins par tools/vigie_gabarits.py), remplis avec
// les données de la Station : nom (réglage [station] name), code court (/api/vigie : réglage propre
// au C, sinon premier point de montage), heure de l'appareil, alertes en cours (diagnostics des
// agents, /api/agents), compte (mot de passe de la Station). Chaque page donne ses données et son
// contenu (Vigie.page) ; la coquille les relit à intervalle régulier.
//
// Règle (décision D6 du 16/12/2026) : le dessin donne le design, les données sont celles de la
// Station. Aucune valeur fictive des dessins n'est écrite ici.
//
// Toutes les fonctions sont offertes à toutes les Stations (décision du propriétaire du 16/12/2026 :
// plus de mode simple ni pro), jusqu'à 4 récepteurs. Les sous-onglets « par récepteur » (Réglages,
// Enregistrements) suivent les vraies chaînes de la Station.
//
// Le contenu n'est écrit que dans le bloc de la langue affichée (un seul élément par identifiant) ;
// au changement de langue (menu « Affichage »), il passe dans l'autre bloc. Station injoignable
// (aucune réponse, ou 502/503/504 sans réponse JSON de la Station) : les dernières valeurs restent,
// dans la zone « dernières valeurs reçues » du dessin, et un nouvel essai part toutes les 2
// secondes (dessin accueil-injoignable.html). Lecture protégée par mot de passe (401) : la page
// Vigie de connexion (connexion.html?retour=<page>), qui le demande.
/* global VIGIE_GABARITS, VIGIE_PAGES */
var Vigie = (function () {
  "use strict";
  var G = VIGIE_GABARITS;
  var RELANCE_MS = 2000;

  // Pages Vigie intégrées au programme (pages.js, écrit à la construction) : toutes les pages des
  // onglets et sous-onglets en font partie (contrôle tools/vigie_liens_anciens.py).
  var FAITES = {};
  (typeof VIGIE_PAGES !== "undefined" ? VIGIE_PAGES : []).forEach(function (n) { FAITES[n] = true; });
  // Adresse d'une page Vigie (gardée pour les pages qui l'appellent) : la page elle-même.
  function adresse(page) { return page; }
  // connexion par la page Vigie, avec la page où revenir.
  function pageCourante() { var m = /\/vigie\/([a-z0-9-]+\.html)$/.exec(location.pathname); return m ? m[1] : null; }
  function connexion() {
    var p = pageCourante();
    return "/vigie/connexion.html" + (p && p !== "connexion.html" ? "?retour=" + encodeURIComponent(p) : "");
  }

  var TXT = {
    fr: {
      alertes: function (n) { return "Alertes : " + n + " en cours"; },
      recepteur: function (k, l) { return "Récepteur " + k + (l ? " · " + l : ""); },
      perime: function (h) { return "Dernières valeurs reçues à " + h + ", peut-être dépassées"; },
      stale: function (h) { return "Dernières valeurs reçues à " + h + ". Elles sont peut-être dépassées."; },
      connecte: "Connecté avec le mot de passe de la Station", pasConnecte: "Pas connecté",
      sortir: "Se déconnecter", entrer: "Se connecter", fermer: "Fermer", compte: "Compte",
      alertesInconnues: "Alertes : inconnues",
      alertesPourquoi: "Alertes inconnues : la Station n'a pas donné la liste de ses alertes (/api/agents sans réponse lisible)."
    },
    en: {
      alertes: function (n) { return "Alerts: " + n + " active"; },
      recepteur: function (k, l) { return "Receiver " + k + (l ? " · " + l : ""); },
      perime: function (h) { return "Last values received at " + h + ", possibly out of date"; },
      stale: function (h) { return "Last values received at " + h + ". They may be out of date."; },
      connecte: "Signed in with the Station password", pasConnecte: "Not signed in",
      sortir: "Sign out", entrer: "Sign in", fermer: "Close", compte: "Account",
      alertesInconnues: "Alerts: unknown",
      alertesPourquoi: "Alerts unknown: the Station did not give its list of alerts (/api/agents without a readable answer)."
    }
  };

  function esc(s) {
    return String(s === null || s === undefined ? "" : s).replace(/&/g, "&amp;").replace(/</g, "&lt;")
      .replace(/>/g, "&gt;").replace(/"/g, "&quot;");
  }
  function nombre(n, lg, dec) {
    if (typeof n !== "number" || !isFinite(n)) { return "—"; }
    var o = dec === undefined ? {} : { minimumFractionDigits: dec, maximumFractionDigits: dec };
    return n.toLocaleString(lg === "en" ? "en-GB" : "fr-FR", o);
  }
  function remplir(g, v) {
    return g.replace(/\{\{([A-Z_]+)\}\}/g, function (m, k) { return Object.prototype.hasOwnProperty.call(v, k) ? v[k] : m; });
  }
  function langue() { return document.documentElement.lang === "en" ? "en" : "fr"; }
  function deux(n) { return String(n).padStart(2, "0"); }
  function heureMinute(d) { return deux(d.getHours()) + ":" + deux(d.getMinutes()); }
  function heureSeconde(d) { return heureMinute(d) + ":" + deux(d.getSeconds()); }
  // « dim. 6 déc. 2026 · 10:29 » ; « Sun 6 Dec 2026 · 10:29 » (heure de l'appareil).
  function horloge(d, lg) {
    var p = {};
    new Intl.DateTimeFormat(lg === "en" ? "en-GB" : "fr-FR", { weekday: "short", day: "numeric", month: "short", year: "numeric" })
      .formatToParts(d).forEach(function (x) { p[x.type] = x.value; });
    var mois = lg === "en" ? String(p.month).slice(0, 3) : p.month;
    return p.weekday + " " + p.day + " " + mois + " " + p.year + " · " + heureMinute(d);
  }

  // ---- appels à la Station
  var etat = { donnees: null, recu: null, muet: false, def: null, minuterie: 0 };
  function Muet(statut) { this.statut = statut; }
  function api(chemin, o) {
    o = o || {};
    var init = { method: o.methode || "GET", credentials: "same-origin", cache: "no-store", headers: { accept: "application/json" } };
    if (o.corps !== undefined) { init.headers["content-type"] = "application/json"; init.body = JSON.stringify(o.corps); }
    return fetch(chemin, init).then(function (r) {
      return r.text().then(function (t) {
        var j = null;
        try { j = t ? JSON.parse(t) : null; } catch (e) { j = null; }
        if ((r.status === 0 || r.status === 502 || r.status === 503 || r.status === 504) && !(j && typeof j.code === "string")) { throw new Muet(r.status); }
        // Lecture protégée (réglage [api] user) sans session : la page Vigie de connexion demande le
        // mot de passe, puis ramène à cette page.
        if (r.status === 401 && (!o.methode || o.methode === "GET")) {
          location.assign(connexion());
          return new Promise(function () { /* la page s'en va */ });
        }
        if (!r.ok) {
          var err = new Error((j && j.error) || ("HTTP " + r.status));
          err.statut = r.status; err.code = j && j.code; err.corps = j;
          throw err;
        }
        return j;
      });
    }, function () { throw new Muet(0); });
  }
  function lire(chemin) { return api(chemin).catch(function (e) { if (e instanceof Muet) { throw e; } return null; }); }

  // ---- données communes
  function chaines(d) { return d && d.vigie && Array.isArray(d.vigie.pipelines) ? d.vigie.pipelines : []; }
  // Alertes en cours : diagnostics des agents (rapprochés par le coordinateur) de niveau « warning »
  // ou plus ; un diagnostic « info » est un constat, pas une alerte (ni pastille, ni compte).
  function alertes(d) {
    var l = d && d.agents && Array.isArray(d.agents.diagnoses) ? d.agents.diagnoses : [];
    return l.filter(function (x) { return !(x && x.level === "info"); });
  }
  function critique(a) { return a.level === "critical" || a.level === "error"; }
  // liste des alertes lue ou non. Illisible (/api/agents en erreur) : aucune pastille, et un titre
  // qui dit pourquoi ; jamais un faux zéro.
  function alertesConnues(d) { return !!(d && d.agents && Array.isArray(d.agents.diagnoses)); }
  // Pastille de l'onglet « Diagnostics » : même nombre et même couleur que la cloche ; les dessins
  // la montrent sur toutes les pages sauf l'Accueil (accueil-alerte.html, accueil-panne.html : la
  // cloche seule, les alertes étant détaillées dans la page).
  function pastilleOnglet(lg, actif) {
    var d = etat.donnees, al = alertes(d);
    if (actif === "accueil.html" || !alertesConnues(d) || !al.length) { return ""; }
    return remplir(G[lg].pastille_onglet, { N: esc(nombre(al.length, lg)), FOND: al.some(critique) ? "err" : "warn" });
  }

  // ---- balisage
  function onglets(lg, actif) {
    var t = G[lg];
    return '<nav class="tabs" aria-label="' + t.onglets_aria + '">' + t.onglets.map(function (o) {
      var on = o[0] === actif;
      return '<a href="' + o[0] + '" class="' + (on ? "on" : "") + '"' + (on ? ' aria-current="page"' : "") + ">" +
        G.icones[o[0]] + "<span>" + o[1] + "</span>" + (o[0] === "diagnostics.html" ? pastilleOnglet(lg, actif) : "") + "</a>";
    }).join("") + "</nav>";
  }
  // Sous-onglets : ceux du dessin ; par récepteur (Réglages, Enregistrements), ceux des vraies
  // chaînes de la Station, avec le libellé réglé.
  function liens(lg, onglet) {
    var s = G[lg].sous[onglet], d = etat.donnees, ch = chaines(d);
    if (!s) { return []; }
    if (onglet === "reglages.html") {
      return ch.map(function (c, k) { return [k ? "reglages-r" + (k + 1) + ".html" : "reglages.html", TXT[lg].recepteur(k + 1, c.label)]; })
        .concat(s.liens.filter(function (l) { return !/^reglages(-r\d)?\.html$/.test(l[0]); }));
    }
    if (onglet === "enregistrements.html") {
      return [s.liens[0]].concat(ch.map(function (c, k) { return ["enregistrements-r" + (k + 1) + ".html", TXT[lg].recepteur(k + 1, "")]; }));
    }
    return s.liens;
  }
  function sousOnglets(lg, onglet, actif) {
    var t = G[lg], s = t.sous[onglet];
    if (!s) { return ""; }
    return t.sous_debut + s.aria + '"' + t.sous_style + ">" + liens(lg, onglet).map(function (l) {
      var on = l[0] === actif;
      return '<a href="' + esc(l[0]) + '" class="' + (on ? "on" : "") + '"' + (on ? ' aria-current="page"' : "") + ">" + esc(l[1]) + "</a>";
    }).join("") + "</nav>\n</div>\n";
  }
  function entete(lg) {
    var t = G[lg], d = etat.donnees || {}, al = alertes(d);
    var nom = d.status && typeof d.status.name === "string" && d.status.name ? d.status.name : "—";
    var code = d.vigie && typeof d.vigie.code === "string" && d.vigie.code ? d.vigie.code : "—";
    var pastille = al.length ? remplir(t.pastille, { N: esc(nombre(al.length, lg)), FOND: al.some(critique) ? "err" : "warn" }) : "";
    return remplir(t.entete, { NOM: esc(nom), CODE: esc(code), HEURE: esc(horloge(new Date(), lg)),
      ALERTES_ARIA: esc(alertesConnues(d) ? TXT[lg].alertes(al.length) : TXT[lg].alertesInconnues), PASTILLE: pastille });
  }
  // Zone « dernières valeurs reçues » (dessin accueil-injoignable.html) : pour une page qui n'a pas
  // son propre état injoignable.
  function perime(lg, contenu) {
    var h = heureSeconde(etat.recu || new Date());
    return remplir(G[lg].perime, { ARIA: esc(TXT[lg].perime(h)) }) + "\n" + remplir(G[lg].stalebar, { TEXTE: esc(TXT[lg].stale(h)) }) +
      "\n" + contenu + "\n</div>";
  }

  function blocVisible() {
    var b = document.querySelectorAll("[data-lang]");
    for (var i = 0; i < b.length; i++) { if (!b[i].hidden) { return b[i]; } }
    return null;
  }
  var outils = { esc: esc, nombre: nombre, api: api, langue: langue, horloge: horloge, heureMinute: heureMinute,
    heureSeconde: heureSeconde, adresse: adresse, chaines: chaines, alertes: alertes,
    critique: critique, alertesConnues: alertesConnues, muet: function () { return etat.muet; }, recu: function () { return etat.recu; },
    rafraichir: function () { return charger(); }, rendre: function () { rendre(); } };

  function rendre() {
    var d = etat.def, lg = langue(), vis = blocVisible();
    if (!d || !vis) { return; }
    var actif = document.activeElement && document.activeElement.id;
    document.querySelectorAll("[data-lang] > .app").forEach(function (app) {
      if (app.parentNode !== vis) { app.innerHTML = ""; return; }
      var contenu = "";
      if (etat.donnees) {
        contenu = d.contenu(lg, etat.donnees, outils);
        // État injoignable : la page le dessine elle-même (accueil), sinon la zone commune.
        if (etat.muet && !d.injoignable) { contenu = perime(lg, contenu); }
      }
      app.innerHTML = entete(lg) + onglets(lg, d.onglet) + G[lg].menu + "\n" + sousOnglets(lg, d.onglet, d.sous) +
        '<main class="main wrap">\n' + contenu + "\n</main>";
    });
    document.title = ((etat.donnees && etat.donnees.status && etat.donnees.status.name) || "RTKC Station") + " — " + (d.titre[lg] || d.titre.fr);
    brancher(vis, lg);
    if (d.brancher && etat.donnees) { d.brancher(vis.querySelector("main"), etat.donnees, outils); }
    var el = actif && vis.querySelector("#" + CSS.escape(actif));
    if (el) { el.focus(); }
    document.dispatchEvent(new CustomEvent("vigie:rendu"));
  }

  // Bouton des alertes, compte.
  function brancher(vis, lg) {
    var boutons = vis.querySelectorAll(".bar > div:last-child > button");
    if (boutons[1]) { boutons[1].addEventListener("click", function () { location.assign("diagnostics.html"); }); }
    // alertes inconnues, la cloche et l'onglet disent pourquoi.
    if (etat.donnees && !alertesConnues(etat.donnees)) {
      if (boutons[1]) { boutons[1].title = TXT[lg].alertesPourquoi; }
      var od = vis.querySelector('.tabs a[href="diagnostics.html"]');
      if (od) { od.title = TXT[lg].alertesPourquoi; }
    }
    if (boutons[2]) {
      boutons[2].setAttribute("aria-expanded", "false");
      boutons[2].addEventListener("click", function (ev) { ev.stopPropagation(); compte(boutons[2], lg); });
    }
  }

  // Panneau du compte (sans dessin : fait avec le panneau « Affichage ») : la Station a un seul mot
  // de passe ; écrit seulement quand il est ouvert.
  function compte(bouton, lg) {
    var vieux = document.getElementById("compte-panneau");
    if (vieux) { vieux.parentNode.remove(); bouton.setAttribute("aria-expanded", "false"); return; }
    var x = TXT[lg], st = etat.donnees && etat.donnees.status, dedans = !!(st && st.logged_in);
    var b = "display:inline-flex;align-items:center;justify-content:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;" +
      "font:600 14px 'IBM Plex Sans',sans-serif;cursor:pointer;background:transparent;color:var(--ink);border:1px solid var(--line)";
    var div = document.createElement("div");
    div.innerHTML = '<div id="compte-panneau" class="menu" role="dialog" aria-label="' + x.compte + '">' +
      '<div style="display:flex;align-items:center;justify-content:space-between;gap:12px"><span style="font-family:\'Bricolage Grotesque\',\'IBM Plex Sans\',sans-serif;font-size:17px;font-weight:600">' +
      x.compte + '</span><button type="button" class="x" aria-label="' + x.fermer + '">' +
      '<svg aria-hidden="true" width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round" style="flex:none"><path d="M6 6l12 12M18 6 6 18"/></svg></button></div>' +
      '<p style="margin:0;font-size:13px;color:var(--mut)">' + (dedans ? x.connecte : x.pasConnecte) + "</p>" +
      (dedans ? '<button type="button" data-sortir style="' + b + '">' + x.sortir + "</button>"
        : '<a href="' + esc(connexion()) + '" style="' + b + ';text-decoration:none">' + x.entrer + "</a>") + "</div>";
    bouton.closest("header").appendChild(div);
    bouton.setAttribute("aria-expanded", "true");
    var fermer = function () { div.remove(); bouton.setAttribute("aria-expanded", "false"); bouton.focus(); document.removeEventListener("keydown", echap); };
    var echap = function (ev) { if (ev.key === "Escape") { fermer(); } };
    document.addEventListener("keydown", echap);
    div.querySelector(".x").addEventListener("click", fermer);
    var sortir = div.querySelector("[data-sortir]");
    if (sortir) {
      sortir.addEventListener("click", function () {
        fetch("/api/logout", { method: "POST", credentials: "same-origin", headers: { "content-type": "application/json" }, body: "{}" })
          .finally(function () { charger(); });
        fermer();
      });
    }
    (div.querySelector("a,[data-sortir]") || div.querySelector(".x")).focus();
  }

  // ---- données et relectures
  function occupe() {
    var m = blocVisible();
    if (!m) { return false; }
    var d = m.querySelectorAll("dialog[open], [role=dialog], [role=alertdialog]");
    for (var i = 0; i < d.length; i++) { if (!d[i].closest("[hidden]") && d[i].getClientRects().length > 0) { return true; } }
    var a = document.activeElement;
    return !!(a && m.contains(a) && /^(INPUT|TEXTAREA|SELECT)$/.test(a.tagName) && a.type !== "radio" && a.type !== "checkbox");
  }
  function charger() {
    clearTimeout(etat.minuterie);
    var d = etat.def;
    return Promise.all([lire("/api/status"), lire("/api/vigie"), lire("/api/agents"), d.charger(api, outils)])
      .then(function (r) {
        etat.donnees = { status: r[0], vigie: r[1], agents: r[2], page: r[3] };
        etat.recu = new Date(); etat.muet = false;
        if (occupe()) { etat.minuterie = setTimeout(charger, Math.min(d.intervalle || 5000, 5000)); return; }
        rendre();
        if (d.intervalle) { etat.minuterie = setTimeout(charger, d.intervalle); }
      }, function (e) {
        if (!(e instanceof Muet)) { throw e; }
        etat.muet = !!etat.donnees;
        rendre();
        etat.minuterie = setTimeout(charger, RELANCE_MS);
      });
  }

  function page(def) {
    etat.def = def;
    charger();
    var dernier = null;
    var obs = new MutationObserver(function () { var v = blocVisible(); if (v !== dernier) { dernier = v; rendre(); } });
    document.querySelectorAll("[data-lang]").forEach(function (b) { obs.observe(b, { attributes: true, attributeFilter: ["hidden"] }); });
    dernier = blocVisible();
    setInterval(function () {
      var c = document.querySelector("[data-lang]:not([hidden]) .clock");
      if (c && c.lastChild && c.lastChild.nodeType === 3) { c.lastChild.nodeValue = horloge(new Date(), langue()); }
    }, 15000);
    document.addEventListener("click", function (ev) {
      var p = document.getElementById("compte-panneau");
      if (p && !p.contains(ev.target)) { p.parentNode.remove(); }
    });
  }

  return { page: page, api: api, esc: esc, nombre: nombre, Muet: Muet, occupe: occupe, faite: function (n) { return !!FAITES[n]; } };
})();

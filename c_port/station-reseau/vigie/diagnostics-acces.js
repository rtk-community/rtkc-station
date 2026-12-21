// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Diagnostics », page « Journal des accès » (ouverte depuis
// Journaux). Design : dessins diagnostics-acces.html (réglage activé) et diagnostics-acces-coupe.html
// (réglage désactivé) (generateur/complements.py, acces). Données : GET /api/vigie/settings (réglage
// `journal_acces`, désactivé par défaut), GET /api/vigie/access (mot de passe de la Station : adresses
// IP, donnée personnelle) : une ligne par adresse et par heure, avec le nombre de requêtes, la session
// ouverte ou non, le passage par un relais, les connexions et les mots de passe refusés (comptés par
// la Station C depuis le 16/12/2026). Gardé 30 jours ; le désactiver l'efface (Réglages › Données).
/* global Vigie, VigieDiag */
(function () {
  "use strict";
  var V = VigieDiag, esc = V.esc;
  var T = {
    fr: {
      titre: "Journal des accès",
      intro: "D'où cette page a été ouverte, heure par heure : connexions, mots de passe refusés et nombre de requêtes. Rien n'est noté tant que le réglage est coupé.",
      reglages: "Réglages des données", meta: function (k, p) { return "activé · gardé " + k + " jours" + (p ? " · " + p + " non noté" + (p > 1 ? "s" : "") + " (mémoire pleine)" : ""); },
      cols: ["Quand", "Compte", "Adresse", "Ce qui s’est passé", "État"],
      compte: "mot de passe de la Station", relais: " (par un relais)",
      connexions: function (n) { return n > 1 ? n + " connexions" : "connexion"; }, refus: function (n) { return "mot de passe refusé" + (n > 1 ? " (" + n + " fois)" : ""); },
      requetes: function (n) { return n + " requête" + (n > 1 ? "s" : ""); },
      accepte: "Accepté", refuse: "Refusé", connecte: "Connecté", sans: "Sans connexion",
      login: "Ce journal se lit avec le mot de passe de la Station : il contient des adresses IP (donnée personnelle).", seConnecter: "Se connecter"
    },
    en: {
      titre: "Access log",
      intro: "Where this page was opened from, hour by hour: sign-ins, refused passwords and number of requests. Nothing is written while the setting is off.",
      reglages: "Data settings", meta: function (k, p) { return "on · kept " + k + " days" + (p ? " · " + p + " not written (memory full)" : ""); },
      cols: ["When", "Account", "Address", "What happened", "Status"],
      compte: "Station password", relais: " (through a relay)",
      connexions: function (n) { return n > 1 ? n + " sign-ins" : "sign-in"; }, refus: function (n) { return "password refused" + (n > 1 ? " (" + n + " times)" : ""); },
      requetes: function (n) { return n + " request" + (n > 1 ? "s" : ""); },
      accepte: "Accepted", refuse: "Refused", connecte: "Signed in", sans: "Not signed in",
      login: "This log is read with the Station password: it holds IP addresses (personal data).", seConnecter: "Sign in"
    }
  };

  // Lecture protégée : sans session, la page le dit (aucun renvoi vers une autre page).
  function charger(api) {
    var acces = fetch("/api/vigie/access?days=30", { credentials: "same-origin", cache: "no-store", headers: { accept: "application/json" } })
      .then(function (r) {
        return r.text().then(function (t) {
          var j = null;
          try { j = t ? JSON.parse(t) : null; } catch (e) { j = null; }
          if ((r.status === 502 || r.status === 503 || r.status === 504) && !(j && typeof j.code === "string")) { throw new Vigie.Muet(r.status); }
          if (r.status === 401) { return { login: true }; }
          return r.ok ? j : null;
        });
      }, function () { throw new Vigie.Muet(0); });
    return Promise.all([V.lireSans401(api, "/api/vigie/settings"), acces]).then(function (r) { return { reglages: r[0], acces: r[1] }; });
  }

  function n(v) { return typeof v === "number" && isFinite(v) ? v : 0; }
  function ligne(lg, e) {
    var x = T[lg], t = V.TXT[lg];
    var a = typeof e.first_ms === "number" ? e.first_ms : n(e.t), b = typeof e.last_ms === "number" ? e.last_ms : a;
    var quand = V.quand(a, lg) + (V.hm(b) !== V.hm(a) ? " → " + V.hm(b) : "");
    var quoi = [];
    if (n(e.logins)) { quoi.push(x.connexions(n(e.logins))); }
    if (n(e.refused)) { quoi.push(x.refus(n(e.refused))); }
    quoi.push(x.requetes(n(e.requests)));
    var chip = n(e.logins) ? V.chipc("ok", x.accepte) : n(e.refused) ? V.chipc("warn", x.refuse) : e.session ? V.chipc("ok", x.connecte) : V.chipc("mut", x.sans);
    return { t: b, html: '<tr><td class="m">' + esc(quand) + '</td><td class="m">' + esc(e.session || n(e.logins) ? x.compte : "—") + '</td><td class="m">' +
      esc(String(e.ip || "") + (e.relayed ? x.relais : "")) + "</td><td>" + esc(quoi.join(", ")) + "</td><td>" + chip + "</td></tr>" };
  }

  function contenu(lg, d, o) {
    var x = T[lg], pg = d.page || {}, rg = pg.reglages, ac = pg.acces;
    var head = V.pageHead(x.titre, x.intro, V.lienBtn(x.reglages, o.adresse("reglages-donnees.html"), "sliders"));
    var corps;
    if (rg && rg.journal_acces === false) { corps = '<div class="c12">' + V.carte("acces", "coupe", lg, o) + "</div>"; }
    else if (ac && ac.login) { corps = '<div class="c12">' + V.carte("acces", "inconnu", lg, o, x.login, null, { texte: x.seConnecter, href: "/", icone: "lock" }) + "</div>"; }
    else if (!ac || !Array.isArray(ac.entries) || !rg) { corps = '<div class="c12">' + V.carte("acces", "inconnu", lg, o) + "</div>"; }
    else if (ac.enabled === false) { corps = '<div class="c12">' + V.carte("acces", "coupe", lg, o) + "</div>"; }
    else if (!ac.entries.length) { corps = '<div class="c12">' + V.carte("acces", "vide", lg, o) + "</div>"; }
    else {
      var rows = ac.entries.map(function (e) { return ligne(lg, e); }).sort(function (p, q) { return q.t - p.t; }).map(function (r) { return r.html; });
      corps = V.card("lock", x.titre, x.meta(ac.keep_days || 30, n(ac.dropped)), V.tbl(x.cols, rows, 700), "c12");
    }
    return V.fin(head + '<div class="g">' + corps + "</div>");
  }

  function brancher(main, d, o) { if (main) { V.brancherRelance(main, o); } }

  Vigie.page({ onglet: "diagnostics.html", sous: "diagnostics-acces.html", titre: { fr: "Diagnostics", en: "Diagnostics" }, intervalle: 15000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

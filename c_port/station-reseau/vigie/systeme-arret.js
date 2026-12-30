// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Système », sous-onglet « Arrêt et redémarrage ». Design :
// dessin systeme-arret.html (generateur/subpages.py sys_arret). Sources : /api/system (service
// d'alimentation, dernier redémarrage du programme), /api/diagnostics (démarrages de la machine).
// Actions, chacune confirmée : POST /api/system/restart (le programme), POST /api/system/power reboot
// | poweroff (la machine, par le service système rtkc-station-power ; sans lui, les boutons sont
// éteints avec la raison). Fonction de l'ancien écran (system.js) après <!-- vigie:ajouts --> :
// appareils connectés (GET /api/login, POST /api/logout {id} ou {all:true}).
/* global Vigie, VigieSys */
(function () {
  "use strict";
  var S = VigieSys, esc = S.esc, nb = S.nb;

  var T = {
    fr: {
      h1: "Arrêt et redémarrage", intro: "Chaque action demande une confirmation. Elles sont notées dans le journal.",
      actions: "Actions",
      prog: "Redémarrer le programme", progTexte: "Quelques secondes sans diffusion : le service système le relance aussitôt. Les réglages et les fichiers sont gardés.",
      mach: "Redémarrer la machine", machTexte: "Environ une minute sans diffusion.",
      off: "Éteindre", offTexte: "La station ne diffuse plus jusqu'à ce que quelqu'un la rallume sur place (couper puis rétablir l'alimentation).", offBtn: "Éteindre la machine",
      sansAide: "Non disponible : service système rtkc-station-power absent (relancez install.sh pour l'installer).",
      confirmer: { prog: "Redémarrer le programme ?", mach: "Redémarrer la machine ?", off: "Éteindre la machine ?" },
      demande: { prog: "Redémarrage demandé", mach: "Redémarrage de la machine demandé", off: "Extinction demandée" },
      demandeTexte: {
        prog: function (s) { return "Le programme s'arrête dans " + s + " s et repart aussitôt. La page revient dès qu'il répond."; },
        mach: function () { return "La machine redémarre. La page revient dans une minute environ."; },
        off: function () { return "La machine s'éteint. Elle ne se rallume que sur place."; }
      },
      refus: "Action refusée",
      demarrages: "Derniers démarrages", aucunDemarrage: "Les démarrages de la machine apparaîtront ici dès le premier relevé du diagnostic.",
      demarragesInconnus: "Le diagnostic de la machine ne répond pas.",
      enCours: "en marche", finPropre: "arrêt normal", finBrutale: "arrêt brutal (coupure de courant ?)", finInconnue: "fin inconnue",
      programme: "Programme", causes: { first_start: "premier démarrage enregistré", update: "mise à jour", requested: "redémarrage demandé", machine_reboot: "la machine a redémarré", unexpected: "arrêt sans message du programme" },
      machine: "Machine",
      appareils: "Appareils connectés", appareilsTexte: "Un appareil qui a donné le mot de passe de la station reste connecté jusqu'à « Se déconnecter », y compris par le tunnel du hub. Changer le mot de passe (Réglages) déconnecte tous les appareils.",
      appCols: ["Appareil", "Adresse", "Connecté le", "Vu le", ""], celuiCi: "cet appareil", deconnecter: "Déconnecter", tous: "Déconnecter tous les appareils",
      aucunAppareil: "Aucun appareil connecté.", nonConnecte: "Connectez-vous pour voir les appareils connectés.",
      tousTitre: "Déconnecter tous les appareils ?", tousTexte: "Tous les appareils, y compris celui-ci, devront redonner le mot de passe.",
      fait: "Appareil déconnecté", faitTous: "Appareils déconnectés", faitTexte: function (n) { return n + " connexion" + (n > 1 ? "s" : "") + " fermée" + (n > 1 ? "s" : "") + "."; }
    },
    en: {
      h1: "Shutdown and restart", intro: "Each action asks for confirmation. They are recorded in the log.",
      actions: "Actions",
      prog: "Restart the program", progTexte: "A few seconds without broadcast: the system service starts it again at once. Settings and files are kept.",
      mach: "Restart the computer", machTexte: "About one minute without broadcast.",
      off: "Shut down", offTexte: "The station stops broadcasting until someone turns it back on on site (cut and restore the power).", offBtn: "Shut down the computer",
      sansAide: "Not available: system service rtkc-station-power missing (run install.sh again to install it).",
      confirmer: { prog: "Restart the program?", mach: "Restart the computer?", off: "Shut down the computer?" },
      demande: { prog: "Restart requested", mach: "Computer restart requested", off: "Shutdown requested" },
      demandeTexte: {
        prog: function (s) { return "The program stops in " + s + " s and starts again at once. The page comes back as soon as it answers."; },
        mach: function () { return "The computer restarts. The page comes back in about one minute."; },
        off: function () { return "The computer shuts down. It only comes back on site."; }
      },
      refus: "Action refused",
      demarrages: "Last start-ups", aucunDemarrage: "The computer start-ups will appear here from the first diagnosis reading.",
      demarragesInconnus: "The computer diagnosis does not answer.",
      enCours: "running", finPropre: "normal shutdown", finBrutale: "abrupt stop (power cut?)", finInconnue: "unknown end",
      programme: "Program", causes: { first_start: "first recorded start", update: "update", requested: "restart requested", machine_reboot: "the computer restarted", unexpected: "stop without a message from the program" },
      machine: "Computer",
      appareils: "Connected devices", appareilsTexte: "A device that gave the station password stays connected until “Log out”, including through the hub tunnel. Changing the password (Settings) logs out every device.",
      appCols: ["Device", "Address", "Connected on", "Seen on", ""], celuiCi: "this device", deconnecter: "Log out", tous: "Log out every device",
      aucunAppareil: "No connected device.", nonConnecte: "Log in to see the connected devices.",
      tousTitre: "Log out every device?", tousTexte: "Every device, this one included, will have to give the password again.",
      fait: "Device logged out", faitTous: "Devices logged out", faitTexte: function (n) { return n + " connection" + (n > 1 ? "s" : "") + " closed."; }
    }
  };

  function lire(api, chemin) { return api(chemin).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); }
  function charger(api) {
    return Promise.all([lire(api, "/api/system"), lire(api, "/api/diagnostics"), lire(api, "/api/login")])
      .then(function (r) { return { sys: r[0], diag: r[1], login: r[2] }; });
  }

  function rangee(titre, texte, bouton) {
    return '<div style="display:flex;align-items:center;gap:14px 18px;padding:16px 0;border-top:1px solid var(--line);flex-wrap:wrap"><div style="flex:1 1 260px">' +
      '<div style="font-weight:600;font-size:15px">' + esc(titre) + '</div><div style="font-size:13.5px;color:var(--ink2);line-height:1.5">' + esc(texte) + "</div></div>" + bouton + "</div>";
  }
  function actions(lg, p) {
    var t = T[lg], aide = !!(p.sys && p.sys.power_helper), eteint = aide ? "" : " disabled";
    var mt = aide ? t.machTexte : t.machTexte + " " + t.sansAide, ot = aide ? t.offTexte : t.offTexte + " " + t.sansAide;
    return S.card("retry", t.actions, "", rangee(t.prog, t.progTexte, S.btn(t.prog, "retry", "ghost", null, ' data-action="prog"')) +
      rangee(t.mach, mt, S.btn(t.mach, "retry", "ghost", null, ' data-action="mach"' + eteint)) +
      rangee(t.off, ot, S.btn(t.offBtn, "stop", "solid", "var(--err)", ' data-action="off"' + eteint)), "c8");
  }

  function demarrages(lg, p) {
    var t = T[lg], h = p.diag && p.diag.host, lr = p.sys && p.sys.last_restart, rows = "";
    var dh = function (ms) { return S.dateHeure(ms, lg); };
    if (lr && nb(lr.previous_exit_ms) !== null) {
      var c = lg === "fr" ? lr.cause : t.causes[lr.kind] || lr.kind;
      rows += S.kv(dh(lr.previous_exit_ms), t.programme + " : " + c);
    } else if (lr && lr.kind) {
      rows += S.kv(t.programme, lg === "fr" ? lr.cause : t.causes[lr.kind] || lr.kind);
    }
    var boots = h && Array.isArray(h.boots) ? h.boots : null;
    // boots : le plus récent d'abord ; la cause d'un démarrage est la fin du précédent.
    (boots || []).slice(0, 5).forEach(function (b, k) {
      var prec = boots[k + 1], fin = prec ? prec.end : null;
      var v = !prec ? t.machine : fin === "propre" ? t.finPropre : fin === "brutale" ? t.finBrutale : t.finInconnue;
      if (k === 0) { v += " · " + t.enCours; }
      if (nb(b.started_ms) !== null) { rows += S.kv(dh(b.started_ms), v); }
    });
    if (!rows) {
      return S.carteVide({ lg: lg, icone: "clock", titre: t.demarrages, etat: boots ? "vide" : "inconnu", texte: boots ? t.aucunDemarrage : t.demarragesInconnus, cls: "c4" });
    }
    return S.card("clock", t.demarrages, "", rows, "c4");
  }

  function appareils(lg, p) {
    var t = T[lg], l = p.login, ses = l && Array.isArray(l.sessions) ? l.sessions : null, corps;
    if (!ses || !l.logged_in || (l.configured && !l.origine && l.has_session === false)) {
      corps = '<p style="margin:0;font-size:14px;color:var(--ink2)">' + esc(t.nonConnecte) + "</p>";
    } else if (!ses.length) {
      corps = '<p style="margin:0;font-size:14px;color:var(--ink2)">' + esc(t.aucunAppareil) + "</p>";
    } else {
      var rows = ses.map(function (s) {
        var cu = s.current === true;
        var ag = String(s.agent || "—");
        return '<tr><td title="' + esc(ag) + '">' + esc(ag.length > 60 ? ag.slice(0, 59) + "…" : ag) + (cu ? " (" + esc(t.celuiCi) + ")" : "") + '</td><td class="m">' + esc(s.peer || "—") + '</td><td class="m">' + esc(s.created_utc ? S.dateHeure(Date.parse(s.created_utc), lg) : "—") +
          '</td><td class="m">' + esc(s.last_seen_utc ? S.dateHeure(Date.parse(s.last_seen_utc), lg) : "—") + "</td><td>" +
          (cu ? "" : '<button type="button" class="ib" data-deco="' + esc(s.id) + '" aria-label="' + esc(t.deconnecter + " " + (s.agent || s.peer || "")) + '">' + S.ico("off", 16) + "</button>") + "</td></tr>";
      });
      corps = S.tbl(t.appCols, rows, 620) + '<div style="margin-top:14px">' + S.btn(t.tous, "off", "ghost", null, " data-tous") + "</div>";
    }
    return S.card("user", t.appareils, "", '<p style="margin:0 0 14px;font-size:14px;line-height:1.55;color:var(--ink2)">' + esc(t.appareilsTexte) + "</p>" + corps, "c12");
  }

  function contenu(lg, d) {
    var t = T[lg], p = d.page || {};
    var html = S.pageHead(t.h1, t.intro, "") + '<div class="g">' + actions(lg, p) + demarrages(lg, p) + "</div>" +
      "\n<!-- vigie:ajouts -->\n" + '<div class="g" style="margin-top:16px">' + appareils(lg, p) + "</div>";
    return S.inks(S.svgvars(html));
  }

  function agir(o, quoi) {
    var lg = o.langue(), t = T[lg];
    var ok = quoi === "off" ? S.btn(t.offBtn, "stop", "solid", "var(--err)", " data-ok") : S.btn(quoi === "prog" ? t.prog : t.mach, "retry", "solid", "var(--ink)", " data-ok");
    var texte = quoi === "prog" ? t.progTexte : quoi === "mach" ? t.machTexte : t.offTexte;
    S.ouvrir(o, S.fenetreHtml(t.confirmer[quoi], "<p>" + esc(texte) + "</p>", S.annulerBtn(lg) + ok), function (dlg) {
      dlg.querySelector("[data-ok]").addEventListener("click", function (ev) {
        ev.currentTarget.disabled = true;
        var req = quoi === "prog" ? o.api("/api/system/restart", { methode: "POST", corps: {} })
          : o.api("/api/system/power", { methode: "POST", corps: { action: quoi === "mach" ? "reboot" : "poweroff" } });
        req.then(function (r) {
          S.ouvrir(o, S.resultatHtml("ok", t.demande[quoi], t.demandeTexte[quoi](r && nb(r.restart_in_s) !== null ? r.restart_in_s : 2), S.fermerBtn(lg, true)));
        }, function (e) {
          S.ouvrir(o, S.resultatHtml("err", t.refus, S.message(e), S.fermerBtn(lg, true)));
        });
      });
    });
  }

  function deconnecter(o, corps, tous) {
    var lg = o.langue(), t = T[lg];
    o.api("/api/logout", { methode: "POST", corps: corps }).then(function (r) {
      S.ouvrir(o, S.resultatHtml("ok", tous ? t.faitTous : t.fait, t.faitTexte(r && nb(r.revoked) !== null ? r.revoked : 0), S.fermerBtn(lg, true)));
    }, function (e) { S.ouvrir(o, S.resultatHtml("err", t.refus, S.message(e), S.fermerBtn(lg, true))); });
  }

  function brancher(main, d, o) {
    if (!main) { return; }
    main.querySelectorAll("[data-action]").forEach(function (b) { b.addEventListener("click", function () { agir(o, b.getAttribute("data-action")); }); });
    main.querySelectorAll("[data-deco]").forEach(function (b) { b.addEventListener("click", function () { b.disabled = true; deconnecter(o, { id: b.getAttribute("data-deco") }, false); }); });
    var tous = main.querySelector("[data-tous]");
    if (tous) {
      tous.addEventListener("click", function () {
        var lg = o.langue(), t = T[lg];
        S.ouvrir(o, S.fenetreHtml(t.tousTitre, "<p>" + esc(t.tousTexte) + "</p>", S.annulerBtn(lg) + S.btn(t.tous, "off", "solid", "var(--err)", " data-ok")), function (dlg) {
          dlg.querySelector("[data-ok]").addEventListener("click", function (ev) { ev.currentTarget.disabled = true; deconnecter(o, { all: true }, true); });
        });
      });
    }
  }

  Vigie.page({ onglet: "systeme.html", sous: "systeme-arret.html", titre: { fr: "Système", en: "System" }, intervalle: 15000, injoignable: false,
    charger: charger, contenu: contenu, brancher: brancher });
})();

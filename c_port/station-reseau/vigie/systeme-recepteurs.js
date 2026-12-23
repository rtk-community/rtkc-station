// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Système », sous-onglet « Récepteurs ». Design : dessin
// systeme-recepteurs.html (generateur/subpages.py sys_recepteurs). Une carte par chaîne. Sources :
// /api/vigie (matériel annoncé par le récepteur, message 1033), /api/status (entrée et son état),
// /api/settings (antenne déclarée, adresse de l'entrée), /api/system (micrologiciel proposé par le
// hub), /api/receiver/webui (relais vers la page web du récepteur, POST …/open et …/close). Ajouts :
// un lien par récepteur vers sa page d'entretien (systeme-entretien.html?recepteur=<chaîne>). Le
// micrologiciel d'un récepteur s'installe par le hub, dans la fenêtre qu'il fixe (contrat 17) : la
// page le montre, sans bouton qui l'installerait sans lui.
// Ajout propre au C (REGLES.md § 7) : carte « Récepteurs expérimentaux » (réglage
// recepteurs_experimentaux de /api/vigie/settings, coupé par défaut ; POST /api/vigie/settings pour
// l'activer ou le couper). Activé, /api/vigie donne pour chaque chaîne `experimental` (Quectel LG290P,
// Septentrio mosaic-G5 P3H ou P6, reconnus par le nom du port ou le message 1033). Reconnaissance seulement : aucune commande
// n'est envoyée au récepteur.
/* global Vigie, VigieSys */
(function () {
  "use strict";
  var S = VigieSys, esc = S.esc, nb = S.nb;
  var MOSAIC_USB = "192.168.3.1:80"; // page web d'un mosaic-X5 branché en USB (webrelay.rs)

  var T = {
    fr: {
      h1: "Récepteurs branchés", intro: "Le matériel vu par le boîtier. Pour régler un récepteur, passez par Réglages.",
      surMax: function (n, m) { return "Chaînes configurées · " + n + (m === null ? "" : " sur " + m + " au maximum"); },
      reception: function (n) { return n === null ? "Réception inconnue" : "En réception · " + n; },
      nombreInconnu: "Nombre de chaînes inconnu",
      titre: function (k, l) { return k + " · " + l; }, branche: "Branché", muet: "Ne reçoit rien", sansEntree: "Sans entrée",
      modele: "Modèle", port: "Port", micro: "Micrologiciel", antenne: "Antenne",
      nonAnnonce: "non annoncé (message 1033)", nonDeclaree: "non déclarée", aucune: "aucune entrée réglée",
      dispo: function (v) { return "Micrologiciel " + v + " disponible"; }, mettreAJour: "Mettre à jour",
      parHub: "Il s'installe par le hub, dans la fenêtre qu'il a fixée : rien à faire ici.",
      ouvrir: "Ouvrir l’interface du récepteur", ouvert: "Interface du récepteur ouverte",
      ouvertTexte: function (l, m) { return "Relais ouvert pour cet appareil, " + m + " min au plus : " + l + ". Ce que vous changez là-bas s'applique au récepteur, la Station n'y écrit rien."; },
      suivre: "Ouvrir la page", fermerRelais: "Fermer le relais", refus: "Relais refusé",
      vide: "Aucun récepteur : branchez-en un, puis ajoutez-le dans Réglages.",
      gerer: "Gestion et maintenance", gererMeta: "entretien, ajout et retrait",
      gererTexte: "Entretien d'un récepteur (configuration, micrologiciel par fichier, débit du port, mesure de la position) : sa page d'entretien, ci-dessous. Ajouter un récepteur : Réglages › Station. Suspendre, reprendre ou retirer un récepteur : Réglages, page du récepteur.",
      entretien: function (k, l) { return "Ouvrir la page du récepteur " + k + " · " + l; },
      allerGerer: "Réglages › Station", relaisOuvert: function (c, m) { return "Relais ouvert vers " + c + ", encore " + m + " min."; },
      exp: "Récepteurs expérimentaux", expChip: "Expérimental",
      expTexte: "Reconnaît le module Quectel LG290P et les Septentrio mosaic-G5 P3H et P6 (par le nom du port USB ou le message 1033). La Station lit seulement leurs corrections RTCM 3 (MSM) comme pour tout récepteur ; elle ne leur envoie aucune commande : réglez la sortie RTCM 3 avec l'outil du fabricant. Non essayé sur de vrais modules.",
      expEtat: "État", expCoupe: "coupé (par défaut)", expActif: "activé", expInconnu: "inconnu (connectez-vous pour le lire)",
      expAucun: "Aucun récepteur expérimental reconnu.", expVu: function (k, l, m, src) { return k + " · " + l + " : " + m + " (reconnu par " + (src === "1033" ? "le message 1033" : "le nom du port") + ")"; },
      expActiver: "Activer", expCouper: "Couper", expOk: "Réglage enregistré.", expRefus: "Réglage refusé"
    },
    en: {
      h1: "Connected receivers", intro: "The hardware seen by the box. To set up a receiver, go to Settings.",
      surMax: function (n, m) { return "Configured streams · " + n + (m === null ? "" : " of " + m + " at most"); },
      reception: function (n) { return n === null ? "Reception unknown" : "Receiving · " + n; },
      nombreInconnu: "Unknown stream count",
      titre: function (k, l) { return k + " · " + l; }, branche: "Connected", muet: "Receives nothing", sansEntree: "No input",
      modele: "Model", port: "Port", micro: "Firmware", antenne: "Antenna",
      nonAnnonce: "not reported (message 1033)", nonDeclaree: "not declared", aucune: "no input set",
      dispo: function (v) { return "Firmware " + v + " available"; }, mettreAJour: "Update",
      parHub: "It is installed by the hub, within the window the hub set: nothing to do here.",
      ouvrir: "Open the receiver's own page", ouvert: "Receiver interface open",
      ouvertTexte: function (l, m) { return "Relay open for this device, " + m + " min at most: " + l + ". What you change there applies to the receiver; the Station writes nothing there."; },
      suivre: "Open the page", fermerRelais: "Close the relay", refus: "Relay refused",
      vide: "No receiver: connect one, then add it in Settings.",
      gerer: "Management and maintenance", gererMeta: "maintenance, adding and removing",
      gererTexte: "Maintenance of a receiver (configuration, firmware from a file, port speed, position measurement): its maintenance page, below. Adding a receiver: Settings › Station. Pausing, resuming or removing a receiver: Settings, the receiver's page.",
      entretien: function (k, l) { return "Open the page of receiver " + k + " · " + l; },
      allerGerer: "Settings › Station", relaisOuvert: function (c, m) { return "Relay open to " + c + ", " + m + " min left."; },
      exp: "Experimental receivers", expChip: "Experimental",
      expTexte: "Recognises the Quectel LG290P module and the Septentrio mosaic-G5 P3H and P6 (from the USB port name or message 1033). The Station only reads their RTCM 3 (MSM) corrections, as for any receiver; it sends them no command: set the RTCM 3 output with the maker's tool. Not tried on real modules.",
      expEtat: "State", expCoupe: "off (default)", expActif: "on", expInconnu: "unknown (sign in to read it)",
      expAucun: "No experimental receiver recognised.", expVu: function (k, l, m, src) { return k + " · " + l + ": " + m + " (recognised by " + (src === "1033" ? "message 1033" : "the port name") + ")"; },
      expActiver: "Turn on", expCouper: "Turn off", expOk: "Setting saved.", expRefus: "Setting refused"
    }
  };

  function lire(api, chemin) { return api(chemin).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); }
  function charger(api) {
    return Promise.all([lire(api, "/api/settings"), lire(api, "/api/system"), lire(api, "/api/receiver/webui"), lire(api, "/api/vigie/settings")])
      .then(function (r) { return { cfg: r[0], sys: r[1], web: r[2], vg: r[3] }; });
  }

  function cible(cp) {
    var e = cp && Array.isArray(cp.inputs) ? cp.inputs.filter(function (i) { return i.kind === "tcp" && i.address; })[0] : null;
    return e ? String(e.address).replace(/:\d+$/, "") + ":80" : MOSAIC_USB;
  }

  function entree(d, id) {
    var st = (d.status && Array.isArray(d.status.pipelines) ? d.status.pipelines : []).filter(function (x) { return x.id === id; })[0] || {};
    return Array.isArray(st.inputs) ? st.inputs[nb(st.active_input) || 0] || st.inputs[0] : null;
  }
  function carte(lg, k, ch, d) {
    var t = T[lg], p = d.page, id = ch.id;
    var cp = (p.cfg && Array.isArray(p.cfg.pipelines) ? p.cfg.pipelines : []).filter(function (x) { return x.id === id; })[0] || {};
    var e = entree(d, id);
    var chip = !e ? S.chipc("mut", t.sansEntree) : e.state === "receiving" ? S.chipc("ok", t.branche) : S.chipc("err", t.muet);
    var rx = ch.receiver || {}, sta = cp.station || {};
    var ant = rx.antenna || sta.antenna || t.nonDeclaree;
    var body = S.kv(t.modele, rx.model || t.nonAnnonce) + S.kv(t.port, e ? e.label || "—" : t.aucune) + S.kv(t.micro, rx.firmware || t.nonAnnonce) + S.kv(t.antenne, ant);
    var hu = (p.sys && Array.isArray(p.sys.hub_updates) ? p.sys.hub_updates : []).filter(function (h) { return h.pipeline === id && h.receiver_update; })[0];
    if (hu) {
      var v = hu.receiver_update.version || hu.receiver_update.firmware || "?";
      body += '<div style="display:flex;gap:10px;align-items:center;flex-wrap:wrap;margin-top:14px;padding:12px;border-radius:12px;background:' + S.a("var(--G)", 8) + ";border:1px solid " + S.a("var(--G)", 35) + '">' +
        S.ico("down", 18, "var(--G)", 2) + '<span style="flex:1 1 160px;font-size:13.5px">' + esc(t.dispo(v)) + " " + esc(t.parHub) + "</span>" +
        S.btn(t.mettreAJour, "down", "ghost", null, ' disabled title="' + esc(t.parHub) + '"') + "</div>";
    }
    body += '<div style="margin-top:14px">' + S.btn(t.ouvrir, "arrow", "ghost", null, ' data-webui="' + esc(cible(cp)) + '" aria-label="' + esc(t.ouvrir + " · R" + (k + 1) + " · " + (ch.label || id)) + '"') + "</div>";
    return S.card("antenna", t.titre(k + 1, ch.label || id), { html: chip }, body, "c4");
  }

  // Carte propre au C : récepteurs expérimentaux (coupé par défaut).
  function carteExp(lg, d, chs) {
    var t = T[lg], vg = d.page.vg, on = !!(vg && vg.recepteurs_experimentaux);
    var etat = !vg ? t.expInconnu : on ? t.expActif : t.expCoupe;
    var vus = on ? chs.map(function (c, k) { return c.experimental ? t.expVu(k + 1, c.label || c.id, c.experimental.model, c.experimental.source) : null; })
      .filter(function (x) { return x; }) : [];
    var corps = '<p style="margin:0 0 12px;font-size:14px;line-height:1.55;color:var(--ink2)">' + esc(t.expTexte) + "</p>" + S.kv(t.expEtat, etat) +
      (on ? '<p data-exp-vus style="margin:12px 0 0;font-size:14px;line-height:1.55;color:var(--ink2)">' + (vus.length ? vus.map(esc).join("<br>") : esc(t.expAucun)) + "</p>" : "") +
      (vg ? '<div style="margin-top:14px">' + S.btn(on ? t.expCouper : t.expActiver, "sliders", "ghost", null, ' data-exp="' + (on ? "0" : "1") + '"') + "</div>" : "");
    return '<div class="g" style="margin-top:16px">' + S.card("antenna", t.exp, { html: S.chipc("warn", t.expChip) }, corps, "c12") + "</div>";
  }

  function contenu(lg, d, o) {
    var t = T[lg], chs = o.chaines(d);
    // Une chaîne déclarée peut être dérivée, muette ou privée de relevé.
    var liste = d.vigie && Array.isArray(d.vigie.pipelines);
    var entrees = chs.map(function (ch) { return entree(d, ch.id); });
    var actifs = liste && entrees.every(function (e) { return e && e.state; }) ?
      entrees.filter(function (e) { return e.state === "receiving"; }).length : null;
    var bilan = liste ? t.surMax(chs.length, nb(d.vigie.max_receivers)) : t.nombreInconnu;
    var cartes = chs.length ? chs.map(function (c, k) { return carte(lg, k, c, d); }).join("")
      : S.carteVide({ lg: lg, icone: "antenna", titre: t.h1, etat: "vide", texte: t.vide, cls: "c12" });
    var web = d.page.web || {};
    var relais = web.open ? '<p role="status" style="margin:0 0 12px;font-size:14px;color:var(--ink2)">' + esc(t.relaisOuvert(web.target || "?", Math.ceil((nb(web.remaining_s) || 0) / 60))) + "</p>" +
      S.btn(t.fermerRelais, null, "ghost", null, " data-fermer-relais") : "";
    var html = S.pageHead(t.h1, t.intro, '<span style="font-size:13px;color:var(--mut)">' + esc(bilan) + "<br>" + esc(t.reception(actifs)) + "</span>") +
      '<div class="g">' + cartes + "</div>" +
      "\n<!-- vigie:ajouts -->\n" +
      '<div class="g" style="margin-top:16px">' + S.card("sliders", t.gerer, t.gererMeta,
        relais + '<p style="margin:' + (relais ? "14px" : "0") + ' 0 14px;font-size:14px;line-height:1.55;color:var(--ink2)">' + esc(t.gererTexte) + "</p>" +
        '<div style="display:flex;gap:10px;flex-wrap:wrap">' + chs.map(function (c, k) {
          return S.lienBtn(t.entretien(k + 1, c.label || c.id), "systeme-entretien.html?recepteur=" + encodeURIComponent(c.id), "arrow");
        }).join("") + S.lienBtn(t.allerGerer, "reglages-station.html", "arrow") + "</div>", "c12") + "</div>" + carteExp(lg, d, chs);
    return S.inks(S.svgvars(html));
  }

  function lien(port) { return (location.protocol === "https:" ? "http:" : location.protocol) + "//" + location.hostname + ":" + port + "/"; }

  function brancher(main, d, o) {
    if (!main) { return; }
    main.querySelectorAll("[data-webui]").forEach(function (b) {
      b.addEventListener("click", function () {
        var lg = o.langue(), t = T[lg];
        b.disabled = true;
        o.api("/api/receiver/webui/open", { methode: "POST", corps: { target: b.getAttribute("data-webui") } }).then(function (r) {
          var l = lien(r && r.port);
          S.ouvrir(o, S.resultatHtml("ok", t.ouvert, t.ouvertTexte(l, Math.ceil((nb(r && r.remaining_s) || 1800) / 60)),
            S.btn(t.fermerRelais, null, "ghost", null, " data-fermer-relais") + S.lienBtn(t.suivre, l, "arrow", "var(--ink)")), function (dlg) {
            var a = dlg.querySelector("a[href]");
            if (a) { a.setAttribute("target", "_blank"); a.setAttribute("rel", "noopener"); }
            relaisFermer(dlg, o);
          });
        }, function (e) {
          S.ouvrir(o, S.resultatHtml("err", t.refus, S.message(e), S.fermerBtn(lg, true)));
        });
      });
    });
    relaisFermer(main, o);
    main.querySelectorAll("[data-exp]").forEach(function (b) {
      b.addEventListener("click", function () {
        var t = T[o.langue()];
        b.disabled = true;
        o.api("/api/vigie/settings", { methode: "POST", corps: { recepteurs_experimentaux: b.getAttribute("data-exp") === "1" } }).then(function () {
          S.ouvrir(o, S.resultatHtml("ok", t.expOk, "", S.fermerBtn(o.langue(), true)));
        }, function (e) {
          b.disabled = false;
          S.ouvrir(o, S.resultatHtml("err", t.expRefus, S.message(e), S.fermerBtn(o.langue(), true)));
        });
      });
    });
  }
  function relaisFermer(el, o) {
    var f = el.querySelector("[data-fermer-relais]");
    if (f) {
      f.addEventListener("click", function () {
        f.disabled = true;
        o.api("/api/receiver/webui/close", { methode: "POST", corps: { action: "close" } }).then(function () { S.fermer(o); }, function () { S.fermer(o); });
      });
    }
  }

  Vigie.page({ onglet: "systeme.html", sous: "systeme-recepteurs.html", titre: { fr: "Système", en: "System" }, intervalle: 10000, injoignable: false,
    charger: charger, contenu: contenu, brancher: brancher });
})();

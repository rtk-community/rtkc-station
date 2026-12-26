// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Diagnostics », page « OSNMA » (authentification Galileo).
// Page sans dessin : composée avec les classes et les éléments communs des pages voisines
// (reglages-commun.js). Données : GET /api/osnma (réglages, et par chaîne l'état lu dans le récepteur,
// les satellites authentifiés ou refusés, la date de la dernière lecture, le blocage en cours) ;
// écriture : POST /api/osnma/settings (mot de passe de la Station) : actif, alerte, delai_s et
// bloquer (option de blocage, désactivée par défaut). Rien n'est jamais envoyé au récepteur : le
// blocage ne filtre que la copie transmise par la Station.
/* global Vigie, VR */
(function () {
  "use strict";
  var PERIME_S = 300;   // une lecture plus vieille est dite périmée
  var DELAI_MIN = 30, DELAI_MAX = 86400;
  var T = {
    fr: {
      h1: "Authentification Galileo (OSNMA)",
      sous: "L’état d’authentification que le récepteur calcule lui-même. La Station le lit et l’affiche ; elle ne commande jamais le récepteur.",
      retour: "Diagnostics des récepteurs",
      etat: "État par récepteur", etatMeta: function (n) { return n + (n > 1 ? " récepteurs" : " récepteur"); },
      cols: ["Récepteur", "État", "Satellites authentifiés", "Satellites refusés", "Écartés de la copie", "Dernière lecture"],
      etats: { authentifie: "Authentifié", nonauth: "Non authentifié", echec: "Échec", usurpation: "Usurpation", nondispo: "Non disponible",
        desactive: "Désactivé dans le récepteur", attente: "En cours d’initialisation", perime: "Périmé", retard: "Lecture en retard" },
      detail: { usurpation: "le récepteur refuse des satellites Galileo : brouillage ou leurrage possible",
        echec: "le récepteur n’arrive pas à authentifier la navigation Galileo",
        nonauth: "aucune authentification depuis plus longtemps que le délai réglé",
        nondispo: "ce récepteur ne donne pas d’état OSNMA (récepteur sans OSNMA, ou bloc non émis)",
        perime: "la dernière lecture date de plus de 5 minutes", retard: "aucun bloc récent du récepteur" },
      aucun: "aucun", il: function (s) { return "il y a " + s + " s"; },
      coupeT: "Lecture désactivée", coupeX: "L’état OSNMA n’est pas lu tant que la lecture est désactivée. Activez-la dans les réglages ci-dessous.",
      vide: "Aucun récepteur déclaré.",
      reglages: "Réglages", reglagesMeta: "désactivés par défaut",
      actif: "Lire l’état OSNMA", actifTxt: "Lit le bloc d’état que le récepteur écrit dans son flux (Septentrio). Un récepteur sans OSNMA donne « non disponible », sans erreur.",
      alerte: "Lever une alerte", alerteTxt: "Note l’échec, l’usurpation et le non-authentifié prolongé au journal des états, et les envoie au hub. C’est une alerte : rien n’est coupé.",
      bloquer: "Bloquer la copie transmise (option)", bloquerTxt: "Retire de la copie que la Station transmet ou sert les satellites Galileo refusés par le récepteur, ou restés sans authentification plus longtemps que le délai alors que l’OSNMA du récepteur est en service. Reprise automatique. Les enregistrements ne sont pas touchés.",
      on: "activé", off: "coupé", defOff: "Désactivé par défaut",
      delai: "Délai avant alerte ou blocage (secondes)", delaiTxt: "Durée pendant laquelle un satellite non authentifié est toléré.",
      hint: "Entre " + DELAI_MIN + " et " + DELAI_MAX + " s.", mauvais: function (v) { return "« " + v + " » : un nombre entier de secondes, entre " + DELAI_MIN + " et " + DELAI_MAX + "."; },
      aucunChg: "Aucun changement.", n: function (k) { return k > 1 ? k + " changements à enregistrer." : "1 changement à enregistrer."; },
      corriger: "Corrigez le délai avant d’enregistrer.", enregistrer: "Enregistrer", ok: "Enregistré.",
      garde: "Garde-fous du blocage",
      g1: "Aucune commande n’est jamais envoyée au récepteur : seule la copie transmise est filtrée.",
      g2: "Sans information sûre (récepteur sans OSNMA, bloc de plus de 30 s, OSNMA en initialisation ou en échec), rien n’est écarté.",
      g3: "Un satellite écarté est repris dès que la condition cesse (après 10 s) ; chaque blocage et chaque levée sont notés au journal des états.",
      g4: "Les messages sans satellite écarté passent sans un octet changé.",
      blocT: "Blocage en cours", blocMeta: function (b) { return b.enabled ? "option activée" : "option désactivée"; },
      blocRien: "Aucun satellite n’est écarté en ce moment.",
      compteurs: function (b) { return b.rewritten_messages + " messages réécrits, " + b.dropped_messages + " supprimés, " + b.dropped_satellites + " satellites écartés (copies, depuis le démarrage)"; }
    },
    en: {
      h1: "Galileo authentication (OSNMA)",
      sous: "The authentication state the receiver computes itself. The Station reads and shows it; it never commands the receiver.",
      retour: "Receiver diagnostics",
      etat: "State per receiver", etatMeta: function (n) { return n + (n > 1 ? " receivers" : " receiver"); },
      cols: ["Receiver", "State", "Authenticated satellites", "Rejected satellites", "Removed from the copy", "Last reading"],
      etats: { authentifie: "Authenticated", nonauth: "Not authenticated", echec: "Failed", usurpation: "Spoofing", nondispo: "Not available",
        desactive: "Off in the receiver", attente: "Initialising", perime: "Stale", retard: "Reading late" },
      detail: { usurpation: "the receiver rejects Galileo satellites: jamming or spoofing possible",
        echec: "the receiver cannot authenticate the Galileo navigation",
        nonauth: "no authentication for longer than the set delay",
        nondispo: "this receiver gives no OSNMA state (receiver without OSNMA, or block not sent)",
        perime: "the last reading is more than 5 minutes old", retard: "no recent block from the receiver" },
      aucun: "none", il: function (s) { return s + " s ago"; },
      coupeT: "Reading is off", coupeX: "The OSNMA state is not read while reading is off. Turn it on in the settings below.",
      vide: "No receiver declared.",
      reglages: "Settings", reglagesMeta: "off by default",
      actif: "Read the OSNMA state", actifTxt: "Reads the status block the receiver writes in its stream (Septentrio). A receiver without OSNMA gives “not available”, without error.",
      alerte: "Raise an alert", alerteTxt: "Notes failure, spoofing and long-lasting non-authentication in the state log and sends them to the hub. It is an alert: nothing is cut.",
      bloquer: "Block the transmitted copy (option)", bloquerTxt: "Removes from the copy the Station transmits or serves the Galileo satellites the receiver rejects, or that stayed unauthenticated longer than the delay while the receiver’s OSNMA is running. Automatic resume. Recordings are not touched.",
      on: "on", off: "off", defOff: "Off by default",
      delai: "Delay before alert or blocking (seconds)", delaiTxt: "How long an unauthenticated satellite is tolerated.",
      hint: "Between " + DELAI_MIN + " and " + DELAI_MAX + " s.", mauvais: function (v) { return "“" + v + "”: a whole number of seconds, between " + DELAI_MIN + " and " + DELAI_MAX + "."; },
      aucunChg: "No change.", n: function (k) { return k > 1 ? k + " changes to save." : "1 change to save."; },
      corriger: "Fix the delay before saving.", enregistrer: "Save", ok: "Saved.",
      garde: "Blocking safeguards",
      g1: "No command is ever sent to the receiver: only the transmitted copy is filtered.",
      g2: "Without reliable information (receiver without OSNMA, block older than 30 s, OSNMA initialising or failed), nothing is removed.",
      g3: "A removed satellite is restored as soon as the condition ends (after 10 s); every blocking and every release is noted in the state log.",
      g4: "Messages without a removed satellite pass with not one byte changed.",
      blocT: "Blocking in progress", blocMeta: function (b) { return b.enabled ? "option on" : "option off"; },
      blocRien: "No satellite is removed right now.",
      compteurs: function (b) { return b.rewritten_messages + " messages rewritten, " + b.dropped_messages + " dropped, " + b.dropped_satellites + " satellites removed (copies, since start)"; }
    }
  };

  function liste(v, t) { return Array.isArray(v) ? (v.length ? v.join(" ") : t.aucun) : "—"; }
  // Catégorie affichée d'une chaîne : authentifié, non authentifié, échec, usurpation, non disponible…
  function categorie(c) {
    var al = c.alert || {}, age = typeof c.age_s === "number" ? c.age_s : null;
    if (c.state === "non_disponible") { return ["nondispo", "mut"]; }
    if (age !== null && age > PERIME_S) { return ["perime", "warn"]; }
    if (c.state === "perime") { return ["retard", "warn"]; }
    if (al.active && al.reason === "usurpation") { return ["usurpation", "err"]; }
    if (c.state === "echec") { return ["echec", "err"]; }
    if (Array.isArray(c.spoofed_sats) && c.spoofed_sats.length) { return ["usurpation", "err"]; }
    if (c.state === "desactive") { return ["desactive", "mut"]; }
    if (c.state === "en_service") { return ["authentifie", "ok"]; }
    if (al.active && al.reason === "non_authentifie") { return ["nonauth", "warn"]; }
    return ["attente", "mut"];
  }
  function horaire(c, lg, t) {
    if (typeof c.age_s !== "number") { return "—"; }
    var d = new Date(Date.now() - c.age_s * 1000), p2 = function (n) { return String(n).padStart(2, "0"); };
    return p2(d.getHours()) + ":" + p2(d.getMinutes()) + ":" + p2(d.getSeconds()) + " · " + t.il(Math.round(c.age_s));
  }
  function verifier(lg, v) {
    var n = VR.lireNombre(v);
    return n === null || Math.floor(n) !== n || n < DELAI_MIN || n > DELAI_MAX ? T[lg].mauvais(v) : null;
  }
  function ligneReglage(t, cle, titre, texte, on, def) {
    return '<div class="reg">' + VR.sw(on, titre + " : " + (on ? t.on : t.off), ' data-sw="' + cle + '"') +
      '<div style="flex:1 1 auto;min-width:0"><div class="rgt">' + VR.esc(titre) + '</div><div class="rgx">' + VR.esc(texte) + '</div></div><span class="etq" style="flex:none">' + VR.esc(def) + "</span></div>";
  }

  function etatCarte(lg, d) {
    var t = T[lg], o = d.page.osnma, ch = o && Array.isArray(o.chains) ? o.chains : [];
    if (!o || !o.enabled) {
      return VR.card("c12", VR.panelHead("eye", t.etat, "") + '<div class="vide" role="status"><span class="vi">' + VR.ico("clock", 20) + '</span><div style="min-width:0"><p class="vt">' +
        VR.esc(t.coupeT) + '</p><p class="vx">' + VR.esc(t.coupeX) + "</p></div></div>");
    }
    if (!ch.length) { return VR.card("c12", VR.panelHead("eye", t.etat, "") + VR.p(t.vide, "margin:0;font-size:14px;color:var(--mut)")); }
    var lignes = ch.map(function (c) {
      var k = categorie(c), b = c.blocking || {};
      var det = t.detail[k[0]] ? '<div style="font-size:12.5px;color:var(--mut);margin-top:3px">' + VR.esc(t.detail[k[0]]) + "</div>" : "";
      return "<tr><td>" + VR.esc(c.label || c.id) + "</td><td>" + VR.chipc(k[1], t.etats[k[0]]) + det + '</td><td class="m">' + VR.esc(liste(c.authenticated_sats, t)) +
        '</td><td class="m">' + VR.esc(liste(c.spoofed_sats, t)) + '</td><td class="m">' + VR.esc(liste(b.blocked_sats, t)) + '</td><td class="m">' + VR.esc(horaire(c, lg, t)) + "</td></tr>";
    });
    return VR.card("c12", VR.panelHead("eye", t.etat, t.etatMeta(ch.length)) + '<div class="tbl"><table style="min-width:760px"><thead><tr>' +
      t.cols.map(function (h) { return "<th>" + VR.esc(h) + "</th>"; }).join("") + "</tr></thead><tbody>" + lignes.join("") + "</tbody></table></div>");
  }

  function contenu(lg, d, o) {
    var t = T[lg], s = (d.page.osnma && d.page.osnma.settings) || {};
    var actif = String(VR.val("o:actif", !!s.actif)) === "true", alerte = String(VR.val("o:alerte", !!s.alerte)) === "true", bloquer = String(VR.val("o:bloquer", !!s.bloquer)) === "true";
    var dReel = String(s.delai_s || 600), dv = VR.val("o:delai_s", dReel), err = VR.modifie("o:delai_s", dReel) ? verifier(lg, dv) : null;
    var n = [["o:actif", String(!!s.actif)], ["o:alerte", String(!!s.alerte)], ["o:bloquer", String(!!s.bloquer)], ["o:delai_s", dReel]].filter(function (k) { return VR.modifie(k[0], k[1]); }).length;
    var head = VR.ph(t.h1, t.sous, '<a href="' + VR.esc(o.adresse("diagnostics-recepteurs.html")) + '" style="display:inline-flex;align-items:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;font:600 14px \'IBM Plex Sans\',sans-serif;color:var(--ink);border:1px solid var(--line)">' +
      VR.ico("arrow", 16, "currentColor", 2) + VR.esc(t.retour) + "</a>");
    var reg = VR.card("c8", VR.panelHead("sliders", t.reglages, t.reglagesMeta) +
      ligneReglage(t, "actif", t.actif, t.actifTxt, actif, t.defOff) + ligneReglage(t, "alerte", t.alerte, t.alerteTxt, alerte, t.defOff) +
      ligneReglage(t, "bloquer", t.bloquer, t.bloquerTxt, bloquer, t.defOff) +
      '<div class="reg"><span style="width:38px;flex:none"></span><div style="flex:1 1 auto;min-width:0"><div class="rgt">' + VR.esc(t.delai) + '</div><div class="rgx">' + VR.esc(t.delaiTxt) +
      '</div><div class="fg" style="margin-top:12px;max-width:320px">' + VR.fd({ label: t.delai, value: dv, k: "o:delai_s", hint: err || t.hint, bad: !!err, mod: VR.modifie("o:delai_s", dReel), attrs: ' inputmode="numeric"' }) + "</div></div></div>");
    var garde = VR.card("c4", VR.panelHead("check", t.garde) + '<ul style="margin:0;padding-left:20px;font-size:14px;line-height:1.75;color:var(--ink2)"><li>' +
      [t.g1, t.g2, t.g3, t.g4].map(VR.esc).join("</li><li>") + "</li></ul>");
    // Blocage en cours : première chaîne qui écarte quelque chose, sinon un total.
    var ch = d.page.osnma && Array.isArray(d.page.osnma.chains) ? d.page.osnma.chains : [], bl = "";
    if (s.actif) {
      var corps = ch.map(function (c) {
        var b = c.blocking || {};
        return VR.kv((c.label || c.id) + " · " + (b.enabled ? t.on : t.off), liste(b.blocked_sats, t)) + (b.enabled ? VR.p(t.compteurs(b), "margin:4px 0 0;font-size:12.5px;color:var(--mut)") : "");
      }).join("") || VR.p(t.blocRien, "margin:0;font-size:14px;color:var(--mut)");
      bl = VR.card("c12", VR.panelHead("stop", t.blocT, t.blocMeta({ enabled: !!s.bloquer })) + corps);
    }
    var barre = '<div class="save"><div style="flex:1 1 190px;font-size:14px;color:var(--ink2)"><span>' + VR.esc(err ? t.corriger : n ? t.n(n) : t.aucunChg) + "</span>" + VR.zoneMessage() + "</div>" +
      (err ? VR.btn(t.enregistrer, "check", "off") : VR.btn(t.enregistrer, "check", "pri", ' data-ra="enregistrer"')) + "</div>";
    return VR.inks(head + '<div class="g">' + etatCarte(lg, d) + reg + garde + bl + "</div>" + barre);
  }

  function brancher(main, d, o) {
    var lg = o.langue(), s = (d.page.osnma && d.page.osnma.settings) || {};
    VR.brancherChamps(main, o);
    main.querySelectorAll("[data-sw]").forEach(function (el) {
      VR.brancherSwitch(el, function () {
        var cle = el.getAttribute("data-sw"), k = "o:" + cle, reel = !!s[cle], cur = String(VR.val(k, reel)) === "true";
        if (!cur === reel) { delete VR.brouillon[k]; } else { VR.brouillon[k] = String(!cur); }
        o.rendre();
      });
    });
    main.querySelectorAll('[data-ra="enregistrer"]').forEach(function (b) {
      b.addEventListener("click", function () {
        var corps = {}, br = VR.brouillon;
        ["actif", "alerte", "bloquer"].forEach(function (c) { if (("o:" + c) in br) { corps[c] = br["o:" + c] === "true"; } });
        if ("o:delai_s" in br) { corps.delai_s = Number(VR.lireNombre(br["o:delai_s"])); }
        if (!Object.keys(corps).length) { VR.annoncer(o, T[lg].aucunChg, ""); return; }
        VR.ecrire(o, lg, "/api/osnma/settings", corps).then(function () {
          VR.oublier("o:");
          // L’activation ajoute une carte au-dessus de la barre. Attendre la
          // mise en page définitive avant de faire défiler la confirmation.
          return o.rafraichir().then(function () {
            VR.annoncer(o, T[o.langue()].ok, "ok");
          }, function (e) { VR.annoncer(o, VR.erreurTexte(lg, e), "err"); });
        }, function () { /* affiché */ });
      });
    });
  }

  Vigie.page({
    onglet: "diagnostics.html", sous: "diagnostics-recepteurs.html", titre: { fr: "Diagnostics", en: "Diagnostics" }, intervalle: 10000,
    charger: function (api) { return api("/api/osnma").then(function (r) { return { osnma: r }; }); },
    contenu: contenu, brancher: brancher
  });
})();

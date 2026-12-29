// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : éléments communs des pages « Réglages » (groupe reglages :
// reglages, reglages-r2…r4, reglages-station, reglages-avance, reglages-donnees, reglages-appairage,
// reglages-etats-vides). Design des dessins reglages*.html (générateur : pages.py reglages,
// subpages.py, appairage.py, complements.py, etats.py) ; mêmes éléments que leur générateur (field,
// card, panel_head, switch, btn, chipc, kv, save), avec les vraies valeurs de la Station (décision
// D6) et « inconnu » / « non disponible » avec la raison (D7).
//
// Écritures : POST /api/vigie/settings/apply (plusieurs changements, une seule écriture et un seul
// redémarrage, barre « Enregistrer ») et POST /api/settings/apply (un changement) ; la Station garde
// une copie de station.toml, note le changement au journal et démarre la relance annoncée.
// La coquille attend le retour du service. Les changements en cours de saisie restent dans la
// page (brouillon) tant qu'ils ne sont pas enregistrés ou annulés.
/* global Vigie */
var VR = (function () {
  "use strict";
  var MONO = "'IBM Plex Mono',ui-monospace,monospace";
  var DISP = "'Bricolage Grotesque','IBM Plex Sans',sans-serif";
  var ICON = {
    warn: '<path d="M12 3.5 22 20H2z"/><path d="M12 10v4.5M12 17.2v.3"/>',
    chip: '<rect x="6" y="6" width="12" height="12" rx="2"/><path d="M9.5 2.5v3.5M14.5 2.5v3.5M9.5 18v3.5M14.5 18v3.5M2.5 9.5H6M2.5 14.5H6M18 9.5h3.5M18 14.5h3.5"/>',
    antenna: '<path d="M12 21V11"/><circle cx="12" cy="9" r="2"/><path d="M7.5 13a6 6 0 0 1 0-8M16.500 5a6 6 0 0 1 0 8M4.500 15.500a10 10 0 0 1 0-13M19.500 2.500a10 10 0 0 1 0 13"/><path d="M8 21h8"/>',
    cast: '<path d="M12 20V12"/><path d="M8.500 15.500a5 5 0 1 1 7 0M5.500 18.500a9 9 0 1 1 13 0"/>',
    sliders: '<path d="M4 7h9M17 7h3M4 17h3M11 17h9"/><circle cx="15" cy="7" r="2"/><circle cx="9" cy="17" r="2"/>',
    plus: '<path d="M12 5v14M5 12h14"/>',
    db: '<ellipse cx="12" cy="6" rx="7.5" ry="3"/><path d="M4.5 6v12c0 1.7 3.4 3 7.5 3s7.5-1.3 7.5-3V6"/><path d="M4.5 12c0 1.7 3.4 3 7.5 3s7.5-1.3 7.5-3"/>',
    pin: '<circle cx="12" cy="12" r="3"/><path d="M12 2v4M12 18v4M2 12h4M18 12h4"/>',
    check: '<circle cx="12" cy="12" r="9"/><path d="m8 12.5 2.8 2.8L16.2 9.5"/>',
    home: '<path d="M3 11.5 12 4l9 7.5"/><path d="M5.5 10v9.5h13V10"/><path d="M10 19.5v-5h4v5"/>',
    hub: '<circle cx="12" cy="12" r="3"/><circle cx="4.500" cy="5" r="1.800"/><circle cx="19.500" cy="5" r="1.800"/><circle cx="4.500" cy="19" r="1.800"/><circle cx="19.500" cy="19" r="1.800"/><path d="m6 6.300 3.700 3.500M18 6.300l-3.700 3.500M6 17.700l3.700-3.500M18 17.700l-3.700-3.500"/>',
    bell: '<path d="M6 16.5V11a6 6 0 0 1 12 0v5.5l1.5 2h-15z"/><path d="M10 21h4"/>',
    user: '<circle cx="12" cy="8.500" r="3.500"/><path d="M5 20c.8-3.500 3.500-5.500 7-5.500s6.200 2 7 5.500"/>',
    down: '<path d="M12 4v11M7.500 11 12 15.500 16.500 11"/><path d="M4.500 20h15"/>',
    arrow: '<path d="M5 12h14M13.500 6.500 19 12l-5.500 5.500"/>',
    stop: '<path d="M8.2 3h7.6L21 8.2v7.6L15.8 21H8.2L3 15.800V8.2z"/><path d="m9 9 6 6M15 9l-6 6"/>',
    eye: '<path d="M2.5 12S6 5.5 12 5.5 21.5 12 21.5 12 18 18.5 12 18.5 2.5 12 2.5 12z"/><circle cx="12" cy="12" r="3"/>',
    x: '<path d="M6 6l12 12M18 6 6 18"/>',
    clock: '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3.500 2"/>',
    box: '<rect x="3" y="7" width="18" height="10" rx="2"/><path d="M7 12h.01M10.500 12h.01M15 12h3"/>',
    retry: '<path d="M20 12a8 8 0 1 1-2.600-5.900"/><path d="M20 4v5h-5"/>',
    link: '<path d="M10 14a4 4 0 0 0 5.700 0l3-3a4 4 0 0 0-5.700-5.700l-1 1"/><path d="M14 10a4 4 0 0 0-5.700 0l-3 3a4 4 0 0 0 5.700 5.700l1-1"/>',
    power: '<path d="M12 3v8"/><path d="M6.300 6.800a8 8 0 1 0 11.400 0"/>',
    help: '<circle cx="12" cy="12" r="9"/><path d="M9.500 9.500a2.500 2.500 0 1 1 3.500 2.300c-.700.300-1 .900-1 1.600v.600"/><path d="M12 17.200v.3"/>'
  };
  var esc = Vigie.esc;
  var nid = 0;

  function a(col, pct) { return "color-mix(in srgb," + col + " " + pct + "%,transparent)"; }
  function ico(n, s, col, sw) {
    return '<svg aria-hidden="true" width="' + (s || 20) + '" height="' + (s || 20) + '" viewBox="0 0 24 24" fill="none" stroke="' + (col || "currentColor") +
      '" stroke-width="' + (sw || 1.7) + '" stroke-linecap="round" stroke-linejoin="round" style="flex:none">' + ICON[n] + "</svg>";
  }
  // Encre des mots d'état (même règle que le générateur : color:var(--ok) → var(--okt)).
  function inks(html) { return html.replace(/(^|[^\w-])color:var\(--(ok|warn|err|G|E)\)/g, "$1color:var(--$2t)"); }
  function chipc(kind, text) {
    var col = { ok: "var(--ok)", warn: "var(--warn)", err: "var(--err)", mut: "var(--ink2)" }[kind];
    var ic = { ok: "check", warn: "warn", err: "stop", mut: "clock" }[kind];
    return '<span style="display:inline-flex;align-items:center;gap:6px;padding:4px 10px 4px 7px;border-radius:999px;border:1px solid ' + a(col, 33) +
      ";background:" + a(col, 10) + ";color:" + col + ';font-size:12.500px;font-weight:600;white-space:nowrap">' + ico(ic, 14, col, 2) + esc(text) + "</span>";
  }
  function panelHead(icon, title, meta) {
    var m = meta ? '<span style="margin-left:auto;font-family:' + MONO + ';font-size:12px;color:var(--mut);text-align:right">' + esc(meta) + "</span>" : "";
    return '<div style="display:flex;align-items:center;gap:10px;margin-bottom:18px"><span style="color:var(--mut);display:flex">' + ico(icon, 18) + "</span>" +
      '<h2 style="margin:0;font-family:' + DISP + ';font-size:18px;font-weight:600;letter-spacing:-.01em">' + esc(title) + "</h2>" + m + "</div>";
  }
  function card(cls, inner, attrs) { return '<section class="p ' + cls + '"' + (attrs || "") + ">" + inner + "</section>"; }
  // Bouton : kind « sec » (bordure), « pri » (encre), « danger » (rouge), « off » (désactivé, dessin).
  function btn(text, icon, kind, attrs) {
    var b = "display:inline-flex;align-items:center;justify-content:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;font:600 14px 'IBM Plex Sans',sans-serif;cursor:pointer;";
    var st = kind === "pri" ? "background:var(--ink);color:var(--onacc);border:1px solid var(--ink)"
      : kind === "danger" ? "background:var(--err);color:var(--onacc);border:1px solid var(--err)"
        : "background:transparent;color:var(--ink);border:1px solid var(--line)";
    if (kind === "off") {
      return '<button type="button" disabled' + (attrs || "") + " style=\"display:inline-flex;align-items:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;border:1px solid var(--line);background:var(--p2);color:var(--mut);font:600 14px 'IBM Plex Sans',sans-serif;cursor:not-allowed\">" +
        (icon ? ico(icon, 16, "currentColor", 2) : "") + esc(text) + "</button>";
    }
    return '<button type="button"' + (attrs || "") + ' style="' + b + st + '">' + (icon ? ico(icon, 16, "currentColor", 2) : "") + esc(text) + "</button>";
  }
  function kv(k, v, col) {
    return '<div style="display:flex;justify-content:space-between;gap:12px;align-items:baseline;padding:9px 0;border-top:1px solid var(--line)">' +
      '<span style="font-size:13px;color:var(--mut)">' + esc(k) + '</span><span style="font-family:' + MONO + ";font-size:13.500px;color:" + (col || "var(--ink)") +
      ';text-align:right">' + esc(v) + "</span></div>";
  }
  // Interrupteur : role=switch (amendement 4 du protocole, écart C1 listé), clavier et souris.
  function sw(on, label, attrs, off) {
    return '<span role="switch" tabindex="' + (off ? "-1" : "0") + '" aria-checked="' + (on ? "true" : "false") + '"' + (off ? ' aria-disabled="true"' : "") +
      ' aria-label="' + esc(label) + '"' + (attrs || "") + ' class="interrupteur"><span></span></span>';
  }
  // Champ (field du générateur) : o = {label, ctl ('input'|'select'), value, options [[v, l]],
  // hint, mod, bad, k (clé du brouillon), attrs, ro (lecture seule), type}.
  function fd(o) {
    var id = o.id || "v" + (++nid);
    var h = o.hint ? ' aria-describedby="' + id + 'h"' : "";
    var x = (o.k ? ' data-k="' + esc(o.k) + '"' : "") + (o.bad ? ' aria-invalid="true"' : "") + h + (o.attrs || "");
    var ctl;
    if (o.ctl === "select") {
      // Lecture seule : la seule valeur réelle est proposée (pas « disabled », absent des dessins).
      var ops = o.ro ? (o.options || []).filter(function (op) { return String(op[0]) === String(o.value); }) : (o.options || []);
      ctl = '<select id="' + id + '"' + x + (o.ro ? ' aria-readonly="true"' : "") + ">" + ops.map(function (op) {
        return '<option value="' + esc(op[0]) + '"' + (String(op[0]) === String(o.value) ? " selected" : "") + ">" + esc(op[1]) + "</option>";
      }).join("") + "</select>";
    } else {
      ctl = '<input id="' + id + '"' + (o.type ? ' type="' + o.type + '"' : "") + ' value="' + esc(o.value === null || o.value === undefined ? "" : o.value) + '"' + x + (o.ro ? " readonly" : "") + ">";
    }
    return '<div class="fd ' + [o.bad ? "bad" : "", o.mod ? "mod" : ""].filter(Boolean).join(" ") + '"><label for="' + id + '">' + esc(o.label) + "</label>" + ctl +
      (o.hint ? '<span class="hint" id="' + id + 'h">' + esc(o.hint) + "</span>" : "") + "</div>";
  }
  function ph(title, sub, right) {
    return '<div class="ph"><div><h1>' + esc(title) + "</h1><p>" + esc(sub) + '</p></div><div style="display:flex;gap:10px;flex-wrap:wrap;align-items:center">' + (right || "") + "</div></div>";
  }
  // Ligne d'interrupteur des « Fonctions » (avancé) et de l'appairage.
  function swRow(title, text, swHtml, first) {
    return '<div style="display:flex;align-items:center;gap:14px;padding:14px 0;border-top:1px solid var(--line)"><div style="flex:1;min-width:0"><div style="font-weight:600;font-size:14.5px">' +
      esc(title) + '</div><div style="font-size:13.5px;color:var(--ink2);line-height:1.5">' + esc(text) + "</div></div>" + swHtml + "</div>";
  }
  function p(text, style) { return '<p style="' + style + '">' + esc(text) + "</p>"; }

  // ---- nombres et textes
  function num(v, lg, dec) {
    if (typeof v !== "number" || !isFinite(v)) { return ""; }
    var s = dec === undefined ? String(v) : v.toFixed(dec);
    return lg === "fr" ? s.replace(".", ",") : s;
  }
  function lireNombre(s) {
    var t = String(s === null || s === undefined ? "" : s).trim().replace(",", ".");
    if (t === "" || !/^[-+]?\d*\.?\d+(e[-+]?\d+)?$/i.test(t)) { return null; }
    var n = Number(t);
    return isFinite(n) ? n : null;
  }
  function dateJournal(date, lg) {
    var ms = Date.parse(date);
    return Number.isFinite(ms) ? new Date(ms).toLocaleString(lg === "fr" ? "fr-FR" : "en-GB") : "—";
  }
  function changement(texte, lg) {
    // L'ajout automatique consigne aussi le protocole et le port dans le journal technique.
    if (/^premier récepteur détecté [(][^)]*[)] : chaîne base ajoutée/.test(texte)) {
      return lg === "fr" ? "Premier récepteur ajouté automatiquement" : "First receiver added automatically";
    }
    var enr = /^sortie (rinex|file) .* de la chaîne ([^ ]+) (suspendue|reprise)$/.exec(String(texte || ""));
    if (enr) {
      var arret = enr[3] === "suspendue", genre = enr[1] === "rinex" ? "RINEX" : lg === "fr" ? "RTCM brut" : "raw RTCM";
      return lg === "fr" ? "Enregistrement " + genre + " du récepteur " + enr[2] + (arret ? " arrêté" : " repris") :
        genre + " recording of receiver " + enr[2] + (arret ? " stopped" : " resumed");
    }
    return String(texte || "").replace(/^chaîne ([^ ]+) ajoutée/, "Récepteur $1 ajouté")
      .replace(/^chaîne ([^ ]+) (retirée|suspendue|reprise)/, function (_, id, etat) {
        return "Récepteur " + id + " " + ({ retirée: "retiré", suspendue: "suspendu", reprise: "réactivé" })[etat];
      }).replace(/^chaîne ([^ ]+) : /, "Récepteur $1 · ").replace(/ de la chaîne /g, " du récepteur ")
      .replace(/ à la chaîne /g, " au récepteur ").replace(/ dans la chaîne /g, " sur le récepteur ");
  }
  function libelle(d, id) {
    var l = d.vigie && d.vigie.pipelines ? d.vigie.pipelines.filter(function (x) { return x.id === id; })[0] : null;
    return l && l.label ? l.label : id;
  }
  // Base voisine : flux NTRIP que la station lit sans le diffuser (neighbor_add) ; l'enregistrer n'en fait
  // pas un récepteur de la station. Un groupe d'antenne ou un secours réglé à la main, si.
  function voisines(set) {
    return (set.pipelines || []).filter(function (q) {
      return parNtrip(q) && !(q.station || {}).antenna_group && !(q.secours || []).length &&
        (q.outputs || []).every(function (s) { return s.kind === "file" || s.kind === "rinex"; });
    });
  }
  // Entrée principale lue sur un caster (une entrée « ephemeris » n'est qu'un complément).
  function parNtrip(q) {
    var i = (q.inputs || []).filter(function (x) { return x.role !== "ephemeris"; })[0];
    return !!i && i.kind === "ntrip";
  }
  // Secours `ids` du récepteur `id` : la Station prend le premier vivant de la liste. Les récepteurs
  // branchés ici ou déclarés sur la même antenne d'abord, dans leur ordre ; les flux NTRIP ensuite,
  // qu'ils aient des sorties ou non.
  function ordreSecours(set, id, ids) {
    var ch = function (x) { return (set.pipelines || []).filter(function (q) { return q.id === x; })[0] || {}; };
    var groupe = (ch(id).station || {}).antenna_group;
    var loin = function (x) { var q = ch(x); return parNtrip(q) && !(groupe && (q.station || {}).antenna_group === groupe); };
    return ids.filter(function (x) { return !loin(x); }).concat(ids.filter(loin));
  }
  // Chaînes propres (récepteurs) des réglages, dans l'ordre de station.toml.
  function recepteurs(set) {
    return (set && set.pipelines || []).filter(function (q) { return !q.derived; });
  }

  // ---- brouillon (changements saisis, pas encore enregistrés)
  var brouillon = {};
  // Valeur réelle de chaque champ du brouillon, notée au dessin (modifie) : rechoisir la valeur réelle
  // n'est pas un changement.
  var reels = {};
  function chaine(v) { return String(v === null || v === undefined ? "" : v); }
  function val(k, reel) { return Object.prototype.hasOwnProperty.call(brouillon, k) ? brouillon[k] : reel; }
  function modifie(k, reel) { reels[k] = chaine(reel); return Object.prototype.hasOwnProperty.call(brouillon, k) && String(brouillon[k]) !== chaine(reel); }
  function oublier(prefixe) { Object.keys(brouillon).forEach(function (k) { if (!prefixe || k.indexOf(prefixe) === 0) { delete brouillon[k]; } }); }
  // Nombre de vrais changements (valeur différente de la valeur réelle) dont la clé commence par `prefixe`.
  function compter(prefixe) {
    return Object.keys(brouillon).filter(function (k) {
      return k.indexOf(prefixe) === 0 && !(Object.prototype.hasOwnProperty.call(reels, k) && String(brouillon[k]) === reels[k]);
    }).length;
  }
  // Après un envoi accepté : retire du brouillon ce qui est parti (`soumis`), garde ce qui a été saisi
  // depuis ; faux s'il reste une saisie plus récente.
  function ranger(soumis, prefixe) {
    Object.keys(soumis).forEach(function (k) { if (k.indexOf(prefixe) === 0 && soumis[k] === brouillon[k]) { delete brouillon[k]; } });
    return !Object.keys(brouillon).some(function (k) { return k.indexOf(prefixe) === 0; });
  }
  // Relie les champs data-k : la saisie reste dans le brouillon ; la page est redessinée au
  // changement (barre « Enregistrer », champs modifiés). Un champ data-note est noté sans redessiner : ce
  // qui est saisi dans les autres formulaires de la page reste.
  function brancherChamps(main, o, saisir) {
    main.querySelectorAll("[data-k]").forEach(function (el) {
      if (el.tagName !== "INPUT" && el.tagName !== "SELECT") { return; }
      function noter() {
        var k = el.getAttribute("data-k");
        if (Object.prototype.hasOwnProperty.call(reels, k) && String(el.value) === reels[k]) { delete brouillon[k]; } else { brouillon[k] = el.value; }
      }
      if (el.hasAttribute("data-note")) {
        var suivre = function () { noter(); el.closest(".fd").classList.toggle("mod", Object.prototype.hasOwnProperty.call(brouillon, el.getAttribute("data-k"))); };
        el.addEventListener("input", suivre); el.addEventListener("change", suivre);
        return;
      }
      if (saisir && el.tagName === "INPUT") {
        el.addEventListener("input", function () { noter(); saisir(); });
      }
      el.addEventListener("change", function () { noter(); o.rendre(); });
    });
  }
  // Interrupteurs : clic, Entrée ou Espace.
  function brancherSwitch(el, fn) {
    if (!el || el.getAttribute("aria-disabled") === "true") { return; }
    el.addEventListener("click", fn);
    el.addEventListener("keydown", function (ev) { if (ev.key === " " || ev.key === "Enter") { ev.preventDefault(); fn(); } });
  }

  // ---- écritures
  var TXT = {
    fr: {
      envoi: "Envoi à la station…",
      nonConfirme: "Enregistrement non confirmé par la station.",
      fait: function (w) { return this.faitSans(w) + " La Station redémarre, environ 10 s."; },
      faitSans: function (w) { return w ? "Enregistré : " + w + "." : "Enregistré."; },
      refus: function (e) { return "Refusé par la station : " + e; },
      connexion: "Connectez-vous (bouton du compte, en haut à droite) pour changer les réglages.",
      motDePasse: "Accès à distance : choisissez d'abord un mot de passe depuis le réseau local",
      injoignable: "La station ne répond pas : rien n'a été changé."
    },
    en: {
      envoi: "Sending to the station…",
      nonConfirme: "Save not confirmed by the station.",
      fait: function (w) { return this.faitSans(w) + " The Station is restarting. Allow about 10 seconds."; },
      faitSans: function (w) { return w ? "Saved: " + w + "." : "Saved."; },
      refus: function (e) { return "Refused by the station: " + e; },
      connexion: "Sign in (account button, top right) to change settings.",
      motDePasse: "Remote access: choose a password on the local network first",
      injoignable: "The station does not answer: nothing was changed."
    }
  };
  var message = { texte: "", kind: "", carte: "" };
  // Un nouveau brouillon rend caduque la confirmation de la barre commune.
  // Garder les refus, les opérations en cours et les retours des formulaires.
  function effacerSucces(main) {
    if (message.carte || message.kind !== "ok") return;
    message = { texte: "", kind: "", carte: "" };
    // En cours de frappe, aucun nouveau rendu ne doit déplacer le curseur.
    var zone = main && main.querySelector("[data-retour-reglage]");
    if (zone) { zone.textContent = ""; zone.removeAttribute("data-redemarrage"); }
  }
  function erreurTexte(lg, e) {
    if (e && e.statut === 401 && (e.code === "session_required" || e.renonce)) { return e.message; }
    if (e && e.statut === 401) { return e.code === "login_setup_required" ? TXT[lg].motDePasse : TXT[lg].connexion; }
    if (e && e.statut) { return TXT[lg].refus(e.message || e.code || String(e.statut)); }
    return TXT[lg].injoignable;
  }
  // Le message va dans la zone de la carte `o.carte` (outils rendus par `pour`), amenée à l'écran ; sinon
  // dans la zone commune de la page.
  function pour(o, carte) { return Object.assign({}, o, { carte: carte }); }
  function annoncer(o, texte, kind, apresReprise) {
    message = { texte: texte, kind: kind || "", carte: o.carte || "", relance: o.relance, reprise: apresReprise };
    o.rendre();
    var zone = o.carte ? '[data-message="' + o.carte + '"]' : '[data-retour-reglage]';
    var z = texte && texte !== TXT[o.langue()].envoi && document.querySelector('[data-lang]:not([hidden]) main ' + zone);
    montrerAnnonce(z);
  }
  function montrerAnnonce(z) {
    if (z) {
      if (typeof VigieVue !== "undefined") VigieVue.montrer(z);
      var rect = z.getBoundingClientRect();
      if (rect.top < 96 || rect.bottom > window.innerHeight - 80) z.scrollIntoView({ block: "center", behavior: "instant" });
    }
  }
  // Après la reprise, une sortie ajoutée au-dessus de la barre peut décaler
  // la confirmation. La montrer une seule fois, une fois la page à jour.
  function montrerReprise(main, o) {
    if (message.carte || !message.reprise || !message.relance || message.relance() || o.muet()) return;
    message.texte = message.reprise;
    message.reprise = null;
    montrerAnnonce(main.querySelector(".save [data-retour-reglage]"));
  }
  // Zone de message (role=status) : commune (partie ajoutée de chaque page) ou celle d'une carte.
  function zoneMessage(carte) {
    var attente = message.reprise && message.relance && message.relance();
    var at = '<p role="status"' + (attente && message.carte === (carte || "") ? " data-redemarrage" : "") + (carte ? ' data-message="' + carte + '"' : " data-retour-reglage") + ' style="margin:';
    if (!message.texte || message.carte !== (carte || "")) { return at + '0"></p>'; }
    var col = message.kind === "err" ? "var(--errt)" : message.kind === "ok" ? "var(--okt)" : "var(--ink2)";
    return at + (carte ? "14px 0 0;scroll-margin:96px" : "0") + ";font-size:14px;line-height:1.55;overflow-wrap:anywhere;color:" + col + '">' + esc(message.reprise && !attente ? message.reprise : message.texte) + "</p>";
  }
  // Le rappel renvoie false si une saisie plus récente ne doit pas recevoir le message de succès.
  function appliquer(o, lg, changes, apres, libelleSortie) {
    annoncer(o, TXT[lg].envoi, "");
    var api = o.api, pr = changes.length === 1 && !/^(input_set|station_id_set)$/.test(changes[0].op)
      ? api("/api/settings/apply", { methode: "POST", corps: { change: changes[0] } })
      : api("/api/vigie/settings/apply", { methode: "POST", corps: { changes: changes } });
    return pr.then(function (r) {
      if (!r || r.applied !== true) {
        annoncer(o, TXT[lg].nonConfirme, "err");
        throw new Error(TXT[lg].nonConfirme);
      }
      var quoi = libelleSortie || changement(r.what, lg);
      if (apres && apres(r) === false) { annoncer(o, "", ""); }
      else { annoncer(o, r.restart_in_s ? TXT[lg].fait(quoi) : TXT[lg].faitSans(quoi), "ok", r.restart_in_s && TXT[lg].faitSans(quoi)); }
      if (r.restart_in_s) { setTimeout(function () { o.rafraichir(); }, 2500); } else { o.rafraichir(); }
      return r;
    }, function (e) { annoncer(o, erreurTexte(lg, e), "err"); throw e; });
  }
  function ecrire(o, lg, chemin, corps, apres) {
    annoncer(o, TXT[lg].envoi, "");
    return o.api(chemin, { methode: "POST", corps: corps }).then(function (r) {
      if (apres) { apres(r); }
      if (r && r.restart_in_s) { annoncer(o, TXT[lg].fait(r.what || ""), "ok", TXT[lg].faitSans(r.what)); setTimeout(function () { o.rafraichir(); }, 2500); }
      return r;
    }, function (e) { annoncer(o, erreurTexte(lg, e), "err"); throw e; });
  }

  // ---- formulaires de la partie ajoutée (fonctions de l'ancien écran sans place dans le dessin) f =
  // {titre, icone, champs: [fd…] ou html, bouton, kind, attrs, note} ; les champs portent data-f.
  function formulaire(f) {
    return card("c12", panelHead(f.icone || "sliders", f.titre, f.meta) + (f.note ? p(f.note, "margin:0 0 14px;font-size:14px;color:var(--ink2);line-height:1.55") : "") +
      (f.champs ? '<div class="fg fg2">' + f.champs + "</div>" : "") + (f.html || "") +
      '<div style="display:flex;gap:10px;flex-wrap:wrap;margin-top:18px">' + (f.boutons || "") + "</div>", f.attrs);
  }
  // Valeurs des champs data-f d'un formulaire.
  function lire(racine) {
    var v = {};
    racine.querySelectorAll("[data-f]").forEach(function (el) {
      var k = el.getAttribute("data-f");
      if (el.getAttribute("role") === "switch") { v[k] = el.getAttribute("aria-checked") === "true"; } else if (el.type === "checkbox") { v[k] = el.checked; } else { v[k] = el.value; }
    });
    return v;
  }

  // ---- bloc « Récepteurs et hub » sans donnée (catalogue reglages-etats-vides.html) : vide (aucun
  // récepteur déclaré), inconnu (état de l'appairage illisible, avec la raison). « Désactivé » n'existe
  // pas sur la Station (D7) : la liaison au hub n'a pas d'interrupteur (une liaison tourne même quand
  // son récepteur est suspendu) ; la carte du catalogue le dit. Rend null
  // quand le bloc a des données.
  var VIDES = {
    fr: {
      titre: "Récepteurs et hub", vide: "Vide", eteint: "Désactivé", inconnu: "Inconnu",
      videT: "Rien encore enregistré", videX: "Aucun récepteur n'est déclaré sur cette station. Les récepteurs reliés au hub apparaîtront ici après le premier appairage.",
      eteintT: "Désactivé : liaison au hub", eteintX: "La liaison au hub n'a pas d'interrupteur sur cette station : elle existe (après un appairage) ou non. On la retire dans Réglages › Appairage.", eteintA: "Ouvrir Réglages › Appairage",
      inconnuT: "Donnée inconnue", inconnuX: function (r) { return "La station n'a pas pu lire l'état de l'appairage" + (r ? " (" + r + ")" : "") + ". La valeur n'est pas zéro : elle n'est pas connue."; }, inconnuA: "Réessayer"
    },
    en: {
      titre: "Receivers and hub", vide: "Empty", eteint: "Turned off", inconnu: "Unknown",
      videT: "Nothing recorded yet", videX: "No receiver is declared on this station. Receivers linked to the hub will appear here after the first pairing.",
      eteintT: "Off: hub link", eteintX: "The hub link has no on/off switch on this station: it exists (after a pairing) or not. It is removed in Settings › Pairing.", eteintA: "Open Settings › Pairing",
      inconnuT: "Unknown data", inconnuX: function (r) { return "The station could not read the pairing state" + (r ? " (" + r + ")" : "") + ". The value is not zero: it is not known."; }, inconnuA: "Retry"
    }
  };
  function etatHub(set, rgErreur) {
    var l = (set && set.pipelines || []).filter(function (q) { return !q.derived; });
    if (rgErreur) { return "inconnu"; }
    return l.length ? null : "vide";
  }
  function blocVide(etat, lg, raison, ici, cls) {
    var t = VIDES[lg], ic = { vide: "clock", eteint: "power", inconnu: "help" }[etat];
    var lien = etat === "eteint" ? '<a class="va" href="reglages-appairage.html">' + ico("sliders", 16) + "<span>" + esc(t.eteintA) + "</span></a>"
      : etat === "inconnu" ? '<a class="va" href="' + esc(ici) + '">' + ico("retry", 16) + "<span>" + esc(t.inconnuA) + "</span></a>" : "";
    return '<section class="p' + (cls ? " " + cls : "") + '"><div style="display:flex;align-items:center;gap:10px;margin-bottom:14px;min-width:0"><span style="color:var(--mut);display:flex">' + ico("link", 18) +
      "</span><h3 style=\"margin:0;font-family:'Bricolage Grotesque','IBM Plex Sans',sans-serif;font-size:17px;font-weight:600;letter-spacing:-.01em;min-width:0\">" + esc(t.titre) +
      '</h3><span class="etq" style="margin-left:auto">' + ico(ic, 13, "currentColor", 2) + "<span>" + esc(t[etat]) + '</span></span></div><div class="vide" role="status"><span class="vi">' + ico(ic, 20) +
      '</span><div style="min-width:0"><p class="vt">' + esc(t[etat + "T"]) + '</p><p class="vx">' + esc(etat === "inconnu" ? t.inconnuX(raison) : t[etat + "X"]) + "</p>" + lien + "</div></div></section>";
  }
  function vide(s) { return s === undefined || s === null || String(s).trim() === ""; }
  function txt(s) { return vide(s) ? null : String(s).trim(); }

  return {
    MONO: MONO, DISP: DISP, ICON: ICON, a: a, ico: ico, inks: inks, chipc: chipc, panelHead: panelHead, card: card, btn: btn, kv: kv,
    voisines: voisines, parNtrip: parNtrip, ordreSecours: ordreSecours, sw: sw, fd: fd, ph: ph, swRow: swRow, p: p, num: num, lireNombre: lireNombre, libelle: libelle, dateJournal: dateJournal, changement: changement, recepteurs: recepteurs,
    brouillon: brouillon, val: val, modifie: modifie, oublier: oublier, compter: compter, ranger: ranger, brancherChamps: brancherChamps, brancherSwitch: brancherSwitch,
    appliquer: appliquer, ecrire: ecrire, annoncer: annoncer, montrerReprise: montrerReprise, effacerSucces: effacerSucces, pour: pour, erreurTexte: erreurTexte, zoneMessage: zoneMessage, formulaire: formulaire,
    lire: lire, vide: vide, txt: txt, esc: esc, VIDES: VIDES, etatHub: etatHub, blocVide: blocVide
  };
})();

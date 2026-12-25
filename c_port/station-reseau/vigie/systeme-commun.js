// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C, onglet « Système » : éléments communs aux sept pages (Machine,
// Programme, Récepteurs, Mises à jour, Sauvegardes, Disques et données, Arrêt et redémarrage). Mêmes
// balises et mêmes styles que le générateur du dessin (generateur/gen.py : chipc, panel_head, btn,
// kv ; pages.py : card, page_head, field ; subpages.py : tbl ; complements.py : fenetre, resultat,
// lien_btn ; etats.py : carte des états sans donnée), passés par les mêmes règles (inks : encre des
// mots d'état ; svgvars : couleurs des dessins dans « style »).
//
// Règle (décisions D6 et D7 du 16/12/2026) : textes et valeurs de la Station ; ce qu'elle ne sait
// pas s'écrit « inconnu » ou « non disponible », avec la raison ; aucun graphique vide dessiné.
/* global Vigie */
var VigieSys = (function () {
  "use strict";

  var MONO = "'IBM Plex Mono',ui-monospace,monospace";
  var DISP = "'Bricolage Grotesque','IBM Plex Sans',sans-serif";
  var esc = Vigie.esc;
  var ICON = {
    chip: '<rect x="6" y="6" width="12" height="12" rx="2"/><path d="M9.5 2.5v3.5M14.5 2.5v3.5M9.5 18v3.5M14.5 18v3.5M2.5 9.5H6M2.5 14.5H6M18 9.5h3.5M18 14.5h3.5"/>',
    disk: '<ellipse cx="12" cy="6" rx="7.5" ry="3"/><path d="M4.5 6v12c0 1.7 3.4 3 7.5 3s7.5-1.3 7.5-3V6"/><path d="M4.5 12c0 1.7 3.4 3 7.5 3s7.5-1.3 7.5-3"/>',
    sliders: '<path d="M4 7h9M17 7h3M4 17h3M11 17h9"/><circle cx="15" cy="7" r="2"/><circle cx="9" cy="17" r="2"/>',
    check: '<circle cx="12" cy="12" r="9"/><path d="m8 12.5 2.8 2.8L16.2 9.5"/>',
    warn: '<path d="M12 3.5 22 20H2z"/><path d="M12 10v4.5M12 17.2v.3"/>',
    stop: '<path d="M8.2 3h7.6L21 8.2v7.6L15.8 21H8.2L3 15.800V8.2z"/><path d="m9 9 6 6M15 9l-6 6"/>',
    antenna: '<path d="M12 21V11"/><circle cx="12" cy="9" r="2"/><path d="M7.5 13a6 6 0 0 1 0-8M16.500 5a6 6 0 0 1 0 8M4.500 15.500a10 10 0 0 1 0-13M19.500 2.500a10 10 0 0 1 0 13"/><path d="M8 21h8"/>',
    box: '<rect x="3" y="7" width="18" height="10" rx="2"/><path d="M7 12h.01M10.500 12h.01M15 12h3"/>',
    hub: '<circle cx="12" cy="12" r="3"/><circle cx="4.500" cy="5" r="1.800"/><circle cx="19.500" cy="5" r="1.800"/><circle cx="4.500" cy="19" r="1.800"/><circle cx="19.500" cy="19" r="1.800"/><path d="m6 6.300 3.700 3.500M18 6.300l-3.700 3.500M6 17.700l3.700-3.500M18 17.700l-3.700-3.500"/>',
    down: '<path d="M12 4v11M7.500 11 12 15.500 16.500 11"/><path d="M4.500 20h15"/>',
    retry: '<path d="M20 12a8 8 0 1 1-2.600-5.900"/><path d="M20 4v5h-5"/>',
    arrow: '<path d="M5 12h14M13.500 6.500 19 12l-5.500 5.500"/>',
    clock: '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3.500 2"/>',
    plus: '<path d="M12 5v14M5 12h14"/>',
    search: '<circle cx="11" cy="11" r="6.500"/><path d="m20 20-4.200-4.200"/>',
    off: '<path d="M12 3v8"/><path d="M6.300 6.800a8 8 0 1 0 11.400 0"/>',
    help: '<circle cx="12" cy="12" r="9"/><path d="M9.500 9.500a2.500 2.500 0 1 1 3.500 2.300c-.700.300-1 .900-1 1.600v.600"/><path d="M12 17.200v.3"/>',
    trash: '<path d="M4 7h16M9.500 7V4.500h5V7"/><path d="M6 7l1 13h10l1-13"/><path d="M10 11v6M14 11v6"/>',
    save: '<path d="M5 4h11l3 3v13H5z"/><path d="M8 4v5h7V4M8 20v-6h8v6"/>',
    lock: '<rect x="5" y="10.500" width="14" height="10" rx="2"/><path d="M8 10.500V8a4 4 0 0 1 8 0v2.500"/>',
    list: '<path d="M9 6h11M9 12h11M9 18h11"/><path d="M4.500 6h.01M4.500 12h.01M4.500 18h.01"/>',
    user: '<circle cx="12" cy="8.500" r="3.500"/><path d="M5 20c.8-3.500 3.500-5.500 7-5.500s6.200 2 7 5.500"/>'
  };

  function a(col, pct) { return "color-mix(in srgb," + col + " " + pct + "%,transparent)"; }
  function ico(n, s, col, sw) {
    return '<svg aria-hidden="true" width="' + (s || 20) + '" height="' + (s || 20) + '" viewBox="0 0 24 24" fill="none" stroke="' + (col || "currentColor") +
      '" stroke-width="' + (sw || 1.7) + '" stroke-linecap="round" stroke-linejoin="round" style="flex:none">' + ICON[n] + "</svg>";
  }
  function chipc(kind, text) {
    var col = { ok: "var(--ok)", warn: "var(--warn)", err: "var(--err)", mut: "var(--ink2)", unk: "var(--mut)" }[kind];
    var ic = { ok: "check", warn: "warn", err: "stop", mut: "clock", unk: "help" }[kind];
    return '<span style="display:inline-flex;align-items:center;gap:6px;padding:4px 10px 4px 7px;border-radius:999px;border:1px solid ' + a(col, 33) +
      ";background:" + a(col, 10) + ";color:" + col + ';font-size:12.500px;font-weight:600;white-space:nowrap">' + ico(ic, 14, col, 2) + esc(text) + "</span>";
  }
  // `meta` : texte (échappé) ou balisage déjà fait (objet {html}), comme le générateur (pastille).
  function panelHead(icon, title, meta) {
    var mt = meta && typeof meta === "object" ? meta.html : esc(meta);
    var m = meta ? '<span style="margin-left:auto;font-family:' + MONO + ';font-size:12px;color:var(--mut);text-align:right">' + mt + "</span>" : "";
    return '<div style="display:flex;align-items:center;gap:10px;margin-bottom:18px"><span style="color:var(--mut);display:flex">' + ico(icon, 18) + "</span>" +
      '<h2 style="margin:0;font-family:' + DISP + ';font-size:18px;font-weight:600;letter-spacing:-.01em">' + esc(title) + "</h2>" + m + "</div>";
  }
  function btn(text, icon, kind, col, attr) {
    var st = kind === "solid" ? "background:" + col + ";color:var(--onacc);border:1px solid " + col
      : "background:transparent;color:var(--ink);border:1px solid var(--line)";
    return '<button type="button"' + (attr || "") + ' style="display:inline-flex;align-items:center;justify-content:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;' +
      "font:600 14px 'IBM Plex Sans',sans-serif;cursor:pointer;" + st + (/ disabled/.test(attr || "") ? ";opacity:.5" : "") + '">' + (icon ? ico(icon, 16, "currentColor", 2) : "") + esc(text) + "</button>";
  }
  function lienBtn(text, href, icon, plein) {
    var st = plein ? "background:" + plein + ";color:var(--onacc);border:1px solid " + plein : "color:var(--ink);border:1px solid var(--line)";
    return '<a href="' + esc(href) + '" style="display:inline-flex;align-items:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;font:600 14px \'IBM Plex Sans\',sans-serif;' +
      st + '">' + (icon ? ico(icon, 16, "currentColor", 2) : "") + esc(text) + "</a>";
  }
  function kv(k, v, col) {
    return '<div style="display:flex;justify-content:space-between;gap:12px;align-items:baseline;padding:9px 0;border-top:1px solid var(--line)">' +
      '<span style="font-size:13px;color:var(--mut)">' + esc(k) + '</span><span style="font-family:' + MONO + ";font-size:13.500px;color:" + (col || "var(--ink)") +
      ';text-align:right">' + esc(v) + "</span></div>";
  }
  function card(icon, title, meta, body, cls) { return '<section class="p ' + (cls || "") + '">' + panelHead(icon, title, meta) + body + "</section>"; }
  function pageHead(title, text, right) {
    return '<div class="ph"><div><h1>' + esc(title) + "</h1><p>" + esc(text) + '</p></div><div style="display:flex;gap:10px;flex-wrap:wrap;align-items:center">' + (right || "") + "</div></div>";
  }
  // Tableau : `rows` déjà faits (lignes <tr>).
  function tbl(head, rows, minw) {
    return '<div class="tbl"><table style="min-width:' + (minw === undefined ? 560 : minw) + 'px"><thead><tr>' + head.map(function (h) { return "<th>" + esc(h) + "</th>"; }).join("") +
      "</tr></thead><tbody>" + rows.join("") + "</tbody></table></div>";
  }
  // Champ (pages.py field) : `o` = {id, kind: input|select, opts, attr, hint, cls}.
  function field(label, value, o) {
    o = o || {};
    var ctl;
    if (o.kind === "select") {
      ctl = '<select id="' + o.id + '"' + (o.attr || "") + ">" + (o.opts || [[value, value]]).map(function (x) {
        return "<option" + (x[0] === value ? " selected" : "") + ' value="' + esc(x[0]) + '">' + esc(x[1]) + "</option>";
      }).join("") + "</select>";
    } else {
      ctl = '<input id="' + o.id + '" value="' + esc(value) + '"' + (o.cls === "bad" ? ' aria-invalid="true"' : "") + (o.hint ? ' aria-describedby="' + o.id + 'h"' : "") + (o.attr || "") + ">";
    }
    return '<div class="fd ' + (o.cls || "") + '"' + (o.bloc ? ' id="' + o.bloc + '"' : "") + '><label for="' + o.id + '">' + esc(label) + "</label>" + ctl +
      (o.hint ? '<span class="hint" id="' + o.id + 'h">' + esc(o.hint) + "</span>" : "") + "</div>";
  }
  function inks(html) { return html.replace(/(^|[^\w-])color:var\(--(ok|warn|err|G|E)\)/g, "$1color:var(--$2t)"); }
  function svgvars(html) {
    return html.replace(/<(circle|path|rect|text)\b[^>]*>/g, function (tag) {
      var found = [], re = / (fill|stroke)="(var\(--[A-Za-z0-9]+\))"/g, m;
      while ((m = re.exec(tag))) { found.push(m[1] + ":" + m[2]); }
      if (!found.length) { return tag; }
      tag = tag.replace(/ (fill|stroke)="var\(--[A-Za-z0-9]+\)"/g, "");
      var end = /\/>$/.test(tag) ? "/>" : ">";
      return tag.slice(0, -end.length) + ' style="' + found.join(";") + '"' + end;
    });
  }

  // États sans donnée (etats.py carte) : vide, coupe, inconnu ; le bloc garde son titre.
  var ETATS = {
    fr: { vide: ["clock", "Rien encore enregistré", "Vide"], coupe: ["off", null, "Désactivé"], inconnu: ["help", "Donnée inconnue", "Inconnu"],
      reessayer: "Réessayer", pasZero: " La valeur n'est pas zéro : elle n'est pas connue." },
    en: { vide: ["clock", "Nothing recorded yet", "Empty"], coupe: ["off", null, "Turned off"], inconnu: ["help", "Data unknown", "Unknown"],
      reessayer: "Try again", pasZero: " The value is not zero: it is not known." }
  };
  // `o` = {lg, icone, titre, etat, texte, titreCoupe, titreVide, action: {texte, href, icone, attr}, cls}.
  function carteVide(o) {
    var e = ETATS[o.lg][o.etat], titre = o.etat === "coupe" ? o.titreCoupe : o.etat === "vide" && o.titreVide ? o.titreVide : e[1];
    var texte = o.etat === "inconnu" ? o.texte + ETATS[o.lg].pasZero : o.texte;
    var act = o.action ? '<a class="va" href="' + esc(o.action.href) + '"' + (o.action.attr || "") + ">" + ico(o.action.icone, 16) + "<span>" + esc(o.action.texte) + "</span></a>" : "";
    return '<section class="p' + (o.cls ? " " + o.cls : "") + '"><div style="display:flex;align-items:center;gap:10px;margin-bottom:14px;min-width:0"><span style="color:var(--mut);display:flex">' + ico(o.icone, 18) + "</span>" +
      '<h3 style="margin:0;font-family:' + DISP + ';font-size:17px;font-weight:600;letter-spacing:-.01em;min-width:0">' + esc(o.titre) + "</h3>" +
      '<span class="etq" style="margin-left:auto">' + ico(e[0], 13, "currentColor", 2) + "<span>" + esc(e[2]) + "</span></span></div>" +
      '<div class="vide" role="status"><span class="vi">' + ico(e[0], 20) + '</span><div style="min-width:0"><p class="vt">' + esc(titre) + '</p><p class="vx">' + esc(texte) + "</p>" + act + "</div></div></section>";
  }

  // ---- blocs des pages Système et leurs états sans donnée (catalogue
  // systeme-etats-vides.html). Textes de la Station, les mêmes dans chaque page et dans le
  // catalogue. `vide` ou `coupe` à null : cet état n'existe pas sur la Station (aucun bloc vide à
  // attendre, aucun réglage qui coupe le bloc) ; la carte du catalogue le dit, avec la raison.
  var BLOCS = {
    boitier: { icone: "box", cls: "c5", page: "systeme.html", titre: { fr: "Le boîtier", en: "The box" }, ou: { fr: "Système › Machine", en: "System › Machine" },
      vide: null, jamaisVide: { fr: "Ce bloc n'est jamais vide : la Station lit le modèle, le système et l'horloge du boîtier à chaque demande, rien n'est à attendre.",
        en: "This block is never empty: the Station reads the model, system and clock of the box on each request; there is nothing to wait for." },
      coupe: null, pasCoupe: { fr: "Les valeurs et les courbes du boîtier sont gardées en mémoire, sans l'historique de Réglages › Données : aucun réglage ne coupe ce bloc.",
        en: "The box values and curves are kept in memory, without the history of Settings › Data: no setting turns this block off." },
      inconnu: { fr: "La Station n'a donné ni la surveillance ni le bilan du boîtier.", en: "The Station gave neither the monitoring nor the check-up of the box." } },
    reseau: { icone: "hub", cls: "c7", page: "systeme.html", titre: { fr: "Réseau", en: "Network" }, ou: { fr: "Système › Machine", en: "System › Machine" },
      vide: { fr: "Les connexions réseau du boîtier apparaîtront ici dès qu'une connexion est établie.", en: "The box network connections will appear here as soon as a connection is up." },
      coupe: null, inconnu: { fr: "Le boîtier ne dit pas quelles connexions sont ouvertes.", en: "The box does not say which connections are up." } },
    composants: { icone: "chip", cls: "c8", page: "systeme-programme.html", titre: { fr: "Composants", en: "Components" }, ou: { fr: "Système › Programme", en: "System › Software" },
      vide: null, jamaisVide: { fr: "Ce bloc n'est jamais vide : le programme de la Station, qui sert cette page, en est le premier composant.",
        en: "This block is never empty: the Station program, which serves this page, is its first component." },
      coupe: null, inconnu: { fr: "Le programme n'a pas donné son état (démarrage, services installés).", en: "The program did not give its state (start time, installed services)." } },
    historique: { icone: "list", cls: "c12", page: "systeme-maj.html", titre: { fr: "Historique", en: "History" }, ou: { fr: "Système › Mises à jour", en: "System › Updates" },
      vide: { fr: "Les mises à jour installées apparaîtront ici après la première mise à jour.", en: "The installed updates will appear here after the first update." },
      coupe: null, inconnu: { fr: "Le journal des mises à jour ne se lit pas.", en: "The update log cannot be read." } },
    sauvegardes: { icone: "disk", cls: "c8", page: "systeme-sauvegardes.html", titre: { fr: "Copies gardées sur le boîtier", en: "Copies kept on the box" },
      ou: { fr: "Système › Sauvegardes", en: "System › Backups" },
      vide: { fr: "Les sauvegardes des réglages apparaîtront ici après la première sauvegarde.", en: "The settings backups will appear here after the first backup." },
      coupe: null, pasCoupe: { fr: "Une copie des réglages est faite à chaque changement, que la sauvegarde chiffrée soit réglée ou non : aucun réglage ne coupe ce bloc.",
        en: "A copy of the settings is made at each change, whether the encrypted backup is set or not: no setting turns this block off." },
      inconnu: { fr: "La liste des copies des réglages ne se lit pas.", en: "The list of settings copies cannot be read." } },
    disques: { icone: "disk", cls: "c7", page: "systeme-disques.html", titre: { fr: "Disques", en: "Disks" }, ou: { fr: "Système › Disques et données", en: "System › Disks and data" },
      vide: { fr: "La place sur chaque disque apparaîtra ici une minute après le démarrage.", en: "The space on each disk will appear here one minute after start-up." },
      coupe: null, inconnu: { fr: "Le système ne donne pas la liste des disques.", en: "The system gives no list of disks." } }
  };
  var ORDRE = ["boitier", "reseau", "composants", "historique", "sauvegardes", "disques"];
  var PAS = {
    fr: { jamais: "Jamais vide", pasCoupe: "Ne peut pas être désactivé", pasCoupeTxt: "Ce bloc ne dépend d'aucun réglage : il s'affiche dès que la donnée existe." },
    en: { jamais: "Never empty", pasCoupe: "Cannot be turned off", pasCoupeTxt: "This block does not depend on any setting: it shows as soon as the data exists." }
  };
  // Carte d'un bloc sans donnée, dans sa page ou dans le catalogue : `etat` vide, coupe ou inconnu ;
  // `relire` : adresse du bouton « Réessayer » (état inconnu) ; `cls` : colonnes (celles du bloc sinon).
  function bloc(cle, etat, lg, relire, cls) {
    var b = BLOCS[cle], o = { lg: lg, icone: b.icone, titre: b.titre[lg], etat: etat, cls: cls === undefined ? b.cls : cls };
    if (etat === "vide") {
      o.texte = b.vide ? b.vide[lg] : b.jamaisVide[lg];
      if (!b.vide) { o.titreVide = PAS[lg].jamais; }
    } else if (etat === "coupe") {
      o.titreCoupe = PAS[lg].pasCoupe; o.texte = b.pasCoupe ? b.pasCoupe[lg] : PAS[lg].pasCoupeTxt;
    } else {
      o.texte = b.inconnu[lg];
      o.action = { texte: ETATS[lg].reessayer, href: relire || b.page, icone: "retry" };
    }
    return carteVide(o);
  }
  // État réel d'un bloc d'après les réponses de la Station (null : réponse illisible) : "donnees",
  // "vide" ou "inconnu" (aucun bloc Système n'a d'état « désactivé »). `r` = {mon, diag, sys, hist, cfg, bak}
  // (/api/monitor, /api/diagnostics, /api/system, /api/vigie/maj, /api/settings, /api/backup).
  function etatBloc(cle, r) {
    var x;
    if (cle === "boitier") { return r.mon || r.diag ? "donnees" : "inconnu"; }
    if (cle === "reseau") {
      x = r.diag && r.diag.network;
      if (!x || !Array.isArray(x.interfaces)) { return "inconnu"; }
      return x.interfaces.some(function (i) { return i.name !== "lo"; }) ? "donnees" : "vide";
    }
    if (cle === "composants") { return r.sys ? "donnees" : "inconnu"; }
    if (cle === "historique") {
      if (!r.hist || r.hist.error) { return "inconnu"; }
      return Array.isArray(r.hist.entries) && r.hist.entries.length ? "donnees" : "vide";
    }
    if (cle === "sauvegardes") {
      if (!r.cfg) { return "inconnu"; }
      var bk = r.bak && r.bak.report && Array.isArray(r.bak.report.backups) ? r.bak.report.backups : [];
      return (Array.isArray(r.cfg.copies) && r.cfg.copies.length) || bk.length ? "donnees" : "vide";
    }
    x = r.sys && r.sys.storage;
    if (!x || !x.available) { return "inconnu"; }
    return Array.isArray(x.disks) && x.disks.length ? "donnees" : "vide";
  }

  // ---- mesures et dates
  function nb(v) { return typeof v === "number" && isFinite(v) ? v : null; }
  function nombre(n, lg, dec) { return Vigie.nombre(n, lg, dec); }
  var UNITES = { fr: ["o", "Ko", "Mo", "Go", "To"], en: ["B", "KB", "MB", "GB", "TB"] };
  function taille(n, lg) {
    if (nb(n) === null) { return "—"; }
    var u = 0;
    while (n >= 1000 && u < 4) { n /= 1000; u++; }
    return nombre(n, lg, u && n < 10 && Math.round(n * 10) % 10 ? 1 : 0) + " " + UNITES[lg][u];
  }
  function date(ms, lg) {
    return new Date(ms).toLocaleDateString(lg === "en" ? "en-GB" : "fr-FR", { day: "numeric", month: "short", year: "numeric" });
  }
  function deux(n) { return String(n).padStart(2, "0"); }
  function heureMinute(d) { return deux(d.getHours()) + ":" + deux(d.getMinutes()); }
  function duree(s, lg, court) {
    s = Math.max(0, Math.floor(s));
    var j = Math.floor(s / 86400), h = Math.floor(s % 86400 / 3600), m = Math.floor(s % 3600 / 60);
    if (court) {
      if (j) { return j + (lg === "en" ? " d" : " j"); }
      if (h) { return h + " h " + deux(m); }
      return m + " min";
    }
    if (j) { return j + (lg === "en" ? (j > 1 ? " days" : " day") : (j > 1 ? " jours" : " jour")); }
    if (h) { return h + " h " + deux(m); }
    return m + " min";
  }
  function utc(s) { var t = Date.parse(s || ""); return isFinite(t) ? t : null; }

  // ---- fenêtres (complements.py fenetre, resultat), posées dans .app après main comme le dessin
  var FERMER = { fr: "Fermer", en: "Close" }, ANNULER = { fr: "Annuler", en: "Cancel" };
  function fenetreHtml(titre, corps, pied) {
    return '<div class="voile"><div class="dlg" role="dialog" aria-modal="true" aria-labelledby="dlgT"><h2 id="dlgT">' + esc(titre) + "</h2>" + corps + '<div class="pied">' + pied + "</div></div></div>";
  }
  function resultatHtml(kind, titre, texte, pied) {
    var col = { ok: "var(--ok)", warn: "var(--warn)", err: "var(--err)" }[kind], ic = { ok: "check", warn: "warn", err: "stop" }[kind];
    return '<div class="voile"><div class="dlg" role="dialog" aria-modal="true" aria-labelledby="dlgT"><div class="res"><span class="ri" style="background:' + a(col, 16) + ";color:" + col + '">' + ico(ic, 22) +
      '</span><div style="min-width:0"><h2 id="dlgT">' + esc(titre) + '</h2><p style="margin-top:6px">' + esc(texte) + '</p></div></div><div class="pied">' + pied + "</div></div></div>";
  }
  var ouverte = null;
  function fermer(o, relire) {
    if (ouverte) {
      var v = ouverte;
      ouverte = null;
      document.removeEventListener("keydown", v.echap, true);
      v.el.remove();
      if (v.retour && document.contains(v.retour)) { v.retour.focus(); }
    }
    if (relire !== false && o) { o.rafraichir(); }
  }
  // Ouvre une fenêtre (html de fenetreHtml / resultatHtml) dans le bloc visible ; `brancher(dlg)`
  // relie ses boutons ; [data-fermer] la ferme ; Échap aussi (sauf `fixe`).
  function ouvrir(o, html, brancher, fixe) {
    var retour = ouverte ? ouverte.retour : document.activeElement;
    if (ouverte) { fermer(o, false); }
    var bloc = document.querySelector("[data-lang]:not([hidden]) > .app");
    if (!bloc) { return null; }
    var t = document.createElement("div");
    t.innerHTML = inks(svgvars(html));
    var el = t.firstChild;
    bloc.appendChild(el);
    var echap = function (ev) {
      if (ev.key === "Escape" && !fixe) { ev.stopPropagation(); fermer(o); }
      if (ev.key === "Tab") {
        var f = el.querySelectorAll("button:not([disabled]),a[href],input,select,textarea");
        if (!f.length) { return; }
        if (ev.shiftKey && document.activeElement === f[0]) { ev.preventDefault(); f[f.length - 1].focus(); }
        else if (!ev.shiftKey && document.activeElement === f[f.length - 1]) { ev.preventDefault(); f[0].focus(); }
      }
    };
    document.addEventListener("keydown", echap, true);
    ouverte = { el: el, echap: echap, retour: retour };
    el.querySelectorAll("[data-fermer]").forEach(function (b) { b.addEventListener("click", function () { fermer(o); }); });
    if (brancher) { brancher(el); }
    var f = el.querySelector("input,select,[data-premier]") || el.querySelector("button");
    if (f) { f.focus(); }
    return el;
  }
  function fermerBtn(lg, plein) { return btn(FERMER[lg], null, plein ? "solid" : "ghost", plein ? "var(--ink)" : null, " data-fermer"); }
  function annulerBtn(lg) { return btn(ANNULER[lg], null, "ghost", null, " data-fermer"); }
  function message(e) { return e && e.message ? String(e.message) : String(e || ""); }

  return { MONO: MONO, DISP: DISP, esc: esc, a: a, ico: ico, chipc: chipc, panelHead: panelHead, btn: btn, lienBtn: lienBtn, kv: kv, card: card,
    pageHead: pageHead, tbl: tbl, field: field, inks: inks, svgvars: svgvars, carteVide: carteVide, BLOCS: BLOCS, ORDRE: ORDRE, bloc: bloc, etatBloc: etatBloc, nb: nb, taille: taille, date: date,
    heureMinute: heureMinute, duree: duree, utc: utc, fenetreHtml: fenetreHtml, resultatHtml: resultatHtml, ouvrir: ouvrir, fermer: fermer,
    fermerBtn: fermerBtn, annulerBtn: annulerBtn, message: message, dateHeure: function (ms, lg) { return date(ms, lg) + " " + heureMinute(new Date(ms)); } };
})();

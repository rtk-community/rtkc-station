// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : éléments communs des pages de l'onglet « Diagnostics » (Bilan,
// Récepteurs, Réseau, Micro-ordinateur, Journaux, Journal des accès, états sans donnée). Design :
// dessins diagnostics*.html, mêmes éléments que leur générateur (generateur/gen.py : ico, chipc,
// panel_head, btn ; pages.py : page_head, card ; subpages.py : check, tbl, line_chart ; etats.py :
// carte des états sans donnée ; complements.py : lien_btn), passés par les mêmes règles (inks,
// svgvars).
//
// Règle (décision D6 du 16/12/2026) : les textes et les valeurs sont ceux de la Station ; ce qu'elle
// ne sait pas s'écrit « inconnu » ou « non disponible », avec la raison (D7). Les vérifications
// viennent de GET /api/diagnostics (tâche du diagnostic, toutes les 30 s), les constats des agents
// de GET /api/agents ; « Relancer le bilan » et « Lancer un test complet » demandent un bilan tout de
// suite (POST /api/diagnostics/run, propre au C, mot de passe de la Station).
/* global Vigie */
var VigieDiag = (function () {
  "use strict";
  var MONO = "'IBM Plex Mono',ui-monospace,monospace";
  var DISP = "'Bricolage Grotesque','IBM Plex Sans',sans-serif";
  var esc = Vigie.esc;
  var ICON = {
    flux: '<path d="M3 12h4l2.5-7 5 14 2.5-7h4"/>',
    chip: '<rect x="6" y="6" width="12" height="12" rx="2"/><path d="M9.5 2.5v3.5M14.5 2.5v3.5M9.5 18v3.5M14.5 18v3.5M2.5 9.5H6M2.5 14.5H6M18 9.5h3.5M18 14.5h3.5"/>',
    disk: '<ellipse cx="12" cy="6" rx="7.5" ry="3"/><path d="M4.5 6v12c0 1.7 3.4 3 7.5 3s7.5-1.3 7.5-3V6"/><path d="M4.5 12c0 1.7 3.4 3 7.5 3s7.5-1.3 7.5-3"/>',
    sliders: '<path d="M4 7h9M17 7h3M4 17h3M11 17h9"/><circle cx="15" cy="7" r="2"/><circle cx="9" cy="17" r="2"/>',
    check: '<circle cx="12" cy="12" r="9"/><path d="m8 12.5 2.8 2.8L16.2 9.5"/>',
    warn: '<path d="M12 3.5 22 20H2z"/><path d="M12 10v4.5M12 17.2v.3"/>',
    stop: '<path d="M8.2 3h7.6L21 8.2v7.6L15.8 21H8.2L3 15.800V8.2z"/><path d="m9 9 6 6M15 9l-6 6"/>',
    antenna: '<path d="M12 21V11"/><circle cx="12" cy="9" r="2"/><path d="M7.5 13a6 6 0 0 1 0-8M16.500 5a6 6 0 0 1 0 8M4.500 15.500a10 10 0 0 1 0-13M19.500 2.500a10 10 0 0 1 0 13"/><path d="M8 21h8"/>',
    hub: '<circle cx="12" cy="12" r="3"/><circle cx="4.500" cy="5" r="1.800"/><circle cx="19.500" cy="5" r="1.800"/><circle cx="4.500" cy="19" r="1.800"/><circle cx="19.500" cy="19" r="1.800"/><path d="m6 6.300 3.700 3.500M18 6.300l-3.700 3.500M6 17.700l3.700-3.500M18 17.700l-3.700-3.500"/>',
    cast: '<path d="M12 20V12"/><path d="M8.500 15.500a5 5 0 1 1 7 0M5.500 18.500a9 9 0 1 1 13 0"/>',
    down: '<path d="M12 4v11M7.500 11 12 15.500 16.500 11"/><path d="M4.500 20h15"/>',
    retry: '<path d="M20 12a8 8 0 1 1-2.600-5.900"/><path d="M20 4v5h-5"/>',
    arrow: '<path d="M5 12h14M13.500 6.500 19 12l-5.500 5.500"/>',
    clock: '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3.500 2"/>',
    search: '<circle cx="11" cy="11" r="6.500"/><path d="m20 20-4.200-4.200"/>',
    off: '<path d="M12 3v8"/><path d="M6.300 6.800a8 8 0 1 0 11.400 0"/>',
    help: '<circle cx="12" cy="12" r="9"/><path d="M9.500 9.500a2.500 2.500 0 1 1 3.500 2.300c-.700.300-1 .900-1 1.600v.600"/><path d="M12 17.200v.3"/>',
    lock: '<rect x="5" y="10.500" width="14" height="10" rx="2"/><path d="M8 10.500V8a4 4 0 0 1 8 0v2.500"/>',
    list: '<path d="M9 6h11M9 12h11M9 18h11"/><path d="M4.500 6h.01M4.500 12h.01M4.500 18h.01"/>'
  };

  // ---- éléments du dessin
  function a(col, pct) { return "color-mix(in srgb," + col + " " + pct + "%,transparent)"; }
  function ico(n, s, col, sw) {
    return '<svg aria-hidden="true" width="' + (s || 20) + '" height="' + (s || 20) + '" viewBox="0 0 24 24" fill="none" stroke="' + (col || "currentColor") +
      '" stroke-width="' + (sw || 1.7) + '" stroke-linecap="round" stroke-linejoin="round" style="flex:none">' + ICON[n] + "</svg>";
  }
  var COUL = { ok: "var(--ok)", warn: "var(--warn)", err: "var(--err)", mut: "var(--ink2)", unk: "var(--mut)" };
  var ICN = { ok: "check", warn: "warn", err: "stop", mut: "clock", unk: "help" };
  function chipc(kind, text) {
    var col = COUL[kind], ic = ICN[kind];
    return '<span style="display:inline-flex;align-items:center;gap:6px;padding:4px 10px 4px 7px;border-radius:999px;border:1px solid ' + a(col, 33) +
      ";background:" + a(col, 10) + ";color:" + col + ';font-size:12.500px;font-weight:600;white-space:nowrap">' + ico(ic, 14, col, 2) + esc(text) + "</span>";
  }
  function panelHead(icon, title, meta) {
    var m = meta ? '<span style="margin-left:auto;font-family:' + MONO + ';font-size:12px;color:var(--mut);text-align:right">' + esc(meta) + "</span>" : "";
    return '<div style="display:flex;align-items:center;gap:10px;margin-bottom:18px"><span style="color:var(--mut);display:flex">' + ico(icon, 18) + "</span>" +
      '<h2 style="margin:0;font-family:' + DISP + ';font-size:18px;font-weight:600;letter-spacing:-.01em">' + esc(title) + "</h2>" + m + "</div>";
  }
  function btn(text, icon, attr) {
    return '<button type="button"' + (attr || "") + ' style="display:inline-flex;align-items:center;justify-content:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;' +
      "font:600 14px 'IBM Plex Sans',sans-serif;cursor:pointer;background:transparent;color:var(--ink);border:1px solid var(--line)\">" +
      (icon ? ico(icon, 16, "currentColor", 2) : "") + esc(text) + "</button>";
  }
  function lienBtn(text, href, icon) {
    return '<a href="' + esc(href) + '" style="display:inline-flex;align-items:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;' +
      "font:600 14px 'IBM Plex Sans',sans-serif;color:var(--ink);border:1px solid var(--line)\">" + (icon ? ico(icon, 16, "currentColor", 2) : "") + esc(text) + "</a>";
  }
  function pageHead(title, text, right) {
    return '<div class="ph"><div><h1>' + esc(title) + "</h1><p>" + esc(text) + '</p></div><div style="display:flex;gap:10px;flex-wrap:wrap;align-items:center">' +
      (right || "") + "</div></div>";
  }
  function card(icon, title, meta, body, cls) {
    return '<section class="p ' + cls + '">' + panelHead(icon, title, meta) + body + "</section>";
  }
  // Une vérification (subpages.check ; avec « Que faire », pages.diagnostics.row).
  function check(kind, title, finding, advice, quoi) {
    var col = COUL[kind], ic = ICN[kind];
    var adv = advice && advice.length
      ? '<div style="margin-top:10px;padding:12px 14px;border-radius:10px;background:var(--p2);font-size:13.5px;line-height:1.55;color:var(--ink2)"><b style="color:var(--ink)">' +
        esc(quoi) + '</b><ol style="margin:6px 0 0;padding-left:20px">' + advice.map(function (x) { return "<li>" + esc(x) + "</li>"; }).join("") + "</ol></div>"
      : "";
    return '<div class="chk"><span style="color:' + col + ';display:flex;padding-top:1px">' + ico(ic, 20, col, 1.9) + '</span><div style="flex:1;min-width:0">' +
      '<div style="font-size:14.5px;font-weight:600">' + esc(title) + '</div><div style="font-size:13.5px;color:var(--ink2);line-height:1.5">' + esc(finding) + "</div>" + adv + "</div></div>";
  }
  function autres(texte, href) {
    return '<a href="' + esc(href) + '" style="display:inline-flex;align-items:center;gap:6px;min-height:44px;font-size:13.5px;font-weight:500">' + ico("arrow", 16) + esc(texte) + "</a>";
  }
  function tbl(head, rows, minw) {
    return '<div class="tbl"><table style="min-width:' + minw + 'px"><thead><tr>' + head.map(function (h) { return "<th>" + esc(h) + "</th>"; }).join("") +
      "</tr></thead><tbody>" + rows.join("") + "</tbody></table></div>";
  }
  // Champ (pages.field) : `opts` = [[valeur, libellé], …] pour une liste.
  function champ(id, label, valeur, opts, attr) {
    var ctl = opts
      ? '<select id="' + id + '"' + (attr || "") + ">" + opts.map(function (o) { return '<option value="' + esc(o[0]) + '"' + (o[0] === valeur ? " selected" : "") + ">" + esc(o[1]) + "</option>"; }).join("") + "</select>"
      : '<input id="' + id + '" value="' + esc(valeur) + '"' + (attr || "") + ">";
    return '<div class="fd "><label for="' + id + '">' + esc(label) + "</label>" + ctl + "</div>";
  }
  // Mêmes règles que le générateur : encre des mots d'état, couleurs des dessins SVG dans « style ».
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
  function fin(html) { return inks(svgvars(html)); }

  // Courbe sur 24 heures (subpages.line_chart), une série ; `vals` : nombres ou null (trou).
  function courbe(vals, lo, hi, H, col, nom, ylab, heures, aria) {
    var W = 1000, n = vals.length;
    var X = function (i) { return n > 1 ? i / (n - 1) * W : 0; };
    var Y = function (v) { return H - 10 - (Math.min(hi, Math.max(lo, v)) - lo) / (hi - lo) * (H - 20); };
    var o = ['<svg role="img" aria-label="' + esc(aria) + '" viewBox="0 0 ' + W + " " + H + '" preserveAspectRatio="none" class="draw" style="width:100%;height:' + H + 'px;display:block">'];
    [0, 0.5, 1].forEach(function (f) { o.push('<path d="M0 ' + (10 + f * (H - 20)).toFixed(1) + "H" + W + '" stroke="var(--line)" vector-effect="non-scaling-stroke"/>'); });
    var d = [], debut = true;
    vals.forEach(function (v, i) {
      if (v === null) { debut = true; return; }
      d.push((debut ? "M" : "L") + X(i).toFixed(1) + " " + Y(v).toFixed(1));
      debut = false;
    });
    o.push('<path d="' + d.join(" ") + '" fill="none" stroke="' + col + '" stroke-width="2.2" stroke-dasharray="" vector-effect="non-scaling-stroke"/>');
    o.push("</svg>");
    var leg = '<span style="display:inline-flex;align-items:center;gap:8px;font-size:13px;color:var(--ink2)"><svg aria-hidden="true" width="28" height="8"><path d="M0 4H28" stroke="' + col +
      '" stroke-width="2.5" stroke-dasharray=""/></svg>' + esc(nom) + "</span>";
    return '<div style="display:flex;gap:6px 20px;flex-wrap:wrap;margin-bottom:12px">' + leg + "</div>" +
      '<div style="display:flex;gap:8px"><div style="display:flex;flex-direction:column;justify-content:space-between;font-family:' + MONO + ';font-size:11px;color:var(--mut);padding:4px 0;min-width:22px;text-align:right">' +
      ylab.map(function (y) { return "<span>" + esc(y) + "</span>"; }).join("") + '</div><div style="flex:1;min-width:0">' + o.join("") + "</div></div>" +
      '<div style="display:flex;justify-content:space-between;font-family:' + MONO + ';font-size:11px;color:var(--mut);padding:6px 0 0 30px">' +
      heures.map(function (h) { return "<span>" + esc(h) + "</span>"; }).join("") + "</div>";
  }

  // ---- textes
  var TXT = {
    fr: {
      onglet: "Diagnostics", quoi: "Que faire", verifs: function (n) { return n + " vérification" + (n > 1 ? "s" : ""); },
      relancer: "Relancer le bilan", testComplet: "Lancer un test complet",
      demande: "Bilan demandé : la page se met à jour dès qu'il est fait.", refait: function (h) { return "Bilan refait à " + h + "."; },
      attente: "Le bilan n'est pas encore revenu : la page le montrera à la prochaine relecture.",
      refus: function (e) { return "Bilan non relancé : " + e; },
      premier: "Premier bilan dans quelques secondes : la Station fait ses vérifications toutes les 30 s.",
      autresBons: function (n) { return n + " autre" + (n > 1 ? "s" : "") + " vérification" + (n > 1 ? "s" : "") + " bonne" + (n > 1 ? "s" : ""); },
      autresMix: function (n) { return n + " autre" + (n > 1 ? "s" : "") + " vérification" + (n > 1 ? "s" : "") + " (bonnes ou non mesurables)"; },
      nonMesurable: "non mesurable", causeProbable: function (c) { return "Cause probable : " + c + "."; },
      etats: { ok: "Bon", warn: "À surveiller", err: "En panne", unk: "Inconnu" },
      hier: function (h) { return "hier " + h; }, aujourdhui: function (h) { return "aujourd'hui " + h; },
      reessayer: "Réessayer",
      vide: "Rien encore enregistré", inconnu: "Donnée inconnue",
      etqVide: "Vide", etqCoupe: "Désactivé", etqInconnu: "Inconnu",
      pasCoupe: "Ne peut pas être désactivé", pasCoupeTxt: "Ce bloc ne dépend d'aucun réglage : il s'affiche dès que la donnée existe.",
      coupeTxt: "Rien n'est enregistré tant que ce réglage est coupé.",
      desactive: function (f) { return "Désactivé : " + f; }, activer: function (r) { return "Activer dans " + r; },
      apparaitra: function (q, w) { return q + " apparaîtra ici " + w + "."; },
      pasZero: function (r) { return r + " La valeur n'est pas zéro : elle n'est pas connue."; }
    },
    en: {
      onglet: "Diagnostics", quoi: "What to do", verifs: function (n) { return n + " check" + (n > 1 ? "s" : ""); },
      relancer: "Run the check-up again", testComplet: "Run a full test",
      demande: "Check-up requested: the page updates as soon as it is done.", refait: function (h) { return "Check-up done again at " + h + "."; },
      attente: "The check-up is not back yet: the page will show it at the next refresh.",
      refus: function (e) { return "Check-up not run: " + e; },
      premier: "First check-up in a few seconds: the Station runs its checks every 30 s.",
      autresBons: function (n) { return n + " other check" + (n > 1 ? "s" : "") + " passed"; },
      autresMix: function (n) { return n + " other check" + (n > 1 ? "s" : "") + " (passed or not measurable)"; },
      nonMesurable: "not measurable", causeProbable: function (c) { return "Likely cause: " + c + "."; },
      etats: { ok: "Good", warn: "To watch", err: "Failing", unk: "Unknown" },
      hier: function (h) { return "yesterday " + h; }, aujourdhui: function (h) { return "today " + h; },
      reessayer: "Try again",
      vide: "Nothing recorded yet", inconnu: "Data unknown",
      etqVide: "Empty", etqCoupe: "Turned off", etqInconnu: "Unknown",
      pasCoupe: "Cannot be turned off", pasCoupeTxt: "This block depends on no setting: it shows as soon as the data exists.",
      coupeTxt: "Nothing is recorded while this setting is off.",
      desactive: function (f) { return "Turned off: " + f; }, activer: function (r) { return "Turn on in " + r; },
      apparaitra: function (q, w) { return q + " will appear here " + w + "."; },
      pasZero: function (r) { return r + " The value is not zero: it is not known."; }
    }
  };

  // Titres des vérifications de la Station (st_diag), en anglais (mêmes mots que l'ancienne
  // interface, crates/station-core/src/ui/diag.js). Le détail reste celui de la Station (en français).
  var TITRES_EN = {
    "Données reçues": "Data received", "Trames intactes": "Intact frames",
    "Messages RTCM (position, observations, éphémérides)": "RTCM messages (position, observations, ephemerides)",
    "Constellations et satellites": "Constellations and satellites", "Force du signal (C/N0)": "Signal strength (C/N0)",
    "Antenne (selon le récepteur)": "Antenna (as reported by the receiver)", "Redémarrages et interruptions du récepteur": "Receiver restarts and interruptions",
    "Liaison USB": "USB link", "Heure du récepteur et de la station": "Receiver and station time",
    "Interfaces réseau": "Network interfaces", "Passerelle (route par défaut)": "Gateway (default route)", "Résolution des noms (DNS)": "Name resolution (DNS)",
    "Accès à Internet": "Internet access", "Horloge (NTP)": "Clock (NTP)",
    "Alimentation": "Power supply", "Température du processeur": "CPU temperature", "Mémoire": "Memory", "Place sur le disque": "Disk space",
    "Santé des disques (carte SD, eMMC, SSD)": "Disk health (SD card, eMMC, SSD)", "Disque supplémentaire non utilisé par la Station": "Extra disk not used by the Station",
    "Disque USB vu mais non reconnu": "USB disk seen but not recognised", "Disque détecté mais non monté": "Disk detected but not mounted",
    "Appareils USB": "USB devices", "Journal du noyau": "Kernel log", "Démarrages de la machine": "Machine boots", "Puissance de la machine": "Machine capacity"
  };
  function titre(c, lg) { var t = String((c && c.title) || ""); return lg === "en" && TITRES_EN[t] ? TITRES_EN[t] : t; }
  // Niveau d'une vérification de la Station : ok, warn, err, unk (non mesurable, information).
  function niveau(l) { return l === "ok" ? "ok" : l === "warning" ? "warn" : l === "critical" || l === "error" ? "err" : "unk"; }
  function rang(k) { return { err: 0, warn: 1, ok: 2, unk: 3 }[k]; }
  // Les problèmes d'abord, puis le bon, puis le non mesurable.
  function trier(cs) {
    return cs.map(function (c, i) { return { c: c, i: i }; }).sort(function (x, y) {
      return rang(niveau(x.c.level)) - rang(niveau(y.c.level)) || x.i - y.i;
    }).map(function (x) { return x.c; });
  }
  // Ligne d'une vérification : détail, cause probable, « Que faire » (si quelque chose ne va pas).
  function ligne(c, lg, titreLigne, avecConseil) {
    var t = TXT[lg], k = niveau(c.level);
    var det = String(c.detail || "");
    if (k === "unk" && !det) { det = t.nonMesurable; }
    if (avecConseil && c.cause && (k === "warn" || k === "err")) { det += (det ? " " : "") + t.causeProbable(String(c.cause).replace(/\.$/, "")); }
    var conseil = avecConseil && (k === "warn" || k === "err") && Array.isArray(c.check) ? c.check.map(String) : null;
    return check(k, titreLigne || titre(c, lg), det, conseil, t.quoi);
  }

  // ---- heures
  function deux(n) { return String(n).padStart(2, "0"); }
  function hm(ms) { var d = new Date(ms); return deux(d.getHours()) + ":" + deux(d.getMinutes()); }
  function hms(ms) { var d = new Date(ms); return hm(ms) + ":" + deux(d.getSeconds()); }
  function msDe(v) { var x = typeof v === "number" ? v : Date.parse(v || ""); return isFinite(x) ? x : null; }
  function jour(ms) { var d = new Date(ms); return d.getFullYear() * 10000 + d.getMonth() * 100 + d.getDate(); }
  // « aujourd'hui 10:24 », « hier 18:41 », sinon « 2 déc. 10:24 ».
  function quand(ms, lg) {
    var t = TXT[lg], n = Date.now();
    if (jour(ms) === jour(n)) { return t.aujourdhui(hm(ms)); }
    if (jour(ms) === jour(n - 86400000)) { return t.hier(hm(ms)); }
    return new Date(ms).toLocaleDateString(lg === "en" ? "en-GB" : "fr-FR", { day: "numeric", month: "short" }) + " " + hm(ms);
  }

  // ---- états sans donnée (etats.py, carte ; etats_station.py, blocs de l'onglet Diagnostics)
  var BLOCS = {
    tests: { icone: "search", titre: { fr: "Tests", en: "Tests" }, ou: { fr: "Diagnostics › Réseau", en: "Diagnostics › Network" },
      quoi: { fr: "Le résultat des tests du réseau", en: "The network test results" },
      quand: { fr: "au premier bilan, dans les 30 secondes qui suivent le démarrage", en: "at the first check-up, within 30 seconds of start-up" },
      fonction: null, reglage: null,
      raison: { fr: "Le bilan du réseau n'a pas pu se faire.", en: "The network check-up could not run." } },
    hub: { icone: "hub", titre: { fr: "Réponse du hub", en: "Hub response" }, ou: { fr: "Diagnostics › Réseau", en: "Diagnostics › Network" },
      quoi: { fr: "La courbe des réponses du hub", en: "The hub response curve" },
      quand: { fr: "après les premières réponses du hub", en: "after the first answers from the hub" },
      fonction: { fr: "liaison au hub", en: "hub link" }, reglage: { fr: "Réglages › Appairage", en: "Settings › Pairing", page: "reglages-appairage.html" },
      raison: { fr: "La Station n'a pas pu relire l'historique des réponses du hub.", en: "The Station could not read back the hub response history." } },
    materiel: { icone: "chip", titre: { fr: "Matériel et stockage", en: "Hardware and storage" }, ou: { fr: "Diagnostics › Micro-ordinateur", en: "Diagnostics › Computer" },
      quoi: { fr: "La mesure du processeur, de la mémoire et du stockage", en: "The processor, memory and storage readings" },
      quand: { fr: "au premier bilan, dans les 30 secondes qui suivent le démarrage", en: "at the first check-up, within 30 seconds of start-up" },
      fonction: null, reglage: null,
      raison: { fr: "Le bilan du micro-ordinateur n'a pas pu se faire.", en: "The computer check-up could not run." } },
    messages: { icone: "list", titre: { fr: "Messages", en: "Messages" }, ou: { fr: "Diagnostics › Journaux", en: "Diagnostics › Logs" },
      quoi: { fr: "Le journal des programmes", en: "The program log" },
      quand: { fr: "au premier message", en: "at the first message" },
      fonction: null, reglage: null,
      raison: { fr: "Le journal ne se lit pas.", en: "The log cannot be read." } },
    acces: { icone: "lock", titre: { fr: "Journal des accès", en: "Access log" }, ou: { fr: "Diagnostics › Journaux", en: "Diagnostics › Logs" },
      quoi: { fr: "La liste des connexions à cette page", en: "The list of sign-ins to this page" },
      quand: { fr: "à la prochaine connexion", en: "at the next sign-in" },
      fonction: { fr: "journal des accès", en: "access log" }, reglage: { fr: "Réglages › Données", en: "Settings › Data", page: "reglages-donnees.html" },
      raison: { fr: "Le journal des accès ne se lit pas.", en: "The access log cannot be read." } }
  };
  var ETATS = { vide: ["clock", "vide", "etqVide"], coupe: ["off", null, "etqCoupe"], inconnu: ["help", "inconnu", "etqInconnu"] };
  // Le bloc tel qu'il s'affiche dans sa page, dans l'état demandé ; `raison` remplace la raison
  // générique quand la Station la donne ; `relire` : href du bouton « Réessayer » ; `action`
  // ({texte, href, icone}) remplace ce bouton (lecture protégée : « Se connecter »).
  function carte(cle, etat, lg, o, raison, relire, action2) {
    var b = BLOCS[cle], t = TXT[lg], e = ETATS[etat], titreV, texte, action = "";
    if (etat === "vide") {
      titreV = t.vide; texte = t.apparaitra(b.quoi[lg], b.quand[lg]);
    } else if (etat === "coupe") {
      if (b.fonction) {
        titreV = t.desactive(b.fonction[lg]); texte = t.coupeTxt;
        action = '<a class="va" href="' + esc(o.adresse(b.reglage.page)) + '">' + ico("sliders", 16) + "<span>" + esc(t.activer(b.reglage[lg])) + "</span></a>";
      } else {
        titreV = t.pasCoupe; texte = t.pasCoupeTxt;
      }
    } else {
      titreV = t.inconnu; texte = action2 ? raison : t.pasZero(raison || b.raison[lg]);
      action = action2 ? '<a class="va" href="' + esc(action2.href) + '">' + ico(action2.icone, 16) + "<span>" + esc(action2.texte) + "</span></a>"
        : '<a class="va" href="' + esc(relire || "#") + '" data-reessayer>' + ico("retry", 16) + "<span>" + esc(t.reessayer) + "</span></a>";
    }
    var tete = '<div style="display:flex;align-items:center;gap:10px;margin-bottom:14px;min-width:0"><span style="color:var(--mut);display:flex">' + ico(b.icone, 18) + "</span>" +
      '<h3 style="margin:0;font-family:' + DISP + ';font-size:17px;font-weight:600;letter-spacing:-.01em;min-width:0">' + esc(b.titre[lg]) + "</h3>" +
      '<span class="etq" style="margin-left:auto">' + ico(e[0], 13, "currentColor", 2) + "<span>" + esc(t[e[2]]) + "</span></span></div>";
    var corps = '<div class="vide" role="status"><span class="vi">' + ico(e[0], 20) + '</span><div style="min-width:0">' +
      '<p class="vt">' + esc(titreV) + '</p><p class="vx">' + esc(texte) + "</p>" + action + "</div></div>";
    return '<section class="p">' + tete + corps + "</section>";
  }

  // ---- lecture
  function lireSans401(api, chemin) {
    return api(chemin).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; });
  }
  function rapport(d) { return d && d.page && d.page.diag && typeof d.page.diag === "object" ? d.page.diag : null; }
  function recepteurs(d, o) {
    var r = rapport(d), rs = r && Array.isArray(r.receivers) ? r.receivers : [];
    return rs;
  }
  // Nom d'un récepteur : libellé réglé (/api/vigie), sinon l'identifiant de la chaîne.
  function nomRx(d, o, id) {
    var x = o.chaines(d).filter(function (p) { return p.id === id; })[0];
    return { label: (x && x.label) || id, modele: x && x.receiver && x.receiver.model ? x.receiver.model : null };
  }

  // ---- « Relancer le bilan » / « Lancer un test complet » : POST /api/diagnostics/run, puis le bilan
  // est relu jusqu'à ce que son heure change (60 s au plus).
  var dernier = null; // message gardé d'un rendu à l'autre (la page se redessine)
  function montrer(b, lg) {
    if (!dernier || Date.now() - dernier.at > 60000) { return; }
    var t = TXT[lg], r = dernier;
    var txt = r.erreur !== null ? t.refus(r.erreur) : r.fait ? t.refait(r.fait) : r.attente ? t.attente : t.demande;
    b.insertAdjacentHTML("afterend", '<span role="' + (r.erreur !== null ? "alert" : "status") + '" style="font-size:13px;color:' +
      (r.erreur !== null ? "var(--errt)" : "var(--ink2)") + ';align-self:center">' + esc(txt) + "</span>");
  }
  function brancherRelance(main, o) {
    main.querySelectorAll("[data-relancer]").forEach(function (b) {
      montrer(b, o.langue());
      b.addEventListener("click", function () {
        var avant = null;
        b.disabled = true;
        o.api("/api/diagnostics").then(function (r) { avant = r && r.at_utc; return o.api("/api/diagnostics/run", { methode: "POST", corps: {} }); })
          .then(function () {
            dernier = { at: Date.now(), erreur: null };
            o.rendre();
            var debut = Date.now();
            var suivre = function () {
              o.api("/api/diagnostics").then(function (r) {
                if (r && r.at_utc && r.at_utc !== avant) {
                  dernier = { at: Date.now(), erreur: null, fait: hms(msDe(r.at_utc)) };
                  o.rafraichir();
                } else if (Date.now() - debut < 60000) {
                  setTimeout(suivre, 2000);
                } else {
                  dernier = { at: Date.now(), erreur: null, attente: true };
                  o.rendre();
                }
              }, function () { setTimeout(suivre, 2000); });
            };
            setTimeout(suivre, 2000);
          }, function (e) {
            dernier = { at: Date.now(), erreur: e && e.message ? String(e.message) : "" };
            o.rendre();
          });
      });
    });
    main.querySelectorAll("[data-reessayer]").forEach(function (x) {
      x.addEventListener("click", function (ev) { ev.preventDefault(); o.rafraichir(); });
    });
  }

  return { MONO: MONO, DISP: DISP, esc: esc, a: a, ico: ico, chipc: chipc, panelHead: panelHead, btn: btn, lienBtn: lienBtn, pageHead: pageHead,
    card: card, check: check, autres: autres, tbl: tbl, champ: champ, fin: fin, courbe: courbe, TXT: TXT, titre: titre, niveau: niveau,
    trier: trier, ligne: ligne, hm: hm, hms: hms, msDe: msDe, quand: quand, carte: carte, BLOCS: BLOCS, lireSans401: lireSans401,
    rapport: rapport, recepteurs: recepteurs, nomRx: nomRx, brancherRelance: brancherRelance };
})();

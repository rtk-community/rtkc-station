// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : éléments communs des pages de l'onglet « État » (Ciel et signal,
// Position, Liaisons, Journal, états sans donnée). Ce sont les primitives du générateur des dessins
// (generateur : gen.py, pages.py, subpages.py, etats.py, complements.py), écrites en JavaScript avec
// les mêmes styles : page_head, card, tbl, rxpick, line_chart, evrow, field, kv, btn, chipc,
// legend_shape, skyplot, bars, etats.carte, fenetre, resultat, lien_btn ; puis les mêmes règles que
// lui (inks : encre des mots d'état ; svgvars : couleurs des dessins dans « style »).
//
// Aucune donnée ici : chaque page passe les valeurs lues sur la Station (décision D6).
/* global Vigie */
var VigieEtat = (function () {
  "use strict";

  var MONO = "'IBM Plex Mono',ui-monospace,monospace";
  var DISP = "'Bricolage Grotesque','IBM Plex Sans',sans-serif";
  var SEUIL_CN0 = 35; // dB-Hz : signal faible (seuil des dessins et de la page Accueil)
  var SYS = { G: "G", E: "E", R: "R", C: "B" };
  var NOM_SYS = { G: "GPS", E: "Galileo", R: "GLONASS", C: "BeiDou", J: "QZSS", I: "NavIC", S: "SBAS" };
  var ORDRE_SYS = ["G", "E", "R", "C", "J", "I", "S"];
  var DIFFUSION = { ntrip: 1, ntrip_caster: 1, tcp_server: 1, serial: 1 };
  var ACTIVES = { connected: 1, listening: 1, writing: 1 };

  var ICON = {
    flux: '<path d="M3 12h4l2.5-7 5 14 2.5-7h4"/>',
    chip: '<rect x="6" y="6" width="12" height="12" rx="2"/><path d="M9.5 2.5v3.5M14.5 2.5v3.5M9.5 18v3.5M14.5 18v3.5M2.5 9.5H6M2.5 14.5H6M18 9.5h3.5M18 14.5h3.5"/>',
    sliders: '<path d="M4 7h9M17 7h3M4 17h3M11 17h9"/><circle cx="15" cy="7" r="2"/><circle cx="9" cy="17" r="2"/>',
    check: '<circle cx="12" cy="12" r="9"/><path d="m8 12.5 2.8 2.8L16.2 9.5"/>',
    warn: '<path d="M12 3.5 22 20H2z"/><path d="M12 10v4.5M12 17.2v.3"/>',
    stop: '<path d="M8.2 3h7.6L21 8.2v7.6L15.8 21H8.2L3 15.800V8.2z"/><path d="m9 9 6 6M15 9l-6 6"/>',
    antenna: '<path d="M12 21V11"/><circle cx="12" cy="9" r="2"/><path d="M7.5 13a6 6 0 0 1 0-8M16.500 5a6 6 0 0 1 0 8M4.500 15.500a10 10 0 0 1 0-13M19.500 2.500a10 10 0 0 1 0 13"/><path d="M8 21h8"/>',
    box: '<rect x="3" y="7" width="18" height="10" rx="2"/><path d="M7 12h.01M10.500 12h.01M15 12h3"/>',
    hub: '<circle cx="12" cy="12" r="3"/><circle cx="4.500" cy="5" r="1.800"/><circle cx="19.500" cy="5" r="1.800"/><circle cx="4.500" cy="19" r="1.800"/><circle cx="19.500" cy="19" r="1.800"/><path d="m6 6.300 3.700 3.500M18 6.300l-3.700 3.500M6 17.700l3.700-3.500M18 17.700l-3.700-3.500"/>',
    cast: '<path d="M12 20V12"/><path d="M8.500 15.500a5 5 0 1 1 7 0M5.500 18.500a9 9 0 1 1 13 0"/>',
    pin: '<circle cx="12" cy="12" r="3"/><path d="M12 2v4M12 18v4M2 12h4M18 12h4"/>',
    down: '<path d="M12 4v11M7.500 11 12 15.500 16.500 11"/><path d="M4.500 20h15"/>',
    retry: '<path d="M20 12a8 8 0 1 1-2.600-5.900"/><path d="M20 4v5h-5"/>',
    clock: '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3.500 2"/>',
    search: '<circle cx="11" cy="11" r="6.500"/><path d="m20 20-4.200-4.200"/>',
    user: '<circle cx="12" cy="8.500" r="3.500"/><path d="M5 20c.8-3.500 3.500-5.500 7-5.500s6.200 2 7 5.500"/>',
    off: '<path d="M12 3v8"/><path d="M6.300 6.800a8 8 0 1 0 11.400 0"/>',
    help: '<circle cx="12" cy="12" r="9"/><path d="M9.500 9.500a2.500 2.500 0 1 1 3.500 2.300c-.700.300-1 .900-1 1.600v.600"/><path d="M12 17.200v.3"/>',
    list: '<path d="M9 6h11M9 12h11M9 18h11"/><path d="M4.500 6h.01M4.500 12h.01M4.500 18h.01"/>'
  };

  var TXT = {
    fr: {
      rxAffiche: "Récepteur affiché", hier: "hier ", inconnu: "inconnu", nonDispo: "non disponible",
      jours: ["dimanche", "lundi", "mardi", "mercredi", "jeudi", "vendredi", "samedi"],
      etats: { vide: ["Rien encore enregistré", "Vide"], coupe: [null, "Désactivé"], inconnu: ["Donnée inconnue", "Inconnu"] },
      coupeTexte: "Rien n'est enregistré tant que ce réglage est coupé.",
      sansReglage: "Ne peut pas être désactivé",
      sansReglageTexte: "Ce bloc ne dépend d'aucun réglage : il s'affiche dès que la donnée existe.",
      reessayer: "Réessayer", activer: function (r) { return "Activer dans " + r; },
      desactive: function (f) { return "Désactivé : " + f; },
      pasZero: " La valeur n'est pas zéro : elle n'est pas connue."
    },
    en: {
      rxAffiche: "Receiver shown", hier: "yesterday ", inconnu: "unknown", nonDispo: "not available",
      jours: ["Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"],
      etats: { vide: ["Nothing recorded yet", "Empty"], coupe: [null, "Turned off"], inconnu: ["Data unknown", "Unknown"] },
      coupeTexte: "Nothing is recorded while this setting is off.",
      sansReglage: "Cannot be turned off",
      sansReglageTexte: "This block depends on no setting: it shows as soon as the data exists.",
      reessayer: "Try again", activer: function (r) { return "Turn on in " + r; },
      desactive: function (f) { return "Turned off: " + f; },
      pasZero: " The value is not zero: it is not known."
    }
  };

  var esc = Vigie.esc;
  function a(col, pct) { return "color-mix(in srgb," + col + " " + pct + "%,transparent)"; }
  // Une décimale, arrondi des milieux exacts au pair (comme le générateur du dessin).
  function f1(x) {
    var m = /^(-?)(\d+)\.(\d)50*$/.exec(x.toFixed(30));
    if (m && Number(m[3]) % 2 === 0) { return (m[1] === "-" ? "-" : "") + m[2] + "." + m[3]; }
    return x.toFixed(1);
  }
  function ico(n, s, col, sw) {
    return '<svg aria-hidden="true" width="' + (s || 20) + '" height="' + (s || 20) + '" viewBox="0 0 24 24" fill="none" stroke="' + (col || "currentColor") +
      '" stroke-width="' + (sw || 1.7) + '" stroke-linecap="round" stroke-linejoin="round" style="flex:none">' + ICON[n] + "</svg>";
  }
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
  function card(icon, title, meta, body, cls, attr) {
    return '<section class="p ' + (cls || "") + '"' + (attr || "") + ">" + panelHead(icon, title, meta) + body + "</section>";
  }
  function pageHead(title, text, right) {
    return '<div class="ph"><div><h1>' + esc(title) + "</h1><p>" + esc(text) + '</p></div><div style="display:flex;gap:10px;flex-wrap:wrap;align-items:center">' + (right || "") + "</div></div>";
  }
  function btn(text, icon, kind, col, attr) {
    var st = kind === "solid" ? "background:" + col + ";color:var(--onacc);border:1px solid " + col
      : "background:transparent;color:var(--ink);border:1px solid var(--line)";
    return '<button type="button"' + (attr || "") + ' style="display:inline-flex;align-items:center;justify-content:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;' +
      "font:600 14px 'IBM Plex Sans',sans-serif;cursor:pointer;" + st + '">' + (icon ? ico(icon, 16, "currentColor", 2) : "") + esc(text) + "</button>";
  }
  function lienBtn(text, href, icon, plein, attr) {
    var st = plein ? "background:" + plein + ";color:var(--onacc);border:1px solid " + plein : "color:var(--ink);border:1px solid var(--line)";
    return '<a href="' + esc(href) + '"' + (attr || "") + ' style="display:inline-flex;align-items:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;font:600 14px \'IBM Plex Sans\',sans-serif;' +
      st + '">' + (icon ? ico(icon, 16, "currentColor", 2) : "") + esc(text) + "</a>";
  }
  function kv(k, v, col, long) {
    return '<div style="display:flex;justify-content:space-between;gap:12px;align-items:baseline;padding:9px 0;border-top:1px solid var(--line)">' +
      '<span style="font-size:13px;color:var(--mut)">' + esc(k) + '</span><span style="font-family:' + MONO + ";font-size:13.500px;color:" + (col || "var(--ink)") +
      ";text-align:right" + (long ? ";min-width:0;overflow-wrap:anywhere" : "") + '">' + esc(v) + "</span></div>";
  }
  // Valeur longue (adresse, message) : coupée où il faut sur un téléphone (partie ajoutée seulement).
  function kvl(k, v) { return kv(k, v, null, true); }
  // Tableau du dessin : `rows` déjà écrites (<tr>…</tr>).
  function tbl(head, rows, minw) {
    return '<div class="tbl"><table style="min-width:' + (minw || 560) + 'px"><thead><tr>' + head.map(function (h) { return "<th>" + esc(h) + "</th>"; }).join("") +
      "</tr></thead><tbody>" + rows.join("") + "</tbody></table></div>";
  }
  // Choix du récepteur affiché (`rxs` : [{n, nom}] ; `on` : rang choisi). Liens « #rN ».
  function rxpick(lg, rxs, on) {
    var b = rxs.map(function (r, i) {
      var sel = i === on;
      return '<a href="#r' + (i + 1) + '" data-rx="' + i + '" style="display:inline-flex;align-items:center;gap:8px;min-height:40px;padding:0 14px;border-radius:10px;font-size:13.5px;font-weight:500;' +
        "border:1px solid " + (sel ? "var(--ink2)" : "var(--line)") + ";background:" + (sel ? "var(--p2)" : "transparent") + ";color:" + (sel ? "var(--ink)" : "var(--ink2)") + '"' +
        (sel ? ' aria-current="true"' : "") + '><span style="font-family:' + MONO + '">' + (i + 1) + "</span>" + esc(r) + "</a>";
    }).join("");
    return '<div role="group" aria-label="' + esc(TXT[lg].rxAffiche) + '" style="display:flex;gap:8px;flex-wrap:wrap;align-items:center"><span style="font-size:13px;color:var(--mut);margin-right:4px">' +
      esc(TXT[lg].rxAffiche) + "</span>" + b + "</div>";
  }
  // Courbes sur 24 heures (line_chart) : `series` = [{nom, points: [[fraction 0..1, valeur]], col, dash}].
  function lineChart(series, lo, hi, H, labels, ylab, aria) {
    var W = 1000;
    var X = function (f) { return f * W; };
    var Y = function (v) { return H - 10 - (Math.max(lo, Math.min(hi, v)) - lo) / (hi - lo) * (H - 20); };
    var o = ['<svg role="img" aria-label="' + esc(aria) + '" viewBox="0 0 ' + W + " " + H + '" preserveAspectRatio="none" class="draw" style="width:100%;height:' + H + 'px;display:block">'];
    [0, 0.5, 1].forEach(function (f) { o.push('<path d="M0 ' + (10 + f * (H - 20)).toFixed(1) + "H" + W + '" vector-effect="non-scaling-stroke" style="stroke:var(--line)"/>'); });
    series.forEach(function (s) {
      if (!s.points.length) { return; }
      var d = s.points.map(function (p, i) {
        var saut = i > 0 && p[2];
        return (i === 0 || saut ? "M" : "L") + X(p[0]).toFixed(1) + " " + Y(p[1]).toFixed(1);
      }).join(" ");
      o.push('<path d="' + d + '" fill="none" stroke-width="2.2" stroke-dasharray="' + s.dash + '" vector-effect="non-scaling-stroke" style="stroke:' + s.col + '"/>');
    });
    o.push("</svg>");
    var leg = series.map(function (s) {
      return '<span style="display:inline-flex;align-items:center;gap:8px;font-size:13px;color:var(--ink2)"><svg aria-hidden="true" width="28" height="8"><path d="M0 4H28" stroke-width="2.5" stroke-dasharray="' +
        s.dash + '" style="stroke:' + s.col + '"/></svg>' + esc(s.nom) + "</span>";
    }).join("");
    return '<div style="display:flex;gap:6px 20px;flex-wrap:wrap;margin-bottom:12px">' + leg + "</div>" +
      '<div style="display:flex;gap:8px"><div style="display:flex;flex-direction:column;justify-content:space-between;font-family:' + MONO + ';font-size:11px;color:var(--mut);padding:4px 0;min-width:22px;text-align:right">' +
      ylab.map(function (y) { return "<span>" + esc(y) + "</span>"; }).join("") + '</div><div style="flex:1;min-width:0">' + o.join("") + "</div></div>" +
      '<div style="display:flex;justify-content:space-between;font-family:' + MONO + ';font-size:11px;color:var(--mut);padding:6px 0 0 30px">' +
      labels.map(function (l) { return "<span>" + esc(l) + "</span>"; }).join("") + "</div>";
  }
  // Repères de l'axe du temps sur 24 heures, à l'heure de l'appareil : il y a 24, 18, 12 et 6 heures,
  // puis maintenant.
  function axe24(lg, now) {
    return [24, 18, 12, 6, 0].map(function (h) {
      var d = new Date(now - h * 3600000);
      return (h === 24 ? TXT[lg].hier : "") + deux(d.getHours()) + ":" + deux(d.getMinutes());
    });
  }
  function evrow(t, txt, kind, who) {
    var col = { ok: "var(--ok)", warn: "var(--warn)", err: "var(--err)", mut: "var(--mut)" }[kind];
    var icn = { ok: "check", warn: "warn", err: "stop", mut: "clock" }[kind];
    var w = who ? '<span style="font-size:12px;color:var(--mut)">' + esc(who) + "</span>" : "";
    return '<div style="display:flex;gap:14px;padding:12px 0;border-top:1px solid var(--line)"><span style="font-family:' + MONO + ';font-size:12.5px;color:var(--mut);flex:0 0 52px;padding-top:2px">' + esc(t) + "</span>" +
      '<span style="color:' + col + ';display:flex;padding-top:1px">' + ico(icn, 18, col, 1.9) + '</span><div style="flex:1;min-width:0;display:flex;flex-direction:column;gap:2px"><span style="font-size:14px;line-height:1.5;color:var(--ink)">' +
      esc(txt) + "</span>" + w + "</div></div>";
  }
  // Liste déroulante du dessin (field, kind « select ») : `opts` = [[valeur, texte]].
  function champ(id, label, opts, val, attr) {
    return '<div class="fd "><label for="' + id + '">' + esc(label) + '</label><select id="' + id + '"' + (attr || "") + ">" + opts.map(function (o) {
      return '<option value="' + esc(o[0]) + '"' + (o[0] === val ? " selected" : "") + ">" + esc(o[1]) + "</option>";
    }).join("") + "</select></div>";
  }
  function shape(s, x, y, r, fill, stroke, sw) {
    var st = 'fill="' + fill + '" stroke="' + (stroke || "none") + '" stroke-width="' + (sw || 0) + '"';
    if (s === "G") { return '<circle cx="' + f1(x) + '" cy="' + f1(y) + '" r="' + r + '" ' + st + "/>"; }
    if (s === "E") { return '<path d="M' + f1(x) + " " + f1(y - r * 1.25) + "l" + f1(r * 1.25) + " " + f1(r * 1.25) + "l" + f1(-r * 1.25) + " " + f1(r * 1.25) + "l" + f1(-r * 1.25) + " " + f1(-r * 1.25) + 'z" ' + st + "/>"; }
    if (s === "R") { return '<path d="M' + f1(x) + " " + f1(y - r * 1.2) + "l" + f1(r * 1.15) + " " + f1(r * 2.05) + "h" + f1(-r * 2.3) + 'z" ' + st + "/>"; }
    return '<rect x="' + f1(x - r * 0.95) + '" y="' + f1(y - r * 0.95) + '" width="' + f1(r * 1.9) + '" height="' + f1(r * 1.9) + '" rx="1" ' + st + "/>";
  }
  function forme(sys) { return SYS[sys] || "B"; }
  function couleur(sys) { return SYS[sys] ? "var(--" + SYS[sys] + ")" : "var(--ink2)"; }
  function legendShape(sys) {
    return '<svg aria-hidden="true" width="14" height="14" viewBox="-7 -7 14 14" style="flex:none">' + shape(forme(sys), 0, 0, 4.2, couleur(sys)) + "</svg>";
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
  function finir(html) { return svgvars(inks(html)); }

  // ---- états sans donnée (etats.carte) : bloc complet, avec son titre, son étiquette et son message.
  // `b` = {icone, titre, vide, fonction, reglage: [texte, page], raison} (textes déjà dans la langue).
  function carte(lg, b, etat, lienInconnu) {
    var x = TXT[lg], e = x.etats[etat], icone = { vide: "clock", coupe: "off", inconnu: "help" }[etat];
    var titre = e[0], texte, action = "";
    if (etat === "vide") { texte = b.vide; }
    else if (etat === "coupe") {
      if (b.fonction) {
        titre = x.desactive(b.fonction); texte = x.coupeTexte;
        action = b.reglage ? '<a class="va" href="' + esc(b.reglage[1]) + '">' + ico("sliders", 16) + "<span>" + esc(x.activer(b.reglage[0])) + "</span></a>" : "";
      } else { titre = x.sansReglage; texte = x.sansReglageTexte; }
    } else {
      texte = b.raison + x.pasZero;
      action = '<a class="va" href="' + esc(lienInconnu || "#") + '">' + ico("retry", 16) + "<span>" + esc(x.reessayer) + "</span></a>";
    }
    var tete = '<div style="display:flex;align-items:center;gap:10px;margin-bottom:14px;min-width:0"><span style="color:var(--mut);display:flex">' + ico(b.icone, 18) + "</span>" +
      '<h3 style="margin:0;font-family:' + DISP + ';font-size:17px;font-weight:600;letter-spacing:-.01em;min-width:0">' + esc(b.titre) + "</h3>" +
      '<span class="etq" style="margin-left:auto">' + ico(icone, 13, "currentColor", 2) + "<span>" + esc(e[1]) + "</span></span></div>";
    var corps = '<div class="vide" role="status"><span class="vi">' + ico(icone, 20) + '</span><div style="min-width:0"><p class="vt">' + esc(titre) + '</p><p class="vx">' + esc(texte) + "</p>" + action + "</div></div>";
    return { tete: tete, corps: corps, html: '<section class="p">' + tete + corps + "</section>" };
  }

  // ---- fenêtres (complements.fenetre et complements.resultat), posées dans .app après main.
  function fenetre(titre, corps, pied) {
    return '<div class="voile"><div class="dlg" role="dialog" aria-modal="true" aria-labelledby="dlgT"><h2 id="dlgT">' + esc(titre) + "</h2>" + corps + '<div class="pied">' + pied + "</div></div></div>";
  }
  function resultat(kind, titre, texte, pied) {
    var col = { ok: "var(--ok)", warn: "var(--warn)", err: "var(--err)" }[kind], ic = { ok: "check", warn: "warn", err: "stop" }[kind];
    return '<div class="voile"><div class="dlg" role="dialog" aria-modal="true" aria-labelledby="dlgT"><div class="res"><span class="ri" style="background:' + a(col, 16) + ";color:" + col + '">' + ico(ic, 22) +
      '</span><div style="min-width:0"><h2 id="dlgT">' + esc(titre) + '</h2><p style="margin-top:6px">' + esc(texte) + '</p></div></div><div class="pied">' + pied + "</div></div></div>";
  }

  // ---- lecture des données
  function nb(v) { return typeof v === "number" && isFinite(v) ? v : null; }
  function meilleur(cnr) {
    var b = null;
    Object.keys(cnr || {}).forEach(function (k) { var v = nb(cnr[k]); if (v !== null && (b === null || v > b)) { b = v; } });
    return b;
  }
  // Satellites d'une chaîne (`sky` de /api/status) : `used` = signal mesuré, rien de plus (la page écrit
  // « signal reçu » : la Station ne sait pas si le satellite sert à un calcul).
  function sats(p) {
    return (p && Array.isArray(p.sky) ? p.sky : []).map(function (s) {
      var cn = meilleur(s.cnr), sat = String(s.sat || "");
      return { sys: String(s.sys || sat.charAt(0)), prn: sat.slice(1), nom: sat, az: nb(s.az), el: nb(s.el), cn: cn, used: cn !== null };
    });
  }
  function nomSat(d) { return (SYS[d.sys] === "B" ? "C" : d.sys) + d.prn; }
  function entreeActive(p) {
    var e = p && Array.isArray(p.inputs) ? p.inputs : [];
    return e[nb(p && p.active_input) || 0] || e[0] || null;
  }
  function diffusions(p) { return (p && Array.isArray(p.outputs) ? p.outputs : []).filter(function (o) { return DIFFUSION[o.kind]; }); }
  function deux(n) { return String(n).padStart(2, "0"); }
  function heureMinute(ms) { var d = new Date(ms); return deux(d.getHours()) + ":" + deux(d.getMinutes()); }
  function heureSeconde(ms) { var d = new Date(ms); return heureMinute(ms) + ":" + deux(d.getSeconds()); }
  function date(ms, lg) { return new Date(ms).toLocaleDateString(lg === "en" ? "en-GB" : "fr-FR", { day: "numeric", month: "short", year: "numeric" }); }
  // Durée courte : « 3 h 12 », « 9 min », « 40 s ».
  function duree(s) {
    s = Math.max(0, Math.floor(s));
    var h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60);
    if (h) { return h + " h " + deux(m); }
    return m ? m + " min" : s + " s";
  }
  // Chaînes affichées : toutes (4 au plus).
  function chaines(d) {
    var st = d.status || {};
    return (Array.isArray(st.pipelines) ? st.pipelines : []).slice(0, 4);
  }
  function infos(d, o) {
    var ids = o.chaines(d);
    return function (p) { return ids.filter(function (x) { return x.id === p.id; })[0] || {}; };
  }
  function nomRx(p, info, k) { var i = info(p); return i.label || i.mountpoint || p.id || String(k + 1); }

  return {
    MONO: MONO, DISP: DISP, SEUIL_CN0: SEUIL_CN0, SYS: SYS, NOM_SYS: NOM_SYS, ORDRE_SYS: ORDRE_SYS, DIFFUSION: DIFFUSION, ACTIVES: ACTIVES,
    TXT: TXT, esc: esc, a: a, f1: f1, ico: ico, chipc: chipc, panelHead: panelHead, card: card, pageHead: pageHead, btn: btn, lienBtn: lienBtn,
    kv: kv, kvl: kvl, tbl: tbl, rxpick: rxpick, lineChart: lineChart, axe24: axe24, evrow: evrow, champ: champ, shape: shape, forme: forme,
    couleur: couleur, legendShape: legendShape, inks: inks, svgvars: svgvars, finir: finir, carte: carte, fenetre: fenetre, resultat: resultat,
    nb: nb, sats: sats, nomSat: nomSat, entreeActive: entreeActive, diffusions: diffusions, deux: deux, heureMinute: heureMinute,
    heureSeconde: heureSeconde, date: date, duree: duree, chaines: chaines, infos: infos, nomRx: nomRx
  };
})();

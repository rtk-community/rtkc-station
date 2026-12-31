// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : pièces communes de l'onglet « Flux » (Comparaison, Qualité du
// signal, Disponibilité, Détail par récepteur). Design : dessins flux*.html et leurs états sans
// donnée (flux-etats-vides.html) ; les éléments reprennent les styles du générateur du dessin
// (generateur/gen.py et pages.py : panel_head, kv, card, page_head ; subpages.py : rxpick,
// line_chart ; complements.py et etats.py : blocs « Vide », « Désactivé », « Inconnu »).
//
// Règle (décision D6 du 16/12/2026) : les textes et les valeurs sont ceux de la Station ; ce
// qu'elle ne sait pas s'écrit « inconnu » ou « non disponible », avec la raison (D7).
/* global Vigie */
var VigieFlux = (function () {
  "use strict";
  var MONO = "'IBM Plex Mono',ui-monospace,monospace";
  var DISP = "'Bricolage Grotesque','IBM Plex Sans',sans-serif";
  // Couleur et pointillé de chaque récepteur (dessin : 1 G plein, 2 E « 7 4 », 3 B « 2 4 ») ; le
  // quatrième (4 au plus) prend la couleur restante du dessin.
  var RX_COL = ["var(--G)", "var(--E)", "var(--B)", "var(--R)"];
  var RX_TIRET = ["", "7 4", "2 4", "10 3 2 3"];
  // Constellations (dessin flux-qualite : GPS G, Galileo E « 7 4 », GLONASS R « 2 4 », BeiDou B
  // « 10 3 2 3 ») ; les autres, sans couleur propre dans le dessin, en gris.
  var SYS_COL = { G: "var(--G)", E: "var(--E)", R: "var(--R)", C: "var(--B)", J: "var(--ink2)", I: "var(--mut)", S: "var(--mut)" };
  var SYS_TIRET = { G: "", E: "7 4", R: "2 4", C: "10 3 2 3", J: "4 2", I: "1 3", S: "6 2 1 2" };
  var NOM_SYS = { G: "GPS", E: "Galileo", R: "GLONASS", C: "BeiDou", J: "QZSS", I: "NavIC", S: "SBAS" };
  var ORDRE_SYS = ["G", "E", "R", "C", "J", "I", "S"];
  var ACTIVES = { connected: 1, listening: 1, writing: 1 };

  var ICON = {
    flux: '<path d="M3 12h4l2.5-7 5 14 2.5-7h4"/>',
    chip: '<rect x="6" y="6" width="12" height="12" rx="2"/><path d="M9.5 2.5v3.5M14.5 2.5v3.5M9.5 18v3.5M14.5 18v3.5M2.5 9.5H6M2.5 14.5H6M18 9.5h3.5M18 14.5h3.5"/>',
    cast: '<path d="M12 20V12"/><path d="M8.500 15.500a5 5 0 1 1 7 0M5.500 18.500a9 9 0 1 1 13 0"/>',
    antenna: '<path d="M12 21V11"/><circle cx="12" cy="9" r="2"/><path d="M7.5 13a6 6 0 0 1 0-8M16.500 5a6 6 0 0 1 0 8M4.500 15.500a10 10 0 0 1 0-13M19.500 2.500a10 10 0 0 1 0 13"/><path d="M8 21h8"/>',
    clock: '<circle cx="12" cy="12" r="9"/><path d="M12 7v5l3.500 2"/>',
    warn: '<path d="M12 3.5 22 20H2z"/><path d="M12 10v4.5M12 17.2v.3"/>',
    pin: '<circle cx="12" cy="12" r="3"/><path d="M12 2v4M12 18v4M2 12h4M18 12h4"/>',
    power: '<path d="M12 3v8"/><path d="M6.300 6.800a8 8 0 1 0 11.400 0"/>',
    question: '<circle cx="12" cy="12" r="9"/><path d="M9.500 9.500a2.500 2.500 0 1 1 3.500 2.300c-.700.300-1 .900-1 1.600v.600"/><path d="M12 17.200v.3"/>',
    sliders: '<path d="M4 7h9M17 7h3M4 17h3M11 17h9"/><circle cx="15" cy="7" r="2"/><circle cx="9" cy="17" r="2"/>',
    retry: '<path d="M20 12a8 8 0 1 1-2.600-5.900"/><path d="M20 4v5h-5"/>',
    liste: '<path d="M9 6h11M9 12h11M9 18h11"/><path d="M4.500 6h.01M4.500 12h.01M4.500 18h.01"/>'
  };

  var T = {
    fr: {
      rx: function (k, l) { return (k + 1) + " · " + l; },
      hier: function (h) { return "hier " + h; },
      affiche: "Récepteur affiché",
      videT: "Rien encore enregistré", offT: function (r) { return "Désactivé : " + r; },
      offX: "Rien n'est enregistré tant que ce réglage est coupé.", inconnuT: "Donnée inconnue",
      inconnuX: function (r) { return r + " La valeur n'est pas zéro : elle n'est pas connue."; },
      activer: function (o) { return "Activer dans " + o; }, reessayer: "Réessayer",
      historiques: "historiques", donnees: "Réglages › Données",
      kbs: "kb/s", hz: "Hz", s: "s", rare: "rare", toutes: function (x) { return "toutes les " + x + " s"; }, enMesure: "mesure en cours", nonDispo: "non disponible", inconnu: "inconnu", nonLu: "La Station n'a pas donné cette mesure.",
      messagesAide: "La Station compte ces messages après traitement du flux, avant le filtrage par sortie.",
      messagesLien: "Vérifier les transmissions par destination dans Liaisons",
      periode: "Période", h1: "1 h", h6: "6 h", h24: "24 h",
      etqVide: "Vide", etqOff: "Désactivé", etqInconnu: "Inconnu"
    },
    en: {
      rx: function (k, l) { return (k + 1) + " · " + l; },
      hier: function (h) { return "yesterday " + h; },
      affiche: "Receiver shown",
      videT: "Nothing recorded yet", offT: function (r) { return "Off: " + r; },
      offX: "Nothing is recorded while this setting is off.", inconnuT: "Unknown data",
      inconnuX: function (r) { return r + " The value is not zero: it is not known."; },
      activer: function (o) { return "Turn on in " + o; }, reessayer: "Try again",
      historiques: "history", donnees: "Settings › Data",
      kbs: "kb/s", hz: "Hz", s: "s", rare: "rare", toutes: function (x) { return "every " + x + " s"; }, enMesure: "measuring", nonDispo: "not available", inconnu: "unknown", nonLu: "The Station did not give this measurement.",
      messagesAide: "The Station counts these messages after processing the stream, before filtering each output.",
      messagesLien: "Check transmissions by destination in Links",
      periode: "Period", h1: "1 h", h6: "6 h", h24: "24 h",
      etqVide: "Empty", etqOff: "Turned off", etqInconnu: "Unknown"
    }
  };

  // Noms des états des entrées et des sorties (mêmes mots que l'ancien écran).
  var ETATS = {
    fr: { receiving: "reçoit", connected: "relié", listening: "à l'écoute", writing: "en écriture", connecting: "connexion", retry: "nouvel essai", waiting_data: "attend des données",
      silent: "muet", maintenance: "maintenance", conflict: "point de montage occupé", error: "erreur", auth_refused: "mot de passe refusé", not_found: "point de montage inconnu",
      disabled: "suspendu", absent: "débranché" },
    en: { receiving: "receiving", connected: "connected", listening: "listening", writing: "writing", connecting: "connecting", retry: "retrying", waiting_data: "waiting for data",
      silent: "silent", maintenance: "maintenance", conflict: "mountpoint in use", error: "error", auth_refused: "password refused", not_found: "unknown mountpoint",
      disabled: "suspended", absent: "unplugged" }
  };
  // Bandes de fréquence (chiffre RINEX).
  var BANDES = { 1: "L1/E1/B1", 2: "L2", 5: "L5/E5a", 6: "E6/B3", 7: "E5b/B2", 8: "E5" };
  function etat(lg, s) { return ETATS[lg][s] || s || "—"; }

  var esc = Vigie.esc;
  function nb(x) { return typeof x === "number" && isFinite(x) ? x : null; }
  function ico(n, s, col, sw) {
    return '<svg aria-hidden="true" width="' + (s || 20) + '" height="' + (s || 20) + '" viewBox="0 0 24 24" fill="none" stroke="' + (col || "currentColor") +
      '" stroke-width="' + (sw || 1.7) + '" stroke-linecap="round" stroke-linejoin="round" style="flex:none">' + ICON[n] + "</svg>";
  }
  function panelHead(icon, title, meta) {
    var m = meta ? '<span style="margin-left:auto;font-family:' + MONO + ';font-size:12px;color:var(--mut);text-align:right">' + esc(meta) + "</span>" : "";
    return '<div style="display:flex;align-items:center;gap:10px;margin-bottom:18px"><span style="color:var(--mut);display:flex">' + ico(icon, 18) + "</span>" +
      '<h2 style="margin:0;font-family:' + DISP + ';font-size:18px;font-weight:600;letter-spacing:-.01em">' + esc(title) + "</h2>" + m + "</div>";
  }
  function card(icon, title, meta, body, cls, attr) {
    return '<section class="p' + (cls ? " " + cls : "") + '"' + (attr || "") + ">" + panelHead(icon, title, meta) + body + "</section>";
  }
  function pageHead(title, text, right) {
    return '<div class="ph"><div><h1>' + esc(title) + "</h1><p>" + esc(text) + '</p></div><div style="display:flex;gap:10px;flex-wrap:wrap;align-items:center">' + (right || "") + "</div></div>";
  }
  function kv(k, v, col) {
    return '<div style="display:flex;justify-content:space-between;gap:12px;align-items:baseline;padding:9px 0;border-top:1px solid var(--line)">' +
      '<span style="font-size:13px;color:var(--mut)">' + esc(k) + '</span><span style="font-family:' + MONO + ";font-size:13.500px;color:" + (col || "var(--ink)") +
      ';text-align:right">' + esc(v) + "</span></div>";
  }
  function tbl(head, rows, minw) {
    return '<div class="tbl"><table style="min-width:' + minw + 'px"><thead><tr>' + head.map(function (h) { return "<th>" + esc(h) + "</th>"; }).join("") +
      "</tr></thead><tbody>" + rows.join("") + "</tbody></table></div>";
  }
  // Bloc sans donnée (dessin flux-etats-vides.html) : « vide » (rien encore enregistré, `quand` dit
  // quand ça viendra), « off » (réglage coupé : `reglage`, lien vers la page du réglage),
  // « inconnu » (la donnée devrait exister : `raison`, lien « Réessayer » vers la page).
  function vide(lg, genre, o) {
    var t = T[lg], ic = genre === "off" ? "power" : genre === "inconnu" ? "question" : "clock", titre, texte, lien = "";
    if (genre === "off") {
      titre = t.offT(o.reglage); texte = t.offX;
      if (o.href) { lien = '<a class="va" href="' + esc(o.href) + '">' + ico("sliders", 16) + "<span>" + esc(t.activer(o.ou)) + "</span></a>"; }
    } else if (genre === "inconnu") {
      titre = t.inconnuT; texte = t.inconnuX(o.raison);
      lien = '<a class="va" href="' + esc(o.href) + '" data-reessayer>' + ico("retry", 16) + "<span>" + esc(t.reessayer) + "</span></a>";
    } else {
      titre = t.videT; texte = o.quand;
    }
    return '<div class="vide" role="status"><span class="vi">' + ico(ic, 20) + '</span><div style="min-width:0"><p class="vt">' + esc(titre) +
      '</p><p class="vx">' + esc(texte) + "</p>" + lien + "</div></div>";
  }
  // « Désactivé : historiques » (réglage de la Station C, Réglages › Données).
  function videHisto(lg) { return vide(lg, "off", { reglage: T[lg].historiques, ou: T[lg].donnees, href: "reglages-donnees.html" }); }
  // Bloc entier sans donnée, en-tête du catalogue du dessin (flux-etats-vides.html) : icône du bloc,
  // titre, étiquette de l'état avec son icône (« Vide », « Désactivé », « Inconnu »), puis le corps
  // `corps` (vide, videHisto) ; `genre` : "vide", "off" ou "inconnu".
  function bloc(lg, genre, icone, titre, corps, cls) {
    var t = T[lg], e = genre === "off" ? ["power", t.etqOff] : genre === "inconnu" ? ["question", t.etqInconnu] : ["clock", t.etqVide];
    return '<section class="p' + (cls ? " " + cls : "") + '"><div style="display:flex;align-items:center;gap:10px;margin-bottom:14px;min-width:0"><span style="color:var(--mut);display:flex">' +
      ico(icone, 18) + '</span><h3 style="margin:0;font-family:' + DISP + ';font-size:17px;font-weight:600;letter-spacing:-.01em;min-width:0">' + esc(titre) + "</h3>" +
      '<span class="etq" style="margin-left:auto">' + ico(e[0], 13, "currentColor", 2) + "<span>" + esc(e[1]) + "</span></span></div>" + corps + "</section>";
  }

  // Récepteur débranché (toutes ses entrées « absent » ou suspendues, au moins une absente) : tenu à
  // l'écart tant que « Afficher les récepteurs débranchés » n'est pas coché (choix gardé dans ce
  // navigateur sous la clé « rtkc.unplugged » ; un choix gardé sous l'ancienne clé est repris une
  // fois, puis l'ancienne clé est effacée : le choix n'est pas perdu au changement de nom).
  function debranche(p) {
    var ins = (p && p.inputs) || [];
    return ins.some(function (i) { return i.state === "absent"; }) && ins.every(function (i) { return i.state === "absent" || i.state === "disabled"; });
  }
  var CLE_DEBRANCHES = "rtkc.unplugged";
  // Clé d'avant le changement de nom, conservée telle quelle à la publication.
  var ANCIENNE_CLE = atob("bWlsbGlwZWRlLnVucGx1Z2dlZA==");
  function montrerDebranches(v) {
    var choix;
    try {
      choix = v === undefined ? localStorage.getItem(CLE_DEBRANCHES) : (v ? "1" : "0");
      var ancienne = ANCIENNE_CLE !== CLE_DEBRANCHES ? localStorage.getItem(ANCIENNE_CLE) : null;
      var connue = ancienne === "0" || ancienne === "1";
      if (choix === null && connue) {
        choix = ancienne;
        localStorage.setItem(CLE_DEBRANCHES, choix);
      } else if (v !== undefined) {
        localStorage.setItem(CLE_DEBRANCHES, choix);
      }
      // La clé actuelle prime. Préserver toute valeur inconnue ou non recopiée.
      if (connue && (choix === "0" || choix === "1")) { localStorage.removeItem(ANCIENNE_CLE); }
    } catch (e) { /* Stockage local indisponible ou plein. */ }
    return choix === "1";
  }
  // Récepteurs montrés : les chaînes de la Station (/api/status), avec leur identité (/api/vigie) ;
  // le rang (k) est celui de la chaîne dans la Station.
  function recepteurs(d, tous) {
    var st = (d.status && Array.isArray(d.status.pipelines)) ? d.status.pipelines : [];
    var id = (d.vigie && Array.isArray(d.vigie.pipelines)) ? d.vigie.pipelines : [];
    var rs = st.map(function (p, k) {
      var i = id.filter(function (x) { return x && x.id === p.id; })[0] || {};
      return { k: k, id: p.id, p: p, nom: i.label || p.id, mp: i.mountpoint || null, rx: i.receiver || null, col: RX_COL[k % 4], tiret: RX_TIRET[k % 4],
        debranche: debranche(p) };
    });
    if (tous || montrerDebranches()) { return rs; }
    var vifs = rs.filter(function (r) { return !r.debranche; });
    return vifs.length ? vifs : rs;
  }

  // Choix du récepteur affiché (dessin subpages.py, rxpick) : liens « #rN », gardés dans l'adresse.
  function choisi(rs) {
    var m = /^#r(\d+)$/.exec(location.hash || ""), k = m ? Number(m[1]) - 1 : -1;
    var r = rs.filter(function (x) { return x.k === k; })[0] || rs[0];
    return r ? r.k : 0;
  }
  function rxpick(lg, rs, on) {
    var b = rs.map(function (r) {
      var a = r.k === on;
      return '<a href="#r' + (r.k + 1) + '" style="display:inline-flex;align-items:center;gap:8px;min-height:40px;padding:0 14px;border-radius:10px;font-size:13.5px;font-weight:500;' +
        "border:1px solid " + (a ? "var(--ink2)" : "var(--line)") + ";background:" + (a ? "var(--p2)" : "transparent") + ";color:" + (a ? "var(--ink)" : "var(--ink2)") + '"' +
        (a ? ' aria-current="true"' : "") + '><span style="font-family:' + MONO + '">' + (r.k + 1) + "</span>" + esc(r.nom) + "</a>";
    }).join("");
    return '<div role="group" aria-label="' + esc(T[lg].affiche) + '" style="display:flex;gap:8px;flex-wrap:wrap;align-items:center"><span style="font-size:13px;color:var(--mut);margin-right:4px">' +
      esc(T[lg].affiche) + "</span>" + b + "</div>";
  }

  function deux(n) { return String(n).padStart(2, "0"); }
  function hm(t) { var d = new Date(t); return deux(d.getHours()) + ":" + deux(d.getMinutes()); }
  // Repères de l'axe des 24 heures (dessin : « hier 10:30 », 16:30, 22:30, 04:30, « 10:29 ») : le
  // début arrondi aux 5 minutes suivantes, puis toutes les 6 heures, et l'heure du relevé.
  function axe24(lg, now) {
    var d0 = Math.ceil((now - 86400000) / 300000) * 300000;
    return [T[lg].hier(hm(d0)), hm(d0 + 6 * 3600000), hm(d0 + 12 * 3600000), hm(d0 + 18 * 3600000), hm(now)];
  }
  function f1(x) { return (Math.round(x * 10) / 10).toFixed(1); }
  // Courbes (dessin pages.py flux et subpages.py line_chart) : `series` [{nom, col, tiret, pts:
  // [[t, v]…]}], axe de `debut` à `fin` ; un trou de plus de `trou` ms coupe le trait. `variante`
  // « flux » (Comparaison) ou « ligne » (line_chart de Qualité).
  function courbes(o) {
    var W = 1000, H = o.H, lo = o.lo, hi = o.hi, span = o.fin - o.debut;
    var X = function (t) { return (t - o.debut) / span * W; }, Y = function (v) { return H - 10 - (v - lo) / (hi - lo) * (H - 20); };
    var svg = ['<svg role="img" aria-label="' + esc(o.aria) + '" viewBox="0 0 ' + W + " " + H + '" preserveAspectRatio="none"' + (o.variante === "ligne" ? ' class="draw"' : "") +
      ' style="width:100%;height:' + H + 'px;display:block">'];
    [0, 0.5, 1].forEach(function (f) { svg.push('<path d="M0 ' + f1(10 + f * (H - 20)) + "H" + W + '" vector-effect="non-scaling-stroke" style="stroke:var(--line)"/>'); });
    o.series.forEach(function (s) {
      var d = [], prec = null;
      s.pts.forEach(function (p, i) {
        if (p[1] === null || p[0] < o.debut || p[0] > o.fin) { prec = null; return; }
        var v = Math.max(lo, Math.min(hi, p[1]));
        var debut = prec === null || p[0] - prec > o.trou;
        var xy = f1(X(p[0])) + " " + f1(Y(v));
        d.push((debut ? "M" : "L") + xy);
        // Une fenêtre seule ne forme pas un segment. Un point rond marque son heure exacte.
        if (o.resume && debut && (!s.pts[i + 1] || s.pts[i + 1][0] - p[0] > o.trou)) {
          svg.push('<path data-isole d="M' + xy + 'h0" stroke-linecap="round" stroke-width="5" vector-effect="non-scaling-stroke" style="stroke:' + s.col + '"/>');
        }
        prec = p[0];
      });
      if (!o.resume && d.length === 1) { d.push("L" + f1(X(prec) + 1) + d[0].slice(d[0].indexOf(" "))); }
      svg.push('<path d="' + d.join(" ") + '" fill="none" stroke-width="2.2" stroke-dasharray="' + s.tiret + '" vector-effect="non-scaling-stroke" style="stroke:' + s.col + '"/>');
    });
    svg.push("</svg>");
    var leg = o.series.map(function (s) {
      return '<span style="display:inline-flex;align-items:center;gap:8px;font-size:13px;color:var(--ink2)"><svg aria-hidden="true" width="28" height="8"><path d="M0 4H28" stroke-width="2.5" stroke-dasharray="' +
        s.tiret + '" style="stroke:' + s.col + '"/></svg>' + esc(s.nom) + "</span>";
    });
    var ligne = o.variante === "ligne";
    var legende = o.resume ? "" : '<div style="display:flex;gap:6px 20px;flex-wrap:wrap;margin-bottom:12px">' + leg.join("") + "</div>";
    return legende + (ligne ? "" : "\n") +
      '<div style="display:flex;gap:8px"><div style="display:flex;flex-direction:column;justify-content:space-between;font-family:' + MONO + ";font-size:11px;color:var(--mut);padding:4px 0" +
      (ligne ? ";min-width:22px;text-align:right" : "") + '">' + o.ylab.map(function (y) { return "<span>" + esc(y) + "</span>"; }).join("") +
      '</div><div style="flex:1;min-width:0">' + svg.join("") + "</div></div>" + (ligne ? "" : "\n") +
      '<div style="display:flex;justify-content:space-between;font-family:' + MONO + ";font-size:11px;color:var(--mut);padding:6px 0 0 " + (ligne ? 30 : 26) + 'px">' +
      o.xlab.map(function (x) { return "<span>" + esc(x) + "</span>"; }).join("") + "</div>" +
      (o.resume ? o.resume(leg) : "");
  }
  // Bornes de l'axe vertical : entiers autour des valeurs, au moins `min` d'écart, milieu entier.
  function bornes(vals, min) {
    var v = vals.filter(function (x) { return x !== null; });
    if (!v.length) { return null; }
    var lo = Math.floor(Math.min.apply(null, v)) - 1, hi = Math.ceil(Math.max.apply(null, v)) + 1;
    if (hi - lo < (min || 2)) { hi = lo + (min || 2); }
    if ((hi - lo) % 2) { hi++; }
    return { lo: lo, hi: hi, mid: (lo + hi) / 2 };
  }

  // Signal moyen d'une chaîne en ce moment : meilleur C/N0 de chaque satellite, moyenne (même règle
  // que les dernières 24 heures).
  function signalMoyen(p) {
    var s = 0, n = 0;
    (p.sky || []).forEach(function (x) {
      var v = Object.keys(x.cnr || {}).map(function (k) { return x.cnr[k]; }).filter(function (c) { return nb(c) !== null; });
      if (v.length) { s += Math.max.apply(null, v); n++; }
    });
    return n ? s / n : null;
  }
  // Au moins une mesure du récepteur : une trame reçue sur une entrée, un satellite vu ou compté.
  function mesure(p) {
    var o = (p && p.obs && p.obs.satellites) || {};
    return ((p && p.inputs) || []).some(function (i) { return (nb(i.frames) || 0) > 0; }) || ((p && p.sky) || []).length > 0 ||
      Object.keys(o).some(function (k) { return (nb(o[k]) || 0) > 0; });
  }
  function utilises(p) { return (p.sky || []).filter(function (x) { return Object.keys(x.cnr || {}).length > 0; }).length; }
  function rovers(p) { return (p.outputs || []).filter(function (x) { return x.kind !== "file" && x.kind !== "rinex"; }).reduce(function (s, x) { return s + (nb(x.clients) || 0); }, 0); }
  function diffusions(p) { return (p.outputs || []).filter(function (x) { return x.kind !== "file" && x.kind !== "rinex" && x.state !== "disabled"; }); }
  // Débit envoyé (sorties de diffusion), d'un relevé à l'autre de la page : écart des octets entre
  // deux relevés de la Station (heure du relevé : /api/status now_ms) ; un nouvel affichage du même
  // relevé (langue, thème) ne change rien.
  var debits = {};
  function noterDebit(rs, d) {
    var now = d && d.status && nb(d.status.now_ms) !== null ? d.status.now_ms : Date.now();
    rs.forEach(function (r) {
      var b = diffusions(r.p).reduce(function (s, x) { return s + (nb(x.bytes_sent) || 0); }, 0), v = debits[r.id];
      if (v && now === v.t) { return; }
      var bps = v && now > v.t && b >= v.b ? (b - v.b) * 1000 / (now - v.t) : null;
      debits[r.id] = { t: now, b: b, bps: bps };
    });
  }
  function debit(id) { return debits[id] ? debits[id].bps : null; }
  // L'historique fournit les cadences au centième de message par seconde.
  // Un message observé mais absent du dernier relevé n'est pas à « 0 Hz » : les éphémérides arrivent
  // à intervalles longs. On dit cet intervalle, d'après la moyenne de l'historique, sinon « rare ».
  function cadenceRtcm(lg, v, moyenne) {
    if (nb(v) === null || v < 0) { return "—"; }
    if (v === 0) {
      var s = moyenne > 0 ? Math.round(1 / moyenne) : 0;
      return s >= 2 && s <= 600 ? T[lg].toutes(s) : T[lg].rare;
    }
    var texte = Vigie.nombre(Math.round(v * 100) / 100, lg) + " " + T[lg].hz;
    if (v > 0 && v < 1) {
      // Un ordre de grandeur pour les cadences lentes, même si les messages arrivent par salves.
      texte += " (≈ " + Vigie.nombre(Math.round(v * 600) / 10, lg) + " msg/min)";
    }
    return texte;
  }
  // Dernier débit de chaque type de message (/api/flux/history, messages par seconde).
  function derniers(h) {
    var o = {};
    Object.keys((h && h.types) || {}).forEach(function (ty) {
      var v = h.types[ty];
      for (var i = v.length - 1; i >= 0; i--) { if (nb(v[i]) !== null) { o[ty] = v[i]; return; } }
    });
    return o;
  }
  function moyennes(h) {
    var o = {};
    Object.keys((h && h.types) || {}).forEach(function (ty) {
      var v = h.types[ty].filter(function (x) { return nb(x) !== null; });
      if (v.length) { o[ty] = v.reduce(function (a, b) { return a + b; }, 0) / v.length; }
    });
    return o;
  }
  // Débit envoyé : d'un relevé à l'autre de la page ; au premier affichage, le dernier point gardé par
  // la Station, sinon « mesure en cours » (et non « — », qui se lit comme une absence).
  function debitTexte(lg, id, pts) {
    var b = debit(id);
    for (var k = (pts || []).length - 1; b === null && k >= 0; k--) { if (pts[k].chain === id && nb(pts[k].out_bps) !== null) { b = pts[k].out_bps; } }
    return b === null ? T[lg].enMesure : Vigie.nombre(b * 8 / 1000, lg, 1) + " " + T[lg].kbs;
  }
  // « Clients locaux » : ceux des casters et serveurs de la Station ; inconnu sans serveur local.
  function clientsLocaux(p) {
    var l = diffusions(p).filter(function (x) { return x.kind === "ntrip_caster" || x.kind === "tcp_server"; });
    return !l.length || l.some(function (x) { return nb(x.clients) === null; }) ? null : l.reduce(function (s, x) { return s + x.clients; }, 0);
  }
  function parId(liste) { var o = {}; (liste || []).forEach(function (c) { if (c && c.id) { o[c.id] = c; } }); return o; }

  function aideMessages(lg) {
    var t = T[lg];
    return '<p class="note-rtcm">' + esc(t.messagesAide) + '</p><a class="lien-rtcm" href="etat-liaisons.html">' + esc(t.messagesLien) + "</a>";
  }

  // Noms des messages RTCM (Contenu) ; types MSM d'après leur famille.
  var MSG = {
    fr: { 1005: "Position de la base", 1006: "Position de la base", 1007: "Antenne", 1008: "Antenne et numéro de série", 1033: "Antenne et récepteur",
      1013: "Paramètres du système", 1019: "Éphémérides GPS", 1020: "Éphémérides GLONASS", 1041: "Éphémérides NavIC", 1042: "Éphémérides BeiDou",
      1044: "Éphémérides QZSS", 1045: "Éphémérides Galileo F/NAV", 1046: "Éphémérides Galileo I/NAV", 1230: "Biais GLONASS", 4072: "Propriétaire u-blox",
      4094: "Propriétaire Trimble", 4076: "SSR de l'IGS", anc: "Observations (ancien format)" },
    en: { 1005: "Base position", 1006: "Base position", 1007: "Antenna", 1008: "Antenna and serial number", 1033: "Antenna and receiver",
      1013: "System parameters", 1019: "GPS ephemeris", 1020: "GLONASS ephemeris", 1041: "NavIC ephemeris", 1042: "BeiDou ephemeris",
      1044: "QZSS ephemeris", 1045: "Galileo F/NAV ephemeris", 1046: "Galileo I/NAV ephemeris", 1230: "GLONASS biases", 4072: "u-blox proprietary",
      4094: "Trimble proprietary", 4076: "IGS SSR", anc: "Observations (legacy format)" }
  };
  function nomMessage(lg, t) {
    t = Number(t);
    var m = MSG[lg][t];
    if (m) { return m; }
    var fam = { 107: "GPS", 108: "GLONASS", 109: "Galileo", 110: "SBAS", 111: "QZSS", 112: "BeiDou", 113: "NavIC" }[Math.floor(t / 10)];
    if (fam && t % 10 >= 1 && t % 10 <= 7) { return fam + " (MSM" + (t % 10) + ")"; }
    return t >= 1001 && t <= 1012 ? MSG[lg].anc : "";
  }

  return { MONO: MONO, DISP: DISP, RX_COL: RX_COL, RX_TIRET: RX_TIRET, SYS_COL: SYS_COL, SYS_TIRET: SYS_TIRET, NOM_SYS: NOM_SYS, ORDRE_SYS: ORDRE_SYS,
    ACTIVES: ACTIVES, T: T, nb: nb, ico: ico, panelHead: panelHead, card: card, pageHead: pageHead, kv: kv, tbl: tbl, vide: vide, videHisto: videHisto, bloc: bloc,
    recepteurs: recepteurs, montrerDebranches: montrerDebranches, choisi: choisi, rxpick: rxpick, hm: hm, axe24: axe24, courbes: courbes, bornes: bornes,
    signalMoyen: signalMoyen, mesure: mesure, utilises: utilises, rovers: rovers, diffusions: diffusions, noterDebit: noterDebit, debit: debit, derniers: derniers,
    cadenceRtcm: cadenceRtcm, moyennes: moyennes, debitTexte: debitTexte, clientsLocaux: clientsLocaux, parId: parId, nomMessage: nomMessage, aideMessages: aideMessages, f1: f1, etat: etat, BANDES: BANDES };
})();

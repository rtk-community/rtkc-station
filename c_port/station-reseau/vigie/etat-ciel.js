// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « État », sous-onglet « Ciel et signal ». Design : dessin
// etat-ciel.html (generateur/subpages.py, etat_ciel). Données réelles (D6) : /api/status (`sky` de
// chaque chaîne : satellites, azimut, hauteur, C/N0 ; `obs`, `inputs`, `outputs`, `types` pour la
// partie ajoutée), /api/flux/skymap (signal moyen par direction sur 24 heures). Azimut et hauteur ne
// sont connus qu'avec la position de la base et les éphémérides : sans elles, « inconnu » (D7). Partie
// ajoutée (fonctions de l'ancien écran sans place dans le dessin, crates/station-core/src/ui
// station.html : « Ce que votre base a partagé », messages RTCM envoyés) : après <!-- vigie:ajouts -->.
/* global VigieVue, Vigie, VigieEtat */
(function () {
  "use strict";
  var E = VigieEtat, esc = E.esc, MONO = E.MONO, SEUIL = E.SEUIL_CN0;
  function selection() {
    var m = /^#r([1-4])$/.exec(location.hash);
    return m ? Number(m[1]) - 1 : 0;
  }
  var choix = selection(), rendre;
  window.addEventListener("hashchange", function () {
    choix = selection();
    if (rendre) { rendre(); }
  });

  var T = {
    fr: {
      titre: "Ciel et signal", intro: "Ce que voit l'antenne en ce moment : chaque satellite, sa direction, sa hauteur et la force de son signal.",
      ciel: "Carte du ciel", cielAria: "Carte du ciel : position des satellites au-dessus de l'antenne",
      utilisesVus: function (u, v) { return u + " avec signal reçu · " + v + " vus"; },
      signal: "Force du signal", seuil: "seuil " + SEUIL + " dB-Hz", utilises: function (n) { return n + " avec signal reçu"; },
      moy: function (v) { return "moy. " + v + " dB-Hz"; }, aucunSignal: "Aucun signal reçu de ce récepteur pour le moment.",
      tous: "Tous les satellites", vusTries: function (n) { return n + " vus, triés par signal"; },
      cols: ["Satellite", "Constellation", "Azimut", "Hauteur", "Signal", "État"],
      utilise: "Signal reçu", faible: "Signal faible", pasUtilise: "Sans signal reçu", inconnu: "inconnu",
      premiers: function (k, n) { return k + " premiers sur " + n + " ; les autres sont plus bas, dans « Autres satellites »."; },
      autres: "Autres satellites", autresMeta: function (n) { return n + " de plus, triés par signal"; },
      tousListes: function (n) { return n ? "Les " + n + " satellites vus, du plus fort au plus faible." : "Aucun satellite vu pour le moment."; },
      O: "O", notes: "Notes sur la carte du ciel",
      cielSansPos: function (n) { return "Position de " + n + " satellite" + (n > 1 ? "s" : "") + " inconnue : il faut les éphémérides et la position de la base. Ils sont dans la liste, pas sur la carte."; },
      cielNote: "Centre : zénith. Cercles : 60° et 30° de hauteur. Pointillé : masque à 10°. Contour vide : satellite vu, sans signal reçu. Bord orange : signal sous " + SEUIL + " dB-Hz.",
      zone: function (a, b, e) { return "Zone hachurée : signal plus faible que dans les autres directions à la même hauteur, entre " + a + "° et " + b + "°, sous " + e + "° de hauteur."; },
      directions: "Directions où le signal est faible", d24: "24 heures, cases de 10°",
      dirIntro: "Signal plus faible que dans les autres directions à la même hauteur :",
      dirAucune: "Cette comparaison ne signale aucune direction.",
      dirPeu: "Pas assez de mesures pour comparer les directions entre elles.",
      dirComparees: function (n, m) { return n + " directions comparées sur " + m + (n < m ? " ; pas assez de mesures pour les autres." : "."); },
      dirAutres: function (n) { return n > 1 ? "Et " + n + " autres directions." : "Et une autre direction."; },
      dirLimite: "Les directions où aucun signal n'a été reçu ne sont pas comptées. Un signal faible dans plus des trois quarts des directions ne se voit pas ici : regardez la force du signal de chaque satellite.",
      dirVide: "Pas encore de relevé : il faut des satellites dont la position est connue.",
      dirOff: "Historiques désactivés dans les réglages : rien n'est gardé.",
      dirLigne: function (az, el, cn, ref, n) { return "Azimut " + az + "° à " + (az + 10) + "°, hauteur " + el + "° à " + (el + 10) + "° : " + cn + " dB-Hz en moyenne, contre " + ref + " dans les directions les mieux reçues à cette hauteur (" + n + " mesures)."; },
      partage: "Ce que votre base a partagé", partageMeta: "depuis le démarrage",
      suivis: "Satellites suivis", corrections: "Corrections envoyées", sessions: "Sessions avec le caster",
      trames: "Trames reçues du récepteur", format: "Format du récepteur", sbf: "SBF brut, converti en RTCM 3", ubx: "UBX brut, converti en RTCM 3",
      antenne: "Antenne (selon le récepteur)", tempRx: "Température du récepteur", charge: "Charge du récepteur", surcharge: " (surchargé)",
      brouillage: "Brouillage (selon le récepteur)", critique: "critique", avert: "avertissement",
      corrompues: "Trames corrompues", ident: "Identifiant de station",
      ANT: { ok: "alimentée, courant normal", short: "court-circuit ou surintensité", open: "circuit ouvert (câble coupé ?)", no_current: "aucun courant tiré (port sans alimentation d'un séparateur, ou câble coupé)", unknown: "non surveillée par le récepteur" },
      rtcm: "Messages RTCM envoyés", rtcmCols: ["Type", "Nombre", "Dernier"], ilYa: function (s) { return "il y a " + s + " s"; },
      aucunRtcm: "Aucun message reçu du récepteur pour le moment.", aucuneObs: "Pas encore d'observation reçue."
    },
    en: {
      titre: "Sky and signal", intro: "What the antenna sees right now: each satellite, its direction, its elevation and its signal strength.",
      ciel: "Sky plot", cielAria: "Sky plot: position of the satellites above the antenna",
      utilisesVus: function (u, v) { return u + " with signal received · " + v + " seen"; },
      signal: "Signal strength", seuil: "threshold " + SEUIL + " dB-Hz", utilises: function (n) { return n + " with signal received"; },
      moy: function (v) { return "avg. " + v + " dB-Hz"; }, aucunSignal: "No signal received from this receiver yet.",
      tous: "All satellites", vusTries: function (n) { return n + " seen, sorted by signal"; },
      cols: ["Satellite", "Constellation", "Azimuth", "Elevation", "Signal", "Status"],
      utilise: "Signal received", faible: "Weak signal", pasUtilise: "No signal received", inconnu: "unknown",
      premiers: function (k, n) { return "First " + k + " of " + n + "; the others are further down, in “Other satellites”."; },
      autres: "Other satellites", autresMeta: function (n) { return n + " more, sorted by signal"; },
      tousListes: function (n) { return n ? "The " + n + " satellites seen, strongest first." : "No satellite seen yet."; },
      O: "W", notes: "Notes on the sky plot",
      cielSansPos: function (n) { return "Position of " + n + " satellite" + (n > 1 ? "s" : "") + " unknown: ephemerides and the base position are needed. They are in the list, not on the plot."; },
      cielNote: "Centre: zenith. Circles: 60° and 30° elevation. Dotted: 10° mask. Hollow outline: satellite seen, no signal received. Orange edge: signal below " + SEUIL + " dB-Hz.",
      zone: function (a, b, e) { return "Hatched area: signal weaker than in the other directions at the same elevation, between " + a + "° and " + b + "°, below " + e + "° elevation."; },
      directions: "Directions with a weak signal", d24: "24 hours, 10° cells",
      dirIntro: "Signal weaker than in the other directions at the same elevation:",
      dirAucune: "This comparison reports no direction.",
      dirPeu: "Not enough readings to compare the directions with each other.",
      dirComparees: function (n, m) { return n + " of " + m + " directions compared" + (n < m ? "; not enough readings for the others." : "."); },
      dirAutres: function (n) { return n > 1 ? "And " + n + " other directions." : "And one other direction."; },
      dirLimite: "Directions where no signal was received are not counted. A signal that is weak in more than three quarters of the directions does not show here: check the signal strength of each satellite.",
      dirVide: "No readings yet: satellites with a known position are needed.",
      dirOff: "History turned off in the settings: nothing is kept.",
      dirLigne: function (az, el, cn, ref, n) { return "Azimuth " + az + "° to " + (az + 10) + "°, elevation " + el + "° to " + (el + 10) + "°: " + cn + " dB-Hz on average, against " + ref + " in the best received directions at this elevation (" + n + " readings)."; },
      partage: "What your base shared", partageMeta: "since start-up",
      suivis: "Satellites tracked", corrections: "Corrections sent", sessions: "Sessions with the caster",
      trames: "Frames received from the receiver", format: "Receiver format", sbf: "raw SBF, converted to RTCM 3", ubx: "raw UBX, converted to RTCM 3",
      antenne: "Antenna (per the receiver)", tempRx: "Receiver temperature", charge: "Receiver load", surcharge: " (overloaded)",
      brouillage: "Jamming (per the receiver)", critique: "critical", avert: "warning",
      corrompues: "Corrupted frames", ident: "Station identifier",
      ANT: { ok: "powered, normal current", short: "short circuit or overcurrent", open: "open circuit (cut cable?)", no_current: "no current drawn (port without splitter power, or cut cable)", unknown: "not monitored by the receiver" },
      rtcm: "RTCM messages sent", rtcmCols: ["Type", "Count", "Last"], ilYa: function (s) { return s + " s ago"; },
      aucunRtcm: "No message received from the receiver yet.", aucuneObs: "No observation received yet."
    }
  };

  // Un signal bas sur l'horizon est normalement plus faible : un satellite n'est « plus faible » que face
  // aux autres satellites à la même hauteur (10° près, 4 au moins), sous leur médiane d'au moins 8 dB-Hz.
  var ECART_CN0 = 8;
  function mediane(v) {
    v = v.slice().sort(function (x, y) { return x - y; });
    var m = Math.floor(v.length / 2);
    return v.length % 2 ? v[m] : (v[m - 1] + v[m]) / 2;
  }
  function plusFaible(d, ss) {
    var autres = ss.filter(function (x) { return x !== d && x.used && x.az !== null && x.el !== null && x.el >= 0 && Math.abs(x.el - d.el) <= 10; });
    return autres.length >= 4 && mediane(autres.map(function (x) { return x.cn; })) - d.cn >= ECART_CN0;
  }
  // Directions des dernières 24 heures : chaque case de 10° est comparée aux autres cases de la même tranche de
  // hauteur, à la valeur que seul le cinquième le plus fort dépasse : la médiane deviendrait celle du côté
  // faible dès qu'un bâtiment ou une colline couvre la moitié de l'horizon. Il faut 30 mesures par case (5 minutes de satellite) et 8 autres cases (un
  // quart de l'horizon) ; sinon la case n'est pas comparée. 8 dB-Hz : au-dessus des écarts normaux entre
  // satellites (un satellite géostationnaire, qui reste dans sa case, est plus faible d'environ 5 dB-Hz).
  var MESURES_MIN = 30, CASES_MIN = 8, RANG_REF = 0.8;
  // Le percentile exclut la case courante : sauter une occurrence dans la tranche triée.
  function referenceSans(v, cn0) {
    var rang = v.indexOf(cn0), autres = v.length - 1;
    var k = (autres - 1) * RANG_REF, i = Math.floor(k);
    var bas = v[i < rang ? i : i + 1];
    if (i + 1 === autres) { return bas; }
    var haut = v[i + 1 < rang ? i + 1 : i + 2];
    return bas + (k - i) * (haut - bas);
  }
  function comparerDirections(cells) {
    var c = cells.filter(function (x) { return x && E.nb(x.cn0) !== null && E.nb(x.az) !== null && E.nb(x.el) !== null && E.nb(x.n) !== null; });
    var sures = c.filter(function (x) { return x.n >= MESURES_MIN; }), faibles = [], comparees = 0;
    var tranches = new Map();
    sures.forEach(function (x) {
      if (!tranches.has(x.el)) { tranches.set(x.el, []); }
      tranches.get(x.el).push(x.cn0);
    });
    tranches.forEach(function (v) {
      if (v.length > CASES_MIN) { v.sort(function (x, y) { return x - y; }); }
    });
    sures.forEach(function (x) {
      var v = tranches.get(x.el);
      if (v.length <= CASES_MIN) { return; }
      var m = referenceSans(v, x.cn0);
      comparees++;
      if (m - x.cn0 >= ECART_CN0) { faibles.push({ az: x.az, el: x.el, cn0: x.cn0, n: x.n, ref: m }); }
    });
    faibles.sort(function (x, y) { return (y.ref - y.cn0) - (x.ref - x.cn0) || x.el - y.el || x.az - y.az; });
    return { faibles: faibles, comparees: comparees, total: c.length };
  }
  function zoneFaible(ss) {
    var f = ss.filter(function (d) { return d.used && d.cn < SEUIL && d.az !== null && d.el !== null && d.el >= 0 && plusFaible(d, ss); });
    if (f.length < 3) { return null; }
    var az = f.map(function (d) { return ((d.az % 360) + 360) % 360; }).sort(function (x, y) { return x - y; });
    var trou = 0, k0 = 0;
    for (var k = 0; k < az.length; k++) {
      var g = (k + 1 < az.length ? az[k + 1] : az[0] + 360) - az[k];
      if (g > trou) { trou = g; k0 = k; }
    }
    if (360 - trou > 180) { return null; }
    var debut = Math.floor(az[(k0 + 1) % az.length] / 5) * 5, fin = Math.ceil(az[k0] / 5) * 5;
    var el = Math.min(90, Math.ceil(Math.max.apply(null, f.map(function (d) { return d.el; })) / 10) * 10);
    return { debut: debut % 360, fin: fin % 360, el: el };
  }

  function carteCiel(lg, ss, zone) {
    var t = T[lg], f1 = E.f1;
    var o = ['<svg role="img" aria-label="' + esc(t.cielAria) + '" viewBox="-124 -124 248 248" style="width:100%;max-width:440px;display:block;margin:0 auto">'];
    o.push('<circle r="100" fill="var(--p2)" stroke="var(--line)"/>');
    o.push('<defs><linearGradient id="sw" x1="0" y1="0" x2="1" y2="0"><stop offset="0" style="stop-color:var(--ink)" stop-opacity="0"/><stop offset="1" style="stop-color:var(--ink)" stop-opacity=".09"/></linearGradient></defs>');
    o.push('<g class="sweep"><circle r="100" fill="none"/><path d="M0 0L0 -100A100 100 0 0 1 50 -86.600z" fill="url(#sw)"/><path d="M0 0V-100" style="stroke:var(--ink)" stroke-opacity=".22"/></g>');
    if (zone) {
      var pt = function (az, r) { var g = az * Math.PI / 180; return f1(r * Math.sin(g)) + " " + f1(-r * Math.cos(g)); };
      var ri = Math.round((90 - zone.el) / 90 * 100), grand = (zone.fin - zone.debut + 360) % 360 > 180 ? 1 : 0;
      o.push('<path d="M' + pt(zone.debut, 100) + "A100 100 0 " + grand + " 1 " + pt(zone.fin, 100) + "L" + pt(zone.fin, ri) + "A" + ri + " " + ri + " 0 " + grand + " 0 " + pt(zone.debut, ri) +
        'z" fill="var(--warn)" fill-opacity=".14" stroke="var(--warn)" stroke-dasharray="3 3"/>');
    }
    [66.7, 33.3].forEach(function (r) { o.push('<circle r="' + r + '" fill="none" stroke="var(--line)"/>'); });
    o.push('<circle r="88.900" fill="none" stroke="var(--mut)" stroke-opacity=".55" stroke-dasharray="2 4"/>');
    o.push('<path d="M-100 0H100M0-100V100" stroke="var(--line)"/>');
    [["N", 0, -108], ["E", 112, 3.5], ["S", 0, 116], [t.O, -112, 3.5]].forEach(function (c) {
      o.push('<text x="' + c[1] + '" y="' + c[2] + '" text-anchor="middle" font-family="' + MONO + '" font-size="9" font-weight="600" fill="var(--ink2)">' + c[0] + "</text>");
    });
    ss.forEach(function (d) {
      if (d.az === null || d.el === null || d.el < 0) { return; }
      var r = (90 - d.el) / 90 * 100, ang = d.az * Math.PI / 180, x = r * Math.sin(ang), y = -r * Math.cos(ang), col = E.couleur(d.sys), fm = E.forme(d.sys);
      if (!d.used) { o.push(E.shape(fm, x, y, 4, "var(--p2)", col, 1.2)); }
      else if (d.cn < SEUIL) { o.push(E.shape(fm, x, y, 4.6, col, "var(--warn)", 1.8)); }
      else { o.push(E.shape(fm, x, y, 4.6, col)); }
      var droite = x > 70;
      o.push('<text x="' + f1(x + (droite ? -7.5 : 7.5)) + '" y="' + f1(y + 2.6) + '" text-anchor="' + (droite ? "end" : "start") + '" font-family="' + MONO + '" font-size="7" fill="' +
        (d.used ? "var(--ink)" : "var(--mut)") + '">' + esc(E.nomSat(d)) + "</text>");
    });
    o.push("</svg>");
    var presents = E.ORDRE_SYS.filter(function (s) { return ["G", "E", "R", "C"].indexOf(s) >= 0 || ss.some(function (d) { return d.sys === s; }); });
    var legende = presents.map(function (s) {
      return '<span style="display:inline-flex;align-items:center;gap:6px;font-size:13px;color:var(--ink2)">' + E.legendShape(s) + E.NOM_SYS[s] + "</span>";
    }).join("");
    var u = ss.filter(function (s) { return s.used; }).length;
    return E.card("antenna", t.ciel, t.utilisesVus(u, ss.length), o.join("") +
      '<div style="display:flex;gap:8px 18px;flex-wrap:wrap;justify-content:center;margin-top:14px">' + legende + "</div>", "c5");
  }

  function barres(lg, ss) {
    var t = T[lg], o = [];
    E.ORDRE_SYS.filter(function (s) { return ss.some(function (d) { return d.sys === s; }); }).forEach(function (s) {
      var grp = ss.filter(function (d) { return d.sys === s; }).sort(function (x, y) { return x.prn < y.prn ? -1 : x.prn > y.prn ? 1 : 0; });
      var used = grp.filter(function (d) { return d.used; });
      var moy = used.length ? Math.round(used.reduce(function (z, d) { return z + d.cn; }, 0) / used.length) : null;
      var cols = grp.map(function (d) {
        var h = d.cn === null ? 6 : Math.max(6, Math.min(100, Math.round((d.cn - 20) / 35 * 100)));
        var fill = !d.used ? "background:transparent;border:1px dashed var(--mut);box-sizing:border-box"
          : d.cn < SEUIL ? 'background:var(--warn)" class="hw' : "background:" + E.couleur(s);
        return '<div style="flex:1 1 0;max-width:26px;display:flex;flex-direction:column;align-items:center;gap:5px" title="' + esc(E.nomSat(d)) + " : " + (d.cn === null ? "—" : Math.round(d.cn)) + ' dB-Hz">' +
          '<div style="height:54px;width:100%;display:flex;align-items:flex-end"><div style="width:100%;height:' + h + "%;border-radius:3px 3px 1px 1px;" + fill + '"></div></div>' +
          '<span style="font-family:' + MONO + ";font-size:10.500px;color:" + (d.used ? "var(--ink2)" : "var(--mut)") + '">' + esc(d.prn) + "</span></div>";
      }).join("");
      o.push('<div style="display:flex;flex-direction:column;gap:8px">' +
        '<div style="display:flex;align-items:center;gap:8px;font-size:13px">' + E.legendShape(s) + '<span style="font-weight:600">' + E.NOM_SYS[s] + "</span>" +
        '<span style="color:var(--mut)">' + esc(t.utilises(used.length)) + '</span><span style="margin-left:auto;font-family:' + MONO + ';font-size:12.500px;color:var(--ink2)">' + esc(t.moy(moy === null ? "—" : moy)) + "</span></div>" +
        '<div style="position:relative;display:flex;gap:4px"><div aria-hidden="true" style="position:absolute;left:0;right:0;top:31px;border-top:1px dashed var(--mut);opacity:.6"></div>' + cols + "</div></div>");
    });
    if (!o.length) { o.push('<p style="margin:0;font-size:13.500px;line-height:1.5;color:var(--ink2)">' + esc(t.aucunSignal) + "</p>"); }
    return E.card("flux", t.signal, t.seuil, '<div style="display:flex;flex-direction:column;gap:18px">' + o.join("") + "</div>", "c7");
  }

  // Lignes du tableau, du plus fort au plus faible ; les 14 premières dans le tableau du dessin, les
  // autres dans la partie ajoutée (« Autres satellites »).
  var PREMIERS = 14;
  // À signal égal : ordre des constellations (GPS, Galileo, GLONASS, BeiDou…), puis numéro.
  function rang(d) { var k = E.ORDRE_SYS.indexOf(d.sys); return k < 0 ? E.ORDRE_SYS.length : k; }
  function lignesSats(lg, ss) {
    var t = T[lg];
    return ss.slice().sort(function (x, y) { return (y.cn === null ? -1 : y.cn) - (x.cn === null ? -1 : x.cn) || rang(x) - rang(y) || (x.nom < y.nom ? -1 : 1); }).map(function (d) {
      var st = d.used && d.cn >= SEUIL ? E.chipc("ok", t.utilise) : d.used ? E.chipc("warn", t.faible) : E.chipc("mut", t.pasUtilise);
      var deg = function (v) { return v === null ? t.inconnu : Math.round(v) + "°"; };
      return '<tr><td class="m">' + esc(E.nomSat(d)) + '</td><td><span style="display:inline-flex;align-items:center;gap:6px">' + E.legendShape(d.sys) + esc(E.NOM_SYS[d.sys] || d.sys) + "</span></td>" +
        '<td class="m">' + esc(deg(d.az)) + '</td><td class="m">' + esc(deg(d.el)) + '</td><td class="m">' + (d.cn === null ? "—" : Math.round(d.cn) + " dB-Hz") + "</td><td>" + st + "</td></tr>";
    });
  }
  function tableau(lg, rows) {
    var t = T[lg];
    return E.card("chip", t.tous, t.vusTries(rows.length), E.tbl(t.cols, rows.slice(0, PREMIERS), 600) +
      '<p style="margin:12px 0 0;font-size:13px;color:var(--mut)">' + esc(rows.length > PREMIERS ? t.premiers(PREMIERS, rows.length) : t.tousListes(rows.length)) + "</p>", "c12");
  }

  // ---- partie ajoutée
  function octets(n, lg) {
    var u = ["o", "ko", "Mo", "Go"], k = 0;
    if (lg === "en") { u = ["B", "kB", "MB", "GB"]; }
    while (n >= 1000 && k < u.length - 1) { n /= 1000; k++; }
    return Vigie.nombre(n, lg, k ? 1 : 0) + " " + u[k];
  }
  function ajouts(lg, p, ss, zone, sky, st, rows) {
    var t = T[lg], o = [];
    var sansPos = ss.filter(function (d) { return d.az === null || d.el === null || d.el < 0; }).length;
    var notes = [t.cielNote];
    if (sansPos) { notes.unshift(t.cielSansPos(sansPos)); }
    if (zone) { notes.push(t.zone(zone.debut, zone.fin, zone.el)); }
    o.push(E.card("antenna", t.notes, "", notes.map(function (n) { return '<p style="margin:0 0 8px;font-size:13px;line-height:1.5;color:var(--ink2)">' + esc(n) + "</p>"; }).join(""), "c6"));
    // directions faibles (24 h)
    var corps;
    var ch = sky && Array.isArray(sky.chains) ? sky.chains.filter(function (c) { return c.id === p.id; })[0] : null;
    if (sky && sky.enabled === false) { corps = t.dirOff; }
    else if (!ch || !Array.isArray(ch.cells) || !ch.cells.length) { corps = t.dirVide; }
    else {
      var r = comparerDirections(ch.cells), f = r.faibles;
      if (!r.comparees) { corps = t.dirPeu; }
      else {
        corps = f.length ? [t.dirIntro].concat(f.slice(0, 8).map(function (c) { return t.dirLigne(c.az, c.el, Math.round(c.cn0), Math.round(c.ref), c.n); })) : [t.dirAucune];
        if (f.length > 8) { corps.push(t.dirAutres(f.length - 8)); }
        corps.push(t.dirComparees(r.comparees, r.total), t.dirLimite);
      }
    }
    o.push(E.card("flux", t.directions, t.d24, (Array.isArray(corps) ? corps : [corps]).map(function (n) {
      return '<p style="margin:0 0 8px;font-size:13px;line-height:1.5;color:var(--ink2)">' + esc(n) + "</p>";
    }).join(""), "c6"));
    // « Ce que votre base a partagé » (ancien écran)
    var obs = p.obs || {}, sat = obs.satellites || {}, bands = obs.bands || {}, inp = E.entreeActive(p) || {};
    var lignes = [];
    var cles = Object.keys(sat);
    lignes.push([t.suivis, cles.length ? cles.map(function (k) { return (E.NOM_SYS[k] || k) + " " + sat[k] + ((bands[k] || []).length ? " (" + bands[k].join(" · ") + ")" : ""); }).join(", ") : t.aucuneObs]);
    var outs = Array.isArray(p.outputs) ? p.outputs : [];
    lignes.push([t.corrections, octets(outs.reduce(function (s, x) { return s + (E.nb(x.bytes_sent) || 0); }, 0), lg)]);
    lignes.push([t.sessions, String(outs.filter(function (x) { return x.kind === "ntrip"; }).reduce(function (s, x) { return s + (E.nb(x.sessions) || 0); }, 0))]);
    lignes.push([t.trames, Vigie.nombre(E.nb(inp.frames) || 0, lg)]);
    if (inp.sbf || inp.ubx) { lignes.push([t.format, inp.sbf ? t.sbf : t.ubx]); }
    var h = inp.rx_health, now = E.nb(st.now_ms) || Date.now();
    if (h && inp.rx_health_ms && now - inp.rx_health_ms <= 120000) {
      lignes.push([t.antenne, t.ANT[h.antenna] || String(h.antenna)]);
      if (E.nb(h.temperature_c) !== null) { lignes.push([t.tempRx, Math.round(h.temperature_c) + " °C"]); }
      if (E.nb(h.cpu_load_pct) !== null) { lignes.push([t.charge, h.cpu_load_pct + " %" + (h.cpu_overload ? t.surcharge : "")]); }
      if (h.jamming >= 2) { lignes.push([t.brouillage, h.jamming === 3 ? t.critique : t.avert]); }
    }
    lignes.push([t.corrompues, String(E.nb(inp.crc_errors) || 0)]);
    lignes.push([t.ident, obs.station_id === null || obs.station_id === undefined ? "—" : String(obs.station_id)]);
    o.push(E.card("chip", t.partage, t.partageMeta, lignes.map(function (l) { return E.kv(l[0], l[1]); }).join(""), "c6"));
    var types = p.types && typeof p.types === "object" ? Object.keys(p.types).sort() : [];
    var rtcm = types.length ? E.tbl(t.rtcmCols, types.map(function (k) {
      var v = p.types[k] || {};
      return '<tr><td class="m">' + esc(k) + '</td><td class="m">' + esc(Vigie.nombre(E.nb(v.count) || 0, lg)) + '</td><td class="m">' +
        esc(E.nb(v.last_ms) === null ? "—" : t.ilYa(Math.max(0, Math.round((now - v.last_ms) / 1000)))) + "</td></tr>";
    }), 320) : '<p style="margin:0;font-size:13px;color:var(--ink2)">' + esc(t.aucunRtcm) + "</p>";
    var diffuse = E.diffusions(p).some(function (x) { return E.ACTIVES[x.state] && x.bytes_sent > 0; });
    var titre = diffuse ? t.rtcm : lg === "fr" ? "Messages reçus du récepteur" : "Messages received from the receiver";
    o.push(E.card("cast", titre, "", rtcm, "c6"));
    var reste = rows.slice(PREMIERS);
    if (reste.length) { o.push(E.card("chip", t.autres, t.autresMeta(reste.length), E.tbl(t.cols, reste, 600), "c12")); }
    return '<div class="g">' + o.join("") + "</div>";
  }

  function charger(api, o) {
    var lire = function (c) { return api(c).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); };
    return lire("/api/flux/skymap?hours=24").then(function (sky) { return { sky: sky }; });
  }

  function contenu(lg, d, o) {
    var t = T[lg], st = d.status || {}, chs = E.chaines(d, o), info = E.infos(d, o);
    if (Array.isArray(st.pipelines) && !chs.length) { return VigieVue.sansRecepteur(lg, t.titre); }
    if (choix >= chs.length) { choix = 0; }
    var p = chs[choix] || {}, ss = E.sats(p), zone = zoneFaible(ss);
    var rows = lignesSats(lg, ss);
    var noms = chs.map(function (c, k) { return E.nomRx(c, info, k); });
    var html = E.pageHead(t.titre, t.intro, chs.length ? E.rxpick(lg, noms, choix) : "") + "\n" +
      '<div class="g">' + carteCiel(lg, ss, zone) + barres(lg, ss) + tableau(lg, rows) + "</div>\n<!-- vigie:ajouts -->\n" +
      ajouts(lg, p, ss, zone, (d.page || {}).sky, st, rows);
    return E.finir(html);
  }

  function brancher(main, d, o) {
    if (!main) { return; }
    rendre = o.rendre;
    main.querySelectorAll("[data-rx]").forEach(function (el) {
      el.addEventListener("click", function (ev) {
        ev.preventDefault();
        choix = Number(el.getAttribute("data-rx")) || 0;
        history.replaceState(null, "", "#r" + (choix + 1));
        o.rendre();
      });
    });
  }

  Vigie.page({ onglet: "accueil.html", sous: "etat-ciel.html", titre: { fr: "Ciel et signal", en: "Sky and signal" }, intervalle: 5000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

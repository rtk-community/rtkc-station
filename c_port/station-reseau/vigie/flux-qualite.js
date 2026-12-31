// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Flux », sous-onglet « Qualité » (flux-qualite.html).
// Design : dessin flux-qualite.html (generateur/subpages.py, flux_qualite) et ses états sans donnée
// (flux-etats-vides.html). Sources : /api/flux/skymap (signal par case de 10° d'azimut et de hauteur,
// 24 heures, regroupé ici en secteurs de 30°), /api/flux/constellations (signal moyen par
// constellation, toutes les 5 min), /api/flux/report?hours=24 (qualité du signal de la dernière
// fenêtre : multitrajets, sauts de cycle, complétude, seuils de la Station ; disponibilité, latence, satellites
// et C/N0 moyens sur 24 heures), /api/flux/compteurs (masque de hauteur et durée de la fenêtre de
// qualité du signal). Fonction de l'ancien écran sans place dans le dessin
// (crates/station-core/src/ui/flux.js, quality) : le tableau « Qualité sur 24 heures », après <!--
// vigie:ajouts -->.
/* global Vigie, VigieFlux */
(function () {
  "use strict";
  var F = VigieFlux, esc = Vigie.esc, nb = F.nb;
  var IGS = "https://files.igs.org/pub/resource/guidelines/Guidelines_for_Continuously_Operating_Reference_Stations_in_the_IGS.pdf#page=33";
  var LO = 30, HI = 46; // échelle des couleurs de la carte (dB-Hz), celle du dessin
  var QUARTS = { fr: ["nord-est", "sud-est", "sud-ouest", "nord-ouest"], en: ["north-east", "south-east", "south-west", "north-west"] };

  var T = {
    fr: {
      titre: "Qualité du signal", intro: "Où et comment le signal se dégrade autour de l'antenne. Les zones claires sont les meilleures.",
      dir: "Signal par direction", dirMeta: function (k) { return "récepteur " + k + ", 24 heures"; },
      dirAria: "Signal moyen par direction et par hauteur, sur 24 heures", nord: "N", est: "E", sud: "S", ouest: "O",
      dirVide: "Les secteurs se remplissent dès que la Station connaît la direction des satellites (éphémérides et position de l'antenne).",
      faible: function (q, v, a, h) { return "Le quart " + q + " est plus faible (" + v + " dB-Hz contre " + a +
        " pour la moyenne pondérée des trois autres quarts)" + (h ? ", avec une moyenne plus basse sous 30° d’élévation" : "") + "."; },
      egal: "Le quart le plus faible est à moins de 2 dB-Hz de la moyenne des trois autres quarts, pondérée par le nombre de relevés.",
      absent: function (qs) { return "Aucun relevé " + (qs.length > 1 ? "dans les quarts " : "dans le quart ") + qs.join(", ") + " sur 24 heures."; },
      quarts: "Relevés par quart du ciel", dirCols: ["Direction", "C/N₀ moyen (dB-Hz)", "Relevés de satellites"],
      dirNote: "Chaque relevé compte une fois dans la moyenne et correspond au meilleur C/N₀ mesuré pour un satellite de direction connue.",
      cons: "Signal par constellation", consMeta: "dB-Hz, 24 heures", consAria: "Signal moyen par constellation sur 24 heures",
      consVide: "Aucune moyenne reçue sur les dernières 24 heures.",
      entetes: ["Constellation", "Dernière", "Min. – max.", "Fenêtres"],
      detail: function (m) { return "C/N₀ moyen sur " + m + " min, en dB-Hz. Heure locale de fin de fenêtre. Un blanc indique une mesure absente."; },
      ind: "Indicateurs de qualité", indMeta: function (m) { return "dernière fenêtre de " + m + " min"; }, indicateur: "Indicateur",
      sauts: "Sauts de cycle par heure", tauxSauts: "Sauts pour 1 000 mesures de phase",
      mp1: "Multitrajets L1 (MP1)", mp2: "Multitrajets L2 (MP2)", mpMax: "Multitrajet RMS maximal par constellation",
      compl: "Complétude estimée", masque: "Masque de hauteur", evaluation: "Seuils de la Station",
      indVide: function (m) { return "Les indicateurs apparaîtront à la fin de la première fenêtre" + (m ? " de " + m + " min" : "") + " de mesures."; },
      indInconnu: "Le rapport de qualité du signal n'a pas pu être lu.",
      // ajout
      qual: "Qualité sur 24 heures", qualMeta: function (d) { return "depuis " + d; }, rx: "Récepteur", dispo: "Disponibilité",
      coupures: "Coupures de plus de 30 s", latence: "Latence médiane / 95 %", satsMoy: "Satellites moyens", cn0Moy: "C/N0 moyen (dB-Hz)",
      signal: "Signal (dernière fenêtre)", aucune: "aucune", derniere: function (d, s) { return "dernière " + d + ", " + s; },
      conforme: "seuils respectés", hors: "hors seuils", insuffisant: "données insuffisantes", premiere: "aucune fenêtre disponible",
      mesureLocale: "Seuils appliqués au RTCM reçu : multitrajet RMS < 0,30 m par constellation mesurée, < 1 saut pour 1 000 mesures de phase, complétude estimée > 95 %. Cette estimation utilise les satellites et les époques vus dans le flux, avec le masque ci-dessus.",
      noteIgs: "L’IGS recommande notamment une complétude > 95 % des observations attendues à 5° d’élévation.",
      lienIgs: "Guide IGS CORS, § 5.3",
      sigDetail: function (mp, sl, c) { return "multitrajet " + mp + " m · " + sl + " saut(s) / 1 000 phases · complétude estimée " + c; },
      qualNote: "Ce que la Station a reçu de chaque récepteur, relevé toutes les 10 s, 24 h au plus. La dernière fenêtre est évaluée selon les seuils de la Station."
    },
    en: {
      titre: "Signal quality", intro: "Where and how the signal degrades around the antenna. Brighter areas are better.",
      dir: "Signal by direction", dirMeta: function (k) { return "receiver " + k + ", 24 hours"; },
      dirAria: "Mean signal by direction and elevation, over 24 hours", nord: "N", est: "E", sud: "S", ouest: "W",
      dirVide: "The sectors fill in as soon as the Station knows the direction of the satellites (ephemerides and antenna position).",
      faible: function (q, v, a, h) { return "The " + q + " quarter is weaker (" + v + " dB-Hz versus " + a +
        " for the weighted average of the other three quarters)" + (h ? ", with a lower average below 30° elevation" : "") + "."; },
      egal: "The weakest quarter is less than 2 dB-Hz away from the average of the other three quarters, weighted by the number of readings.",
      absent: function (qs) { return "No readings in the " + qs.join(", ") + " quarter" + (qs.length > 1 ? "s" : "") + " over 24 hours."; },
      quarts: "Readings by sky quarter", dirCols: ["Direction", "Mean C/N₀ (dB-Hz)", "Satellite readings"],
      dirNote: "Each reading has equal weight in the average and uses the strongest C/N₀ measured for one satellite with a known direction.",
      cons: "Signal by constellation", consMeta: "dB-Hz, 24 hours", consAria: "Average signal by constellation over 24 hours",
      consVide: "No averages received in the last 24 hours.",
      entetes: ["Constellation", "Latest", "Min – max", "Windows"],
      detail: function (m) { return "Mean C/N₀ over " + m + " min, in dB-Hz. Local time at the end of each window. Gaps indicate missing readings."; },
      ind: "Quality indicators", indMeta: function (m) { return "last " + m + "-min window"; }, indicateur: "Indicator",
      sauts: "Cycle slips per hour", tauxSauts: "Slips per 1,000 phase measurements",
      mp1: "L1 multipath (MP1)", mp2: "L2 multipath (MP2)", mpMax: "Highest constellation multipath RMS",
      compl: "Estimated completeness", masque: "Elevation mask", evaluation: "Station thresholds",
      indVide: function (m) { return "The indicators will appear at the end of the first " + (m ? m + "-min " : "") + "window of measurements."; },
      indInconnu: "The signal quality report could not be read.",
      qual: "Quality over 24 hours", qualMeta: function (d) { return "since " + d; }, rx: "Receiver", dispo: "Availability",
      coupures: "Outages over 30 s", latence: "Median / 95% latency", satsMoy: "Average satellites", cn0Moy: "Average C/N0 (dB-Hz)",
      signal: "Signal (last window)", aucune: "none", derniere: function (d, s) { return "last " + d + ", " + s; },
      conforme: "meets thresholds", hors: "outside thresholds", insuffisant: "insufficient data", premiere: "no window available",
      mesureLocale: "Thresholds applied to incoming RTCM: multipath RMS < 0.30 m per measured constellation, < 1 slip per 1,000 phase measurements, estimated completeness > 95%. This estimate uses the satellites and epochs seen in the stream, with the elevation mask above.",
      noteIgs: "The IGS recommends, among other criteria, completeness > 95% of expected observations at 5° elevation.",
      lienIgs: "IGS CORS guidelines, § 5.3",
      sigDetail: function (mp, sl, c) { return "multipath " + mp + " m · " + sl + " slip(s) / 1,000 phase measurements · estimated completeness " + c; },
      qualNote: "What the Station received from each receiver, read every 10 s, 24 h at most. The latest window is assessed against the Station thresholds."
    }
  };

  function lire(api, c) { return api(c).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); }
  // Seules la carte et les courbes dépendent du récepteur choisi (#rN).
  // Le rapport et les compteurs couvrent toutes les chaînes.
  function selection(st) {
    var rs = F.recepteurs({ status: st }, /^#r[1-4]$/.test(location.hash)), k = F.choisi(rs);
    return rs.find(function (r) { return r.k === k; }) || null;
  }
  function charger(api, outils, identite, statut) {
    function tracer(id) {
      var q = "?chain=" + encodeURIComponent(id) + "&hours=24";
      return Promise.all([id, lire(api, "/api/flux/skymap" + q), lire(api, "/api/flux/constellations" + q)]);
    }
    // Commencer dès que l'une des deux lectures identifie la chaîne. Le sélecteur
    // suit l'ordre de /api/status, y compris si un récepteur débranché est masqué.
    var etat = statut.then(selection), noms = identite.then(selection);
    var debut = Promise.race([etat, noms]).then(function (r) { return r && r.id ? tracer(r.id) : null; });
    var mesures = Promise.all([debut, etat, noms]).then(function (r) {
      var choisi = r[1] || r[2];
      if (!choisi || !choisi.id) { return [null, null, null]; }
      return r[0] && r[0][0] === choisi.id ? r[0] : tracer(choisi.id);
    });
    return Promise.all([mesures, lire(api, "/api/flux/report?hours=24"), lire(api, "/api/flux/compteurs")]).then(function (r) {
      return { chaine: r[0][0], sky: r[0][1], cons: r[0][2], rep: r[1], cpt: r[2] };
    });
  }

  function pt(az, r) { var a = az * Math.PI / 180; return [r * Math.sin(a), -r * Math.cos(a)]; }
  function f(x) { return F.f1(Math.abs(x) < 0.05 ? 0 : x); }
  // Carte polaire en secteurs (dessin) : 12 secteurs de 30° d'azimut × 3 bandes de hauteur.
  function carte(lg, t, cells) {
    var s = {}, n = {};
    cells.forEach(function (c) {
      // L'API C fournit des objets. Les anciens tableaux restent lisibles.
      if (!c) { return; }
      var ancien = Array.isArray(c);
      var az = nb(ancien ? c[0] : c.az), el = nb(ancien ? c[1] : c.el);
      var m = nb(ancien ? c[2] : c.cn0), w = nb(ancien ? c[3] : c.n);
      if (az === null || el === null || m === null || w === null || w <= 0 || el < 0 || el >= 90) { return; }
      var key = Math.floor(el / 30) + ":" + Math.floor(((az % 360) + 360) % 360 / 30);
      s[key] = (s[key] || 0) + m * w; n[key] = (n[key] || 0) + w;
    });
    if (!Object.keys(n).length) { return null; }
    var o = ['<svg role="img" aria-label="' + esc(t.dirAria) + '" viewBox="-124 -124 248 248" style="width:100%;max-width:420px;display:block;margin:0 auto">'];
    var anneaux = [[100, 66.7, 0], [66.7, 33.3, 1], [33.3, 0, 2]];
    anneaux.forEach(function (a) {
      var r0 = a[0], r1 = a[1];
      for (var k = 0; k < 12; k++) {
        var p0 = pt(k * 30, r0), p1 = pt(k * 30 + 30, r0), p2 = pt(k * 30 + 30, r1), p3 = pt(k * 30, r1);
        var d = "M" + f(p0[0]) + " " + f(p0[1]) + "A" + r0 + " " + r0 + " 0 0 1 " + f(p1[0]) + " " + f(p1[1]) + "L" + f(p2[0]) + " " + f(p2[1]) +
          (r1 > 0 ? "A" + r1 + " " + r1 + " 0 0 0 " + f(p3[0]) + " " + f(p3[1]) + "z" : "z");
        var key = a[2] + ":" + k, v = n[key] ? s[key] / n[key] : null;
        if (v === null) {
          o.push('<path d="' + d + '" fill-opacity="1" stroke-width="1" style="fill:var(--p2);stroke:var(--bg)"><title>' + esc(F.T[lg].inconnu) + "</title></path>");
        } else {
          var x = Math.max(0, Math.min(1, (v - LO) / (HI - LO)));
          o.push('<path d="' + d + '" fill-opacity="' + (0.10 + 0.85 * x * x).toFixed(2) + '" stroke-width="1" style="fill:var(--G);stroke:var(--bg)"><title>' +
            esc(Vigie.nombre(v, lg, 1) + " dB-Hz") + "</title></path>");
        }
      }
    });
    [[t.nord, 0, -108], [t.est, 112, 3.5], [t.sud, 0, 116], [t.ouest, -112, 3.5]].forEach(function (x) {
      o.push('<text x="' + x[1] + '" y="' + x[2] + '" text-anchor="middle" font-family="' + esc(F.MONO) + '" font-size="9" font-weight="600" style="fill:var(--ink2)">' + esc(x[0]) + "</text>");
    });
    o.push("</svg>");
    return { svg: o.join(""), s: s, n: n };
  }
  function quarts(c) {
    return [0, 1, 2, 3].map(function (i) {
      var s = 0, n = 0, bas = null, autres = [];
      [0, 1, 2].forEach(function (b) {
        var sb = 0, nn = 0;
        [0, 1, 2].forEach(function (j) { var key = b + ":" + (i * 3 + j); if (c.n[key]) { sb += c.s[key]; nn += c.n[key]; } });
        if (nn) { s += sb; n += nn; if (b === 0) { bas = sb / nn; } else { autres.push(sb / nn); } }
      });
      return { v: n ? s / n : null, n: n, horizon: bas !== null && autres.length && autres.every(function (a) { return bas < a; }) };
    });
  }
  function noteCarte(lg, t, q) {
    var vides = [0, 1, 2, 3].filter(function (i) { return !q[i].n; });
    if (vides.length) { return t.absent(vides.map(function (i) { return QUARTS[lg][i]; })); }
    var w = 0;
    q.forEach(function (x, i) { if (x.v < q[w].v) { w = i; } });
    var sa = 0, na = 0;
    q.forEach(function (x, i) { if (i !== w) { sa += x.v * x.n; na += x.n; } });
    var ail = sa / na;
    // Les arrondis des sommes et des moyennes peuvent placer un écart exact de 2 juste sous le seuil.
    var margeArrondi = 1e-12; // dB-Hz
    if (ail - q[w].v < 2 - margeArrondi) { return t.egal; }
    return t.faible(QUARTS[lg][w], Vigie.nombre(q[w].v, lg, 1), Vigie.nombre(ail, lg, 1), q[w].horizon);
  }
  function relevesCarte(lg, t, q) {
    var lignes = q.map(function (x, i) {
      var valeur = x.v === null ? "—" : Vigie.nombre(x.v, lg, 1);
      return '<tr><th scope="row">' + esc(QUARTS[lg][i]) + '</th><td class="m">' + esc(valeur) +
        '</td><td class="m">' + esc(Vigie.nombre(x.n, lg, 0)) + "</td></tr>";
    });
    return '<details class="types"><summary>' + esc(t.quarts) + "</summary>" + F.tbl(t.dirCols, lignes, 0) +
      '<p style="margin:8px 0 0;font-size:12px;color:var(--ink2)">' + esc(t.dirNote) + "</p></details>";
  }
  function direction(lg, d, r) {
    var t = T[lg], sky = d.page.sky, k = r ? r.k + 1 : 1;
    var head = function (b) { return F.card("antenna", t.dir, t.dirMeta(k), b, "c5"); };
    var sans = function (genre, b) { return F.bloc(lg, genre, "antenna", t.dir, b, "c5"); };
    if (sky && sky.enabled === false) { return sans("off", F.videHisto(lg)); }
    var ch = r && sky && Array.isArray(sky.chains) ? sky.chains.filter(function (c) { return c.id === r.id; })[0] : null;
    var cells = ch && Array.isArray(ch.cells) ? ch.cells : [];
    if (!sky) { return sans("inconnu", F.vide(lg, "inconnu", { raison: F.T[lg].nonLu, href: "flux-qualite.html" + (location.hash || "") })); }
    var c = carte(lg, t, cells);
    if (!c) { return sans("vide", F.vide(lg, "vide", { quand: t.dirVide })); }
    var q = quarts(c);
    var echelle = '<div style="display:flex;align-items:center;gap:10px;justify-content:center;margin-top:12px;font-size:12.5px;color:var(--ink2)"><span>' + LO +
      ' dB-Hz</span><span aria-hidden="true" style="width:160px;height:10px;border-radius:5px;background:linear-gradient(90deg,color-mix(in srgb,var(--G) 18%,transparent),var(--G))"></span><span>' +
      HI + " dB-Hz</span></div>";
    return head(c.svg + echelle + '<p style="margin:12px 0 0;font-size:13px;color:var(--ink2)">' + esc(noteCarte(lg, t, q)) + "</p>" + relevesCarte(lg, t, q));
  }
  function constellations(lg, d) {
    var t = T[lg], cs = d.page.cons, now = nb(d.status && d.status.now_ms) || Date.now();
    var head = function (b) { return F.card("flux", t.cons, t.consMeta, b, "c7"); };
    var sans = function (genre, b) { return F.bloc(lg, genre, "flux", t.cons, b, "c7"); };
    if (cs && cs.enabled === false) { return sans("off", F.videHisto(lg)); }
    if (!cs) { return sans("inconnu", F.vide(lg, "inconnu", { raison: F.T[lg].nonLu, href: "flux-qualite.html" + (location.hash || "") })); }
    // cs_close horodate la FIN de chaque fenêtre de cinq minutes. Un point peut
    // manquer pour une constellation ou pour toutes. Ne jamais combler ces vides.
    var debut = now - 86400000, pas = nb(cs.step_s) > 0 ? cs.step_s * 1000 : 300000;
    var fenetres = new Map(), series = [], vals = [];
    (Array.isArray(cs.points) ? cs.points : []).forEach(function (p) {
      if (!p || !p.cn0 || nb(p.t) === null || p.t <= debut || p.t > now || (p.chain && p.chain !== d.page.chaine)) { return; }
      fenetres.set(p.t, p.cn0);
    });
    var dates = Array.from(fenetres.keys()).sort(function (a, b) { return a - b; });
    F.ORDRE_SYS.forEach(function (k) {
      var pts = [], min = Infinity, max = -Infinity;
      dates.forEach(function (date) {
        var v = nb(fenetres.get(date)[k]);
        if (v === null) { return; }
        pts.push([date, v]);
        min = Math.min(min, v); max = Math.max(max, v);
      });
      if (!pts.length) { return; }
      vals.push(min, max);
      series.push({ nom: F.NOM_SYS[k], col: F.SYS_COL[k], tiret: F.SYS_TIRET[k], pts: pts, min: min, max: max });
    });
    if (!series.length) { return sans("vide", F.vide(lg, "vide", { quand: t.consVide })); }
    var b = F.bornes(vals, 6);
    function resume(legende) {
      function signal(v) { return esc(Vigie.nombre(v, lg, 1)); }
      function deux(n) { return String(n).padStart(2, "0"); }
      var lignes = series.map(function (s, i) {
        var fin = s.pts[s.pts.length - 1], date = new Date(fin[0]);
        var jour = deux(date.getDate()) + "/" + deux(date.getMonth() + 1);
        return '<tr><th scope="row">' + legende[i] + '</th><td><strong>' + signal(fin[1]) +
          '</strong><time datetime="' + date.toISOString() + '">' + jour + " " + F.hm(fin[0]) + "</time></td><td>" +
          signal(s.min) + " – " + signal(s.max) + "</td><td>" + s.pts.length + "</td></tr>";
      });
      return '<table class="mesures-cn0" aria-label="' + esc(t.consAria + " (dB-Hz)") + '"><thead><tr>' +
        t.entetes.map(function (h) { return '<th scope="col">' + esc(h) + "</th>"; }).join("") +
        "</tr></thead><tbody>" + lignes.join("") + '</tbody></table><p class="note-cn0">' + esc(t.detail(pas / 60000)) + "</p>";
    }
    return head(F.courbes({ H: 200, lo: b.lo, hi: b.hi, debut: debut, fin: now, trou: pas, aria: t.consAria, variante: "ligne", series: series,
      ylab: [String(b.hi), String(b.mid), String(b.lo)], xlab: [24, 18, 12, 6, 0].map(function (h) { return F.hm(now - h * 3600000); }), resume: resume }));
  }
  function pire(mp, bande) {
    var v = null;
    Object.keys(mp || {}).forEach(function (k) { if (k.charAt(1) === bande && nb(mp[k]) !== null && (v === null || mp[k] > v)) { v = mp[k]; } });
    return v;
  }
  function etatSeuils(t, s) {
    return s && s.igs_ok === true ? t.conforme : s && s.igs_ok === false ? t.hors : t.insuffisant;
  }
  function indicateurs(lg, d, rs) {
    var t = T[lg], rep = F.parId(d.page.rep && d.page.rep.chains), cpt = d.page.cpt || {};
    var fen = nb(cpt.signal_window_s), min = fen ? Math.round(fen / 60) : null, masque = nb(cpt.elevation_mask_deg);
    var head = function (b) { return F.card("chip", t.ind, min ? t.indMeta(min) : "", b, "c12"); };
    var sg = function (r) { return rep[r.id] && rep[r.id].signal ? rep[r.id].signal.last : null; };
    // Pas d'état « désactivé » : les indicateurs sont calculés en mémoire pour chaque récepteur, sans
    // réglage qui les coupe (historiques compris). Rapport illisible : « inconnu ».
    if (!d.page.rep) { return F.bloc(lg, "inconnu", "liste", t.ind, F.vide(lg, "inconnu", { raison: t.indInconnu, href: "flux-qualite.html" + (location.hash || "") }), "c12"); }
    if (!rs.some(sg)) { return F.bloc(lg, "vide", "liste", t.ind, F.vide(lg, "vide", { quand: t.indVide(min) }), "c12"); }
    var nf = function (v, dec, u) { return v === null ? "—" : Vigie.nombre(v, lg, dec) + (u || ""); };
    var ligne = function (label, fn) { return "<tr><td>" + esc(label) + "</td>" + rs.map(function (r) { return '<td class="m">' + esc(fn(r, sg(r))) + "</td>"; }).join("") + "</tr>"; };
    var rows = [
      ligne(t.sauts, function (r, s) { return s && nb(s.slips) !== null && fen ? nf(Math.round(s.slips * 3600 / fen), 0) : "—"; }),
      ligne(t.tauxSauts, function (r, s) { return s ? nf(nb(s.slips_per_1000), 3) : "—"; }),
      ligne(t.mpMax, function (r, s) {
        var valeurs = s && s.mp_rms_sys_m || {};
        var mesures = Object.keys(valeurs).map(function (k) { return nb(valeurs[k]); }).filter(function (v) { return v !== null; });
        return mesures.length ? nf(Math.max.apply(null, mesures), 3, " m") : "—";
      }),
      ligne(t.mp1, function (r, s) { return s ? nf(pire(s.mp_rms_m, "1"), 3, " m") : "—"; }),
      ligne(t.mp2, function (r, s) { return s ? nf(pire(s.mp_rms_m, "2"), 3, " m") : "—"; }),
      ligne(t.compl, function (r, s) { return s && nb(s.completeness) !== null ? nf(s.completeness * 100, 2, " %") : "—"; }),
      ligne(t.masque, function () { return masque === null ? "—" : nf(masque, 0, "°"); }),
      ligne(t.evaluation, function (r, s) { return etatSeuils(t, s); })
    ];
    return head(F.tbl([t.indicateur].concat(rs.map(function (r) { return F.T[lg].rx(r.k, r.nom); })), rows, 520) +
      '<p style="margin:12px 0 0;font-size:13px;color:var(--mut)">' + esc(t.mesureLocale) + '</p>' +
      '<p style="margin:8px 0 0;font-size:13px;color:var(--mut)">' + esc(t.noteIgs) +
      ' <a href="' + IGS + '" rel="noreferrer">' + esc(t.lienIgs) + '</a></p>');
  }

  // ---- ajout : tableau « Qualité » de l'ancien écran
  function duree(lg, x) { return x >= 3600 ? Math.floor(x / 3600) + " h " + Math.round(x % 3600 / 60) + " min" : x >= 60 ? Math.round(x / 60) + " min" : x + " s"; }
  function sub(x) { return '<div style="font-size:12px;color:var(--mut)">' + esc(x) + "</div>"; }
  function quality(lg, d, rs) {
    var t = T[lg], rep = F.parId(d.page.rep && d.page.rep.chains), cs = rs.map(function (r) { return rep[r.id]; }).filter(Boolean);
    if (!cs.length) { return ""; }
    var nf = function (v, dec) { return nb(v) === null ? "—" : Vigie.nombre(v, lg, dec); };
    var date = function (ms) { return new Date(ms).toLocaleString(lg === "en" ? "en-GB" : "fr-FR"); };
    var rows = cs.map(function (c) {
      var r = rs.filter(function (x) { return x.id === c.id; })[0];
      var g = c.gaps || [], s = c.signal && c.signal.last, l = c.latency_ms || {};
      var sats = Object.keys(c.sats || {}).map(function (k) { return (F.NOM_SYS[k] || k) + " " + nf(c.sats[k], 1); }).join(" · ") || "—";
      var cn = Object.keys(c.cn0 || {}).map(function (k) { return (F.BANDES[k] || k) + " " + nf(c.cn0[k], 1); }).join(" · ") || "—";
      var mp = s ? Object.keys(s.mp_rms_m || {}).filter(function (k) { return nb(s.mp_rms_m[k]) !== null; }).map(function (k) { return k + " " + nf(s.mp_rms_m[k], 2); }).join(" · ") : "";
      var sig = s ? esc(etatSeuils(t, s)) +
        sub(t.sigDetail(mp || "—", nf(s.slips_per_1000, 3), nb(s.completeness) === null ? "—" : nf(s.completeness * 100, 2) + " %")) : esc(t.premiere);
      return "<tr><td>" + esc(F.T[lg].rx(r.k, r.nom)) + '</td><td class="m">' + esc(nf(c.availability_pct, 1) + " %") + "</td><td>" +
        (g.length ? esc(g.length + " · " + duree(lg, c.down_s || 0)) + sub(t.derniere(date(g[g.length - 1].from_ms), duree(lg, g[g.length - 1].s))) : esc(t.aucune)) +
        '</td><td class="m">' + esc(nb(l.p50) === null ? "—" : nf(l.p50, 0) + " / " + nf(l.p95, 0) + " ms") + "</td><td>" + esc(sats) + "</td><td>" + esc(cn) + "</td><td>" + sig + "</td></tr>";
    });
    var depuis = Math.min.apply(null, cs.map(function (c) { return nb(c.from_ms) === null ? Infinity : c.from_ms; }));
    return '<section class="p c12" data-ajout="qualite">' + F.panelHead("chip", t.qual, isFinite(depuis) ? t.qualMeta(date(depuis)) : "") +
      F.tbl([t.rx, t.dispo, t.coupures, t.latence, t.satsMoy, t.cn0Moy, t.signal], rows, 760) +
      '<p style="margin:12px 0 0;font-size:13px;color:var(--mut)">' + esc(t.qualNote) + "</p></section>";
  }

  function contenu(lg, d) {
    // Le choix explicite prime sur le masquage des récepteurs absents, sans changer la préférence.
    var t = T[lg], rs = F.recepteurs(d, /^#r[1-4]$/.test(location.hash)), on = F.choisi(rs);
    var r = rs.filter(function (x) { return x.k === on; })[0] || rs[0] || null;
    if (r && d.page.chaine && d.page.chaine !== r.id) { d.page.sky = null; d.page.cons = null; }
    var pick = rs.length > 1 ? F.rxpick(lg, rs, on) : "";
    var aj = quality(lg, d, rs);
    return F.pageHead(t.titre, t.intro, pick) + '<div class="g">' + direction(lg, d, r) + constellations(lg, d) + indicateurs(lg, d, rs) + "</div>" +
      (aj ? "\n<!-- vigie:ajouts -->\n" + '<div class="g">' + aj + "</div>" : "");
  }
  function brancher(main, d, o) {
    outils = o;
    if (viserQualite && /^#r[1-4]$/.test(location.hash)) {
      viserQualite = false;
      var lien = main.querySelector('a[aria-current="true"]');
      if (lien) { lien.focus({ preventScroll: true }); lien.scrollIntoView({ block: "nearest" }); }
    }
    main.querySelectorAll("[data-reessayer]").forEach(function (a) { a.addEventListener("click", function (ev) { ev.preventDefault(); o.rafraichir(); }); });
  }
  var outils = null, viserQualite = true;
  window.addEventListener("hashchange", function () { viserQualite = true; if (outils) { outils.rafraichir(); } });

  Vigie.page({ onglet: "flux.html", sous: "flux-qualite.html", titre: { fr: "Flux", en: "Streams" }, intervalle: 30000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

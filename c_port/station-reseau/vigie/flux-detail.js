// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Flux », sous-onglet « Détail par flux » (flux-detail.html).
// Design : dessin flux-detail.html (generateur/subpages.py, flux_detail) et ses états sans donnée
// (flux-etats-vides.html). Sources : /api/status (sorties, latence, types de messages, ciel, entrées),
// /api/vigie (nom, point de montage, modèle annoncé par le récepteur), /api/flux/history (débit reçu,
// messages par seconde, courbes de la période choisie), /api/flux/compteurs (octets envoyés depuis
// minuit). Fonctions de l'ancien écran sans place dans le dessin (crates/station-core/src/ui/flux.js,
// chainCard et detailPicker) : après <!-- vigie:ajouts -->, le détail d'un récepteur à la fois (courbes
// 1 h / 6 h / 24 h, C/N0 selon la hauteur, vue du ciel, contrôle autonome, entrées, sorties, messages).
/* global Vigie, VigieFlux */
(function () {
  "use strict";
  var F = VigieFlux, esc = Vigie.esc, nb = F.nb;
  var periode = 60;

  var T = {
    fr: {
      titre: "Détail par récepteur", intro: "Les chiffres bruts de chaque flux RTCM, pour comparer avec ce que reçoit le caster.",
      spark: "Débit reçu du récepteur, dernière heure", sparkVide: "pas encore de relevé",
      debit: "Débit envoyé", trames: "Trames observées par minute", octets: "Octets aujourd'hui", age: "Âge des corrections", modele: "Modèle", nonAnnonce: "non annoncé",
      aucun: "Aucun récepteur n'est déclaré dans la Station.", rien: "Les chiffres de chaque récepteur apparaîtront ici dès les premières mesures.", reglerRx: "Réglages › Récepteur 1",
      // ajouts
      detail: function (k, n) { return "Détail de " + k + " · " + n; }, detailMeta: "relevés toutes les 10 s",
      msgs: "Messages RTCM observés par seconde", sats: "Satellites par constellation", cn0: "C/N0 moyen par bande (dB-Hz, au-dessus de 15°)", recu: "Débit reçu du récepteur (o/s)", lat: "Latence (ms)",
      vide: "Pas encore de relevé sur cette période.",
      nuage: "C/N0 selon la hauteur", nuageMeta: "dB-Hz · un point par signal", ciel: "Vue du ciel", cielMeta: function (n) { return n + " satellites · nord en haut · pâle = signal faible"; },
      attente: "En attente des éphémérides et de la position de l'antenne.",
      autonome: "Contrôle autonome", autoTxt: function (e, n) { return "E/N/H : " + e + " m · " + n + " solutions"; }, autoAttente: "En attente de solutions récentes.",
      autoNote: "Contrôle grossier, au mètre près : la Station calcule seule sa position avec les mesures de code du récepteur et la compare à la position déclarée.",
      entrees: "Entrées", sorties: "Sorties", messages: "Messages RTCM observés", etat: "État", nbTrames: "Trames", derniere: "Dernière", type: "Type", debitT: "Débit", nombre: "Nombre", ageT: "Âge",
      secours: function (k) { return "secours " + k; }, active: "active", aucune: "aucune", aucunMsg: "aucun",
      bilan: function (p) { return p.frames_out + " trames produites · " + (p.rewritten || 0) + " réécrites · " + (p.injected || 0) + " injectées · " + (p.filtered || 0) + " filtrées" + (p.standby_frames ? " · " + p.standby_frames + " de secours écartées" : ""); },
      ilYa: function (s) { return "il y a " + s + " s"; }
    },
    en: {
      titre: "Per receiver", intro: "Raw figures for each RTCM stream, to compare with what the caster receives.",
      spark: "Data received from the receiver, last hour", sparkVide: "no reading yet",
      debit: "Data sent", trames: "Frames observed per minute", octets: "Bytes today", age: "Correction age", modele: "Model", nonAnnonce: "not announced",
      aucun: "No receiver is declared in the Station.", rien: "The figures of each receiver will appear here as soon as the first measurements arrive.", reglerRx: "Settings › Receiver 1",
      detail: function (k, n) { return "Detail of " + k + " · " + n; }, detailMeta: "readings every 10 s",
      msgs: "Observed RTCM messages per second", sats: "Satellites per constellation", cn0: "Mean C/N0 per band (dB-Hz, above 15°)", recu: "Data received from the receiver (B/s)", lat: "Latency (ms)",
      vide: "No reading yet over this period.",
      nuage: "C/N0 by elevation", nuageMeta: "dB-Hz · one dot per signal", ciel: "Sky view", cielMeta: function (n) { return n + " satellites · north up · pale = weak signal"; },
      attente: "Waiting for the ephemerides and the antenna position.",
      autonome: "Autonomous check", autoTxt: function (e, n) { return "E/N/U: " + e + " m · " + n + " solutions"; }, autoAttente: "Waiting for recent solutions.",
      autoNote: "Coarse check, to the metre: the Station computes its own position from the receiver's code measurements and compares it with the declared position.",
      entrees: "Inputs", sorties: "Outputs", messages: "Observed RTCM messages", etat: "State", nbTrames: "Frames", derniere: "Last", type: "Type", debitT: "Rate", nombre: "Count", ageT: "Age",
      secours: function (k) { return "backup " + k; }, active: "active", aucune: "none", aucunMsg: "none",
      bilan: function (p) { return p.frames_out + " frames produced · " + (p.rewritten || 0) + " rewritten · " + (p.injected || 0) + " injected · " + (p.filtered || 0) + " filtered" + (p.standby_frames ? " · " + p.standby_frames + " backup frames dropped" : ""); },
      ilYa: function (s) { return s + " s ago"; }
    }
  };

  function lire(api, c) { return api(c).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); }
  function charger(api) {
    return Promise.all([lire(api, "/api/flux/history?minutes=" + periode + "&points=240"), lire(api, "/api/flux/compteurs")])
      .then(function (r) { return { hist: r[0], cpt: r[1] }; });
  }

  function spark(h, col) {
    var now = Date.now(), pts = [];
    if (h && Array.isArray(h.t)) { h.t.forEach(function (t, i) { var v = nb((h.in_bps || [])[i]); if (t >= now - 3600000 && v !== null) { pts.push([t, v]); } }); }
    if (pts.length < 2) { return null; }
    var lo = Math.min.apply(null, pts.map(function (p) { return p[1]; })), hi = Math.max.apply(null, pts.map(function (p) { return p[1]; }));
    if (hi - lo < 1) { hi = lo + 1; }
    var d = pts.map(function (p, i) { return (i ? "L" : "M") + F.f1((p[0] - now + 3600000) / 3600000 * 300) + " " + F.f1(44 - (p[1] - lo) / (hi - lo) * 40); }).join(" ");
    return '<svg aria-hidden="true" viewBox="0 0 300 48" preserveAspectRatio="none" style="width:100%;height:48px;display:block"><path d="' + d +
      '" fill="none" stroke-width="2" vector-effect="non-scaling-stroke" style="stroke:' + col + '"/></svg>';
  }
  function carte(lg, d, r) {
    var t = T[lg], h = F.parId(d.page.hist && d.page.hist.chains)[r.id], cpt = F.parId(d.page.cpt && d.page.cpt.chains)[r.id], p = r.p;
    var sp = spark(h, r.col);
    var b = F.debit(r.id), lat = nb(p.obs && p.obs.latency_ms), der = F.derniers(h), tpm = null;
    Object.keys(p.types || {}).forEach(function (ty) { if (der[ty] !== undefined) { tpm = (tpm || 0) + der[ty] * 60; } });
    var oct = cpt ? nb(cpt.bytes_today) : null;
    return F.card("cast", F.T[lg].rx(r.k, r.nom), r.mp || "", '<div style="font-size:12.5px;color:var(--mut)">' + esc(t.spark) + "</div>" +
      (sp || '<div style="height:48px;display:flex;align-items:center;font-size:12.5px;color:var(--mut)">' + esc(t.sparkVide) + "</div>") +
      F.kv(t.debit, b === null ? "—" : Vigie.nombre(b * 8 / 1000, lg, 1) + " " + F.T[lg].kbs) +
      F.kv(t.trames, tpm === null ? "—" : Vigie.nombre(Math.round(tpm), lg)) +
      F.kv(t.octets, oct === null ? "—" : oct >= 1000 ? Vigie.nombre(Math.round(oct / 1000), lg) + " k" : Vigie.nombre(oct, lg)) +
      F.kv(t.age, lat === null ? "—" : Vigie.nombre(lat / 1000, lg, 1) + " s") +
      F.kv(t.modele, r.rx && r.rx.model ? r.rx.model : t.nonAnnonce), "c4");
  }

  // ---- ajouts : détail d'un récepteur (ancien écran, chainCard)
  function sub(x) { return '<div style="font-size:12px;color:var(--mut)">' + esc(x) + "</div>"; }
  function bloc(lg, titre, h, series, debut, now) {
    var vals = [];
    series.forEach(function (s) { s.pts.forEach(function (p) { if (p[1] !== null) { vals.push(p[1]); } }); });
    var b = F.bornes(vals, 2), lab = [F.hm(debut), F.hm(debut + (now - debut) / 2), F.hm(now)];
    return '<div style="display:flex;flex-direction:column;gap:6px;min-width:0"><span style="font-size:13px;color:var(--ink2)">' + esc(titre) + "</span>" +
      (b && series.length ? F.courbes({ H: 140, lo: b.lo, hi: b.hi, debut: debut, fin: now, trou: 30000, aria: titre, variante: "ligne", series: series, ylab: [String(b.hi), String(b.mid), String(b.lo)], xlab: lab })
        : '<p style="margin:0;font-size:13px;color:var(--mut)">' + esc(T[lg].vide) + "</p>") + "</div>";
  }
  var PAL = ["var(--G)", "var(--E)", "var(--B)", "var(--R)", "var(--ink2)", "var(--mut)"], TIR = ["", "7 4", "2 4", "10 3 2 3", "4 2", "1 3"];
  function courbesDetail(lg, h) {
    var t = T[lg], now = Date.now(), debut = now - periode * 60000;
    var ser = function (o, nom, i) { return { nom: nom, col: PAL[i % PAL.length], tiret: TIR[i % TIR.length], pts: ((h && h.t) || []).map(function (tt, j) { return [tt, nb(o[j])]; }) }; };
    var types = Object.keys((h && h.types) || {}).map(function (k) {
      var v = h.types[k].filter(function (x) { return nb(x) !== null; });
      return { k: k, m: v.length ? Math.max.apply(null, v) : 0 };
    }).sort(function (a, b) { return b.m - a.m; }).slice(0, 6);
    var sys = F.ORDRE_SYS.filter(function (k) { return h && h.sats && h.sats[k]; });
    var bandes = Object.keys((h && h.cn0) || {}).sort();
    return [
      bloc(lg, t.msgs, h, types.map(function (x, i) { var n = F.nomMessage(lg, x.k); return ser(h.types[x.k], x.k + (n ? " " + n : ""), i); }), debut, now),
      bloc(lg, t.sats, h, sys.map(function (k) { return { nom: F.NOM_SYS[k], col: F.SYS_COL[k], tiret: F.SYS_TIRET[k], pts: h.t.map(function (tt, j) { return [tt, nb(h.sats[k][j])]; }) }; }), debut, now),
      bloc(lg, t.cn0, h, bandes.map(function (k, i) { return ser(h.cn0[k], F.BANDES[k] || k, i); }), debut, now),
      bloc(lg, t.recu, h, h ? [ser(h.in_bps || [], t.recu, 0)] : [], debut, now),
      bloc(lg, t.lat, h, h ? [ser(h.latency_ms || [], t.lat, 3)] : [], debut, now)
    ].join("");
  }
  function nuage(lg, p) {
    var t = T[lg], pts = [];
    (p.sky || []).forEach(function (s) {
      if (nb(s.el) === null) { return; }
      Object.keys(s.cnr || {}).forEach(function (sig) { if (nb(s.cnr[sig]) !== null) { pts.push({ el: s.el, c: s.cnr[sig], sys: s.sys, nom: s.sat + " " + sig }); } });
    });
    var corps;
    if (!pts.length) { corps = '<p style="margin:0;font-size:13px;color:var(--mut)">' + esc(t.attente) + "</p>"; } else {
      var W = 560, H = 150, L = 38, R = 8, TT = 8, B = 18, lo = 15, hi = 60;
      var x = function (e) { return L + (W - L - R) * Math.max(0, Math.min(90, e)) / 90; }, y = function (c) { return TT + (H - TT - B) * (1 - (Math.max(lo, Math.min(hi, c)) - lo) / (hi - lo)); };
      var g = [];
      [20, 30, 40, 50].forEach(function (v) { g.push('<path d="M' + L + " " + F.f1(y(v)) + "H" + (W - R) + '" style="stroke:var(--line)"/><text x="' + (L - 4) + '" y="' + F.f1(y(v) + 3) + '" text-anchor="end" font-size="10" style="fill:var(--mut)">' + v + "</text>"); });
      [0, 30, 60, 90].forEach(function (e) { g.push('<text x="' + F.f1(x(e)) + '" y="' + (H - 4) + '" text-anchor="middle" font-size="10" style="fill:var(--mut)">' + e + "°</text>"); });
      pts.forEach(function (q) {
        g.push('<circle cx="' + F.f1(x(q.el)) + '" cy="' + F.f1(y(q.c)) + '" r="2.6" fill-opacity=".8" style="fill:' + (F.SYS_COL[q.sys] || "var(--mut)") + '"><title>' +
          esc(q.nom + " : " + Vigie.nombre(q.c, lg, 1) + " dB-Hz, " + Math.round(q.el) + "°") + "</title></circle>");
      });
      corps = '<svg role="img" aria-label="' + esc(t.nuage) + '" viewBox="0 0 ' + W + " " + H + '" style="width:100%;display:block">' + g.join("") + "</svg>";
    }
    return '<div style="display:flex;flex-direction:column;gap:6px;min-width:0"><span style="font-size:13px;color:var(--ink2)">' + esc(t.nuage) + ' <span style="color:var(--mut)">' + esc(t.nuageMeta) + "</span></span>" + corps + "</div>";
  }
  function ciel(lg, p) {
    var t = T[lg], sats = (p.sky || []).filter(function (s) { return nb(s.az) !== null && nb(s.el) !== null && s.el >= 0; });
    if (!sats.length) {
      return '<div style="display:flex;flex-direction:column;gap:6px"><span style="font-size:13px;color:var(--ink2)">' + esc(t.ciel) + '</span><p style="margin:0;font-size:13px;color:var(--mut)">' + esc(t.attente) + "</p></div>";
    }
    var S = 240, c = S / 2, R = c - 18, g = [];
    var xy = function (az, el) { var r = R * (90 - el) / 90, a = az * Math.PI / 180; return [c + r * Math.sin(a), c - r * Math.cos(a)]; };
    [0, 30, 60].forEach(function (e) { g.push('<circle cx="' + c + '" cy="' + c + '" r="' + F.f1(R * (90 - e) / 90) + '" fill="none" style="stroke:var(--line)"/>'); });
    [["N", 0], ["E", 90], ["S", 180], [lg === "en" ? "W" : "O", 270]].forEach(function (a) { var q = xy(a[1], -9); g.push('<text x="' + F.f1(q[0]) + '" y="' + F.f1(q[1] + 3.5) + '" text-anchor="middle" font-size="10" style="fill:var(--ink2)">' + a[0] + "</text>"); });
    sats.forEach(function (s) {
      var v = Object.keys(s.cnr || {}).map(function (k) { return s.cnr[k]; }).filter(function (x) { return nb(x) !== null; }), best = v.length ? Math.max.apply(null, v) : 0;
      var op = best ? Math.max(0.3, Math.min(1, (best - 20) / 25)) : 0.3, q = xy(s.az, s.el);
      g.push('<g><circle cx="' + F.f1(q[0]) + '" cy="' + F.f1(q[1]) + '" r="6" fill-opacity="' + op.toFixed(2) + '" style="fill:' + (F.SYS_COL[s.sys] || "var(--mut)") + '"/><text x="' + F.f1(q[0]) + '" y="' + F.f1(q[1] - 8) +
        '" text-anchor="middle" font-size="8" style="fill:var(--ink2)">' + esc(s.sat) + "</text><title>" + esc(s.sat + " : " + Math.round(s.az) + "°, " + Math.round(s.el) + "°" + (best ? ", " + Vigie.nombre(best, lg, 1) + " dB-Hz" : "")) + "</title></g>");
    });
    return '<div style="display:flex;flex-direction:column;gap:6px"><span style="font-size:13px;color:var(--ink2)">' + esc(t.ciel) + ' <span style="color:var(--mut)">' + esc(t.cielMeta(sats.length)) + "</span></span>" +
      '<svg role="img" aria-label="' + esc(t.ciel) + '" viewBox="0 0 ' + S + " " + S + '" style="width:100%;max-width:320px;display:block;margin:4px auto 0">' + g.join("") + "</svg></div>";
  }
  function tableaux(lg, d, p, h) {
    var t = T[lg], now = (d.status && nb(d.status.now_ms)) || Date.now(), der = F.derniers(h), nf = function (v) { return Vigie.nombre(v || 0, lg); };
    var ins = (p.inputs || []).map(function (i, k) {
      return "<tr><td>" + esc((k === (p.active_input || 0) ? "● " : "○ ") + F.etat(lg, i.state)) + sub(i.label + (k > 0 ? " · " + t.secours(k) : "")) + (i.last_error && i.state !== "receiving" ? sub(i.last_error) : "") +
        '</td><td class="m">' + esc(nf(i.frames)) + '</td><td class="m">' + esc(nb(i.last_frame_ms) ? t.ilYa(Math.max(0, Math.round((now - i.last_frame_ms) / 1000))) : "—") + "</td></tr>";
    });
    var outs = (p.outputs || []).map(function (o) {
      return "<tr><td>" + esc(F.etat(lg, o.state)) + sub((o.name ? o.name + " · " : "") + o.label) + (o.last_error && o.state !== "connected" ? sub(o.last_error) : "") + '</td><td class="m">' + esc(nf(o.frames_sent)) + "</td></tr>";
    });
    var types = Object.keys(p.types || {}).sort(function (a, b) { return Number(a) - Number(b); }).map(function (ty) {
      var v = p.types[ty], r = der[ty];
      return '<tr><td>' + esc(ty) + sub(F.nomMessage(lg, ty)) + '</td><td class="m">' + esc(r === undefined ? "—" : Vigie.nombre(r, lg, r >= 10 || r === 0 ? 0 : 1) + "/s") +
        '</td><td class="m">' + esc(nf(v.count)) + '</td><td class="m">' + esc(nb(v.last_ms) ? Math.max(0, Math.round((now - v.last_ms) / 1000)) + " s" : "—") + "</td></tr>";
    });
    var vide = function (n, x) { return '<tr><td colspan="' + n + '" style="color:var(--mut)">' + esc(x) + "</td></tr>"; };
    var tb = function (titre, head, rows) { return '<div style="min-width:0"><p style="margin:0 0 6px;font-size:13px;font-weight:600;color:var(--ink)">' + esc(titre) + "</p>" + F.tbl(head, rows, 260) + "</div>"; };
    return '<div style="display:grid;grid-template-columns:repeat(auto-fit,minmax(260px,1fr));gap:18px;margin-top:18px">' +
      tb(t.entrees, [t.etat, t.nbTrames, t.derniere], ins.length ? ins : [vide(3, t.aucune)]) +
      tb(t.sorties, [t.etat, t.nbTrames], outs.length ? outs : [vide(2, t.aucune)]) +
      tb(t.messages, [t.type, t.debitT, t.nombre, t.ageT], types.length ? types : [vide(4, t.aucunMsg)]) + "</div>" + F.aideMessages(lg);
  }
  function bouton(texte, on, attr) {
    return '<button type="button" aria-pressed="' + (on ? "true" : "false") + '"' + attr + ' style="display:inline-flex;align-items:center;justify-content:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;' +
      "font:600 14px 'IBM Plex Sans',sans-serif;cursor:pointer;background:" + (on ? "var(--p2)" : "transparent") + ";color:var(--ink);border:1px solid " + (on ? "var(--ink2)" : "var(--line)") + '">' + esc(texte) + "</button>";
  }
  function detail(lg, d, rs) {
    var t = T[lg], ft = F.T[lg], on = F.choisi(rs), r = rs.filter(function (x) { return x.k === on; })[0] || rs[0];
    if (!r) { return ""; }
    var p = r.p, h = F.parId(d.page.hist && d.page.hist.chains)[r.id], av = p.autonomous_position;
    var pick = rs.length > 1 ? '<div style="margin-bottom:14px">' + F.rxpick(lg, rs, r.k) + "</div>" : "";
    var choix = '<div role="group" aria-label="' + esc(ft.periode) + '" style="display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin-bottom:14px"><span style="font-size:13px;color:var(--mut)">' +
      esc(ft.periode) + "</span>" + [[60, ft.h1], [360, ft.h6], [1440, ft.h24]].map(function (x) { return bouton(x[1], x[0] === periode, ' data-periode="' + x[0] + '"'); }).join("") + "</div>";
    var auto = av && Array.isArray(av.median_enu_m) && av.median_enu_m.every(function (x) { return nb(x) !== null; })
      ? t.autoTxt(av.median_enu_m.map(function (x) { return Vigie.nombre(x, lg, 2); }).join(" / "), Vigie.nombre(av.n_solutions || 0, lg)) : t.autoAttente;
    return '<section class="p c12" data-ajout="detail">' + F.panelHead("chip", t.detail(r.k + 1, r.nom), t.detailMeta) + pick + choix +
      '<p style="margin:0 0 14px;font-size:13px;color:var(--ink2)">' + esc(t.bilan(p)) + "</p>" +
      '<div style="display:grid;grid-template-columns:repeat(auto-fit,minmax(280px,1fr));gap:18px">' + courbesDetail(lg, h) + nuage(lg, p) + ciel(lg, p) + "</div>" +
      '<p style="margin:14px 0 0;font-size:13px;color:var(--ink2)">' + esc(t.autonome + " · " + auto) + "</p>" + sub(t.autoNote) + tableaux(lg, d, p, h) + "</section>";
  }

  function contenu(lg, d) {
    // Un lien explicite vers un récepteur débranché ne doit pas montrer R1 à sa place.
    var t = T[lg], rs = F.recepteurs(d, /^#r[1-4]$/.test(location.hash));
    F.noterDebit(rs, d);
    // Sans récepteur : « inconnu » ; récepteurs sans aucune mesure ni relevé encore : « vide ». Pas d'état
    // « désactivé » : ces chiffres (relevés en mémoire, /api/flux/history) ne dépendent d'aucun réglage.
    var hist = F.parId(d.page.hist && d.page.hist.chains);
    // Un relevé à 0 octet/s sans satellite n'est pas une mesure.
    var rien = rs.length && !rs.some(function (r) { var h = hist[r.id]; return F.mesure(r.p) || (h && (h.in_bps || []).some(function (v) { return (nb(v) || 0) > 0; })); });
    var cartes = !rs.length ? F.bloc(lg, "inconnu", "flux", t.titre, F.vide(lg, "inconnu", { raison: t.aucun, href: "flux-detail.html" }), "c12")
      : rien ? F.bloc(lg, "vide", "flux", t.titre, F.vide(lg, "vide", { quand: t.rien }), "c12")
        : rs.map(function (r) { return carte(lg, d, r); }).join("");
    var aj = detail(lg, d, rs);
    return F.pageHead(t.titre, t.intro) + '<div class="g">' + cartes + "</div>" + (aj ? "\n<!-- vigie:ajouts -->\n" + '<div class="g">' + aj + "</div>" : "");
  }
  var outils = null, viserDetail = true;
  function brancher(main, d, o) {
    outils = o;
    if (viserDetail && /^#r[1-4]$/.test(location.hash)) {
      var detail = main.querySelector('[data-ajout="detail"]');
      if (detail) {
        viserDetail = false;
        detail.tabIndex = -1;
        detail.focus({ preventScroll: true });
        detail.scrollIntoView({ block: "start" });
      }
    }
    main.querySelectorAll("[data-periode]").forEach(function (b) {
      b.addEventListener("click", function () { periode = Number(b.getAttribute("data-periode")); o.rafraichir(); });
    });
    main.querySelectorAll("[data-reessayer]").forEach(function (a) { a.addEventListener("click", function (ev) { ev.preventDefault(); o.rafraichir(); }); });
  }
  window.addEventListener("hashchange", function () { viserDetail = true; if (outils) { outils.rendre(); } });

  Vigie.page({ onglet: "flux.html", sous: "flux-detail.html", titre: { fr: "Flux", en: "Streams" }, intervalle: 5000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

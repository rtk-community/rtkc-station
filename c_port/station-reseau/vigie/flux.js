// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Flux », sous-onglet « Comparaison » (flux.html).
// Design : dessin flux.html (generateur/pages.py, flux) et ses états sans donnée
// (flux-etats-vides.html). Sources : /api/status (chaînes, ciel, sorties, latence, types de
// messages), /api/vigie (noms, points de montage, mode), /api/vigie/24h (signal moyen par 5 min),
// /api/flux/report?hours=24 (disponibilité, latence, qualité du signal), /api/flux/history
// (messages par seconde, courbes de la période choisie), /api/flux/compteurs (trames perdues sur 24
// h), /api/pilier (contrôle de position). Fonctions de l'ancien écran
// (crates/station-core/src/ui/flux.js, compare, pilier, render) sans place dans le dessin : après
// <!-- vigie:ajouts --> (comparaison détaillée, courbes de la période 1 h / 6 h / 24 h, contrôle de
// position de l'antenne, contrôle croisé, récepteurs débranchés).
/* global Vigie, VigieFlux */
(function () {
  "use strict";
  var F = VigieFlux, esc = Vigie.esc, nb = F.nb;
  var SEUIL_CN0 = 35, BAISSE_CN0 = 2; // dB-Hz (mêmes règles que l'accueil)
  var periode = 60; // minutes des courbes ajoutées (1 h, 6 h, 24 h), comme l'ancien écran

  var T = {
    fr: {
      titre: "Comparaison des récepteurs",
      intro: function (n) {
        return n > 1 ? "Les " + n + " récepteurs côte à côte sur les dernières 24 heures. Utile pour voir si un défaut vient d'une antenne ou de tout le site."
          : "Le récepteur sur les dernières 24 heures. Avec un deuxième récepteur, cette page les compare côte à côte.";
      },
      sig: "Signal moyen", sigMeta: "dB-Hz, un point toutes les 5 min",
      sigAria: function (n) { return "Signal moyen " + (n > 1 ? "des " + n + " récepteurs" : "du récepteur") + " sur 24 heures"; },
      sigVide: "La courbe du signal moyen apparaîtra ici après les 5 premières minutes de mesures.",
      sigInconnu: "Les récepteurs ne donnent pas la force du signal.",
      seul: function (k, nom, h) { return "Seul le récepteur " + k + " baisse depuis " + h + " : l'antenne du récepteur " + k + " (" + nom + ") est en cause, pas le site."; },
      tous: function (n, h) { return "Les " + n + " récepteurs baissent ensemble depuis " + h + " : la cause est commune au site (ciel, météo, brouillage), pas une antenne."; },
      certains: function (ks, h) { return "Les récepteurs " + ks.join(", ") + " baissent depuis " + h + " ; les autres gardent leur signal."; },
      unBaisse: function (h) { return "Le signal baisse depuis " + h + " (plus de " + BAISSE_CN0 + " dB-Hz sous sa médiane des 24 heures)."; },
      aucuneBaisse: function (n) { return n > 1 ? "Aucun récepteur ne baisse en ce moment (moins de " + BAISSE_CN0 + " dB-Hz sous sa médiane des 24 heures)." : "Pas de baisse du signal en ce moment (moins de " + BAISSE_CN0 + " dB-Hz sous sa médiane des 24 heures)."; },
      chiffres: "Chiffres du moment", mesure: "Mesure",
      satU: "Satellites avec signal reçu", sigM: "Signal moyen", debit: "Débit envoyé", age: "Âge des corrections", dispo: "Disponibilité 24 h",
      perdues: "Trames perdues 24 h", rovers: "Rovers servis", depuis: function (h) { return " depuis " + h; },
      chiffresInconnu: "Aucun récepteur ne répond.",
      chiffresVide: "Les chiffres de chaque récepteur apparaîtront ici dès les premières mesures.",
      rtcm: "Messages RTCM envoyés", rtcmMeta: "fréquence par récepteur", type: "Type", contenu: "Contenu",
      rtcmVide: "Les messages envoyés aux rovers apparaîtront ici dès le premier message envoyé.",
      rtcmInconnu: "Le compteur des messages n'est pas lisible.",
      // ajouts
      detail: "Comparaison détaillée", detailMeta: "en ce moment et sur 24 heures",
      flux: "Flux", fluxAide: "entrée du récepteur, sorties", sorties: function (u, n) { return n ? u + " sortie(s) en service sur " + n : "aucune sortie"; },
      suivis: "Satellites suivis", cn0: "C/N0 moyen", cn0Aide: "force du signal, dB-Hz",
      sauts: "Sauts de cycle", sautsAide: "pour 1 000 mesures, dernier quart d'heure", premiere: "premier quart d'heure pas encore fini",
      latence: "Latence", latenceAide: "retard du flux, ms", p5095: function (a, b) { return "24 h : médiane " + a + " ms, 95 % sous " + b + " ms"; },
      dispoAide: "depuis 24 h au plus", coupures: function (n) { return n ? n + " coupure(s) de plus de 30 s" : "aucune coupure de plus de 30 s"; },
      position: "Position", posSrc: { declared: "déclarée", injected: "émise par la station", receiver: "du récepteur" }, posAbsente: "absente",
      ecart: "Écart de position", ecartAide: "par rapport à la position déclarée", pilierDe: function (r) { return "mesuré depuis " + r + " (RTK)"; },
      autonome: "calcul autonome de la station, précision métrique", reglerPilier: "réglez « Contrôle de position » (Réglages)",
      est: "est", nord: "nord", haut: "haut",
      evol: "Évolution", evolMeta: "relevés toutes les 10 s", evolVide: "Pas encore de relevé sur cette période.",
      courbeSats: "Satellites suivis, toutes constellations", courbeCn0: "C/N0 moyen (dB-Hz, au-dessus de 15°)", courbeLat: "Latence (ms)",
      pilier: "Contrôle de position de l'antenne", rx: "Récepteur", etat: "État", fixees: "Fixées", median: "Écart médian à la position déclarée",
      derniere: "Dernière solution", brusque: "Mouvement brusque", jamais: "jamais",
      pilEtats: { waiting: "en attente des flux", converging: "convergence", ok: "à sa place", drift: "écart durable", moved: "mouvement brusque" },
      pilNote: function (m) { return "Ligne de base RTK calculée par la station chaque seconde ; médiane sur " + m + " min. Mouvement brusque : plus de 3 cm d'un coup ; écart durable : plus de 1,5 cm en plan ou 2,5 cm en hauteur."; },
      croise: "Contrôle croisé des récepteurs", croiseAide: "Deux récepteurs sur la même antenne doivent voir les mêmes satellites, avec un signal proche.",
      debranches: function (n, ids) { return (n === 1 ? "1 récepteur débranché masqué" : n + " récepteurs débranchés masqués") + " : " + ids; },
      montrer: "Afficher les récepteurs débranchés"
    },
    en: {
      titre: "Receiver comparison",
      intro: function (n) {
        return n > 1 ? "The " + n + " receivers side by side over the last 24 hours. Useful to tell whether a fault comes from one antenna or the whole site."
          : "The receiver over the last 24 hours. With a second receiver, this page compares them side by side.";
      },
      sig: "Average signal", sigMeta: "dB-Hz, one point every 5 min",
      sigAria: function (n) { return "Average signal of " + (n > 1 ? "the " + n + " receivers" : "the receiver") + " over 24 hours"; },
      sigVide: "The average signal curve will appear here after the first 5 minutes of measurements.",
      sigInconnu: "The receivers do not give the signal strength.",
      seul: function (k, nom, h) { return "Only receiver " + k + " has been dropping since " + h + ": the antenna of receiver " + k + " (" + nom + ") is the cause, not the site."; },
      tous: function (n, h) { return "All " + n + " receivers have been dropping together since " + h + ": the cause is shared by the site (sky, weather, jamming), not one antenna."; },
      certains: function (ks, h) { return "Receivers " + ks.join(", ") + " have been dropping since " + h + "; the others keep their signal."; },
      unBaisse: function (h) { return "The signal has been dropping since " + h + " (more than " + BAISSE_CN0 + " dB-Hz below its 24-hour median)."; },
      aucuneBaisse: function (n) { return n > 1 ? "No receiver is dropping right now (less than " + BAISSE_CN0 + " dB-Hz below its 24-hour median)." : "No signal drop right now (less than " + BAISSE_CN0 + " dB-Hz below its 24-hour median)."; },
      chiffres: "Current figures", mesure: "Figure",
      satU: "Satellites with signal received", sigM: "Average signal", debit: "Data sent", age: "Correction age", dispo: "24 h availability",
      perdues: "Lost frames 24 h", rovers: "Rovers served", depuis: function (h) { return " since " + h; },
      chiffresInconnu: "No receiver answers.",
      chiffresVide: "The figures of each receiver will appear here as soon as the first measurements arrive.",
      rtcm: "RTCM messages sent", rtcmMeta: "rate per receiver", type: "Type", contenu: "Content",
      rtcmVide: "The messages sent to rovers will appear here as soon as the first message is sent.",
      rtcmInconnu: "The message counter cannot be read.",
      detail: "Detailed comparison", detailMeta: "right now and over 24 hours",
      flux: "Stream", fluxAide: "receiver input, outputs", sorties: function (u, n) { return n ? u + " of " + n + " output(s) running" : "no output"; },
      suivis: "Satellites tracked", cn0: "Mean C/N0", cn0Aide: "signal strength, dB-Hz",
      sauts: "Cycle slips", sautsAide: "per 1,000 measurements, last quarter hour", premiere: "first quarter hour not over yet",
      latence: "Latency", latenceAide: "stream delay, ms", p5095: function (a, b) { return "24 h: median " + a + " ms, 95% under " + b + " ms"; },
      dispoAide: "over 24 h at most", coupures: function (n) { return n ? n + " outage(s) over 30 s" : "no outage over 30 s"; },
      position: "Position", posSrc: { declared: "declared", injected: "sent by the station", receiver: "from the receiver" }, posAbsente: "missing",
      ecart: "Position offset", ecartAide: "from the declared position", pilierDe: function (r) { return "measured from " + r + " (RTK)"; },
      autonome: "station's own computation, metre-level", reglerPilier: "set up « Position check » (Settings)",
      est: "east", nord: "north", haut: "up",
      evol: "Trend", evolMeta: "readings every 10 s", evolVide: "No reading yet over this period.",
      courbeSats: "Satellites tracked, all constellations", courbeCn0: "Mean C/N0 (dB-Hz, above 15°)", courbeLat: "Latency (ms)",
      pilier: "Antenna position check", rx: "Receiver", etat: "State", fixees: "Fixed", median: "Median offset from the declared position",
      derniere: "Last solution", brusque: "Sudden move", jamais: "never",
      pilEtats: { waiting: "waiting for streams", converging: "converging", ok: "in place", drift: "lasting offset", moved: "sudden move" },
      pilNote: function (m) { return "RTK baseline computed by the station every second; median over " + m + " min. Sudden move: more than 3 cm at once; lasting offset: more than 1.5 cm horizontally or 2.5 cm vertically."; },
      croise: "Receiver cross-check", croiseAide: "Two receivers on the same antenna should see the same satellites, with a similar signal.",
      debranches: function (n, ids) { return (n === 1 ? "1 unplugged receiver hidden" : n + " unplugged receivers hidden") + ": " + ids; },
      montrer: "Show unplugged receivers"
    }
  };

  function lire(api, c) { return api(c).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); }
  function charger(api) {
    return Promise.all([lire(api, "/api/vigie/24h"), lire(api, "/api/flux/report?hours=24"), lire(api, "/api/flux/history?minutes=" + periode + "&points=240"),
      lire(api, "/api/flux/compteurs"), lire(api, "/api/pilier")])
      .then(function (r) { return { j24: r[0], rep: r[1], hist: r[2], cpt: r[3], pil: r[4] }; });
  }

  function median(v) { var s = v.slice().sort(function (a, b) { return a - b; }); return s.length ? (s.length % 2 ? s[(s.length - 1) / 2] : (s[s.length / 2 - 1] + s[s.length / 2]) / 2) : null; }
  // Baisse du signal d'une chaîne : la dernière heure (12 points) passe de BAISSE_CN0 sous la médiane
  // des 24 heures ; « depuis » : début de la suite de points sous ce niveau.
  function baisse(pts) {
    var v = pts.filter(function (p) { return p[1] !== null; });
    if (v.length < 13) { return null; }
    var m = median(v.map(function (p) { return p[1]; })), der = v.slice(-12), moy = der.reduce(function (s, p) { return s + p[1]; }, 0) / der.length;
    if (moy > m - BAISSE_CN0) { return null; }
    var i = v.length - 1;
    while (i > 0 && v[i - 1][1] < m - BAISSE_CN0 / 2) { i--; }
    return v[i][0];
  }

  function signalBloc(lg, d, rs) {
    var t = T[lg], pg = d.page, j = pg.j24, now = Date.now();
    var head = function (b) { return F.card("flux", t.sig, t.sigMeta, b, "c12"); };
    var sans = function (genre, b) { return F.bloc(lg, genre, "flux", t.sig, b, "c12"); };
    if (j && j.enabled === false) { return { html: sans("off", F.videHisto(lg)) }; }
    var pts = (j && Array.isArray(j.points)) ? j.points : [];
    var series = rs.map(function (r) {
      return { r: r, nom: F.T[lg].rx(r.k, r.nom), col: r.col, tiret: r.tiret,
        pts: pts.filter(function (p) { return p.chain === r.id; }).sort(function (a, b) { return a.t - b.t; }).map(function (p) { return [p.t, nb(p.cn0)]; }) };
    });
    if (!series.some(function (s) { return s.pts.length; })) { return { html: sans("vide", F.vide(lg, "vide", { quand: t.sigVide })) }; }
    var vals = [];
    series.forEach(function (s) { s.pts.forEach(function (p) { if (p[1] !== null) { vals.push(p[1]); } }); });
    if (!vals.length) { return { html: sans("inconnu", F.vide(lg, "inconnu", { raison: t.sigInconnu, href: "flux.html" })) }; }
    var b = F.bornes(vals, 6);
    var bas = {}, ks = [], debut = null;
    series.forEach(function (s) { var x = baisse(s.pts); if (x !== null) { bas[s.r.id] = x; ks.push(s.r.k + 1); debut = debut === null || x < debut ? x : debut; } });
    var note;
    if (rs.length < 2) { note = ks.length ? t.unBaisse(F.hm(debut)) : t.aucuneBaisse(1); }
    else if (!ks.length) { note = t.aucuneBaisse(rs.length); }
    else if (ks.length === rs.length) { note = t.tous(rs.length, F.hm(debut)); }
    else if (ks.length === 1) { var r1 = rs.filter(function (r) { return r.k + 1 === ks[0]; })[0]; note = t.seul(ks[0], r1.nom, F.hm(debut)); }
    else { note = t.certains(ks, F.hm(debut)); }
    var corps = F.courbes({ H: 220, lo: b.lo, hi: b.hi, debut: now - 86400000, fin: now, trou: 900000, aria: t.sigAria(rs.length), variante: "flux",
      series: series, ylab: [String(b.hi), String(b.mid), String(b.lo)], xlab: F.axe24(lg, now) }) +
      '\n<p style="margin:12px 0 0;font-size:13px;color:var(--ink2)">' + esc(note) + "</p>";
    return { html: head(corps), bas: bas };
  }

  function chiffres(lg, d, rs, bas) {
    var t = T[lg], pg = d.page, rep = F.parId(pg.rep && pg.rep.chains), cpt = F.parId(pg.cpt && pg.cpt.chains);
    if (!rs.length) { return F.bloc(lg, "inconnu", "liste", t.chiffres, F.vide(lg, "inconnu", { raison: t.chiffresInconnu, href: "flux.html" }), "c7"); }
    // Récepteurs connus, aucune mesure encore (rien reçu, aucun satellite) : « vide ».
    if (!rs.some(function (r) { return F.mesure(r.p); })) { return F.bloc(lg, "vide", "liste", t.chiffres, F.vide(lg, "vide", { quand: t.chiffresVide }), "c7"); }
    var head = [t.mesure].concat(rs.map(function (r) { return F.T[lg].rx(r.k, r.nom); }));
    var ligne = function (label, f) {
      return "<tr><td>" + esc(label) + "</td>" + rs.map(function (r) { var c = f(r); return '<td class="m"' + (c.warn ? ' style="color:var(--warnt)"' : "") + ">" + esc(c.v) + "</td>"; }).join("") + "</tr>";
    };
    var rows = [
      ligne(t.satU, function (r) { return { v: F.utilises(r.p) + " / " + (r.p.sky || []).length }; }),
      ligne(t.sigM, function (r) { var s = F.signalMoyen(r.p); return { v: s === null ? "—" : Vigie.nombre(Math.round(s), lg) + " dB-Hz", warn: s !== null && (s < SEUIL_CN0 || bas[r.id] !== undefined) }; }),
      ligne(t.debit, function (r) { var b = F.debit(r.id); return { v: b === null ? "—" : Vigie.nombre(b * 8 / 1000, lg, 1) + " " + F.T[lg].kbs }; }),
      ligne(t.age, function (r) { var l = nb(r.p.obs && r.p.obs.latency_ms); return { v: l === null ? "—" : Vigie.nombre(l / 1000, lg, 1) + " s" }; }),
      ligne(t.dispo, function (r) { var x = rep[r.id]; return { v: x && nb(x.availability_pct) !== null ? Vigie.nombre(x.availability_pct, lg, 2) + " %" : "—" }; }),
      ligne(t.perdues, function (r) {
        var x = cpt[r.id];
        if (!x || nb(x.lost_24h) === null) { return { v: "—" }; }
        var court = nb(x.since_ms) !== null && Date.now() - x.since_ms < 86400000;
        return { v: Vigie.nombre(x.lost_24h, lg) + (court ? t.depuis(F.hm(x.since_ms)) : "") };
      }),
      ligne(t.rovers, function (r) { return { v: Vigie.nombre(F.rovers(r.p), lg) }; })
    ];
    return F.card("chip", t.chiffres, "", F.tbl(head, rows, 460), "c7");
  }

  function messages(lg, d, rs) {
    var t = T[lg], pg = d.page, hist = F.parId(pg.hist && pg.hist.chains), types = {};
    rs.forEach(function (r) { Object.keys(r.p.types || {}).forEach(function (ty) { types[ty] = 1; }); });
    var liste = Object.keys(types).sort(function (a, b) { return Number(a) - Number(b); });
    var diffuse = rs.some(function (r) {
      return F.diffusions(r.p).some(function (x) { return F.ACTIVES[x.state] && x.bytes_sent > 0; });
    });
    var titre = diffuse ? t.rtcm : lg === "fr" ? "Messages reçus du récepteur" : "Messages received from the receiver";
    if (!liste.length) {
      var sans = rs.length && rs.every(function (r) { return !F.diffusions(r.p).length; });
      return sans ? F.bloc(lg, "off", "cast", titre, F.vide(lg, "off", { reglage: F.T[lg].diffusion, ou: F.T[lg].rx1, href: "reglages.html" }), "c5")
        : F.bloc(lg, "vide", "cast", titre, F.vide(lg, "vide", { quand: diffuse ? t.rtcmVide : lg === "fr" ? "Les messages apparaîtront dès leur réception." : "Messages appear as soon as they are received." }), "c5");
    }
    // Messages envoyés, mais leur compteur par seconde (/api/flux/history) n'a pas pu être lu : « inconnu ».
    if (!pg.hist) { return F.bloc(lg, "inconnu", "cast", titre, F.vide(lg, "inconnu", { raison: t.rtcmInconnu, href: "flux.html" }), "c5"); }
    var taux = {};
    rs.forEach(function (r) { taux[r.id] = F.derniers(hist[r.id]); });
    var rows = liste.map(function (ty) {
      return '<tr><td class="m">' + esc(ty) + "</td><td>" + esc(F.nomMessage(lg, ty)) + "</td>" + rs.map(function (r) {
        var v = r.p.types && r.p.types[ty] ? taux[r.id][ty] : undefined;
        var txt = v === undefined ? (r.p.types && r.p.types[ty] ? "—" : diffuse ? F.T[lg].nonEnvoye : "—")
          : Vigie.nombre(v, lg, v >= 0.95 || v === 0 ? 0 : 1) + " " + F.T[lg].hz;
        return '<td class="m">' + esc(txt) + "</td>";
      }).join("") + "</tr>";
    });
    return F.card("cast", titre, t.rtcmMeta, F.tbl([t.type, t.contenu].concat(rs.map(function (r) { return String(r.k + 1); })), rows, 520), "c5");
  }

  // ---- ajouts (fonctions de l'ancien écran)
  function cm(v) { return v === null || v === undefined ? "—" : (v >= 0 ? "+" : "−") + Math.abs(v * 100).toFixed(1); }
  function sub(x) { return '<div style="font-size:12px;color:var(--mut)">' + esc(x) + "</div>"; }
  function detaillee(lg, d, rs) {
    var t = T[lg], pg = d.page, rep = F.parId(pg.rep && pg.rep.chains), pil = F.parId(pg.pil && pg.pil.chains);
    var ligne = function (label, aide, f) {
      return "<tr><td>" + esc(label) + (aide ? sub(aide) : "") + "</td>" + rs.map(function (r) { return "<td>" + f(r) + "</td>"; }).join("") + "</tr>";
    };
    var nf = function (v, dec) { return v === null || v === undefined ? "—" : Vigie.nombre(v, lg, dec); };
    var rows = [
      ligne(t.flux, t.fluxAide, function (r) {
        var p = r.p, e = (p.inputs || [])[p.active_input || 0] || (p.inputs || [])[0], outs = F.diffusions(p).concat((p.outputs || []).filter(function (o) { return (o.kind === "file" || o.kind === "rinex") && o.state !== "disabled"; }));
        var up = outs.filter(function (o) { return F.ACTIVES[o.state]; }).length;
        return esc(e ? F.etat(lg, e.state) : "—") + sub(t.sorties(up, outs.length));
      }),
      ligne(t.suivis, "", function (r) {
        var o = (r.p.obs && r.p.obs.satellites) || {}, tot = Object.keys(o).reduce(function (s, k) { return s + (nb(o[k]) || 0); }, 0);
        return esc(nf(tot, 0)) + sub(F.ORDRE_SYS.filter(function (k) { return o[k] !== undefined; }).map(function (k) { return F.NOM_SYS[k] + " " + o[k]; }).join(" · ") || "—");
      }),
      ligne(t.cn0, t.cn0Aide, function (r) {
        var v = [];
        (r.p.sky || []).forEach(function (s) { Object.keys(s.cnr || {}).forEach(function (k) { if (nb(s.cnr[k]) !== null) { v.push(s.cnr[k]); } }); });
        return esc(v.length ? nf(v.reduce(function (a, b) { return a + b; }, 0) / v.length, 1) : "—");
      }),
      ligne(t.sauts, t.sautsAide, function (r) {
        var sg = rep[r.id] && rep[r.id].signal && rep[r.id].signal.last;
        return sg && nb(sg.slips_per_1000) !== null ? esc(nf(sg.slips_per_1000, 1)) : "—" + sub(t.premiere);
      }),
      ligne(t.latence, t.latenceAide, function (r) {
        var l = nb(r.p.obs && r.p.obs.latency_ms), x = rep[r.id] && rep[r.id].latency_ms;
        return esc(l === null ? "—" : nf(l, 0)) + (x && nb(x.p50) !== null ? sub(t.p5095(nf(x.p50, 0), nf(x.p95, 0))) : "");
      }),
      ligne(t.dispo, t.dispoAide, function (r) {
        var x = rep[r.id];
        return x ? esc(nf(x.availability_pct, 1) + " %") + sub(t.coupures((x.gaps || []).length)) : "—";
      }),
      ligne(t.position, "", function (r) { return esc(t.posSrc[r.p.obs && r.p.obs.position_source] || t.posAbsente); }),
      ligne(t.ecart, t.ecartAide, function (r) {
        var c = pil[r.id], av = r.p.autonomous_position;
        if (c && Array.isArray(c.median_enu_m)) {
          return esc(t.est + " " + cm(c.median_enu_m[0]) + " · " + t.nord + " " + cm(c.median_enu_m[1]) + " · " + t.haut + " " + cm(c.median_enu_m[2]) + " cm") + sub(t.pilierDe(c.reference || "—"));
        }
        if (av && Array.isArray(av.median_enu_m) && av.median_enu_m.every(function (x) { return nb(x) !== null; })) {
          return esc(t.est + " " + nf(av.median_enu_m[0], 2) + " · " + t.nord + " " + nf(av.median_enu_m[1], 2) + " · " + t.haut + " " + nf(av.median_enu_m[2], 2) + " m") + sub(t.autonome);
        }
        return "—" + sub(t.reglerPilier);
      })
    ];
    var head = "<tr><th>" + esc(T[lg].mesure) + "</th>" + rs.map(function (r) { return "<th>" + esc(F.T[lg].rx(r.k, r.nom)) + "</th>"; }).join("") + "</tr>";
    return '<section class="p c12" data-ajout="comparaison">' + F.panelHead("chip", t.detail, t.detailMeta) +
      '<div class="tbl"><table style="min-width:520px"><thead>' + head + "</thead><tbody>" + rows.join("") + "</tbody></table></div></section>";
  }
  function bouton(texte, on, attr) {
    return '<button type="button" aria-pressed="' + (on ? "true" : "false") + '"' + attr + ' style="display:inline-flex;align-items:center;justify-content:center;gap:8px;min-height:44px;padding:0 18px;border-radius:10px;' +
      "font:600 14px 'IBM Plex Sans',sans-serif;cursor:pointer;background:" + (on ? "var(--p2)" : "transparent") + ";color:var(--ink);border:1px solid " + (on ? "var(--ink2)" : "var(--line)") + '">' + esc(texte) + "</button>";
  }
  function evolution(lg, d, rs) {
    var t = T[lg], ft = F.T[lg], h = F.parId(d.page.hist && d.page.hist.chains), now = Date.now(), debut = now - periode * 60000;
    var choix = '<div role="group" aria-label="' + esc(ft.periode) + '" style="display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin-bottom:14px"><span style="font-size:13px;color:var(--mut)">' +
      esc(ft.periode) + "</span>" + [[60, ft.h1], [360, ft.h6], [1440, ft.h24]].map(function (p) { return bouton(p[1], p[0] === periode, ' data-periode="' + p[0] + '"'); }).join("") + "</div>";
    var serie = function (f) {
      return rs.map(function (r) {
        var c = h[r.id], pts = [];
        if (c && Array.isArray(c.t)) { c.t.forEach(function (tt, i) { pts.push([tt, f(c, i)]); }); }
        return { nom: ft.rx(r.k, r.nom), col: r.col, tiret: r.tiret, pts: pts };
      });
    };
    var moy = function (o, i) { var v = Object.keys(o || {}).map(function (k) { return o[k][i]; }).filter(function (x) { return nb(x) !== null; }); return v.length ? v.reduce(function (a, b) { return a + b; }, 0) / v.length : null; };
    var somme = function (o, i) { var v = Object.keys(o || {}).map(function (k) { return o[k][i]; }).filter(function (x) { return nb(x) !== null; }); return v.length ? v.reduce(function (a, b) { return a + b; }, 0) : null; };
    var bloc = function (titre, s) {
      var vals = [];
      s.forEach(function (x) { x.pts.forEach(function (p) { if (p[1] !== null) { vals.push(p[1]); } }); });
      var b = F.bornes(vals, 2);
      var lab = [F.hm(debut), F.hm(debut + (now - debut) / 2), F.hm(now)];
      return '<div style="display:flex;flex-direction:column;gap:6px;min-width:0"><span style="font-size:13px;color:var(--ink2)">' + esc(titre) + "</span>" +
        (b ? F.courbes({ H: 140, lo: b.lo, hi: b.hi, debut: debut, fin: now, trou: 30000, aria: titre, variante: "ligne", series: s, ylab: [String(b.hi), String(b.mid), String(b.lo)], xlab: lab })
          : '<p style="margin:0;font-size:13px;color:var(--mut)">' + esc(t.evolVide) + "</p>") + "</div>";
    };
    return '<section class="p c12" data-ajout="evolution">' + F.panelHead("flux", t.evol, t.evolMeta) + choix +
      '<div style="display:flex;flex-direction:column;gap:18px">' + bloc(t.courbeSats, serie(function (c, i) { return somme(c.sats, i); })) +
      bloc(t.courbeCn0, serie(function (c, i) { return moy(c.cn0, i); })) + bloc(t.courbeLat, serie(function (c, i) { return nb((c.latency_ms || [])[i]); })) + "</div></section>";
  }
  function pilier(lg, d) {
    var t = T[lg], pil = d.page.pil, cs = (pil && pil.chains) || [];
    if (!cs.length) { return ""; }
    var enu = function (e) { return e ? t.est + " " + cm(e[0]) + " · " + t.nord + " " + cm(e[1]) + " · " + t.haut + " " + cm(e[2]) + " cm" : "—"; };
    var rows = cs.map(function (c) {
      var l = c.last || {};
      return "<tr><td>" + esc(c.id) + sub(t.pilierDe(c.reference || "—")) + "</td><td>" + esc(t.pilEtats[c.state] || c.state || "—") + (c.note ? sub(c.note) : "") + '</td><td class="m">' +
        esc(nb(c.fixed_pct) === null ? "—" : Vigie.nombre(c.fixed_pct, lg, 1) + " %") + "</td><td>" + esc(enu(c.median_enu_m)) + "</td><td>" + esc(enu(l.enu_m)) + "</td><td>" +
        esc(nb(c.last_jump_ms) !== null ? new Date(c.last_jump_ms).toLocaleString(lg === "en" ? "en-GB" : "fr-FR") : t.jamais) + "</td></tr>";
    });
    var m = Math.round((nb(cs[0].window_s) || 600) / 60);
    return '<section class="p c12" data-ajout="pilier">' + F.panelHead("pin", t.pilier, "") + F.tbl([t.rx, t.etat, t.fixees, t.median, t.derniere, t.brusque], rows, 640) +
      '<p style="margin:12px 0 0;font-size:13px;color:var(--mut)">' + esc(t.pilNote(m)) + "</p></section>";
  }
  function croise(lg, d) {
    var t = T[lg], cc = (d.status && d.status.crosscheck) || [];
    if (!cc.length) { return ""; }
    return '<section class="p c12" data-ajout="croise">' + F.panelHead("warn", t.croise, String(cc.length)) +
      '<div style="display:flex;flex-direction:column;gap:8px">' + cc.map(function (f) { return '<p style="margin:0;font-size:14px;color:var(--ink)">' + esc(f.message || "") + "</p>"; }).join("") + "</div>" +
      '<p style="margin:12px 0 0;font-size:13px;color:var(--mut)">' + esc(t.croiseAide) + "</p></section>";
  }
  function debranches(lg, d) {
    var t = T[lg], tous = F.recepteurs(d, true), off = tous.filter(function (r) { return r.debranche; });
    if (!off.length || tous.length < 2) { return ""; }
    var on = F.montrerDebranches();
    return '<section class="p c12" data-ajout="debranches"><label style="display:flex;align-items:center;gap:10px;font-size:14px;color:var(--ink2)"><input type="checkbox" data-debranches' +
      (on ? " checked" : "") + ">" + esc(t.montrer) + "</label>" + (on ? "" : '<p style="margin:8px 0 0;font-size:13px;color:var(--mut)">' + esc(t.debranches(off.length, off.map(function (r) { return r.id; }).join(", "))) + "</p>") + "</section>";
  }

  function contenu(lg, d) {
    var t = T[lg], rs = F.recepteurs(d);
    F.noterDebit(rs, d);
    var s = signalBloc(lg, d, rs);
    var aj = detaillee(lg, d, rs) + evolution(lg, d, rs) + pilier(lg, d) + croise(lg, d) + debranches(lg, d);
    return F.pageHead(t.titre, t.intro(rs.length)) + '<div class="g">' + s.html + chiffres(lg, d, rs, s.bas || {}) + messages(lg, d, rs) + "</div>" +
      (aj ? "\n<!-- vigie:ajouts -->\n" + '<div class="g">' + aj + "</div>" : "");
  }

  function brancher(main, d, o) {
    main.querySelectorAll("[data-periode]").forEach(function (b) {
      b.addEventListener("click", function () { periode = Number(b.getAttribute("data-periode")); o.rafraichir(); });
    });
    var c = main.querySelector("[data-debranches]");
    if (c) { c.addEventListener("change", function () { F.montrerDebranches(c.checked); o.rendre(); }); }
    main.querySelectorAll("[data-reessayer]").forEach(function (a) { a.addEventListener("click", function (ev) { ev.preventDefault(); o.rafraichir(); }); });
  }

  Vigie.page({ onglet: "flux.html", sous: "flux.html", titre: { fr: "Flux", en: "Streams" }, intervalle: 5000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

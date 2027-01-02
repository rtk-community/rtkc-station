// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « Flux », sous-onglet « Disponibilité » (flux-dispo.html).
// Design : dessin flux-dispo.html (generateur/subpages.py, flux_dispo) et ses états sans donnée
// (flux-etats-vides.html). Sources : /api/flux/disponibilite?days=30 (part du temps où le flux du
// récepteur arrivait, jour par jour), /api/flux/coupures?days=30 (coupures de plus de 30 s, avec leur
// cause connue de la Station : flux du récepteur interrompu, ou Station arrêtée),
// /api/flux/report?hours=24 (bandes des dernières 24 heures de l'ancien écran, après <!--
// vigie:ajouts -->). La Station ne connaît pas la cause extérieure d'une coupure (courant, Internet,
// câble) : elle dit ce qu'elle a vu, sans l'inventer.
/* global Vigie, VigieFlux */
(function () {
  "use strict";
  var F = VigieFlux, esc = Vigie.esc, nb = F.nb;
  var OBJECTIF = 99.5, JOURS = 30, ENSEMBLE_MS = 60000; // coupures « Tous » : même cause, débuts à moins d'une minute
  var MOIS = { fr: ["janv.", "févr.", "mars", "avr.", "mai", "juin", "juil.", "août", "sept.", "oct.", "nov.", "déc."],
    en: ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"] };

  var T = {
    fr: {
      titre: "Disponibilité", intro: function (n) { return n > 1 ? "Part du temps où chaque récepteur a diffusé, jour par jour, sur 30 jours." : "Part du temps où le récepteur a diffusé, jour par jour, sur 30 jours."; },
      dispo30: "Disponibilité sur 30 jours", objectif: "objectif 99,5 %", depuis: function (j) { return " · mesurée depuis le " + j; }, coupures: "Coupures", totale: function (d) { return "durée totale " + d; },
      longue: "Plus longue coupure", aucune: "aucune", aucuneX: "aucune coupure de plus de 30 s",
      cal: "30 derniers jours", calMeta: "une case par jour UTC", parJour: "Détail par jour", sans: "aucune mesure ce jour", joursUtc: "Jours UTC.",
      jour: function (n, v, d) { return n === 0 ? "aucune coupure" : (v ? "au moins " : "") + n + (n > 1 ? " coupures" : " coupure") + (d ? ", " + d + " au total" : ""); },
      enCoursJour: function (n, v, d) { return (n === 0 ? "aucune coupure terminée" : (v ? "au moins " : "") + n + (n > 1 ? " coupures terminées" : " coupure terminée")) + (d ? ", " + d + " sans diffusion" : ""); },
      uneEnCours: "une coupure en cours", auMoins: function (x) { return "au moins " + x; }, environ: function (x) { return "environ " + x; }, detaillees: "parmi les coupures détaillées",
      leg: ["99,5 % et plus", "de 97 à 99,5 %", "moins de 97 %"],
      calVide: "Les cases se remplissent jour après jour, à partir des premières minutes de mesures.",
      listeMeta: "30 jours", debut: "Début", duree: "Durée", rx: "Récepteur", cause: "Cause", tous: "Tous",
      causes: { reception: "Flux du récepteur interrompu", station: "Station arrêtée (programme ou machine)" }, enCours: "en cours",
      listeVide: "Aucune coupure de plus de 30 s sur 30 jours.",
      listeRien: "La liste des coupures apparaîtra ici à la fin du premier jour de mesures.",
      // ajout
      bilan: "Coupures mesurées par récepteur", nombre: "Nombre", dureeCumulee: "Durée cumulée",
      bilanPeriode: function (n) { return n + (n === 1 ? " jour" : " jours"); },
      bilanVide: "Le bilan apparaît avec les premières mesures de disponibilité.",
      bilanInfo: "Le tableau compte aussi les coupures courtes ou anciennes dont le détail n'est plus gardé. La coupure en cours n'y est pas encore.",
      detailInfo: "La liste montre les coupures dont le détail est gardé.",
      envoi: "Envoi vers les casters", envoiMeta: "relevés de 10 s", envoiLigne: function (p, n) { return p + " % · " + n + " relevés comparables"; },
      envoiInfo: "Part des relevés de 10 s où au moins une destination a reçu des données de la Station. Cela mesure l’envoi, pas la réception chez les rovers. Une base qui émet rarement peut laisser des relevés vides.",
      bandes: "Dernières 24 heures", bandesMeta: "une bande par récepteur", bandesAria: "Disponibilité du flux dans le temps",
      recu: "flux reçu", trou: "coupure de plus de 30 s", recuPct: function (id, p) { return id + " : flux reçu " + p + " % du temps"; },
      trouT: function (id, d, q) { return id + " : coupure de " + d + ", le " + q; }
    },
    en: {
      titre: "Availability", intro: function (n) { return n > 1 ? "Share of time each receiver broadcast, day by day, over 30 days." : "Share of time the receiver broadcast, day by day, over 30 days."; },
      dispo30: "30-day availability", objectif: "target 99.5 %", depuis: function (j) { return " · measured since " + j; }, coupures: "Outages", totale: function (d) { return "total duration " + d; },
      longue: "Longest outage", aucune: "none", aucuneX: "no outage over 30 s",
      cal: "Last 30 days", calMeta: "one cell per UTC day", parJour: "Daily details", sans: "no measurement that day", joursUtc: "UTC days.",
      jour: function (n, v, d) { return n === 0 ? "no outage" : (v ? "at least " : "") + n + (n > 1 ? " outages" : " outage") + (d ? ", " + d + " in total" : ""); },
      enCoursJour: function (n, v, d) { return (n === 0 ? "no completed outage" : (v ? "at least " : "") + n + (n > 1 ? " completed outages" : " completed outage")) + (d ? ", " + d + " without broadcast" : ""); },
      uneEnCours: "one outage ongoing", auMoins: function (x) { return "at least " + x; }, environ: function (x) { return "about " + x; }, detaillees: "among the detailed outages",
      leg: ["99.5 % and above", "97 to 99.5 %", "below 97 %"],
      calVide: "The boxes fill in day after day, from the first minutes of measurements.",
      listeMeta: "30 days", debut: "Start", duree: "Duration", rx: "Receiver", cause: "Cause", tous: "All",
      causes: { reception: "Receiver stream interrupted", station: "Station stopped (program or machine)" }, enCours: "ongoing",
      listeVide: "No outage over 30 s in 30 days.",
      listeRien: "The list of outages will appear here at the end of the first day of measurements.",
      bilan: "Measured outages by receiver", nombre: "Count", dureeCumulee: "Total duration",
      bilanPeriode: function (n) { return n + (n === 1 ? " day" : " days"); },
      bilanVide: "The summary appears with the first availability measurements.",
      bilanInfo: "The table also counts short or old outages whose details are no longer kept. The current outage is not in it yet.",
      detailInfo: "The list shows the outages whose details are kept.",
      envoi: "Sending to casters", envoiMeta: "10 s samples", envoiLigne: function (p, n) { return p + "% · " + n + " comparable samples"; },
      envoiInfo: "Share of 10-second samples in which at least one destination received data from the Station. It measures sending, not reception by rovers. A base that sends rarely can leave empty samples.",
      bandes: "Last 24 hours", bandesMeta: "one strip per receiver", bandesAria: "Stream availability over time",
      recu: "stream received", trou: "outage over 30 s", recuPct: function (id, p) { return id + ": stream received " + p + "% of the time"; },
      trouT: function (id, d, q) { return id + ": outage of " + d + ", on " + q; }
    }
  };

  function lire(api, c) { return api(c).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; }); }
  function charger(api) {
    return Promise.all([lire(api, "/api/flux/disponibilite?days=" + JOURS), lire(api, "/api/flux/coupures?days=" + JOURS), lire(api, "/api/flux/report?hours=24")])
      .then(function (r) { return { dispo: r[0], coup: r[1], rep: r[2] }; });
  }

  // L'API regroupe les mesures par jour UTC. Les instants des coupures restent en heure locale.
  function jourCourt(lg, ms, utc) {
    var d = new Date(ms);
    return (utc ? d.getUTCDate() : d.getDate()) + " " + MOIS[lg][utc ? d.getUTCMonth() : d.getMonth()];
  }
  function deux(n) { return String(n).padStart(2, "0"); }
  function quand(lg, ms) { var d = new Date(ms); return jourCourt(lg, ms) + " " + deux(d.getHours()) + ":" + deux(d.getMinutes()); }
  // Durées : « 6 min », « 2 h 04 », « 45 s ».
  function duree(s) {
    s = Math.max(0, Math.round(s));
    if (s < 60) { return s + " s"; }
    var minutes = Math.round(s / 60);
    if (minutes < 60) { return minutes + " min"; }
    return Math.floor(minutes / 60) + " h " + deux(minutes % 60);
  }

  // Coupures regroupées : une même coupure (même cause, débuts à moins d'une minute) sur tous les
  // récepteurs montrés devient une ligne « Tous ».
  function regrouper(rs, outs) {
    var ids = {}, n = rs.length, lignes = [];
    rs.forEach(function (r) { ids[r.id] = r; });
    var liste = outs.filter(function (o) { return ids[o.chain]; }).sort(function (a, b) { return b.from_ms - a.from_ms; });
    var pris = liste.map(function () { return false; });
    liste.forEach(function (o, i) {
      if (pris[i]) { return; }
      var groupe = [i], vus = {};
      vus[o.chain] = 1;
      liste.forEach(function (x, j) {
        if (j > i && !pris[j] && !vus[x.chain] && x.cause === o.cause && Math.abs(x.from_ms - o.from_ms) <= ENSEMBLE_MS) { groupe.push(j); vus[x.chain] = 1; }
      });
      if (n > 1 && groupe.length === n) {
        groupe.forEach(function (j) { pris[j] = true; });
        var g = groupe.map(function (j) { return liste[j]; });
        lignes.push({ tous: true, from_ms: Math.min.apply(null, g.map(function (x) { return x.from_ms; })), s: Math.max.apply(null, g.map(function (x) { return x.s; })),
          cause: o.cause, ongoing: g.some(function (x) { return x.ongoing; }) });
      } else {
        pris[i] = true;
        lignes.push({ r: ids[o.chain], from_ms: o.from_ms, s: o.s, cause: o.cause, ongoing: o.ongoing });
      }
    });
    return lignes;
  }

  function big(l, v, s) {
    return '<div class="p c4"><div style="font-size:13px;color:var(--mut)">' + esc(l) + '</div><div class="kpi" style="font-family:' + F.MONO +
      ';font-weight:500;margin:6px 0">' + esc(v) + '</div><div style="font-size:12.5px;color:var(--ink2)">' + esc(s) + "</div></div>";
  }
  function chiffres(lg, d, rs, lignes) {
    var t = T[lg], ds = F.parId(d.page.dispo && d.page.dispo.chains), v = [];
    rs.forEach(function (r) { var x = ds[r.id]; if (x && nb(x.availability_pct) !== null) { v.push(x.availability_pct); } });
    var premier = null;
    rs.forEach(function (r) { var x = ds[r.id], j = x && Array.isArray(x.days) && x.days.length ? x.days[0].day : null; if (j && (!premier || j < premier)) { premier = j; } });
    var depuis = premier && Date.parse(premier + "T00:00:00Z") > Date.now() - (JOURS - 1) * 86400000 ? t.depuis(jourCourt(lg, Date.parse(premier + "T00:00:00Z"), true)) : "";
    var moy = v.length ? v.reduce(function (a, b) { return a + b; }, 0) / v.length : null;
    var total = lignes.reduce(function (s, l) { return s + l.s; }, 0), lg1 = null;
    lignes.forEach(function (l) { if (!lg1 || l.s > lg1.s) { lg1 = l; } });
    var connu = d.page.coup && d.page.coup.enabled !== false;
    // La liste détaillée des coupures est bornée : quand les comptes par jour la dépassent, les
    // tuiles donnent un minimum au lieu d'un total qui contredirait le calendrier.
    var nMin = lignes.length, sMin = total, borne = !!(connu && nb(d.page.coup.total) !== null && d.page.coup.total > (d.page.coup.outages || []).length);
    rs.forEach(function (r) {
      var somme = 0;
      ((ds[r.id] && ds[r.id].days) || []).forEach(function (x) {
        somme += nb(x.down_s) || 0;
        if (connu && (nb(x.cuts) || 0) >= 100) { borne = true; nMin = Math.max(nMin, x.cuts); }
      });
      sMin = Math.max(sMin, somme);
    });
    // Liste incomplète : la tuile reprend le compte par récepteur, celui du tableau.
    if (borne) { rs.forEach(function (r) { nMin = Math.max(nMin, nb((ds[r.id] || {}).cuts) || 0); }); }
    return big(t.dispo30, moy === null ? "—" : Vigie.nombre(moy, lg, 2) + " %", t.objectif + depuis) +
      // Un compte venu des journées peut compter deux fois une coupure à cheval sur minuit : « environ ».
      big(t.coupures, !connu ? "—" : borne ? (nMin > lignes.length ? t.environ : t.auMoins)(Vigie.nombre(nMin, lg)) : Vigie.nombre(lignes.length, lg),
        !connu ? F.T[lg].nonDispo : borne ? t.totale(t.auMoins(duree(sMin))) : lignes.length ? t.totale(duree(total)) : t.aucuneX) +
      big(t.longue, lg1 ? duree(lg1.s) : connu && !borne ? t.aucune : "—", lg1 ? jourCourt(lg, lg1.from_ms) + ", " + t.causes[lg1.cause].charAt(0).toLowerCase() + t.causes[lg1.cause].slice(1) +
        (borne ? " · " + t.detaillees : "") : connu ? (borne ? t.detaillees : t.aucuneX) : F.T[lg].nonDispo);
  }

  function calendrier(lg, d, rs) {
    var t = T[lg], ds = d.page.dispo;
    var head = function (b) { return F.card("clock", t.cal, t.calMeta, b, "c12"); };
    var sans = function (genre, b) { return F.bloc(lg, genre, "clock", t.cal, b, "c12"); };
    if (ds && ds.enabled === false) { return sans("off", F.videHisto(lg)); }
    var par = F.parId(ds && ds.chains);
    if (!ds) { return sans("inconnu", F.vide(lg, "inconnu", { raison: F.T[lg].nonLu, href: "flux-dispo.html" })); }
    if (!joursVus(d, rs)) { return sans("vide", F.vide(lg, "vide", { quand: t.calVide })); }
    var aujourdhui = Math.floor(Date.now() / 86400000), jours = [];
    for (var i = JOURS - 1; i >= 0; i--) { jours.push((aujourdhui - i) * 86400000); }
    var cle = function (ms) { return new Date(ms).toISOString().slice(0, 10); };
    var details = [], enCours = {};
    ((d.page.coup && d.page.coup.outages) || []).forEach(function (o) { if (o.ongoing) { enCours[o.chain] = true; } });
    var grille = rs.map(function (r) {
      var parJour = {}, lignes = [];
      ((par[r.id] && par[r.id].days) || []).forEach(function (x) { parJour[x.day] = x; });
      var cases = jours.map(function (ms) {
        var date = cle(ms), x = parJour[date], v = x ? nb(x.availability_pct) : null;
        var info = jourCourt(lg, ms, true) + " · " + (v === null ? t.sans : Vigie.nombre(v, lg, 2) + " %");
        if (v !== null && nb(x.cuts) !== null) {
          // La Station garde au plus 100 coupures par segment, mais cumule toute la durée.
          var courant = ms === aujourdhui * 86400000, coupe = nb(x.down_s);
          var dit = coupe !== null && (x.cuts > 0 || coupe > 0) ? duree(coupe) : "";
          info += " · " + (courant ? t.enCoursJour : t.jour)(x.cuts, x.cuts >= 100, dit);
          if (courant && enCours[r.id]) { info += ", " + t.uneEnCours; }
        } else if (v !== null && nb(x.down_s) !== null) { info += " · " + duree(x.down_s); }
        lignes.push("<li>" + esc(info) + "</li>");
        var c = v === null ? ["", "var(--line)", 1] : v >= 99.5 ? ["", "var(--ok)", 0.6] : v >= 97 ? ["hw", "var(--warn)", 1] : ["he", "var(--err)", 1];
        return '<div class="' + c[0] + '" role="img" aria-label="' + esc(info) + '" title="' + esc(info) +
          '" style="height:30px;border-radius:4px;background:' + c[1] + ";opacity:" + c[2] + '"></div>';
      }).join("");
      details.push('<details><summary style="cursor:pointer;padding:12px 0">' + esc(t.parJour + " · " + F.T[lg].rx(r.k, r.nom)) +
        "</summary><p>" + esc(t.joursUtc) + "</p><ul>" + lignes.reverse().join("") + "</ul></details>");
      return '<div style="display:flex;align-items:center;gap:10px"><span style="flex:0 0 120px;font-size:13.5px;color:var(--ink2)">' + esc(F.T[lg].rx(r.k, r.nom)) +
        '</span><div style="flex:1;display:grid;grid-template-columns:repeat(30,minmax(0,1fr));gap:3px;min-width:420px">' + cases + "</div></div>";
    }).join("");
    var axe = '<div style="display:flex;gap:10px"><span style="flex:0 0 120px"></span><div style="flex:1;display:flex;justify-content:space-between;font-family:' + F.MONO +
      ';font-size:11px;color:var(--mut);min-width:420px">' + [0, 8, 16, 24, 29].map(function (i) { return "<span>" + esc(jourCourt(lg, jours[i], true)) + "</span>"; }).join("") + "</div></div>";
    var leg = '<div style="display:flex;gap:8px 18px;flex-wrap:wrap;font-size:12.5px;color:var(--ink2);margin-top:12px">' +
      '<span style="display:inline-flex;gap:6px;align-items:center"><span aria-hidden="true" style="width:12px;height:12px;border-radius:3px;background:var(--ok);opacity:.6"></span>' + esc(t.leg[0]) + "</span>" +
      '<span style="display:inline-flex;gap:6px;align-items:center"><span aria-hidden="true" class="hw" style="width:12px;height:12px;border-radius:3px;background:var(--warn)"></span>' + esc(t.leg[1]) + "</span>" +
      '<span style="display:inline-flex;gap:6px;align-items:center"><span aria-hidden="true" class="he" style="width:12px;height:12px;border-radius:3px;background:var(--err)"></span>' + esc(t.leg[2]) + "</span></div>";
    return head('<div style="overflow-x:auto;display:flex;flex-direction:column;gap:8px">' + grille + axe + "</div>" + leg + details.join(""));
  }

  // Au moins un jour enregistré pour les récepteurs montrés, et quelque chose de mesuré : un récepteur qui
  // reçoit ou a reçu (/api/status), ou un jour où la disponibilité, la durée coupée ou les coupures ne
  // sont pas nulles. Le jour en cours d'une Station qui n'a encore rien reçu (0 %, 0 s, 0 coupure, aucune
  // trame) n'est pas une mesure : rien n'est encore enregistré.
  function joursVus(d, rs) {
    var par = F.parId(d.page.dispo && d.page.dispo.chains);
    var jours = function (r) { return (par[r.id] && par[r.id].days) || []; };
    if (!rs.some(function (r) { return jours(r).length; })) { return false; }
    return rs.some(function (r) {
      return F.mesure(r.p) || jours(r).some(function (x) { return (nb(x.availability_pct) || 0) > 0 || (nb(x.down_s) || 0) > 0 || (nb(x.cuts) || 0) > 0; });
    });
  }
  function bilan(lg, d, rs) {
    var t = T[lg], ds = d.page.dispo, cls = "c12 bilan-coupures";
    var sans = function (genre, b) { return F.bloc(lg, genre, "flux", t.bilan, b, cls); };
    if (ds && ds.enabled === false) { return sans("off", F.videHisto(lg)); }
    if (!ds) { return sans("inconnu", F.vide(lg, "inconnu", { raison: F.T[lg].nonLu, href: "flux-dispo.html" })); }
    if (!joursVus(d, rs)) { return sans("vide", F.vide(lg, "vide", { quand: t.bilanVide })); }
    // Le cumul par chaîne vient de la disponibilité, indépendamment des détails conservés.
    var par = F.parId(ds.chains);
    var rows = rs.map(function (r) {
      var x = joursVus(d, [r]) ? par[r.id] : null;
      var n = x ? nb(x.cuts) : null, s = x ? nb(x.down_s) : null;
      if (n === 0 && s > 0) { s = null; } // journal incohérent : la Station compte toujours les deux ensemble
      return '<tr><td>' + esc(F.T[lg].rx(r.k, r.nom)) + '</td><td class="m">' +
        esc(n === null ? "—" : Vigie.nombre(n, lg)) + '</td><td class="m">' + esc(s === null ? "—" : duree(s)) + "</td></tr>";
    });
    var periode = Number.isInteger(ds.days) && ds.days > 0 ? t.bilanPeriode(ds.days) : "";
    return F.card("flux", t.bilan, periode, F.tbl([t.rx, t.nombre, t.dureeCumulee], rows, 0) +
      '<p style="font-size:12.5px;color:var(--ink2)">' + esc(t.bilanInfo) + "</p>", cls);
  }
  // Au moins une destination servie, par intervalle de 10 s : seulement avec une sortie vers un caster.
  function envoi(lg, d, rs) {
    var t = T[lg], par = F.parId(d.page.dispo && d.page.dispo.chains);
    var lignes = rs.map(function (r) {
      var c = (par[r.id] || {}).continuity, n = c ? nb(c.observed_steps) : null;
      if (!n) { return ""; }
      return '<div style="display:flex;justify-content:space-between;gap:12px;flex-wrap:wrap;padding:8px 0;border-top:1px solid var(--line)"><span>' +
        esc(F.T[lg].rx(r.k, r.nom)) + '</span><span style="font-family:' + F.MONO + '">' +
        esc(t.envoiLigne(Vigie.nombre(Math.floor(1000 * (nb(c.sent_steps) || 0) / n) / 10, lg, 1), Vigie.nombre(n, lg))) + "</span></div>";
    }).join("");
    return lignes ? F.card("cast", t.envoi, t.envoiMeta, lignes + '<p style="font-size:12.5px;color:var(--ink2)">' + esc(t.envoiInfo) + "</p>", "c12 envoi-casters") : "";
  }
  function liste(lg, d, rs, lignes) {
    var t = T[lg], c = d.page.coup;
    var head = function (b) { return F.card("warn", t.coupures, t.listeMeta, '<p style="font-size:12.5px;color:var(--ink2)">' +
      esc(t.detailInfo) + "</p>" + b, "c12 liste-coupures"); };
    var sans = function (genre, b) { return F.bloc(lg, genre, "liste", t.coupures, b, "c12 liste-coupures"); };
    if (c && c.enabled === false) { return sans("off", F.videHisto(lg)); }
    if (!c) { return sans("inconnu", F.vide(lg, "inconnu", { raison: F.T[lg].nonLu, href: "flux-dispo.html" })); }
    // Aucune coupure et aucun jour encore enregistré (disponibilité lue) : rien n'est encore enregistré,
    // ce n'est pas « aucune coupure ».
    if (!lignes.length && d.page.dispo && d.page.dispo.enabled !== false && !joursVus(d, rs)) { return sans("vide", F.vide(lg, "vide", { quand: t.listeRien })); }
    if (!lignes.length) { return head(F.tbl([t.debut, t.duree, t.rx, t.cause], ['<tr><td colspan="4" style="color:var(--mut)">' + esc(t.listeVide) + "</td></tr>"], 560)); }
    var rows = lignes.map(function (l) {
      return '<tr><td class="m">' + esc(quand(lg, l.from_ms)) + '</td><td class="m">' + esc(duree(l.s) + (l.ongoing ? " (" + t.enCours + ")" : "")) + "</td><td>" +
        esc(l.tous ? t.tous : F.T[lg].rx(l.r.k, l.r.nom)) + "</td><td>" + esc(t.causes[l.cause] || l.cause) + "</td></tr>";
    });
    return head(F.tbl([t.debut, t.duree, t.rx, t.cause], rows, 560));
  }

  // ---- ajout : bandes des dernières 24 heures (ancien écran, strips)
  function bandes(lg, d, rs) {
    var t = T[lg], rep = F.parId(d.page.rep && d.page.rep.chains);
    // Juste après un démarrage, la durée mesurée ne permet pas encore de pourcentage : ne rien montrer.
    var cs = rs.map(function (r) { return { r: r, c: rep[r.id] }; }).filter(function (x) { return x.c && x.c.to_ms - x.c.from_ms >= 60000; });
    if (!cs.length) { return ""; }
    var from = Math.min.apply(null, cs.map(function (x) { return x.c.from_ms; })), to = Math.max.apply(null, cs.map(function (x) { return x.c.to_ms; }));
    if (!(to > from)) { return ""; }
    var pct = function (x) { return 100 * (x - from) / (to - from); };
    var rows = cs.map(function (x) {
      var c = x.c, a = pct(c.from_ms), b = pct(c.to_ms);
      var trous = (c.gaps || []).map(function (q) {
        var g0 = pct(q.from_ms), g1 = pct(q.from_ms + q.s * 1000);
        return '<span title="' + esc(t.trouT(c.id, duree(q.s), quand(lg, q.from_ms))) + '" style="position:absolute;top:0;bottom:0;left:' + g0.toFixed(2) + "%;width:max(3px," +
          (g1 - g0).toFixed(2) + '%);background:var(--err)"></span>';
      }).join("");
      return '<div style="display:flex;align-items:center;gap:10px"><span style="flex:0 0 120px;font-size:13.5px;color:var(--ink2)">' + esc(F.T[lg].rx(x.r.k, x.r.nom)) +
        '</span><div style="flex:1;position:relative;height:14px;border-radius:4px;background:var(--line);min-width:200px"><span title="' +
        esc(t.recuPct(c.id, Vigie.nombre(c.availability_pct, lg, 1))) + '" style="position:absolute;top:0;bottom:0;left:' + a.toFixed(2) + "%;width:" + Math.max(0.3, b - a).toFixed(2) +
        '%;background:var(--ok);opacity:.6;border-radius:4px"></span>' + trous + '</div><span style="flex:0 0 64px;text-align:right;font-family:' + F.MONO + ';font-size:12px;color:var(--ink2)">' +
        esc(Vigie.nombre(c.availability_pct, lg, 1) + " %") + "</span></div>";
    }).join("");
    var axe = '<div style="display:flex;gap:10px"><span style="flex:0 0 120px"></span><div style="flex:1;display:flex;justify-content:space-between;font-family:' + F.MONO +
      ';font-size:11px;color:var(--mut);min-width:200px"><span>' + esc(quand(lg, from)) + "</span><span>" + esc(quand(lg, to)) + '</span></div><span style="flex:0 0 64px"></span></div>';
    var leg = '<div style="display:flex;gap:8px 18px;flex-wrap:wrap;font-size:12.5px;color:var(--ink2);margin-top:12px">' +
      '<span style="display:inline-flex;gap:6px;align-items:center"><span aria-hidden="true" style="width:12px;height:12px;border-radius:3px;background:var(--ok);opacity:.6"></span>' + esc(t.recu) + "</span>" +
      '<span style="display:inline-flex;gap:6px;align-items:center"><span aria-hidden="true" style="width:12px;height:12px;border-radius:3px;background:var(--err)"></span>' + esc(t.trou) + "</span></div>";
    return '<section class="p c12" data-ajout="bandes">' + F.panelHead("flux", t.bandes, t.bandesMeta) +
      '<div role="img" aria-label="' + esc(t.bandesAria) + '" style="overflow-x:auto;display:flex;flex-direction:column;gap:8px">' + rows + axe + "</div>" + leg + "</section>";
  }

  function contenu(lg, d) {
    var t = T[lg], rs = F.recepteurs(d);
    var lignes = d.page.coup && Array.isArray(d.page.coup.outages) ? regrouper(rs, d.page.coup.outages) : [];
    var aj = bandes(lg, d, rs);
    return F.pageHead(t.titre, t.intro(rs.length)) + '<div class="g">' + chiffres(lg, d, rs, lignes) + calendrier(lg, d, rs) + liste(lg, d, rs, lignes) + bilan(lg, d, rs) + envoi(lg, d, rs) + "</div>" +
      (aj ? "\n<!-- vigie:ajouts -->\n" + '<div class="g">' + aj + "</div>" : "");
  }
  function brancher(main, d, o) {
    main.querySelectorAll("[data-reessayer]").forEach(function (a) { a.addEventListener("click", function (ev) { ev.preventDefault(); o.rafraichir(); }); });
  }

  Vigie.page({ onglet: "flux.html", sous: "flux-dispo.html", titre: { fr: "Flux", en: "Streams" }, intervalle: 30000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « État », sous-onglet « Journal ». Design : dessin
// etat-journal.html (generateur/subpages.py, etat_journal). Données réelles (D6) : /api/journal/etats
// (journal des changements d'état de la Station, `journal-etats.jsonl` : liaison au hub, mode base
// SSR, sécurité, réglages ; 200 dernières lignes). Filtres du dessin (niveau, récepteur, période)
// appliqués dans la page ; « Télécharger le journal » écrit les lignes affichées dans un fichier
// texte, sans rien demander de plus à la Station. Le journal ne rattache aujourd'hui aucune ligne à un
// récepteur : le filtre « Récepteur » le dit (D7). Partie ajoutée (ancien écran, Diagnostics ›
// Journaux : cause probable, que faire, lien vers le réglage, message brut des changements en cours) :
// après <!-- vigie:ajouts -->.
/* global Vigie, VigieEtat */
(function () {
  "use strict";
  var E = VigieEtat, esc = E.esc;
  var filtre = { niveau: "tout", rx: "tous", periode: "7" };

  var T = {
    fr: {
      titre: "Journal", intro: "Tout ce qui s'est passé sur la station, du plus récent au plus ancien.", telecharger: "Télécharger le journal",
      niveau: "Niveau", niveaux: [["tout", "Tout"], ["alertes", "Alertes seulement"], ["infos", "Informations"]],
      recepteur: "Récepteur", tous: "Tous", periode: "Période", periodes: [["1", "Aujourd'hui"], ["7", "7 derniers jours"], ["30", "30 derniers jours"]],
      aujourdhui: "Aujourd’hui, ", hier: "Hier, ", mois: ["janvier", "février", "mars", "avril", "mai", "juin", "juillet", "août", "septembre", "octobre", "novembre", "décembre"],
      sujets: { hub: "Hub", ssr: "Mode base SSR", securite: "Accès", Station: "Station" },
      bloc: { titre: "Journal", icone: "list", vide: "Les événements de la station apparaîtront ici au premier événement.", raison: "Le journal ne se lit pas." },
      videFiltre: "Aucun événement pour ces filtres sur la période choisie.",
      rxNote: "Le journal note les changements de toute la Station (hub, mode SSR, accès, réglages) : aucune ligne n'est propre à un récepteur.",
      enCours: "Changements en cours", cause: "Cause probable", faire: "Que faire", brut: "Message brut", reglage: "Ouvrir le réglage",
      depuis: function (h) { return "depuis " + h; }, aucunEnCours: "Aucun changement en cours : le dernier état de chaque sujet est revenu au vert.",
      fichier: "journal-station", entete: "Journal de la Station"
    },
    en: {
      titre: "Log", intro: "Everything that happened on the station, newest first.", telecharger: "Download the log",
      niveau: "Level", niveaux: [["tout", "All"], ["alertes", "Alerts only"], ["infos", "Information"]],
      recepteur: "Receiver", tous: "All", periode: "Period", periodes: [["1", "Today"], ["7", "Last 7 days"], ["30", "Last 30 days"]],
      aujourdhui: "Today, ", hier: "Yesterday, ", mois: ["January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"],
      sujets: { hub: "Hub", ssr: "SSR base mode", securite: "Access", Station: "Station" },
      bloc: { titre: "Log", icone: "list", vide: "The station events will appear here at the first event.", raison: "The log cannot be read." },
      videFiltre: "No event for these filters over the chosen period.",
      rxNote: "The log records changes of the whole Station (hub, SSR mode, access, settings): no line belongs to one receiver.",
      enCours: "Current changes", cause: "Likely cause", faire: "What to do", brut: "Raw message", reglage: "Open the setting",
      depuis: function (h) { return "since " + h; }, aucunEnCours: "No current change: the last state of each subject is back to green.",
      fichier: "station-log", entete: "Station log"
    }
  };
  var KIND = { good: "ok", info: "mut", warn: "warn", crit: "err" };

  function quand(e) { var t = Date.parse(e.at_utc || ""); return isFinite(t) ? t : null; }
  function jour(ms) { var d = new Date(ms); return new Date(d.getFullYear(), d.getMonth(), d.getDate()).getTime(); }
  function titreJour(lg, j, auj) {
    var t = T[lg], d = new Date(j), base = E.TXT[lg].jours[d.getDay()] + " " + d.getDate() + " " + t.mois[d.getMonth()];
    if (j === auj) { return t.aujourdhui + base; }
    if (j === jour(auj - 3600000)) { return t.hier + base; }
    return base.charAt(0).toUpperCase() + base.slice(1);
  }
  function sujet(lg, e, ids, noms) {
    var k = ids.indexOf(e.subject);
    if (k >= 0) { return (lg === "en" ? "Receiver " : "Récepteur ") + (k + 1) + " · " + noms[k]; }
    return T[lg].sujets[e.subject] || String(e.subject || "");
  }
  function filtrer(entries, ids, now) {
    var debut = filtre.periode === "1" ? jour(now) : now - Number(filtre.periode) * 86400000;
    return entries.filter(function (e) {
      var t = quand(e);
      if (t === null || t < debut) { return false; }
      if (filtre.niveau === "alertes" && e.level !== "warn" && e.level !== "crit") { return false; }
      if (filtre.niveau === "infos" && (e.level === "warn" || e.level === "crit")) { return false; }
      if (filtre.rx !== "tous" && e.subject !== filtre.rx) { return false; }
      return true;
    }).sort(function (a, b) { return quand(b) - quand(a); });
  }

  function charger(api) {
    return api("/api/journal/etats").then(function (j) { return { journal: j }; }, function (e) { if (e instanceof Vigie.Muet) { throw e; } return { journal: null }; });
  }

  function contenu(lg, d, o) {
    var t = T[lg], chs = E.chaines(d, o), info = E.infos(d, o), pg = d.page || {};
    var ids = chs.map(function (p) { return p.id; }), noms = chs.map(function (p, k) { return E.nomRx(p, info, k); });
    if (filtre.rx !== "tous" && ids.indexOf(filtre.rx) < 0) { filtre.rx = "tous"; }
    var now = Date.now();
    var filt = '<div class="fg fg3">' + E.champ("f-niveau", t.niveau, t.niveaux, filtre.niveau) +
      E.champ("f-rx", t.recepteur, [["tous", t.tous]].concat(ids.map(function (id, k) { return [id, (k + 1) + " · " + noms[k]]; })), filtre.rx) +
      E.champ("f-periode", t.periode, t.periodes, filtre.periode) + "</div>";
    var html = E.pageHead(t.titre, t.intro, E.btn(t.telecharger, "down", "ghost", null, " data-telecharger")) + "\n" +
      '<div class="g"><section class="p c12">' + filt + "</section>";
    var j = pg.journal, entries = j && Array.isArray(j.entries) ? j.entries : null;
    var ajout = "";
    if (!entries) {
      var c = E.carte(lg, { icone: "list", titre: t.bloc.titre, vide: t.bloc.vide, raison: t.bloc.raison }, "inconnu", "etat-journal.html");
      html += '<section class="p c12">' + c.tete + c.corps + "</section>";
    } else if (!entries.length) {
      var v = E.carte(lg, { icone: "list", titre: t.bloc.titre, vide: t.bloc.vide, raison: t.bloc.raison }, "vide");
      html += '<section class="p c12">' + v.tete + v.corps + "</section>";
    } else {
      var lignes = filtrer(entries, ids, now), auj = jour(now), jours = [];
      lignes.forEach(function (e) {
        var jj = jour(quand(e));
        if (!jours.length || jours[jours.length - 1].j !== jj) { jours.push({ j: jj, l: [] }); }
        jours[jours.length - 1].l.push(e);
      });
      if (!jours.length) {
        html += '<section class="p c12"><p style="margin:0;font-size:14px;line-height:1.5;color:var(--ink2)">' + esc(t.videFiltre) + "</p></section>";
      }
      jours.forEach(function (x) {
        html += '<section class="p c12"><h2 style="margin:0 0 6px;font-family:' + E.DISP + ';font-size:18px;font-weight:600">' + esc(titreJour(lg, x.j, auj)) + "</h2>" +
          x.l.map(function (e) { return E.evrow(E.heureMinute(quand(e)), e.title || "", KIND[e.level] || "mut", sujet(lg, e, ids, noms)); }).join("") + "</section>";
      });
      ajout = ajouts(lg, entries, ids, noms);
    }
    html += "</div>\n<!-- vigie:ajouts -->\n" + ajout;
    return E.finir(html);
  }

  // Changements en cours : la dernière ligne de chaque sujet, si elle n'est pas revenue au vert.
  function ajouts(lg, entries, ids, noms) {
    var t = T[lg], der = {};
    entries.forEach(function (e) { var q = quand(e); if (q !== null && (!der[e.subject] || quand(der[e.subject]) <= q)) { der[e.subject] = e; } });
    var ouverts = Object.keys(der).map(function (k) { return der[k]; }).filter(function (e) { return e.level === "warn" || e.level === "crit"; });
    var corps = ouverts.length ? ouverts.map(function (e) {
      var since = Date.parse(e.since_utc || e.at_utc || "");
      var h = '<h3 style="margin:12px 0 4px;font-size:15px;font-weight:600">' + esc(sujet(lg, e, ids, noms) + " : " + (e.title || "")) + "</h3>";
      h += E.kv(t.depuis(isFinite(since) ? E.date(since, lg) + " " + E.heureMinute(since) : "—"), "");
      if (e.cause) { h += E.kv(t.cause, e.cause); }
      if (e.todo) { h += E.kv(t.faire, e.todo); }
      if (e.reason) { h += E.kv(t.brut, e.reason); }
      if (e.link) { h += '<div style="margin-top:8px">' + E.lienBtn(t.reglage, "/" + String(e.link).replace(/^\/+/, ""), "sliders", null) + "</div>"; }
      return h;
    }).join("") : '<p style="margin:0;font-size:13.500px;color:var(--ink2)">' + esc(t.aucunEnCours) + "</p>";
    var note = filtre.rx !== "tous" ? '<p style="margin:0 0 8px;font-size:13px;color:var(--mut)">' + esc(t.rxNote) + "</p>" : "";
    return '<div class="g">' + E.card("warn", t.enCours, "", note + corps, "c12") + "</div>";
  }

  function telecharger(lg, d, o) {
    var t = T[lg], chs = E.chaines(d, o), info = E.infos(d, o);
    var ids = chs.map(function (p) { return p.id; }), noms = chs.map(function (p, k) { return E.nomRx(p, info, k); });
    var j = d.page && d.page.journal, entries = j && Array.isArray(j.entries) ? j.entries : [];
    var st = d.status || {};
    var txt = t.entete + " — " + (st.name || "") + " — " + new Date().toISOString() + "\n" + filtrer(entries, ids, Date.now()).map(function (e) {
      return [e.at_utc || "", e.level || "", sujet(lg, e, ids, noms), e.title || "", e.cause || "", e.todo || "", e.reason || ""].join("\t");
    }).join("\n") + "\n";
    var url = URL.createObjectURL(new Blob([txt], { type: "text/plain;charset=utf-8" }));
    var a = document.createElement("a");
    var n = new Date();
    a.href = url;
    a.download = t.fichier + "-" + n.getFullYear() + E.deux(n.getMonth() + 1) + E.deux(n.getDate()) + ".txt";
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(function () { URL.revokeObjectURL(url); }, 1000);
  }

  function brancher(main, d, o) {
    if (!main) { return; }
    [["f-niveau", "niveau"], ["f-rx", "rx"], ["f-periode", "periode"]].forEach(function (x) {
      var s = main.querySelector("#" + x[0]);
      if (s) { s.addEventListener("change", function () { filtre[x[1]] = s.value; o.rendre(); }); }
    });
    var b = main.querySelector("[data-telecharger]");
    if (b) { b.addEventListener("click", function () { telecharger(o.langue(), d, o); }); }
  }

  Vigie.page({ onglet: "accueil.html", sous: "etat-journal.html", titre: { fr: "Journal", en: "Log" }, intervalle: 10000,
    charger: charger, contenu: contenu, brancher: brancher });
})();

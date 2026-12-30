// SPDX-License-Identifier: AGPL-3.0-or-later
// Interface Vigie de la Station C : onglet « État », sous-onglet « Journal ». Design : dessin
// etat-journal.html (generateur/subpages.py, etat_journal). Données réelles (D6) : /api/journal/etats
// (journal des changements d'état de la Station, `journal-etats.jsonl` : liaison au hub, mode base
// SSR, sécurité, réglages ; 200 dernières lignes). Filtres du dessin (niveau, récepteur, période)
// appliqués dans la page ; « Télécharger le journal » écrit les lignes affichées dans un fichier
// texte, sans rien demander de plus à la Station. /api/vigie/releves complète les changements de la
// Station par les périodes de chaque chaîne, dans l'ordre monotone. Partie ajoutée (ancien écran, Diagnostics ›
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
      releves: "Relèves des récepteurs", perime: "Les relèves ne sont pas disponibles.",
      portee: "32 dernières périodes par chaîne depuis le démarrage. Les durées suivent le temps écoulé, même après une remise à l’heure. Les écritures locales ne confirment pas la réception par les rovers.",
      motifs: { start: "Première entrée active", waiting: "En attente d’observations", resume: "Retour des observations",
        silence: "Entrée active silencieuse", frozen: "Époque de mesure figée", priority: "Retour à l’entrée prioritaire",
        lost: "Une entrée ne fournit plus de mesures", restored: "Retour d’une entrée", changed: "Disponibilité modifiée" },
      chaine: "Chaîne", entree: "Entrée", principal: "Principal", secours: "Secours", aucune: "aucune",
      seule: "Sans secours", double: "Secours disponible", arret: "Aucune entrée disponible",
      mesures: "Dernières observations au début de la période", figee: "figée", manque: "non reçue", sortie: "Sortie",
      disponible: "disponible", indisponible: "indisponible",
      continu: "Observations écrites", coupure: "Interruption constatée", muette: "Aucune observation écrite",
      attente: "Pas encore d’écriture observée", ecart: "écart maximal", sansSortie: "Aucune sortie de diffusion active dans les réglages.",
      courant: "depuis", pendant: "pendant",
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
      releves: "Receiver failover", perime: "Receiver failover history is unavailable.",
      portee: "Last 32 periods per chain since startup. Durations use elapsed time even after a clock adjustment. Local writes do not confirm reception by rovers.",
      motifs: { start: "First active input", waiting: "Waiting for observations", resume: "Observations resumed",
        silence: "Active input went silent", frozen: "Observation epoch stopped advancing", priority: "Preferred input resumed",
        lost: "An input stopped providing observations", restored: "An input returned", changed: "Availability changed" },
      chaine: "Chain", entree: "Input", principal: "Primary", secours: "Backup", aucune: "none",
      seule: "No backup", double: "Backup available", arret: "No input available",
      mesures: "Last observations at the start of this period", figee: "frozen", manque: "not received", sortie: "Output",
      disponible: "available", indisponible: "unavailable",
      continu: "Observations written", coupure: "Interruption detected", muette: "No observations written",
      attente: "No write observed yet", ecart: "longest gap", sansSortie: "No distribution output enabled in settings.",
      courant: "for", pendant: "lasting",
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

  function duree(ms) {
    var s = Math.floor(ms / 1000), m = Math.floor(s / 60);
    if (ms < 1000) { return ms + " ms"; }
    return (m >= 60 ? Math.floor(m / 60) + " h " : "") + (m ? (m % 60) + " min " : "") + (s % 60) + " s";
  }
  function periodes(lg, pg, ids, noms, now) {
    var t = T[lg], plage = filtre.periode === "1" ? now - jour(now) : Number(filtre.periode) * 86400000;
    return (Array.isArray(pg.releves) ? pg.releves : []).filter(function (e) {
      // Une période en cours peut avoir débuté avant la fenêtre choisie.
      return e && Array.isArray(e.inputs) && Array.isArray(e.outputs) && e.age_ms - e.duration_ms <= plage &&
        (filtre.rx === "tous" || filtre.rx === e.chain);
    }).sort(function (a, b) {
      // L'heure civile peut reculer, et deux événements peuvent tomber dans la même milliseconde.
      return a.age_ms - b.age_ms || b.sequence - a.sequence;
    }).map(function (e) {
      var index = ids.indexOf(e.chain), nom = t.chaine + " " + e.chain;
      if (index >= 0 && noms[index] !== e.chain) { nom += " · " + noms[index]; }
      function entree(i) {
        if (i === null) { return t.aucune; }
        var k = e.inputs.findIndex(function (x) { return x.index === i; });
        var source = k >= 0 && e.inputs[k].source;
        return (k === 0 ? t.principal : t.secours + " " + k) + " (" + t.entree + " " + (i + 1) +
          (source ? " · " + t.chaine + " " + source : "") + ")";
      }
      var detail = (e.from !== e.to ? entree(e.from) + " → " : "") + entree(e.to);
      var mesures = e.inputs.map(function (x) {
        return entree(x.index) + " · " + (x.age_ms === null ? t.manque : duree(x.age_ms)) +
          " · " + (x.frozen ? t.figee : x.available ? t.disponible : t.indisponible);
      }).join(" / ");
      var coupure = e.outputs.some(function (x) { return x.gap; });
      var sorties = e.outputs.map(function (x) {
        var etat = x.gap ? (x.writes ? t.coupure : t.muette) : (x.writes ? t.continu : t.attente);
        return t.sortie + " " + (x.index + 1) + " · " + etat + " · " + t.ecart + " " + duree(x.max_gap_ms);
      });
      var etat = e.available === 0 ? t.arret : e.available === 1 ? t.seule : t.double;
      var kind = e.available === 0 || coupure ? "err" : e.available === 1 ? "warn" : "ok";
      return { kind: kind, chain: e.chain, seq: e.sequence, date: E.date(e.at_ms, lg) + " " + E.heureSeconde(e.at_ms),
        nom: nom, raison: t.motifs[e.reason] || t.motifs.changed, detail: detail, mesures: mesures,
        etat: etat, duree: (e.current ? t.courant : t.pendant) + " " + duree(e.duration_ms),
        sorties: sorties.length ? sorties.join(" / ") : t.sansSortie };
    }).filter(function (r) {
      return filtre.niveau === "tout" || (filtre.niveau === "infos" ? r.kind === "ok" : r.kind !== "ok");
    });
  }

  function journalReleves(lg, lignes) {
    var t = T[lg];
    if (!lignes.length) { return ""; }
    var contenu = '<p style="font-size:13px;line-height:1.5;color:var(--ink2)">' + esc(t.portee) + "</p>";
    contenu += lignes.map(function (r) {
      return '<article data-releve="' + esc(r.chain) + '" data-sequence="' + esc(String(r.seq)) +
        '" style="padding:14px 0;border-top:1px solid var(--line);overflow-wrap:anywhere">' +
        '<div style="display:flex;flex-wrap:wrap;justify-content:space-between;align-items:center;gap:8px"><strong>' +
        esc(r.nom) + '</strong><span style="font-size:13px;color:var(--mut)">' + esc(r.date) + "</span></div>" +
        '<p style="margin:8px 0;font-size:15px">' + esc(r.raison) + " · " + esc(r.detail) + "</p>" +
        E.chipc(r.kind, r.etat) + " " + esc(r.duree) +
        '<p style="font-size:14px;line-height:1.5;margin:10px 0 6px">' + esc(r.sorties) +
        '</p><p style="margin:0;color:var(--ink2);font-size:13px;line-height:1.5">' +
        esc(t.mesures + " · " + r.mesures) + "</p></article>";
    }).join("");
    return E.card("list", t.releves, "", contenu, "c12");
  }

  function charger(api) {
    function lire(path) {
      return api(path).catch(function (e) { if (e instanceof Vigie.Muet) { throw e; } return null; });
    }
    return Promise.all([lire("/api/journal/etats"), lire("/api/vigie/releves")]).then(function (p) {
      return { journal: p[0], releves: p[1] };
    });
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
    var rel = periodes(lg, pg, ids, noms, now);
    html += journalReleves(lg, rel);
    if (pg.releves === null) { html += '<p class="c12">' + esc(t.perime) + "</p>"; }
    var ajout = "";
    if (!entries) {
      var c = E.carte(lg, { icone: "list", titre: t.bloc.titre, vide: t.bloc.vide, raison: t.bloc.raison }, "inconnu", "etat-journal.html");
      html += '<section class="p c12">' + c.tete + c.corps + "</section>";
    } else if (!entries.length && !(pg.releves && pg.releves.length)) {
      var v = E.carte(lg, { icone: "list", titre: t.bloc.titre, vide: t.bloc.vide, raison: t.bloc.raison }, "vide");
      html += '<section class="p c12">' + v.tete + v.corps + "</section>";
    } else {
      var lignes = filtrer(entries, ids, now), auj = jour(now), jours = [];
      lignes.forEach(function (e) {
        var jj = jour(quand(e));
        if (!jours.length || jours[jours.length - 1].j !== jj) { jours.push({ j: jj, l: [] }); }
        jours[jours.length - 1].l.push(e);
      });
      if (!jours.length && !rel.length) {
        html += '<section class="p c12"><p style="margin:0;font-size:14px;line-height:1.5;color:var(--ink2)">' + esc(t.videFiltre) + "</p></section>";
      }
      jours.forEach(function (x) {
        html += '<section class="p c12"><h2 style="margin:0 0 6px;font-family:' + E.DISP + ';font-size:18px;font-weight:600">' + esc(titreJour(lg, x.j, auj)) + "</h2>" +
          x.l.map(function (e) { return E.evrow(E.heureMinute(quand(e)), e.title || "", KIND[e.level] || "mut", sujet(lg, e, ids, noms)); }).join("") + "</section>";
      });
      if (filtre.rx === "tous" && entries.length) { ajout = ajouts(lg, entries, ids, noms); }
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
    return '<div class="g">' + E.card("warn", t.enCours, "", corps, "c12") + "</div>";
  }

  function telecharger(lg, d, o) {
    var t = T[lg], chs = E.chaines(d, o), info = E.infos(d, o);
    var ids = chs.map(function (p) { return p.id; }), noms = chs.map(function (p, k) { return E.nomRx(p, info, k); });
    var j = d.page && d.page.journal, entries = j && Array.isArray(j.entries) ? j.entries : [];
    var st = d.status || {};
    var now = Date.now(), rel = periodes(lg, d.page || {}, ids, noms, now);
    var txt = t.entete + " — " + (st.name || "") + " — " + new Date(now).toISOString() + "\n";
    if (rel.length) {
      txt += t.releves + "\n" + rel.map(function (r) {
        return [r.date, r.seq, r.nom, r.raison, r.detail, r.etat, r.duree, r.sorties, r.mesures].join("\t");
      }).join("\n") + "\n";
    }
    txt += filtrer(entries, ids, now).map(function (e) {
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

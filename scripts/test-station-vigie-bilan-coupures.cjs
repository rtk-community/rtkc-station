// SPDX-License-Identifier: AGPL-3.0-or-later
// Rend la vraie page Vigie à partir de réponses d'API en mémoire, sans navigateur.
"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");

const vigie = path.join(__dirname, "../c_port/station-reseau/vigie");
let definition;
const contexte = vm.createContext({
  atob,
  Vigie: {
    esc: s => String(s).replace(/[&<>"']/g, c => ({"&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;"})[c]),
    nombre: (n, lg, dec = 0) => new Intl.NumberFormat(lg, {maximumFractionDigits: dec}).format(n),
    Muet: class Muet extends Error {},
    page: d => { definition = d; }
  }
});
for (const fichier of ["flux-commun.js", "flux-dispo.js"]) {
  vm.runInContext(fs.readFileSync(path.join(vigie, fichier), "utf8"), contexte, {filename: fichier});
}

const date = Date.now() - 180000;
const jour = {day: new Date(date).toISOString().slice(0, 10), availability_pct: 95};
const pipelines = [{id: "toit", inputs: [{frames: 2}]}, {id: "jardin", inputs: [{frames: 2}]}];
const station = {status: {pipelines}, vigie: {pipelines: [{id: "toit", label: "Toit <nord>"}, {id: "jardin", label: "Jardin"}]}};
const toit = {id: "toit", availability_pct: 95, cuts: 101, down_s: 7199, days: [jour]};
const jardin = {id: "jardin", availability_pct: 97, cuts: 1, down_s: 45, days: [jour]};
const reception = {cause: "reception", s: 45, from_ms: date};
const coupuresToit = Array.from({length: 100}, (_, i) => ({...reception, chain: "toit", from_ms: date - i * 120000}));
const coupures = {enabled: true, outages: [
  ...coupuresToit,
  {...reception, chain: "jardin"},
  {chain: "toit", cause: "station", from_ms: date - 1000, s: 150},
  {chain: "toit", ...reception, from_ms: date + 120000, ongoing: true}
]};
const dispo = {enabled: true, days: 30, chains: [toit, jardin]};
const rendu = (lg, page, etat = station) => definition.contenu(lg, {...etat, page});

function panneau(html, classe) {
  const section = html.match(new RegExp('<section class="[^"]*\\b' + classe + '\\b[^"]*"[^>]*>[\\s\\S]*?</section>'));
  assert.ok(section, "panneau absent " + classe);
  return section[0];
}
function lignes(html) {
  return Array.from(html.matchAll(/<tbody>([\s\S]*?)<\/tbody>/g)).flatMap(([, corps]) =>
    Array.from(corps.matchAll(/<tr>([\s\S]*?)<\/tr>/g), ([, ligne]) =>
      Array.from(ligne.matchAll(/<(?:td|th)[^>]*>(.*?)<\/(?:td|th)>/g), ([, cellule]) => cellule)));
}

async function verifier() {
  const routes = ["/api/flux/disponibilite?days=30", "/api/flux/coupures?days=30", "/api/flux/report?hours=24"];
  const appels = [];
  const page = await definition.charger(url => {
    appels.push(url);
    return Promise.resolve(url === routes[0] ? dispo : url === routes[1] ? coupures : null);
  });
  assert.deepEqual(appels, routes);

  for (const [lg, titre, recepteur, tous, arret, enCours, vide, off, inconnu] of [
    ["fr", "Coupures mesurées par récepteur", "Récepteur", "Tous", "Station arrêtée", "en cours",
      "Rien encore enregistré", "Désactivé : historiques", "Donnée inconnue"],
    ["en", "Measured outages by receiver", "Receiver", "All", "Station stopped", "ongoing",
      "Nothing recorded yet", "Off: history", "Unknown data"]
  ]) {
    const html = rendu(lg, page);
    const bilan = panneau(html, "bilan-coupures");
    const detail = panneau(html, "liste-coupures");
    const grilleCalendrier = html.indexOf("grid-template-columns:repeat(30");
    assert.ok(grilleCalendrier >= 0 && grilleCalendrier < html.indexOf(detail) && html.indexOf(detail) < html.indexOf(bilan));
    assert.ok(bilan.includes(titre));
    assert.ok(bilan.includes("<th>" + recepteur + "</th>"));
    assert.deepEqual(lignes(bilan), [
      ["1 · Toit &lt;nord&gt;", "101", "2 h 00"],
      ["2 · Jardin", "1", "45 s"]
    ]);
    assert.equal(lignes(detail).length, 102, "100 détails de réception dont la coupure commune, puis un arrêt et une coupure en cours");
    assert.equal(lignes(detail).filter(l => l[2] === tous).length, 1);
    assert.ok(detail.includes(arret));
    assert.ok(detail.includes("(" + enCours + ")"));
    assert.doesNotMatch(bilan, /1 h 60/);

    for (const [days, periode] of [[7, lg === "fr" ? "7 jours" : "7 days"], [1, lg === "fr" ? "1 jour" : "1 day"]]) {
      const historiqueBorne = rendu(lg, {...page, dispo: {...dispo, days}});
      assert.ok(panneau(historiqueBorne, "bilan-coupures").includes(">" + periode + "</span>"), periode);
      assert.ok(panneau(historiqueBorne, "liste-coupures").includes(lg === "fr" ? ">30 jours</span>" : ">30 days</span>"));
    }
    const sansPeriode = panneau(rendu(lg, {...page, dispo: {...dispo, days: undefined}}), "bilan-coupures");
    assert.ok(!sansPeriode.includes(lg === "fr" ? ">30 jours</span>" : ">30 days</span>"));

    // Deux mesures journalières d'une même coupure, déjà réunies par l'API du détail.
    const minuit = Math.floor(date / 86400000) * 86400000;
    const veille = {...jour, day: new Date(minuit - 1).toISOString().slice(0, 10), cuts: 1, down_s: 55};
    const apres = {...jour, cuts: 1, down_s: 65};
    const aMinuit = rendu(lg, {...page,
      dispo: {...dispo, chains: [{...toit, cuts: 2, down_s: 120, days: [veille, apres]}, jardin]},
      coup: {enabled: true, outages: [{...reception, chain: "toit", from_ms: minuit - 55000, s: 120}]}
    });
    const bilanMinuit = panneau(aMinuit, "bilan-coupures");
    assert.deepEqual(lignes(bilanMinuit)[0].slice(1), ["2", "2 min"]);
    assert.equal(lignes(panneau(aMinuit, "liste-coupures")).length, 1);
    // La note dit simplement ce que le tableau compte ; les cas de minuit sont dans la documentation.
    assert.ok(bilanMinuit.includes(lg === "fr" ? "Le tableau compte aussi les coupures courtes ou anciennes dont le détail n&#39;est plus gardé. La coupure en cours n&#39;y est pas encore." :
      "The table also counts short or old outages whose details are no longer kept. The current outage is not in it yet."));
    assert.ok(panneau(aMinuit, "liste-coupures").includes(lg === "fr" ? "La liste montre les coupures dont le détail est gardé." : "The list shows the outages whose details are kept."));

    const sansDetail = rendu(lg, {...page, coup: null});
    assert.deepEqual(lignes(panneau(sansDetail, "bilan-coupures")), lignes(bilan));
    assert.ok(panneau(sansDetail, "liste-coupures").includes(inconnu));

    const dispositions = chains => ({...page, dispo: {...dispo, chains}});
    const ancienJournal = panneau(rendu(lg, dispositions([{...toit, cuts: 100}, jardin])), "bilan-coupures");
    assert.deepEqual(lignes(ancienJournal).map(l => l.slice(1)), [["100", "2 h 00"], ["1", "45 s"]]);

    const zeros = {...toit, cuts: 0, down_s: 0};
    const partiel = {...jardin, cuts: null, down_s: 45};
    const incomplet = panneau(rendu(lg, dispositions([zeros, partiel])), "bilan-coupures");
    assert.deepEqual(lignes(incomplet).map(l => l.slice(1)), [["0", "0 s"], ["—", "45 s"]]);
    const recepteurAbsent = panneau(rendu(lg, dispositions([zeros])), "bilan-coupures");
    assert.deepEqual(lignes(recepteurAbsent).map(l => l.slice(1)), [["0", "0 s"], ["—", "—"]]);

    // Liste incomplète : la tuile et le tableau donnent le même compte.
    const bornes = rendu(lg, {...page,
      dispo: {...dispo, chains: [{...toit, cuts: 138, days: [{...jour, cuts: 137, down_s: 1200}, {...jour, cuts: 1, down_s: 3600}]}, jardin]} });
    assert.ok(bornes.includes(">" + (lg === "fr" ? "environ 138" : "about 138") + "</div>"), "tuile : compte du tableau");
    assert.ok(bornes.includes(lg === "fr" ? "durée totale au moins " : "total duration at least "), "la durée reste un minimum");
    assert.equal(lignes(panneau(bornes, "bilan-coupures"))[0][1], "138");

    // Une durée sans coupure comptée ne se dit pas.
    const incoherent = panneau(rendu(lg, dispositions([{...toit, cuts: 0, down_s: 12}, jardin])), "bilan-coupures");
    assert.deepEqual(lignes(incoherent)[0].slice(1), ["0", "—"]);

    // Vingt secondes de mesure : ni bande « flux reçu » ni « 0,0 % ».
    const bande = secondes => ({chains: pipelines.map(p => ({id: p.id, from_ms: date - secondes * 1000, to_ms: date, availability_pct: 0, gaps: []}))});
    assert.doesNotMatch(rendu(lg, {...page, rep: bande(20)}), /data-ajout="bandes"/);
    assert.doesNotMatch(rendu(lg, {...page, rep: bande(0)}), /data-ajout="bandes"/);
    assert.match(rendu(lg, {...page, rep: bande(600)}), /data-ajout="bandes"/);

    const muette = {status: {pipelines: pipelines.map(p => ({...p, inputs: [{frames: 0}]}))}};
    const jourSansMesure = {day: jour.day, availability_pct: 0, cuts: 0, down_s: 0};
    const neutre = {id: "toit", ...jourSansMesure, days: [jourSansMesure]};
    const sansMesure = panneau(rendu(lg, dispositions([neutre]), muette), "bilan-coupures");
    assert.ok(sansMesure.includes(vide));
    assert.deepEqual(lignes(sansMesure), []);

    for (const [valeur, texte] of [[null, inconnu], [{...dispo, enabled: false}, off]]) {
      const indisponible = panneau(rendu(lg, {...page, dispo: valeur}), "bilan-coupures");
      assert.ok(indisponible.includes(texte));
      assert.deepEqual(lignes(indisponible), []);
    }
  }
  console.log("Bilan Vigie FR/EN : mesures par récepteur, détail regroupé, durées et états dégradés vérifiés.");
}

verifier().catch(e => { console.error(e); process.exitCode = 1; });

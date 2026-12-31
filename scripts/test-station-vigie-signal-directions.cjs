// SPDX-License-Identifier: AGPL-3.0-or-later
// node scripts/test-station-vigie-signal-directions.cjs (rendu Vigie et API en mémoire)
"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const test = require("node:test");
const vm = require("node:vm");

let page;
const location = { hash: "" };
const contexte = {
  location,
  window: { addEventListener() {} },
  localStorage: { getItem() { return null; } },
  atob,
  Vigie: {
    page(def) { page = def; },
    esc(s) { return String(s).replace(/[&<>"]/g, c => ({"&":"&amp;", "<":"&lt;", ">":"&gt;", '"':"&quot;"})[c]); },
    nombre(n, lg, dec = 0) {
      return new Intl.NumberFormat(lg === "en" ? "en-GB" : "fr-FR", {
        minimumFractionDigits: dec, maximumFractionDigits: dec
      }).format(n);
    },
    Muet: class extends Error {}
  }
};
for (const fichier of ["flux-commun.js", "flux-qualite.js"]) {
  const source = path.join(__dirname, "../c_port/station-reseau/vigie", fichier);
  vm.runInNewContext(fs.readFileSync(source, "utf8"), contexte, { filename: source });
}

const status = { pipelines: [{ id: "principal" }, { id: "secours" }] };
const cellule = (az, cn0, n = 1, el = 10) => ({ az, el, cn0, n });
const ciel = (cells, id = "principal") => ({ enabled: true, hours: 24, chains: [{ id, cells }] });
const cartes = (lg, sky, chaine = "principal") => carte(lg, { chaine, sky });
function carte(lg, donnees) {
  const html = page.contenu(lg, { status, page: donnees });
  const panneau = html.match(/<section class="p c5">[\s\S]*?<\/section>/);
  assert.ok(panneau, "Carte Signal par direction");
  return panneau[0];
}
function lignes(html) {
  assert.match(html, /<details\b[^>]*><summary>[^<]+<\/summary>/);
  assert.match(html, /<thead><tr><th>[^<]+<\/th><th>[^<]*C\/N₀[^<]*\(dB-Hz\)<\/th><th>[^<]+<\/th><\/tr><\/thead>/);
  return Array.from(html.matchAll(/<tr><th scope="row">([^<]+)<\/th><td class="m">([^<]+)<\/td><td class="m">([^<]+)<\/td><\/tr>/g), m => m.slice(1));
}

const ecart = ciel([cellule(0, 40), cellule(90, 40), cellule(180, 40), cellule(270, 45)]);
test("40/40/40/45 : écart de 5 entre les extrêmes, 5/3 face aux trois autres", () => {
  const fr = cartes("fr", ecart);
  const en = cartes("en", ecart);
  assert.doesNotMatch(fr, /moins de 2 dB-Hz d'écart entre les quarts/);
  assert.doesNotMatch(en, /less than 2 dB-Hz between the quarters/);
  assert.match(fr, /moins de 2 dB-Hz de la moyenne des trois autres quarts/);
  assert.match(en, /less than 2 dB-Hz away from the average of the other three quarters/);
});

test("L'écart exact de 2 et les poids différents déclenchent le diagnostic attendu", () => {
  const seuil = ciel([cellule(0, 40), cellule(90, 42), cellule(180, 42), cellule(270, 42)]);
  assert.match(cartes("fr", seuil), /Le quart nord-est est plus faible \(40,0 dB-Hz contre 42,0/);
  const pondere = ciel([cellule(0, 38, 1), cellule(0, 42, 3, 40), cellule(90, 41), cellule(180, 42), cellule(270, 45, 10)]);
  const en = cartes("en", pondere);
  assert.match(en, /The north-east quarter is weaker \(41\.0 dB-Hz versus 44\.4/);
  assert.match(en, /below 30° elevation/);
  assert.match(en, /strongest C\/N₀/);
  assert.deepEqual(lignes(en), [["north-east", "41.0", "4"], ["south-east", "41.0", "1"],
    ["south-west", "42.0", "1"], ["north-west", "45.0", "10"]]);
});

for (const [lg, auSeuil, sousSeuil] of [
  ["fr", /Le quart nord-est est plus faible \(35,0 dB-Hz contre 37,0/, /moins de 2 dB-Hz de la moyenne/],
  ["en", /The north-east quarter is weaker \(35\.0 dB-Hz versus 37\.0/, /less than 2 dB-Hz away from the average/]
]) {
  test(`La comparaison décimale respecte le seuil de 2 dB-Hz (${lg})`, () => {
    const seuil = ciel([cellule(0, 35), cellule(90, 35.3), cellule(180, 35.4), cellule(270, 40.3)]);
    assert.match(cartes(lg, seuil), auSeuil);
    const justeEnDessous = ciel([cellule(0, 35), cellule(90, 35.3, 1000000000),
      cellule(180, 35.4, 1000000000), cellule(270, 40.3, 999999999)]);
    assert.match(cartes(lg, justeEnDessous), sousSeuil);
  });
}

test("Les relevés absents restent vides et le zéro mesuré reste visible dans les deux langues", () => {
  const incomplet = ciel([cellule(0, 40.1, 1500), [30, 30, 44.1, 500], cellule(180, 0), cellule(270, 44, 0)]);
  const fr = cartes("fr", incomplet);
  const en = cartes("en", incomplet);
  assert.match(fr, /Aucun relevé dans les quarts sud-est, nord-ouest sur 24 heures/);
  assert.match(en, /No readings in the south-east, north-west quarters over 24 hours/);
  assert.doesNotMatch(fr + en, /obstacle|obstruction|masque|mask|plus faible|weaker/);
  assert.deepEqual(lignes(fr), [["nord-est", "41,1", "2 000"], ["sud-est", "—", "0"],
    ["sud-ouest", "0,0", "1"], ["nord-ouest", "—", "0"]]);
  assert.deepEqual(lignes(en), [["north-east", "41.1", "2,000"], ["south-east", "—", "0"],
    ["south-west", "0.0", "1"], ["north-west", "—", "0"]]);
});

test("Historique désactivé, réponse inconnue ou vide et aucune cellule exploitable", () => {
  const cas = [
    [{ ...ecart, enabled: false }, /Désactivé : historiques/, /Off: history/],
    [null, /Donnée inconnue/, /Unknown data/],
    [ciel([]), /Rien encore enregistré/, /Nothing recorded yet/],
    [ciel([null, cellule(0, 40, 0), cellule(90, 40, 2, 90)]), /Rien encore enregistré/, /Nothing recorded yet/],
    [ciel([cellule(0, 40)], "secours"), /Rien encore enregistré/, /Nothing recorded yet/]
  ];
  for (const [sky, fr, en] of cas) {
    for (const [langue, attendu] of [["fr", fr], ["en", en]]) {
      const html = cartes(langue, sky);
      assert.match(html, attendu);
      assert.doesNotMatch(html, /<details|<table|role="img"/);
    }
  }
});

test("Le récepteur 2 affiche ses propres relevés avec les quatre requêtes habituelles", async () => {
  const sky = ciel([cellule(270, 47.5, 6)], "secours");
  sky.chains.unshift(ecart.chains[0]);
  const requetes = [];
  location.hash = "#r2";
  try {
    const resultat = await page.charger(async url => {
      requetes.push(url);
      if (url.startsWith("/api/flux/skymap?")) return sky;
      return {};
    }, {}, Promise.resolve(status), Promise.resolve(status));
    assert.deepEqual(requetes.sort(), ["/api/flux/compteurs", "/api/flux/constellations?chain=secours&hours=24",
      "/api/flux/report?hours=24", "/api/flux/skymap?chain=secours&hours=24"]);
    const fr = carte("fr", resultat);
    assert.match(fr, /récepteur 2, 24 heures/);
    assert.deepEqual(lignes(fr), [["nord-est", "—", "0"], ["sud-est", "—", "0"],
      ["sud-ouest", "—", "0"], ["nord-ouest", "47,5", "6"]]);
    const perimee = carte("en", { ...resultat, chaine: "principal" });
    assert.match(perimee, /Unknown data/);
    assert.doesNotMatch(perimee, /<table/);
  } finally {
    location.hash = "";
  }
});

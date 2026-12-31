// SPDX-License-Identifier: AGPL-3.0-or-later
// Rend Liaisons avec les scripts de Vigie et des données de sortie simulées.
"use strict";
const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { join } = require("node:path");
const test = require("node:test");
const vm = require("node:vm");

const dir = process.argv[2] || join(__dirname, "../c_port/station-reseau/vigie");
const ecoute = { addEventListener() {} };
const ctx = vm.createContext({
  VIGIE_GABARITS: {}, document: ecoute, window: ecoute, location: { hash: "" }, atob,
  localStorage: { getItem: () => null }
});
const charger = fichier => vm.runInContext(readFileSync(join(dir, fichier), "utf8"), ctx, { filename: fichier });
charger("coquille.js");
let contenu;
ctx.Vigie.page = def => { contenu = def.contenu; };
charger("etat-commun.js");
charger("etat-liaisons.js");

const donnees = () => ({
  status: { pipelines: [
    { id: "a", outputs: [
      { kind: "file", state: "writing" },
      { kind: "ntrip", state: "connected", label: "exemple.invalid:2101/MONT" },
      { kind: "serial", state: "idle" },
      { kind: "rinex", state: "writing" }
    ] },
    { id: "b", outputs: [{ kind: "ntrip_caster", state: "listening", label: "127.0.0.1:2111/MONT" }] }
  ] },
  vigie: { pipelines: [{ id: "a", label: "A" }, { id: "b", label: "B" }] },
  page: { rtcm: {
    known: true,
    outputs: [{ chain: "a", index: 1, mountpoint: "MONT", types: [
      { type: 1005, state: "sent", sent: 2, last_ms: 1785924000000 },
      { type: 1006, state: "unavailable", reason: "osnma" },
      { type: 1077, state: "excluded", reason: "drop" },
      { type: 1087, state: "excluded", reason: "keep" },
      { type: 1097, state: "not_produced", reason: "pipeline" }
    ] }],
    corrections: [
      { chain: "b", index: 0, rtcm_age_ms: 0, correction_age_ms: 15200 },
      { chain: "a", index: 1, rtcm_age_ms: 1200, correction_age_ms: 76900 },
      { chain: "a", index: 0, rtcm_age_ms: 23600, correction_age_ms: null },
      { chain: "a", index: 2, rtcm_age_ms: null, correction_age_ms: null }
    ]
  } }
});

const rendu = (lg, d) => contenu(lg, d, { adresse: p => p, chaines: d => d.vigie.pipelines });
const bloc = h => h.match(/<section class="p c7 tableau-liaisons">[\s\S]*?<\/section>/)[0];
const valeurs = (h, champ, balise) => [...h.matchAll(new RegExp("<" + balise + " data-" + champ + ">([^<]*)<\\/" + balise + ">", "g"))]
  .map(m => m[1]);

for (const lg of ["fr", "en"]) {
  const fr = lg === "fr";
  test(lg + " · âge de la dernière trame et âge de la dernière observation par chaîne et sortie", () => {
    const d = donnees();
    const html = bloc(rendu(lg, d));
    assert.deepEqual(valeurs(html, "age-rtcm", "span"),
      fr ? ["23,6 s", "1,2 s", "Jamais écrit", "0,0 s"] : ["23.6 s", "1.2 s", "Never written", "0.0 s"]);
    const observation = valeurs(html, "age-observation", "small");
    assert.equal(observation.length, 3, "rien d'écrit : une seule ligne, sans la répéter pour l'observation");
    assert.ok(observation[0].includes(fr ? "Jamais écrit" : "Never written"));
    assert.ok(observation[1].includes("1 min"));
    assert.ok(observation[2].includes(fr ? "15,2 s" : "15.2 s"));
    const sans = donnees();
    sans.status.pipelines[1].outputs[0].clients = 0;
    sans.page.rtcm.corrections[0] = { chain: "b", index: 0, rtcm_age_ms: null, correction_age_ms: null };
    assert.equal(valeurs(bloc(rendu(lg, sans)), "age-rtcm", "span")[3], fr ? "Aucun client" : "No client", "caster en écoute sans client");
    assert.match(html, /RINEX/);
    delete d.page.rtcm.corrections[1].rtcm_age_ms;
    assert.equal(valeurs(bloc(rendu(lg, d)), "age-rtcm", "span")[1], "—", "l'ancien contrat ne mesure que l'observation");
    d.page.rtcm.known = false;
    assert.deepEqual(valeurs(bloc(rendu(lg, d)), "age-rtcm", "span"), ["—", "—", "—", "—"]);
  });

  test(lg + " · expliquer les quatre motifs et garder le lien du montage", () => {
    const html = rendu(lg, donnees());
    const filtres = html.match(/<div class="note-rtcm" data-filtres-rtcm>.*?<\/div>/s)[0];
    const preuves = fr ? ["Types explicitement exclus", "Types hors de la sélection", "Filtre de la chaîne", "Contrôle OSNMA"]
      : ["Explicitly excluded types", "Types outside the selection", "Pipeline filter", "OSNMA check"];
    for (const [i, type] of [1077, 1087, 1097, 1006].entries()) assert.ok(filtres.includes(preuves[i] + " · " + type));
    assert.doesNotMatch(filtres, /1005/);
    assert.match(html, /href="reglages\.html#messages-1"[^>]*>[^<]+ · MONT · R1/);
  });
}

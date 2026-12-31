// SPDX-License-Identifier: AGPL-3.0-or-later
// Exécute les rendus des pages Vigie avec des relevés simulés, sans navigateur ni serveur.
"use strict";
const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { join } = require("node:path");
const test = require("node:test");
const vm = require("node:vm");

const dir = process.argv[2] || join(__dirname, "../c_port/station-reseau/vigie");
const pages = {};
const ecoute = { addEventListener() {} };
const ctx = vm.createContext({
  VIGIE_GABARITS: {}, document: ecoute, window: ecoute, location: { hash: "" }, atob,
  localStorage: { getItem: () => null }
});
function charger(fichier) {
  vm.runInContext(readFileSync(join(dir, fichier), "utf8"), ctx, { filename: fichier });
}
charger("coquille.js");
ctx.Vigie.page = def => { pages[def.sous] = def.contenu; };
charger("etat-commun.js");
charger("etat-liaisons.js");
for (const lg of ["fr", "en"]) {
  test("Deux témoins du même montage, écritures indépendantes · " + lg, () => {
    const fr = lg === "fr";
    const p = {id: "toit", inputs: [{state:"receiving"}],
      outputs: [{kind:"ntrip_caster", label:"local/BASE", clients:2, state:"listening"}]};
    const a = {chain:p.id, mountpoint:"BASE", id:"a01", gga_age_s:2, observation_age_ms:3000,
      differential_age_s:0, solution:"fixed"};
    const b = {...a, id:"b02", observation_age_ms:null, differential_age_s:null, gga_age_s:50};
    const r = {known:true, local_casters:1, rovers:[a,b,{...a, id:"c03", chain:"autre"}]};
    const d = {status:{now_ms:Date.now(), pipelines:[p]}, vigie:{pipelines:[p]}, page:{rovers:r}};
    const rendu = () => pages["etat-liaisons.html"](lg, d, {adresse:v=>v, chaines:d=>d.vigie.pipelines});
    const html = rendu();
    const [premier,second] = html.split("Rover A01")[1].split("Rover B02");
    assert.match(premier, fr ? /Observation écrite · 3,0 s/ : /Observation written · 3.0 s/);
    assert.match(premier, fr ? /déclaré · 0,0 s/ : /reported differential age · 0.0 s/i);
    assert.match(second, fr ? /Aucune observation écrite.*GGA ancienne.*non déclaré/ : /No observation written.*Old GGA.*not reported/);
    assert.doesNotMatch(html, /Rover C03/);
    delete a.observation_age_ms;
    p.inputs[0].state = "retry";
    assert.match(rendu(), fr ? /vérifier l’entrée.*Écriture inconnue/ : /check input.*Write unknown/);
    r.known = false;
    assert.doesNotMatch(rendu(), /Rover A01/);
  });
}

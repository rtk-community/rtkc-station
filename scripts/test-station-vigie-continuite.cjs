// SPDX-License-Identifier: AGPL-3.0-or-later
// Disponibilité (envoi vers les casters) et Liaisons (rover de contrôle, incohérences du flux) : les vraies
// pages rendues avec des relevés inventés, sans navigateur ni serveur.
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
for (const f of ["etat-commun.js", "etat-liaisons.js", "flux-commun.js", "flux-dispo.js"]) charger(f);

const maintenant = Date.now();
const jour = { day: new Date(maintenant).toISOString().slice(0, 10), availability_pct: 99, cuts: 0, down_s: 0 };

for (const lg of ["fr", "en"]) {
  const fr = lg === "fr";

  test("Disponibilité : envoi vers au moins une destination · " + lg, () => {
    const p = { id: "toit", inputs: [{ frames: 2 }], outputs: [] };
    const chaine = { id: "toit", availability_pct: 99, cuts: 0, down_s: 0, days: [jour],
      continuity: { observed_steps: 1000, unknown_steps: 3, input_steps: 999, sent_steps: 995 } };
    const d = { status: { pipelines: [p] }, vigie: { pipelines: [{ id: "toit", label: "Toit" }] },
      page: { dispo: { enabled: true, days: 30, chains: [chaine] }, coup: { enabled: true, outages: [] }, rep: null } };
    const rendu = () => pages["flux-dispo.html"](lg, d);
    let html = rendu();
    assert.match(html, fr ? /Envoi vers les casters/ : /Sending to casters/);
    assert.match(html, fr ? /99,5\s%/u : /99\.5%/);
    assert.match(html, fr ? /1\s000 relevés comparables/u : /1,000 comparable samples/);
    assert.match(html, fr ? /pas la réception chez les rovers/ : /not reception by rovers/);
    chaine.continuity.observed_steps = 0;
    assert.doesNotMatch(rendu(), fr ? /Envoi vers les casters/ : /Sending to casters/, "sans sortie vers un caster : rien");
    delete chaine.continuity;
    assert.doesNotMatch(rendu(), fr ? /Envoi vers les casters/ : /Sending to casters/);
  });

  test("Liaisons : rover de contrôle et incohérences, seulement s'ils existent · " + lg, () => {
    const p = { id: "toit", inputs: [{ state: "receiving" }],
      outputs: [{ kind: "ntrip", label: "ntrip://caster/BASE", state: "connected" }] };
    const releve = { chain: "toit", index: 0, types: [] };
    const rtcm = { known: true, outputs: [releve], corrections: [], integrity: [{ chain: "toit", mixed_epochs: 0 }] };
    const d = { status: { now_ms: maintenant, pipelines: [p] }, vigie: { pipelines: [p] }, page: { rtcm } };
    const rendu = () => pages["etat-liaisons.html"](lg, d, { adresse: v => v, chaines: d => d.vigie.pipelines });
    const rien = fr ? /Rover de contrôle|Incohérence de temps|a changé/ : /Check rover|Time inconsistency|has changed/;
    assert.doesNotMatch(rendu(), rien, "écran inchangé sans réglage");
    releve.rover_check = { state: "ok", checked_ms: maintenant - 5000, age_ms: 800 };
    assert.match(rendu(), fr ? /Rover de contrôle : flux relu il y a 5 s/ : /Check rover: stream read back 5 s ago/);
    releve.rover_check = { state: "ok", checked_ms: maintenant - 121000, age_ms: 800 };
    assert.doesNotMatch(rendu(), fr ? /flux relu/ : /read back/, "relevé périmé : pas dit relu");
    releve.rover_check = { state: "different", checked_ms: maintenant - 5000, age_ms: null };
    assert.match(rendu(), fr ? /flux différent/ : /different stream/);
    releve.rover_check = { state: "auth_required", checked_ms: maintenant - 5000, age_ms: null };
    assert.match(rendu(), fr ? /refuse la relecture sans mot de passe/ : /refuses reading without a password/);
    rtcm.integrity[0] = { chain: "toit", mixed_epochs: 2, itrf_changes: 1 };
    assert.match(rendu(), fr ? /Incohérence de temps/ : /Time inconsistency/);
    assert.match(rendu(), fr ? /position annoncée par le récepteur a changé/ : /position announced by the receiver has changed/);
    p.label = "FERME";
    assert.match(rendu(), /data-incoherence>1 · FERME · /, "nommée comme dans le tableau, sans l’identifiant interne");
    delete p.label;
    p.id = rtcm.integrity[0].chain = "<b>";
    assert.ok(rendu().includes("1 · &lt;b&gt; · ") && !rendu().includes("<b> · "), "nom écrit en texte");
  });
}

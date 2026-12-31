// SPDX-License-Identifier: AGPL-3.0-or-later
"use strict";
const assert = require("node:assert/strict");
const { readFileSync } = require("node:fs");
const { join } = require("node:path");
const test = require("node:test");
const vm = require("node:vm");
const dir = join(__dirname, "../c_port/station-reseau/vigie");
const ecoute = { addEventListener() {} };
const ctx = vm.createContext({ window: ecoute, document: ecoute, location: { hash: "" },
  atob, localStorage: { getItem: () => null }, VIGIE_GABARITS: {} });
for (const fichier of ["coquille.js", "etat-commun.js", "etat-liaisons.js"]) {
  const contenu = readFileSync(join(dir, fichier), "utf8");
  vm.runInContext(contenu.replace("  Vigie.page({ onglet:", "  Object.assign(globalThis, {trajets, releve}); Vigie.page({ onglet:"), ctx);
  ctx.Vigie.page = () => {};
}
const now = 1760000000123;
const ch = { id: "interne", inputs: [{}, { last_frame_ms: now - 3 }], active_input: 1,
  outputs: [{ kind: "ntrip", label: "hote.demo/MONT", user: "confidentiel" }],
  types: {1077: {count: 2, last_ms: now - 2}} };
const msg = { type: 1077, sent: 1, last_ms: now - 1, state: "sent" };
function chemins(changements = {}, date = now) {
  const s = {chain: ch.id, index: 0, mountpoint: "MONT", types: [msg], ...changements};
  return ctx.trajets([ch], {now_ms: date}, {rtcm: {known: true, outputs: [s]}});
}
test("Un type sur une destination, sans identifiant de récepteur, hôte ou utilisateur", () => {
  const r = JSON.parse(JSON.stringify(ctx.releve(chemins()[0], msg)));
  assert.deepEqual(r, {format: "rtkc-path-1", at_ms: now, mountpoint: "MONT", type: 1077,
    input_ms: now - 3, produced_ms: now - 2, written_ms: now - 1, state: "sent", reason: null});
});
test("Aucun rapprochement approximatif entre les relevés", () => {
  for (const x of [{chain: "autre"}, {index: 1}, {mountpoint: "mont"}, {types: [{type: 4096}]}]) {
    assert.equal(chemins(x).length, 0);
  }
  assert.equal(chemins({}, Number.MAX_SAFE_INTEGER).length, 0);
});
test("Une écriture passée ne lève ni une exclusion ni une attente", () => {
  const c = chemins()[0];
  const r = ctx.releve(c, {...msg, state: "excluded", reason: "drop"});
  assert.equal(r.written_ms, now - 1);
  assert.equal(r.state, "excluded");
  assert.equal(r.reason, "drop");
  assert.equal(ctx.releve(c, {...msg, state: "pending", sent: 0}).written_ms, null);
  assert.equal(ctx.releve(c, {...msg, last_ms: now + 8000}).state, "unavailable");
  assert.equal(ctx.releve(c, {...msg, type: 1005}).produced_ms, null);
});

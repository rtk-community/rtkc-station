// SPDX-License-Identifier: AGPL-3.0-or-later
// Rend les cartes RTCM sans navigateur ni serveur de test.
'use strict';
const assert = require('node:assert/strict');
const { readFileSync } = require('node:fs');
const { join } = require('node:path');
const vm = require('node:vm');
const { test } = require('node:test');

const racine = process.argv[2] || join(__dirname, '../c_port/station-reseau/vigie');

function ouvrir(lg) {
  let page;
  const ecoute = { addEventListener() {} };
  const ctx = vm.createContext({
    VIGIE_GABARITS: {}, document: ecoute, window: ecoute, location: { hash: '' }, atob,
    localStorage: { getItem: () => null }
  });
  const script = nom => vm.runInContext(readFileSync(join(racine, nom + '.js'), 'utf8'), ctx);
  script('coquille');
  ctx.Vigie.page = def => { page = def.contenu; };
  script('etat-commun');
  script('etat-liaisons');
  const rtcm = { known: true, outputs: [
    { chain: 'A', index: 0, mountpoint: 'A1', recovery: { phase: 'reconnect', pending: false, duration_ms: 4200 } },
    { chain: 'A', index: 1, mountpoint: 'A2', recovery: { phase: 'startup', pending: true, duration_ms: 1200 } },
    { chain: 'B', index: 0, mountpoint: 'B', recovery: { phase: 'startup', pending: false, duration_ms: 0 } }
  ] };
  const mesurer = () => {
    const d = { status: { pipelines: [] }, vigie: { pipelines: [] }, page: { rtcm } };
    return page(lg, d, { adresse: s => s, chaines: () => [] }).match(/<section[^>]*data-rtcm[^>]*>[\s\S]*?<\/section>/g);
  };
  return { rtcm, mesurer };
}

for (const lg of ['fr', 'en']) test('Durée ou attente de chaque destination · ' + lg, () => {
  const { rtcm, mesurer } = ouvrir(lg), fr = lg === 'fr';
  const [a1, a2, b] = mesurer();
  assert.match(a1, fr ? /Première observation écrite 4,2 s après la coupure/ : /First observation written 4\.2 s after the disconnection/);
  assert.match(a2, fr ? /Première observation en attente depuis 1,2 s/ : /Waiting for the first observation for 1\.2 s/);
  assert.match(b, fr ? /Première observation écrite 0,0 s après le démarrage/ : /First observation written 0\.0 s after startup/);
  delete rtcm.outputs[0].recovery;
  rtcm.outputs[1].recovery.duration_ms = null;
  rtcm.outputs[2].recovery.phase = 'other';
  for (const html of mesurer()) assert.doesNotMatch(html, /data-reprise-sortie/);
});

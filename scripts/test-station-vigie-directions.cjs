// SPDX-License-Identifier: AGPL-3.0-or-later
// node scripts/test-station-vigie-directions.cjs [dossier-vigie]
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { test } = require('node:test');

const dir = process.argv[2] || path.join(__dirname, '../c_port/station-reseau/vigie');
const lire = nom => fs.readFileSync(path.join(dir, nom), 'utf8');
let page;
const contexte = vm.createContext({
  location: { hash: '' },
  window: { addEventListener() {} },
  Vigie: {
    esc: s => String(s).replace(/[&<>"']/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]),
    nombre: String,
    page: p => { page = p; }
  }
});
for (const fichier of ['etat-commun.js', 'etat-ciel.js']) vm.runInContext(lire(fichier), contexte, { filename: fichier });
const pipeline = { id: 'rx1', outputs: [{ kind: 'ntrip', state: 'connected', bytes_sent: 4000 }] };
const options = { chaines: () => [pipeline] };
function rendre(lg, sky) {
  return page.contenu(lg, { status: { pipelines: [pipeline], now_ms: 1780000000000 }, page: { sky } }, options);
}
const historique = cells => ({ enabled: true, chains: [{ id: pipeline.id, cells }] });
const tranche = (el, signaux, n = 30) => signaux.map((cn0, i) => ({ az: i * 10, el, cn0, n }));

for (const lg of ['fr', 'en']) {
  const fr = lg === 'fr';

  test(lg + ' · la référence exclut la case courante et interpole parmi les voisines à même élévation', () => {
    const groupe = tranche(20, [10, 11, 12, 13, 14, 30, 30, 41, 42]);
    const entree = [
      { az: 250, el: 20, cn0: 34, n: 29 },
      ...groupe,
      ...tranche(60, Array(8).fill(60)),
      { az: 300, el: 20, cn0: null, n: 100 },
      null
    ];
    const html = rendre(lg, historique(entree));
    assert.match(html, fr ? /9 directions comparées sur 18/ : /9 of 18 directions compared/);
    assert.match(html, fr ? /Azimut 0° à 10°, hauteur 20° à 30° : 10 dB-Hz en moyenne, contre 37/ :
      /Azimuth 0° to 10°, elevation 20° to 30°: 10 dB-Hz on average, against 37/);
    assert.doesNotMatch(html, fr ? /Azimut (50|250|300)°/ : /Azimuth (50|250|300)°/);
  });

  test(lg + ' · le seuil inclut 8 dB-Hz et le tri départage les écarts égaux par l’azimut', () => {
    const groupe = tranche(10, [32, 32, 32.1, 40, 40, 40, 40, 40, 40, 40]);
    const html = rendre(lg, historique(groupe.slice().reverse()));
    const lignes = [...html.matchAll(fr ? /Azimut ([0-9]+)°/g : /Azimuth ([0-9]+)°/g)].map(m => m[1]);
    assert.deepEqual(lignes, ['0', '10']);
  });

  test(lg + ' · historiques désactivés, absents, insuffisants et signaux uniformes', () => {
    assert.match(rendre(lg, { enabled: false }), fr ? /Historiques désactivés/ : /History turned off/);
    assert.match(rendre(lg, null), fr ? /Pas encore de relevé/ : /No readings yet/);
    assert.match(rendre(lg, historique([])), fr ? /Pas encore de relevé/ : /No readings yet/);
    assert.match(rendre(lg, historique(tranche(0, Array(8).fill(40)))), fr ? /Pas assez de mesures/ : /Not enough readings/);
    assert.match(rendre(lg, historique(tranche(0, Array(9).fill(40)))), fr ? /ne signale aucune direction/ : /reports no direction/);
  });
}

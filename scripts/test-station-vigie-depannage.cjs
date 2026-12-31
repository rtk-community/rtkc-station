// SPDX-License-Identifier: AGPL-3.0-or-later
// Accueil de dépannage en mémoire. La page conserve les indices d'origine des sorties.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const { test } = require('node:test');

const vigie = process.argv[2] || path.join(__dirname, '../c_port/station-reseau/vigie');
const esc = s => String(s ?? '').replaceAll('&', '&amp;').replaceAll('<', '&lt;').replaceAll('>', '&gt;').replaceAll('"', '&quot;');

function ouvrir(lg, hash = '') {
  let page;
  const location = { hash };
  const repere = { state: null, replaceState: (etat, titre, fragment) => { location.hash = fragment; } };
  const contexte = {
    Vigie: {
      page: p => { page = p; }, esc, sortiesRtcm: () => [],
      nombre: (n, langue, dec) => new Intl.NumberFormat(langue, {
        minimumFractionDigits: dec, maximumFractionDigits: dec
      }).format(n)
    },
    ConseillerStation: { resume: () => '' }, AvisStation: { bandeau: () => '', brancher() {} },
    document: { addEventListener() {} }, window: { addEventListener() {} }, location, history: repere,
    sessionStorage: { getItem: () => null }, localStorage: { getItem: () => null }, VigieVue: {}
  };
  vm.runInNewContext(fs.readFileSync(path.join(vigie, 'accueil.js'), 'utf8'), contexte);
  const d = {
    status: { pipelines: [{
      id: 'a', inputs: [{ state: 'absent' }, { state: 'receiving' }], active_input: 1,
      outputs: [
        { kind: 'rinex', state: 'writing', label: 'Archives RINEX' },
        { kind: 'ntrip', state: 'connected', label: 'caster.example.test:2101/<A>', freshness: { late: true } },
        { kind: 'tcp_server', state: 'listening', label: 'TCP local' },
        { kind: 'ntrip_caster', state: 'disabled', label: 'Caster de secours', freshness: { late: true } }
      ]
    }, {
      id: 'b', inputs: [{ state: 'absent' }],
      outputs: [
        { kind: 'ntrip', state: 'waiting_data', label: 'Caster B' },
        { kind: 'serial', state: 'retry', label: 'Port série' }
      ]
    }] },
    vigie: { pipelines: [{ id: 'a', label: 'A & A' }, { id: 'b', label: 'B' }] },
    page: { rtcm: { known: true, corrections: [
      { chain: 'b', index: 0, correction_age_ms: 87_000 },
      { chain: 'a', index: 0, correction_age_ms: 999 },
      { chain: 'a', index: 1, correction_age_ms: 3700 },
      { chain: 'a', index: 2, correction_age_ms: null },
      { chain: 'a', index: 3, correction_age_ms: -1 }
    ] } }
  };
  const options = {
    muet: () => false, alertes: () => [], alertesConnues: () => true,
    recu: () => new Date(), chaines: () => d.vigie.pipelines,
    rendre: () => page.contenu(lg, d, options)
  };
  return { page, d, options, rendu: () => page.contenu(lg, d, options), location };
}

function carte(html) {
  return html.match(/<section class="p depannage-accueil"[^>]*>[\s\S]*?<\/section>/)?.[0] || '';
}

for (const lg of ['fr', 'en']) {
  const fr = lg === 'fr';
  test('État et dernière écriture de chaque sortie · ' + lg, () => {
    const { rendu } = ouvrir(lg);
    const html = rendu(), panneau = carte(html);
    assert.ok(panneau, 'panneau de dépannage');
    assert.ok(html.indexOf(panneau) < html.indexOf('<section aria-labelledby="rxh"'));
    assert.match(panneau, /href="etat-liaisons.html"/);
    assert.match(panneau, /<option value="0" selected>A &amp; A<\/option>/);
    assert.match(panneau, fr ? /Données reçues/ : /Data received/);
    assert.match(panneau, fr ?
      /&lt;A&gt;<\/strong><span>En retard<\/span><small>3,7 s/ :
      /&lt;A&gt;<\/strong><span>Late<\/span><small>3\.7 s/);
    assert.match(panneau, fr ?
      /TCP local<\/strong><span>En écoute<\/span><small>Aucune depuis le démarrage/ :
      /TCP local<\/strong><span>Listening<\/span><small>None since startup/);
    assert.match(panneau, fr ?
      /Caster de secours<\/strong><span>Désactivée<\/span><small>Âge inconnu/ :
      /Caster de secours<\/strong><span>Disabled<\/span><small>Unknown age/);
    assert.doesNotMatch(panneau, /Archives RINEX|Caster B|rover/i);
  });

  test('Âge inconnu et relevé périmé · ' + lg, () => {
    const { rendu, d, options } = ouvrir(lg);
    const ageInconnu = fr ? /Âge inconnu/g : /Unknown age/g;
    d.page.rtcm.known = false;
    assert.equal((carte(rendu()).match(ageInconnu) || []).length, 3);
    delete d.page.rtcm;
    assert.equal((carte(rendu()).match(ageInconnu) || []).length, 3);
    options.muet = () => true;
    assert.equal(carte(rendu()), '');
  });

  test('Changer le récepteur sans quitter le panneau · ' + lg, () => {
    const { page, rendu, d, options, location } = ouvrir(lg);
    assert.match(carte(rendu()), /<option value="0" selected>/);
    let changer, nouveau;
    const select = { value: '1', addEventListener: (nom, fn) => { if (nom === 'change') changer = fn; } };
    options.rendre = () => { nouveau = carte(rendu()); };
    page.brancher({
      querySelector: id => id === '#depannage-rx' ? select : null, querySelectorAll: () => []
    }, d, options);
    changer();
    assert.equal(location.hash, '#r2');
    assert.match(nouveau, /<option value="1" selected>B<\/option>/);
    assert.match(nouveau, fr ? /Aucune donnée reçue/ : /No data received/);
    assert.match(nouveau, fr ?
      /Caster B<\/strong><span>En attente de données<\/span><small>1 min/ :
      /Caster B<\/strong><span>Waiting for data<\/span><small>1 min/);
    assert.match(nouveau, fr ?
      /Port série<\/strong><span>Nouvel essai prévu<\/span><small>Âge inconnu/ :
      /Port série<\/strong><span>Retry scheduled<\/span><small>Unknown age/);
    assert.doesNotMatch(nouveau, /&lt;A&gt;|TCP local/);
  });
}

test('Aucune sortie réseau sur le récepteur sélectionné', () => {
  const { rendu, d } = ouvrir('fr', '#r2');
  d.status.pipelines[1].outputs = [];
  assert.match(carte(rendu()), /Aucune sortie de diffusion configurée/);
});

test('Le panneau est réservé aux écrans étroits', () => {
  const css = fs.readFileSync(path.join(vigie, 'vigie.css'), 'utf8');
  assert.match(css, /\.depannage-accueil\{display:none\}/);
  assert.match(css, /@container \(width < 900px\)\{\s*\.depannage-accueil\{display:grid/);
});

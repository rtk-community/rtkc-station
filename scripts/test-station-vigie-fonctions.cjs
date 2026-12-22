// SPDX-License-Identifier: AGPL-3.0-or-later
// Accès en deux gestes. Pages embarquées sur boucle locale et données synthétiques en lecture seule.
'use strict';
const assert = require('node:assert/strict');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const base = process.argv[process.argv.indexOf('--station') + 1];
assert.match(base, /^http:\/\/127\.0\.0\.1:\d+$/);

(async () => {
  const navigateur = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  const erreurs = [];
  try {
    const p = await navigateur.newPage({ viewport: { width: 390, height: 844 }, locale: 'fr-FR' });
    p.setDefaultTimeout(7500);
    const pipelines = [1, 2, 3, 4].map(n => ({ id: 'rx' + n, label: 'Station ' + n, inputs: [], outputs: [
      { kind: 'file', index: 0 }, { kind: 'ntrip', label: 'ntrip v2 caster.example/ESSAI' + n, index: 1, mountpoint: 'ESSAI' + n }
    ] }));
    const donnees = {
      '/api/status': { pipelines, hub: { state: 'ok' } }, '/api/vigie': { pipelines, max_receivers: 4 },
      '/api/vigie/rtcm': { known: true, outputs: pipelines.map(c => ({ chain: c.id, index: 1, mountpoint: c.outputs[1].mountpoint, types: [] })) },
      '/api/login': { configured: true, logged_in: true },
      '/api/settings': { pipelines, station: {}, copies: [{ name: 'station.toml.sauvegarde-1', size: 20 }] },
      '/api/settings/copy-diff': { lines: [{ k: '+', l: 'essai-copie' }] },
      '/api/backup': { report: { backups: [{ ok: true, file: 'archive.age' }] } },
      '/api/hub/exchanges': { exchanges: [{ at_utc: new Date().toISOString(), path: '/test', body: 'contenu masqué' }] }
    };
    p.on('pageerror', e => erreurs.push(e.message));
    await p.route('**/*', r => {
      const req = r.request(), url = new URL(req.url());
      if (url.origin === base && url.pathname === '/api/system/storage' && req.method() === 'POST' &&
          req.postDataJSON().request.command === 'status') {
        return r.fulfill({ json: { targets: [{ id: 'ssd' }], datasets: [{ id: 'rinex' }], available: true } });
      }
      if (url.origin !== base || req.method() !== 'GET') { erreurs.push(req.method() + ' ' + url.pathname); return r.abort(); }
      return url.pathname.startsWith('/vigie/') ? r.continue() : r.fulfill({ json: donnees[url.pathname] || {} });
    });
    const menu = p.getByRole('dialog', { name: 'Fonctions', exact: true });
    const bouton = p.getByRole('button', { name: 'Fonctions', exact: true });
    const ouvrir = async () => { await bouton.click(); await menu.waitFor(); };
    await p.goto(base + '/vigie/accueil.html');
    await p.locator('main h1').first().waitFor();
    assert.equal(await bouton.count(), 1, 'bouton Fonctions accessible');
    await ouvrir();
    const pages = await p.evaluate(() => VIGIE_PAGES.filter(x => x !== 'mise-en-route.html'));
    const liens = await menu.locator('a').evaluateAll(as => as.map(a => a.getAttribute('href')));
    for (const nom of pages) assert(liens.includes(nom), nom + ' accessible depuis Fonctions');
    for (const nom of ['reglages-avance.html#ssr', 'flux-qualite.html#r3', 'flux-detail.html#r3',
      'systeme-entretien.html#r3', 'systeme-entretien.html#micro-r3', 'systeme-entretien.html#position-r3',
      'enregistrements-r2.html#enr-jours', 'reglages-r3.html#messages-1', 'connexion.html#oubli'])
      assert(liens.includes(nom), 'accès direct ' + nom);
    await menu.getByRole('searchbox').fill('galileo');
    assert(await menu.locator('a[href="osnma.html"]').isVisible());
    assert(!await menu.locator('a[href="accueil.html"]').isVisible());
    await p.keyboard.press('Escape');
    assert(await bouton.evaluate(b => b === document.activeElement));
    await ouvrir();
    await menu.locator('a[href="diagnostics-acces.html"]').click();
    await p.waitForURL('**/diagnostics-acces.html');
    await ouvrir();
    await menu.locator('a[href="reglages-r3.html#messages-1"]').click();
    await p.locator('[data-messages]').waitFor();
    assert((await p.locator('[data-messages]').innerText()).includes('ESSAI3 · R3'));
    await ouvrir();
    await menu.locator('a[href="enregistrements-r2.html#enr-jours"]').click();
    await p.locator('#enr-jours').waitFor();
    const atteindre = async href => {
      await ouvrir();
      const lien = menu.locator('a[href="' + href + '"]');
      assert.equal(await lien.count(), 1, href);
      await lien.click();
    };
    await atteindre('systeme-sauvegardes.html#creer');
    await p.locator('#sauvePourquoi').waitFor();
    await p.keyboard.press('Escape');
    await atteindre('systeme-sauvegardes.html#comparer');
    await p.locator('[data-diff]').filter({ hasText: 'essai-copie' }).waitFor();
    assert.equal(await p.locator('[data-diff]').evaluate(el => !!el.parentNode.querySelector('[data-ok]')), false);
    await p.keyboard.press('Escape');
    await atteindre('systeme-sauvegardes.html#chiffree');
    await p.getByText(/archive\.age/).first().waitFor();
    await p.keyboard.press('Escape');
    await atteindre('systeme-disques.html#ssd');
    assert.equal(await p.locator('#ssdCible').inputValue(), 'ssd');
    await atteindre('etat-liaisons.html#echanges');
    await p.locator('[data-echanges] pre').filter({ hasText: 'contenu masqué' }).waitFor();
    donnees['/api/login'].logged_in = false;
    await ouvrir();
    await menu.locator('a[href="connexion.html#oubli"]').click();
    await p.locator('#sm-oubli-z').waitFor();
    assert.deepEqual(erreurs, []);
    console.log('Fonctions : ' + pages.length + ' destinations, recherche, clavier, sorties et aide en deux gestes');
  } finally { await navigateur.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

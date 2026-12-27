// SPDX-License-Identifier: AGPL-3.0-or-later
// Destinations de l'index. Seuls les fichiers Vigie sont demandés à la Station locale.
// Les données sont simulées dans Chromium. Toute écriture est interdite.
// node scripts/test-station-vigie-raccourcis.cjs --station http://127.0.0.1:PORT
'use strict';
const assert = require('node:assert/strict');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }

(async () => {
  const i = process.argv.indexOf('--station');
  assert(i > 1 && /^http:\/\/127\.0\.0\.1:\d+\/?$/.test(process.argv[i + 1]), 'Station locale requise');
  const base = new URL(process.argv[i + 1]).origin;
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  const pipelines = ['essai1', 'essai2', 'essai3'].map((id, k) => ({
    id, inputs: [{ kind: 'tcp', state: k === 2 ? 'absent' : 'receiving' }], outputs: []
  }));
  const donnees = {
    '/api/status': { pipelines }, '/api/vigie': { pipelines }, '/api/login': { configured: true, logged_in: true },
    '/api/settings': { pipelines, station: {} }, '/api/maintenance': { open: false }
  };
  const erreurs = [], lectures = [];
  try {
    const ctx = await nav.newContext({ viewport: { width: 390, height: 844 }, locale: 'fr-FR' });
    await ctx.route('**/*', r => {
      const req = r.request(), url = new URL(req.url());
      if (url.origin !== base || req.method() !== 'GET' || url.pathname.startsWith('/api/setup/')) {
        erreurs.push(req.method() + ' ' + url.pathname);
        return r.abort();
      }
      if (url.pathname.startsWith('/vigie/')) return r.continue();
      lectures.push(url);
      return r.fulfill({ json: donnees[url.pathname] || {} });
    });
    const page = await ctx.newPage();
    // Aucune ouverture automatique dans cet essai de liens directs.
    page.on('pageerror', e => erreurs.push(e.message));
    const main = page.locator('[data-lang="fr"] main');
    const ouvrir = async href => {
      await page.goto(base + '/vigie/' + href);
      await main.locator('h1').waitFor();
    };
    const dansVue = async sel => {
      const rect = await main.locator(sel).boundingBox();
      assert(rect && rect.y >= -1 && rect.y < 844, sel + ' visible dès l’arrivée');
    };
    for (const [pageCible, id] of [['systeme-maj', 'programme'], ['systeme', 'materiel']]) {
      await ouvrir(pageCible + '.html#' + id);
      await dansVue('#' + id);
      assert(await main.locator('#' + id).evaluate(el => el === document.activeElement), id + ' focalisé');
      await page.evaluate(() => { scrollTo(0, 0); window.dispatchEvent(new Event('hashchange')); });
      await dansVue('#' + id);
    }
    await ouvrir('reglages-avance.html#ssr');
    const ssr = '[data-ssr-panneau] details:not(.pli)';
    assert.equal(await main.locator(ssr + '[open]').count(), 1, 'détail SSR déplié');
    assert(await main.locator(ssr + ' > summary').evaluate(el => document.activeElement === el), 'détail SSR focalisé');
    await dansVue(ssr + ' > summary');
    await main.locator(ssr + ' > summary').click();
    assert.equal(await main.locator(ssr + '[open]').count(), 0, 'SSR refermable');
    console.log('ok    SSR régional');
    for (const nom of ['detail', 'qualite']) {
      await ouvrir('flux-' + nom + '.html#r3');
      const selection = 'a[href="#r3"][aria-current="true"]';
      await dansVue(selection);
      assert.equal(await page.evaluate(() => localStorage.getItem('rtkc.unplugged')), null, 'préférence des récepteurs absents préservée');
      console.log('ok    ' + nom + ' du récepteur demandé, même débranché');
    }
    assert(lectures.some(url => url.pathname === '/api/flux/skymap' && url.searchParams.get('chain') === 'essai3'));
    await ouvrir('systeme-entretien.html#r3');
    assert.equal(await main.locator('#mpipe').inputValue(), 'essai3', 'entretien du bon récepteur');
    for (const outil of ['micro', 'position', 'ecouter', 'config']) {
      await page.goto(base + '/vigie/systeme-entretien.html#' + outil + '-r2');
      await page.waitForFunction(() => document.querySelector('#mpipe').value === 'essai2');
      await dansVue('#apercu-' + outil);
      assert(await main.locator('#apercu-' + outil).evaluate(x =>
        x === document.activeElement && !x.querySelector('details.pli:not([open])') &&
        Array.from(x.querySelectorAll('p')).some(p => p.getClientRects().length)),
        'corps de l’outil visible dès l’arrivée, ' + outil);
      assert.equal(await main.locator('#fwgo,#sgo,#mdetect,#mclose').count(), 0, 'aucune action de maintenance en aperçu');
    }
    assert.equal(await main.locator('#mopen').count(), 1, 'ouverture explicite requise');
    console.log('ok    entretien en lecture seule et outils sans activation');
    await ouvrir('reglages-avance.html#secours');
    const choix = main.locator('[data-form="chaines-choix"]');
    assert.equal(await choix.locator('select').count(), 2, 'deux récepteurs à choisir');
    assert.equal(await main.locator('[data-ra="chaines"]').getAttribute('aria-checked'), 'false', 'aucune activation anticipée');
    await dansVue('[data-form="chaines-choix"] [data-f="a"]');
    for (const k of ['relais', 'complete']) assert(await choix.locator('[data-f="' + k + '"]').isVisible());
    await main.locator('[data-ra="chaines-annuler"]').click();
    assert.equal(await choix.count(), 0, 'choix refermable');
    await page.goto(base + '/vigie/reglages-avance.html#ssr');
    await page.goto(base + '/vigie/reglages-avance.html#secours');
    await choix.waitFor();
    console.log('ok    secours et complément sans activation');
    donnees['/api/settings'].pipelines = pipelines.map(q => ({ ...q, hub_link: { url: 'https://hub.example' } }));
    donnees['/api/settings'].pairing_hint = { last: 'https://hub.example' };
    await ouvrir('reglages-appairage.html#remplacement');
    const hote = main.locator('[data-k="ap:host"]');
    assert.equal(await hote.count(), 1, 'formulaire de remplacement disponible');
    await dansVue('[data-k="ap:host"]');
    assert.equal(await hote.inputValue(), '', 'nouvelle adresse à saisir');
    assert.equal(await main.locator('[data-k="ap:port"]').count(), 0, 'le port éventuel fait partie de l’adresse');
    assert(await main.locator('[data-ra="relier"]').isVisible(), 'le formulaire permet de relier avec la seule adresse');
    assert.deepEqual(erreurs, [], 'aucune écriture ou erreur de script');
    console.log('ok    autre hub sans nouvel appairage');
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

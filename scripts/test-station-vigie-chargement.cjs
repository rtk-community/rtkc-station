// SPDX-License-Identifier: AGPL-3.0-or-later
// Fichiers embarqués de la Station locale, réponses de lecture synthétiques.
// node scripts/test-station-vigie-chargement.cjs --station http://127.0.0.1:PORT
'use strict';
const assert = require('node:assert/strict');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const base = process.argv[process.argv.indexOf('--station') + 1];
assert.match(base, /^http:\/\/127\.0\.0\.1:\d+$/);
const identite = '/api/vigie', retard = 350, retardRapport = 200;

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  const erreurs = [], bilans = [];
  try {
    const ctx = await nav.newContext({ viewport: { width: 390, height: 844 }, locale: 'fr-FR', serviceWorkers: 'block' });
    const p = await ctx.newPage();
    p.setDefaultTimeout(7500);
    p.on('pageerror', e => erreurs.push(e.message));
    let lectures, numero = 0, coupure = false;
    await ctx.route('**/*', async r => {
      const req = r.request(), u = new URL(req.url());
      if (u.origin !== base || req.method() !== 'GET') {
        erreurs.push(req.method() + ' ' + u.pathname);
        return r.abort();
      }
      if (u.pathname.startsWith('/vigie/')) return r.continue();
      const lignes = lectures;
      lignes.push(u.pathname + u.search);
      if (u.pathname === identite) {
        if (coupure) {
          coupure = false;
          return r.fulfill({ status: 503, body: '' });
        }
        // Simuler des lectures lentes. Aucun seuil de temps ne décide du résultat.
        await new Promise(resolve => setTimeout(resolve, retard));
        lignes.push('réponse');
      } else if (u.pathname === '/api/flux/report') await new Promise(resolve => setTimeout(resolve, retardRapport));
      const pipelines = [1, 2].map(n => ({ id: 'rx' + n, label: 'Essai ' + numero + ' R' + n, inputs: [], outputs: [] }));
      const reponses = {
        '/api/status': { name: 'Station témoin', pipelines },
        '/api/vigie': { pipelines }, '/api/agents': { diagnoses: [] }
      };
      return r.fulfill({ json: reponses[u.pathname] || {} });
    });
    // Horloge du navigateur. Les lectures protégées et leurs données restent simulées.
    await ctx.addInitScript(() => {
      const mesure = window.mesure = {};
      const observer = new MutationObserver(() => {
        const lien = document.querySelector('[data-lang]:not([hidden]) nav a[href="diagnostics.html"]');
        if (mesure.navigation === undefined && lien && lien.getClientRects().length) {
          mesure.navigation = performance.now();
          mesure.attente = !!document.querySelector('[role=status]') && !document.querySelector('main h1');
          mesure.sansCompte = !document.querySelector('.bar button:not(:disabled), #compte-panneau');
          lien.focus();
        }
        if (document.querySelector('main h1')) {
          mesure.contenu = performance.now();
          mesure.focus = document.activeElement === lien;
          observer.disconnect();
        }
      });
      observer.observe(document, { childList: true, subtree: true });
    });
    for (const page of ['accueil.html', 'flux-qualite.html#r2']) {
      const tours = [];
      for (let i = 0; i < 3; i++) {
        numero++;
        lectures = [];
        if (i === 0) await p.goto(base + '/vigie/' + page, { waitUntil: 'domcontentloaded' });
        else await p.reload({ waitUntil: 'domcontentloaded' });
        await p.waitForFunction(() => window.mesure.contenu !== undefined);
        const m = await p.evaluate(() => window.mesure);
        tours.push(m);
        bilans.push({ page, m, lectures });
        if (page.includes('qualite')) {
          assert.match(await p.locator('a[href="#r2"][aria-current="true"]').innerText(), new RegExp('Essai ' + numero + ' R2'));
        }
      }
      const mediane = cle => Math.round(tours.map(t => t[cle]).sort((a, b) => a - b)[1]);
      const profil = 'identité +' + retard + ' ms' + (page.includes('qualite') ? ', rapport +' + retardRapport + ' ms' : '');
      console.log(page + ', 3 tours, ' + profil + ' : navigation médiane ' + mediane('navigation') +
        ' ms, contenu ' + mediane('contenu') + ' ms, ' + lectures.filter(x => x !== 'réponse').length +
        ' lectures dont ' + lectures.filter(x => x === identite).length + ' de l’identité, avant réponse ' +
        lectures.slice(0, lectures.indexOf('réponse')).join(', '));
    }
    // Un changement de récepteur doit relire l'identité, même sur la même page.
    lectures = [];
    numero++;
    await p.locator('a[href="#r1"]').click();
    await p.locator('a[href="#r1"][aria-current="true"]').filter({ hasText: 'Essai ' + numero + ' R1' }).waitFor();
    for (const { page, m, lectures: l } of bilans) {
      assert(m.attente && m.sansCompte, page + ' : navigation utilisable avant les données, aucun compte supposé');
      if (page === 'accueil.html') assert(m.focus, 'lien conservé lors de la réception des données');
      else {
        const avant = l.slice(0, l.indexOf('réponse'));
        assert(avant.includes('/api/flux/report?hours=24') && avant.includes('/api/flux/compteurs'), 'rapport et compteurs indépendants');
        assert.equal(l.filter(x => x === identite).length, 1, 'identité lue une seule fois par chargement');
        assert(l.includes('/api/flux/skymap?chain=rx2&hours=24') && l.includes('/api/flux/constellations?chain=rx2&hours=24'));
      }
    }
    assert.equal(lectures.filter(x => x === identite).length, 1);
    assert(lectures.includes('/api/flux/skymap?chain=rx1&hours=24'));
    // Au premier échec, pas d'état fictif. La reprise réactive l'index avec les vraies destinations.
    coupure = true;
    lectures = [];
    await p.goto(base + '/vigie/accueil.html');
    await p.getByRole('status').filter({ hasText: 'Station injoignable' }).waitFor();
    assert.equal(await p.locator('nav a').count(), 6);
    assert.equal(await p.locator('.bar button').count(), 0);
    assert(await p.locator('.fonctions').isDisabled());
    // Changer le bloc affiché pendant l'attente, comme le fait affichage.js.
    for (const lg of ['en', 'fr']) {
      await p.evaluate(lang => {
        document.documentElement.lang = lang;
        for (const bloc of document.querySelectorAll('[data-lang]')) bloc.hidden = bloc.dataset.lang !== lang;
      }, lg);
      await p.getByRole('status').filter({ hasText: lg === 'en' ? 'Station unreachable' : 'Station injoignable' }).waitFor();
      assert.equal(await p.locator('nav a').count(), 6);
      assert.equal(await p.locator('.bar button').count(), 0);
    }
    await p.locator('main h1').first().waitFor();
    assert.equal(lectures.filter(x => x === identite).length, 2, 'nouvel essai automatique');
    await p.getByRole('button', { name: 'Fonctions', exact: true }).click();
    await p.locator('dialog a[href="reglages-r2.html"]').waitFor();
    assert.deepEqual(erreurs, []);
    console.log('ok    navigation anticipée, lectures indépendantes et données fraîches au changement de récepteur');
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

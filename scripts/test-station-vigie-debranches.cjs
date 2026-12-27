// SPDX-License-Identifier: AGPL-3.0-or-later
// Préférence locale de l'écran Comparaison. Deux chaînes fictives, aucune écriture réseau.
'use strict';
const assert = require('node:assert/strict');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const base = process.argv[process.argv.indexOf('--station') + 1];
assert.match(base, /^http:\/\/127\.0\.0\.1:\d+$/);

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try {
    for (const width of [390, 1440]) {
      const refus = [];
      const ctx = await nav.newContext({ locale: 'fr-FR', serviceWorkers: 'block', viewport: { width, height: 870 } });
      const page = await ctx.newPage();
      await require("./vigie-ouvrir.cjs")(page);
      page.setDefaultTimeout(4000);
      page.on('pageerror', e => refus.push(e.message));
      await page.routeWebSocket('**/*', () => {});
      const pipelines = [{id:'toit',label:'Toit',inputs:[],outputs:[]},
        {id:'mat',label:'Antenne témoin',inputs:[{state:'absent'}],outputs:[]}];
      await ctx.route('**/*', r => {
        const req = r.request(), url = new URL(req.url()), path = url.pathname;
        if (url.origin !== base || req.method() !== 'GET') {
          refus.push(req.method() + ' ' + path);
          return r.abort();
        }
        if (path.startsWith('/vigie/')) return r.continue();
        const api = { '/api/status': { name:'Essai', now_ms:Date.now(), pipelines },
          '/api/vigie': {pipelines}, '/api/agents': {diagnoses:[]} };
        return r.fulfill({ json: api[path] || {} });
      });
      const choix = page.locator('[data-lang="fr"] main [data-debranches]');
      const verifier = async (vu, memoire) => {
        await choix.waitFor();
        assert.equal(await choix.isChecked(), vu, 'état de la case');
        assert.equal(await page.evaluate(() => localStorage.getItem('rtkc.unplugged')), memoire, 'préférence enregistrée');
        assert.equal(await page.locator('[data-lang="fr"] main [data-ajout="debranches"] p').isVisible(), !vu);
        assert.equal((await page.locator('[data-lang="fr"] main').innerText()).includes('Antenne témoin'), vu, 'récepteur visible');
      };
      await page.goto(base + '/vigie/flux.html');
      await verifier(false, null);
      await choix.click();
      await verifier(true, '1');
      await page.reload();
      await verifier(true, '1');
      await choix.click();
      await verifier(false, '0');
      await page.reload();
      await verifier(false, '0');
      const ancienne = await page.evaluate(() => atob('bWlsbGlwZWRlLnVucGx1Z2dlZA=='));
      await page.evaluate(k => localStorage.setItem(k, 'inconnu'), ancienne);
      await page.reload();
      await verifier(false, '0');
      await choix.click();
      await verifier(true, '1');
      assert.equal(await page.evaluate(k => localStorage.getItem(k), ancienne), 'inconnu');
      assert.deepEqual(refus, []);
      console.log(width, 'px · affichage, masquage et rechargements conformes');
      await ctx.close();
    }
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

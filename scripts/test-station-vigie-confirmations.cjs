// SPDX-License-Identifier: AGPL-3.0-or-later
// node scripts/test-station-vigie-confirmations.cjs depuis la racine.
// Toutes les lectures sont fournies par le test. Aucune écriture ne quitte la page.
'use strict';
const fs = require('node:fs');
const path = require('node:path');
const assert = require('node:assert/strict');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const origine = 'http://127.0.0.1:42019';
const dir = 'c_port/station-reseau/vigie';
const pages = fs.readdirSync(dir).filter(x => x.endsWith('.html')).sort();
const pipelines = ['essai1', 'essai2'].map((id, i) => ({
  id, inputs: [{ kind: 'tcp', state: 'receiving' }], outputs: [{ kind: 'file', index: 0 }],
  secours: i ? [] : ['essai2', 'voisine'], complete: i ? [] : ['essai2']
}));
const voisine = { id: 'voisine', inputs: [{ kind: 'ntrip' }], outputs: [] };
const donnees = {
  '/api/status': { pipelines }, '/api/vigie': { pipelines, max_receivers: 4 },
  '/api/login': { configured: true, logged_in: true }, '/api/maintenance': { open: false },
  '/api/settings': { pipelines: [...pipelines, voisine], station: {}, login: { read_protected: true } },
  '/api/antennes': { telechargement: false }, '/api/config': { pipelines },
  '/api/records': { recordings: pipelines.map(p => ({ pipeline: p.id, kind: 'rtcm', index: 0,
    days: [{ day: '20260101', size: 8, files: [{ name: 'essai.rtcm', size: 8 }] }] })) }
};
const erreurs = [], refus = [];
let bons = 0;
async function servir(r) {
  const q = r.request(), u = new URL(q.url());
  if (u.origin === origine && q.method() === 'GET') {
    const fichier = u.pathname.slice(7);
    if (u.pathname === '/vigie/pages.js') {
      return r.fulfill({ contentType: 'text/javascript', body: 'var VIGIE_PAGES = ' + JSON.stringify(pages) + ';' });
    }
    if (u.pathname.startsWith('/vigie/') && /^(polices\/)?[\w.-]+\.(js|css|html|ttf)$/.test(fichier)) {
      const headers = fichier.endsWith('.html') ? {
        'content-security-policy': "default-src 'none'; script-src 'self'; script-src-attr 'none'; style-src 'self'; style-src-elem 'self'; " +
          "style-src-attr 'unsafe-inline'; img-src 'self'; connect-src 'self'; font-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'"
      } : {};
      return r.fulfill({ headers, path: path.resolve(fichier.startsWith('polices/') ? 'c_port/vigie' : dir, fichier) });
    }
    if (u.pathname.startsWith('/api/')) return r.fulfill({ json: donnees[u.pathname] || {} });
  }
  refus.push(q.method() + ' ' + u.pathname);
  return r.abort();
}
function simuler(lg) {
  localStorage.setItem('rtkc.lang', lg);
  localStorage.setItem('rtkc.animations', 'off');
  window.intentions = [];
  let canal = null;
  const lire = window.fetch;
  window.fetch = async (entree, options) => {
    const req = new Request(entree, options), chemin = new URL(req.url).pathname;
    if (req.method === 'GET') {
      if (chemin === '/api/vigie/maj') return Response.json({ prefs: { maj_canal: canal, maj_auto: 'jamais' } });
      return lire(req);
    }
    const corps = req.headers.get('content-type')?.includes('json') ? await req.json() : null;
    window.intentions.push([chemin, corps]);
    if (chemin === '/api/vigie/settings') canal = corps.maj_canal;
    return Response.json({ applied: true });
  };
}
async function verifier(ctx, lg, largeur) {
  const p = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(p);
  p.setDefaultTimeout(2200);
  p.on('pageerror', e => erreurs.push(e.message));
  p.on('console', m => { if (/Content Security Policy/i.test(m.text())) erreurs.push(m.text()); });
  const main = p.locator('[data-lang=' + lg + ']:visible main');
  const dlg = p.locator('.voile:visible');
  const intentions = () => p.evaluate(() => window.intentions);
  const ouverture = async (bouton, texte) => {
    await bouton.click();
    await dlg.waitFor();
    assert.match(await dlg.innerText(), texte);
    assert.equal(await dlg.locator('[data-non]').evaluate(b => b === document.activeElement), true);
    assert.ok(await dlg.evaluate(e => e.scrollWidth <= e.clientWidth + 1), 'dialogue sans débordement');
    assert.deepEqual(await intentions(), []);
  };
  const annuler = async (bouton, texte) => {
    await ouverture(bouton, texte);
    await dlg.locator('[data-non]').click();
    await dlg.waitFor({ state: 'detached' });
    assert.deepEqual(await intentions(), []);
    assert.ok(await bouton.evaluate(b => b === document.activeElement), 'retour au bouton');
  };
  const cas = async (page, nom, test) => {
    try {
      await p.goto(origine + '/vigie/' + page + '.html');
      await main.waitFor();
      await test();
      bons++;
      console.log('OK', lg, largeur, nom);
    } catch (e) {
      erreurs.push([lg, largeur, nom, e.message.slice(0, 130)]);
    }
  };
  await cas('reglages-station', 'Autorisation IGS', async () => {
    const sw = main.locator('[data-f=telechargement]');
    assert.match(await sw.getAttribute('aria-label'), lg === 'fr' ? /^Autoriser le téléchargement/ : /^Allow downloading/);
    await sw.click();
    assert.equal(await sw.getAttribute('aria-checked'), 'true');
    assert.deepEqual(await intentions(), []);
  });
  await cas('reglages-station', 'Lecture protégée', async () => {
    const sw = main.locator('[data-ra=lecture]');
    await annuler(sw, lg === 'fr' ? /réseau local/ : /local network/);
    assert.equal(await sw.getAttribute('aria-checked'), 'true');
    await sw.click();
    await dlg.locator('[data-oui]').click();
    await p.waitForFunction(() => window.intentions.length);
    assert.deepEqual(await intentions(), [['/api/settings/apply', { change: { op: 'ui_read_protect', enabled: false } }]]);
  });
  await cas('enregistrements', 'Jour et sortie ciblés', async () => {
    for (const n of [1, 2]) {
      const btn = main.locator('[data-suppr="essai' + n + '|0|20260101"]');
      await annuler(btn, new RegExp('2026-01-01[\\s\\S]*R' + n + ' · essai' + n + ' · (sortie n° |output #)1 · .*RTCM'));
    }
  });
  await cas('reglages-avance', 'Liens entre récepteurs', async () => {
    const sw = main.locator('[data-ra=chaines]');
    await annuler(sw, /essai1.*essai2/);
    assert.equal(await sw.getAttribute('aria-checked'), 'true');
    await sw.click();
    await dlg.locator('[data-oui]').click();
    await p.waitForFunction(() => window.intentions.length);
    assert.deepEqual(await intentions(), [['/api/vigie/settings/apply', { changes: [
      { op: 'secours_set', pipeline: 'essai1', from: ['voisine'] },
      { op: 'complete_set', pipeline: 'essai1', from: [] }
    ] }]]);
  });
  // neighbor_add crée une chaîne NTRIP non dérivée, sans sortie.
  const recepteurs = pipelines.map(q => ({ ...q, secours: [], complete: [] }));
  const voisins = async r => r.fulfill({ json: { station: {}, pipelines: [...recepteurs, voisine] } });
  await p.route('**/api/settings', voisins);
  await cas('reglages-avance', 'Secours sans boucle', async () => {
    const valeurs = selecteur => main.locator(selecteur + ' option').evaluateAll(l => l.map(o => o.value));
    assert.deepEqual(await valeurs('[data-form=modele] [data-f=a]'), ['essai1', 'essai2']);
    assert.deepEqual(await valeurs('[data-form=exp] [data-f=source]'), ['essai1', 'essai2']);
    await main.locator('[data-ra=secours]').click();
    await p.waitForFunction(() => window.intentions.length);
    assert.deepEqual(await intentions(), [['/api/vigie/settings/apply', { changes: [
      { op: 'secours_set', pipeline: 'essai1', from: ['voisine'] },
      { op: 'secours_set', pipeline: 'essai2', from: ['voisine'] }
    ] }]]);
  });
  recepteurs.pop();
  await cas('reglages-avance', 'Un récepteur et une voisine', async () => {
    for (const action of ['croise', 'chaines']) {
      assert.equal(await main.locator('[data-ra=' + action + ']').getAttribute('aria-disabled'), 'true');
    }
    assert.equal(await main.locator('[data-form=modele]').count(), 0);
    assert.deepEqual(await intentions(), []);
  });
  await p.unroute('**/api/settings', voisins);
  for (const canal of ['stable', 'essai']) {
    await cas('systeme-maj', 'Canal ' + canal, async () => {
      const btn = main.locator('[data-canal=' + canal + ']');
      const actif = async c => main.locator('[data-canal=' + c + '][aria-pressed=true]').waitFor();
      await btn.click();
      await actif(canal);
      await btn.click();
      await p.evaluate(() => new Promise(requestAnimationFrame));
      assert.deepEqual(await intentions(), [['/api/vigie/settings', { maj_canal: canal }]]);
      const defaut = main.locator('[data-canal=defaut]');
      await defaut.click();
      await actif('defaut');
      await defaut.click();
      assert.deepEqual(await intentions(), [['/api/vigie/settings', { maj_canal: canal }], ['/api/vigie/settings', { maj_canal: null }]]);
      assert.equal(await main.locator('[data-canal][aria-pressed=true]').count(), 1);
    });
  }
  await cas('systeme-maj', 'Fichier de mise à jour', async () => {
    const bouton = main.locator('[data-envoyer]');
    await bouton.click();
    assert.ok(await main.locator('[data-envoi]').innerText());
    assert.equal(await dlg.count(), 0);
    const fichier = main.locator('#majFichier');
    await fichier.setInputFiles({ name: 'demo.tar.gz', mimeType: 'application/gzip', buffer: Buffer.from('exemple') });
    await main.locator('#majManifeste').setInputFiles({ name: 'demo.json', mimeType: 'application/json', buffer: Buffer.from('{}') });
    await annuler(bouton, /demo\.tar\.gz.*demo\.json/);
    assert.match(await fichier.inputValue(), /demo\.tar\.gz$/);
    await ouverture(bouton, /demo\.tar\.gz/);
    await p.keyboard.press('Escape');
    await dlg.waitFor({ state: 'detached' });
    assert.deepEqual(await intentions(), []);
  });
  await cas('systeme-entretien', 'Maintenance', async () => {
    await main.locator('#mpipe').selectOption('essai2');
    const bouton = main.locator('#mopen');
    // La version sans confirmation n’est jamais activée, même en simulation.
    assert.equal(await bouton.getAttribute('aria-haspopup'), 'dialog');
    await annuler(bouton, /essai2/);
    assert.equal(await main.locator('#mpipe').inputValue(), 'essai2');
  });
  await p.close();
}
(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try {
    await Promise.all(['fr', 'en'].flatMap(lg => [390, 1440].map(async largeur => {
      const ctx = await nav.newContext({ locale: lg, serviceWorkers: 'block', viewport: { width: largeur, height: 900 } });
      await ctx.route('**/*', servir);
      await ctx.routeWebSocket('**/*', () => refus.push('WebSocket'));
      await ctx.addInitScript(simuler, lg);
      try { await verifier(ctx, lg, largeur); } finally { await ctx.close(); }
    })));
  } finally { await nav.close(); }
  console.log('Réussites', bons, 'Écarts', erreurs.length, 'Requêtes refusées', refus.length);
  assert.deepEqual(refus, []);
  assert.deepEqual(erreurs, []);
})().catch(e => { console.error(e); process.exitCode = 1; });

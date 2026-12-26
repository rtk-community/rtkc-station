// SPDX-License-Identifier: AGPL-3.0-or-later
// node scripts/test-station-vigie-mobile.cjs --station http://127.0.0.1:PORT
// Seuls les fichiers Vigie sont lus sur la Station locale. Les données sont fictives.
'use strict';
const assert = require('node:assert/strict');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const i = process.argv.indexOf('--station');
assert(i > 1 && /^http:\/\/127\.0\.0\.1:\d+\/?$/.test(process.argv[i + 1]), '--station http://127.0.0.1:PORT attendu');
const base = new URL(process.argv[i + 1]).origin;
const montage = 'ESSAI_MONTAGE_LONG_SANS_ESPACES_0123456789';
const boitier = 'station-exemple-avec-un-nom-particulierement-long';
const nom = 'RécepteurAvecUnLibelléTrèsLongSansEspaces';
const pipelines = ['essai1', 'essai2', 'essai3', 'essai4'].map((id, k) => ({
  id, label: k === 3 ? nom : 'Récepteur ' + (k + 1),
  inputs: [{ kind: 'tcp', state: 'receiving', last_frame_ms: Date.now() }],
  outputs: [{ kind: 'ntrip', state: 'connected', label: 'ntrip v2 caster.example:2101/' + montage,
    freshness: { late: true, pending_age_ms: 7400, max_age_ms: 10000, stale_frames: 3, late_cuts: 1 } }]
}));
const donnees = {
  '/api/status': { name: 'Station', hub: { state: 'ok' }, pipelines, hubs: [{ pipeline: 'essai1', resources: {
    stream_advice: { body: { findings: [{ code: 'ESSAI', effect: 'Conseil simulé', station_patch: {} }] } }
  } }] },
  '/api/vigie': { pipelines, max_receivers: 4 },
  '/api/monitor': { host: { hostname: boitier } },
  '/api/settings': { station: {}, pipelines },
  '/api/login': { logged_in: true, configured: true },
  '/api/vigie/rovers': { known: true, local_casters: 1, rovers: [
    { id: 'abc', chain: 'essai1', mountpoint: montage, dist_km: 12.34, solution: 'fixed', since_ms: Date.now() }
  ] },
  '/api/vigie/rtcm': { known: true, outputs: [] },
  '/api/hub/exchanges': { exchanges: [
    { at_utc: new Date().toISOString(), method: 'GET', path: '/essai/' + montage, status: 200, ms: 123, sent: 2, received: 4, body: { montage } }
  ] }
};

// Les clics Playwright font défiler jusqu'à la cible. Mesurer les éléments avant toute interaction.
async function largeurUtile(bloc, selecteurs, diagnostic) {
  const erreurs = await bloc.evaluate((racine, selecteur) => {
    const problemes = [];
    for (const el of racine.querySelectorAll(selecteur)) {
      const r = el.getBoundingClientRect();
      if (!r.width || !r.height || r.left < -1 || r.right > innerWidth + 1 ||
          el.scrollWidth > el.clientWidth + 1 || el.scrollLeft !== 0) {
        problemes.push([el.tagName, el.className, el.textContent.trim().slice(0, 40),
          Math.round(r.left), Math.round(r.right), el.scrollWidth, el.clientWidth, el.scrollLeft]);
      }
    }
    return problemes;
  }, selecteurs);
  assert.deepEqual(erreurs, [], diagnostic + ' ' + JSON.stringify(erreurs));
}

async function simulation(nav, largeur, theme, nombre) {
  const ctx = await nav.newContext({ viewport: { width: largeur, height: largeur === 1440 ? 900 : 844 }, locale: 'fr-FR', serviceWorkers: 'block' });
  const api = { ...donnees };
  for (const chemin of ['/api/status', '/api/vigie', '/api/settings']) {
    api[chemin] = { ...api[chemin], pipelines: pipelines.slice(0, nombre) };
  }
  const erreurs = [];
  await ctx.route('**/*', (r) => {
    const req = r.request(), url = new URL(req.url());
    if (url.origin !== base || req.method() !== 'GET') {
      erreurs.push(req.method() + ' ' + url.pathname);
      return r.abort();
    }
    if (url.pathname.startsWith('/vigie/')) return r.continue();
    return r.fulfill({ json: api[url.pathname] || {} });
  });
  await ctx.addInitScript((t) => {
    localStorage.setItem('rtkc.lang', 'fr');
    localStorage.setItem('rtkc.theme', t);
    localStorage.setItem('rtkc.animations', 'off');
  }, theme);
  const page = await ctx.newPage();
  page.setDefaultTimeout(5000);
  page.on('pageerror', (e) => erreurs.push(page.url() + ' ' + e.message));
  const bloc = page.locator('[data-lang="fr"]');
  return { ctx, page, bloc, erreurs };
}

async function navigation(nav, largeur, theme, nombre) {
  const { ctx, page, bloc, erreurs } = await simulation(nav, largeur, theme, nombre);
  const format = largeur + ' px ' + theme + ' R1–R' + nombre;
  await page.goto(base + '/vigie/accueil.html');
  const pages = await page.evaluate(() => VIGIE_PAGES.filter(f =>
    !['mise-en-route.html', 'connexion.html'].includes(f) && !f.endsWith('-etats-vides.html')));
  assert.equal(new Set(pages).size, 37, '37 pages avec onglets');
  // Connexion est également accessible, mais dispose de son propre bouton sans onglets.
  for (const fichier of [...pages, 'connexion.html']) {
    if (fichier !== 'accueil.html' || !page.url().endsWith('/accueil.html')) await page.goto(base + '/vigie/' + fichier);
    const diagnostic = fichier + ' ' + format;
    const bouton = bloc.getByRole('button', { name: 'Fonctions', exact: true });
    await bouton.waitFor();
    await page.evaluate(() => document.fonts.ready);
    assert.equal(await bloc.locator('.app').first().evaluate(el => el.classList.contains('light')), theme === 'light', diagnostic);
    if (fichier !== 'connexion.html') assert.equal(await bloc.locator('.tabs a').count(), 6, diagnostic);
    if (fichier === 'accueil.html') assert.equal(await bloc.locator('.rxc[data-rx]').count(), nombre, diagnostic);
    await largeurUtile(bloc, '.tabs, .tabs a, .fonctions, .subs, .subs a, .rx, .rxc', diagnostic);
    await bouton.click();
    const index = page.getByRole('dialog', { name: 'Fonctions', exact: true });
    await index.locator('a[href="accueil.html"]').waitFor();
    await largeurUtile(index, '.index-barre, .index-groupes, .index-groupes a', diagnostic + ' index');
    assert.deepEqual(erreurs, [], diagnostic + ' ' + erreurs.join(', '));
  }
  await ctx.close();
  console.log('ok    navigation et index, 37 pages et Connexion, ' + format);
}

async function verifier(nav, largeur, theme) {
  const { ctx, page, bloc, erreurs } = await simulation(nav, largeur, theme, 4);
  await require("./vigie-ouvrir.cjs")(page);
  for (const fichier of ['accueil.html', 'reglages.html', 'etat-liaisons.html']) {
    await page.goto(base + '/vigie/' + fichier);
    await bloc.locator('.tabs').waitFor();
    await page.evaluate(() => document.fonts.ready);
    assert.equal(await page.locator('.app').first().evaluate((el) => el.classList.contains('light')), theme === 'light');
    const diagnostic = fichier + ' ' + largeur + ' px ' + theme;
    await largeurUtile(bloc, '.tabs, .tabs a, .tabs .fonctions, .subs, .subs a, .rx, .rxc', diagnostic);
    assert.equal(await bloc.locator('.tabs a').count(), 6);
    assert.equal(await bloc.locator('.tabs .fonctions').count(), 1);
    if (fichier === 'accueil.html') assert.equal(await bloc.locator('.rx .rxc[data-rx]').count(), 4);
    if (fichier === 'reglages.html') assert.match(await bloc.locator('.subs a[href="reglages-r4.html"]').innerText(), new RegExp(nom));
    if (fichier !== 'etat-liaisons.html') continue;
    assert.equal(await bloc.locator('.subs a[href="etat-journal.html"]').count(), 1);
    assert.equal(await bloc.locator('.chemin-liaisons .etape-liaison').count(), 5);
    assert((await bloc.locator('.chemin-liaisons').innerText()).includes(boitier));
    const tables = '.tbl, .tbl table, .tbl tbody tr, .tbl td';
    await largeurUtile(bloc, '.chemin-liaisons, .etape-liaison, .etape-liaison > div, ' + tables, diagnostic);
    const lignes = bloc.locator('section.c7 tbody tr');
    assert.equal(await lignes.count(), 4);
    const texte = await lignes.last().innerText();
    for (const valeur of [nom, montage, 'En retard', '7,4 s']) assert(texte.includes(valeur), texte);
    assert.match(await bloc.locator('section.c5 tbody tr').innerText(), /fixe RTK/);
    assert.match(await bloc.locator('main').innerText(), /coupures pour retard : 1/);
    assert(await bloc.locator('[data-conseil="essai1"]').isVisible());
    await largeurUtile(bloc, '[data-conseil]', diagnostic + ' conseil');
    await bloc.locator('[data-echanges] summary').click();
    await bloc.locator('tr[data-echange]').waitFor();
    await largeurUtile(bloc, tables, diagnostic + ' échanges');
    await bloc.locator('tr[data-echange]').click();
    await bloc.locator('td pre').waitFor();
    assert((await bloc.locator('td pre').innerText()).includes(montage));
    await largeurUtile(bloc, tables + ', td pre', diagnostic + ' détails');
  }
  await ctx.close();
  assert.deepEqual(erreurs, []);
  console.log('ok    navigation, quatre récepteurs et Liaisons, ' + largeur + ' px ' + theme);
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try {
    for (const largeur of [390, 360]) for (const theme of ['light', 'dark']) await verifier(nav, largeur, theme);
    for (const nombre of [1, 4]) for (const largeur of [390, 1440]) {
      for (const theme of ['light', 'dark']) await navigation(nav, largeur, theme, nombre);
    }
  } finally { await nav.close(); }
})().catch((e) => { console.error(e); process.exitCode = 1; });

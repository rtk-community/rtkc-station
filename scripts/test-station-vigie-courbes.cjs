// SPDX-License-Identifier: AGPL-3.0-or-later
// node scripts/test-station-vigie-courbes.cjs --station http://127.0.0.1:PORT
// Station locale, réponses synthétiques au format de cs_close dans st_vigie.c.
'use strict';
const assert = require('node:assert/strict');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const base = process.argv[process.argv.indexOf('--station') + 1];
assert.match(base, /^http:\/\/127\.0\.0\.1:\d+$/);

const fin = Date.UTC(2026, 11, 22, 12, 0), pas = 300000;
const t = i => fin - (287 - i) * pas;
const serie = [];
let bruit = 7;
function valeur(n) {
  bruit = bruit * 16807 % 2147483647;
  return Math.round((n + 0.8 * (bruit / 2147483647 - 0.5)) * 10) / 10;
}
for (let i = 0; i < 288; i++) {
  // Absence totale entre 20 h 05 et 20 h 10, Galileo manquant entre 5 h 05 et 6 h.
  if (i === 96 || i === 97) continue;
  const creux = Math.max(0, 1 - Math.abs(i - 129) / 16);
  const cn0 = {G: valeur(41.8 - 3.8 * creux), R: valeur(37.1 - 2.4 * creux)};
  if (i < 204 || i > 215) cn0.E = valeur(44 - 3.2 * creux);
  if (i < 281) cn0.C = valeur(39 - 2.7 * creux);
  serie.push({ t: t(i), chain: 'tube', cn0 });
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  const erreurs = [];
  try {
    const ctx = await nav.newContext({ locale: 'fr-FR', timezoneId: 'UTC', serviceWorkers: 'block' });
    const page = await ctx.newPage();
    await require("./vigie-ouvrir.cjs")(page);
    page.setDefaultTimeout(5000);
    page.on('pageerror', e => erreurs.push(e.message));
    await page.clock.setFixedTime(new Date(fin));
    const pipelines = [{id:'tube', label:'Essai', inputs:[], outputs:[]}];
    let points = serie.slice().reverse(), lectures = [];
    await ctx.route('**/*', route => {
      const req = route.request(), url = new URL(req.url()), path = url.pathname;
      if (url.origin !== base || req.method() !== 'GET') {
        erreurs.push(req.method() + ' ' + path);
        return route.abort();
      }
      if (path.startsWith('/vigie/')) return route.continue();
      lectures.push(path);
      const api = {
        '/api/status': {name:'Essai', now_ms:fin, pipelines},
        '/api/vigie': {pipelines},
        '/api/agents': {diagnoses:[]},
        '/api/flux/constellations': {chain:'tube', enabled:true, step_s:300, hours:24, points}
      };
      return route.fulfill({ json: api[path] || {} });
    });
    const panneau = page.locator('main section.c7').first();
    const tracés = panneau.locator('svg.draw path[stroke-dasharray]');
    const tableau = panneau.locator('table');
    const ouvrir = async (largeur, langue = 'fr') => {
      lectures = [];
      await page.setViewportSize({width: largeur, height: 900});
      if (page.url().startsWith(base)) await page.evaluate(lg => localStorage.setItem('rtkc.lang', lg), langue);
      await page.goto(base + '/vigie/flux-qualite.html');
      await panneau.waitFor();
      await page.evaluate(() => document.fonts.ready);
      assert.equal(lectures.length, 7);
      assert.equal(lectures.filter(x => x === '/api/flux/constellations').length, 1);
    };
    const decoupes = [];
    for (const largeur of [1440,390]) {
      await ouvrir(largeur);
      const segments = await tracés.evaluateAll(ls => ls.map(l => (l.getAttribute('d').match(/M/g) || []).length));
      decoupes.push(segments);
      console.log(largeur, 'px · segments GPS, Galileo, GLONASS, BeiDou', segments, '· tableaux', await tableau.count());
      assert(await panneau.evaluate(el => el.scrollWidth <= el.clientWidth + 1));
    }
    for (const segments of decoupes) assert.deepEqual(segments, [2,3,2,2], 'aucun trait entre deux fenêtres non consécutives');
    const lignes = tableau.locator('tbody tr');
    assert.equal(await lignes.count(), 4);
    for (const [k, i] of Object.entries({G:0,E:1,R:2,C:3})) {
      const utiles = serie.filter(p => p.cn0[k] !== undefined);
      const vals = utiles.map(p => p.cn0[k]);
      const nf = v => v.toFixed(1).replace('.', ',');
      const texte = await lignes.nth(i).innerText();
      for (const attendu of [nf(vals.at(-1)), nf(Math.min(...vals)), nf(Math.max(...vals)),
        String(vals.length), k === 'C' ? '11:25' : '12:00']) assert(texte.includes(attendu), texte);
    }
    // Une mesure isolée est un point. Une absence n'est pas un zéro.
    points = [{ t:fin, chain:'tube', cn0:{G:null,E:0} }, { t:t(120), chain:'tube', cn0:{R:38.2} },
      { t:t(120), chain:'tube', cn0:{R:38.2} }, { t:fin+pas, chain:'tube', cn0:{G:84} },
      { t:t(-1), chain:'tube', cn0:{G:84} }, { t:t(17), chain:'autre', cn0:{G:84} }];
    await ouvrir(390, 'en');
    assert.equal(await lignes.count(), 2);
    assert.equal(await panneau.locator('svg.draw [data-isole]').count(), 2);
    assert.match(await lignes.nth(0).innerText(), /0\.0/);
    assert.match(await lignes.nth(1).innerText(), /38\.2/);
    assert.equal(await lignes.nth(1).locator('td').last().innerText(), '1');
    points = [{ t:fin, cn0:{G:null, E:'inconnu'} }];
    await page.reload();
    await panneau.locator('.vide').waitFor();
    assert.equal(await tableau.count(), 0);
    assert.deepEqual(erreurs, []);
    console.log('ok    valeurs, heures, lacunes, changement de langue, mesures isolées et absentes');
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

// SPDX-License-Identifier: AGPL-3.0-or-later
// node scripts/test-station-vigie-graphiques.cjs --station http://127.0.0.1:PORT
// Les durées sont indicatives. Les assertions portent sur l'ordre des lectures
// et les données de la carte et des courbes, indépendamment de la machine.
'use strict';
const assert = require('node:assert/strict');
const {setTimeout: attendre} = require('node:timers/promises');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const base = process.argv[process.argv.indexOf('--station') + 1];
assert.match(base, /^http:\/\/127\.0\.0\.1:\d+$/);

const ciel = 'etat-ciel.html', qualite = 'flux-qualite.html#r2';
const status = '/api/status', identite = '/api/vigie', carte = '/api/flux/skymap', courbes = '/api/flux/constellations';
const systemes = ['G','R','E','C'];
const sky = Array.from({length: 64}, (_, i) => ({
  sat: systemes[i % 4] + String(Math.floor(i / 4) + 1).padStart(2, '0'),
  az: i * 31 % 360, el: i * 7 % 85, cnr: {L1: 30 + i % 12}
}));
// Objets fournis par st_vigie_skymap, 36 colonnes et 9 lignes par pas de 10°.
function cases(id) {
  return Array.from({length: 324}, (_, i) => ({
    az: (i % 36) * 10, el: Math.floor(i / 36) * 10, cn0: id === 'rx2' ? 42 : 31, n: 10
  }));
}
function points(id) {
  const fin = Date.now();
  return Array.from({length: 288}, (_, i) => ({
    chain: id, t: fin - i * 300000,
    cn0: Object.fromEntries(systemes.map((k, j) => [k, 36 + j + Math.sin(i / 8)]))
  }));
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  const erreurs = [], bilans = [];
  try {
    const ctx = await nav.newContext({ viewport: { width: 390, height: 844 }, locale: 'fr-FR', serviceWorkers: 'block' });
    const p = await ctx.newPage();
    await require("./vigie-ouvrir.cjs")(p);
    p.setDefaultTimeout(7500);
    p.on('pageerror', e => erreurs.push(e.message));
    let essais, lent, ancien = false, ordreInverse = false, ponderee = false;
    await ctx.route('**/*', async r => {
      const req = r.request(), u = new URL(req.url()), path = u.pathname;
      if (u.origin !== base || req.method() !== 'GET') {
        erreurs.push(req.method() + ' ' + path);
        return r.abort();
      }
      const journal = essais;
      if (path.startsWith('/vigie/')) {
        if (path.endsWith('.ttf')) { journal.push(path.split('/').pop()); await attendre(100); }
        return r.continue();
      }
      journal.push(path + u.search);
      await attendre(path === lent ? 300 : path === status || path === identite ? 60 :
        path === carte || path === courbes ? 180 : 50);
      journal.push('fin ' + path);
      const pipelines = [1, 2].map(n => ({ id: 'rx' + n, label: 'Essai R' + n, inputs: [], outputs: [], sky }));
      const id = u.searchParams.get('chain');
      let json = {};
      if (path === status) json = { name: 'Essai', pipelines };
      if (path === identite) json = { pipelines: ordreInverse ? pipelines.reverse() : pipelines };
      if (path === carte) json = { enabled: true, chains: (id ? [id] : ['rx1','rx2']).map(id => ({
        id, cells: ponderee ? [{ az: 0, el: 0, cn0: 32, n: 1 }, { az: 10, el: 10, cn0: 44, n: 3 }] :
          ancien ? cases(id).map(c => [c.az, c.el, c.cn0, c.n]) : cases(id)
      })) };
      if (path === courbes) json = { enabled: true, chain: id, points: points(id) };
      if (path === '/api/agents') json = { diagnoses: [] };
      return r.fulfill({ json });
    });
    // Mesurer depuis la navigation jusqu'à l'insertion des dessins, puis jusqu'à
    // deux trames après la fin des entrées en scène des panneaux et des polices.
    await ctx.addInitScript(() => {
      document.addEventListener('vigie:rendu', async () => {
        const main = document.querySelector('[data-lang]:not([hidden]) main');
        if (!main?.querySelector('svg[viewBox="-124 -124 248 248"]')) return;
        const donnees = performance.now();
        const dessin = main.querySelector('svg.draw');
        const coupe = dessin && getComputedStyle(dessin).clipPath;
        const animations = main.getAnimations({subtree:true}).filter(a => Number.isFinite(a.effect.getComputedTiming().endTime));
        await Promise.all([document.fonts.ready, ...animations.map(a => a.finished)]);
        requestAnimationFrame(() => requestAnimationFrame(() => {
          window.resultat = { donnees, complet: performance.now(), animations: animations.length, coupe };
        }));
      }, {once:true});
    });
    const valeur = () => p.locator('main svg[viewBox="-124 -124 248 248"] path title').allTextContents();
    for (const nom of [qualite, ciel]) {
      const tours = [];
      lent = nom === qualite ? identite : null;
      for (let i = 0; i < 5; i++) {
        essais = [];
        if (i) await p.reload();
        else await p.goto(base + '/vigie/' + nom);
        await p.waitForFunction(() => window.resultat);
        const t = await p.evaluate(() => window.resultat);
        assert.equal(essais.filter(x => x === status).length, 1, 'nouvelle ouverture');
        tours.push(t);
        const polices = essais.filter(x => x.endsWith('.ttf'));
        assert.equal(new Set(polices).size, polices.length);
        if (nom === qualite) {
          const valeurs = await valeur();
          const lignes = await p.locator('main svg.draw path[stroke-dasharray]').evaluateAll(ls =>
            ls.map(l => l.getAttribute('d').match(/[ML]/g).length));
          bilans.push({ essais, valeurs, lignes, coupe: t.coupe });
          if (!i) console.log(nom, 'secteurs avec valeur', valeurs.filter(v => v.includes('dB-Hz')).length,
            'points par courbe', lignes, 'polices', polices, 'ordre', essais.filter(x => !x.endsWith('.ttf')));
        } else {
          assert.equal(await p.locator('main svg[viewBox="-124 -124 248 248"] text').count(), 68);
          assert.equal(await p.locator('main section.c7 div[title*="dB-Hz"]').count(), 64);
          if (!i) console.log(nom, 'polices', polices, 'ordre', essais.filter(x => !x.endsWith('.ttf')));
        }
      }
      const med = cle => Math.round(tours.map(t => t[cle]).sort((a,b) => a - b)[2]);
      console.log(nom, '5 ouvertures · dessins', med('donnees'), 'ms · panneaux complets', med('complet'), 'ms', JSON.stringify(tours));
    }
    for (const b of bilans) {
      assert.equal(b.valeurs.length, 36);
      assert(b.valeurs.every(v => /42,0 dB-Hz/.test(v)), '36 secteurs R2 au format de la Station C');
      assert.deepEqual(b.lignes, [288, 288, 288, 288]);
      assert.equal(b.coupe, 'none', 'les mesures récentes ne sont pas cachées pendant le tracé');
      for (const chemin of [courbes, carte]) {
        const lecture = chemin + '?chain=rx2&hours=24';
        assert.equal(b.essais.filter(x => x.startsWith(chemin)).length, 1);
        assert(b.essais.includes(lecture) && b.essais.indexOf(lecture) < b.essais.indexOf('fin ' + identite));
      }
    }
    lent = status;
    ancien = true;
    essais = [];
    await p.goto(base + '/vigie/' + qualite);
    await p.waitForFunction(() => window.resultat);
    assert((await valeur()).every(v => /42,0 dB-Hz/.test(v)), 'compatibilité des cases en tableaux');
    assert(essais.indexOf(carte + '?chain=rx2&hours=24') < essais.indexOf('fin ' + status));
    await p.locator('a[href="#r1"]').click();
    await p.locator('main svg path title').filter({hasText:'31,0 dB-Hz'}).first().waitFor({state:'attached'});
    assert((await valeur()).every(v => /31,0 dB-Hz/.test(v)));
    ordreInverse = true;
    ancien = false;
    await p.reload();
    await p.locator('a[href="#r2"]').click();
    await p.locator('main svg path title').filter({hasText:'42,0 dB-Hz'}).first().waitFor({state:'attached'});
    assert((await valeur()).every(v => /42,0 dB-Hz/.test(v)), 'ordre du sélecteur courant');
    await p.emulateMedia({ reducedMotion: 'reduce' });
    ordreInverse = false;
    ponderee = true;
    await p.reload();
    await p.waitForFunction(() => window.resultat);
    const secteurs = await valeur();
    assert.equal(secteurs.length, 36);
    assert.deepEqual(secteurs.filter(v => v.includes('dB-Hz')), ['41,0 dB-Hz'], 'moyenne pondérée, cases absentes sans valeur');
    assert.equal(await p.evaluate(() => window.resultat.animations), 0);
    assert.deepEqual(erreurs, []);
    console.log('ok    deux formats, deux ordres de lecture, changement de récepteur et réordonnancement');
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

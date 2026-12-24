// SPDX-License-Identifier: AGPL-3.0-or-later
// Affichage honnête des mesures (pages « Position », « Ciel et signal », « Accueil », « Flux »), dans Chromium.
// Les pages sont lues dans leur dossier et toutes les réponses de la Station sont simulées : aucune Station,
// aucun réseau. Vérifie :
//   - position : seules les mesures du contrôle de position sont tracées en millimètres ; le calcul autonome
//     (précision du mètre) est dit en mètres, sans courbe ;
// en français et en anglais, thèmes clair et sombre, à 390 px de large, textes échappés.
// Lancé par « make test-station-reseau ».
// Usage : node scripts/test-station-vigie-affichage.cjs --vigie c_port/station-reseau/vigie --pages PAGES.JS [--captures DOSSIER]
'use strict';
const fs = require('node:fs');
const path = require('node:path');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }

const arg = (n) => { const i = process.argv.indexOf('--' + n); return i > 0 ? process.argv[i + 1] : null; };
const VIGIE = arg('vigie'), PAGES = arg('pages'), CAPTURES = arg('captures'), BASE = 'http://127.0.0.1:9';
if (!VIGIE || !PAGES) { console.error('usage : --vigie DOSSIER --pages PAGES.JS'); process.exit(2); }

let n = 0, echecs = 0;
function eq(obtenu, attendu, quoi) {
  const a = JSON.stringify(obtenu), b = JSON.stringify(attendu);
  n++;
  if (a === b) { console.log('ok    ' + quoi); } else { echecs++; console.log('ÉCHEC ' + quoi + ' : ' + a + ' au lieu de ' + b); }
}
const ok = (cond, quoi) => eq(!!cond, true, quoi);

const PIEGE = '<img src=x onerror="window.piege=1">';
const MAINTENANT = Math.floor(Date.now() / 300000) * 300000;

// Station simulée : un récepteur « r », au nom piégé ; `plus` remplace ou ajoute des réponses.
function reponses(plus, sky) {
  return {
    '/api/status': { name: 'Essai', now_ms: MAINTENANT, logged_in: true,
      pipelines: [{ id: 'r', active_input: 0, inputs: [{ label: 'série', state: 'receiving', frames: 10 }], outputs: [], sky: sky || [], obs: {}, types: {} }] },
    '/api/vigie': { max_receivers: 4, pipelines: [{ id: 'r', label: PIEGE, mountpoint: 'ESSAI' }] },
    '/api/login': { configured: true, logged_in: true },
    '/api/position': { precise: true, pipelines: [{ id: 'r', declared: true, llh: [47, 1, 100], ecef: [1, 2, 3], frame: 'ETRF2000' }] },
    ...plus
  };
}

async function voir(nav, page, rep, o, geste) {
  const { langue = 'fr', theme = 'clair', largeur = 1280 } = o || {};
  const ctx = await nav.newContext({ viewport: { width: largeur, height: 900 }, locale: langue, timezoneId: 'Europe/Paris', reducedMotion: 'reduce' });
  await ctx.addInitScript(([l, t]) => { localStorage.setItem('rtkc.lang', l); localStorage.setItem('rtkc.theme', t); }, [langue, theme === 'clair' ? 'light' : 'dark']);
  const pr = await ctx.newPage(), quoi = page + ' ' + langue + ' ' + theme + ' ' + largeur + ' px';
  pr.setDefaultTimeout(15000);
  pr.on('pageerror', (e) => eq(e.message, null, quoi + ' : erreur de script'));
  await ctx.route('**/*', async (r) => {
    const u = new URL(r.request().url());
    if (u.origin !== BASE) return r.abort();
    if (u.pathname.startsWith('/api/')) return r.fulfill({ json: rep[u.pathname] || {} });
    const nom = path.basename(u.pathname), f = nom === 'pages.js' ? PAGES : path.join(VIGIE, nom);
    return fs.existsSync(f) ? r.fulfill({ path: f }) : r.fulfill({ status: 404, body: '' });
  });
  try {
    await pr.goto(BASE + '/vigie/' + page);
    const main = pr.locator('[data-lang="' + langue + '"] main');
    await main.locator('h1').waitFor();
    eq(await pr.evaluate((l) => document.querySelector('[data-lang="' + l + '"] .app').classList.contains('light'), langue), theme === 'clair', quoi + ' : thème appliqué');
    await geste(main, pr, quoi);
    ok(await pr.evaluate(() => document.documentElement.scrollWidth <= innerWidth), quoi + ' : pas de défilement horizontal');
    ok(await pr.evaluate(() => !window.piege && !document.querySelector('main img')), quoi + ' : textes échappés');
    if (CAPTURES) await pr.screenshot({ path: path.join(CAPTURES, quoi.replace(/\W+/g, '-') + '-' + n + '.png'), fullPage: true });
  } catch (e) {
    eq(e.message.split('\n')[0], null, quoi + ' : page impossible');
  } finally { await ctx.close(); }
}
const VUES = [{}, { langue: 'en', theme: 'sombre' }, { largeur: 390 }, { langue: 'en', theme: 'sombre', largeur: 390 }];
const carte = (main, titre) => main.locator('section.p').filter({ has: main.page().getByRole('heading', { name: titre, exact: true }) });
const texte = async (l) => (await l.innerText()).replace(/\s+/g, ' ');

// ---- Position : un point toutes les 5 min ; autonome = 1,2 m et −2,6 m, contrôle de position = quelques mm.
const point = (ageMin, src, enu) => ({ t: MAINTENANT - ageMin * 60000, chain: 'r', src, enu_m: enu, sigma_enu_m: null, fixed_pct: null, state: null });
const autonome = (de, a) => Array.from({ length: (de - a) / 5 }, (_, i) => point(de - i * 5, 'spp', [1.2345, -0.5, -2.61]));
const controle = (de, a) => Array.from({ length: (de - a) / 5 }, (_, i) => point(de - i * 5, 'pilier', [0.003, -0.004, 0.006]));
const historique = (points) => ({ '/api/pilier/history': { points, hours: 24, step_s: 300, enabled: true, chain: null } });
const TITRE_ECART = { fr: 'Écart à la référence', en: 'Offset from the reference' };

async function position(nav) {
  for (const v of VUES) {
    const en = v.langue === 'en';
    await voir(nav, 'etat-position.html', reponses(historique(autonome(600, 0))), v, async (main, pr, quoi) => {
      const c = carte(main, TITRE_ECART[v.langue || 'fr']), t = await texte(c);
      eq(await c.locator('svg.draw').count(), 0, quoi + ' : calcul autonome seul, aucune courbe');
      ok(!/\d mm\b/.test(t), quoi + ' : calcul autonome seul, aucune valeur en millimètres');
      ok(en ? /metre-level precision/.test(t) && /does not show a movement of the antenna/.test(t) : /précision du mètre/.test(t) && /ne montre pas un mouvement de l'antenne/.test(t),
        quoi + ' : précision du calcul autonome dite');
      ok(t.includes(en ? '+1.2 m' : '+1,2 m') && t.includes(en ? '−2.6 m' : '−2,6 m'), quoi + ' : valeurs en mètres');
      ok(!/alert|alarm/i.test(t), quoi + ' : calcul autonome seul, aucune alerte');
    });
    // Contrôle de position de −10 h à −5 h, puis calcul autonome : la courbe reste à l'échelle du millimètre.
    await voir(nav, 'etat-position.html', reponses(historique([...autonome(900, 600), ...controle(600, 300), ...autonome(300, 0)])), v, async (main, pr, quoi) => {
      const c = carte(main, TITRE_ECART[v.langue || 'fr']), t = await texte(c);
      const traces = await c.locator('svg.draw path[stroke-dasharray]').evaluateAll((l) => l.map((p) => p.getAttribute('d').match(/[ML]/g).length));
      eq(traces, [60, 60, 60], quoi + ' : seules les 60 mesures du contrôle de position sont tracées');
      ok(t.includes('+15') && t.includes('5 mm') && t.includes('+6 mm') && !/\d{3,} mm/.test(t), quoi + ' : échelle et valeurs du contrôle de position');
      ok(en ? /Last measurement of the position check/.test(t) && /not plotted here/.test(t) : /Dernière mesure du contrôle de position/.test(t) && /n'est pas tracé ici/.test(t),
        quoi + ' : dernière mesure datée, calcul autonome signalé');
    });
  }
  await voir(nav, 'etat-position.html', reponses(historique(controle(600, 0))), {}, async (main, pr, quoi) => {
    const c = carte(main, TITRE_ECART.fr), t = await texte(c);
    eq(await c.locator('svg.draw').count(), 1, quoi + ' : contrôle de position seul, courbe tracée');
    ok(!/autonome|Dernière mesure/.test(t), quoi + ' : contrôle de position seul, aucune note');
  });
  await voir(nav, 'etat-position.html', reponses(historique([])), {}, async (main, pr, quoi) =>
    ok((await texte(main)).includes('La courbe de l\'écart sur 24 heures apparaîtra ici'), quoi + ' : aucun relevé, dit'));
  // Accueil : cible en millimètres ; catalogue des états : la courbe n'existe pas encore.
  const points = (main) => main.locator('svg[viewBox="-50 -50 100 100"] circle[r="1.300"]').count();
  await voir(nav, 'accueil.html', reponses(historique(autonome(600, 0))), {}, async (main, pr, quoi) => {
    await main.locator('svg[viewBox="-50 -50 100 100"]').waitFor();
    eq(await points(main), 0, quoi + ' : cible sans point du calcul autonome');
  });
  await voir(nav, 'accueil.html', reponses(historique([...autonome(600, 300), ...controle(300, 0)])), {}, async (main, pr, quoi) => {
    await main.locator('svg[viewBox="-50 -50 100 100"]').waitFor();
    eq(await points(main), 60, quoi + ' : cible avec les seules mesures du contrôle de position');
  });
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try {
    await position(nav);
  } finally { await nav.close(); }
  console.log(n + ' vérifications, ' + echecs + ' échec(s)');
  process.exit(echecs ? 1 : 0);
})().catch((e) => { console.error(e); process.exit(1); });

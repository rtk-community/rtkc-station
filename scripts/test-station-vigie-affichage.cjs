// SPDX-License-Identifier: AGPL-3.0-or-later
// Affichage honnête des mesures (pages « Position », « Ciel et signal », « Accueil », « Flux »), dans Chromium.
// Les pages sont lues dans leur dossier et toutes les réponses de la Station sont simulées : aucune Station,
// aucun réseau. Vérifie :
//   - position : seules les mesures du contrôle de position sont tracées en millimètres ; le calcul autonome
//     (précision du mètre) est dit en mètres, sans courbe ;
//   - ciel : une direction n'est signalée que face aux autres directions à la même hauteur ; un ciel simulé
//     normal, plus faible sur l'horizon, ne signale rien, même avec des satellites géostationnaires ;
//   - mots : un satellite dont le signal est mesuré est dit « signal reçu », jamais « utilisé » ;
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
  await require("./vigie-ouvrir.cjs")(pr);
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
    const largeurPage = await pr.evaluate(() => {
      if (document.documentElement.scrollWidth <= innerWidth) return [];
      const hors = Array.from(document.querySelectorAll('main *')).filter(x =>
        !x.closest('.tbl') && x.getBoundingClientRect().right > innerWidth + 1);
      return [document.documentElement.scrollWidth, ...hors.slice(0, 5).map(x =>
        [x.tagName, x.id || x.className, x.textContent.trim().slice(0, 50)])];
    });
    eq(largeurPage, [], quoi + ' : pas de défilement horizontal');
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
  // Grand écart autonome (seuils de la Station : 5 m à l'horizontale, 10 m en hauteur) : jamais dit normal.
  const NORMAL = /est normal|is normal/, GRAND = /dépasse sa précision normale.*vérifiez la position déclarée|beyond its normal precision.*check the declared position/;
  for (const v of VUES) {
    await voir(nav, 'etat-position.html', reponses(historique([...autonome(600, 5), point(0, 'spp', [48.2, -31.7, 112.4])])), v, async (main, pr, quoi) => {
      const c = carte(main, TITRE_ECART[v.langue || 'fr']), t = await texte(c);
      ok(GRAND.test(t) && !NORMAL.test(t), quoi + ' : grand écart autonome, vérification demandée, pas dit normal');
      ok(/\+112[.,]4 m/.test(t) && !/\d mm\b/.test(t) && await c.locator('svg.draw').count() === 0, quoi + ' : grand écart autonome en mètres, sans courbe');
    });
  }
  for (const [enu, grand] of [[[2.9, 3.9, 9.9], false], [[4, 4, 0], true], [[0, 0, -10.1], true]]) {
    await voir(nav, 'etat-position.html', reponses(historique([point(0, 'spp', enu)])), {}, async (main, pr, quoi) => {
      const t = await texte(carte(main, TITRE_ECART.fr));
      eq([GRAND.test(t), NORMAL.test(t)], [grand, !grand], quoi + ' : seuils du calcul autonome, ' + enu.join(' / ') + ' m');
    });
  }
  for (const [points, grand] of [[[...controle(600, 300), point(0, 'spp', [48, 0, 0])], true], [[point(400, 'spp', [48, 0, 0]), ...controle(300, 0)], false]]) {
    await voir(nav, 'etat-position.html', reponses(historique(points)), {}, async (main, pr, quoi) =>
      eq(GRAND.test(await texte(carte(main, TITRE_ECART.fr))), grand, quoi + ' : grand écart autonome ' + (grand ? 'après' : 'avant') + ' le contrôle de position'));
  }
  // Contrôle de position de plus de 24 heures : hors de la courbe, seul le calcul autonome récent est dit.
  await voir(nav, 'etat-position.html', reponses(historique([...controle(2000, 1500), ...autonome(300, 0)])), {}, async (main, pr, quoi) => {
    const c = carte(main, TITRE_ECART.fr);
    eq(await c.locator('svg.draw').count(), 0, quoi + ' : contrôle de position de plus de 24 heures, aucune courbe');
    ok(/précision du mètre/.test(await texte(c)), quoi + ' : contrôle de position de plus de 24 heures, calcul autonome dit');
  });
  // Page « états sans donnée » : la courbe de l'écart est vide avec le seul calcul autonome.
  for (const [points, etat] of [[autonome(600, 0), 'vide'], [controle(600, 0), 'a des données']]) {
    await voir(nav, 'etat-etats-vides.html', reponses(historique(points)), {}, async (main, pr, quoi) =>
      ok((await texte(main.locator('.cath').filter({ has: pr.getByRole('heading', { name: TITRE_ECART.fr, exact: true }) }))).endsWith('en ce moment : ' + etat), quoi + ' : courbe de l\'écart, « ' + etat + ' »'));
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

// ---- Ciel : 24 heures de satellites simulés (orbites circulaires, base à 47° N, un relevé par minute compté
// pour six), signal qui baisse vers l'horizon, écarts entre satellites et bruit tirés d'une suite fixe.
function hasard(graine) {
  let a = graine >>> 0;
  return () => { a = (a + 0x6D2B79F5) >>> 0; let t = Math.imul(a ^ a >>> 15, 1 | a); t = t + Math.imul(t ^ t >>> 7, 61 | t) ^ t; return ((t ^ t >>> 14) >>> 0) / 4294967296; };
}
// `masque` : azimut de début, largeur et hauteur du secteur affaibli de 12 dB (ou muet).
function cielSimule(graine, masque) {
  const u = hasard(graine), g = () => Math.sqrt(-2 * Math.log(1 - u())) * Math.cos(2 * Math.PI * u()), R = Math.PI / 180, sats = [];
  const ajouter = (nb, plans, a, inc, T, ecart) => { for (let i = 0; i < nb; i++) sats.push({ a, inc: inc * R, T, O: (i % plans) * 360 / plans * R + graine, M: u() * 2 * Math.PI, ecart: ecart + 1.5 * g() }); };
  ajouter(31, 6, 26560, 55, 43082, 0); ajouter(24, 3, 29600, 56, 50685, 1); ajouter(24, 3, 25510, 64.8, 40544, -1); ajouter(24, 3, 27900, 55, 46404, 0);
  for (const l of [5, -8, 25, 60]) sats.push({ geo: l * R, ecart: -5 });
  const s = new Array(324).fill(0), nb = new Array(324).fill(0), la = 47 * R;
  for (let t = 0; t < 86400; t += 60) for (const x of sats) {
    let X, Y, Z;
    if (x.geo !== undefined) { X = 42164 * Math.cos(x.geo); Y = 42164 * Math.sin(x.geo); Z = 0; }
    else {
      const m = x.M + 2 * Math.PI * t / x.T, O = x.O - 2 * Math.PI * t / 86164, c = Math.cos(m), q = Math.sin(m);
      X = x.a * (c * Math.cos(O) - q * Math.cos(x.inc) * Math.sin(O)); Y = x.a * (c * Math.sin(O) + q * Math.cos(x.inc) * Math.cos(O)); Z = x.a * q * Math.sin(x.inc);
    }
    X -= 6371 * Math.cos(la); Z -= 6371 * Math.sin(la);
    const nord = -X * Math.sin(la) + Z * Math.cos(la), haut = X * Math.cos(la) + Z * Math.sin(la), el = Math.asin(haut / Math.hypot(X, Y, Z)) / R;
    if (el < 0) continue;
    const az = (Math.atan2(Y, nord) / R + 360) % 360;
    const cn = 28 + 22 * (1 - Math.exp(-el / 18)) + x.ecart + g() - (masque && (az - masque.az + 360) % 360 < masque.large && el < masque.haut ? masque.muet ? 99 : 12 : 0);
    if (cn < 20) continue;
    const k = Math.min(8, Math.floor(el / 10)) * 36 + Math.min(35, Math.floor(az / 10));
    s[k] += cn; nb[k]++;
  }
  return nb.map((c, k) => ({ az: k % 36 * 10, el: Math.floor(k / 36) * 10, cn0: Math.round(s[k] / c * 10) / 10, n: c * 6 })).filter((c) => c.n);
}
const cases24 = (cells) => ({ '/api/flux/skymap': { hours: 24, enabled: true, chains: [{ id: 'r', cells }] } });
const TITRE_DIR = { fr: 'Directions où le signal est faible', en: 'Directions with a weak signal' };
const sat = (nom, az, el, cn) => ({ sat: nom, sys: nom[0], az, el, cnr: cn === null ? {} : { '1C': cn } });
// Ciel de l'instant : 24 satellites, le signal suit la hauteur. `retire` baisse ceux du sud-ouest ; sinon, les
// satellites bas sont tous à l'est, ce qui est normal.
const instant = (retire) => Array.from({ length: 24 }, (_, i) => {
  const az = i * 15, el = retire || az < 180 ? [5, 7, 9, 35][i % 4] : 50;
  return sat('GE'[i % 2] + String(i + 1).padStart(2, '0'), az, el, (el < 10 ? 32 : 45) - (retire && az >= 195 && az <= 255 ? 11 : 0));
});

async function ciel(nav) {
  const simules = [1, 2, 3].map((k) => cielSimule(k));
  ok(simules.every((c) => c.some((x) => x.cn0 < 35)), 'ciel simulé normal : des cases sous 35 dB-Hz, près de l\'horizon');
  for (const [k, cells] of simules.entries()) {
    await voir(nav, 'etat-ciel.html', reponses(cases24(cells), instant()), {}, async (main, pr, quoi) => {
      const t = await texte(carte(main, TITRE_DIR.fr));
      ok(/Cette comparaison ne signale aucune direction/.test(t) && !/Azimut/.test(t), quoi + ' : ciel normal ' + (k + 1) + ', rien de signalé');
      ok(!/Zone hachurée/.test(await texte(main)), quoi + ' : ciel normal ' + (k + 1) + ', satellites bas, aucune zone');
    });
  }
  // Vingt autres ciels normaux.
  for (let k = 4; k <= 23; k++) {
    await voir(nav, 'etat-ciel.html', reponses(cases24(cielSimule(k))), {}, async (main, pr, quoi) =>
      ok(/Cette comparaison ne signale aucune direction/.test(await texte(carte(main, TITRE_DIR.fr))), quoi + ' : ciel normal ' + k + ', rien de signalé'));
  }
  // Signal faible sur plus de la moitié de l'horizon : toutes les directions affaiblies sont signalées, elles seules.
  for (const v of VUES) for (const large of [180, 220, 270]) {
    const m = { az: 100, large, haut: 40 }, cells = cielSimule(1, m);
    const faibles = cells.filter((c) => c.n >= 30 && (c.az - m.az + 360) % 360 < large && c.el < m.haut).length;
    await voir(nav, 'etat-ciel.html', reponses(cases24(cells)), v, async (main, pr, quoi) => {
      const t = await texte(carte(main, TITRE_DIR[v.langue || 'fr'])), l = [...t.matchAll(/Azimuth? (\d+)°/g)], reste = /(?:Et|And) (\d+)/.exec(t);
      eq([l.length + Number(reste && reste[1]), l.every((a) => (a[1] - m.az + 360) % 360 < large)], [faibles, true], quoi + ' : horizon faible sur ' + large + '°, directions signalées');
    });
  }
  // Secteur muet : aucune case, donc rien à comparer ; la page dit que ces directions ne sont pas comptées.
  for (const v of VUES) {
    await voir(nav, 'etat-ciel.html', reponses(cases24(cielSimule(1, { az: 180, large: 60, haut: 40, muet: true }))), v, async (main, pr, quoi) => {
      const t = await texte(carte(main, TITRE_DIR[v.langue || 'fr']));
      ok(v.langue === 'en' ? /no signal was received are not counted/.test(t) && /more than three quarters/.test(t) : /aucun signal n'a été reçu ne sont pas comptées/.test(t) && /plus des trois quarts/.test(t),
        quoi + ' : secteur muet, limite de la comparaison dite');
    });
  }
  for (const v of VUES) {
    const en = v.langue === 'en', titre = TITRE_DIR[v.langue || 'fr'];
    await voir(nav, 'etat-ciel.html', reponses(cases24(cielSimule(1, { az: 210, large: 40, haut: 30 })), instant(true)), v, async (main, pr, quoi) => {
      const t = await texte(carte(main, titre)), az = [...t.matchAll(/Azimuth? (\d+)°/g)].map((m) => Number(m[1]));
      ok(az.length === 8 && az.every((a) => a >= 210 && a < 250), quoi + ' : seules les directions du masque sont signalées (' + az.join(' ') + ')');
      ok(t.includes(en ? 'Signal weaker than in the other directions at the same elevation' : 'Signal plus faible que dans les autres directions à la même hauteur'), quoi + ' : comparaison dite');
      ok(en ? /And \w+ other direction/.test(t) : /Et \w+ autre/.test(t), quoi + ' : suite de la liste annoncée');
      ok(!/obstacle|obstruction/i.test(await texte(main)), quoi + ' : aucune cause inventée');
      ok((await texte(main)).includes(en ? 'Hatched area: signal weaker than' : 'Zone hachurée : signal plus faible que'), quoi + ' : zone du ciel de l\'instant dite');
    });
    await voir(nav, 'etat-ciel.html', reponses(cases24(Array.from({ length: 8 }, (_, i) => ({ az: i * 10, el: 10, cn0: i ? 42 : 20, n: 500 })))), v, async (main, pr, quoi) =>
      ok((await texte(carte(main, titre))).includes(en ? 'Not enough readings' : 'Pas assez de mesures'), quoi + ' : trop peu de directions, dit'));
  }
  await voir(nav, 'etat-ciel.html', reponses(cases24(Array.from({ length: 36 }, (_, i) => ({ az: i * 10, el: 10, cn0: i ? 42 : 20, n: i ? 500 : 29 })))), {}, async (main, pr, quoi) => {
    const t = await texte(carte(main, TITRE_DIR.fr));
    ok(!/Azimut/.test(t) && t.includes('35 directions comparées sur 36 ; pas assez de mesures pour les autres'), quoi + ' : direction trop peu mesurée, pas jugée');
  });
  await voir(nav, 'accueil.html', reponses({}, instant()), {}, async (main, pr, quoi) =>
    ok(!/Zone hachurée/.test(await texte(main)), quoi + ' : ciel normal, satellites bas, aucune zone'));
  await voir(nav, 'accueil.html', reponses({}, instant(true)), {}, async (main, pr, quoi) =>
    ok((await texte(main)).includes('Zone hachurée : signal plus faible que dans les autres directions à la même hauteur'), quoi + ' : secteur plus faible, zone dite'));
}

// ---- Mots : deux satellites avec signal, un sans.
async function mots(nav) {
  const trois = [sat('G01', 10, 40, 45), sat('E02', 100, 50, 30), sat('R03', 200, 60, null)];
  const jour = { '/api/vigie/24h': { points: [{ t: MAINTENANT, chain: 'r', up_pct: 100, out_bps: 100, sats: 2, cn0: 40 }], hours: 24, step_s: 300, enabled: true } };
  for (const page of ['accueil.html', 'etat-ciel.html', 'flux.html']) for (const v of VUES) {
    const en = v.langue === 'en';
    await voir(nav, page, reponses(jour, trois), v, async (main, pr, quoi) => {
      const vu = await texte(main), tout = vu + ' ' + (await main.locator('[title], [aria-label]').evaluateAll((l) => l.map((x) => (x.title || '') + ' ' + (x.getAttribute('aria-label') || '')).join(' ')));
      ok(!/utilisé|\bused\b/i.test(tout), quoi + ' : jamais « utilisé »');
      ok(vu.includes(en ? 'Satellites with signal received' : 'Satellites avec signal reçu') || vu.includes(en ? '2 with signal received · 3 seen' : '2 avec signal reçu · 3 vus'), quoi + ' : signal reçu, dit');
      if (page === 'etat-ciel.html') {
        eq(await main.locator('section.c12 tbody td:last-child').allInnerTexts().then((l) => l.map((x) => x.trim())),
          en ? ['Signal received', 'Weak signal', 'No signal received'] : ['Signal reçu', 'Signal faible', 'Sans signal reçu'], quoi + ' : état écrit en toutes lettres');
      }
    });
  }
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try {
    await position(nav);
    await ciel(nav);
    await mots(nav);
  } finally { await nav.close(); }
  console.log(n + ' vérifications, ' + echecs + ' échec(s)');
  process.exit(echecs ? 1 : 0);
})().catch((e) => { console.error(e); process.exit(1); });

// SPDX-License-Identifier: AGPL-3.0-or-later
// Secours et complément entre récepteurs (pages « Avancé » et « Récepteur N »), dans Chromium.
// Les pages sont lues dans leur dossier et toutes les réponses de la Station sont simulées : aucune
// Station, aucun réseau. Vérifie : un récepteur de la station passe avant une base voisine dans les
// secours ; le contrôle croisé ne déclare sur la même antenne que les récepteurs cochés et prévient
// avant de remplacer un groupe ; suspendre un récepteur prévient quand un autre compte sur lui.
// Lancé par « make test-station-reseau ».
// Usage : node scripts/test-station-vigie-secours.cjs --vigie c_port/station-reseau/vigie --pages PAGES.JS
'use strict';
const fs = require('node:fs');
const path = require('node:path');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }

const arg = (n) => { const i = process.argv.indexOf('--' + n); return i > 0 ? process.argv[i + 1] : null; };
const VIGIE = arg('vigie'), PAGES = arg('pages'), BASE = 'http://127.0.0.1:9';
if (!VIGIE || !PAGES) { console.error('usage : --vigie DOSSIER --pages PAGES.JS'); process.exit(2); }

let n = 0, echecs = 0;
function eq(obtenu, attendu, quoi) {
  const a = JSON.stringify(obtenu), b = JSON.stringify(attendu);
  n++;
  if (a === b) { console.log('ok    ' + quoi); } else { echecs++; console.log('ÉCHEC ' + quoi + ' : ' + a + ' au lieu de ' + b); }
}
const ok = (cond, quoi) => eq(!!cond, true, quoi);

const rx = (id, plus) => ({ id, enabled: true, inputs: [{ kind: 'serial', device: '/dev/essai-' + id, baud: 115200, label: 'série' }],
  station: {}, outputs: [{ kind: 'file', index: 0, dir: id, keep_days: 7, enabled: true }], secours: [], complete: [], ...plus });
const voisine = { id: 'voisine', enabled: true, inputs: [{ kind: 'ntrip', label: 'essai' }], station: {}, outputs: [] };
// La même, enregistrée ici : un enregistrement n'en fait pas un récepteur de la station.
const gardee = { ...voisine, outputs: [{ kind: 'rinex', index: 0, dir: 'voisine', keep_days: 7, enabled: true }] };
const groupe = (g) => ({ station: { antenna_group: g } });

// Ouvre une page avec ces chaînes, joue `geste`, rend les changements envoyés.
async function jouer(nav, page, langue, pipelines, geste) {
  const ctx = await nav.newContext({ viewport: { width: 1280, height: 900 }, locale: langue });
  const envois = [];
  try {
    await ctx.addInitScript((l) => localStorage.setItem('rtkc.lang', l), langue);
    const pr = await ctx.newPage();
    await require("./vigie-ouvrir.cjs")(pr);
    pr.setDefaultTimeout(10000);
    pr.on('pageerror', (e) => eq(e.message, null, page + ' : erreur de script'));
    const lire = { '/api/settings': { pipelines, copies: [], journal: [], ports: [] }, '/api/login': { configured: true, logged_in: true },
      '/api/status': { name: 'Essai', pipelines: pipelines.map((q) => ({ id: q.id, outputs: [] })) },
      '/api/vigie': { pipelines: pipelines.map((q) => ({ id: q.id, label: 'Le ' + q.id })), max_receivers: 4 } };
    await ctx.route('**/*', async (r) => {
      const q = r.request(), u = new URL(q.url());
      if (u.origin !== BASE) return r.abort();
      if (u.pathname.startsWith('/api/')) {
        if (q.method() === 'GET') return r.fulfill({ json: lire[u.pathname] || {} });
        const c = q.postDataJSON();
        envois.push(...(c.changes || [c.change]));
        return r.fulfill({ json: { applied: true, what: 'essai' } });
      }
      const nom = path.basename(u.pathname), f = nom === 'pages.js' ? PAGES : path.join(VIGIE, nom);
      return fs.existsSync(f) ? r.fulfill({ path: f }) : r.fulfill({ status: 404, body: '' });
    });
    await pr.goto(BASE + '/vigie/' + page);
    const main = pr.locator('[data-lang="' + langue + '"] main');
    await main.waitFor();
    const reponse = () => pr.waitForResponse((r) => r.request().method() === 'POST');
    await geste({ main, dlg: pr.locator('.voile'), envois, reponse });
  } catch (e) {
    eq(e.message.split('\n')[0], null, page + ' : geste impossible');
  } finally { await ctx.close(); }
  return envois;
}

async function ordre(nav) {
  const e = await jouer(nav, 'reglages-avance.html', 'fr', [rx('toit', { secours: ['voisine'] }), rx('mat'), voisine], async ({ main, reponse }) => {
    await main.locator('[data-ra="chaines"]').click();
    await main.locator('[data-form="chaines-choix"] [data-f="a"]').selectOption('toit');
    await main.locator('[data-form="chaines-choix"] [data-f="b"]').selectOption('mat');
    await Promise.all([reponse(), main.locator('[data-ra="chaines-activer"]').click()]);
  });
  eq(e, [{ op: 'secours_set', pipeline: 'toit', from: ['mat', 'voisine'] }], 'Avancé : le récepteur de la station avant la base voisine');
  const page = async (q, coche) => jouer(nav, 'reglages.html', 'fr', [rx('toit', q), rx('mat'), rx('banc'), voisine], async ({ main, reponse }) => {
    const f = main.locator('[data-form="chaines"]');
    if (coche) await f.locator('[data-f="secours:' + coche + '"]').check();
    await Promise.all([reponse(), f.locator('[data-ra="chaines"]').click()]);
  });
  eq(await page({ secours: ['voisine', 'banc'] }, 'mat'), [{ op: 'secours_set', pipeline: 'toit', from: ['banc', 'mat', 'voisine'] }],
    'Récepteur 1 : récepteurs dans leur ordre, puis la base voisine');
  eq(await page({ secours: ['voisine', 'mat'] }), [{ op: 'secours_set', pipeline: 'toit', from: ['mat', 'voisine'] }],
    'Récepteur 1 : ancien ordre corrigé à l\'enregistrement');
  eq(await jouer(nav, 'reglages.html', 'fr', [rx('toit', { secours: ['banc', 'mat', 'voisine'] }), rx('mat'), rx('banc'), voisine], async ({ main }) => {
    await main.locator('[data-form="chaines"] [data-ra="chaines"]').click();
    await main.getByText('Rien à enregistrer').first().waitFor();
  }), [], 'Récepteur 1 : aucun changement, rien d\'envoyé');
}

// Une base voisine reste une base voisine quand on l'enregistre ; un flux NTRIP rediffusé passe après
// les récepteurs branchés, sauf s'il est déclaré sur la même antenne.
async function flux(nav) {
  const sec = async (toit, autre) => {
    const e = await jouer(nav, 'reglages.html', 'fr', [rx('toit', toit), rx('mat'), rx('banc'), autre], async ({ main, reponse }) => {
      const f = main.locator('[data-form="chaines"]');
      await f.locator('[data-f="secours:mat"]').check();
      await Promise.all([reponse(), f.locator('[data-ra="chaines"]').click()]);
    });
    return e.map((c) => c.from);
  };
  const caster = { kind: 'ntrip', index: 0, host: 'caster.exemple', port: 2101, mountpoint: 'V', enabled: true };
  eq(await sec({ secours: ['voisine'] }, gardee), [['mat', 'voisine']], 'base voisine enregistrée : après le récepteur de la station');
  eq(await sec({ secours: ['voisine'] }, { ...voisine, outputs: [caster] }), [['mat', 'voisine']], 'flux NTRIP rediffusé : après le récepteur branché');
  eq(await sec({ secours: ['voisine'], ...groupe('toit') }, { ...voisine, ...groupe('toit') }), [['voisine', 'mat']],
    'flux NTRIP de la même antenne : garde sa place');
  let e = await jouer(nav, 'reglages-avance.html', 'fr', [rx('toit', { secours: ['voisine'] }), rx('mat'), gardee], async ({ main, reponse }) => {
    await main.locator('[data-ra="chaines"]').click();
    const f = main.locator('[data-form="chaines-choix"]');
    eq(await f.locator('[data-f="b"] option').evaluateAll((l) => l.map((x) => x.value)), ['', 'toit', 'mat'], 'Avancé : base voisine enregistrée, pas dans les récepteurs');
    await f.locator('[data-f="a"]').selectOption('toit');
    await f.locator('[data-f="b"]').selectOption('mat');
    await Promise.all([reponse(), f.locator('[data-ra="chaines-activer"]').click()]);
  });
  eq(e, [{ op: 'secours_set', pipeline: 'toit', from: ['mat', 'voisine'] }], 'Avancé : base voisine enregistrée après le récepteur');
  const noms = async (liste) => {
    let l = null;
    await jouer(nav, 'reglages-avance.html', 'fr', liste, async ({ main }) => {
      await main.locator('[data-ra="croise"]').click();
      l = await main.locator('[data-form="croise-choix"] label').evaluateAll((x) => x.map((y) => y.textContent.trim()));
    });
    return l;
  };
  eq(await noms([rx('toit'), rx('mat'), gardee]), ['Le toit', 'Le mat'], 'contrôle croisé : base voisine enregistrée, pas proposée');
  eq(await noms([rx('toit'), rx('mat', { outputs: [caster], inputs: voisine.inputs })]), ['Le toit', 'Le mat · lu par NTRIP'],
    'contrôle croisé : récepteur lu par NTRIP et diffusé, proposé et signalé');
  // Récepteur branché qui prend ses éphémérides sur un caster et n'est qu'enregistré : pas une base voisine.
  const eph = rx('mat');
  eph.inputs = [...eph.inputs, { kind: 'ntrip', role: 'ephemeris', label: 'EPH' }];
  eq(await noms([rx('toit'), eph]), ['Le toit', 'Le mat'], 'contrôle croisé : éphémérides du réseau, toujours un récepteur');
}

async function croise(nav) {
  const trois = [rx('toit', groupe('toit')), rx('mat', groupe('mat')), rx('banc', { enabled: false }), voisine];
  let e = await jouer(nav, 'reglages-avance.html', 'fr', trois, async ({ main, dlg, envois, reponse }) => {
    const sw = main.locator('[data-ra="croise"]'), f = main.locator('[data-form="croise-choix"]');
    await sw.click();
    await f.waitFor();
    eq(envois, [], 'contrôle croisé : un clic n\'envoie rien');
    eq(await sw.getAttribute('aria-checked'), 'false', 'contrôle croisé : l\'interrupteur reste coupé');
    eq(await f.locator('label').evaluateAll((l) => l.map((x) => x.textContent.trim())),
      ['Le toit · groupe « toit »', 'Le mat · groupe « mat »', 'Le banc · suspendu'], 'contrôle croisé : récepteurs, groupes actuels, sans la base voisine');
    eq(await f.locator('input:checked').count(), 0, 'contrôle croisé : aucun récepteur coché d\'office');
    await f.locator('[data-rx="toit"]').check();
    await f.locator('[data-ra="croise-activer"]').click();
    ok((await f.innerText()).includes('Cochez au moins deux récepteurs.'), 'contrôle croisé : un seul récepteur, refusé avec la raison');
    ok(await f.locator('[data-rx="toit"]').isChecked(), 'contrôle croisé : le choix est gardé');
    await f.locator('[data-rx="mat"]').check();
    await f.locator('[data-ra="croise-activer"]').click();
    await dlg.waitFor();
    ok(/groupe « toit »\) et perdront leur groupe actuel : Le mat \(groupe « mat »\)\./.test(await dlg.innerText()), 'contrôle croisé : groupe perdu annoncé');
    await dlg.locator('[data-non]').click();
    eq(envois, [], 'contrôle croisé : annulé, rien d\'envoyé');
    await f.locator('[data-ra="croise-activer"]').click();
    await Promise.all([reponse(), dlg.locator('[data-oui]').click()]);
  });
  eq(e, [{ op: 'antenna_group_set', pipelines: ['toit', 'mat'], group: 'toit' }], 'contrôle croisé : seulement les récepteurs cochés');
  // Aucun groupe à perdre : pas de question ; le nom déjà pris par un autre récepteur n'est pas repris.
  e = await jouer(nav, 'reglages-avance.html', 'en', [rx('toit'), rx('mat'), rx('banc', groupe('antenne'))], async ({ main, dlg, reponse }) => {
    await main.locator('[data-ra="croise"]').click();
    for (const id of ['toit', 'mat']) await main.locator('[data-form="croise-choix"] [data-rx="' + id + '"]').check();
    await Promise.all([reponse(), main.locator('[data-ra="croise-activer"]').click()]);
    eq(await dlg.count(), 0, 'contrôle croisé (en) : aucune question sans groupe à perdre');
  });
  eq(e, [{ op: 'antenna_group_set', pipelines: ['toit', 'mat'], group: 'antenne-2' }], 'contrôle croisé (en) : un groupe à eux');
  e = await jouer(nav, 'reglages-avance.html', 'fr', [rx('toit', groupe('g')), rx('mat', groupe('g')), rx('banc')], async ({ main, reponse }) => {
    await Promise.all([reponse(), main.locator('[data-ra="croise"]').click()]);
  });
  eq(e, [{ op: 'antenna_group_set', pipelines: ['toit', 'mat'], group: null }], 'contrôle croisé : couper retire le groupe');
}

async function suspendre(nav) {
  const lies = [rx('mat'), rx('toit', { secours: ['mat'], complete: ['mat'] }), rx('banc', { enabled: false, secours: ['mat'] })];
  let e = await jouer(nav, 'reglages.html', 'fr', lies, async ({ main, dlg, envois, reponse }) => {
    const b = main.locator('[data-ra="suspendre"]');
    await b.click();
    await dlg.waitFor({ timeout: 3000 });
    ok((await dlg.innerText()).includes('Le toit n\'aura plus ce secours ; Le toit n\'aura plus ce complément de constellations.'),
      'suspendre : le récepteur privé de secours est nommé, pas celui déjà suspendu');
    await dlg.locator('[data-non]').click();
    eq(envois, [], 'suspendre : annulé, rien d\'envoyé');
    await b.click();
    await Promise.all([reponse(), dlg.locator('[data-oui]').click()]);
  });
  eq(e, [{ op: 'pipeline_enable', id: 'mat', enabled: false }], 'suspendre : envoyé après confirmation');
  // Montage qui lit ce récepteur, montage qu'il complète, position qu'il contrôle ; pas un montage suspendu.
  const montage = (id, plus) => ({ id, derived: true, enabled: true, inputs: [{ kind: 'chain', chain: plus.secours[0] }], station: {}, outputs: [], complete: [], ...plus });
  e = await jouer(nav, 'reglages.html', 'fr', [rx('mat'), rx('toit', { monitor: 'mat' }), montage('m1', { secours: ['mat'] }),
    montage('m2', { secours: ['toit', 'mat'], complete: ['mat'] }), montage('m3', { secours: ['mat'], enabled: false })], async ({ main, dlg }) => {
    await main.locator('[data-ra="suspendre"]').click();
    await dlg.waitFor({ timeout: 3000 });
    const t = await dlg.innerText();
    ok(t.includes('la position de Le toit n\'est plus contrôlée ; le montage Le m1 s\'arrête ; Le m2 n\'aura plus ce secours ; Le m2 n\'aura plus ce complément de constellations.'),
      'suspendre : montages et contrôle de position nommés (' + t.replace(/\s+/g, ' ') + ')');
    await dlg.locator('[data-non]').click();
  });
  eq(e, [], 'suspendre un récepteur lu par un montage : annulé, rien d\'envoyé');
  for (const [quoi, liste, enabled] of [['sans lien', [rx('mat'), rx('toit')], false],
    ['reprise', [rx('mat', { enabled: false }), rx('toit', { secours: ['mat'] })], true]]) {
    e = await jouer(nav, 'reglages.html', 'en', liste, async ({ main, dlg, envois, reponse }) => {
      const b = main.locator('[data-ra="suspendre"]');
      if (enabled) {
        await Promise.all([reponse(), b.click()]);
      } else {
        await b.click();
        await dlg.waitFor({ timeout: 3000 });
        eq(envois, [], 'suspension isolée : aucune écriture avant accord');
        await Promise.all([reponse(), dlg.locator('[data-oui]').click()]);
      }
    });
    eq(e, [{ op: 'pipeline_enable', id: 'mat', enabled }], 'récepteur (en), ' + quoi);
  }
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try {
    await ordre(nav);
    await flux(nav);
    await croise(nav);
    await suspendre(nav);
  } finally { await nav.close(); }
  console.log(n + ' vérifications, ' + echecs + ' échec(s)');
  process.exitCode = echecs ? 1 : 0;
})().catch((e) => { console.error(e); process.exitCode = 1; });

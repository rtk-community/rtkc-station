// SPDX-License-Identifier: AGPL-3.0-or-later
// Deux parcours locaux sur une Station de test, sans ouverture de session préalable.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { once } = require('node:events');
const { setTimeout: attendre } = require('node:timers/promises');
const { FauxHub, Station, ouvrir, aller, navigateur, saisir } = require('./test-station-vigie-reglages.cjs');

async function appairage(nav, st) {
  const hub = new FauxHub(st.dir, { ancien: true });
  await hub.ecouter();
  try {
    const page = await ouvrir(nav, st);
    const bloc = await aller(page, st, 'reglages-appairage.html');
    assert.equal((await st.lire('/api/login')).has_session, false);
    assert.deepEqual(await page.ctx.cookies(), []);
    await saisir(bloc, '[data-k="ap:host"]', '127.0.0.1:' + hub.port);
    assert.equal(await bloc.locator('[data-k="ap:port"]').count(), 0);
    const debut = page.waitForResponse(r => r.url().endsWith('/api/pairing/start'));
    await bloc.locator('[data-ra="relier"]').click();
    assert.ok((await debut).ok());
    const flux = (await st.lire('/api/vigie/reglages')).pairing.flow;
    assert.ok(flux && flux.legacy === true && flux.code === hub.code, 'demande accessible en local sans cookie');
    const distant = await fetch(st.url + '/api/vigie/reglages', { headers: { Forwarded: 'for=192.0.2.1' } });
    assert.equal(distant.status, 200);
    assert.equal((await distant.json()).pairing.flow, null);
    const code = bloc.locator('[aria-label^="Code à comparer"]');
    await code.first().waitFor();
    assert.equal((await code.locator('span:not([aria-hidden])').allInnerTexts()).join('-'), hub.code);
    await bloc.locator('[data-ra="annuler"]').first().waitFor();
    const pid = st.proc.pid;
    hub.etat = 'accepted';
    await st.relance(pid);
    assert.ok((await st.lire('/api/settings')).pipelines.some(p => p.hub_link));
    assert.equal((await st.lire('/api/vigie/reglages')).pairing.hubs[0].ca_sha256, hub.empreinte);
    assert.deepEqual(await page.ctx.cookies(), []);
    await page.ctx.close();
  } finally { hub.fermer(); }
}

async function lecture(nav, st) {
  const page = await ouvrir(nav, st, { largeur: 390 });
  const bloc = await aller(page, st, 'reglages-station.html');
  const inter = bloc.locator('[data-ra="lecture"]');
  assert.equal(await inter.getAttribute('aria-checked'), 'false');
  assert.equal(await inter.getAttribute('aria-disabled'), 'true');
  assert.match(await bloc.locator('main').innerText(), /choisissez d.abord un mot de passe/i);
  await inter.dispatchEvent('click');
  assert.equal((await st.lire('/api/login')).read_protected, false);
  // Simuler le statut hérité d'une ancienne installation sans créer d'identifiant.
  await page.route('**/api/login', async r => {
    const reponse = await r.fetch();
    const etat = await reponse.json();
    await r.fulfill({ response: reponse, json: { ...etat, configured: true, origine: true } });
  });
  await aller(page, st, 'reglages-station.html');
  assert.equal(await inter.getAttribute('aria-disabled'), 'true');
  await page.unroute('**/api/login');
  // Ancienne configuration déjà verrouillée avant le choix du premier mot de passe.
  const fini = once(st.proc, 'exit');
  st.arreter();
  await fini;
  const cfg = path.join(st.dir, 'station.toml');
  fs.writeFileSync(cfg, fs.readFileSync(cfg, 'utf8').replace('[api]', '[api]\nuser = "admin"'));
  st.fin = false;
  st.demarrer();
  for (let i = 0; i < 100; ++i) {
    if (await st.lire('/api/login').catch(() => null)) break;
    await attendre(100);
  }
  const login = await st.lire('/api/login');
  assert.ok(login.read_protected && login.setup_allowed && !login.logged_in);
  await page.goto(st.url + '/vigie/connexion.html?retour=reglages-station.html');
  await page.getByRole('button', { name: 'Choisir un mot de passe' }).click();
  await page.locator('#sm-mdp1').fill('exemple-local-2026');
  await page.locator('#sm-mdp2').fill('exemple-local-2026');
  await page.locator('#sm-go').click();
  await page.waitForURL(/\/vigie\/reglages-station\.html$/);
  await inter.waitFor();
  assert.equal(await inter.getAttribute('aria-checked'), 'true');
  assert.notEqual(await inter.getAttribute('aria-disabled'), 'true');
  assert.equal((await st.lire('/api/login')).configured, true);
  await page.ctx.close();
}

(async () => {
  const args = process.argv.slice(2);
  const a = {};
  for (let i = 0; i < args.length; i += 2) a[args[i]] = args[i + 1];
  assert.ok(a['--station'] && a['--faux'], '--station BIN --faux BIN [--cas appairage|lecture]');
  const cas = { appairage, lecture };
  if (a['--cas']) assert.ok(Object.hasOwn(cas, a['--cas']));
  const nav = await navigateur();
  try {
    for (const nom of a['--cas'] ? [a['--cas']] : Object.keys(cas)) {
      const st = new Station(a['--station'], a['--faux'], { chaines: ['toit'] });
      try {
        await st.lancer();
        await cas[nom](nav, st);
        console.log('ok', nom, 'sans session initiale');
      } finally { st.arreter(); st.nettoyer(); }
    }
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

// SPDX-License-Identifier: AGPL-3.0-or-later
// Parcours locaux sur une Station de test, sans ouverture de session préalable : le mot de passe est
// demandé, ou choisi, au moment d’un geste protégé.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { once } = require('node:events');
const { setTimeout: attendre } = require('node:timers/promises');
const MDP = 'exemple-local-2026';
const { FauxHub, Station, ouvrir, aller, navigateur, saisir } = require('./test-station-vigie-reglages.cjs');

// Fenêtre du premier mot de passe, ouverte par un geste protégé.
async function choisirMdp(page, bloc) {
  const f = bloc.locator('#sm-dlg');
  await f.waitFor();
  assert.match(await f.innerText(), /Choisir un mot de passe[\s\S]*Cette action est protégée/);
  await page.locator('#sm-mdp1').fill(MDP);
  await page.locator('#sm-mdp2').fill(MDP);
  await page.locator('#sm-go').click();
  await f.waitFor({ state: 'detached' });
}

async function gestes(nav, st) {
  const page = await ouvrir(nav, st, { largeur: 390 });
  // Lecture et réglages courants : aucune fenêtre.
  await aller(page, st, 'accueil.html');
  assert.equal(await page.locator('#sm-dlg').count(), 0);
  // Télécharger avec les mots de passe : renoncer ne change rien.
  let bloc = await aller(page, st, 'systeme-sauvegardes.html');
  const telecharger = () => page.locator('[data-lang]:not([hidden]) #garderFichier').click();
  await telecharger();
  await bloc.locator('#sm-dlg').waitFor();
  await page.keyboard.press('Escape');
  await bloc.locator('[role=dialog], dialog[open]').filter({ hasText: 'Connectez-vous' }).waitFor();
  assert.equal((await st.lire('/api/login')).configured, false);
  bloc = await aller(page, st, 'systeme-sauvegardes.html');
  // Le geste reprend tout seul après le choix du mot de passe.
  const fichier = page.waitForEvent('download');
  await telecharger();
  await choisirMdp(page, bloc);
  assert.match((await fichier).suggestedFilename(), /\.json$/);
  const l = await st.lire('/api/login');
  assert.ok(l.configured && l.local_access && !l.has_session, 'les autres appareils du réseau peuvent encore regarder');
  const refus = await st.http('POST', '/api/settings/apply', { change: { op: 'station_name', name: 'Autre' } }, { session: false });
  assert.deepEqual([refus.s, refus.j.code], [401, 'session_required'], 'sans session, rien ne se change');
  await page.ctx.close();

  // Un autre appareil, en anglais : le mot de passe est demandé, puis la clé est enregistrée.
  const autre = await ouvrir(nav, st, { langue: 'en' });
  const en = await aller(autre, st, 'reglages-avance.html', 'en');
  await en.locator('#releaseKey').waitFor();
  const cle = 'ed25519:' + Buffer.alloc(32, 7).toString('base64');
  await saisir(en, '#releaseKey', cle);
  const enregistrer = () => en.locator('[data-ra="cle"]').click();
  await enregistrer();
  const f = en.locator('#sm-dlg');
  await f.waitFor();
  assert.match(await f.innerText(), /Sign in to the station[\s\S]*This action is protected/);
  await autre.locator('#sm-plus-tard').click();
  await en.locator('main [role=status]').filter({ hasText: 'Nothing has changed' }).first().waitFor();
  assert.notEqual((await st.lire('/api/settings')).station.update_signing_key, cle);
  await enregistrer();
  await f.waitFor();
  const pid = st.proc.pid;
  await autre.locator('#sm-mdp1').fill(MDP);
  await autre.locator('#sm-go').click();
  await f.waitFor({ state: 'detached' });
  await st.relance(pid);
  assert.equal((await st.lire('/api/settings')).station.update_signing_key, cle);
  await autre.ctx.close();
}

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
    await bloc.locator('[data-ra="relier"]').click();
    const debut = page.waitForResponse(r => r.url().endsWith('/api/pairing/start') && r.status() !== 401);
    await choisirMdp(page, bloc);
    assert.ok((await debut).ok());
    assert.equal((await st.lire('/api/vigie/reglages')).pairing.flow, null, 'demande en cours cachée sans session');
    const [cookie] = await page.ctx.cookies();
    st.cookie = cookie.name + '=' + cookie.value;
    const flux = (await st.lire('/api/vigie/reglages')).pairing.flow;
    assert.ok(flux && flux.legacy === true && flux.code === hub.code, 'demande suivie par l’appareil connecté');
    const distant = await fetch(st.url + '/api/vigie/reglages', { headers: { Forwarded: 'for=192.0.2.1' } });
    assert.equal(distant.status, 401, 'réglages lus à distance après connexion seulement');
    assert.equal((await distant.json()).code, 'login_required');
    const code = bloc.locator('[aria-label^="Code à comparer"]');
    await code.first().waitFor();
    assert.equal((await code.locator('span:not([aria-hidden])').allInnerTexts()).join('-'), hub.code);
    await bloc.locator('[data-ra="annuler"]').first().waitFor();
    const pid = st.proc.pid;
    hub.etat = 'accepted';
    await st.relance(pid);
    assert.ok((await st.lire('/api/settings')).pipelines.some(p => p.hub_link));
    assert.equal((await st.lire('/api/vigie/reglages')).pairing.hubs[0].ca_sha256, hub.empreinte);
    assert.deepEqual((await page.ctx.cookies()).map(c => c.name), ['rtkc_session'], 'une seule session, celle du mot de passe choisi');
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
  await page.locator('#sm-mdp1').fill(MDP);
  await page.locator('#sm-mdp2').fill(MDP);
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
  assert.ok(a['--station'] && a['--faux'], '--station BIN --faux BIN [--cas appairage|gestes|lecture]');
  const cas = { appairage, gestes, lecture };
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

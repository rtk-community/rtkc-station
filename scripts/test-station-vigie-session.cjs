// SPDX-License-Identifier: AGPL-3.0-or-later
// Session absente, ou terminée pendant une saisie : la fenêtre du mot de passe s'ouvre sur la page en place,
// rien de ce qui est saisi ne se perd, puis le geste reprend. Premier mot de passe d'une Station qui a déjà des
// secrets. Vraie Station de test sur 127.0.0.1, dans Chromium.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { Station, ouvrir, aller, navigateur, saisir } = require('./test-station-vigie-reglages.cjs');
const MDP = 'exemple-local-2026', NOM = '[data-k="s:name"]';

// Écrit la configuration puis attend la relance de la Station.
async function configurer(st, changer) {
  st.arreter();
  await new Promise((r) => (st.proc.exitCode === null && st.proc.signalCode === null ? st.proc.once('exit', r) : r()));
  const f = path.join(st.dir, 'station.toml');
  fs.writeFileSync(f, changer(fs.readFileSync(f, 'utf8')));
  st.fin = false;
  st.demarrer();
  await st.attendre();
}
const couperSessions = (st) => st.http('POST', '/api/logout', { all: true });

// Regarder sans session, puis enregistrer : fermer la fenêtre garde la saisie, se connecter termine le geste.
async function reprise(nav, st) {
  assert.equal((await st.http('POST', '/api/login/setup', { password: MDP })).s, 200);
  for (const [langue, largeur] of [['fr', 390], ['en', 1440]]) {
    const page = await ouvrir(nav, Object.assign(Object.create(st), { cookie: '' }), { langue, largeur });
    const b = await aller(page, st, 'reglages-station.html', langue);
    assert.equal(await page.locator('.sans-mdp').count(), 0, 'mot de passe choisi : plus de rappel');
    const nom = 'Ferme ' + langue, f = b.locator('#sm-dlg');
    await saisir(b, NOM, nom);
    await b.locator('[data-ra="identite"]').click();
    await f.waitFor();
    await page.keyboard.press('Escape');
    await f.waitFor({ state: 'detached' });
    await b.locator('main [role=status]').filter({ hasText: langue === 'fr' ? 'Rien n\'a changé' : 'Nothing has changed' }).first().waitFor();
    assert.equal(await b.locator(NOM).inputValue(), nom, 'saisie gardée après « Annuler »');
    assert.notEqual((await st.lire('/api/settings')).station.name, nom);
    await b.locator('[data-ra="identite"]').click();
    await page.locator('#sm-mdp1').fill('pas-le-bon');
    await page.locator('#sm-go').click();
    await b.locator('#sm-msg').filter({ hasText: /\S/ }).waitFor();
    const pid = st.proc.pid;
    await page.locator('#sm-mdp1').fill(MDP);
    await page.locator('#sm-go').click();
    await f.waitFor({ state: 'detached' });
    await st.relance(pid);
    assert.equal((await st.lire('/api/settings')).station.name, nom, 'le geste a repris tout seul');
    await page.ctx.close();
  }
}

// Protection locale (même refus qu'à distance), session fermée ailleurs pendant la saisie.
async function expiree(nav, st) {
  assert.equal((await st.http('POST', '/api/login/setup', { password: MDP })).s, 200);
  assert.equal((await st.http('POST', '/api/login/local', { required: true })).s, 200);
  const page = await ouvrir(nav, st), b = await aller(page, st, 'reglages-station.html');
  const adresse = page.url(), f = b.locator('#sm-dlg'), nom = 'Pendant la saisie';
  await saisir(b, NOM, nom);
  assert.equal((await couperSessions(st)).s, 200);
  // Une relecture de la page rencontre la première la session terminée.
  await page.evaluate(() => { document.querySelector('main h1').click(); Vigie.api('/api/settings'); });
  await f.waitFor();
  assert.equal(page.url(), adresse, 'la page n’est pas quittée');
  await page.locator('#sm-plus-tard').click();
  await f.waitFor({ state: 'detached' });
  await page.waitForTimeout(2500);
  assert.equal(await f.count(), 0, 'la fenêtre ne revient pas pendant qu’on relit sa saisie');
  assert.equal(await b.locator(NOM).inputValue(), nom, 'saisie gardée');
  await b.locator('[data-ra="identite"]').click();
  await f.waitFor();
  const pid = st.proc.pid;
  await page.locator('#sm-mdp1').fill(MDP);
  await page.locator('#sm-go').click();
  await f.waitFor({ state: 'detached' });
  await st.relance(pid);
  assert.equal(page.url(), adresse);
  st.cookie = '';
  await st.http('POST', '/api/login', { password: MDP });
  assert.equal((await st.lire('/api/settings')).station.name, nom, 'saisie enregistrée après connexion');

  // Page qui se relit seule : la fenêtre s'ouvre, puis la page reprend.
  await page.goto(st.url + '/vigie/accueil.html');
  await b.locator('main h1').first().waitFor();
  await couperSessions(st);
  await f.waitFor({ timeout: 30000 });
  assert.match(page.url(), /accueil\.html$/);
  await page.locator('#sm-mdp1').fill(MDP);
  await page.locator('#sm-go').click();
  await f.waitFor({ state: 'detached' });
  await page.waitForResponse((r) => r.url().endsWith('/api/status') && r.status() === 200);

  // Au-dessus d'une autre fenêtre : Échap ne ferme que celle du mot de passe.
  await page.goto(st.url + '/vigie/systeme-sauvegardes.html');
  await b.locator('main h1').first().waitFor();
  await page.goto(st.url + '/vigie/systeme.html#mots-de-passe');
  await b.locator('#mdp-page').click();
  for (const [id, v] of [['#mdp-actuel', MDP], ['#mdp-nouveau', MDP + '-2'], ['#mdp-encore', MDP + '-2']]) await page.locator(id).fill(v);
  st.cookie = '';
  await st.http('POST', '/api/login', { password: MDP });
  await couperSessions(st);
  await page.locator('.voile [data-ok]').click();
  await f.waitFor();
  await page.keyboard.press('Escape');
  await f.waitFor({ state: 'detached' });
  assert.equal(await page.locator('#mdp-nouveau').inputValue(), MDP + '-2', 'la fenêtre du dessous garde sa saisie');
  await page.locator('.voile [data-ok]').click();
  await page.locator('#sm-mdp1').fill(MDP);
  await page.locator('#sm-go').click();
  await page.locator('#mdp-nouveau').waitFor({ state: 'detached' });
  assert.equal((await st.http('POST', '/api/login', { password: MDP + '-2' })).s, 200, 'mot de passe changé');
  await page.ctx.close();
}

// Secrets déjà enregistrés, aucun mot de passe : rappel visible, puis choix avec l'un des secrets.
async function preuve(nav, st) {
  fs.mkdirSync(path.join(st.dir, 'secrets'), { mode: 0o700, recursive: true });
  fs.writeFileSync(path.join(st.dir, 'secrets', 'caster-essai'), 'essai-du-caster\n', { mode: 0o600 });
  await configurer(st, (t) => t.replace('[[pipeline.output]]', '[[pipeline.output]]\nkind = "ntrip"\nhost = "127.0.0.1"\nport = 9\nmountpoint = "ESSAI"\n' +
    'password_file = "secrets/caster-essai"\n[[pipeline.output]]'));
  // Fenêtre commune : elle dit lequel retaper, et la commande de la machine.
  const en = await ouvrir(nav, st, { langue: 'en', largeur: 390 });
  let b = await aller(en, st, 'connexion.html', 'en');
  await b.locator('#cx-choisir').click();
  let f = b.locator('#sm-dlg');
  await f.waitFor();
  assert.match(await f.innerText(), /caster 127\.0\.0\.1 \(ESSAI\)/);
  assert.ok(!(await f.innerHTML()).includes('essai-du-caster'));
  await f.locator('summary').click();
  assert.match(await f.innerText(), /--reset-password[\s\S]*docker restart/);
  await en.locator('#sm-preuve').fill('pas-le-bon');
  for (const id of ['#sm-mdp1', '#sm-mdp2']) await en.locator(id).fill(MDP);
  await en.locator('#sm-go').click();
  await b.locator('#sm-msg').filter({ hasText: 'none of the passwords' }).waitFor();
  assert.equal(await en.locator('#sm-mdp1').inputValue(), MDP, 'saisie gardée après le refus');
  assert.ok(await en.evaluate(() => document.documentElement.scrollWidth) <= 390);
  await en.ctx.close();
  // Rappel sur les pages, puis carte « Mots de passe ».
  const page = await ouvrir(nav, st);
  for (const p of ['accueil.html', 'reglages.html', 'diagnostics.html']) {
    b = await aller(page, st, p);
    assert.match(await b.locator('.sans-mdp').innerText(), /Aucun mot de passe n'est choisi/);
    // À la largeur du contenu, comme les cartes de la page.
    const bords = await b.locator('.sans-mdp').evaluate((e) => {
      const main = document.querySelector('[data-lang]:not([hidden]) main.main');
      if (!main) return null;
      const m = main.getBoundingClientRect(), s = getComputedStyle(main), r = e.getBoundingClientRect(), p = getComputedStyle(e);
      // Le texte du rappel commence et finit là où commencent et finissent les cartes.
      return [r.left + parseFloat(p.paddingLeft) - m.left - parseFloat(s.paddingLeft),
        m.right - parseFloat(s.paddingRight) - r.right + parseFloat(p.paddingRight)];
    });
    assert(bords && bords.every((x) => Math.abs(x) <= 2), p + ' : rappel non aligné : ' + bords);
  }
  await b.locator('.sans-mdp a').click();
  await page.waitForURL('**/vigie/systeme.html#mots-de-passe');
  await b.locator('#mdp-page').click();
  assert.match(await b.locator('.voile').innerText(), /caster 127\.0\.0\.1 \(ESSAI\)[\s\S]*docker restart/);
  await page.locator('#mdp-preuve').fill('pas-le-bon');
  for (const id of ['#mdp-nouveau', '#mdp-encore']) await page.locator(id).fill(MDP);
  await page.locator('.voile [data-ok]').click();
  await page.locator('#mdp-msg').filter({ hasText: 'aucun des mots de passe' }).waitFor();
  await page.locator('#mdp-preuve').fill('essai-du-caster');
  await page.locator('.voile [data-ok]').click();
  await page.locator('#mdp-nouveau').waitFor({ state: 'detached' });
  assert.ok((await st.lire('/api/login')).configured);
  b = await aller(page, st, 'accueil.html');
  assert.equal(await page.locator('.sans-mdp').count(), 0);
  await page.ctx.close();
}

// Dépôt masqué sans session : dit par la page, gardé par un réglage de la même sortie, visible une fois connecté.
async function depot(nav, st) {
  await configurer(st, (t) => t.replace('kind = "file"', 'kind = "rinex"\npush = "depot-essai:base"'));
  const page = await ouvrir(nav, st), b = await aller(page, st, 'enregistrements.html#depot');
  const champ = b.locator('[data-depot] input').first();
  await champ.waitFor();
  assert.equal(await champ.inputValue(), '');
  assert.match(await b.locator('[data-depot]').first().innerText(), /Un dépôt est réglé/);
  assert.ok(!(await b.innerHTML()).includes('depot-essai'));
  const r = await aller(page, st, 'reglages.html');
  await saisir(r, '[data-k$="keep_days"]', '400');
  const pid = st.proc.pid;
  await r.locator('[data-ra="enregistrer"]').click();
  await st.relance(pid);
  const lu = fs.readFileSync(path.join(st.dir, 'station.toml'), 'utf8');
  assert.match(lu, /keep_days = 400/);
  assert.match(lu, /push = "depot-essai:base"/, 'le dépôt que la page ne voit pas est gardé');
  await st.http('POST', '/api/login/setup', { password: MDP });
  const vu = await ouvrir(nav, st), v = await aller(vu, st, 'enregistrements.html#depot');
  await v.locator('[data-depot] input').first().waitFor();
  assert.equal(await v.locator('[data-depot] input').first().inputValue(), 'depot-essai:base');
  await vu.ctx.close();
  await page.ctx.close();
}

(async () => {
  const args = process.argv.slice(2);
  const a = {};
  for (let i = 0; i < args.length; i += 2) a[args[i]] = args[i + 1];
  const cas = { reprise, expiree, preuve, depot };
  assert.ok(a['--station'] && a['--faux'], '--station BIN --faux BIN [--cas ' + Object.keys(cas).join('|') + ']');
  if (a['--cas']) assert.ok(Object.hasOwn(cas, a['--cas']));
  const nav = await navigateur();
  let faux = 0;
  try {
    for (const nom of a['--cas'] ? [a['--cas']] : Object.keys(cas)) {
      const st = new Station(a['--station'], a['--faux'], { chaines: ['toit'] });
      try {
        await st.lancer();
        await cas[nom](nav, st);
        console.log('ok', nom);
      } catch (e) { faux++; console.error('ECHEC', nom, e); } finally { st.arreter(); st.nettoyer(); }
    }
  } finally { await nav.close(); }
  assert.equal(faux, 0, faux + ' cas en échec');
})().catch((e) => { console.error(e); process.exitCode = 1; });

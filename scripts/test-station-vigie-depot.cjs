// SPDX-License-Identifier: AGPL-3.0-or-later
// Pages servies par la Station du banc. Toutes les API sont simulées dans
// Chromium, y compris les refus. Aucun envoi vers la Station ou un dépôt.
'use strict';
const assert = require('node:assert/strict');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const base = process.argv[process.argv.indexOf('--station') + 1];
assert.match(base, /^http:\/\/127\.0\.0\.1:\d+$/);

async function verifier(nav, lg, largeur) {
  const p = await nav.newPage({ viewport: { width: largeur, height: 900 }, locale: lg });
  await require("./vigie-ouvrir.cjs")(p);
  p.setDefaultTimeout(4500);
  const relecture = lg === 'fr' && largeur === 390;
  if (relecture) await p.clock.install();
  const erreurs = [], envois = [];
  p.on('pageerror', e => erreurs.push(e.message));
  p.on('console', m => { if (/content security policy/i.test(m.text())) erreurs.push(m.text()); });
  await p.addInitScript(({ origine, langue }) => {
    if (location.origin === origine) localStorage.setItem('rtkc.lang', langue);
  }, { origine: base, langue: lg });
  const pipelines = [{ id: 'toit' }, { id: 'derivee', derived: true }, { id: 'mat' }];
  const fichier = { kind: 'file', dir: 'local', keep_days: 30 };
  const rinex = { kind: 'rinex', dir: 'observations', marker: 'ESSAI', keep_days: 24, interval_s: 15,
    version: '3.05', period: 'daily', gzip: false, hatanaka: true };
  const sorties = [fichier];
  const donnees = {
    '/api/vigie': { pipelines }, '/api/status': { pipelines }, '/api/login': { configured: true, logged_in: true },
    '/api/config': { pipeline: pipelines.map(q => ({ id: q.id, output: q.id === 'mat' ? sorties : [] })) },
    '/api/records': { recordings: [] }, '/api/records/push': { outputs: [] },
    '/api/settings': { pipelines: pipelines.map(q => ({ ...q, inputs: [], outputs: [] })) }
  };
  let accepte = false;
  await p.route('**/*', r => {
    const req = r.request(), url = new URL(req.url()), chemin = url.pathname;
    if (url.origin === base) {
      if (req.method() === 'GET' && chemin.startsWith('/vigie/')) return r.continue();
      if (req.method() === 'GET' && chemin.startsWith('/api/')) return r.fulfill({ json: donnees[chemin] || {} });
      if (req.method() === 'POST' && ['/api/settings/apply', '/api/vigie/settings/apply'].includes(chemin)) {
        envois.push([chemin, req.postDataJSON()]);
        return r.fulfill({ json: { applied: accepte, restart_in_s: accepte ? 2 : 0 } });
      }
    }
    erreurs.push(req.method() + ' ' + chemin);
    return r.abort();
  });
  const page = base + '/vigie/enregistrements.html', main = p.locator('[data-lang=' + lg + ']:visible main');
  const depot = main.locator('#depot'), dialogue = p.locator('dialog.voile[open]');
  const ouvrir = async () => {
    await p.goto(page + '#depot');
    await main.waitFor();
    assert.equal(await depot.count(), 1, 'formulaire de configuration accessible par #depot');
    assert.ok(await depot.evaluate(el => el === document.activeElement));
    assert.ok(await p.evaluate(() => document.documentElement.scrollWidth <= innerWidth + 1));
  };
  await ouvrir();
  assert.equal(await depot.locator('input').count(), 0, 'aucune destination sur une sortie RTCM');
  assert.deepEqual(await depot.locator('a').evaluateAll(l => l.map(a => a.getAttribute('href'))),
    ['reglages.html#enregistrement', 'reglages-r2.html#enregistrement']);
  await depot.locator('a').last().click();
  await main.locator('#enregistrement:focus').waitFor();
  assert.ok(p.url().endsWith('reglages-r2.html#enregistrement'));

  // Chemin accepté dans station.toml mais hors du format de saisie du formulaire.
  sorties.push({ ...rinex, push: 'archives:lot+1' });
  const date = '2026-01-02T03:04:05Z';
  donnees['/api/records/push'].outputs.push({ pipeline: 'mat', index: 1, push: sorties[1].push,
    journal: 'ok', report: { last_ok_utc: date, recent: [{ at_utc: date, file: 'essai.rnx', state: 'sent' }] } });
  await ouvrir();
  const existant = depot.locator('input');
  assert.equal(await existant.inputValue(), '');
  const avis = depot.locator('[id$="-format"]');
  assert.match(await avis.innerText(), lg === 'fr'
    ? /destination est déjà enregistrée.*remplacera l’ancienne/
    : /destination is already saved.*will replace the previous one/);
  assert.ok((await existant.getAttribute('aria-describedby')).split(' ').includes(await avis.getAttribute('id')));
  const historique = main.locator('section').filter({ has: p.locator('a[href="#depot"]') });
  assert.match(await historique.innerText(), lg === 'fr'
    ? /toutes les destinations.*ne confirme pas la réception par le nouveau dépôt/
    : /all destinations.*does not confirm delivery to the new destination/);
  await existant.fill('archives:nouveau');
  await depot.locator('[data-valider-depot]').click();
  await dialogue.locator('[data-non]').click();
  await dialogue.waitFor({ state: 'detached' });
  assert.ok(await avis.isVisible());
  assert.deepEqual(envois, [], 'aucun remplacement implicite du chemin existant');
  await p.goto('about:blank');
  sorties.pop();
  donnees['/api/records/push'].outputs.length = 0;

  sorties.push({ ...rinex }, { ...rinex, dir: 'autre', enabled: false, push: 'archives:ancien' });
  await ouvrir();
  assert.equal(await depot.locator('input').count(), 2);
  assert.equal(await avis.count(), 0);
  assert.equal(await depot.locator('input').last().inputValue(), 'archives:ancien');
  assert.match(await depot.locator('#aide-depot').innerText(), lg === 'fr'
    ? /ne vérifie ni la présence de rclone ni l’accès au dépôt/
    : /does not check whether rclone is installed or whether the remote is accessible/);
  const ligne = depot.locator('[data-depot]').first(), champ = ligne.locator('input');
  const sauver = ligne.locator('[data-valider-depot]'), oui = dialogue.locator('[data-oui]');
  for (const valeur of ['', '-option:dossier', 'nom:-option', 'nom,destination:chemin', 'nom:../dossier',
    'https://exemple.invalid', 'nom:dossier?champ=valeur', 'nom:dossier;autre']) {
    await champ.fill(valeur);
    await sauver.click();
    assert.equal(await ligne.locator('[role=alert]').count(), 1, 'refus local de ' + valeur);
    assert.equal(await dialogue.count(), 0);
  }
  const autre = depot.locator('input').last();
  await autre.fill('archives:brouillon');
  await champ.fill('archives:rinex/annuel');
  await sauver.click();
  assert.match(await dialogue.innerText(), /R2 · mat · .*2.*archives:rinex\/annuel/);
  assert.match(await dialogue.innerText(), lg === 'fr'
    ? /redémarrera.*sortie est active.*tentera.*à cette destination.*enregistrements déjà en attente/
    : /will restart.*output is active.*will try.*to this destination.*recordings already pending/);
  assert.ok(await dialogue.locator('[data-non]').evaluate(b => b === document.activeElement));
  await dialogue.locator('[data-non]').click();
  await dialogue.waitFor({ state: 'detached' });
  assert.equal(await champ.inputValue(), 'archives:rinex/annuel');
  sorties[1].keep_days = 25;
  await sauver.click();
  await oui.click();
  await ligne.locator('[role=alert]').filter({ hasText: /sortie a changé|output has changed/ }).waitFor();
  assert.deepEqual(envois, [], 'aucune écriture avant accord sur une sortie inchangée');

  sorties[1].keep_days = 24;
  const cible = { ...rinex, op: 'recording_set', pipeline: 'mat', index: 1, push: 'archives:rinex/annuel' };
  await sauver.click();
  await oui.click();
  await ligne.locator('[role=alert]').filter({ hasText: /non confirmé|not confirmed/ }).waitFor();
  assert.equal(await champ.inputValue(), cible.push);
  assert.deepEqual(envois, [['/api/settings/apply', { change: cible }]]);
  accepte = true;
  await sauver.click();
  await oui.click();
  await ligne.locator('[role=status]').filter({ hasText: /enregistré|saved/ }).waitFor();
  assert.equal(envois.length, 2);
  assert.deepEqual(envois[1], envois[0]);
  assert.equal(await champ.inputValue(), cible.push, 'destination acceptée visible pendant le redémarrage');
  assert.equal(await autre.inputValue(), 'archives:brouillon', 'brouillon de la seconde sortie conservé');
  if (relecture) {
    // La première relecture renvoie encore les anciens réglages, puis la Station redémarrée répond.
    await p.clock.fastForward(2600);
    await ligne.locator('[role=alert]').filter({ hasText: /pas encore relue/ }).waitFor();
    assert.equal(await champ.inputValue(), cible.push);
    assert.ok(await sauver.isDisabled(), 'ne pas écraser la destination tant que sa relecture est incertaine');
    sorties[1].push = cible.push;
    await p.clock.fastForward(31000);
    await ligne.locator('[data-valider-depot]:enabled').waitFor();
    assert.equal(await champ.inputValue(), cible.push);
    assert.equal(await autre.inputValue(), 'archives:brouillon');
    await champ.fill('archives:suivant');
    await champ.blur();
    await p.clock.fastForward(31000);
    await ligne.locator('input[value="archives:suivant"]').waitFor();
    assert.equal(await champ.inputValue(), 'archives:suivant', 'une nouvelle saisie survit à la relecture périodique');
    assert.equal(envois.length, 2);
    delete sorties[1].push;
  }

  await p.goto(page);
  await main.locator('a[href="#depot"]').click();
  await depot.locator('input').last().waitFor();
  assert.ok(await depot.evaluate(el => el === document.activeElement));
  const arret = depot.locator('[data-retirer-depot]');
  await arret.click();
  assert.match(await dialogue.innerText(), /R2 · mat · .*3/);
  await p.keyboard.press('Escape');
  await dialogue.waitFor({ state: 'detached' });
  assert.equal(envois.length, 2);
  await arret.click();
  await oui.click();
  await depot.locator('[role=status]').filter({ hasText: /enregistré|saved/ }).waitFor();
  assert.equal(await depot.locator('input').last().inputValue(), '', 'désactivation visible dès la réponse du serveur');
  assert.equal(await depot.locator('[data-retirer-depot]').count(), 0, 'aucune nouvelle désactivation proposée');
  assert.equal(envois.length, 3);
  assert.deepEqual(envois[2], ['/api/vigie/settings/apply', { changes: [
    { ...cible, index: 2, dir: 'autre', push: null },
    { op: 'output_enable', pipeline: 'mat', index: 2, enabled: false }
  ] }], 'couper le transfert laisse la sortie désactivée');
  assert.deepEqual(erreurs, []);
  await p.close();
  console.log('OK', lg, largeur, 'dépôt RINEX, sans transfert');
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try {
    for (const lg of ['fr', 'en']) for (const largeur of [390, 1440]) await verifier(nav, lg, largeur);
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

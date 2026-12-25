// SPDX-License-Identifier: AGPL-3.0-or-later
// Saisies sans surprise, dans Chromium : la position d'un récepteur (pages « Récepteur 1 » à « 4 ») n'est
// envoyée qu'après une confirmation qui montre l'ancienne, la nouvelle et l'écart en mètres ; l'identité et
// les alertes (page « Station ») ne sont envoyées que par le bouton de leur carte. Les pages sont lues dans
// leur dossier et toutes les réponses de la Station sont simulées : aucune Station, aucun réseau.
// Lancé par « make test-station-reseau ».
// Usage : node scripts/test-station-vigie-saisie.cjs --vigie c_port/station-reseau/vigie --pages PAGES.JS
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

const IDS = ['toit', 'mat', 'banc', 'cour'];
const LLH = [47.123456789, -1.5, 100.25];
// 1e-5 degré vers le nord : rayon de courbure du méridien GRS80 à 47,12° (6 369 752 m) × 1,74533e-7 = 1,1117 m.
const canaux = { ntfy: null, email_to: 'a@essai.invalid', email_smtp: 'smtp://127.0.0.1:9', min_level: 'warning', quiet_s: 300, resolved: true, webhook: 'http://127.0.0.1:9/w' };

// Ouvre une page, joue `geste`, rend les envois [chemin, corps]. `refus` : réponses en erreur, dans l'ordre.
async function jouer(nav, page, langue, { positions = {}, notify = { channels: canaux }, refus = [] } = {}, geste) {
  const ctx = await nav.newContext({ viewport: { width: 1280, height: 900 }, locale: langue });
  const envois = [];
  try {
    await ctx.addInitScript((l) => localStorage.setItem('rtkc.lang', l), langue);
    const pr = await ctx.newPage();
    pr.setDefaultTimeout(4000);
    pr.on('pageerror', (e) => eq(e.message, null, page + ' : erreur de script'));
    const pipelines = IDS.map((id) => ({ id, enabled: true, inputs: [{ kind: 'serial', device: '/dev/essai-' + id, baud: 115200, label: 'série' }],
      station: { has_position: !!positions[id], frame: positions[id] ? 'ITRF2020' : null }, outputs: [], secours: [], complete: [] }));
    const lire = { '/api/settings': { station: { name: 'Essai', tagline: 'Titre' }, notify, pipelines, copies: [], journal: [], ports: [] },
      '/api/login': { configured: true, logged_in: true }, '/api/vigie/settings': { code: 'ESSA', commune: 'Ici', pays: 'France' },
      '/api/position': { pipelines: IDS.map((id) => ({ id, declared: !!positions[id], llh: positions[id] === 'cachee' ? null : positions[id] || null, frame: positions[id] ? 'ITRF2020' : null, origin: null })) },
      '/api/status': { name: 'Essai', pipelines: IDS.map((id) => ({ id, outputs: [] })) },
      '/api/vigie': { pipelines: IDS.map((id) => ({ id, label: 'Le ' + id })), max_receivers: 4 } };
    await ctx.route('**/*', async (r) => {
      const q = r.request(), u = new URL(q.url());
      if (u.origin !== BASE) return r.abort();
      if (u.pathname.startsWith('/api/')) {
        if (q.method() === 'GET') return r.fulfill({ json: lire[u.pathname] || {} });
        envois.push([u.pathname, q.postDataJSON()]);
        const non = refus.shift();
        return non ? r.fulfill({ status: 422, json: { error: non, code: 'settings_refused' } }) : r.fulfill({ status: 202, json: { applied: true, what: 'essai', restart_in_s: /vigie.settings$/.test(u.pathname) ? undefined : 2 } });
      }
      const nom = path.basename(u.pathname), f = nom === 'pages.js' ? PAGES : path.join(VIGIE, nom);
      return fs.existsSync(f) ? r.fulfill({ path: f }) : r.fulfill({ status: 404, body: '' });
    });
    await pr.goto(BASE + '/vigie/' + page);
    const main = pr.locator('[data-lang="' + langue + '"] main');
    await main.locator('h1').waitFor();
    const dit = (re) => main.locator('[role=status]').first().filter({ hasText: re }).waitFor();
    await geste({ pr, main, dlg: pr.locator('dialog.voile'), envois, lire, dit, calme: () => pr.waitForTimeout(250) });
  } catch (e) {
    eq(e.message.split('\n')[0], null, page + ' (' + langue + ') : geste impossible');
  } finally { await ctx.close(); }
  return envois;
}

async function position(nav) {
  const formulaire = (main) => ({ champ: (c) => main.locator('[data-form="position"] [data-f="' + c + '"]'), bouton: main.locator('[data-ra="position"]') });
  for (const [i, id] of IDS.entries()) {
    const page = i ? 'reglages-r' + (i + 1) + '.html' : 'reglages.html', quoi = 'Position R' + (i + 1) + ' : ';
    await jouer(nav, page, 'fr', { positions: { [id]: LLH } }, async ({ main, dlg, envois, dit, calme }) => {
      const { champ, bouton } = formulaire(main);
      await bouton.click();
      await calme();
      eq([envois.length, await dlg.count()], [0, 0], quoi + 'rien de changé, rien d\'envoyé');
      await dit(/aucun changement/);
      await champ('lat').fill('47,123466789');
      await champ('h').fill('99,75');
      await bouton.click();
      await dlg.waitFor();
      eq(envois.length, 0, quoi + 'aucun envoi avant la confirmation');
      const texte = await dlg.innerText();
      ok(/Position actuelle : 47,123456789°, -1,500000000°, 100,2500 m \(ITRF2020\)/.test(texte), quoi + 'ancienne position montrée');
      ok(/Nouvelle position : 47,123466789°, -1,500000000°, 99,7500 m \(ITRF2020\)/.test(texte), quoi + 'nouvelle position montrée');
      ok(/Écart : 1,1117 m à l'horizontale, -0,5000 m en hauteur/.test(texte), quoi + 'écart en mètres, horizontal et hauteur');
      ok(/redémarre/.test(texte), quoi + 'redémarrage annoncé');
      await dlg.locator('[data-non]').click();
      await calme();
      eq([envois.length, await champ('lat').inputValue()], [0, '47,123466789'], quoi + 'annuler n\'envoie rien et garde la saisie');
      await bouton.click();
      await dlg.locator('[data-oui]').click();
      await dit(/Enregistré/);
      eq(envois, [['/api/settings/apply', { change: { op: 'position_set', pipeline: id, lat: 47.123466789, lon: -1.5, h: 99.75, frame: 'ITRF2020', origin: '' } }]], quoi + 'un seul envoi, après le oui');
    });
  }
  await jouer(nav, 'reglages.html', 'en', { refus: ['position hors limites'] }, async ({ main, dlg, envois, dit, calme }) => {
    const { champ, bouton } = formulaire(main);
    await champ('lat').fill('47.1');
    await bouton.click();
    await dit(/Unreadable position/);
    eq([envois.length, await champ('lat').inputValue()], [0, '47.1'], 'Première position : incomplète, refusée dans la page, saisie gardée');
    await champ('lon').fill('-1.5');
    await champ('h').fill('100');
    await bouton.click();
    await dlg.waitFor();
    const texte = await dlg.innerText();
    ok(/this is the first one, there is no offset/.test(texte) && !/Offset:/.test(texte), 'Première position : dite comme telle, sans écart');
    await dlg.locator('[data-oui]').click();
    await dit(/Refused by the station/);
    eq(await champ('lat').inputValue(), '47.1', 'Position refusée : saisie gardée');
    await calme();
    await bouton.click();
    await dlg.locator('[data-oui]').click();
    await dit(/Saved/);
    eq(envois.length, 2, 'Position refusée : la même valeur repart');
  });
  // Changée ailleurs depuis l'ouverture de la page : c'est la position du moment qui est montrée.
  await jouer(nav, 'reglages.html', 'fr', { positions: { toit: LLH } }, async ({ main, dlg, lire }) => {
    const { champ, bouton } = formulaire(main);
    lire['/api/position'].pipelines[0].llh = [48, 2, 50];
    await champ('frame').fill('RGF93');
    await bouton.click();
    await dlg.waitFor();
    const texte = await dlg.innerText();
    ok(/Position actuelle : 48,000000000°/.test(texte), 'Position changée ailleurs : relue avant la confirmation');
    ok(/repère change/.test(texte), 'Repère changé : l\'écart est dit sans conversion');
  });
  const e = await jouer(nav, 'reglages.html', 'fr', { positions: { toit: 'cachee' } }, async ({ main, dit }) => {
    const { champ, bouton } = formulaire(main);
    for (const [c, v] of [['lat', '47'], ['lon', '1'], ['h', '5']]) await champ(c).fill(v);
    await bouton.click();
    await dit(/connectez-vous/);
  });
  eq(e, [], 'Position déclarée mais cachée : ni « première position », ni envoi');
}

async function station(nav) {
  for (const [langue, avertit, rien] of [['fr', /redémarre la station : la diffusion/, /aucun changement/], ['en', /restarts the station: broadcasting/, /no change/]]) {
    await jouer(nav, 'reglages-station.html', langue, { refus: ['nom refusé'] }, async ({ main, envois, dit, calme }) => {
      const nom = main.getByLabel(langue === 'fr' ? 'Nom de la station' : 'Station name'), titre = main.getByLabel(langue === 'fr' ? 'Titre en haut' : 'Title at the top');
      const code = main.getByLabel(langue === 'fr' ? 'Code court' : 'Short code');
      const carte = main.locator('section.p:has([data-ra="identite"])'), sauver = main.locator('[data-ra="identite"]');
      await nom.fill('Ferme');
      await titre.fill('');
      await titre.blur();
      await calme();
      eq(envois, [], 'Identité (' + langue + ') : quitter un champ n\'envoie rien');
      ok(avertit.test(await carte.innerText()), 'Identité (' + langue + ') : redémarrage écrit sur la carte');
      await sauver.click();
      await dit(/nom refusé/);
      eq([await nom.inputValue(), await titre.inputValue()], ['Ferme', ''], 'Identité (' + langue + ') : saisie gardée après un refus');
      await nom.fill('Ferme');
      await sauver.click();
      await dit(/Enregistré|Saved/);
      const un = ['/api/settings/apply', { change: { op: 'station_name', name: 'Ferme', tagline: '' } }];
      eq(envois, [un, un], 'Identité (' + langue + ') : nom et titre en un envoi, renvoyés tels quels après un refus');
      eq(await nom.inputValue(), 'Ferme', 'Identité (' + langue + ') : nouveau nom affiché sans attendre la relecture');
      await calme();
      await sauver.click();
      await dit(rien);
      eq(envois.length, 2, 'Identité (' + langue + ') : rien de changé, rien d\'envoyé');
      await code.fill('ESS2');
      await sauver.click();
      await calme();
      eq(envois.slice(2), [['/api/vigie/settings', { code: 'ESS2' }]], 'Identité (' + langue + ') : code court seul, sans redémarrage');
    });
    await jouer(nav, 'reglages-station.html', langue, { refus: ['alerte refusée'] }, async ({ main, envois, dit, calme }) => {
      const courriel = main.getByLabel(langue === 'fr' ? 'Courriel : destinataire' : 'Email: recipient'), niveau = main.getByLabel(langue === 'fr' ? 'Niveau envoyé' : 'Level sent');
      const carte = main.locator('section.p:has([data-ra="alertes"])'), sauver = main.locator('[data-ra="alertes"]');
      await courriel.fill('b@essai.invalid');
      await niveau.selectOption('critical');
      await niveau.blur();
      await calme();
      eq(envois, [], 'Alertes (' + langue + ') : quitter un champ n\'envoie rien');
      ok(/redémarre la station|restarts the station/.test(await carte.innerText()), 'Alertes (' + langue + ') : redémarrage écrit sur la carte');
      await main.locator('[data-ra="essai"]').click();
      await dit(/Enregistrez d'abord|Save the alerts first/);
      eq(envois, [], 'Alertes (' + langue + ') : pas d\'essai avec des réglages non enregistrés');
      await sauver.click();
      await dit(/alerte refusée/);
      eq([await courriel.inputValue(), await niveau.inputValue()], ['b@essai.invalid', 'critical'], 'Alertes (' + langue + ') : saisie gardée après un refus');
      await sauver.click();
      await dit(/Enregistré|Saved/);
      eq(envois.map(([c, b]) => [c, b.change.op, b.change.email_to, b.change.min_level, b.change.webhook]), Array(2).fill(['/api/settings/apply', 'notify_set', 'b@essai.invalid', 'critical', canaux.webhook]),
        'Alertes (' + langue + ') : un seul envoi par clic, renvoyé tel quel après un refus, autres canaux gardés');
      await calme();
      await sauver.click();
      await dit(rien);
      eq(envois.length, 2, 'Alertes (' + langue + ') : rien de changé, rien d\'envoyé');
    });
  }
  const e = await jouer(nav, 'reglages-station.html', 'fr', { notify: {} }, async ({ main, dit }) => {
    await main.getByLabel('Niveau envoyé').selectOption('info');
    await main.locator('[data-ra="alertes"]').click();
    await dit(/au moins un canal/);
    await main.getByLabel('ntfy : URL').fill('http://127.0.0.1:9/s');
    await main.getByLabel('Silence').fill('5 min');
    await main.locator('[data-ra="alertes"]').click();
    await dit(/nombre entier de secondes/);
  });
  eq(e, [], 'Alertes sans canal ou silence illisible : la page le dit, rien n\'est envoyé');
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try { await position(nav); await station(nav); } finally { await nav.close(); }
  console.log(n + ' vérifications, ' + echecs + ' échec(s)');
  process.exit(echecs ? 1 : 0);
})();

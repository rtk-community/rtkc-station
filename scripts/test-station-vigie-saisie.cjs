// SPDX-License-Identifier: AGPL-3.0-or-later
// Saisies sans surprise, dans Chromium : la position d'un récepteur (pages « Récepteur 1 » à « 4 ») n'est
// envoyée qu'après une confirmation qui montre l'ancienne, la nouvelle et l'écart en mètres ; l'identité et
// les alertes (page « Station ») ne sont envoyées que par un bouton « Enregistrer » ; la réponse se lit à
// l'écran, sur téléphone aussi, et le clavier garde sa place. Les pages sont lues dans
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

// Ouvre une page, joue `geste`, rend les envois [chemin, corps]. `refus` : réponses en erreur, dans l'ordre
// (une fonction : la Station applique le changement puis la réponse se perd). `porte.attend` : promesse qui
// retient la réponse aux envois, pour agir à coup sûr pendant l'envoi.
async function jouer(nav, page, langue, { positions = {}, sorties = [], antennes = null, notify = { channels: canaux }, refus = [], porte = {}, ecran = { width: 1280, height: 900 } } = {}, geste) {
  const ctx = await nav.newContext({ viewport: ecran, locale: langue });
  const envois = [];
  try {
    await ctx.addInitScript((l) => localStorage.setItem('rtkc.lang', l), langue);
    const pr = await ctx.newPage();
    await require("./vigie-ouvrir.cjs")(pr);
    pr.setDefaultTimeout(4000);
    pr.on('pageerror', (e) => eq(e.message, null, page + ' : erreur de script'));
    const pipelines = IDS.map((id) => ({ id, enabled: true, inputs: [{ kind: 'serial', device: '/dev/essai-' + id, baud: 115200, label: 'série' }],
      station: { station_id: 12, has_position: !!positions[id], frame: positions[id] ? 'ITRF2020' : null }, outputs: sorties, secours: [], complete: [] }));
    const lire = { '/api/antennes': antennes ? { fichier: { edition: 'igs20' } } : {}, '/api/antennes/liste': { antennes }, '/api/settings': { station: { name: 'Essai', tagline: 'Titre' }, notify, pipelines, copies: [], journal: [], ports: [] },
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
        await porte.attend;
        if (typeof non === 'function') { non(lire); return r.abort(); }
        return non ? r.fulfill({ status: 422, json: { error: non, code: 'settings_refused' } }) : r.fulfill({ status: 202, json: { applied: true, what: 'essai', restart_in_s: /vigie.settings$/.test(u.pathname) ? undefined : 2 } });
      }
      const nom = path.basename(u.pathname), f = nom === 'pages.js' ? PAGES : path.join(VIGIE, nom);
      return fs.existsSync(f) ? r.fulfill({ path: f }) : r.fulfill({ status: 404, body: '' });
    });
    await pr.goto(BASE + '/vigie/' + page);
    const main = pr.locator('[data-lang="' + langue + '"] main');
    await main.locator('h1').waitFor();
    // Le message attendu est écrit, et on le voit : entier dans l'écran, sous rien d'autre.
    const dit = async (re) => {
      const m = main.locator('[role=status]').filter({ hasText: re });
      await m.waitFor();
      ok(await m.evaluate((e) => {
        const b = e.getBoundingClientRect(), dessus = document.elementFromPoint(b.left + 5, b.top + b.height / 2);
        return b.top >= 0 && b.bottom <= innerHeight && e.contains(dessus);
      }), page + ' (' + langue + ', ' + ecran.width + ' px) : message à l\'écran, ' + re);
    };
    await geste({ pr, main, dlg: pr.locator('dialog.voile'), envois, lire, dit, calme: () => pr.waitForTimeout(250) });
  } catch (e) {
    eq(e.message.split('\n')[0], null, page + ' (' + langue + ') : geste impossible');
  } finally { await ctx.close(); }
  return envois;
}
const TELEPHONE = { width: 390, height: 844 };
// Élément qui a le focus : son data-ra, sinon sa balise.
const focus = (pr) => pr.evaluate(() => document.activeElement.getAttribute('data-ra') || document.activeElement.nodeName);
// Bouton touché au bas ou au milieu de l'écran : `ou` est la place demandée avant le geste.
const placer = (bouton, ou) => bouton.evaluate((e, block) => e.scrollIntoView({ block }), ou);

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
      ok(/Position actuelle : 47,123456789° Nord, 1,500000000° Ouest, 100,2500 m \(ITRF2020\)/.test(texte), quoi + 'ancienne position montrée');
      ok(/Nouvelle position : 47,123466789° Nord, 1,500000000° Ouest, 99,7500 m \(ITRF2020\)/.test(texte), quoi + 'nouvelle position montrée');
      ok(/Écart : 1,1117 m à l'horizontale, −0,5000 m en hauteur/.test(texte), quoi + 'écart en mètres, horizontal et hauteur');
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
  await jouer(nav, 'reglages.html', 'fr', {}, async ({ main, dlg, envois }) => {
    const { champ, bouton } = formulaire(main);
    await champ('lat').fill('-48,5');
    await champ('lon').fill('2,25');
    await champ('h').fill('-12,5');
    await bouton.click();
    await dlg.waitFor();
    ok((await dlg.innerText()).includes('48,500000000° Sud, 2,250000000° Est, -12,5000 m'), 'Position au sud et à l’est, hauteur négative');
    await dlg.locator('[data-non]').click();
    eq(envois.length, 0, 'Position annulée sans envoi');
  });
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
    ok(texte.includes('47.100000000° North, 1.500000000° West, 100.0000 m'), 'Position en anglais avec les deux directions');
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
  // Quitter un champ de la position ne touche pas aux autres formulaires de la page.
  await jouer(nav, 'reglages.html', 'fr', { positions: { toit: LLH } }, async ({ main, calme }) => {
    const { champ } = formulaire(main), groupe = main.locator('[data-f="antenna_group"]'), secours = main.locator('[data-f="secours:mat"]');
    await groupe.fill('MonGroupe');
    await secours.check();
    await champ('lat').fill('47,2');
    await champ('lat').press('Tab');
    await calme();
    eq([await groupe.inputValue(), await secours.isChecked(), await champ('lat').inputValue()], ['MonGroupe', true, '47,2'], 'Position : quitter un champ garde les saisies des autres cartes');
    ok(await champ('lat').evaluate((x) => x.closest('.fd').classList.contains('mod')), 'Position : champ modifié marqué');
  });
  // Réponse perdue après un enregistrement réussi : le clic suivant montre la position en service.
  await jouer(nav, 'reglages.html', 'fr', { positions: { toit: LLH }, refus: [(lire) => { lire['/api/position'].pipelines[0].llh = [47.2, -1.5, 100.25]; lire['/api/position'].pipelines[0].frame = 'RGF93'; }] }, async ({ main, dlg, envois, dit, calme }) => {
    const { champ, bouton } = formulaire(main);
    await champ('lat').fill('47,2');
    await champ('frame').fill('RGF93');
    await bouton.click();
    await dlg.locator('[data-oui]').click();
    await dit(/ne répond pas/);
    for (const fois of ['deuxième', 'troisième']) {
      await bouton.click();
      await dit(/aucun changement/);
      await calme();
      eq([await champ('lat').inputValue(), await champ('frame').inputValue(), await dlg.count(), envois.length], ['47,200000000', 'RGF93', 0, 1], 'Position, réponse perdue : ' + fois + ' clic, position en service gardée');
      ok(/Position déclarée : 47,2000000°.*RGF93/.test(await main.locator('[data-form="position"]').innerText()), 'Position, réponse perdue : ' + fois + ' clic, note à jour');
    }
  });
  // Téléphone, puis clavier.
  for (const [langue, rien, fausse] of [['fr', /aucun changement/, /illisible/], ['en', /[Nn]o change|[Nn]othing/, /Unreadable position/]]) {
    for (const ou of ['end', 'center', 'start']) {
      await jouer(nav, 'reglages.html', langue, { positions: { toit: LLH }, ecran: TELEPHONE }, async ({ main, dit }) => {
        const { champ, bouton } = formulaire(main);
        await placer(bouton, ou);
        await bouton.click();
        await dit(rien);
        await champ('lat').fill('x');
        await placer(bouton, ou);
        await bouton.click();
        await dit(fausse);
      });
    }
  }
  await jouer(nav, 'reglages.html', 'fr', { positions: { toit: LLH }, refus: ['non'] }, async ({ pr, main, dlg, dit, calme }) => {
    const { champ, bouton } = formulaire(main);
    await champ('lat').fill('47,2');
    for (const re of [/Refusé/, /Enregistré/]) {
      await bouton.focus();
      await pr.keyboard.press('Enter');
      await dlg.waitFor();
      await pr.keyboard.press('Tab');
      await pr.keyboard.press('Enter');
      await dit(re);
      await calme();
      eq(await focus(pr), 'position', 'Position au clavier : focus rendu au bouton, ' + re);
    }
  });
  // Antenne choisie dans la liste de l'IGS : son centre de phase décale les sorties en ADVNULLANTENNA.
  const sortie = (antenna) => [{ index: 0, kind: 'ntrip', enabled: true, host: 'caster.invalid', port: 2101, mountpoint: 'ESSAI', version: 2, antenna }];
  for (const [langue, antenna, position, attendu] of [['fr', 'null', true, /décale de 90,5 mm en hauteur la position envoyée aux casters en ADVNULLANTENNA\. Si votre position vient d’un calcul fait avec ADVNULLANTENNA, videz le centre de phase L1\./],
    ['en', 'null', true, /shifts by 90\.5 mm in height/], ['fr', 'declared', true, null], ['fr', 'null', false, null]]) {
    const quoi = 'Antenne (' + [langue, antenna, position ? 'position déclarée' : 'sans position'].join(', ') + ') : ';
    const envois = await jouer(nav, 'reglages.html', langue, { positions: position ? { [IDS[0]]: LLH } : {}, sorties: sortie(antenna), antennes: { 'ESSAI ANTENNE   NONE': [1, 2, 90.5] } }, async ({ main, calme }) => {
      const avis = main.locator('[data-pco-nulle]');
      eq(await avis.count(), 0, quoi + 'aucun avis sans changement');
      const champ = main.locator('[data-k="' + IDS[0] + ':antenna"]');
      await champ.fill('ESSAI ANTENNE   NONE');
      await champ.blur();
      await calme();
      if (!attendu) { eq(await avis.count(), 0, quoi + 'aucun avis'); return; }
      ok(attendu.test(await avis.innerText()), quoi + 'avis avant l\'enregistrement');
      const haut = main.locator('[data-k="' + IDS[0] + ':pco_u"]');
      await haut.fill('');
      await haut.blur();
      await calme();
      eq(await avis.count(), 0, quoi + 'avis retiré une fois le centre de phase vidé');
    });
    eq(envois, [], quoi + 'rien n\'est envoyé');
  }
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
  for (const [langue, rien] of [['fr', /aucun changement/], ['en', /no change/]]) {
    for (const ou of ['end', 'center', 'start']) {
      await jouer(nav, 'reglages-station.html', langue, { refus: ['refus sans nom', 'refus un', 'refus deux', 'refus trois'], ecran: TELEPHONE }, async ({ main, dit }) => {
        const toucher = async (ra) => { const b = main.locator('[data-ra="' + ra + '"]'); await placer(b, ou); await b.click(); };
        for (const ra of ['identite', 'alertes', 'canaux']) { await toucher(ra); await dit(rien); }
        await main.locator('[data-k="s:name"]').fill('');
        await toucher('identite');
        await dit(/refus sans nom/); // le nom vide part à la Station
        await main.locator('[data-k="s:name"]').fill('Ferme');
        await toucher('identite');
        await dit(/refus un/);
        await main.locator('[data-k="n:email_to"]').fill('b@essai.invalid');
        await toucher('alertes');
        await dit(/refus deux/);
        await toucher('canaux');
        await dit(/refus trois/);
      });
    }
  }
  // Nom et code court facultatifs : vides, ils s'enregistrent.
  const sansNom = await jouer(nav, 'reglages-station.html', 'fr', {}, async ({ main, lire, dit }) => {
    lire['/api/settings'].station.name = 'Ancien nom';
    await main.locator('[data-k="s:name"]').fill('');
    await main.locator('[data-ra="identite"]').click();
    await dit(/Enregistré/);
  });
  eq(sansNom.map((x) => x[1].change), [{ op: 'station_name', name: '', tagline: null }], 'Identité : le nom vide est accepté');
  // Clavier : le focus reste sur le bouton, refusé ou accepté.
  // La seconde frappe arrive pendant l'envoi, la réponse étant retenue : elle ne renvoie rien.
  const porte = {};
  await jouer(nav, 'reglages-station.html', 'fr', { refus: ['non'], porte }, async ({ pr, main, envois, dit, calme }) => {
    await main.locator('[data-k="s:name"]').fill('Ferme');
    for (const [i, re] of [/Refusé/, /Enregistré/].entries()) {
      let ouvrir;
      porte.attend = new Promise((f) => { ouvrir = f; });
      await main.locator('[data-ra="identite"]').focus();
      await pr.keyboard.press('Enter');
      await pr.keyboard.press('Enter');
      await calme();
      eq(envois.length, i + 1, 'Identité au clavier : une seconde frappe pendant l\'envoi ne renvoie rien, ' + re);
      ouvrir();
      await dit(re);
      await calme();
      eq(await focus(pr), 'identite', 'Identité au clavier : focus gardé, ' + re);
    }
  });
  // Nom ou titre changé ailleurs depuis l'ouverture : seul ce qui est saisi ici change.
  const ailleurs = await jouer(nav, 'reglages-station.html', 'fr', {}, async ({ main, lire, dit, calme }) => {
    lire['/api/settings'].station = { name: 'Nom ailleurs', tagline: 'Titre ailleurs' };
    await main.locator('[data-k="s:tagline"]').fill('Mon titre');
    await main.locator('[data-ra="identite"]').click();
    await dit(/Enregistré/);
    await calme();
    await main.locator('[data-k="s:name"]').fill('N2');
    await main.locator('[data-ra="identite"]').click();
    await dit(/Enregistré/);
  });
  eq(ailleurs.map((x) => x[1].change), [{ op: 'station_name', name: 'Nom ailleurs', tagline: 'Mon titre' }, { op: 'station_name', name: 'N2', tagline: null }],
    'Identité : le nom ou le titre non touché n\'est pas écrasé');
  // Alertes et autres canaux : un seul réglage, dit sur les deux cartes. Le courriel, réparti sur les
  // deux, se règle en un envoi ; la saisie des deux cartes reste après un refus, sans jeton dans le balisage.
  for (const [langue, ensemble] of [['fr', /s'enregistrent ensemble/], ['en', /are saved together/]]) {
    for (const ra of ['alertes', 'canaux']) {
      const quoi = 'Alertes réunies (' + langue + ', bouton ' + ra + ') : ';
      const envoyes = await jouer(nav, 'reglages-station.html', langue, { notify: {}, refus: ['refus du banc'] }, async ({ main, envois, dit, calme }) => {
        const canal = (c) => main.locator('[data-form="canaux"] [data-f="' + c + '"]'), bouton = main.locator('[data-ra="' + ra + '"]');
        for (const r of ['alertes', 'canaux']) ok(ensemble.test(await main.locator('section.p:has([data-ra="' + r + '"])').innerText()), quoi + 'écrit sur la carte ' + r);
        await canal('email_smtp').fill('smtp://127.0.0.1:9');
        await canal('email_from').fill('de@essai.invalid');
        await canal('webhook_token').fill('secret-essai');
        await canal('resolved').click();
        await main.locator('[data-k="n:email_to"]').fill('b@essai.invalid');
        await main.locator('[data-k="n:quiet_s"]').fill('5 min');
        await bouton.click();
        await dit(langue === 'fr' ? /nombre entier/ : /whole number/);
        const etat = async () => [await canal('email_smtp').inputValue(), await canal('email_from').inputValue(), await canal('webhook_token').inputValue(), await canal('resolved').getAttribute('aria-checked'), await main.locator('[data-k="n:email_to"]').inputValue()];
        const saisi = ['smtp://127.0.0.1:9', 'de@essai.invalid', 'secret-essai', 'false', 'b@essai.invalid'];
        eq([envois.length, await etat()], [0, saisi], quoi + 'silence illisible, rien d\'envoyé, saisie gardée');
        await main.locator('[data-k="n:quiet_s"]').fill('60');
        await bouton.click();
        await dit(/refus du banc/);
        await calme();
        eq(await etat(), saisi, quoi + 'refus de la Station, saisie gardée');
        ok(!(await main.innerHTML()).includes('secret-essai'), quoi + 'jeton absent du balisage');
        await bouton.click();
        await dit(/Enregistré|Saved/);
        eq(await canal('webhook_token').inputValue(), '', quoi + 'jeton oublié une fois accepté');
        await bouton.click();
        await dit(langue === 'fr' ? /aucun changement/ : /no change/);
      });
      const corps = { op: 'notify_set', ntfy: null, email_to: 'b@essai.invalid', min_level: 'warning', quiet_s: 60, resolved: false, webhook: null, telegram_chat_id: null,
        email_smtp: 'smtp://127.0.0.1:9', email_user: null, email_from: 'de@essai.invalid', webhook_token: 'secret-essai' };
      eq(envoyes.map((x) => x[1].change), [corps, corps], quoi + 'même envoi avant et après le refus');
    }
  }
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try { await position(nav); await station(nav); } finally { await nav.close(); }
  console.log(n + ' vérifications, ' + echecs + ' échec(s)');
  process.exit(echecs ? 1 : 0);
})();

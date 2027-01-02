// SPDX-License-Identifier: AGPL-3.0-or-later
// Accès en deux gestes. Pages embarquées sur boucle locale et données synthétiques en lecture seule.
'use strict';
const assert = require('node:assert/strict');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const base = process.argv[process.argv.indexOf('--station') + 1];
assert.match(base, /^http:\/\/127\.0\.0\.1:\d+$/);

(async () => {
  const navigateur = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  const erreurs = [];
  try {
    const p = await navigateur.newPage({ viewport: { width: 390, height: 844 }, locale: 'fr-FR' });
    p.setDefaultTimeout(7500);
    const pipelines = [1, 2, 3, 4].map(n => ({ id: 'rx' + n, label: 'Station ' + n, inputs: [],
      sky: [{ sat: 'G0' + n, sys: 'G', az: 90, el: 40, cnr: { L1: 41 } }], outputs: [
      { kind: 'file', index: 0 }, { kind: 'ntrip', label: 'ntrip v2 caster.example/ESSAI' + n, index: 1, mountpoint: 'ESSAI' + n }
    ] }));
    const donnees = {
      '/api/status': { pipelines, hub: { state: 'ok' } }, '/api/vigie': { pipelines, max_receivers: 4 },
      '/api/vigie/rtcm': { known: true, outputs: pipelines.map(c => ({ chain: c.id, index: 1, mountpoint: c.outputs[1].mountpoint, types: [] })) },
      '/api/login': { configured: true, logged_in: true },
      '/api/system': { storage: { available: true, disks: [], placements: [], migration_available: true } }, // contrôleur installé
      '/api/settings': { pipelines, station: {}, copies: [{ name: 'station.toml.sauvegarde-1', size: 20 }] },
      '/api/settings/copy-diff': { lines: [{ k: '+', l: 'essai-copie' }] },
      '/api/backup': { report: { backups: [{ ok: true, file: 'archive.age' }] } },
      '/api/hub/exchanges': { exchanges: [{ at_utc: new Date().toISOString(), path: '/test', body: 'contenu masqué' }] }
    };
    p.on('pageerror', e => erreurs.push(e.message));
    await p.route('**/*', r => {
      const req = r.request(), url = new URL(req.url());
      if (url.origin === base && url.pathname === '/api/system/storage' && req.method() === 'POST' &&
          req.postDataJSON().request.command === 'status') {
        return r.fulfill({ json: { targets: [{ id: 'ssd' }], datasets: [{ id: 'rinex' }], available: true } });
      }
      if (url.origin !== base || req.method() !== 'GET') { erreurs.push(req.method() + ' ' + url.pathname); return r.abort(); }
      return url.pathname.startsWith('/vigie/') ? r.continue() : r.fulfill({ json: donnees[url.pathname] || {} });
    });
    const menu = p.getByRole('dialog', { name: 'Index', exact: true });
    const bouton = p.getByRole('button', { name: 'Index', exact: true });
    const ouvrir = async () => { await bouton.click(); await menu.waitFor(); };
    await p.goto(base + '/vigie/accueil.html');
    await p.locator('main h1').first().waitFor();
    assert.equal(await bouton.count(), 1, 'bouton Index accessible');
    await p.waitForFunction(() => { // après la transition des couleurs
      const b = [...document.querySelectorAll('.fonctions')].find(e => e.offsetParent);
      return b && getComputedStyle(b).backgroundColor === 'rgba(0, 0, 0, 0)' && getComputedStyle(b).borderTopWidth === '1px';
    });
    await ouvrir();
    const pages = await p.evaluate(() => VIGIE_PAGES);
    assert(!pages.includes('mise-en-route.html'), 'ancienne page retirée de la liste des fonctions');
    const liens = await menu.locator('a').evaluateAll(as => as.map(a => a.getAttribute('href')));
    const regroupees = { 'systeme-programme.html': 'systeme-maj.html#programme', 'diagnostics-machine.html': 'systeme.html#materiel' };
    for (const nom of pages) {
      const cible = regroupees[nom] || nom;
      assert(liens.includes(cible), cible + ' accessible depuis Index');
    }
    for (const nom of ['reglages-avance.html#ssr', 'flux-qualite.html#r3', 'flux-detail.html#r3',
      'systeme-entretien.html#r3', 'systeme-entretien.html#micro-r3', 'systeme-entretien.html#position-r3',
      'enregistrements-r2.html#enr-jours', 'reglages-r3.html#messages-1', 'connexion.html#oubli'])
      assert(liens.includes(nom), 'accès direct ' + nom);
    const premiere = menu.locator('section').first().locator('a');
    const debut = await premiere.first().boundingBox(), suite = await premiere.nth(1).boundingBox();
    assert(debut.height >= 44 && suite.height >= 44 && debut.y === suite.y && debut.x < suite.x,
      'deux destinations sur une ligne à 390 px, cibles tactiles conservées');
    for (const nom of ['systeme-maj.html#retour-version', 'enregistrements.html#depot', 'accueil.html#r3'])
      assert(liens.includes(nom), 'accès direct ' + nom);
    const champ = menu.getByRole('searchbox');
    const haut = (await champ.boundingBox()).y;
    await champ.fill('galileo');
    assert(Math.abs((await champ.boundingBox()).y - haut) < 2, 'champ de recherche stable sur téléphone');
    assert(await menu.locator('a[href="osnma.html"]').isVisible());
    assert(!await menu.locator('a[href="accueil.html"]').isVisible());
    await p.keyboard.press('Escape');
    assert(await bouton.evaluate(b => b === document.activeElement));
    await ouvrir();
    await menu.locator('a[href="diagnostics-acces.html"]').click();
    await p.waitForURL('**/diagnostics-acces.html');
    await ouvrir();
    await menu.locator('a[href="reglages-r3.html#messages-1"]').click();
    await p.locator('[data-messages]').waitFor();
    assert((await p.locator('[data-messages]').innerText()).includes('ESSAI3 · R3'));
    await ouvrir();
    await menu.locator('a[href="enregistrements-r2.html#enr-jours"]').click();
    await p.locator('#enr-jours').waitFor();
    const atteindre = async href => {
      await ouvrir();
      const lien = menu.locator('a[href="' + href + '"]');
      assert.equal(await lien.count(), 1, href);
      await lien.click();
    };
    for (const cible of Object.values(regroupees)) {
      await atteindre(cible);
      const section = p.locator('#' + cible.split('#')[1]);
      await section.waitFor();
      assert(await section.evaluate(x => {
        const r = x.getBoundingClientRect();
        return r.top >= -1 && r.top < innerHeight && document.activeElement === x;
      }), cible + ' visible et focalisée');
    }
    await atteindre('accueil.html#r3');
    await p.locator('a.rxc[data-rx="2"][aria-current="true"]:visible').waitFor();
    await atteindre('accueil.html#r2');
    await p.locator('a.rxc[data-rx="1"][aria-current="true"]:visible').waitFor();
    await atteindre('systeme.html');
    await p.waitForURL('**/systeme.html');
    const ciel = async n => {
      await p.locator('main:visible [data-rx="' + (n - 1) + '"][aria-current="true"]').waitFor();
      const texte = await p.locator('main:visible').innerText();
      assert(texte.includes('G0' + n) && !texte.includes('G01'), 'satellites du récepteur ' + n);
    };
    await atteindre('etat-ciel.html#r3');
    await ciel(3);
    await atteindre('etat-ciel.html#r2');
    await ciel(2);
    await p.goBack();
    await ciel(3);
    await ouvrir();
    const recherche = menu.getByRole('searchbox');
    for (const [mot, href] of [['ciel r3', 'etat-ciel.html#r3'], ['R2 satellites', 'etat-ciel.html#r2'],
      ['1005 ESSAI3', 'reglages-r3.html#messages-1'], ['MSM r1', 'reglages.html#messages-1'],
      ['r2 micrologiciel', 'systeme-entretien.html#micro-r2']]) {
      await recherche.fill(mot);
      assert.deepEqual(await menu.locator('a:visible').evaluateAll(as => as.map(a => a.getAttribute('href'))), [href], mot);
    }
    await recherche.fill('aucune-correspondance');
    assert(await menu.getByRole('status').isVisible());
    await recherche.fill('NTRIP');
    assert(await menu.locator('a[href="reglages-r3.html#sortie-1"]').isVisible());
    await recherche.press('Enter');
    assert(await menu.isVisible(), 'plusieurs résultats, aucun choix automatique');
    await recherche.fill('r4 ciel');
    await recherche.press('Enter');
    await ciel(4);
    await atteindre('systeme-sauvegardes.html#creer');
    await p.locator('#sauvePourquoi').waitFor();
    await p.keyboard.press('Escape');
    await atteindre('systeme-sauvegardes.html#comparer');
    await p.locator('[data-diff]').filter({ hasText: 'essai-copie' }).waitFor();
    assert.equal(await p.locator('[data-diff]').evaluate(el => !!el.parentNode.querySelector('[data-ok]')), false);
    await p.keyboard.press('Escape');
    await atteindre('systeme-sauvegardes.html#chiffree');
    await p.getByText(/archive\.age/).first().waitFor();
    await p.keyboard.press('Escape');
    await atteindre('systeme-disques.html#ssd');
    assert.equal(await p.locator('#ssdCible').inputValue(), 'ssd');
    await atteindre('etat-liaisons.html#echanges');
    await p.locator('[data-echanges] pre').filter({ hasText: 'contenu masqué' }).waitFor();
    donnees['/api/login'].logged_in = false;
    await ouvrir();
    await menu.locator('a[href="connexion.html#oubli"]').click();
    await p.locator('#sm-oubli-z').waitFor();
    // Une chaîne dérivée est consultable mais n'occupe aucun rang dans les réglages matériels.
    donnees['/api/login'].logged_in = true;
    donnees['/api/status'].logged_in = true;
    pipelines[0].label = 'Récepteur 1';
    const mixte = [pipelines[0], { ...pipelines[1], derived: true }, pipelines[2]];
    donnees['/api/status'].pipelines = mixte.map(c => ({ ...c }));
    donnees['/api/vigie'].pipelines = mixte.map(({ id, label, derived }) => ({ id, label, derived }));
    donnees['/api/settings'].pipelines = mixte.map(c => ({ ...c, derived: !!c.derived }));
    donnees['/api/maintenance'] = { open: false };
    await p.goto(base + '/vigie/etat-liaisons.html');
    const rtcm = p.locator('main:visible .lien-rtcm');
    // Hors raccourci, les sorties détaillées s’ouvrent depuis leur propre résumé.
    await p.locator('main:visible [data-rtcm]').first().waitFor();
    const resumes = p.locator('main:visible [data-rtcm] details.pli > summary');
    for (const resume of await resumes.all()) {
      if (!await resume.evaluate(x => x.parentElement.open)) await resume.click();
    }
    await rtcm.first().waitFor();
    assert.equal(await rtcm.filter({ hasText: 'ESSAI2' }).count(), 0, 'aucune édition de la dérivée');
    assert.equal(await rtcm.filter({ hasText: 'ESSAI3 · R2' }).getAttribute('href'), 'reglages-r2.html#messages-1');
    await ouvrir();
    assert.equal(await menu.getByRole('heading', { name: 'Récepteur 1', exact: true }).count(), 1);
    assert.equal(await menu.locator('a[href^="reglages-r3."]').count(), 0);
    assert.equal(await menu.locator('a[href="systeme-entretien.html#r3"]').count(), 0);
    await recherche.fill('r2 ciel');
    await menu.locator('a[href="etat-ciel.html#r3"]').click();
    await ciel(3);
    await atteindre('etat-ciel.html#r2');
    await ciel(2);
    // Le numéro de chaîne reste dans le lien, celui du matériel dans le titre.
    const detail = p.locator('main:visible [data-detail-rx]:focus');
    const verifierDetail = async texte => {
      await detail.waitFor();
      assert((await detail.innerText()).includes(texte), texte);
      assert(await detail.evaluate(e => {
        const r = e.getBoundingClientRect();
        return r.top >= 0 && r.bottom <= innerHeight;
      }), 'détail entièrement visible sur téléphone');
    };
    await atteindre('accueil.html#r3');
    await verifierDetail('Récepteur 2 · Station 3');
    assert.equal(await p.locator('main:visible a.rxc[data-rx="2"] span').first().innerText(), '2');
    await atteindre('accueil.html#r2');
    await verifierDetail('Flux dérivé · Station 2');
    await atteindre('accueil.html#r2');
    await verifierDetail('Flux dérivé · Station 2');
    await p.goBack();
    await verifierDetail('Récepteur 2 · Station 3');
    await atteindre('reglages-r2.html#messages-1');
    await p.locator('[data-messages]').waitFor();
    assert((await p.locator('[data-messages]').innerText()).includes('ESSAI3 · R2'));
    assert.equal(await p.locator('nav:visible a[href="reglages-r3.html"]').count(), 0);
    await atteindre('systeme-entretien.html#micro-r2');
    await p.locator('#apercu-micro').waitFor();
    assert.equal(await p.locator('#mpipe').inputValue(), 'rx3');
    await atteindre('enregistrements-r3.html');
    await p.getByRole('link', { name: /Activer dans Réglages .* 2/ }).waitFor();
    assert.equal(await p.locator('main:visible h1').innerText(), 'Enregistrements du récepteur 2');
    const activer = p.getByRole('link', { name: /Activer dans Réglages .* 2/ });
    assert.equal(await activer.getAttribute('href'), 'reglages-r2.html#enregistrement');
    await activer.click();
    await p.locator('#enregistrement:focus').waitFor();
    await atteindre('reglages.html#enregistrement');
    await p.locator('#enregistrement:focus').waitFor();
    assert.equal(await p.locator('main:visible [data-k="rx1:format"]').count(), 1);
    await atteindre('enregistrements-r2.html');
    await p.waitForURL('**/enregistrements-r2.html');
    await p.locator('main:visible h1').waitFor();
    assert.equal(await p.getByRole('link', { name: /Activer dans Réglages/ }).count(), 0);
    assert.match(await p.locator('main:visible h1').innerText(), /flux dérivé/);
    await ouvrir();
    assert.equal(await menu.locator('a[href="connexion.html#oubli"]').count(), 0);
    await recherche.fill('mot de passe station');
    await menu.locator('a[href="systeme.html#mots-de-passe"]').click();
    const changer = p.locator('main:visible #mdp-page');
    await changer.waitFor();
    assert(await changer.evaluate(el => document.activeElement === el));
    assert.deepEqual(erreurs, []);
    console.log('Fonctions : ' + pages.length + ' destinations, recherche, clavier, sorties et aide en deux gestes');
  } finally { await navigateur.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

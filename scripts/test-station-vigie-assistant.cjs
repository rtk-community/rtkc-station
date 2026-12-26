// SPDX-License-Identifier: AGPL-3.0-or-later
// node scripts/test-station-vigie-assistant.cjs --station http://127.0.0.1:PORT
// Seuls les fichiers statiques de Vigie sont demandés à la Station locale.
// Toutes les réponses de l'assistant sont simulées, aucune commande ni sauvegarde.
'use strict';
const assert = require('node:assert/strict');
const path = require('node:path');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }

(async () => {
  const i = process.argv.indexOf('--station');
  assert(i > 1 && /^http:\/\/127\.0\.0\.1:\d+\/?$/.test(process.argv[i + 1]), 'Station locale requise');
  const base = new URL(process.argv[i + 1]).origin;
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  const erreurs = [];
  try {
    const ctx = await nav.newContext({ viewport: { width: 390, height: 844 }, locale: 'fr-FR', serviceWorkers: 'block' });
    const mdp = 'essai-protege', valeur = 'simulation-' + process.pid;
    let ouverte = false; // session de la Station simulée
    await ctx.route('**/*', r => {
      const req = r.request(), url = new URL(req.url());
      if (url.origin === base) {
        if (req.method() === 'GET' && url.pathname.startsWith('/vigie/')) {
          // Une station déjà configurée redirige l'URL de l'assistant vers l'accueil.
          if (url.pathname === '/vigie/mise-en-route.html') {
            return r.fulfill({ path: path.join(__dirname, '../c_port/station-reseau/vigie/mise-en-route.html') });
          }
          if (['script', 'stylesheet', 'font', 'image'].includes(req.resourceType())) return r.continue();
        }
        const demande = req.method() + ' ' + url.pathname;
        if (demande === 'GET /api/login') {
          return r.fulfill({ json: { configured: true, logged_in: ouverte, basic_user: false, forgot_email: false, setup_allowed: false, origine: false, local_password: true } });
        }
        if (demande === 'POST /api/login') {
          ouverte = req.postDataJSON().password === mdp;
          return ouverte ? r.fulfill({ json: { ok: true } })
            : r.fulfill({ status: 403, json: { code: 'login_refused', error: 'mot de passe refusé' } });
        }
        if (ouverte) {
          if (demande === 'GET /api/setup/ports') return r.fulfill({ json: { ports: [{ label: 'Série simulée', path: 'port-fictif' }] } });
          if (demande === 'POST /api/setup/detect') {
            return r.fulfill({ json: { found: true, protocol: 'rtcm', position: true, has_observations: true } });
          }
          if (demande === 'POST /api/position/parse') {
            return r.fulfill({ json: { service_name: 'Essai', llh: [45, 2, 20], frame: 'ITRF2020' } });
          }
        }
      }
      erreurs.push(req.method() + ' ' + url.pathname);
      return r.abort();
    });
    const page = await ctx.newPage();
    page.on('pageerror', e => erreurs.push(e.message));
    const main = page.locator('[data-lang="fr"] main');
    const $ = sel => main.locator(sel);
    const fenetre = sel => page.locator('[data-lang="fr"]').locator(sel); // fenêtre de connexion, hors du contenu
    const etape = n => $('#pe [data-etape="' + n + '"]');
    const aller = async n => {
      await etape(n).click();
      assert.equal(await etape(n).getAttribute('aria-current'), 'step');
      assert(await $('#p' + n).isVisible(), 'accès direct à la rubrique ' + n);
    };
    await page.goto(base + '/vigie/mise-en-route.html#fin');
    await fenetre('#sm-dlg').waitFor();
    assert.equal(await $('#pe').count() + await $('#neuf').count(), 0, 'rien avant la connexion');
    assert.match(await fenetre('#sm-dlg').innerText(), /Se connecter/);
    assert.doesNotMatch(await fenetre('#sm-dlg').innerText(), /Station neuve|admin/);
    assert.equal(await fenetre('#sm-plus-tard').count() + await fenetre('#sm-oubli').count(), 0, 'ni « Annuler » ni aide');
    await page.keyboard.press('Escape');
    assert(await fenetre('#sm-dlg').isVisible(), 'Échap ne ferme pas la connexion de l\'assistant');
    await fenetre('#sm-mdp1').fill('refus');
    await fenetre('#sm-go').click();
    await fenetre('#sm-msg:not(:empty)').waitFor();
    assert.equal(await $('#pe').count() + await $('#neuf').count(), 0, 'rien après un refus');
    await fenetre('#sm-mdp1').fill(mdp);
    await fenetre('#sm-go').click();
    await $('#neuf').waitFor();
    assert.equal(await $('#neuf').count(), 1);
    const n0 = await $('#neuf').boundingBox();
    assert(n0 && n0.x >= 0 && n0.x + n0.width <= 390 && n0.height >= 44, '« Commencer à neuf » à 390 px');
    await $('#neuf').click();
    await $('#p1').waitFor();
    assert.equal(await $('#pe button').count(), 4, 'quatre rubriques après identification');
    assert.match(await etape(4).innerText(), /Récapitulatif/);
    await page.evaluate(() => document.fonts.ready);
    for (let n = 1; n <= 4; n++) {
      const b = await etape(n).boundingBox();
      assert(b && b.x >= 0 && b.x + b.width <= 390 && b.y >= 0 && b.y + b.height <= 844 && b.height >= 44);
      assert(await etape(n).evaluate(el => el.scrollWidth <= el.clientWidth + 1), 'intitulé visible ' + n);
    }
    console.log('ok    accès réservé aux personnes identifiées, quatre rubriques à 390 px');
    await $('[data-port]').click();
    await $('#baud').selectOption('115200');
    await aller(4);
    assert(await $('#save').isDisabled());
    assert.doesNotMatch(await $('#p4').innerText(), /undefined|NaN|Tout est prêt/);
    assert.match(await $('#p4').innerText(), /À compléter/);
    await aller(3);
    await $('#host').fill('caster.invalid');
    await $('#mount').fill('ESSAI');
    await $('#pw').fill(valeur);
    await $('#sid').fill('4096');
    await aller(2);
    assert(await $('#pos-survey').isDisabled(), 'aucune mesure avant détection');
    await $('#next2').click();
    assert.match(await $('#m2').innerText(), /Choisissez une option/, 'report de la position jamais implicite');
    await $('#pos-manual').click();
    await $('#pf-text').fill('rapport simulé');
    await $('#pf-read').click();
    await $('#pf-frame').fill('ITRF2014');
    await $('#pf-origin').fill('rapport modifié');
    await aller(1);
    assert(await $('#next1').isDisabled());
    assert.equal(await $('#baud').inputValue(), '115200');
    assert.equal(await $('[data-port]').getAttribute('aria-checked'), 'true');
    assert(await $('#rescan').isVisible());
    await $('#src-tcp').click();
    await $('#tcpaddr').fill('simulateur.invalid:2101');
    await $('#detect').click();
    await $('#next1:enabled').waitFor();
    await $('#next1').click();
    assert.equal(await $('#pos-manual').getAttribute('aria-checked'), 'true');
    assert.equal(await $('#pf-text').inputValue(), 'rapport simulé');
    assert.equal(await $('#pf-frame').inputValue(), 'ITRF2014');
    assert.equal(await $('#pf-origin').inputValue(), 'rapport modifié');
    await $('#pf-use').click();
    assert.equal(await $('#repere').inputValue(), 'ITRF2014');
    assert.equal(await $('#origine').inputValue(), 'rapport modifié');
    await $('#next2').click();
    assert.equal(await $('#pw').inputValue(), valeur);
    await $('#next3').click();
    assert.match(await $('#m3').innerText(), /4095/);
    await aller(4);
    assert(await $('#save').isDisabled(), 'identifiant invalide même en accès direct');
    await $('#back4').click();
    await $('#sid').fill('12');
    await $('#next3').click();
    assert(await $('#save').isEnabled(), 'parcours guidé complet');
    assert(!(await $('#p4').innerText()).includes(valeur), 'mot de passe absent du récapitulatif');
    assert(await page.evaluate(() => document.documentElement.scrollWidth <= 390), 'récapitulatif à 390 px');
    assert(!(await page.evaluate(() => JSON.stringify([localStorage, sessionStorage]))).includes(valeur), 'aucune conservation du mot de passe dans le navigateur');
    console.log('ok    saisies conservées, parcours guidé et accès direct soumis aux mêmes prérequis');
    await page.setViewportSize({ width: 1280, height: 900 });
    await aller(2);
    await $('#lat').fill('99');
    await aller(4);
    assert(await $('#save').isDisabled(), 'ancienne position invalidée');
    await aller(2);
    await $('#lat').fill('47,25');
    await aller(4);
    assert.match(await $('#p4').innerText(), /47\.2500000/);
    assert(await $('#save').isEnabled());
    await aller(3);
    await $('#port').fill('65536');
    await aller(4);
    assert(await $('#save').isDisabled(), 'port hors limites');
    await aller(3);
    await $('#port').fill('2101');
    await $('#releaseKey').fill('invalide');
    await $('#next3').click();
    assert.match(await $('#m3').innerText(), /Clé publique/);
    await aller(4);
    assert(await $('#save').isDisabled(), 'clé facultative invalide');
    await aller(3);
    await $('#releaseKey').fill('');
    await $('#pw').fill('');
    await aller(4);
    assert(await $('#save').isDisabled(), 'mot de passe nécessaire même en accès direct');
    await aller(3);
    await $('#pw').fill(valeur);
    await aller(2);
    await $('#pos-survey').click();
    await aller(4);
    assert(await $('#save').isDisabled(), 'pas de position mesurée sans échantillons');
    await aller(2);
    await $('#pos-later').click();
    await aller(4);
    assert(await $('#save').isEnabled(), 'position explicitement reportée');
    await aller(1);
    await $('#tcpaddr').fill('autre.invalid:2101');
    assert(await $('#next1').isDisabled());
    await aller(4);
    assert(await $('#save').isDisabled(), 'nouvelle détection requise si le récepteur change');
    assert.doesNotMatch(await $('#p4').innerText(), /simulateur\.invalid/);
    // Depuis la connexion, sans raccourci. Compter les gestes de navigation
    // et de choix, hors saisie des valeurs, jusqu'à la validation non déclenchée.
    ouverte = false;
    await page.reload();
    let gestes = 0;
    const clic = async sel => { await $(sel).click(); gestes++; };
    await fenetre('#sm-mdp1').fill(mdp);
    await fenetre('#sm-go').click(); gestes++;
    await clic('#neuf');
    await clic('#src-tcp');
    await $('#tcpaddr').fill('simulateur.invalid:2101');
    await clic('#detect');
    await clic('#next1');
    await clic('#pos-later');
    await clic('#next2');
    await $('#host').fill('caster.invalid');
    await $('#mount').fill('ESSAI');
    await $('#pw').fill(valeur);
    await clic('#next3');
    assert(await $('#save').isEnabled());
    assert.equal(gestes, 8);
    console.log('ok    huit gestes depuis la connexion, un après identification pour accéder au récapitulatif');
    assert.deepEqual(erreurs, [], 'aucune requête inattendue ni erreur de script');
    console.log('ok    récapitulatif actualisé et aucun démarrage');
  } finally { await nav.close(); }
})().catch(e => { console.error(e); process.exitCode = 1; });

// SPDX-License-Identifier: AGPL-3.0-or-later
// Coquille commune des pages Vigie de la Station C (c_port/station-reseau/vigie/coquille.js), dans
// Chromium, contre la vraie Station C lancée par c_port/station-reseau/tools/essai_vigie_station.py sur
// 127.0.0.1 (récepteurs simulés ; toute autre adresse est refusée). Politique de sécurité en mode
// bloquant (en-têtes de la Station) : aucune violation ni erreur de script permise.
//   - pastilles d'alerte : cloche (toutes les pages) et onglet « Diagnostics » (toutes les pages
//     sauf l'Accueil, comme les maquettes), nombre et couleur tirés de /api/agents : d'abord la
//     vraie réponse de la Station, puis des réponses retouchées dans le navigateur (deux alertes,
//     une panne, aucune, liste illisible : pas de pastille et un titre qui dit pourquoi) ;
//   - « Se connecter » (panneau du compte) mène à la page Vigie de connexion, avec la page où revenir ;
//   - aucun lien de la page ne mène à l'ancienne interface hors des pages en attente (contrôle
//     statique : tools/vigie_liens_anciens.py) ;
//   français et anglais, ordinateur (1440 px) et téléphone (360 px, sans défilement horizontal).
// Avec --protegee oui (Station à lecture protégée, réglage [api] user) : une page ouverte sans session
// mène à /vigie/connexion.html?retour=<page>, le mot de passe choisi ramène à la page demandée.
// Usage : node scripts/test-station-vigie-coquille.cjs --station http://127.0.0.1:PORT [--protegee oui]
'use strict';
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const assert = require('assert');
const crypto = require('crypto');

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1') {
    console.error('usage : node scripts/test-station-vigie-coquille.cjs --station http://127.0.0.1:PORT [--protegee oui]');
    process.exit(2);
  }
  return a;
}
let n = 0;
function eq(obtenu, attendu, quoi) { n++; assert.strictEqual(obtenu, attendu, quoi + ' : « ' + obtenu + ' »'); console.log('ok    ' + quoi); }
function ok(cond, quoi) { n++; assert(cond, quoi); console.log('ok    ' + quoi); }

const TXT = {
  fr: { alertes: (k) => 'Alertes : ' + k + ' en cours', inconnues: 'Alertes : inconnues', pourquoi: /^Alertes inconnues : la Station n'a pas donné/, entrer: 'Se connecter',
        panneau: 'Alertes', enCours: (k) => k + ' en cours', inconnu: 'inconnu', inconnuTitre: 'Alertes inconnues', inconnuPourquoi: /^La Station n'a pas donné la liste de ses alertes/ },
  en: { alertes: (k) => 'Alerts: ' + k + ' active', inconnues: 'Alerts: unknown', pourquoi: /^Alerts unknown: the Station did not give/, entrer: 'Sign in',
        panneau: 'Alerts', enCours: (k) => k + ' active', inconnu: 'unknown', inconnuTitre: 'Alerts unknown', inconnuPourquoi: /^The Station did not give its list of alerts/ }
};
const ALERTE = (level, title) => ({ level, title, class: 'diag.internet', cause: 'essai de la coquille', actions: [], chains: [], since_utc: new Date().toISOString() });

(async () => {
  const a = args();
  const base = a.station;
  const lire = async (c) => (await fetch(base + c)).json();
  const navig = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  const fautes = [];
  async function page(lg, largeur) {
    const ctx = await navig.newContext({ viewport: { width: largeur, height: 900 }, locale: lg === 'en' ? 'en-GB' : 'fr-FR', timezoneId: 'Europe/Paris' });
    await ctx.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
    await ctx.addInitScript((l) => { try { localStorage.setItem('rtkc.lang', l); } catch (e) { /* stockage refusé */ } }, lg);
    const pr = await ctx.newPage();
    pr.on('console', (m) => {
      // Réponse d'erreur servie exprès (liste des alertes illisible) : son échec de chargement est attendu.
      if (/^Failed to load resource: the server responded with a status of 500/.test(m.text()) && pr.attendu500) return;
      if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(lg + ' ' + largeur + ' : ' + m.text());
    });
    pr.on('pageerror', (e) => fautes.push('erreur de script : ' + e.message));
    return { ctx, pr, bloc: pr.locator('[data-lang="' + lg + '"]') };
  }
  // Lit la cloche et l'onglet « Diagnostics » de la page affichée.
  async function pastilles(bloc) {
    const cloche = bloc.locator('header .bar > div:last-child > button').nth(1);
    const pc = cloche.locator('span[style*="position:absolute"]');
    const onglet = bloc.locator('.tabs a[href="diagnostics.html"]');
    const po = onglet.locator('span[style*="min-width:20px"]');
    return {
      aria: await cloche.getAttribute('aria-label'), titre: await cloche.getAttribute('title'), titreOnglet: await onglet.getAttribute('title'),
      cloche: (await pc.count()) ? [(await pc.textContent()).trim(), /background:var\(--(\w+)\)/.exec(await pc.getAttribute('style'))[1]] : null,
      onglet: (await po.count()) ? [(await po.textContent()).trim(), /background:var\(--(\w+)\)/.exec(await po.getAttribute('style'))[1]] : null
    };
  }
  async function ouvrir(pr, bloc, nom) {
    await pr.goto(base + '/vigie/' + nom);
    await bloc.locator('header .nm').waitFor();
    await bloc.locator('main').waitFor();
    await pr.waitForTimeout(200);
  }
  try {
    if (a.protegee !== 'oui') { const vg = await lire('/api/vigie'); ok(!('mode' in vg) && vg.max_receivers === 4, 'une seule Station, tout pro d\'origine : /api/vigie sans « mode », 4 récepteurs au plus'); }
    if (a.protegee === 'oui') {
      await protegee();
    } else {
      for (const largeur of [390, 1440]) await affichage(largeur);
      for (const lg of ['fr', 'en']) {
        for (const largeur of [1440, 360]) await pastillesEtCompte(lg, largeur);
      }
    }
    eq(fautes.length, 0, 'aucune erreur de script ni violation de la politique de sécurité' + (fautes.length ? ' : ' + fautes.join(' | ') : ''));
    console.log(`${n} vérifications, coquille${a.protegee === 'oui' ? ', lecture protégée' : ''} : tout est bon`);
  } finally {
    await navig.close();
  }

  // Panneau « Alertes » de l'Accueil : mention de l'en-tête, texte, raison (2e ligne du bloc).
  async function panneauAlertes(bloc, titre) {
    return bloc.locator('main section.p').filter({ has: bloc.page().locator('h2', { hasText: new RegExp('^' + titre + '$') }) }).first().evaluate((s) => {
      const h = s.querySelector('h2'), m = h && h.nextElementSibling;
      const b = s.querySelector('h2').parentElement.nextElementSibling;
      const carte = b && b.firstElementChild, mots = carte && carte.children[1];
      const raison = mots && mots.children[1] ? mots.children[1].textContent.trim() : '';
      return { meta: m ? m.textContent.trim() : null, texte: b ? b.textContent : '', raison };
    });
  }

  async function affichage(largeur) {
    const { ctx, pr, bloc } = await page('fr', largeur);
    await ouvrir(pr, bloc, 'accueil.html');
    const bouton = bloc.getByRole('button', { name: 'Affichage', exact: true });
    eq(await bouton.count(), 1, largeur + ' px : bouton Affichage nommé');
    await bouton.press('Enter');
    const menu = bloc.getByRole('dialog', { name: 'Affichage' });
    await menu.waitFor();
    const animations = menu.locator('[data-act=still]');
    await animations.click();
    for (const theme of ['dark', 'light']) {
      await menu.locator('[data-act=' + theme + ']').click();
      for (const cb of [false, true]) {
        if (cb) await menu.locator('[data-act=cb]').click();
        const couleur = await animations.locator('.k').evaluate(e => getComputedStyle(e).backgroundColor);
        const rgb = theme === 'light' ? (cb ? '0, 114, 178' : '21, 128, 61') : (cb ? '86, 180, 233' : '74, 222, 128');
        eq(couleur, 'rgb(' + rgb + ')', largeur + ' px : interrupteur actif ' + theme + (cb ? ' bleu' : ' vert'));
        eq(await animations.getAttribute('aria-pressed'), 'true', 'changer de palette conserve le réglage');
      }
      await menu.locator('[data-act=cb]').click();
      const repos = await menu.locator('[data-act=cb] .k').evaluate(e => getComputedStyle(e).backgroundColor);
      ok(repos !== await animations.locator('.k').evaluate(e => getComputedStyle(e).backgroundColor), 'arrêt distinct de marche');
    }
    await pr.keyboard.press('Escape');
    await menu.waitFor({ state: 'hidden' });
    await ctx.close();
  }

  async function pastillesEtCompte(lg, largeur) {
    const t = TXT[lg], quoi = lg + ', ' + largeur + ' px : ';
    const { ctx, pr, bloc } = await page(lg, largeur);
    const cas = [
      ['vraie réponse de /api/agents', null],
      ['deux alertes', { agents: [], diagnoses: [ALERTE('warning', 'Essai 1'), ALERTE('warning', 'Essai 2')] }],
      ['une panne et une alerte', { agents: [], diagnoses: [ALERTE('critical', 'Essai panne'), ALERTE('warning', 'Essai 2')] }],
      ['aucune alerte', { agents: [], diagnoses: [] }],
      // Finitions : un diagnostic « info » est un constat, pas une alerte (ni compte, ni pastille).
      ['une alerte et un constat « info »', { agents: [], diagnoses: [ALERTE('warning', 'Essai 1'), ALERTE('info', 'Essai constat')] }],
      ['seulement un constat « info »', { agents: [], diagnoses: [ALERTE('info', 'Essai constat')] }],
      ['liste illisible (500)', 500]
    ];
    for (const [nom, rep] of cas) {
      if (rep !== null) {
        await pr.route('**/api/agents', (r) => (rep === 500 ? r.fulfill({ status: 500, json: { error: 'essai', code: 'essai' } }) : r.fulfill({ json: rep })));
      }
      pr.attendu500 = rep === 500;
      for (const p of ['accueil.html', 'systeme-entretien.html']) {
        // Liste lue par la page, au même moment (vraie réponse : relue juste après l'affichage).
        await ouvrir(pr, bloc, p);
        const ps = await pastilles(bloc);
        const ag = rep === null ? await lire('/api/agents') : rep;
        if (ag === 500) {
          eq(ps.cloche, null, quoi + p + ', ' + nom + ' : pas de pastille sur la cloche (pas de faux zéro)');
          eq(ps.onglet, null, quoi + p + ', ' + nom + ' : pas de pastille sur l\'onglet Diagnostics');
          eq(ps.aria, t.inconnues, quoi + p + ', ' + nom + ' : nom de la cloche');
          ok(t.pourquoi.test(ps.titre || '') && t.pourquoi.test(ps.titreOnglet || ''), quoi + p + ', ' + nom + ' : titre qui dit pourquoi (« ' + ps.titre + ' »)');
          if (p === 'accueil.html') {
            // Panneau « Alertes » de l'Accueil : jamais « 0 en cours » ni « Aucune alerte en cours ».
            const pa = await panneauAlertes(bloc, t.panneau);
            eq(pa.meta, t.inconnu, quoi + p + ', ' + nom + ' : panneau Alertes, « ' + t.inconnu + ' » au lieu d\'un compte');
            ok(pa.texte.includes(t.inconnuTitre) && t.inconnuPourquoi.test(pa.raison), quoi + p + ', ' + nom + ' : panneau Alertes, la raison (« ' + pa.raison + ' »)');
          }
          continue;
        }
        const al = ag.diagnoses.filter((x) => x.level !== 'info');
        const k = al.length, fond = al.some((x) => x.level === 'critical' || x.level === 'error') ? 'err' : 'warn';
        if (p === 'accueil.html') {
          const pa = await panneauAlertes(bloc, t.panneau);
          eq(pa.meta, t.enCours(k), quoi + p + ', ' + nom + ' : panneau Alertes, compte (constats « info » non comptés)');
        }
        const attendu = k ? [new Intl.NumberFormat(lg === 'en' ? 'en-GB' : 'fr-FR').format(k), fond] : null;
        eq(ps.aria, t.alertes(k), quoi + p + ', ' + nom + ' : nom de la cloche');
        eq(JSON.stringify(ps.cloche), JSON.stringify(attendu), quoi + p + ', ' + nom + ' : pastille de la cloche (nombre, couleur)');
        eq(JSON.stringify(ps.onglet), JSON.stringify(p === 'accueil.html' ? null : attendu),
          quoi + p + ', ' + nom + ' : pastille de l\'onglet Diagnostics' + (p === 'accueil.html' ? ' (absente de l\'Accueil, comme les maquettes)' : ''));
        eq(ps.titre, null, quoi + p + ', ' + nom + ' : pas de titre d\'erreur sur la cloche');
        if (largeur === 360) ok(await pr.evaluate(() => document.documentElement.scrollWidth <= 360), quoi + p + ', ' + nom + ' : pas de défilement horizontal');
      }
      if (rep !== null) await pr.unroute('**/api/agents');
      pr.attendu500 = false;
    }
    // Compte : pas connecté, « Se connecter » mène à la page Vigie de connexion, avec le retour
    await pr.route('**/api/status', async (route) => {
      const rep = await route.fetch();
      await route.fulfill({ json: { ...await rep.json(), logged_in: false, local_access: false, has_session: false } });
    });
    await pr.route('**/api/login', (route) => route.fulfill({ json: { configured: true, logged_in: false, local_access: false } }));
    await ouvrir(pr, bloc, 'accueil.html');
    await bloc.locator('header .bar > div:last-child > button').nth(2).click();
    const lien = bloc.locator('#compte-panneau a');
    eq((await lien.textContent()).trim(), t.entrer, quoi + 'compte : « ' + t.entrer + ' »');
    eq(await lien.getAttribute('href'), '/vigie/connexion.html?retour=accueil.html', quoi + 'compte : lien vers la page Vigie de connexion, avec la page où revenir');
    await lien.click();
    await pr.waitForURL('**/vigie/connexion.html?retour=accueil.html');
    ok(true, quoi + 'compte : « ' + t.entrer + ' » ouvre /vigie/connexion.html?retour=accueil.html');
    // Aucun lien de la page vers l'ancienne interface, hors des onglets des pages en attente (ANCIENNES).
    await ouvrir(pr, bloc, 'systeme-entretien.html');
    const hrefs = await bloc.locator('a[href]').evaluateAll((l) => l.map((x) => x.getAttribute('href')));
    ok(hrefs.every((h) => !/^\/(?:$|[#?]|ui\/|index\.html)/.test(h)), quoi + 'aucun lien de la page vers l\'ancienne interface (' + hrefs.length + ' liens)');
    await ctx.close();
  }

  async function protegee() {
    const mdp = crypto.randomBytes(12).toString('hex');
    const rep = await fetch(base + '/api/login/setup', { method: 'POST', headers: { 'content-type': 'application/json', origin: base }, body: JSON.stringify({ password: mdp }) });
    eq(rep.status, 200, 'mot de passe de lecture choisi en local');
    const l0 = await lire('/api/login');
    eq(l0.read_protected, true, 'Station à lecture protégée ([api] user)');
    const s = await fetch(base + '/api/status');
    eq(s.status, 401, 'GET /api/status sans session : 401');
    for (const lg of ['fr', 'en']) {
      const { ctx, pr, bloc } = await page(lg, lg === 'fr' ? 1440 : 360);
      pr.attendu401 = true;
      pr.removeAllListeners('console');
      pr.on('console', (m) => {
        if (/^Failed to load resource: the server responded with a status of 401/.test(m.text())) return; // refus attendus avant la connexion
        if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(lg + ' : ' + m.text());
      });
      await pr.goto(base + '/vigie/systeme-entretien.html');
      await pr.waitForURL('**/vigie/connexion.html?retour=systeme-entretien.html');
      ok(true, lg + ' : page ouverte sans session → /vigie/connexion.html?retour=systeme-entretien.html (et non l\'ancienne interface)');
      await pr.locator('#sm-dlg').waitFor();
      eq(await pr.locator('#sm-mdp2').count(), 0, lg + ' : un seul champ pour la connexion');
      await pr.locator('#sm-mdp1').fill(mdp);
      await pr.locator('#sm-go').click();
      await pr.waitForURL('**/vigie/systeme-entretien.html');
      await bloc.locator('header .nm').waitFor();
      ok(true, lg + ' : mot de passe donné, retour à la page demandée');
      const st = await pr.evaluate(async () => (await fetch('/api/status', { credentials: 'same-origin' })).status);
      eq(st, 200, lg + ' : session ouverte, /api/status lisible');
      if (lg === 'en') ok(await pr.evaluate(() => document.documentElement.scrollWidth <= 360), lg + ', 360 px : page de retour sans défilement horizontal');
      // Se déconnecter (panneau du compte), puis la page redemande le mot de passe par la page Vigie.
      await bloc.locator('header .bar > div:last-child > button').nth(2).click();
      await bloc.locator('#compte-panneau [data-sortir]').click();
      // Plusieurs lectures refusées peuvent relancer la même navigation : on attend l'adresse finale.
      for (let i = 0; i < 100 && !pr.url().endsWith('/vigie/connexion.html?retour=systeme-entretien.html'); i++) await pr.waitForTimeout(200);
      eq(new URL(pr.url()).pathname + new URL(pr.url()).search, '/vigie/connexion.html?retour=systeme-entretien.html', lg + ' : adresse après la déconnexion');
      await pr.locator('#sm-dlg').waitFor();
      ok(true, lg + ' : déconnecté, la page redemande le mot de passe par /vigie/connexion.html');
      await ctx.close();
    }
  }
})().catch((e) => { console.error('ÉCHEC ' + e.message); process.exit(1); });

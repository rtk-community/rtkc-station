// SPDX-License-Identifier: AGPL-3.0-or-later
// Pages « Système » de l'interface Vigie de la Station C (/vigie/systeme*.html), dans Chromium, contre
// la vraie Station C lancée par c_port/station-reseau/tools/essai_vigie_systeme.py sur 127.0.0.1
// (Station d'essai, supervisée : relancée quand elle s'arrête) ; toute autre adresse est refusée.
// Politique de sécurité en mode bloquant (en-têtes de la Station) : aucune violation ni erreur de
// script permise. Chaque bloc est comparé aux réponses de l'API de la même Station ; les actions
// (sauvegarde, remise d'une copie, durée de conservation, « Faire de la place », redémarrage du
// programme, déconnexion d'un appareil, relais vers le récepteur) passent par la vraie Station
// d'essai. Seuls les états d'échec impossibles à provoquer sans abîmer la machine (disque plein,
// purge refusée, inventaire des disques absent) sont obtenus en remplaçant une réponse, et le
// disent. Anglais ; téléphone (360 px, pas de défilement de côté).
// Usage : node scripts/test-station-vigie-systeme.cjs --station http://127.0.0.1:PORT
//         --page systeme|systeme-programme|… --mot-de-passe MOT
'use strict';
// Playwright complet, ou « playwright-core » seul avec le Chrome de la machine (CSP_CHROME : CI).
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const assert = require('assert');

const PAGES = ['systeme', 'systeme-programme', 'systeme-recepteurs', 'systeme-maj', 'systeme-sauvegardes', 'systeme-disques', 'systeme-arret', 'systeme-etats-vides'];
const TITRES = {
  systeme: ['Machine', 'Machine'], 'systeme-programme': ['Programme', 'Software'], 'systeme-recepteurs': ['Récepteurs branchés', 'Connected receivers'],
  'systeme-maj': ['Mises à jour', 'Updates'], 'systeme-sauvegardes': ['Sauvegardes', 'Backups'], 'systeme-disques': ['Disques et données', 'Disks and data'],
  'systeme-arret': ['Arrêt et redémarrage', 'Shutdown and restart'], 'systeme-etats-vides': ['Système : états sans donnée', 'System: no-data states']
};

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1' || !PAGES.includes(a.page) || !a['mot-de-passe']) {
    console.error('usage : node scripts/test-station-vigie-systeme.cjs --station http://127.0.0.1:PORT --page NOM --mot-de-passe MOT');
    process.exit(2);
  }
  return a;
}
let n = 0;
function eq(obtenu, attendu, quoi) { n++; assert.strictEqual(obtenu, attendu, quoi + ' : « ' + obtenu + ' »'); console.log('ok    ' + quoi); }
function ok(cond, quoi) { n++; assert(cond, quoi); console.log('ok    ' + quoi); }
const attendre = (ms) => new Promise((r) => setTimeout(r, ms));

(async () => {
  const a = args();
  const base = a.station, P = a.page;
  const navig = await chromium.launch({ ...(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {}) });
  const ctx = await navig.newContext({ viewport: { width: 1440, height: 900 }, locale: 'fr-FR', timezoneId: 'Europe/Paris', acceptDownloads: true });
  await ctx.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
  const rq = ctx.request;
  const connexion = async () => eq((await rq.post(base + '/api/login', { data: { password: a['mot-de-passe'] } })).status(), 200, 'connexion avec le mot de passe d\'essai');
  const lire = async (c) => (await rq.get(base + c)).json();
  // Attend le retour de la Station (relancée par la supervision de l'essai) ; `cond` sur /api/system.
  const retour = async (cond, quoi) => {
    for (let k = 0; k < 120; k++) {
      await attendre(500);
      try {
        const r = await rq.get(base + '/api/system');
        if (r.ok() && cond(await r.json())) { ok(true, quoi); return; }
      } catch (e) { /* la Station redémarre */ }
    }
    ok(false, quoi);
  };
  const pr = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(pr);
  const fautes = [];
  let relance = false; // la Station redémarre exprès : les requêtes coupées pendant ce temps sont attendues
  const attendus = new Set(); // refus HTTP provoqués exprès par l'essai (le navigateur les note en console)
  pr.on('console', (m) => {
    if (relance && /Failed to load resource|ERR_CONNECTION_REFUSED|ERR_EMPTY_RESPONSE|ERR_CONNECTION_RESET/.test(m.text())) return;
    const st = /^Failed to load resource: the server responded with a status of (\d+)/.exec(m.text());
    if (st && attendus.has(Number(st[1]))) return;
    if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(m.text());
  });
  pr.on('pageerror', (e) => fautes.push('erreur de script : ' + e.message));
  const fr = pr.locator('[data-lang="fr"]');
  const main = fr.locator('main');
  const dlg = () => fr.locator('.app > .voile [role=dialog]');
  const ouvrir = async (h) => { await pr.goto(base + '/vigie/' + P + '.html' + (h || '')); await main.locator('h1').first().waitFor(); };
  // Bloc d'après son titre (h2 d'une carte, h3 d'un bloc sans donnée) ; étiquette d'état (.etq) ou null.
  const blocDe = (titre) => main.locator('section.p').filter({ has: pr.locator('h2, h3', { hasText: new RegExp('^' + titre + '$') }) }).first();
  const etiquette = async (titre) => { const e = blocDe(titre).locator('.etq'); return (await e.count()) ? (await e.innerText()).trim() : null; };
  // Réponses remplacées par une erreur 500 (lecture impossible), le temps d'un contrôle.
  const enPanne = async (chemins, f) => {
    attendus.add(500);
    for (const c of chemins) await pr.route('**' + c, (r) => r.fulfill({ status: 500, contentType: 'application/json', body: JSON.stringify({ error: 'lecture impossible (essai)', code: 'essai' }) }));
    try { await ouvrir(); await f(); } finally { for (const c of chemins) await pr.unroute('**' + c); }
    await ouvrir();
  };
  try {
    await connexion();
    await ouvrir();
    eq((await main.locator('.ph h1').innerText()).trim(), TITRES[P][0], 'titre de la page');
    eq((await fr.locator('nav [aria-current="page"]').first().innerText()).trim(), 'Système', 'onglet « Système » marqué');
    const vg = await lire('/api/vigie');
    ok(!('mode' in vg) && vg.max_receivers === 4, 'une seule Station, tout pro d\'origine : /api/vigie sans « mode », 4 récepteurs au plus');
    const st = await lire('/api/status');

    if (P === 'systeme') {
      const mon = await lire('/api/monitor'), dg = await lire('/api/diagnostics');
      eq(await main.locator('.p.c4').count(), 3, 'machine : trois tuiles (processeur, température, mémoire)');
      const cpu = (await main.locator('.p.c4').nth(0).innerText());
      ok(cpu.includes('Processeur'), 'machine : tuile du processeur');
      const tmp = await main.locator('.p.c4').nth(1).innerText();
      ok(mon.host.temp_c === null ? /non mesurée/.test(tmp) : tmp.includes(String(Math.round(mon.host.temp_c))), 'machine : température, ou « non mesurée » sans capteur');
      eq(await main.locator('section.p.c7 tbody tr').count(), dg.network.interfaces.length, 'réseau : une ligne par interface (/api/diagnostics)');
      const box = await main.locator('section.p.c5').innerText();
      ok(box.includes(mon.host.kernel) && box.includes(String(mon.host.cpus)), 'le boîtier : noyau et processeurs (/api/monitor)');
      eq(await etiquette('Le boîtier'), null, 'le boîtier (données présentes) : aucune étiquette d\'état (contre-épreuve)');
      const reseauVide = !dg.network.interfaces.some((i) => i.name !== 'lo');
      const urlRapport = base + '/api/system/technical-report';
      let lectures = 0, externe = 0;
      const constater = (r) => {
        if (r.url() === urlRapport) lectures++;
        if (r.url().startsWith('https://github.com/')) externe++;
      };
      ctx.on('request', constater);
      const lireRapport = blocDe('Rapport technique').locator('[data-rapport]');
      eq(await lireRapport.count(), 1, 'machine : rapport disponible');
      const [reponse] = await Promise.all([pr.waitForResponse(urlRapport), lireRapport.click()]);
      eq(reponse.status(), 200, 'rapport lu à la demande');
      const texte = await reponse.text();
      ok(texte.startsWith('RAPPORT TECHNIQUE RTKC\nformat : 1\nproduit : station\n') &&
         texte.endsWith('\nFIN DU RAPPORT\n') && Buffer.byteLength(texte) <= 65536, 'rapport complet et borné');
      eq(await dlg().locator('[data-texte-rapport]').textContent(), texte, 'lecture fidèle du rapport');
      const [fichier] = await Promise.all([pr.waitForEvent('download'), dlg().locator('[data-telecharger-rapport]').click()]);
      eq(fichier.suggestedFilename(), 'rtkc-station-rapport.txt', 'nom fixe du rapport');
      eq(require('node:fs').readFileSync(await fichier.path(), 'utf8'), texte, 'même texte enregistré');
      eq(await dlg().locator('a[href*="github.com"]').count(), 0, 'aucun lien de signalement avant le choix');
      await dlg().getByRole('button', { name: 'Signaler un problème' }).click();
      const ouvrirGithub = dlg().getByRole('link', { name: 'Ouvrir GitHub' });
      const lien = new URL(await ouvrirGithub.getAttribute('href'));
      eq(lien.origin + lien.pathname, 'https://github.com/rtk-community/rtkc-station/issues/new', 'formulaire de la Station');
      eq(lien.searchParams.get('template'), 'probleme.yml', 'formulaire problème');
      eq(lien.searchParams.get('version'), /^version : (.+)$/m.exec(texte)[1], 'version préremplie');
      ok([...lien.searchParams.keys()].every(k => ['template', 'version', 'machine', 'observe'].includes(k)) &&
         !decodeURIComponent(lien.href).includes('RAPPORT TECHNIQUE') && lien.href.length < 640, 'résumé limité sans rapport joint');
      eq(await ouvrirGithub.getAttribute('rel'), 'noopener noreferrer', 'aucun référent transmis');
      eq(await ouvrirGithub.getAttribute('target'), '_blank', 'formulaire dans un autre onglet');
      const aspectBouton = await ouvrirGithub.evaluate((a) => {
        const style = getComputedStyle(a);
        return a.getBoundingClientRect().height >= 44 && parseFloat(style.paddingLeft) > 0 &&
          parseFloat(style.borderRadius) > 0 && parseFloat(style.borderTopWidth) > 0;
      });
      eq(externe, 0, 'aucun envoi vers GitHub');
      eq(lectures, 1, 'une lecture pour consulter, télécharger et préparer le signalement');
      await dlg().locator('[data-fermer]').last().click();
      // Même architecture ARM sur plusieurs boîtiers. Le modèle brut reste dans la page.
      for (const [modele, bilan, architecture, categorie] of [
        ['Raspberry Pi 5 Model B TEMOIN', '', 'ARM 64 bits', 'Raspberry Pi (64 bits / 64-bit)'],
        ['', 'Raspberry Pi Zero 2 W TEMOIN', 'ARM 32 bits', 'Raspberry Pi (32 bits / 32-bit)'],
        ['Orange Pi TEMOIN', '', 'ARM 64 bits', null],
        ['', '', 'ARM 32 bits', null],
        ['Raspberry Pi 4 TEMOIN', '', 'autre', null],
        ['', '', 'x86_64', 'PC x86_64']
      ]) {
        const rapport = texte.replace(/^Architecture : .+$/m, 'Architecture : ' + architecture);
        await pr.route('**/api/monitor', r => r.fulfill({ json: { ...mon, host: { ...mon.host, model: modele } } }));
        await pr.route('**/api/diagnostics', r => r.fulfill({ json: { ...dg, host: { ...dg.host, model: bilan } } }));
        await pr.route('**/api/system/technical-report', r => r.fulfill({ contentType: 'text/plain; charset=utf-8', body: rapport }));
        try {
          await ouvrir();
          await lireRapport.click();
          await dlg().getByRole('button', { name: 'Signaler un problème' }).click();
          const dest = new URL(await ouvrirGithub.getAttribute('href'));
          eq(dest.searchParams.get('machine'), categorie, 'machine du formulaire selon le modèle et l’architecture ' + architecture);
          ok(!dest.href.includes('TEMOIN'), 'aucun modèle brut transmis au formulaire');
          await dlg().locator('[data-fermer]').last().click();
        } finally {
          for (const chemin of ['monitor', 'diagnostics', 'system/technical-report']) await pr.unroute('**/api/' + chemin);
        }
      }
      ok(aspectBouton, 'Ouvrir GitHub : bouton arrondi avec bordure, espacement et hauteur de 44 pixels au moins');
      eq(externe, 0, 'préremplissage des différents modèles sans requête vers GitHub');
      ctx.off('request', constater);
      await ouvrir();
      attendus.add(409);
      await pr.route('**/api/system/technical-report', r => r.fulfill({ status: 409, body: '{"code":"report_busy"}' }));
      await lireRapport.click();
      await dlg().getByText(/rapport est déjà en cours/).waitFor();
      await pr.keyboard.press('Escape');
      await pr.unroute('**/api/system/technical-report');
      eq(await etiquette('Réseau'), reseauVide ? 'Vide' : null, reseauVide ? 'réseau : aucune interface, étiquette « Vide »' : 'réseau (interfaces présentes) : aucune étiquette d\'état (contre-épreuve)');
      await enPanne(['/api/monitor', '/api/diagnostics'], async () => {
        await blocDe('Le boîtier').locator('.etq').waitFor();
        eq(await etiquette('Le boîtier'), 'Inconnu', 'le boîtier, surveillance et bilan illisibles (réponses 500 remplacées) : « Inconnu »');
        ok((await blocDe('Le boîtier').innerText()).includes('ni la surveillance ni le bilan du boîtier'), 'le boîtier inconnu : la raison est dite');
        ok(await blocDe('Le boîtier').locator('a.va[href="systeme.html"]').count() === 1, 'le boîtier inconnu : « Réessayer »');
        eq(await etiquette('Réseau'), 'Inconnu', 'réseau, bilan illisible : « Inconnu »');
      });
      eq(await etiquette('Le boîtier'), null, 'le boîtier, réponses rendues : plus d\'étiquette (contre-épreuve)');
    }

    if (P === 'systeme-programme') {
      const tb = await main.locator('section.p.c8 tbody').innerText();
      for (const p of st.pipelines) ok(tb.includes('chaîne ' + p.id), 'composants : chaîne ' + p.id);
      ok(/service d'alimentation[\s\S]*Absent/.test(tb), 'composants : service d\'alimentation absent (non installé ici)');
      const sys0 = await lire('/api/system');
      ok(tb.includes(sys0.executable.split('/').pop()), 'composants : le programme porte le nom de son exécutable (/api/system)');
      eq(sys0.edition_name, 'RTKC Station', 'nom servi : edition_name « RTKC Station » (/api/system)');
      ok((await main.locator('section.p.c4').innerText()).includes('RTKC Station'), 'version : édition « RTKC Station »');
      eq(await etiquette('Composants'), null, 'composants (données présentes) : aucune étiquette d\'état (contre-épreuve)');
      await enPanne(['/api/system'], async () => {
        await blocDe('Composants').locator('.etq').waitFor();
        eq(await etiquette('Composants'), 'Inconnu', 'composants, /api/system illisible (réponse 500 remplacée) : « Inconnu »');
        ok((await blocDe('Composants').innerText()).includes('Le programme n\'a pas donné son état'), 'composants inconnu : la raison est dite');
        eq(await blocDe('Copies gardées sur le boîtier').locator('tbody tr').count(), 0, 'composants inconnu : aucun tableau dessiné');
      });
      eq(await etiquette('Composants'), null, 'composants, réponse rendue : plus d\'étiquette (contre-épreuve)');
      const up = await lire('/api/update');
      ok((await main.locator('section.p.c4').innerText()).includes(up.version), 'version : celle de /api/update');
      // Redémarrer le programme : la vraie Station d'essai s'arrête et la supervision la relance.
      await main.locator('[data-redemarrer]').click();
      await dlg().waitFor();
      eq((await dlg().locator('h2').innerText()).trim(), 'Redémarrer le programme ?', 'redémarrage : confirmation demandée');
      relance = true;
      await dlg().locator('[data-ok]').click();
      await fr.locator('.app > .voile .res h2').waitFor();
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Redémarrage demandé', 'redémarrage : demandé à la Station');
      await retour((s) => s.last_restart && s.last_restart.kind === 'requested', 'redémarrage : la Station est revenue, cause « demandé » (last_restart)');
      await fr.locator('.app > .voile [data-fermer]').first().click();
      relance = false;
    }

    if (P === 'systeme-recepteurs') {
      const cartes = main.locator('section.p.c4');
      eq(await cartes.count(), st.pipelines.length, 'récepteurs : une carte par chaîne');
      ok((await main.locator('.ph').innerText()).includes(st.pipelines.length + ' sur 4 au maximum'),
        'récepteurs : « N sur 4 au maximum »');
      // Une entrée muette et une entrée sans relevé ne sont pas équivalentes.
      const entrees = st.pipelines.map((p, i) => ({ id: p.id, active_input: 0,
        inputs: [{ state: i ? 'disconnected' : 'receiving', label: 'Essai' }] }));
      const etatRx = (r) => r.fulfill({ json: { ...st, pipelines: entrees } });
      await pr.route('**/api/status', etatRx);
      try {
        await ouvrir();
        const bilan = main.locator('.ph');
        ok((await bilan.innerText()).includes('Chaînes configurées · ' + st.pipelines.length + ' sur 4 au maximum') &&
          (await bilan.innerText()).includes('En réception · 1'), 'récepteurs : nombre déclaré et réception distingués');
        entrees.pop();
        await ouvrir();
        ok((await bilan.innerText()).includes('Réception inconnue'), 'récepteurs : relevé incomplet signalé');
      } finally {
        await pr.unroute('**/api/status', etatRx);
        await ouvrir();
      }
      const c1 = await cartes.nth(0).innerText();
      ok(c1.includes(st.pipelines[0].id) && c1.includes(st.pipelines[0].inputs[0].address || ''), 'carte 1 : nom et port de l\'entrée');
      // Relais vers la page web du récepteur (faux récepteur local) : ouvert puis fermé.
      attendus.add(422); // relais refusé quand le faux récepteur n'a pas de page web
      await cartes.nth(0).locator('[data-webui]').click();
      await fr.locator('.app > .voile [role=dialog]').waitFor({ timeout: 20000 });
      const res = await fr.locator('.app > .voile [role=dialog]').innerText();
      ok(res.length > 0, 'interface du récepteur : résultat du relais affiché (« ' + res.split('\n')[0] + ' »)');
      const fermerRelais = fr.locator('.app > .voile [data-fermer-relais]');
      if (await fermerRelais.count()) await fermerRelais.click(); else await fr.locator('.app > .voile [data-fermer]').first().click();
      ok(await fr.locator('.app > .voile').count() === 0, 'interface du récepteur : fenêtre fermée');
      ok((await main.innerText()).includes('Gestion et maintenance'), 'ajouts : gestion et maintenance');
      ok(await main.locator('a[href="reglages-station.html"]').count() === 1 && !/ancienne interface/i.test(await main.innerText()),
        'ajouts : ajout et retrait des récepteurs par Réglages › Station, plus aucun renvoi à l\'ancienne interface');
      // Récepteurs expérimentaux (propre au C, REGLES.md § 7) : coupé par défaut, mention « Expérimental »
      // visible ; activé puis coupé par la vraie Station d'essai (aucune commande envoyée au récepteur).
      const exp = main.locator('section.p.c12').filter({ hasText: 'Récepteurs expérimentaux' });
      eq(await exp.count(), 1, 'expérimental : carte « Récepteurs expérimentaux »');
      ok((await exp.innerText()).includes('Expérimental'), 'expérimental : mention « Expérimental » visible');
      eq((await lire('/api/vigie/settings')).recepteurs_experimentaux, false, 'expérimental : coupé par défaut (/api/vigie/settings)');
      ok((await exp.innerText()).includes('coupé (par défaut)'), 'expérimental : état « coupé (par défaut) » affiché');
      ok((await lire('/api/vigie')).pipelines.every((c) => !('experimental' in c)), 'expérimental : coupé, /api/vigie sans clé experimental');
      await exp.locator('[data-exp="1"]').click();
      await fr.locator('.app > .voile .res h2').waitFor();
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Réglage enregistré.', 'expérimental : activé par la page');
      await fr.locator('.app > .voile [data-fermer]').first().click();
      await exp.locator('[data-exp="0"]').waitFor({ timeout: 20000 });
      eq((await lire('/api/vigie/settings')).recepteurs_experimentaux, true, 'expérimental : réglage enregistré par la Station');
      const vg = await lire('/api/vigie');
      ok(vg.pipelines.every((c) => c.experimental === null), 'expérimental : activé, aucun LG290P parmi les faux récepteurs (experimental null)');
      ok((await exp.innerText()).includes('Aucun récepteur expérimental reconnu.'), 'expérimental : « aucun reconnu » affiché');
      // Affichage d'un LG290P reconnu : seul cas obtenu en remplaçant une réponse (/api/vigie, clé experimental
      // de la première chaîne, telle que la rend la Station : tests/c_vigie.c c_rx_experimentaux), faute de vrai module.
      await pr.route('**/api/vigie', async (r) => {
        const j = await (await r.fetch()).json();
        j.pipelines[0].experimental = { id: 'quectel_lg290p', model: 'Quectel LG290P', source: 'port', commands_sent: false };
        await r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(j) });
      });
      try {
        await ouvrir();
        await exp.locator('[data-exp-vus]').filter({ hasText: 'Quectel LG290P' }).waitFor({ timeout: 20000 });
        ok((await exp.locator('[data-exp-vus]').innerText()).includes('1 · ' + st.pipelines[0].id + ' : Quectel LG290P (reconnu par le nom du port)'),
          'expérimental : LG290P reconnu affiché sur la chaîne 1 (réponse /api/vigie remplacée)');
      } finally { await pr.unroute('**/api/vigie'); }
      await ouvrir();
      await exp.locator('[data-exp="0"]').click();
      await fr.locator('.app > .voile .res h2').waitFor();
      await fr.locator('.app > .voile [data-fermer]').first().click();
      await exp.locator('[data-exp="1"]').waitFor({ timeout: 20000 });
      eq((await lire('/api/vigie/settings')).recepteurs_experimentaux, false, 'expérimental : coupé de nouveau');
      // « Ouvrir la page du récepteur » : un lien par récepteur vers sa page d'entretien, le bon récepteur choisi.
      const vus = st.pipelines;
      const liens = main.locator('a[href^="systeme-entretien.html?recepteur="]');
      eq(await liens.count(), vus.length, 'entretien : un lien par récepteur affiché');
      const dernier = vus[vus.length - 1];
      eq(await liens.nth(vus.length - 1).getAttribute('href'), 'systeme-entretien.html?recepteur=' + encodeURIComponent(dernier.id), 'entretien : lien du récepteur ' + dernier.id);
      await liens.nth(vus.length - 1).click();
      await pr.waitForURL(/systeme-entretien\.html\?recepteur=/);
      await fr.locator('#mpipe').waitFor({ timeout: 20000 });
      eq(await fr.locator('#mpipe').inputValue(), dernier.id, 'entretien : la page s\'ouvre sur le récepteur ' + dernier.id);
      await ouvrir();
    }

    if (P === 'systeme-maj') {
      // F372 : information en lecture seule. Empêcher toute écriture pendant ce parcours.
      const fiche = main.locator('#retour-version');
      const resume = fiche.locator('[data-retour-etat]');
      const ecritures = [];
      let etatMaj = null;
      const lecture = async (route) => {
        const req = route.request(), url = new URL(req.url());
        if (url.origin !== new URL(base).origin || req.method() !== 'GET') {
          ecritures.push(req.method() + ' ' + url.pathname);
          return route.abort();
        }
        if (etatMaj && url.pathname === '/api/update') return route.fulfill({ json: etatMaj });
        return route.continue();
      };
      await pr.route('**/*', lecture);
      try {
        const upd = await lire('/api/update');
        await ouvrir('#retour-version');
        await pr.waitForFunction(() => document.activeElement.id === 'retour-version');
        ok(await fiche.evaluate((e) => {
          const r = e.querySelector('h2').getBoundingClientRect();
          return r.top >= 0 && r.bottom <= innerHeight;
        }), 'retour depuis la page ouverte : titre visible, focus sur la fiche');
        const texte = await fiche.innerText();
        ok(texte.includes('ne permet pas de rétablir manuellement') && texte.includes('quatrième démarrage') &&
          texte.includes('plus de 15 minutes') && texte.includes('retour-arriere.sh'), 'retour : limites du lanceur et sauvegarde du paquet distinguées');
        eq(await fiche.locator('a,button,input,select,form,[role="button"]').count(), 0, 'retour : aucune commande');
        if (upd.previous === null) ok((await resume.innerText()).includes('Aucun programme précédent signalé'), 'retour : absence signalée par /api/update');
        // Réponses de lecture remplacées, sans installation ni lancement d’un programme.
        etatMaj = { current: 'B', previous: 'A', pending: { version: '2.1' }, rollback: null };
        await pr.reload();
        await pr.waitForFunction(() => document.activeElement.id === 'retour-version');
        ok((await resume.innerText()).includes('attend sa confirmation') && (await resume.innerText()).includes('sans vérifier'),
          'retour : accès direct après chargement, la présence du lien ne garantit pas un démarrage');
        etatMaj = { current: 'A', previous: 'A', pending: null, rollback: { version: 'B' } };
        await pr.reload();
        ok((await resume.innerText()).includes('signalé un retour arrière') && (await resume.innerText()).includes('même programme'),
          'retour : bascule déjà signalée, les deux liens peuvent désigner le même programme');
        etatMaj = null;
        await enPanne(['/api/update'], async () => {
          eq(await resume.innerText(), 'État du programme indisponible.', 'retour : une erreur de lecture reste distincte d’une version absente');
        });
        eq(ecritures.length, 0, 'retour : uniquement des lectures locales');
      } finally {
        await pr.unroute('**/*', lecture);
      }
      const h = await lire('/api/vigie/maj');
      if (!h.entries.length) ok((await main.locator('section.p.c12').innerText()).includes('Rien encore enregistré'), 'historique : vide, dit (/api/vigie/maj)');
      eq(await etiquette('Historique'), h.entries.length ? null : 'Vide', 'historique : étiquette ' + (h.entries.length ? 'absente (données présentes)' : '« Vide »'));
      await enPanne(['/api/vigie/maj'], async () => {
        await blocDe('Historique').locator('.etq').filter({ hasText: 'Inconnu' }).waitFor();
        eq(await etiquette('Historique'), 'Inconnu', 'historique, journal illisible (réponse 500 remplacée) : « Inconnu »');
      });
      eq(await etiquette('Historique'), h.entries.length ? null : 'Vide', 'historique, réponse rendue : retour à l\'état réel (contre-épreuve)');
      // Préférences des mises à jour (propres à la Station, vigie.json) : enregistrées et relues.
      ok(h.offer === null && (await main.locator('section.p.c7').first().innerText()).includes('Aucune mise à jour proposée'), 'offre : aucune (pas de hub), dit');
      ok(!(await main.locator('#majAuto').isDisabled()), 'réglages : champs actifs');
      // Défaut (écart voulu au Rust, REGLES.md § 7) : rien ne s'installe sans l'accord de l'administrateur.
      eq((await lire('/api/vigie/settings')).maj_auto, 'jamais', 'réglages : par défaut « jamais » (aucune installation automatique)');
      eq(await main.locator('#majAuto').inputValue(), 'jamais', 'réglages : « jamais » affiché par défaut');
      await main.locator('#majAuto').selectOption('toutes');
      await pr.waitForFunction(() => /enregistré/.test((document.querySelector('[data-lang="fr"] [data-maj-reglage]') || {}).textContent || ''));
      eq((await lire('/api/vigie/settings')).maj_auto, 'toutes', 'réglages : « toutes » choisi, enregistré (/api/vigie/settings)');
      await main.locator('[data-canal="stable"]').click();
      await pr.waitForFunction(() => (document.querySelector('[data-lang="fr"] [data-canal="stable"]') || {}).getAttribute && document.querySelector('[data-lang="fr"] [data-canal="stable"]').getAttribute('aria-pressed') === 'true');
      eq((await lire('/api/vigie/settings')).maj_canal, 'stable', 'réglages : canal Stable enregistré, bouton enfoncé');
      // « enregistré » reste affiché depuis le réglage d'avant : attendre la réponse de la Station à celui-ci.
      const creneauRecu = pr.waitForResponse((r) => r.url().endsWith('/api/vigie/settings') && r.request().method() === 'POST' && /maj_creneau/.test(r.request().postData() || ''));
      await main.locator('#majCreneau').selectOption('01:00');
      eq((await creneauRecu).status(), 200, 'réglages : créneau accepté par la Station');
      await pr.waitForFunction(() => (document.querySelector('[data-lang="fr"] #majCreneau') || {}).value === '01:00' && /enregistré/.test(document.querySelector('[data-lang="fr"] [data-maj-reglage]').textContent));
      eq((await lire('/api/vigie/settings')).maj_creneau, '01:00', 'réglages : créneau 01:00 enregistré');
      ok((await lire('/api/settings')).journal.some((l) => /créneau = 01:00/.test(JSON.stringify(l))), 'réglages : notés au journal des réglages');
      // Remis comme avant (aucun choix) pour la suite de l'essai.
      eq((await rq.post(base + '/api/vigie/settings', { data: { maj_auto: 'jamais', maj_canal: null, maj_creneau: null } })).status(), 200, 'réglages : remis aux défauts');
      attendus.add(409).add(422);
      eq((await rq.post(base + '/api/vigie/maj', { data: { action: 'installer', update_id: 1 } })).status(), 409, 'Installer sans offre du hub : refusé (409)');
      eq((await rq.post(base + '/api/vigie/settings', { data: { maj_accord: { update_id: 1, version: '1.0.0' } } })).status(), 422, 'accord par les réglages : refusé (422, passe par /api/vigie/maj)');
      // Fichier de mise à jour bidon : refusé par la Station avant toute écriture (page rechargée : le
      // relevé périodique ne la redessine pas entre le choix des fichiers et l'envoi).
      await ouvrir();
      await main.locator('#majFichier').setInputFiles({ name: 'bidon.tar.gz', mimeType: 'application/gzip', buffer: Buffer.alloc(1 << 20, 'pas une archive ') });
      await main.locator('#majManifeste').setInputFiles({ name: 'manifeste.json', mimeType: 'application/json', buffer: Buffer.from('{"bidon":1}') });
      attendus.add(422).add(400).add(403);
      await main.locator('[data-envoyer]').click();
      ok((await fr.locator('dialog[open]').innerText()).includes('bidon.tar.gz'), 'le fichier est identifié avant envoi');
      await fr.locator('dialog[open] [data-oui]').click();
      await fr.locator('.app > .voile .res h2').waitFor({ timeout: 20000 });
      const motif = (await fr.locator('.app > .voile .res p').innerText()).trim();
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Installation refusée', 'envoi d\'un fichier bidon : refusé par la Station (« ' + motif + ' »)');
      ok(motif && !motif.includes('session terminée'), 'envoi d\'un fichier bidon : le motif vient de l\'examen du fichier');
      await fr.locator('.app > .voile [data-fermer]').first().click();
      // Même envoi, session terminée entre-temps, accès local libre ou non : la page redemande le mot de passe,
      // puis le fichier est examiné. Sans elle, la Station refuse l'envoi dès les en-têtes (413).
      const sans = await fetch(base + '/api/update/upload?sha256=' + '0'.repeat(64), { method: 'POST', body: Buffer.alloc(1 << 20) });
      eq(sans.status, 413, 'envoi sans session, accès direct en local : refusé dès les en-têtes');
      for (const exige of [false, true]) {
        eq((await rq.post(base + '/api/login/local', { data: { required: exige } })).status(), 200, 'mot de passe exigé en local : ' + (exige ? 'oui' : 'non'));
        const biscuits = await ctx.cookies();
        ok(biscuits.length > 0, 'envoi, session terminée : une session est ouverte avant');
        await ouvrir();
        await main.locator('#majFichier').setInputFiles({ name: 'bidon.tar.gz', mimeType: 'application/gzip', buffer: Buffer.alloc(1 << 20, 'pas une archive ') });
        await main.locator('#majManifeste').setInputFiles({ name: 'manifeste.json', mimeType: 'application/json', buffer: Buffer.from('{"bidon":1}') });
        attendus.add(401);
        await main.locator('[data-envoyer]').click();
        await ctx.clearCookies();
        await fr.locator('dialog[open] [data-oui]').click();
        const mdp = fr.locator('#sm-dlg');
        await mdp.waitFor();
        ok((await mdp.innerText()).includes('Cette action est protégée'), 'envoi, session terminée : la page demande le mot de passe');
        await fr.locator('#sm-mdp1').fill(a['mot-de-passe']);
        const [reponse] = await Promise.all([
          pr.waitForResponse((r) => r.request().method() === 'POST' && r.url().includes('/api/update/upload')),
          fr.locator('#sm-go').click()]);
        await fr.locator('.app > .voile .res h2').waitFor({ timeout: 20000 });
        const dit = (await fr.locator('.app > .voile .res p').innerText()).trim();
        eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Installation refusée', 'envoi après connexion : refusé (HTTP ' + reponse.status() + ')');
        eq(dit, motif, 'envoi après connexion : même examen, même motif');
        await fr.locator('.app > .voile [data-fermer]').first().click();
      }
      eq((await rq.post(base + '/api/login/local', { data: { required: false } })).status(), 200, 'accès direct en local rétabli');
      // Session perdue entre la demande du mot de passe et l'envoi : la page dit quoi faire.
      const session = await ctx.cookies();
      ok(session.length > 0, 'envoi, session perdue : une session est ouverte avant');
      await ouvrir();
      await main.locator('#majFichier').setInputFiles({ name: 'bidon.tar.gz', mimeType: 'application/gzip', buffer: Buffer.alloc(1 << 20, 'pas une archive ') });
      await main.locator('#majManifeste').setInputFiles({ name: 'manifeste.json', mimeType: 'application/json', buffer: Buffer.from('{"bidon":1}') });
      attendus.add(413);
      await main.locator('[data-envoyer]').click();
      await pr.route('**/api/login', async (r) => {
        const etat = await (await r.fetch()).json();
        await ctx.clearCookies();
        await r.fulfill({ json: etat });
      });
      await fr.locator('dialog[open] [data-oui]').click();
      await fr.locator('.app > .voile .res h2').waitFor({ timeout: 20000 });
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Installation refusée', 'envoi, session perdue : refusé');
      const raison = (await fr.locator('.app > .voile .res p').innerText()).trim();
      ok(raison.includes('session terminée'), 'envoi, session perdue : la raison est dite (« ' + raison + ' »)');
      await pr.unroute('**/api/login');
      await ctx.addCookies(session);
      await fr.locator('.app > .voile [data-fermer]').first().click();
      const os = await lire('/api/system/os');
      if (!os.available) ok(await main.locator('[data-os]').first().isDisabled(), 'système d\'exploitation : service absent, boutons éteints');
    }

    if (P === 'systeme-sauvegardes') {
      // Liste des copies illisible : « Inconnu », jamais « Vide » (D7).
      await enPanne(['/api/settings'], async () => {
        await blocDe('Copies gardées sur le boîtier').locator('.etq').waitFor();
        eq(await etiquette('Copies gardées sur le boîtier'), 'Inconnu', 'sauvegardes, /api/settings illisible (réponse 500 remplacée) : « Inconnu », pas « Vide »');
        ok((await blocDe('Copies gardées sur le boîtier').innerText()).includes('La liste des copies des réglages ne se lit pas'), 'sauvegardes inconnues : la raison est dite');
      });
      const cfg0 = await lire('/api/settings');
      eq(await etiquette('Copies gardées sur le boîtier'), cfg0.copies.length ? null : 'Vide', 'sauvegardes, réponse rendue : état réel (' + cfg0.copies.length + ' copie(s))');
      // Adresse #creer : la fenêtre s'ouvre ; la sauvegarde est créée par la vraie Station.
      await ouvrir('#creer');
      await dlg().waitFor();
      eq((await dlg().locator('h2').innerText()).trim(), 'Créer une sauvegarde des réglages ?', 'adresse #creer : fenêtre de création');
      await dlg().locator('#sauvePourquoi').fill('essai de la page');
      await dlg().locator('[data-ok]').click();
      await fr.locator('.app > .voile .res h2').waitFor();
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Sauvegarde créée', 'sauvegarde : créée');
      const cfg = await lire('/api/settings');
      const copie = cfg.copies.find((c) => /^station\.toml\.sauvegarde-/.test(c.name));
      ok(!!copie, 'sauvegarde : listée dans les copies (/api/settings)');
      ok((cfg.journal || []).some((l) => /sauvegarde demandée depuis la page : essai de la page/.test(JSON.stringify(l))), 'sauvegarde : notée au journal avec sa raison');
      const [tele] = await Promise.all([pr.waitForEvent('download'), fr.locator('.app > .voile [data-telecharger]').click()]);
      eq(tele.suggestedFilename(), copie.name, 'télécharger : fichier de la copie');
      await fr.locator('.app > .voile [data-fermer]').first().click();
      await pr.waitForTimeout(500);
      await main.locator('[data-restaurer]').first().waitFor();
      ok(await blocDe('Copies gardées sur le boîtier').locator('tbody tr').count() >= 1, 'tableau : la nouvelle copie y est');
      eq(await etiquette('Copies gardées sur le boîtier'), null, 'sauvegardes (une copie) : aucune étiquette d\'état (contre-épreuve)');
      // Échec (disque plein) : réponse remplacée, la Station n'étant pas remplie exprès.
      attendus.add(507);
      await pr.route('**/api/vigie/sauvegarde', (r) => r.fulfill({ status: 507, contentType: 'application/json',
        body: JSON.stringify({ error: 'place insuffisante sur le disque', code: 'backup_no_space' }) }));
      await main.locator('[data-creer]').click();
      await dlg().locator('[data-ok]').click();
      await fr.locator('.app > .voile .res h2').waitFor();
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'La sauvegarde n’a pas démarré', 'échec (réponse 507 remplacée) : dit');
      ok(/systeme-disques\.html#place$/.test(await fr.locator('.app > .voile a').getAttribute('href')), 'échec : lien « Faire de la place »');
      await pr.unroute('**/api/vigie/sauvegarde');
      await fr.locator('.app > .voile [data-fermer]').first().click();
      {
        // Remise de la copie : différences, puis la Station applique et redémarre.
        await pr.waitForTimeout(300);
        await main.locator('[data-restaurer]').first().click();
        await dlg().locator('[data-diff]').waitFor();
        await pr.waitForFunction(() => !/Lecture/.test(document.querySelector('[data-lang="fr"] .voile [data-diff]').innerText));
        ok(true, 'remise : différences lues (/api/settings/copy-diff)');
        relance = true;
        await dlg().locator('[data-ok]').click();
        await fr.locator('.app > .voile .res h2').waitFor({ timeout: 30000 });
        eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Copie remise', 'remise : appliquée par la Station');
        await retour(() => true, 'remise : la Station est revenue');
        relance = false;
        await connexion();
      }
    }

    if (P === 'systeme-disques') {
      const sys = await lire('/api/system');
      eq(await main.locator('section.p.c7 tbody tr').count(), sys.storage.disks.length, 'disques : une ligne par disque (/api/system)');
      eq(await etiquette('Disques'), sys.storage.disks.length ? null : 'Vide', 'disques : étiquette d\'état selon l\'inventaire (contre-épreuve si des disques sont là)');
      const cfg = await lire('/api/settings');
      const out = cfg.pipelines[0].outputs.find((x) => x.kind === 'file');
      eq(await main.locator('[data-rinex="0"]').first().inputValue(), String(out.keep_days), 'conservation RTCM : celle de la sortie');
      ok(await main.locator('#garderRinex').isDisabled(), 'RINEX (aucune sortie) : éteint');
      // Journaux de la Station (propre au C) : durée enregistrée sans redémarrage, relue, notée.
      ok(!(await main.locator('#garderJournaux').isDisabled()), 'journaux de la Station : champ actif');
      await main.locator('#garderJournaux').fill('3');
      await main.locator('[data-enregistrer]').click();
      await fr.locator('.app > .voile .res h2').waitFor();
      ok((await fr.locator('.app > .voile .res').innerText()).includes('7 à 3650'), 'journaux : 3 jours refusé par la page');
      await fr.locator('.app > .voile [data-fermer]').first().click();
      attendus.add(422);
      eq((await rq.post(base + '/api/vigie/settings', { data: { journaux_jours: 3 } })).status(), 422, 'journaux : 3 jours refusé par la Station (422)');
      await main.locator('#garderJournaux').fill('30');
      await main.locator('[data-enregistrer]').click();
      // Sans limite puis 30 jours : des lignes seront ôtées, la page le dit et attend la confirmation.
      await dlg().locator('[data-ok]').waitFor({ timeout: 20000 });
      ok((await dlg().innerText()).includes('lignes de plus de 30 jours'), 'journaux raccourcis : annoncé avant l\'envoi');
      ok((await lire('/api/vigie/settings')).journaux_jours !== 30, 'journaux raccourcis : rien enregistré avant la confirmation');
      await dlg().locator('[data-ok]').click();
      await fr.locator('.app > .voile .res h2').filter({ hasText: 'Durées enregistrées' }).waitFor();
      ok((await fr.locator('.app > .voile .res').innerText()).includes('gardés 30 jours'), 'journaux : 30 jours enregistrés (fenêtre)');
      await fr.locator('.app > .voile [data-fermer]').first().click();
      eq((await lire('/api/vigie/settings')).journaux_jours, 30, 'journaux : 30 jours relus (/api/vigie/settings)');
      ok((await lire('/api/settings')).journal.some((l) => /journaux gardés 30 jours/.test(JSON.stringify(l))), 'journaux : noté au journal des réglages');
      await pr.waitForFunction(() => (document.querySelector('[data-lang="fr"] #garderJournaux') || {}).value === '30');
      ok(true, 'journaux : le champ montre 30 après relecture');
      // Faire de la place : aperçu (rien supprimé) puis suppression du vieux jour de « toit ».
      const avant = await lire('/api/records');
      const vieux = avant.recordings.find((r) => r.pipeline === 'toit').days.some((d) => d.day === '20200101');
      ok(vieux, 'enregistrements : jour 20200101 présent avant');
      await main.locator('[data-place]').click();
      await dlg().locator('[data-ok]').waitFor({ timeout: 20000 });
      eq((await dlg().locator('h2').innerText()).trim(), 'Faire de la place ?', 'faire de la place : confirmation');
      ok((await dlg().innerText()).includes('1 fichier, 1 Ko'), 'aperçu : 1 fichier, 1 Ko (rien supprimé)');
      ok((await lire('/api/records')).recordings.find((r) => r.pipeline === 'toit').days.some((d) => d.day === '20200101'), 'aperçu : le jour est toujours là');
      await dlg().locator('[data-ok]').click();
      await fr.locator('.app > .voile .res h2').waitFor({ timeout: 20000 });
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), '1 Ko libérés', 'faire de la place : fait');
      ok(!(await lire('/api/records')).recordings.find((r) => r.pipeline === 'toit').days.some((d) => d.day === '20200101'), 'faire de la place : jour supprimé (/api/records)');
      await fr.locator('.app > .voile [data-fermer]').first().click();
      // Échec : réponse remplacée (purge refusée).
      attendus.add(422);
      await pr.route('**/api/records/purge', (r) => r.fulfill({ status: 422, contentType: 'application/json', body: JSON.stringify({ error: 'dossier illisible', code: 'purge_refused' }) }));
      await main.locator('[data-place]').click();
      await fr.locator('.app > .voile .res h2').waitFor({ timeout: 20000 });
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Rien n’a été supprimé', 'échec (réponse 422 remplacée) : dit');
      ok((await fr.locator('.app > .voile').innerText()).includes('Voir le diagnostic'), 'échec : lien « Voir le diagnostic »');
      await pr.unroute('**/api/records/purge');
      await fr.locator('.app > .voile [data-fermer]').first().click();
      // Adresse #place : la fenêtre s'ouvre.
      await ouvrir('#place');
      await dlg().waitFor({ timeout: 20000 });
      eq((await dlg().locator('h2').innerText()).trim(), 'Faire de la place ?', 'adresse #place : fenêtre ouverte');
      await dlg().locator('[data-fermer]').first().click();
      {
        // Durée de conservation : la Station applique, redémarre, revient ; les autres champs restent.
        // Un champ par récepteur : seul le premier change, l'autre garde sa durée.
        const autre = cfg.pipelines[1], i2 = autre.outputs.find((x) => x.kind === 'file');
        eq(await main.locator('[data-rinex="0"]').count(), cfg.pipelines.length, 'conservation : un champ par récepteur');
        await main.locator('[data-rinex="0"]').first().fill(String(out.keep_days - 1));
        await main.locator('[data-enregistrer]').click();
        await dlg().locator('[data-ok]').waitFor({ timeout: 20000 });
        ok((await dlg().innerText()).includes(out.keep_days + ' → ' + (out.keep_days - 1) + ' jours'), 'conservation raccourcie : annoncée avant l\'envoi');
        relance = true;
        await dlg().locator('[data-ok]').click();
        await fr.locator('.app > .voile .res h2').filter({ hasText: 'Durées enregistrées' }).waitFor({ timeout: 120000 });
        ok(true, 'conservation : enregistrée, Station revenue');
        relance = false;
        await connexion();
        const apres = (await lire('/api/settings')).pipelines;
        eq(apres[0].outputs.find((x) => x.kind === 'file').keep_days, out.keep_days - 1, 'conservation : ' + (out.keep_days - 1) + ' jours pour le récepteur changé (/api/settings)');
        eq(apres[1].outputs.find((x) => x.kind === 'file').keep_days, i2.keep_days, 'conservation : durée de l\'autre récepteur gardée');
        ok(apres.every((p) => /^archives-/.test(p.outputs.find((x) => x.kind === 'file').dir)), 'conservation : dossier de chaque sortie gardé');
      }
      {
        // État inconnu : inventaire des disques absent (réponse remplacée).
        await pr.route('**/api/system', async (r) => { const j = await (await r.fetch()).json(); j.storage = { available: false }; r.fulfill({ contentType: 'application/json', body: JSON.stringify(j) }); });
        await ouvrir();
        await pr.waitForTimeout(800);
        ok((await main.locator('section.p.c7').innerText()).includes('Donnée inconnue'), 'inventaire absent (réponse remplacée) : « Donnée inconnue »');
        eq(await etiquette('Disques'), 'Inconnu', 'inventaire absent : étiquette « Inconnu »');
        await pr.unroute('**/api/system');
      }
    }

    if (P === 'systeme-etats-vides') {
      const BLOCS = ['Le boîtier', 'Réseau', 'Composants', 'Historique', 'Copies gardées sur le boîtier', 'Disques'];
      eq(await main.locator(':scope > .cath').count(), 6, 'catalogue : six blocs');
      for (let k = 0; k < 6; k++) {
        eq((await main.locator(':scope > .cath h2').nth(k).innerText()).trim(), BLOCS[k], 'catalogue : bloc ' + (k + 1) + ' « ' + BLOCS[k] + ' »');
        const cartes = main.locator(':scope > .cat').nth(k).locator(':scope > section.p');
        eq(await cartes.count(), 3, BLOCS[k] + ' : trois états');
        eq((await cartes.locator('.etq').allInnerTexts()).map((x) => x.trim()).join(' | '), 'Vide | Désactivé | Inconnu', BLOCS[k] + ' : étiquettes Vide, Désactivé, Inconnu');
        eq((await cartes.nth(1).locator('.vt').innerText()).trim(), 'Ne peut pas être désactivé', BLOCS[k] + ' : aucun réglage ne le coupe (dit)');
        eq(await cartes.nth(1).locator('a.va').count(), 0, BLOCS[k] + ' : aucun lien vers un réglage qui n\'existe pas');
        eq(await cartes.nth(2).locator('a.va').count(), 1, BLOCS[k] + ' : inconnu, « Réessayer »');
        const jamais = BLOCS[k] === 'Le boîtier' || BLOCS[k] === 'Composants';
        eq((await cartes.nth(0).locator('.vt').innerText()).trim(), jamais ? 'Jamais vide' : 'Rien encore enregistré', BLOCS[k] + ' : vide' + (jamais ? ' (n\'existe pas, dit)' : ''));
      }
      // Partie ajoutée : état réel de chaque bloc, comparé aux réponses de la même Station.
      const [mon, dg, sys, maj, cfg, bak] = await Promise.all(['/api/monitor', '/api/diagnostics', '/api/system', '/api/vigie/maj', '/api/settings', '/api/backup'].map(lire));
      const bk = bak && bak.report && Array.isArray(bak.report.backups) ? bak.report.backups.length : 0;
      const attendu = [mon || dg ? 'Données présentes' : 'Inconnu',
        dg.network.interfaces.some((i) => i.name !== 'lo') ? 'Données présentes' : 'Vide',
        sys ? 'Données présentes' : 'Inconnu',
        maj.entries.length ? 'Données présentes' : 'Vide',
        cfg.copies.length || bk ? 'Données présentes' : 'Vide',
        sys.storage.available ? (sys.storage.disks.length ? 'Données présentes' : 'Vide') : 'Inconnu'];
      const lignes = main.locator('section.p.c12 tbody tr');
      eq(await lignes.count(), 6, 'sur cette Station : six lignes');
      for (let k = 0; k < 6; k++) eq((await lignes.nth(k).locator('td').nth(2).innerText()).trim(), attendu[k], 'sur cette Station : ' + BLOCS[k] + ' « ' + attendu[k] + ' »');
      await enPanne(['/api/settings', '/api/vigie/maj'], async () => {
        await pr.waitForFunction(() => /Inconnu/.test((document.querySelector('[data-lang="fr"] main section.p.c12 tbody') || {}).textContent || ''));
        eq((await lignes.nth(4).locator('td').nth(2).innerText()).trim(), 'Inconnu', 'sauvegardes illisibles (réponse 500 remplacée) : « Inconnu »');
        eq((await lignes.nth(3).locator('td').nth(2).innerText()).trim(), 'Inconnu', 'historique illisible (réponse 500 remplacée) : « Inconnu »');
      });
      eq((await lignes.nth(4).locator('td').nth(2).innerText()).trim(), attendu[4], 'sauvegardes, réponse rendue : état réel (contre-épreuve)');
      eq(await main.locator('a[href="systeme-sauvegardes.html"]').count(), 1, 'sur cette Station : lien vers la page Sauvegardes');
    }

    if (P === 'systeme-arret') {
      const sys = await lire('/api/system');
      if (!sys.power_helper) {
        ok(await main.locator('[data-action=mach]').isDisabled() && await main.locator('[data-action=off]').isDisabled(), 'machine : service d\'alimentation absent, boutons éteints');
        ok((await main.locator('section.p.c8').innerText()).includes('rtkc-station-power absent'), 'machine : la raison est dite');
      }
      const dm = await main.locator('section.p.c4').innerText();
      ok(dm.includes('Programme') || dm.includes('Machine'), 'derniers démarrages : programme et machine');
      eq((await rq.post(base + '/api/login/local', { data: { required: true } })).status(), 200, 'mot de passe exigé en local');
      // Appareils connectés : un second appareil (autre contexte) est déconnecté depuis la page.
      // L'autre appareil se reconnaît à son agent : la liste peut contenir d'autres connexions de l'essai
      // (ordre selon la dernière activité), et le premier bouton n'est pas forcément le sien.
      const autre = await navig.newContext({ userAgent: 'essai-second-appareil' });
      eq((await autre.request.post(base + '/api/login', { data: { password: a['mot-de-passe'] } })).status(), 200, 'second appareil connecté');
      await ouvrir();
      const sien = main.locator('[data-deco][aria-label$="essai-second-appareil"]');
      await sien.waitFor();
      eq(await sien.count(), 1, 'appareils : le second appareil a son bouton');
      const avant = (await lire('/api/login')).sessions.length;
      await sien.click();
      await fr.locator('.app > .voile .res h2').waitFor();
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Appareil déconnecté', 'appareils : déconnecté');
      eq((await lire('/api/login')).sessions.length, avant - 1, 'appareils : une connexion de moins (/api/login)');
      eq((await autre.request.get(base + '/api/login')).status() === 200 && (await (await autre.request.get(base + '/api/login')).json()).logged_in, false, 'second appareil : n\'est plus connecté');
      await autre.close();
      await fr.locator('.app > .voile [data-fermer]').first().click();
      // Redémarrer le programme depuis cette page.
      await main.locator('[data-action=prog]').click();
      await dlg().waitFor();
      relance = true;
      await dlg().locator('[data-ok]').click();
      await fr.locator('.app > .voile .res h2').waitFor();
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Redémarrage demandé', 'redémarrer le programme : demandé');
      await retour((s) => s.last_restart && s.last_restart.kind === 'requested', 'redémarrer le programme : Station revenue, cause « demandé »');
      relance = false;
      await connexion();
      await ouvrir();
      ok(/demandé/.test(await main.locator('section.p.c4').innerText()), 'derniers démarrages : le redémarrage demandé y est');
      // Déconnecter tous les appareils (celui de l'essai compris).
      await main.locator('[data-tous]').click();
      await dlg().locator('[data-ok]').click();
      await fr.locator('.app > .voile .res h2').waitFor();
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Appareils déconnectés', 'tous les appareils : déconnectés');
      eq((await lire('/api/login')).logged_in, false, 'tous les appareils : cet appareil n\'est plus connecté (/api/login)');
      await fr.locator('.app > .voile [data-fermer]').first().click();
      // La page peut déjà mener d'elle-même à la connexion.
      attendus.add(401);
      for (let k = 0; k < 5 && !pr.url().endsWith('/vigie/connexion.html?retour=' + P + '.html'); k++) {
        await pr.goto(base + '/vigie/' + P + '.html').catch(() => null);
        await attendre(1000);
      }
      ok(pr.url().endsWith('/vigie/connexion.html?retour=' + P + '.html'), 'tous les appareils : la page demande de se connecter');
      await connexion();
    }

    // Anglais (menu « Affichage »).
    await ouvrir();
    await fr.locator('[data-act=menu]').first().click();
    await fr.locator('[data-act=en]').first().click();
    const en = pr.locator('[data-lang="en"]');
    await en.locator('main .ph h1').waitFor();
    eq((await en.locator('main .ph h1').innerText()).trim(), TITRES[P][1], 'anglais : titre');
    ok(!/[àéèù]/.test(await en.locator('main .ph').innerText()), 'anglais : en-tête sans français');
    if (!(await en.locator('[data-act=fr]').first().isVisible())) await en.locator('[data-act=menu]').first().click();
    await en.locator('[data-act=fr]').first().click();
    await main.locator('.ph h1').waitFor();

    // Téléphone : pas de défilement horizontal.
    await pr.setViewportSize({ width: 360, height: 800 });
    await pr.waitForTimeout(400);
    ok(await pr.evaluate(() => document.documentElement.scrollWidth <= 360), 'téléphone (360 px) : pas de défilement horizontal');

    eq(fautes.length, 0, 'aucune erreur de script ni violation de la politique de sécurité' + (fautes.length ? ' : ' + fautes.join(' | ') : ''));
    console.log(`${n} vérifications, page ${P} : tout est bon`);
  } finally {
    await navig.close();
  }
})().catch((e) => { console.error('ÉCHEC ' + e.message); process.exit(1); });

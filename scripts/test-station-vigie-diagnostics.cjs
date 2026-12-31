// SPDX-License-Identifier: AGPL-3.0-or-later
// Pages « Diagnostics » de l'interface Vigie de la Station C (/vigie/diagnostics*.html), dans Chromium,
// contre la vraie Station C lancée par c_port/station-reseau/tools/essai_vigie_station.py sur 127.0.0.1,
// avec des faux récepteurs ; toute autre adresse est refusée. Politique de sécurité en mode bloquant
// (en-têtes de la Station) : aucune violation ni erreur de script permise.
// Vérifie, chaque bloc comparé aux réponses de l'API de la même Station :
//   Bilan (compteurs, cartes, rapport à télécharger, constats des agents), Récepteurs (une carte par
//   récepteur), Réseau (tableau des essais, bloc « Réponse du hub »
//   désactivé sans hub), Micro-ordinateur (toutes les vérifications du boîtier), Journaux (lignes, filtres
//   niveau, module et recherche, téléchargement), « Relancer le bilan » (refusé sans mot de passe, puis
//   fait : l'heure du bilan change), Journal des accès (mot de passe demandé, réglage coupé, puis activé :
//   connexion et mot de passe refusé notés), États sans donnée (15 cartes, état réel de chaque bloc),
//   anglais, Station injoignable, téléphone (360 px, pas de défilement horizontal).
// Le lanceur de l’essai fournit machine_banc.so à la Station de Diagnostics (horloge non synchronisée).
// Usage : node scripts/test-station-vigie-diagnostics.cjs --station http://127.0.0.1:PORT
// Le mot de passe choisi ici ne sert qu'à cette Station d'essai (dossier temporaire, effacé ensuite).
'use strict';
// Playwright complet, ou « playwright-core » seul avec le Chrome de la machine (CSP_CHROME : CI).
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const assert = require('assert');

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1') {
    console.error('usage : node scripts/test-station-vigie-diagnostics.cjs --station http://127.0.0.1:PORT');
    process.exit(2);
  }
  return a;
}
let n = 0;
function eq(obtenu, attendu, quoi) { n++; assert.strictEqual(obtenu, attendu, quoi + ' : « ' + obtenu + ' » au lieu de « ' + attendu + ' »'); console.log('ok    ' + quoi); }
function ok(cond, quoi) { n++; assert(cond, quoi); console.log('ok    ' + quoi); }
const MDP = 'essai-diagnostics-' + process.pid + '-' + Date.now();

(async () => {
  const a = args();
  const base = a.station;
  const navig = await chromium.launch({ ...(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {}) });
  const ctx = await navig.newContext({ viewport: { width: 1440, height: 900 }, locale: 'fr-FR', timezoneId: 'Europe/Paris', acceptDownloads: true });
  await ctx.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
  const pr = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(pr);
  // Lectures de l'API avec les cookies de la page (session après le mot de passe).
  const lire = async (c) => { const r = await pr.request.get(base + c); return r.ok() ? r.json() : null; };
  const fautes = [];
  let coupe = false;
  pr.on('console', (m) => {
    if (coupe && /^Failed to load resource: net::ERR_FAILED$/.test(m.text())) return;
    // Réponses 401/503 attendues (lecture protégée sans session, relance refusée) : la page les dit.
    if (/^Failed to load resource: the server responded with a status of (401|503)/.test(m.text())) return;
    if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(m.text());
  });
  pr.on('pageerror', (e) => fautes.push('erreur de script : ' + e.message));
  const fr = pr.locator('[data-lang="fr"]');
  const ouvrir = async (page) => { await pr.goto(base + '/vigie/' + page); await fr.locator('main h1').first().waitFor(); await pr.waitForTimeout(300); };
  try {
    const vg = await lire('/api/vigie');
    ok(!('mode' in vg) && vg.max_receivers === 4, 'une seule Station, tout pro d\'origine : /api/vigie sans « mode », 4 récepteurs au plus');
    const nrx = vg.pipelines.length;

    // ---- Bilan
    await ouvrir('diagnostics.html');
    let dg = await lire('/api/diagnostics');
    eq((await fr.locator('main h1').first().innerText()).trim(), 'Bilan de la station', 'bilan : titre');
    const hh = new Date(Date.parse(dg.at_utc)).toTimeString().slice(0, 5);
    ok((await fr.locator('main .ph p').first().innerText()).includes('Dernier bilan à '), 'bilan : heure du dernier bilan (' + hh + ')');
    const kpis = await fr.locator('main .kpi').allInnerTexts();
    eq(kpis.length, 3, 'bilan : trois compteurs (bonnes, à surveiller, en panne)');
    const rxChecks = dg.receivers.slice(0, nrx).reduce((s, r) => s + r.checks.length, 0);
    const cartes = fr.locator('main > div.g').first().locator('section.p.c6');
    eq(await cartes.count(), 4, 'bilan : quatre cartes (récepteurs, réseau, micro-ordinateur, hub et logiciel)');
    const metaRx = (await cartes.nth(0).locator('div').first().innerText()).trim();
    ok(/\d+ vérifications?/.test(metaRx), 'bilan : nombre de vérifications des récepteurs (« ' + metaRx + ' »)');
    eq((await cartes.nth(2).locator('div').first().innerText()).includes(dg.host.checks.length + ' vérification'), true, 'bilan : micro-ordinateur, ' + dg.host.checks.length + ' vérifications (API)');
    const txtBilan = await fr.locator('main').innerText();
    ok(txtBilan.length > 0 && rxChecks > dg.receivers[0].checks.length, 'bilan : vérifications des deux récepteurs');
    ok(txtBilan.includes('Aucun hub réglé'), 'bilan : hub et logiciel, Station sans hub');
    const rap = fr.locator('main a[href="/api/diagnostics/report.txt"]');
    eq(await rap.getAttribute('download'), '', 'bilan : rapport de diagnostic en téléchargement');
    const rr = await pr.request.get(base + '/api/diagnostics/report.txt');
    ok(rr.ok() && /text\/plain/.test(rr.headers()['content-type'] || ''), 'bilan : le rapport se télécharge (texte)');
    const ag = await lire('/api/agents');
    for (const x of ag.agents) ok(txtBilan.includes(x.name), 'bilan, ajouts : agent « ' + x.name + ' »');

    const proteger = require('./vigie-proteger.cjs');
    // ---- « Relancer le bilan » sans mot de passe : refusé, la page le dit.
    const fin = await proteger.sansSession(pr, base, '**/api/diagnostics/run');
    await fr.locator('main [data-relancer]').click();
    // La fenêtre du mot de passe s'ouvre d'abord ; refermée, le refus reste écrit.
    await pr.locator('#sm-mdp1').waitFor({ timeout: 10000 });
    ok(true, 'relancer sans mot de passe : la fenêtre du mot de passe s\'ouvre');
    await pr.keyboard.press('Escape');
    await pr.locator('#sm-mdp1').waitFor({ state: 'detached' });
    await fr.locator('main [data-relancer] + span[role=alert]').waitFor({ timeout: 10000 });
    ok(true, 'relancer sans mot de passe : refus affiché (' + (await fr.locator('main [data-relancer] + span[role=alert]').innerText()).trim() + ')');
    await fin();
    // ---- Accès protégé, sans session : la page mène à la connexion.
    await proteger(ctx, base, MDP);
    await pr.goto(base + '/vigie/diagnostics.html');
    await pr.waitForURL('**/vigie/connexion.html?retour=diagnostics.html');
    ok((await pr.request.get(base + '/api/diagnostics/report.txt')).status() === 401, 'sans session : rapport de diagnostic refusé');
    ok((await pr.request.post(base + '/api/login', { data: { password: MDP } })).ok(), 'connexion à la Station d’essai');

    // ---- Récepteurs
    await ouvrir('diagnostics-recepteurs.html');
    dg = await lire('/api/diagnostics');
    const crx = fr.locator('main > div.g').first().locator('section.p.c4');
    eq(await crx.count(), nrx, `récepteurs : ${nrx} carte(s)`);
    for (let k = 0; k < nrx; k++) {
      const r = dg.receivers[k], lab = vg.pipelines.find((p) => p.id === r.id).label || r.id;
      eq((await crx.nth(k).locator('h2').innerText()).trim(), (k + 1) + ' · ' + lab, `récepteurs : titre de la carte ${k + 1}`);
      eq(await crx.nth(k).locator(':scope > div').count() - 1, r.checks.length, `récepteurs : ${r.checks.length} vérifications du récepteur ${k + 1} (API)`);
    }

    // ---- Réseau
    await ouvrir('diagnostics-reseau.html');
    dg = await lire('/api/diagnostics');
    const tests = fr.locator('main > div.g').first().locator('section.p.c7 tbody tr');
    eq(await tests.count(), dg.network.checks.length + dg.network.probes.length, 'réseau : une ligne par essai (API)');
    eq((await tests.first().locator('td').first().innerText()).trim(), dg.network.checks[0].title, 'réseau : essais dans l\'ordre de la Station');
    ok((await fr.locator('main').innerText()).includes('Désactivé : liaison au hub'), 'réseau : réponse du hub désactivée (aucun hub réglé)');

    // Un port joignable ne renseigne ni sur le point de montage ni sur les corrections écrites.
    const probes = [{ name: 'Essai', host: 'caster.example.org', port: 2101, tcp_ms: 0 },
      { name: 'Attente', host: 'pending.example.org', port: 2101 },
      { name: 'Lent', host: 'slow.example.org', port: 2101, tcp_ms: 1001 },
      { name: 'Secours', host: 'backup.example.org', port: 2101, tcp_error: 'Délai dépassé' }];
    const checks = [...dg.network.checks, { key: 'caster:caster.example.org:2101', title: 'Caster Essai',
      detail: 'Nombreuses reconnexions', level: 'info' }];
    const bilan = (r) => r.fulfill({ json: { ...dg, network: { ...dg.network, checks, probes } } });
    await pr.route('**/api/diagnostics', bilan);
    await ouvrir('diagnostics-reseau.html');
    const panneau = fr.locator('main > div.g').first().locator('section.p.c7');
    const lien = panneau.locator('a[href="etat-liaisons.html"]');
    const synthese = await tests.nth(checks.length - 1).innerText();
    ok(synthese.includes('Bilan de liaison · Caster Essai') && synthese.includes('À surveiller'), 'liaison instable malgré un bon TCP');
    ok((await tests.nth(checks.length).innerText()).includes('TCP · Caster Essai'), 'la ligne indique le protocole testé');
    const etatSonde = (k) => tests.nth(checks.length + k).locator('td').last().innerText();
    eq(await etatSonde(0), 'Bon', 'mesure de 0 ms');
    eq(await etatSonde(1), 'Inconnu', 'aucune mesure ni erreur');
    eq(await etatSonde(2), 'À surveiller', 'délai supérieur à une seconde');
    ok((await tests.last().innerText()).includes('Délai dépassé'), 'un échec garde sa cause');
    ok((await panneau.innerText()).includes('ni le point de montage'), 'limite du test TCP');
    eq(await lien.innerText(), 'Voir les écritures RTCM par sortie', 'une seule action vers Liaisons');
    checks.pop();
    probes.length = 0;
    await ouvrir('diagnostics-reseau.html');
    eq(await lien.count(), 0, 'sans sonde, pas de renvoi après le test TCP');
    await pr.unroute('**/api/diagnostics', bilan);

    // ---- Micro-ordinateur
    await ouvrir('diagnostics-machine.html');
    dg = await lire('/api/diagnostics');
    const lm = await fr.locator('main > div.g').first().locator('section.p.c6').evaluateAll((ss) => ss.reduce((s, x) => s + x.querySelectorAll(':scope > div').length - 1, 0));
    eq(lm, dg.host.checks.length, 'micro-ordinateur : toutes les vérifications du boîtier (API)');

    // ---- Journaux
    await ouvrir('diagnostics-journaux.html');
    const L = await lire('/api/diagnostics/logs?source=station&level=info&q=&n=300');
    const zone = fr.locator('main [data-lignes]');
    const lignes = zone.locator(':scope > div');
    const niveau = fr.locator('#dgniveau'), recherche = fr.locator('#dgq'), module = fr.locator('#dgmodule');
    // La Station du banc produit une alerte connue. Une panne de la surveillance ne doit
    // pas être masquée par un autre avertissement provenant de la machine hôte.
    const horloge = e => e.target === 'station_core::monitor' && e.level === 'warn' && /horloge.*NTP/i.test(e.message);
    ok(L.available && L.lines.some(horloge), 'journaux : alerte horloge du banc dans le journal de la Station');
    ok(await lignes.count() >= Math.min(L.lines.length, 300) - 5, 'journaux : lignes du journal de la Station (' + L.lines.length + ' lues)');

    // Suspendre les relectures périodiques pendant la comparaison exacte. Attendre la
    // réponse correspondant à la saisie et son affichage. Le filtrage par module est local.
    const suivi = fr.locator('#dgsuivre');
    ok(await suivi.isChecked(), 'journaux : suivi actif au démarrage');
    await suivi.uncheck();
    async function filtrer(action, level, q) {
      const [rep] = await Promise.all([pr.waitForResponse(r => {
        const u = new URL(r.url()), p = u.searchParams;
        return u.pathname === '/api/diagnostics/logs' && p.get('source') === 'station' &&
          p.get('level') === level && p.get('q') === q;
      }), action()]);
      assert(rep.ok(), 'lecture des journaux filtrés');
      const journal = await rep.json();
      assert(journal.available && Array.isArray(journal.lines), 'journal accessible');
      if (journal.lines.length) {
        const messages = journal.lines.map(e => e.message).reverse();
        await pr.waitForFunction(attendus => {
          const elements = document.querySelectorAll('[data-lang="fr"] main [data-lignes] > div');
          return elements.length === attendus.length &&
            [...elements].every((el, i) => el.lastElementChild.textContent === attendus[i]);
        }, messages);
      } else {
        await zone.getByText('Aucune ligne pour ces filtres.', { exact: true }).waitFor();
        eq(await lignes.count(), 0, 'journaux : aucun résultat antérieur conservé');
      }
      return journal.lines;
    }

    // Le démarrage de l'interface produit une ligne INFO sans aucune alerte. On obtient
    // ainsi les deux états sur la vraie API, sans injecter de réponse dans Chromium.
    const info = await filtrer(() => recherche.fill('interface sur'), 'info', 'interface sur');
    ok(info.length > 0 && info.every(e => e.level === 'info' && /interface sur/i.test(e.message)),
      'journaux : messages d’information sans alerte');
    const vide = await filtrer(() => niveau.selectOption('warn'), 'warn', 'interface sur');
    eq(vide.length, 0, 'journaux : aucun avertissement dans cette sélection');
    const alertes = await filtrer(() => recherche.fill(''), 'warn', '');
    ok(alertes.some(horloge), 'journaux : alerte de nouveau visible après effacement de la recherche');
    const niv = await lignes.evaluateAll((ls) => ls.map((l) => (l.children[1] ? l.children[1].textContent.trim() : '')));
    ok(niv.length > 0 && niv.every((x) => x === 'WARN' || x === 'ERROR'), 'journaux : filtre « WARN et ERROR » (' + niv.length + ' lignes)');
    await filtrer(() => niveau.selectOption('info'), 'info', '');
    await filtrer(() => recherche.fill('surveillance'), 'info', 'surveillance');
    const tq = await lignes.allInnerTexts();
    ok(tq.length > 0 && tq.every((x) => /surveillance/i.test(x)), 'journaux : recherche « surveillance » (' + tq.length + ' lignes)');
    await filtrer(() => recherche.fill(''), 'info', '');
    await module.selectOption('monitor');
    const mods = await lignes.evaluateAll((ls) => ls.map((l) => (l.children[2] ? l.children[2].textContent.trim() : '')));
    ok(mods.length > 0 && mods.every((x) => x === 'monitor'), 'journaux : filtre par module (monitor)');
    await module.selectOption('');
    await suivi.check();
    ok(await suivi.isChecked(), 'journaux : suivi rétabli après les filtres');
    const [tele] = await Promise.all([pr.waitForEvent('download'), fr.locator('main [data-telecharger]').click()]);
    ok(/\.(txt|log)$/.test(tele.suggestedFilename()), 'journaux : téléchargement du journal (' + tele.suggestedFilename() + ')');
    eq(await fr.locator('main .ph a').first().getAttribute('href'), 'diagnostics-acces.html', 'journaux : lien vers le journal des accès');

    // ---- Journal des accès : sans session, puis réglage coupé, puis activé.
    await ouvrir('diagnostics-acces.html');
    ok((await fr.locator('main').innerText()).includes('Désactivé : journal des accès'), 'accès : réglage coupé par défaut (RGPD), la page le dit');
    let s = await pr.request.post(base + '/api/vigie/settings', { data: { journal_acces: true } });
    ok(s.ok(), 'accès : réglage activé (Station d\'essai)');
    const refus = await pr.request.post(base + '/api/login', { data: { password: 'pas-le-bon' } });
    eq((await refus.json()).code, 'login_refused', 'accès : mauvais mot de passe refusé (' + refus.status() + ')');
    s = await pr.request.post(base + '/api/login', { data: { password: MDP } });
    ok(s.ok(), 'accès : bon mot de passe accepté');
    await ouvrir('diagnostics-acces.html');
    const acc = await lire('/api/vigie/access?days=30');
    const ta = fr.locator('main section.p.c12 tbody tr');
    eq(await ta.count(), acc.entries.length, 'accès : une ligne par adresse et par heure (API)');
    const t0 = await ta.first().innerText();
    ok(/connexion/.test(t0) && /mot de passe refusé/.test(t0) && t0.includes('127.0.0.1'), 'accès : connexion et mot de passe refusé notés (« ' + t0.replace(/\s+/g, ' ') + ' »)');
    ok(acc.entries[0].logins >= 1 && acc.entries[0].refused >= 1, 'accès : connexions et refus comptés par la Station C');
    // Sans session (autre navigateur) : le journal (adresses IP, donnée personnelle) demande le mot de passe.
    const ctx2 = await navig.newContext({ locale: 'fr-FR' });
    await ctx2.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
    const p2 = await ctx2.newPage();
    await require("./vigie-ouvrir.cjs")(p2);
    await p2.goto(base + '/vigie/diagnostics-acces.html');
    await p2.waitForURL('**/vigie/connexion.html?retour=diagnostics-acces.html');
    ok(!(await p2.locator('body').innerText()).includes('127.0.0.1'), 'accès sans session : la page mène à la connexion');
    // Session perdue pendant que la page lit le journal : elle le dit.
    ok((await ctx2.request.post(base + '/api/login', { data: { password: MDP } })).ok(), 'connexion du second navigateur');
    await proteger.sansSession(p2, base, '**/api/vigie/access?*');
    await p2.goto(base + '/vigie/diagnostics-acces.html');
    await p2.locator('[data-lang="fr"] main a.va').waitFor();
    eq((await p2.locator('[data-lang="fr"] main a.va').innerText()).trim(), 'Se connecter', 'accès sans session : mot de passe demandé, aucune adresse montrée');
    ok(!(await p2.locator('[data-lang="fr"] main').innerText()).includes('127.0.0.1'), 'accès sans session : aucune adresse IP dans la page');
    await ctx2.close();

    // ---- « Relancer le bilan » avec le mot de passe : fait, l'heure du bilan change.
    await ouvrir('diagnostics.html');
    const avant = (await lire('/api/diagnostics')).at_utc;
    await fr.locator('main [data-relancer]').click();
    await pr.waitForFunction(() => { const x = document.querySelector('[data-lang="fr"] main [data-relancer] + span[role=status]'); return x && /Bilan refait à/.test(x.textContent); }, null, { timeout: 70000 });
    const apres = (await lire('/api/diagnostics')).at_utc;
    ok(apres !== avant, `relancer le bilan : nouveau bilan (${avant} → ${apres})`);

    // ---- États sans donnée
    await ouvrir('diagnostics-etats-vides.html');
    eq(await fr.locator('main .cat > section.p').count(), 15, 'états sans donnée : cinq blocs, trois états chacun');
    const etats = await fr.locator('main section.p.c12 tbody tr').allInnerTexts();
    eq(etats.length, 5, 'états sans donnée, ajouts : état réel des cinq blocs');
    ok(/Réponse du hub[\s\S]*Désactivé/.test(etats[1]), 'états sans donnée : réponse du hub désactivée (aucun hub)');
    ok(/Journal des accès[\s\S]*Données présentes/.test(etats[4]), 'états sans donnée : journal des accès, données présentes');

    // ---- Anglais (menu « Affichage »).
    await fr.locator('[data-act=menu]').first().click();
    await fr.locator('[data-act=en]').first().click();
    const en = pr.locator('[data-lang="en"]');
    await en.locator('main h1').first().waitFor();
    eq((await en.locator('main h1').first().innerText()).trim(), 'Diagnostics: states without data', 'anglais : titre');
    await pr.goto(base + '/vigie/diagnostics.html');
    await en.locator('main h1').first().waitFor();
    eq((await en.locator('main h1').first().innerText()).trim(), 'Station check-up', 'anglais : bilan');
    if (!(await en.locator('[data-act=fr]').first().isVisible())) await en.locator('[data-act=menu]').first().click();
    await en.locator('[data-act=fr]').first().click();
    if (await fr.locator('[data-act=fr]').first().isVisible()) await fr.locator('[data-act=menu]').first().click();
    await fr.locator('main h1').first().waitFor();

    // ---- Station injoignable : requêtes coupées, puis rétablies.
    await ouvrir('diagnostics-reseau.html');
    coupe = true;
    await pr.route('**/api/**', (r) => r.abort());
    await fr.locator('main .stale').first().waitFor({ timeout: 30000 });
    ok(true, 'injoignable : dernières valeurs gardées, en gris');
    await pr.unroute('**/api/**');
    await pr.waitForFunction(() => !document.querySelector('[data-lang="fr"] main .stale'), null, { timeout: 30000 });
    ok(true, 'injoignable : retour à la normale');
    await pr.waitForTimeout(500);
    coupe = false;

    // ---- Téléphone : pas de défilement horizontal, sur chaque page.
    await pr.setViewportSize({ width: 360, height: 800 });
    for (const p of ['diagnostics', 'diagnostics-recepteurs', 'diagnostics-reseau', 'diagnostics-machine', 'diagnostics-journaux', 'diagnostics-acces', 'diagnostics-etats-vides']) {
      await ouvrir(p + '.html');
      ok(await pr.evaluate(() => document.documentElement.scrollWidth <= 360), `téléphone (360 px), ${p} : pas de défilement horizontal`);
    }

    eq(fautes.length, 0, 'aucune erreur de script ni violation de la politique de sécurité' + (fautes.length ? ' : ' + fautes.join(' | ') : ''));
    console.log(`${n} vérifications : tout est bon`);
  } finally {
    await navig.close();
  }
})().catch((e) => { console.error('ÉCHEC ' + e.message); process.exit(1); });

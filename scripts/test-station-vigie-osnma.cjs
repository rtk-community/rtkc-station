// SPDX-License-Identifier: AGPL-3.0-or-later
// Page « OSNMA » de l'interface Vigie de la Station C (/vigie/osnma.html), dans Chromium, contre la vraie
// Station C lancée par c_port/station-osnma/banc/osnma.py sur 127.0.0.1 (un faux récepteur envoie des
// trames fabriquées ; toute autre adresse est refusée). Politique de sécurité en mode bloquant :
// aucune violation ni erreur de script permise.
// Vérifie : lecture désactivée par défaut ; réglages modifiables (connexion obligatoire : refus sans
// session, puis enregistrement vérifié dans l'API) ; état réel (usurpation, satellite refusé, satellite
// écarté, date de la dernière lecture) ; chaque catégorie d'état (authentifié, non authentifié, échec,
// usurpation, non disponible, périmé au-delà de 300 s) sur de fausses réponses 127.0.0.1 ; délai
// refusé ; anglais ; téléphone (360 px) ; lien depuis Diagnostics › Récepteurs.
// Usage : node scripts/test-station-vigie-osnma.cjs --station http://127.0.0.1:PORT
'use strict';
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const assert = require('assert');

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1') {
    console.error('usage : node scripts/test-station-vigie-osnma.cjs --station http://127.0.0.1:PORT');
    process.exit(2);
  }
  return a;
}
let n = 0;
function eq(obtenu, attendu, quoi) { n++; assert.deepStrictEqual(obtenu, attendu, quoi + ' : « ' + JSON.stringify(obtenu) + ' »'); console.log('ok    ' + quoi); }
function ok(cond, quoi) { n++; assert(cond, quoi); console.log('ok    ' + quoi); }

(async () => {
  const a = args();
  const base = a.station;
  const navig = await chromium.launch({ ...(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME, args: ['--no-sandbox'] } : {}) });
  const ctx = await navig.newContext({ viewport: { width: 1440, height: 900 }, locale: 'fr-FR', timezoneId: 'Europe/Paris' });
  await ctx.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
  let faux = null; // fausse réponse de GET /api/osnma (127.0.0.1), null : la vraie
  await ctx.route('**/api/osnma', (r) => (faux && r.request().method() === 'GET'
    ? r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(faux) }) : r.continue()));
  const pr = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(pr);
  const fautes = [];
  pr.on('console', (m) => {
    if (/^Failed to load resource: the server responded with a status of 401/.test(m.text())) return; // refus attendu sans session
    if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(m.text());
  });
  pr.on('pageerror', (e) => fautes.push('erreur de script : ' + e.message));
  const lire = async (c) => (await fetch(base + c)).json();
  const fr = pr.locator('[data-lang="fr"]');
  const en = pr.locator('[data-lang="en"]');
  const chaine = (o) => Object.assign({ id: 'base', label: null, state: 'en_service', code: 3, age_s: 2.5, since_s: 100,
    authenticated_sats: ['E02', 'E05', 'E12'], spoofed_sats: [], time_delta_s: 0.002, alert: { active: false, reason: null },
    blocking: { enabled: false, blocked_sats: [], dropped_messages: 0, rewritten_messages: 0, dropped_satellites: 0 } }, o);
  const reponse = (c, bloquer) => ({ enabled: true, settings: { actif: true, alerte: true, delai_s: 600, bloquer: !!bloquer }, chains: [c] });
  try {
    // ---- Désactivé par défaut.
    await pr.goto(base + '/vigie/osnma.html');
    await fr.locator('main h1').waitFor();
    eq((await fr.locator('main h1').innerText()).trim(), 'Authentification Galileo (OSNMA)', 'titre de la page');
    ok((await fr.locator('main').innerText()).includes('Lecture désactivée'), 'désactivé par défaut : la page le dit');
    eq(await fr.locator('main [role=switch][aria-checked=true]').count(), 0, 'désactivé par défaut : aucun interrupteur allumé (lecture, alerte, blocage)');
    eq(await fr.locator('main [role=switch]').count(), 3, 'trois interrupteurs : lecture, alerte, blocage en option');
    ok((await fr.locator('main').innerText()).includes('Désactivé par défaut'), 'chaque réglage affiche « Désactivé par défaut »');
    ok(/Aucune commande n’est jamais envoyée au récepteur/.test(await fr.locator('main').innerText()), 'garde-fou affiché : aucune commande au récepteur');
    eq((await fr.locator('header .tabs a[aria-current=page], .tabs a.on').first().innerText()).trim().length > 0, true, 'onglet Diagnostics actif');

    const choix = await ctx.request.post(base + '/api/login/setup', { data: { password: 'motdepasse-long-essai' }, headers: { origin: base } });
    eq(choix.status(), 200, 'mot de passe choisi');
    const fin = await require('./vigie-proteger.cjs').sansSession(pr, base, '**/api/osnma/settings');
    // ---- Réglages : connexion obligatoire.
    await fr.locator('main [role=switch]').nth(0).click();
    await fr.locator('main [data-ra=enregistrer]').click();
    // La fenêtre du mot de passe s'ouvre ; refermée sans rien saisir, la page dit le refus.
    await pr.locator('#sm-dlg #sm-mdp1').waitFor();
    await pr.keyboard.press('Escape');
    await pr.locator('#sm-dlg').waitFor({ state: 'detached' });
    await fr.locator('main [role=status]').filter({ hasText: /Connectez-vous|mot de passe de la station/ }).waitFor();
    ok(true, 'enregistrer sans connexion : refusé, la page demande le mot de passe de la Station');
    await fin();
    eq(await lire('/api/osnma/settings'), { actif: false, alerte: false, delai_s: 600, bloquer: false }, 'refus : rien n\'a changé');
    const rep = await ctx.request.post(base + '/api/login', { data: { password: 'motdepasse-long-essai' }, headers: { origin: base } });
    eq(rep.status(), 200, 'connexion à la Station d’essai');

    // ---- Délai refusé.
    const delai = fr.locator('main input[data-k="o:delai_s"]');
    await delai.fill('5');
    await delai.dispatchEvent('change');
    ok((await fr.locator('main').innerText()).includes('entre 30 et 86400'), 'délai de 5 s : refusé, texte d\'aide');
    eq(await fr.locator('main [data-ra=enregistrer]').count(), 0, 'délai refusé : bouton Enregistrer désactivé');
    await fr.locator('main input[data-k="o:delai_s"]').fill('90');
    await fr.locator('main input[data-k="o:delai_s"]').dispatchEvent('change');

    // ---- Enregistrer : lecture, alerte, blocage (option) et délai.
    await fr.locator('main [role=switch]').nth(1).click();
    await fr.locator('main [role=switch]').nth(2).click();
    ok((await fr.locator('main').innerText()).includes('changements à enregistrer'), 'changements comptés avant l\'enregistrement');
    await fr.locator('main [data-ra=enregistrer]').click();
    await fr.locator('main [role=status]').filter({ hasText: 'Enregistré.' }).waitFor();
    eq(await lire('/api/osnma/settings'), { actif: true, alerte: true, delai_s: 90, bloquer: true }, 'réglages enregistrés (API)');
    const etats = (await lire('/api/journal/etats')).entries.map((e) => e.title);
    ok(etats.includes('Lecture OSNMA : réglages changés'), 'changement noté au journal des états');

    // ---- État réel, lu par la Station (le faux récepteur envoie un satellite refusé) : usurpation et blocage.
    await pr.waitForFunction(() => /Usurpation/.test(document.querySelector('[data-lang=fr]:not([hidden]) main')?.innerText || ''), null, { timeout: 40000 });
    const ligne = fr.locator('main table tbody tr').first();
    const cel = await ligne.locator('td').allInnerTexts();
    ok(/Usurpation/.test(cel[1]), 'état réel : usurpation');
    eq(cel[2].trim(), 'E02 E05 E12', 'état réel : satellites authentifiés');
    eq(cel[3].trim(), 'E07', 'état réel : satellite refusé');
    ok(/\d\d:\d\d:\d\d · il y a \d+ s/.test(cel[5]), 'état réel : date de la dernière lecture (« ' + cel[5].trim() + ' »)');
    const bloc = await pr.waitForFunction(() => /Blocage en cours[\s\S]*E07/.test(document.querySelector('[data-lang=fr]:not([hidden]) main')?.innerText || ''), null, { timeout: 40000 }).then(() => true, () => false);
    ok(bloc, 'blocage en cours : E07 écarté de la copie');
    const api = (await lire('/api/osnma')).chains[0];
    eq(api.blocking.blocked_sats, ['E07'], 'API : même satellite écarté');
    ok(/E07/.test(cel[4]) || /E07/.test((await ligne.locator('td').nth(4).innerText())), 'tableau : colonne « Écartés de la copie »');

    // ---- Chaque catégorie, sur de fausses réponses 127.0.0.1.
    const cas = [
      [chaine({}), 'Authentifié'],
      [chaine({ state: 'initialisation', code: 1, authenticated_sats: [], alert: { active: true, reason: 'non_authentifie' } }), 'Non authentifié'],
      [chaine({ state: 'echec', code: 4, authenticated_sats: [], alert: { active: true, reason: 'echec' } }), 'Échec'],
      [chaine({ spoofed_sats: ['E07'], alert: { active: true, reason: 'usurpation' } }), 'Usurpation'],
      [chaine({ state: 'non_disponible', code: null, age_s: null, authenticated_sats: null, spoofed_sats: null, time_delta_s: null }), 'Non disponible'],
      [chaine({ age_s: 400 }), 'Périmé'],
      [chaine({ state: 'perime', age_s: 45 }), 'Lecture en retard'],
      [chaine({ state: 'desactive', code: 0 }), 'Désactivé dans le récepteur']
    ];
    for (const [c, mot] of cas) {
      faux = reponse(c, true);
      await pr.reload();
      await fr.locator('main table tbody tr').first().waitFor();
      const t = (await fr.locator('main table tbody tr').first().locator('td').nth(1).innerText()).trim();
      ok(t.startsWith(mot), 'catégorie « ' + mot + ' » (« ' + t.split('\n')[0] + ' »)');
    }
    faux = reponse(chaine({ state: 'non_disponible', code: null, age_s: null, authenticated_sats: null, spoofed_sats: null }), false);
    await pr.reload();
    await fr.locator('main table tbody tr').first().waitFor();
    eq((await fr.locator('main table tbody tr').first().locator('td').nth(5).innerText()).trim(), '—', 'non disponible : pas de date de lecture inventée');
    faux = { enabled: true, settings: { actif: true, alerte: false, delai_s: 600, bloquer: false }, chains: [] };
    await pr.reload();
    await fr.locator('main h1').waitFor();
    ok((await fr.locator('main').innerText()).includes('Aucun récepteur déclaré'), 'aucune chaîne : le dit');
    faux = null;

    // ---- Anglais.
    await pr.reload();
    await fr.locator('main h1').waitFor();
    await fr.locator('[data-act=menu]').first().click();
    await fr.locator('[data-act=en]').first().click();
    await en.locator('main h1').first().waitFor();
    eq((await en.locator('main h1').first().innerText()).trim(), 'Galileo authentication (OSNMA)', 'anglais : titre');
    ok((await en.locator('main').innerText()).includes('Block the transmitted copy (option)'), 'anglais : option de blocage');
    ok(/never sent to the receiver|No command is ever sent to the receiver/.test(await en.locator('main').innerText()), 'anglais : garde-fou');

    // ---- Téléphone.
    await pr.setViewportSize({ width: 360, height: 800 });
    await pr.reload();
    await en.locator('main h1').first().waitFor();
    const large = await pr.evaluate(() => document.documentElement.scrollWidth);
    ok(large <= 360 + 1, 'téléphone (360 px) : pas de défilement horizontal de la page (largeur ' + large + ')');
    await pr.setViewportSize({ width: 1440, height: 900 });

    // ---- Lien depuis Diagnostics › Récepteurs.
    await pr.goto(base + '/vigie/diagnostics-recepteurs.html');
    await en.locator('main h1').first().waitFor();
    await en.locator('main a', { hasText: 'Open the OSNMA page' }).click();
    await pr.waitForURL('**/vigie/osnma.html');
    ok(true, 'Diagnostics › Récepteurs : lien vers la page OSNMA');
    eq(fautes, [], 'aucune violation de politique de sécurité ni erreur de script');
    console.log('page OSNMA : ' + n + ' vérifications');
  } catch (e) {
    console.error('ÉCHEC : ' + (e && e.stack || e));
    if (fautes.length) console.error('fautes de la page : ' + JSON.stringify(fautes));
    process.exitCode = 1;
  } finally {
    await navig.close();
  }
})();

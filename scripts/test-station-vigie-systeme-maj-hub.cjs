// SPDX-License-Identifier: AGPL-3.0-or-later
// Page Vigie Système › Mises à jour de la Station C avec une offre du hub, dans Chromium, contre la
// vraie Station C et le faux hub local lancés par c_port/station-reseau/tools/essai_vigie_maj_hub.py
// (127.0.0.1 seulement ; toute autre adresse est refusée). La Station attend l'accord (réglage
// « jamais ») : l'offre (version, notes) vient du hub, chaque réglage et chaque bouton (Programmer,
// Retirer l'accord, Installer) est relu par l'API de la même Station. Politique de sécurité en mode
// bloquant : aucune violation ni erreur de script permise. Anglais ; téléphone (360 px).
// Le dernier geste est « Installer » : la Station installe ensuite le faux paquet signé et s'arrête
// (code 75) ; l'essai Python le vérifie.
// Usage : node scripts/test-station-vigie-systeme-maj-hub.cjs --station http://127.0.0.1:PORT --mot-de-passe MOT
'use strict';
// Playwright complet, ou « playwright-core » seul avec le Chrome de la machine (CSP_CHROME : CI).
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const assert = require('assert');

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1' || !a['mot-de-passe']) {
    console.error('usage : node scripts/test-station-vigie-systeme-maj-hub.cjs --station http://127.0.0.1:PORT --mot-de-passe MOT');
    process.exit(2);
  }
  return a;
}
let n = 0;
function eq(obtenu, attendu, quoi) { n++; assert.strictEqual(obtenu, attendu, quoi + ' : « ' + obtenu + ' »'); console.log('ok    ' + quoi); }
function ok(cond, quoi) { n++; assert(cond, quoi); console.log('ok    ' + quoi); }

(async () => {
  const a = args();
  const base = a.station;
  const navig = await chromium.launch({ ...(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {}) });
  const ctx = await navig.newContext({ viewport: { width: 1440, height: 900 }, locale: 'fr-FR' });
  await ctx.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
  const rq = ctx.request;
  const lire = async (c) => (await rq.get(base + c)).json();
  const pr = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(pr);
  const fautes = [];
  pr.on('console', (m) => { if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(m.text()); });
  pr.on('pageerror', (e) => fautes.push('erreur de script : ' + e.message));
  const fr = pr.locator('[data-lang="fr"]');
  const main = fr.locator('main');
  const dlg = () => fr.locator('.app > .voile [role=dialog]');
  const res = () => fr.locator('.app > .voile .res h2');
  const fermer = async () => { await fr.locator('.app > .voile [data-fermer]').first().click(); await pr.waitForTimeout(300); };
  try {
    eq((await rq.post(base + '/api/login', { data: { password: a['mot-de-passe'] } })).status(), 200, 'connexion avec le mot de passe d\'essai');
    await pr.goto(base + '/vigie/systeme-maj.html');
    await main.locator('h1').first().waitFor();
    const m = await lire('/api/vigie/maj');
    eq(m.offer && m.offer.version, '9.9.9', 'offre du hub (/api/vigie/maj)');
    const carte = main.locator('section.p.c7').first();
    eq((await carte.locator('h2').innerText()).trim(), 'Version 9.9.9 disponible', 'offre : titre avec la version du hub');
    const enService = (await lire('/api/update')).version;
    ok(!!enService && (await carte.innerText()).includes('version en service ' + enService),
      'offre : la version en service reste lisible à côté de la version proposée');
    eq(await carte.locator('li').count(), 2, 'offre : notes du hub, une ligne par phrase');
    ok((await carte.innerText()).includes('En attente') && (await carte.innerText()).includes('attend votre accord'), 'offre : état « En attente », raison de la Station');
    ok(!(await carte.locator('[data-maj="installer"]').isDisabled()), 'offre : « Installer la 9.9.9 » actif');
    eq(await main.locator('#majAuto').inputValue(), 'jamais', 'réglages : « jamais » lu dans vigie.json');
    // Créneau : une heure qui n'est pas l'heure en cours (la Station est sur la même machine et le même fuseau).
    const h = new Date().getHours();
    const cr = ['01:00', '03:00', '05:00'].find((x) => Number(x.slice(0, 2)) !== h);
    await main.locator('#majCreneau').selectOption(cr);
    await pr.waitForFunction((c) => (document.querySelector('[data-lang="fr"] [data-maj="programmer"]') || {}).getAttribute &&
      document.querySelector('[data-lang="fr"] [data-maj="programmer"]').getAttribute('data-creneau') === c, cr);
    eq((await lire('/api/vigie/settings')).maj_creneau, cr, 'réglages : créneau ' + cr + ' enregistré');
    ok((await main.locator('[data-maj="programmer"]').innerText()).includes('Programmer cette nuit à ' + cr), 'bouton : « Programmer cette nuit à ' + cr + ' »');
    // Programmer : confirmation, accord programmé, relu.
    await main.locator('[data-maj="programmer"]').click();
    await dlg().waitFor();
    eq((await dlg().locator('h2').innerText()).trim(), 'Programmer la 9.9.9 à ' + cr + ' ?', 'programmer : confirmation demandée');
    await dlg().locator('[data-ok]').click();
    await res().waitFor();
    eq((await res().innerText()).trim(), 'Accord enregistré', 'programmer : accord enregistré');
    await fermer();
    let acc = (await lire('/api/vigie/maj')).prefs.maj_accord;
    ok(acc && acc.update_id === 7 && acc.creneau === cr, 'programmer : accord à ' + cr + ' pour l\'offre 7 (/api/vigie/maj)');
    await main.locator('[data-maj="annuler"]').waitFor();
    ok((await main.locator('section.p.c7').first().innerText()).includes('Installation programmée cette nuit à ' + cr), 'programmer : la page le dit');
    // Retirer l'accord.
    await main.locator('[data-maj="annuler"]').click();
    await res().waitFor();
    eq((await res().innerText()).trim(), 'Accord retiré', 'retirer l\'accord : fait');
    await fermer();
    eq((await lire('/api/vigie/maj')).prefs.maj_accord, null, 'retirer l\'accord : plus d\'accord (/api/vigie/maj)');
    // Canal : Essai reste actif au second clic, puis retour explicite au défaut.
    await main.locator('[data-canal="essai"]').click();
    await pr.waitForFunction(() => document.querySelector('[data-lang="fr"] [data-canal="essai"]').getAttribute('aria-pressed') === 'true');
    eq((await lire('/api/vigie/settings')).maj_canal, 'essai', 'canal Essai enregistré');
    await main.locator('[data-canal="essai"]').click();
    eq((await lire('/api/vigie/settings')).maj_canal, 'essai', 'second clic sur Essai sans changement');
    await main.locator('[data-canal="defaut"]').click();
    await pr.waitForFunction(() => document.querySelector('[data-lang="fr"] [data-canal="essai"]').getAttribute('aria-pressed') === 'false');
    eq(await main.locator('[data-canal="defaut"]').getAttribute('aria-pressed'), 'true', 'choix par défaut visible');
    eq((await lire('/api/vigie/settings')).maj_canal, null, 'canal : aucun choix (clic sur Par défaut)');

    // Anglais (menu « Affichage »).
    await fr.locator('[data-act=menu]').first().click();
    await fr.locator('[data-act=en]').first().click();
    const en = pr.locator('[data-lang="en"]');
    await en.locator('main .ph h1').waitFor();
    eq((await en.locator('main section.p.c7 h2').first().innerText()).trim(), 'Version 9.9.9 available', 'anglais : offre');
    ok((await en.locator('main [data-maj="installer"]').innerText()).includes('Install 9.9.9'), 'anglais : « Install 9.9.9 »');
    if (!(await en.locator('[data-act=fr]').first().isVisible())) await en.locator('[data-act=menu]').first().click();
    await en.locator('[data-act=fr]').first().click();
    await main.locator('.ph h1').waitFor();
    // Téléphone : pas de défilement horizontal.
    await pr.setViewportSize({ width: 360, height: 800 });
    await pr.waitForTimeout(400);
    ok(await pr.evaluate(() => document.documentElement.scrollWidth <= 360), 'téléphone (360 px) : pas de défilement horizontal');
    await pr.setViewportSize({ width: 1440, height: 900 });

    // Installer : confirmation, accord « maintenant » ; la Station installe au prochain passage.
    await main.locator('[data-maj="installer"]').click();
    await dlg().waitFor();
    eq((await dlg().locator('h2').innerText()).trim(), 'Installer la 9.9.9 ?', 'installer : confirmation demandée');
    ok((await dlg().innerText()).includes('vérifie la signature'), 'installer : la vérification et le retour arrière sont dits');
    await dlg().locator('[data-ok]').click();
    await res().waitFor();
    eq((await res().innerText()).trim(), 'Accord enregistré', 'installer : accord enregistré');
    acc = (await lire('/api/vigie/maj')).prefs.maj_accord;
    ok(acc && acc.update_id === 7 && acc.creneau === null, 'installer : accord « maintenant » pour l\'offre 7 (/api/vigie/maj)');
    eq(fautes.length, 0, 'aucune erreur de script ni violation de la politique de sécurité' + (fautes.length ? ' : ' + fautes.join(' | ') : ''));
    console.log(`${n} vérifications, mises à jour avec un hub : tout est bon`);
  } finally {
    await navig.close();
  }
})().catch((e) => { console.error('ÉCHEC ' + e.message); process.exit(1); });

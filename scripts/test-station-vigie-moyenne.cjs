// SPDX-License-Identifier: AGPL-3.0-or-later
// Demande de nouvelle moyenne au hub (page Vigie État › Position de la Station C, contrat
// docs/contrat-api/23-demande-moyenne.md), dans Chromium, contre la vraie Station C et le vrai hub C
// lancés par c_port/station-reseau/tools/essai_vigie_moyenne_hub.py (127.0.0.1 seulement ; toute
// autre adresse est refusée). Politique de sécurité en mode bloquant : aucune violation ni erreur de
// script permise. Phases :
//   envoyer    : bouton actif, fenêtre (motif, commentaire), envoi, résultat, carte « en attente » ;
//   refusee    : la carte montre le refus de l'opérateur du hub et son motif (--motif) ;
//   acceptee   : la carte montre l'acceptation et le numéro du levé lancé par le hub ;
//   non-reliee : bouton éteint, raison « pas reliée au hub » ;
//   sans-hub   : bouton éteint, raison « aucun hub réglé ».
// Usage : node scripts/test-station-vigie-moyenne.cjs --station http://127.0.0.1:PORT --mot-de-passe MOT --phase PHASE [--motif TEXTE]
'use strict';
// Playwright complet, ou « playwright-core » seul avec le Chrome de la machine (CSP_CHROME : CI).
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const assert = require('assert');

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1' || !a['mot-de-passe'] || !a.phase) {
    console.error('usage : node scripts/test-station-vigie-moyenne.cjs --station http://127.0.0.1:PORT --mot-de-passe MOT --phase PHASE [--motif TEXTE]');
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
  const bouton = main.locator('[data-moyenne]');
  const carte = main.locator('section.p', { has: pr.locator('h2', { hasText: 'Nouvelle moyenne demandée au hub' }) });
  const dlg = () => fr.locator('.app > .voile [role=dialog]');
  const attendreCarte = async (texte, quoi) => {
    // La page se redessine toutes les 10 s ; la Station relit le hub au plus toutes les 20 s.
    await pr.waitForFunction((t) => {
      const c = [...document.querySelectorAll('[data-lang="fr"] main section.p')].find((s) => /Nouvelle moyenne demandée au hub/.test(s.textContent));
      return c && c.textContent.includes(t);
    }, texte, { timeout: 75000 });
    ok(true, quoi);
  };
  try {
    eq((await rq.post(base + '/api/login', { data: { password: a['mot-de-passe'] } })).status(), 200, 'connexion avec le mot de passe d\'essai');
    await pr.goto(base + '/vigie/etat-position.html');
    await bouton.waitFor();
    eq((await bouton.innerText()).trim(), 'Demander une nouvelle moyenne au hub', 'bouton de la maquette présent');
    if (a.phase === 'envoyer') {
      await pr.waitForFunction(() => { const b = document.querySelector('[data-lang="fr"] main [data-moyenne]'); return b && !b.disabled; }, null, { timeout: 30000 });
      ok(!(await bouton.isDisabled()), 'hub relié : bouton actif');
      ok((await carte.innerText()).includes('Aucune demande connue'), 'carte : aucune demande connue au départ');
      await bouton.click();
      await dlg().waitFor();
      eq((await dlg().locator('h2').innerText()).trim(), 'Demander une nouvelle moyenne au hub', 'fenêtre : titre');
      ok((await dlg().innerText()).includes('Rien n\'est lancé sans l\'accord d\'un opérateur du hub'), 'fenêtre : rien sans l\'accord de l\'opérateur');
      eq(await dlg().locator('#moy-motif option').count(), 4, 'fenêtre : quatre motifs');
      eq(await dlg().locator('#moy-mot').getAttribute('maxlength'), '280', 'fenêtre : commentaire de 280 caractères au plus');
      await dlg().locator('#moy-motif').selectOption('antenna_replaced');
      await dlg().locator('#moy-mot').fill('antenne neuve, même mât');
      // La page se redessine pendant la saisie : motif et commentaire restent.
      await pr.waitForTimeout(11000);
      eq(await dlg().locator('#moy-motif').inputValue(), 'antenna_replaced', 'saisie gardée au redessin : motif');
      eq(await dlg().locator('#moy-mot').inputValue(), 'antenne neuve, même mât', 'saisie gardée au redessin : commentaire');
      await dlg().locator('[data-confirmer]').click();
      await fr.locator('.app > .voile .res h2').waitFor({ timeout: 30000 });
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Demande envoyée au hub', 'résultat : demande envoyée au hub');
      ok((await fr.locator('.app > .voile .res').innerText()).includes('attend maintenant l\'accord d\'un opérateur du hub'), 'résultat : en attente de l\'opérateur');
      await fr.locator('.app > .voile [data-fermer]').first().click();
      await attendreCarte('En attente de l\'opérateur du hub', 'carte : en attente de l\'opérateur du hub');
      const t = await carte.innerText();
      ok(t.includes('Antenne changée') && t.includes('antenne neuve, même mât'), 'carte : motif et commentaire');
      const m = await lire('/api/vigie/hub/moyenne');
      ok(m.links[0].request && m.links[0].request.state === 'pending' && m.links[0].request.reason === 'antenna_replaced', 'API : demande en attente (/api/vigie/hub/moyenne)');
    } else if (a.phase === 'refusee') {
      await attendreCarte('Refusée par l\'opérateur du hub', 'carte : refusée par l\'opérateur du hub');
      ok((await carte.innerText()).includes(a.motif), 'carte : motif du refus écrit par l\'opérateur');
    } else if (a.phase === 'acceptee') {
      await attendreCarte('Acceptée : le hub a lancé le levé de 24 h', 'carte : acceptée, levé lancé');
      ok(/Levé du hub\s*n° \d+/.test(await carte.innerText()), 'carte : numéro du levé du hub');
    } else if (a.phase === 'non-reliee' || a.phase === 'sans-hub') {
      const raison = a.phase === 'sans-hub' ? 'aucun hub n\'est réglé pour ce récepteur' : 'la Station n\'est pas reliée au hub';
      ok(await bouton.isDisabled(), 'bouton éteint');
      ok(((await bouton.getAttribute('title')) || '').includes(raison), 'bouton : raison au survol');
      ok((await carte.innerText()).includes(raison), 'carte : raison écrite');
      await bouton.click({ force: true });
      await pr.waitForTimeout(300);
      eq(await dlg().count(), 0, 'clic sur le bouton éteint : aucune fenêtre');
    } else {
      throw new Error('phase inconnue : ' + a.phase);
    }
    eq(fautes.length, 0, 'aucune violation de la politique de sécurité ni erreur de script' + (fautes.length ? ' : ' + fautes.join(' | ') : ''));
    console.log(`page Position, demande de nouvelle moyenne (${a.phase}) : ${n} vérifications, toutes bonnes`);
  } catch (e) {
    console.error('ÉCHEC : ' + e.message);
    process.exitCode = 1;
  } finally {
    await navig.close();
  }
})();

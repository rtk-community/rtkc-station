// SPDX-License-Identifier: AGPL-3.0-or-later
// Fonctions de l'ancienne page (Rust) liées au hub, dans la Vigie de la Station C, et petits défauts des
// réglages ; dans Chromium, contre la vraie Station C et le faux hub local lancés par
// c_port/station-reseau/tools/essai_vigie_hub.py (127.0.0.1 seulement ; toute autre adresse est
// refusée). Politique de sécurité en mode bloquant : aucune violation ni erreur de script permise.
// Chaque bouton est relié à son action par identifiant : l'essai clique un bouton qui n'est pas le
// premier de sa liste et vérifie que c'est bien son action qui part (requête relue).
// Étapes (--etape) : position, position-apres, liaisons, liaisons-apres, reglages, chaines.
// Usage : node scripts/test-station-vigie-hub.cjs --station http://127.0.0.1:PORT --mot-de-passe MOT --etape E [--captures DOSSIER]
'use strict';
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const assert = require('assert');
const path = require('path');

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1' || !a['mot-de-passe'] || !a.etape) {
    console.error('usage : node scripts/test-station-vigie-hub.cjs --station http://127.0.0.1:PORT --mot-de-passe MOT --etape E [--captures DOSSIER --prefixe avant|apres]');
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
  const navig = await chromium.launch({ ...(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {}) });
  const ctx = await navig.newContext({ viewport: { width: 1440, height: 1000 }, locale: 'fr-FR' });
  await ctx.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
  const rq = ctx.request;
  const pr = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(pr);
  const fautes = [];
  pr.on('console', (m) => { if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(m.text()); });
  pr.on('pageerror', (e) => fautes.push('erreur de script : ' + e.message));
  // Écritures envoyées par la page : méthode, chemin, corps.
  const ecrits = [];
  const lus = [];
  pr.on('request', (r) => {
    const u = new URL(r.url());
    if (r.method() !== 'GET') ecrits.push({ m: r.method(), p: u.pathname, corps: r.postData() ? JSON.parse(r.postData()) : null });
    else lus.push(u.pathname + u.search);
  });
  const fr = pr.locator('[data-lang="fr"]');
  const main = fr.locator('main');
  const dlg = () => fr.locator('.app > .voile [role=dialog]');
  const capture = async (nom) => { if (a.captures) await pr.screenshot({ path: path.join(a.captures, (a.prefixe || 'apres') + '-' + nom + '.png'), fullPage: true }); };
  const ecritsVers = (p) => ecrits.filter((x) => x.p === p);
  const attendreStation = async () => { for (let k = 0; k < 120; k++) { try { if ((await rq.get(base + '/api/status')).status() === 200) return; } catch { /* relance */ } await pr.waitForTimeout(500); } throw new Error('Station absente'); };
  try {
    await attendreStation();
    eq((await rq.post(base + '/api/login', { data: { password: a['mot-de-passe'] } })).status(), 200, 'connexion avec le mot de passe d\'essai');

    if (a.etape === 'position') {
      await pr.goto(base + '/vigie/etat-position.html#r1');
      await main.locator('[data-corriger]').waitFor({ timeout: 30000 });
      const txt = await main.innerText();
      ok(!/Station › Hub/.test(await fr.innerText()), 'plus aucun renvoi vers « Réglages › Station › Hub »');
      ok(txt.includes('Le hub suggère de corriger la position déclarée de est +0,012 m, nord −0,004 m, haut +0,021 m. d\'après les lignes de base avec les stations voisines.'),
        'suggestion du hub : écart en mètres et son origine, comme l\'ancienne page');
      eq(await main.locator('[data-corriger]').getAttribute('data-corriger'), 'mosaic-x5', 'bouton lié à sa chaîne (data-corriger)');
      eq((await main.locator('[data-corriger]').innerText()).trim(), 'Appliquer la correction', 'bouton « Appliquer la correction »');
      await capture('position-correction');
      await main.locator('[data-corriger]').click();
      await dlg().waitFor();
      eq((await dlg().locator('h2').innerText()).trim(), 'Appliquer la correction ?', 'confirmation demandée');
      ok((await dlg().innerText()).includes('Ajouter est +0,012 m, nord −0,004 m, haut +0,021 m à la coordonnée déclarée de la base mosaic-x5, le déclarer au hub et redémarrer la station ?'),
        'confirmation : même question que l\'ancienne page');
      await capture('position-confirmation');
      await dlg().locator('[data-fermer]').click();
      await pr.waitForTimeout(500);
      eq(await dlg().count(), 0, '« Annuler » ferme la fenêtre');
      eq(ecritsVers('/api/correction/apply').length, 0, '« Annuler » : rien n\'est envoyé');
      await main.locator('[data-corriger]').click();
      await dlg().locator('[data-corr-oui]').click();
      await fr.locator('.app > .voile .res h2').waitFor({ timeout: 30000 });
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Correction appliquée', 'résultat : correction appliquée');
      ok((await fr.locator('.app > .voile').innerText()).includes('déclaration n° 17'), 'résultat : numéro de déclaration du hub');
      const env = ecritsVers('/api/correction/apply');
      eq(env.length, 1, 'une seule requête POST /api/correction/apply');
      eq(env[0].corps, { pipeline: 'mosaic-x5', delta_enu_m: [0.012, -0.004, 0.021] }, 'corps : la chaîne et l\'écart suggéré par le hub');
      await capture('position-resultat');
      await fr.locator('.app > .voile [data-fermer]').click();
      // Récepteur sans hub : le renvoi mène à une vraie page (après la relance de la Station).
      for (let k = 0; k < 40; k++) { let up = true; try { up = (await rq.get(base + '/api/status')).status() === 200; } catch { up = false; } if (!up) break; await pr.waitForTimeout(250); }
      await attendreStation();
      eq((await rq.post(base + '/api/login', { data: { password: a['mot-de-passe'] } })).status(), 200, 'connexion après la relance');
      await pr.goto(base + '/vigie/etat-position.html');
      await main.locator('[data-rx="1"]').click();
      await pr.waitForTimeout(1500);
      ok((await main.innerText()).includes('(Réglages › Appairage)'), 'récepteur sans hub : la demande de moyenne renvoie à Réglages › Appairage');
      const lien = main.locator('a[href$="reglages-appairage.html"]');
      ok(await lien.count() >= 1, 'récepteur sans hub : lien vers Réglages › Appairage');
      eq((await lien.first().innerText()).trim(), 'Relier au hub (Réglages › Appairage)', 'lien : « Relier au hub (Réglages › Appairage) »');
      eq((await rq.get(new URL(await lien.first().getAttribute('href'), pr.url()).href)).status(), 200, 'lien : la page existe');
      eq(await main.locator('[data-corriger]').count(), 0, 'récepteur sans hub : pas de bouton de correction');
      await capture('position-sans-hub');
    }

    if (a.etape === 'position-apres') {
      await pr.goto(base + '/vigie/etat-position.html#r1');
      await main.getByText('Correction appliquée le', { exact: false }).waitFor({ timeout: 30000 });
      ok((await main.innerText()).includes('l\'ancienne configuration est gardée dans'), 'après la relance : « Correction appliquée le … », copie gardée');
      eq(await main.locator('[data-corriger]').count(), 0, 'après la relance : plus de bouton (le hub refait son contrôle)');
      await capture('position-appliquee');
    }

    if (a.etape === 'liaisons') {
      await pr.goto(base + '/vigie/etat-liaisons.html');
      await main.getByText('Conseils du hub sur le flux').waitFor({ timeout: 30000 });
      const boutons = main.locator('[data-conseil]');
      eq(await boutons.count(), 2, 'deux conseils avec un réglage proposé : deux boutons « Appliquer »');
      eq(await boutons.nth(0).getAttribute('data-code'), 'msm_doublon', 'premier bouton lié au conseil msm_doublon');
      eq(await boutons.nth(1).getAttribute('data-code'), 'glo', 'second bouton lié au conseil glo');
      ok((await main.innerText()).includes('Cadence des éphémérides lente'), 'conseil sans réglage : affiché, sans bouton');
      ok((await main.innerText()).includes('Conseil : Ne garder que les MSM7.'), 'conseil : action conseillée par le hub');
      await capture('liaisons-conseils');
      // Liaison par identifiant : le second bouton ouvre le second conseil, pas le premier.
      await boutons.nth(1).click();
      await dlg().waitFor();
      const t2 = await dlg().innerText();
      ok(t2.includes('1230') && !t2.includes('1077'), 'second bouton : c\'est le conseil GLONASS (1230) qui est proposé');
      await dlg().locator('[data-fermer]').click();
      await pr.waitForTimeout(400);
      eq(ecritsVers('/api/advice/apply').length, 0, '« Annuler » : rien n\'est envoyé');
      // Échanges avec le hub.
      await main.locator('[data-echanges] summary').click();
      await main.locator('[data-echange]').first().waitFor({ timeout: 15000 });
      ok(lus.some((x) => x.startsWith('/api/hub/exchanges')), 'volet ouvert : GET /api/hub/exchanges');
      ok((await main.locator('[data-echanges]').innerText()).includes('GET /api/v1/station/status'), 'échanges : requêtes de la Station au hub');
      const exp = main.locator('[data-echanges] a[download]');
      eq(await exp.getAttribute('download'), 'echanges-hub.json', 'export JSON : nom du fichier');
      const ej = await (await rq.get(new URL(await exp.getAttribute('href'), pr.url()).href)).json();
      ok(Array.isArray(ej.exchanges) && ej.exchanges.length > 0, 'export JSON : la liste des échanges');
      ok(!JSON.stringify(ej).includes('st1.essai.local'), 'export JSON : jamais le jeton');
      await main.locator('[data-echange]').first().click();
      await main.locator('[data-echanges] pre').first().waitFor();
      ok(true, 'clic sur une ligne : le détail s\'ouvre');
      await capture('liaisons-echanges');
      await main.locator('[data-echange]').first().click();
      await pr.waitForTimeout(400);
      eq(await main.locator('[data-echanges] pre').count(), 0, 'second clic : le détail se referme');
      // Premier conseil : appliqué.
      await main.locator('[data-conseil][data-code="msm_doublon"]').click();
      await dlg().waitFor();
      ok((await dlg().innerText()).includes('Réglage proposé : retirer 1077, 1087 de la sortie vers ESSAI0.'), 'premier bouton : conseil msm_doublon proposé');
      ok((await dlg().innerText()).includes('Réécrire station.toml (copie gardée) et redémarrer la station ?'), 'confirmation : même question que l\'ancienne page');
      await dlg().locator('[data-conseil-oui]').click();
      await fr.locator('.app > .voile .res h2').waitFor({ timeout: 30000 });
      eq((await fr.locator('.app > .voile .res h2').innerText()).trim(), 'Conseil appliqué', 'résultat : conseil appliqué');
      const env = ecritsVers('/api/advice/apply');
      eq(env.length, 1, 'une seule requête POST /api/advice/apply');
      eq(env[0].corps, { pipeline: 'mosaic-x5', finding: 'msm_doublon', patch: { op: 'drop_types', types: [1077, 1087] } }, 'corps : la chaîne, le conseil cliqué et son réglage');
      await capture('liaisons-resultat');
    }

    if (a.etape === 'liaisons-apres') {
      await pr.goto(base + '/vigie/etat-liaisons.html');
      await main.getByText('Appliqué le', { exact: false }).waitFor({ timeout: 30000 });
      eq(await main.locator('[data-conseil]').count(), 1, 'après la relance : un seul bouton, celui du conseil glo');
      eq(await main.locator('[data-conseil]').getAttribute('data-code'), 'glo', 'le bouton restant est celui de glo');
    }

    if (a.etape === 'reglages') {
      await pr.goto(base + '/vigie/reglages-avance.html');
      await main.locator('[data-ssr-panneau]').waitFor({ timeout: 30000 });
      await pr.waitForTimeout(1000);
      ok(lus.some((x) => x === '/api/settings/ssr-check?pipeline=mosaic-x5'), 'SSR : vérification du flux de B (GET /api/settings/ssr-check)');
      const p = main.locator('[data-ssr-panneau]');
      eq(await p.getAttribute('data-ssr-panneau'), 'pret', 'SSR : état « Prêt » (récepteurs compatibles, antenne, liaison)');
      ok((await p.innerText()).includes('Tout est prêt : « Activer » range les flux, mosaic-x5 pour le hub, um982 pour Centipède.'), 'SSR : même phrase que l\'ancienne page');
      const ss = ecritsVers('/api/settings/ssr-state');
      ok(ss.length === 1 && ss[0].corps.level === 'info' && ss[0].corps.in_service === false, 'SSR : changement d\'état noté au journal (POST /api/settings/ssr-state)');
      await capture('avance-ssr');
      await p.locator('[data-ssr="modele"]').click();
      await pr.waitForTimeout(500);
      const fm = main.locator('[data-form="modele"]');
      eq(await fm.locator('[data-f="model"]').inputValue(), 'ssr', '« Activer » : modèle du site prérempli (base SSR)');
      eq(await fm.locator('[data-f="a"]').inputValue(), 'um982', '« Activer » : A = um982');
      eq(await fm.locator('[data-f="b"]').inputValue(), 'mosaic-x5', '« Activer » : B = mosaic-x5');
      eq(ecrits.filter((x) => /settings\/apply/.test(x.p)).length, 0, '« Activer » : rien n\'est envoyé avant « Mettre en place »');
      // Interrupteur coupé : le clic ouvre le choix des récepteurs ; il reste « coupé » tant que
      // « Activer » n'a rien envoyé (rien n'est annoncé en marche avant l'accord de la Station).
      await pr.goto(base + '/vigie/reglages-avance.html');
      const sw = main.locator('[role=switch][data-ra="chaines"]');
      await sw.waitFor();
      eq(await sw.getAttribute('aria-checked'), 'false', 'interrupteur « Secours et complément » : coupé');
      // Position relevée à l'instant du clic : pour viser le bouton, Playwright peut faire défiler la
      // page lui-même avant de cliquer. Seul un saut fait par la page compte ici.
      await pr.evaluate(() => addEventListener('click', () => { window.yClic = window.scrollY; }, { capture: true, once: true }));
      await sw.click();
      const y0 = await pr.evaluate(() => window.yClic);
      await pr.waitForTimeout(300);
      eq(await main.locator('[role=switch][data-ra="chaines"]').getAttribute('aria-checked'), 'false', 'clic : l\'interrupteur reste coupé avant « Activer »');
      ok(await main.locator('[data-form="chaines-choix"]').isVisible(), 'clic : le choix des récepteurs s\'ouvre sur place');
      ok(Math.abs((await pr.evaluate(() => window.scrollY)) - y0) < 200, 'clic : la page ne saute pas ailleurs');
      eq(await main.locator('[data-form="chaines-choix"] [data-f="a"]').inputValue(), '', 'aucun récepteur choisi d\'office');
      await capture('avance-interrupteur');
      await main.locator('[data-ra="chaines-annuler"]').click();
      await pr.waitForTimeout(300);
      eq(await main.locator('[role=switch][data-ra="chaines"]').getAttribute('aria-checked'), 'false', '« Annuler » : l\'interrupteur reste coupé');
      eq(await main.locator('[data-form="chaines-choix"]').count(), 0, '« Annuler » : le choix se referme');
      await main.locator('[role=switch][data-ra="chaines"]').click();
      await main.locator('[data-form="chaines-choix"] [data-ra="chaines-activer"]').click();
      ok((await main.innerText()).includes('Choisissez deux récepteurs différents.'), '« Activer » sans choix : refusé avec la raison');
      eq(ecrits.filter((x) => /settings\/apply/.test(x.p)).length, 0, '« Activer » sans choix : rien n\'est envoyé');
      const choix = main.locator('[data-form="chaines-choix"]');
      await choix.locator('[data-f="a"]').selectOption('um982');
      await choix.locator('[data-f="b"]').selectOption('mosaic-x5');
      ok(await choix.locator('[data-f="relais"]').isChecked() && !(await choix.locator('[data-f="complete"]').isChecked()), 'choix : relais coché, complément à cocher soi-même');
      // Complément sans groupe d'antenne commun : la Station refuse, la raison est montrée sur place.
      await choix.locator('[data-f="complete"]').check();
      await choix.locator('[data-ra="chaines-activer"]').click();
      await pr.waitForTimeout(300);
      ok((await main.locator('[data-form="chaines-choix"]').innerText()).includes('donnez d\'abord à um982 et mosaic-x5 le même groupe d\'antenne'), 'complément sans même groupe d\'antenne : la raison est dite sous l\'interrupteur');
      eq(ecrits.filter((x) => /settings\/apply/.test(x.p)).length, 0, 'complément sans même groupe d\'antenne : rien n\'est envoyé');
      let rep;
      await capture('avance-interrupteur-refus');
      const choix2 = main.locator('[data-form="chaines-choix"]');
      eq([await choix2.locator('[data-f="a"]').inputValue(), await choix2.locator('[data-f="b"]').inputValue()], ['um982', 'mosaic-x5'], 'refus : le choix des récepteurs est gardé');
      await choix2.locator('[data-f="complete"]').uncheck();
      rep = pr.waitForResponse((r) => /\/api\/settings\/apply$/.test(r.url()));
      await choix2.locator('[data-ra="chaines-activer"]').click();
      const st0 = (await rep).status();
      ok(st0 >= 200 && st0 < 300, '« Activer » (relais seul) : réglage enregistré par la Station (' + st0 + ')');
      const c = ecrits.filter((x) => x.p === '/api/settings/apply').pop().corps;
      eq(c, { change: { op: 'secours_set', pipeline: 'um982', from: ['mosaic-x5'] } }, '« Activer » : um982 relayé par mosaic-x5, choisi à la main');
    }

    if (a.etape === 'chaines') {
      await pr.goto(base + '/vigie/reglages-r2.html');
      await main.locator('[data-form="chaines"]').waitFor({ timeout: 30000 });
      const etat = async () => (await main.locator('.ph').innerText());
      // En haut de page, seule une modification en attente est signalée (aucune mention permanente).
      const rienEnAttente = async () => { const x = await etat(); return x.trim().length > 0 && !/non enregistré/.test(x); };
      ok(await rienEnAttente(), 'récepteur 2 : aucun changement en attente');
      const f = main.locator('[data-form="chaines"]');
      const um = ((await (await rq.get(base + '/api/settings')).json()).pipelines || []).find((q) => q.id === 'um982') || {};
      eq(await f.locator('input[data-f="secours:mosaic-x5"]').isChecked(), (um.secours || []).includes('mosaic-x5'), 'formulaire chaînes : case « secours » telle que réglée (/api/settings)');
      await f.locator('[data-ra="chaines"]').click();
      await pr.waitForTimeout(800);
      eq(ecrits.filter((x) => /settings\/apply/.test(x.p)).length, 0, '« Enregistrer » sans changement : rien n\'est envoyé');
      ok((await main.innerText()).includes('Rien à enregistrer : aucun changement, la station n\'est pas redémarrée.'), '« Enregistrer » sans changement : la page le dit');
      await capture('reglages-chaines-sans-changement');
      const baud = main.locator('select[data-k="um982:baud"]');
      await baud.selectOption('9600');
      await pr.waitForTimeout(300);
      ok((await etat()).includes('1 changement non enregistré'), 'vitesse changée : 1 changement non enregistré');
      await main.locator('select[data-k="um982:baud"]').selectOption('115200');
      await pr.waitForTimeout(300);
      ok(await rienEnAttente(), 'vitesse remise à sa valeur : aucun changement');
      await main.locator('select[data-k="um982:baud"]').selectOption('115200');
      await pr.waitForTimeout(300);
      ok(await rienEnAttente(), 'même vitesse rechoisie : aucun changement');
      await capture('reglages-meme-valeur');
    }

    eq(fautes, [], 'aucune erreur de script ni violation de la politique de sécurité');
    console.log(`${n} vérifications, étape ${a.etape} : tout est bon`);
  } catch (e) {
    console.error('ÉCHEC ' + (e && e.message ? e.message : e));
    if (fautes.length) console.error('console : ' + fautes.join(' | '));
    await capture('echec-' + a.etape).catch(() => {});
    process.exitCode = 1;
  } finally {
    await navig.close();
  }
})();

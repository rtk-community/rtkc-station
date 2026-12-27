// SPDX-License-Identifier: AGPL-3.0-or-later
// Durée de conservation des enregistrements (pages « Disques et données » et « Récepteur N »), dans Chromium.
// Les pages sont lues dans leur dossier et toutes les réponses de la Station sont simulées : aucune Station,
// aucun réseau, aucun fichier supprimé. Vérifie : une durée par récepteur ; seuls les champs changés partent ;
// une durée raccourcie se confirme d'abord ; rien ne part si les réglages ont changé entre-temps.
// Lancé par « make test-station-reseau ».
// Usage : node scripts/test-station-vigie-conservation.cjs --vigie c_port/station-reseau/vigie --pages PAGES.JS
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

const jour = (il_y_a) => new Date(Date.now() - il_y_a * 86400000).toISOString().slice(0, 10).replace(/-/g, '');
const rinex = (index, dir, keep_days, plus) => ({ kind: 'rinex', index, dir, keep_days, enabled: true, version: '3.04', period: 'hourly',
  interval_s: 30, gzip: false, hatanaka: true, marker: 'ESSAI', push: 'depot:' + dir, label: 'rinex ' + dir, ...plus });
const rtcm = (index, dir, keep_days, plus) => ({ kind: 'file', index, dir, keep_days, enabled: true, label: 'fichiers ' + dir, ...plus });

// Station simulée : trois récepteurs aux durées différentes, le troisième avec un enregistrement suspendu.
function station() {
  const entree = (k) => [{ kind: 'serial', device: '/dev/ttyACM' + k, baud: 115200, label: 'série' }];
  const s = { envois: [], lus: [], retard: 0, refuser: null, coupures: 0, journaux: 30, pipelines: [
    { id: 'toit', inputs: entree(0), station: {}, outputs: [rinex(0, 'r-toit', 7), rtcm(1, 'f-toit', 14)] },
    { id: 'mat', inputs: entree(1), station: {}, outputs: [rinex(0, 'r-mat', 90)] },
    { id: 'banc', inputs: entree(2), station: {}, outputs: [rinex(0, 'r-banc', 60, { enabled: false })] }] };
  s.lire = (chemin) => {
    const noms = { toit: 'Toit nord', mat: 'Mât sud', banc: 'Banc' };
    if (chemin === '/api/vigie') return { pipelines: s.pipelines.map((q) => ({ id: q.id, label: noms[q.id] })), max_receivers: 4 };
    if (chemin === '/api/status') return { name: 'Essai', pipelines: s.pipelines.map((q) => ({ id: q.id, outputs: [] })) };
    if (chemin === '/api/login') return { configured: true, logged_in: true };
    if (chemin === '/api/settings') return { pipelines: s.pipelines, copies: [], journal: [], ports: [] };
    if (chemin === '/api/vigie/settings') return { journaux_jours: s.journaux };
    if (chemin === '/api/records') {
      const d = [1, 30, 80].map((j) => ({ day: jour(j), size: 2000000, files: [] }));
      return { partial: false, recordings: s.pipelines.flatMap((q) => q.outputs.map((o) => ({ pipeline: q.id, index: o.index,
        kind: o.kind === 'rinex' ? 'rinex' : 'rtcm', keep_days: o.keep_days, dir: o.dir, size: 6000000, days: d, unavailable: false }))) };
    }
    return {};
  };
  // null : refusé par la Station (récepteur choisi par « refuser »).
  s.ecrire = (chemin, corps) => {
    s.envois.push([chemin, corps]);
    const c = corps.change;
    if (c && c.pipeline === s.refuser) return null;
    if (chemin === '/api/vigie/settings') { s.journaux = corps.journaux_jours; return {}; }
    s.pipelines.find((q) => q.id === c.pipeline).outputs.find((o) => o.index === c.index).keep_days = c.keep_days;
    s.coupures = 1; // la Station redémarre : une lecture d'état refusée, puis elle revient
    return { applied: true, what: 'essai', restart_in_s: 1 };
  };
  return s;
}

async function ouvrir(nav, s, page, langue) {
  const ctx = await nav.newContext({ viewport: { width: 1280, height: 900 }, locale: langue });
  await ctx.addInitScript((l) => localStorage.setItem('rtkc.lang', l), langue);
  const pr = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(pr);
  pr.setDefaultTimeout(15000);
  pr.on('pageerror', (e) => eq(e.message, null, page + ' : erreur de script'));
  await ctx.route('**/*', async (r) => {
    const q = r.request(), u = new URL(q.url());
    if (u.origin !== BASE) return r.abort();
    if (u.pathname.startsWith('/api/')) {
      if (q.method() !== 'GET') {
        const rep = s.ecrire(u.pathname, q.postDataJSON());
        return rep ? r.fulfill({ json: rep }) : r.fulfill({ status: 422, json: { error: 'essai', message: 'refus simulé' } });
      }
      if (u.pathname === '/api/status' && s.coupures > 0) { s.coupures--; return r.fulfill({ status: 503, json: {} }); }
      s.lus.push(u.pathname);
      if (s.porte && u.pathname === '/api/records') await s.porte;
      if (s.retard && /^\/api\/(settings|records)$/.test(u.pathname)) await new Promise((f) => setTimeout(f, s.retard));
      return r.fulfill({ json: s.lire(u.pathname) });
    }
    const nom = path.basename(u.pathname), f = nom === 'pages.js' ? PAGES : path.join(VIGIE, nom);
    return fs.existsSync(f) ? r.fulfill({ path: f }) : r.fulfill({ status: 404, body: '' });
  });
  await pr.goto(BASE + '/vigie/' + page);
  const bloc = pr.locator('[data-lang="' + langue + '"]');
  await bloc.locator('main').waitFor();
  return { ctx, bloc, main: bloc.locator('main') };
}

const FEN = '.voile';
const valeurs = (main) => main.locator('[data-rinex]').evaluateAll((l) => l.map((x) => [
  document.querySelector('label[for="' + x.id + '"]').textContent.trim(), x.value]));
const champ = (main, pipeline, index) => main.locator('[data-pipeline="' + pipeline + '"][data-index="' + index + '"]');
// Fenêtre de résultat, une fois tout envoyé (jamais la fenêtre d'attente, qui n'a pas de bouton).
async function resultat(bloc) {
  const f = bloc.locator(FEN).filter({ has: bloc.page().locator('.res') }).filter({ has: bloc.page().locator('[data-fermer]') });
  await f.waitFor();
  const texte = await f.innerText();
  await f.locator('[data-fermer]').click();
  return texte;
}

async function disques(nav) {
  const s = station(), { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', 'fr');
  const enregistrer = () => main.locator('[data-enregistrer]').click(), q = bloc.locator(FEN);
  eq(await valeurs(main), [['1 · Toit nord · Fichiers RINEX (jours)', '7'], ['2 · Mât sud · Fichiers RINEX (jours)', '90'],
    ['3 · Banc · Fichiers RINEX (jours) · suspendu', '60'], ['1 · Toit nord · RTCM brut (jours)', '14']], 'disques : une durée par récepteur');

  // Journaux seuls changés : aucun enregistrement n'est touché.
  await main.locator('#garderJournaux').fill('60');
  await enregistrer();
  await resultat(bloc);
  eq(s.envois, [['/api/vigie/settings', { journaux_jours: 60 }]], 'journaux seuls changés : seuls les journaux partent');
  eq(s.pipelines.map((x) => x.outputs[0].keep_days), [7, 90, 60], 'journaux seuls changés : la durée de chaque récepteur reste');
  if (echecs) { await ctx.close(); return; } // page d'avant la correction : la suite n'a pas de champ par récepteur

  // Page relue après chaque enregistrement : sans cela, sur une machine lente, la suite part des anciennes valeurs.
  const relue = (sel, v) => bloc.page().waitForFunction(([a, b]) => document.querySelector(a).defaultValue === b, [sel, v]);
  await relue('#garderJournaux', '60');

  // Durée raccourcie : dite avec le récepteur et la quantité, annulable, puis envoyée pour lui seul.
  s.envois = [];
  await champ(main, 'mat', 0).fill('20');
  await enregistrer();
  await q.locator('[data-ok]').waitFor();
  const dit = await q.innerText();
  ok(dit.includes('2 · Mât sud') && dit.includes('90 → 20 jours') && dit.includes('2 jours de fichiers à supprimer (4 Mo)'), 'durée raccourcie : récepteur, durées et quantité annoncés');
  ok(dit.includes('jours pas encore envoyés au dépôt sont gardés'), 'durée raccourcie, dépôt réglé : jours pas encore envoyés gardés, dit');
  ok(!dit.includes('Toit nord') && !dit.includes('Banc'), 'durée raccourcie : les autres récepteurs ne sont pas cités');
  eq(s.envois, [], 'durée raccourcie : rien ne part avant la confirmation');
  await q.locator('[data-fermer]').click();
  await q.waitFor({ state: 'detached' });
  eq(s.envois, [], 'durée raccourcie puis annulée : rien ne part');
  await champ(main, 'mat', 0).fill('20');
  await enregistrer();
  await q.locator('[data-ok]').click();
  ok((await resultat(bloc)).includes('2 · Mât sud · Fichiers RINEX (jours) : 90 → 20 jours'), 'résultat : le récepteur réglé est nommé');
  eq(s.envois, [['/api/settings/apply', { change: { op: 'recording_set', pipeline: 'mat', index: 0, kind: 'rinex', keep_days: 20, version: '3.04',
    period: 'hourly', interval_s: 30, gzip: false, hatanaka: true, marker: 'ESSAI', dir: 'r-mat', push: 'depot:r-mat' } }]],
  'durée confirmée : un seul envoi, avec les autres réglages de la sortie');

  await relue('[data-pipeline="mat"]', '20');
  // Sans dépôt (RTCM brut) : aucun jour n'attend un envoi.
  await champ(main, 'toit', 1).fill('9');
  await enregistrer();
  await q.locator('[data-ok]').waitFor();
  ok(!(await q.innerText()).includes('dépôt'), 'durée raccourcie sans dépôt : aucun envoi évoqué');
  await q.locator('[data-fermer]').click();
  await q.waitFor({ state: 'detached' });

  // Durée allongée : rien à supprimer, donc pas de question.
  s.envois = [];
  await champ(main, 'toit', 1).fill('40');
  await enregistrer();
  await resultat(bloc);
  eq(s.envois.map((x) => [x[1].change.pipeline, x[1].change.index, x[1].change.keep_days]), [['toit', 1, 40]], 'durée allongée : envoyée sans question');
  await relue('[data-pipeline="toit"][data-index="1"]', '40');

  // Journaux raccourcis : les vieilles lignes partent tout de suite, donc confirmés aussi.
  s.envois = [];
  await main.locator('#garderJournaux').fill('10');
  await enregistrer();
  await q.locator('[data-ok]').waitFor();
  ok((await q.innerText()).includes('lignes de plus de 10 jours'), 'journaux raccourcis : annoncés');
  eq(s.envois, [], 'journaux raccourcis : rien avant la confirmation');
  await q.locator('[data-ok]').click();
  await resultat(bloc);
  eq(s.envois, [['/api/vigie/settings', { journaux_jours: 10 }]], 'journaux raccourcis : envoyés après la confirmation');
  await relue('#garderJournaux', '10');

  // Réglages changés ailleurs entre l'affichage et l'envoi : rien ne part.
  s.envois = [];
  await champ(main, 'banc', 0).fill('100');
  s.pipelines[2].outputs[0].keep_days = 365;
  await enregistrer();
  ok((await resultat(bloc)).includes('Rien n\'a été envoyé'), 'réglages changés ailleurs : dit');
  eq(s.envois, [], 'réglages changés ailleurs : rien ne part');

  // Valeur refusée par la page, puis aucun changement.
  await champ(main, 'toit', 0).fill('0');
  await enregistrer();
  ok((await resultat(bloc)).includes('Entre 1 et 3650 jours'), 'durée 0 : refusée');
  // La relecture d'après la fermeture remet les durées de la Station : sans l'attendre, le clic suivant relirait le 0.
  await bloc.page().waitForFunction(() => document.querySelector('[data-pipeline="toit"][data-index="0"]').value === '7' &&
    document.querySelector('[data-pipeline="banc"]').value === '365');
  await enregistrer();
  ok((await resultat(bloc)).includes('Aucun changement'), 'rien de changé : dit');
  eq(s.envois, [], 'durée refusée ou inchangée : rien ne part');
  await ctx.close();
}

// Lectures lentes (carte mémoire) : dès le clic, la page attend et un second clic n'envoie rien de plus.
async function lenteur(nav) {
  const s = station(), { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', 'fr');
  const clic = () => main.locator('[data-enregistrer]').evaluate((b) => b.click()), q = bloc.locator(FEN);
  await champ(main, 'mat', 0).fill('120');
  s.retard = 1500; s.lus = [];
  await clic();
  ok(await q.count() === 1 && !(await q.locator('button').count()), 'lecture lente : la fenêtre d\'attente s\'ouvre dès le clic');
  await clic();
  await resultat(bloc);
  eq(s.envois.map((x) => x[1].change.keep_days), [120], 'lecture lente, deux clics : un seul envoi');
  await ctx.close();
}

// Relecture d'après l'envoi encore en route (fichiers longs à parcourir) : un second enregistrement part quand même,
// seul, sans renvoyer le premier ni le prendre pour un changement fait ailleurs.
async function relectureLente(nav) {
  const s = station(), { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', 'fr');
  let ouvrirPorte;
  s.porte = new Promise((f) => { ouvrirPorte = f; });
  await champ(main, 'mat', 0).fill('120');
  await main.locator('#garderJournaux').fill('60');
  await main.locator('[data-enregistrer]').click();
  await resultat(bloc);
  s.envois = [];
  await champ(main, 'toit', 1).fill('40');
  await main.locator('[data-enregistrer]').click();
  ok((await resultat(bloc)).includes('1 · Toit nord · RTCM brut (jours) : 14 → 40 jours'), 'relecture en route : le second enregistrement aboutit');
  eq(s.envois.map((x) => [x[0], x[1].change && x[1].change.pipeline, x[1].change && x[1].change.keep_days]), [['/api/settings/apply', 'toit', 40]],
    'relecture en route : seul le nouveau changement part');
  // Deux relectures sont en route, une par fenêtre fermée ; la première a lu les réglages d'avant le second envoi.
  let relues = 0;
  const toutes = bloc.page().waitForResponse((r) => r.url().endsWith('/api/records') && ++relues === 2);
  ouvrirPorte();
  await toutes;
  await bloc.page().waitForFunction(() => document.querySelector('[data-pipeline="toit"][data-index="1"]').value === '40');
  eq((await valeurs(main)).map((x) => x[1]), ['7', '120', '60', '40'], 'relecture arrivée : les durées enregistrées restent affichées');
  await ctx.close();
}

// Les fichiers ne sont parcourus que pour une durée raccourcie.
async function lectures(nav) {
  const s = station(), { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', 'fr');
  s.pendant = [];
  await champ(main, 'mat', 0).fill('120');
  s.lus = [];
  const avant = s.ecrire;
  s.ecrire = (c, x) => { s.pendant.push(...s.lus); return avant(c, x); };
  await main.locator('[data-enregistrer]').click();
  await resultat(bloc);
  eq(s.pendant.filter((c) => /settings$|records$/.test(c)), ['/api/settings'], 'durée allongée : réglages relus, fichiers non parcourus');
  await ctx.close();
}

// Enregistrement ou récepteur suspendu : la purge attend la reprise, la fenêtre le dit.
async function suspendu(nav) {
  const s = station();
  s.pipelines[1].enabled = false;
  const { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', 'fr');
  for (const [id, quoi] of [['banc', 'enregistrement'], ['mat', 'récepteur']]) {
    await champ(main, id, 0).fill('20');
    await main.locator('[data-enregistrer]').click();
    const q = bloc.locator(FEN);
    await q.locator('[data-ok]').waitFor();
    ok((await q.innerText()).includes('rien ne sera supprimé avant sa reprise'), quoi + ' suspendu : suppression annoncée à la reprise');
    await q.locator('[data-fermer]').click();
    await q.waitFor({ state: 'detached' });
  }
  await ctx.close();
  const p = await ouvrir(nav, s, 'reglages-r3.html', 'fr'), jours = p.main.locator('[data-k="banc:keep_days"]');
  await jours.fill('20'); await jours.press('Tab');
  await p.main.locator('[data-ra="enregistrer"]').first().click();
  const dlg = p.bloc.locator('dialog.voile[open]');
  await dlg.waitFor();
  ok((await dlg.innerText()).includes('à sa reprise'), 'récepteur 3, enregistrement suspendu : suppression annoncée à la reprise');
  await p.ctx.close();
}

// Liste changée pendant la saisie (relecture de 15 s) : une valeur tapée ne passe pas à un autre récepteur.
async function listeChangee(nav) {
  const relue = async (pr) => { await pr.waitForResponse((r) => r.url().endsWith('/api/records'), { timeout: 30000 }); await pr.waitForTimeout(500); };
  let s = station(), p = await ouvrir(nav, s, 'systeme-disques.html', 'fr');
  await champ(p.main, 'mat', 0).fill('120');
  await champ(p.main, 'banc', 0).fill('200');
  await p.main.locator('h1').click();
  s.pipelines.splice(1, 1);
  await relue(p.bloc.page());
  eq(await valeurs(p.main), [['1 · Toit nord · Fichiers RINEX (jours)', '7'], ['2 · Banc · Fichiers RINEX (jours) · suspendu', '200'],
    ['1 · Toit nord · RTCM brut (jours)', '14']], 'récepteur retiré : chaque saisie reste à son récepteur');
  await p.ctx.close();
  s = station(); p = await ouvrir(nav, s, 'systeme-disques.html', 'fr');
  await champ(p.main, 'mat', 0).fill('120');
  await p.main.locator('h1').click();
  s.pipelines.splice(1, 1, { ...s.pipelines[1], id: 'neuf' });
  await relue(p.bloc.page());
  eq(await champ(p.main, 'neuf', 0).inputValue(), '90', 'récepteur remplacé : le nouveau garde sa durée');
  await p.ctx.close();
}

// Un envoi refusé après d'autres réussis : la fenêtre dit ce qui est déjà enregistré.
async function partiel(nav) {
  const s = station(), { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', 'fr');
  s.refuser = 'mat';
  let ouvrirPorte;
  s.porte = new Promise((f) => { ouvrirPorte = f; });
  await champ(main, 'toit', 0).fill('70');
  await champ(main, 'mat', 0).fill('120');
  await main.locator('#garderJournaux').fill('60');
  await main.locator('[data-enregistrer]').click();
  const dit = await resultat(bloc);
  ok(dit.includes('Une partie seulement') && dit.includes('gardés 60 jours') && dit.includes('Toit nord · Fichiers RINEX (jours) : 7 → 70 jours') &&
    !dit.includes('Mât sud'), 'refus en cours de route : ce qui est déjà enregistré est dit');
  // Relecture retenue : seule la durée refusée reste à envoyer, elle n'est pas prise pour une durée enregistrée.
  s.envois = []; s.refuser = null;
  await main.locator('[data-enregistrer]').click();
  await resultat(bloc);
  eq(s.envois.map((x) => [x[0], x[1].change && x[1].change.pipeline, x[1].change && x[1].change.keep_days]), [['/api/settings/apply', 'mat', 120]],
    'refus en cours de route : le second enregistrement renvoie la durée refusée, elle seule');
  ouvrirPorte();
  await ctx.close();
}

async function unSeul(nav) {
  const s = station();
  s.pipelines = [s.pipelines[0]];
  s.pipelines[0].outputs.push(rinex(2, 'r-toit-2', 20));
  const { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', 'en');
  eq(await valeurs(main), [['RINEX files (days) · r-toit', '7'], ['RINEX files (days) · r-toit-2', '20'], ['Raw RTCM (days)', '14']],
    'un récepteur, deux enregistrements RINEX : le dossier les distingue');
  if (await champ(main, 'toit', 2).count()) {
    await champ(main, 'toit', 2).fill('5');
    await main.locator('[data-enregistrer]').click();
    const q = bloc.locator(FEN);
    await q.locator('[data-ok]').waitFor();
    ok(/2 days of files to delete.*days not yet uploaded are kept/s.test(await q.innerText()), 'anglais : quantité à supprimer annoncée');
  }
  await ctx.close();
}

// Page « Récepteur 2 » restée ouverte pendant que la durée change ailleurs (90 puis 365 jours).
async function recepteurPerime(nav) {
  const s = station(), { ctx, bloc, main } = await ouvrir(nav, s, 'reglages-r2.html', 'fr');
  const bouton = main.locator('[data-ra="enregistrer"]').first();
  const envoye = () => bloc.page().waitForFunction(() => !document.querySelector('[data-ra="enregistrer"]'));
  const sortie = s.pipelines[1].outputs[0];
  await main.locator('[data-k="mat:format"]').selectOption('4.02');
  sortie.keep_days = 365;
  await bouton.click();
  await envoye();
  eq(s.envois.map((x) => [x[1].change.version, x[1].change.keep_days]), [['4.02', 365]], 'récepteur 2, format seul changé : la durée changée ailleurs reste');
  await ctx.close();

  const p = await ouvrir(nav, s, 'reglages-r2.html', 'fr'), jours = p.main.locator('[data-k="mat:keep_days"]');
  const b2 = p.main.locator('[data-ra="enregistrer"]').first(), d2 = p.bloc.locator('dialog.voile[open]');
  s.envois = [];
  sortie.keep_days = 500;
  await jours.fill('400'); await jours.press('Tab');
  s.retard = 800;
  await b2.click();
  ok(await b2.isDisabled(), 'récepteur 2, relecture en cours : bouton éteint');
  await d2.waitFor();
  ok(/500 jours.*plus de 400 jours/.test(await d2.innerText()), 'récepteur 2 : raccourcissement mesuré sur la durée actuelle');
  eq(s.envois, [], 'récepteur 2 : rien avant la confirmation');
  await d2.locator('[data-non]').click();
  // Un autre enregistrement a pris la place : rien ne part et la page le dit.
  s.retard = 0;
  sortie.dir = 'r-autre';
  await b2.click();
  await p.main.getByText('a été remplacé entre-temps').waitFor();
  eq(s.envois, [], 'récepteur 2, enregistrement remplacé ailleurs : rien ne part');
  await p.ctx.close();
}

async function recepteur(nav) {
  const s = station(), { ctx, bloc, main } = await ouvrir(nav, s, 'reglages-r2.html', 'fr');
  const jours = main.locator('[data-k="mat:keep_days"]'), dlg = bloc.locator('dialog.voile[open]');
  const saisir = async (v) => { await jours.fill(v); await jours.press('Tab'); await main.locator('[data-ra="enregistrer"]').first().click(); };
  await saisir('15');
  await dlg.waitFor({ timeout: 4000 }).catch(() => {});
  eq(s.envois, [], 'récepteur 2, durée raccourcie : rien ne part avant la confirmation');
  if (!(await dlg.count())) { await ctx.close(); return; }
  ok(/90 jours.*plus de 15 jours seront supprimés/.test(await dlg.innerText()), 'récepteur 2 : suppression annoncée');
  ok((await dlg.innerText()).includes('pas encore envoyés au dépôt sont gardés'), 'récepteur 2, dépôt réglé : jours pas encore envoyés gardés, dit');
  await dlg.locator('[data-non]').click();
  eq(s.envois, [], 'récepteur 2, annulé : rien ne part');
  eq(await jours.inputValue(), '15', 'récepteur 2, annulé : la saisie reste');
  await main.locator('[data-ra="enregistrer"]').first().click();
  await dlg.locator('[data-oui]').click();
  await bloc.page().waitForFunction(() => !document.querySelector('[data-ra="enregistrer"]'));
  eq(s.envois.map((x) => [x[1].change.op, x[1].change.pipeline, x[1].change.keep_days]), [['recording_set', 'mat', 15]], 'récepteur 2, confirmé : un seul envoi');
  s.envois = [];
  await saisir('120');
  await bloc.page().waitForFunction(() => !document.querySelector('[data-ra="enregistrer"]'));
  eq(s.envois.map((x) => x[1].change.keep_days), [120], 'récepteur 2, durée allongée : envoyée sans question');
  await ctx.close();
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME, args: ['--no-sandbox'] } : {});
  try {
    for (const f of [disques, lenteur, relectureLente, lectures, suspendu, listeChangee, partiel, unSeul, recepteur, recepteurPerime]) {
      // Une page qui ne répond plus à l'essai compte pour un échec ; les essais suivants passent quand même.
      try { await f(nav); } catch (e) { n++; echecs++; console.log('ÉCHEC ' + f.name + ' : ' + String(e.message).split('\n')[0]); }
    }
  } finally { await nav.close(); }
  console.log(`${n} vérifications, ${echecs} échec(s)`);
  process.exit(echecs ? 1 : 0);
})().catch((e) => { console.error(e); process.exit(1); });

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
    if (chemin === '/api/vigie') return { pipelines: s.pipelines.map((q) => ({ id: q.id, label: noms[q.id] })), max_receivers: 4, place: s.place };
    if (chemin === '/api/status') return { name: 'Essai', pipelines: s.pipelines.map((q) => ({ id: q.id, outputs: [] })) };
    if (chemin === '/api/system' && s.disques) return { state_dir: '/var/lib/rtkc-station', storage: { available: true, migration_available: !!s.deplacement, placements: [], disks: s.disques } };
    if (chemin === '/api/login') return { configured: true, logged_in: true };
    if (chemin === '/api/settings') return { pipelines: s.pipelines, copies: [], journal: [], ports: [] };
    if (chemin === '/api/vigie/settings') return { journaux_jours: s.journaux, enregistrements_max_pct: s.seuil, enregistrements_plein: s.plein };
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
    if (chemin === '/api/vigie/place/carte') return {};
    if (chemin === '/api/vigie/settings') {
      if (s.refuserPlein) return null;
      if (corps.enregistrements_plein) s.plein = corps.enregistrements_plein;
      else if (corps.enregistrements_max_pct) s.seuil = corps.enregistrements_max_pct; else s.journaux = corps.journaux_jours;
      return {};
    }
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

// Enregistrements montés sur un second disque, au milieu du dossier des données : chaque disque avec ses chiffres.
async function secondDisque(nav) {
  const vol = (mount, total, free) => ({ mount, total_bytes: total * 1e9, free_bytes: free * 1e9, used_pct: 10, alert: 'ok', writable: true });
  for (const [lg, texte, role] of [['fr', 'Disque des enregistrements', 'enregistrements'], ['en', 'Recordings disk', 'recordings']]) {
    const s = station(), base = '/var/lib/rtkc-station', nu = s.pipelines;
    const carte = { device: '/dev/mmcblk0', kind: 'SD', size_bytes: 32e9, smart: 'unknown', volumes: [vol('/', 31, 20)] };
    const ssd = { device: '/dev/sda', kind: 'SSD', size_bytes: 256e9, smart: 'unknown', volumes: [vol('/mnt/ssd', 250, 240), vol(base + '/enregistrements', 250, 240)] };
    s.disques = [carte, ssd];
    s.pipelines = nu.map((q) => ({ ...q, outputs: q.outputs.map((o) => ({ ...o, dir: 'enregistrements/' + o.dir })) }));
    const { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', lg);
    await main.getByText(texte).waitFor();
    const blocs = await main.locator('[role=img].draw').evaluateAll((l) => l.map((x) => x.getAttribute('aria-label')));
    ok(blocs.length === 2 && /11 (Go|GB).*31 (Go|GB)/.test(blocs[0]) && /10 (Go|GB).*250 (Go|GB)/.test(blocs[1]), lg + ', second disque : place de chacun (' + blocs.join(' ; ') + ')');
    eq(await main.locator('tr', { hasText: 'sda' }).locator('td').nth(3).innerText(), role, lg + ', second disque : rôle');
    const largeurs = await main.locator('[role=img].draw').evaluateAll((l) => l.map((x) => [...x.children].map((y) => y.style.width)));
    ok(largeurs[0][0] === '0%' && largeurs[0][1] === '0%', lg + ', second disque : ses fichiers ne sont pas comptés sur la carte');
    s.disques = [carte];
    await bloc.page().reload();
    await main.locator('[role=img].draw').first().waitFor();
    eq(await main.locator('[role=img].draw').count(), 1, lg + ', un seul disque : un seul bloc');
    await ctx.close();
  }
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

// Choix « effacer les jours les plus anciens » déjà fait : seuil lu et enregistré, confirmé s'il fait effacer tout de suite, état dit en clair.
// Place des enregistrements dans la cloche, à l'Accueil et dans Diagnostics, avec le chemin vers la page des disques.
async function clocheEtAccueil(nav) {
  const dit = { fr: ['Enregistrements en pause : disque presque plein', 'Disques et données', 'Alertes : 1 en cours'], en: ['Recordings paused: disk almost full', 'Disks and data', 'Alerts: 1 active'] };
  for (const [lg, t] of Object.entries(dit)) {
    const s = station(), lire = s.lire;
    s.lire = (chemin) => (chemin === '/api/agents' ? { running: true, step_s: 30, agents: [], events: [], diagnoses: [{ class: 'place.pause', key: 'place', family: 'place', level: 'critical',
      title: 'Enregistrements en pause : disque presque plein', cause: 'la diffusion continue', actions: ['Voir Système › Disques et données'], chains: [], evidence: [], agents: ['archives'], scope: 'local' }] } : lire(chemin));
    for (const nom of ['accueil.html', 'diagnostics.html']) {
      const { ctx, bloc, main } = await ouvrir(nav, s, nom, lg);
      await main.getByText(t[0]).first().waitFor();
      ok(await main.getByText(t[1], { exact: true }).count() > 0, lg + ', ' + nom + ' : place des enregistrements, avec un lien vers les disques');
      eq(await bloc.locator('.bar > div:last-child > button').nth(1).getAttribute('aria-label'), t[2], lg + ', ' + nom + ' : comptée dans la cloche');
      await ctx.close();
    }
  }
}

async function dureeLongue(nav) {
  for (const [lg, dit] of Object.entries({ fr: ['garde 9 jours au plus', 'Enregistrer quand même'], en: ['holds 9 days at most', 'Save anyway'] })) {
    const s = station();
    const sorties = s.pipelines.flatMap((q) => q.outputs.map((x) => ({ pipeline: q.id, index: x.index, par_jour: q.id === 'toit' && x.kind === 'rinex' ? 675e6 : 0, octets: 1e9 })));
    s.place = { etat: 'bien', choix: 'pause', pct: 60, seuil: 95, libre: 6.5e9 - 1e9 * sorties.length, reserve: 0, jours_effaces: 0, dernier_jour: null, par_jour: 675e6, jours_restants: null, jours_possibles: 9, jours_demandes: 7, sorties };
    const { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', lg), q = bloc.locator(FEN);
    await champ(main, 'toit', 0).fill('70');
    await main.locator('[data-enregistrer]').click();
    await q.locator('[data-ok]').waitFor();
    const texte = await q.innerText();
    eq(dit.filter((x) => !texte.includes(x)), [], lg + ', durée trop longue pour le disque : dite avant l\'envoi');
    eq(s.envois, [], lg + ', durée trop longue : rien envoyé sans accord');
    await ctx.close();
  }
}

// Sur un téléphone, les deux choix se lisent en entier. Déplacement vers un SSD : bouton seulement avec son contrôleur.
async function conseilDisque(nav) {
  for (const [lg, bouton, texte] of [
    ['fr', 'Masquer ce conseil', 'Pour limiter l’usure de la carte SD, nous conseillons un SSD sur le port USB 3 bleu ou un NVMe pour les enregistrements et les calculs de position.'],
    ['en', 'Hide this tip', 'To reduce SD card wear, we recommend an SSD on the blue USB 3 port or an NVMe drive for recordings and position calculations.']
  ]) {
    const s = station(), piste = s.pipelines[0], carte = { device: '/dev/mmcblk0', kind: 'SD', size_bytes: 32e9,
      volumes: [{ mount: '/', total_bytes: 31e9, free_bytes: 20e9, used_pct: 35, alert: 'ok', writable: true }] };
    s.disques = [carte];
    const { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', lg);
    const page = bloc.page(), avis = main.locator('[data-conseil-disque]');
    async function verifier(n, raison) {
      await main.locator('[data-enregistrer]').waitFor();
      eq(await avis.count(), n, lg + ' · conseil stockage · ' + raison);
    }
    try {
      await verifier(1, 'unique pour plusieurs enregistrements');
      if (!await avis.count()) continue;
      eq(await avis.locator('p').innerText(), texte, lg + ' · texte du conseil');
      eq(await avis.evaluate((el) => !!el.closest('[role="alert"]') || !!el.querySelector('[role="alert"]')), false, lg + ' · hors alertes');
      await page.setViewportSize({ width: 390, height: 844 });
      ok(await avis.evaluate((el) => el.scrollWidth <= el.clientWidth && el.getBoundingClientRect().right <= innerWidth), lg + ' · conseil entier à 390 px');
      const froid = async (n, raison) => { await page.reload(); await verifier(n, raison); };
      s.disques = [];
      await froid(0, 'disque inconnu');
      s.disques = [carte];
      for (const type of ['SSD', 'eMMC']) {
        carte.kind = type;
        await froid(0, 'système sur ' + type);
      }
      carte.kind = 'SD';
      carte.volumes[0].mount = '/mnt/sd';
      await froid(0, 'SD sans le système');
      carte.volumes[0].mount = '/';
      s.pipelines = [piste];
      piste.enabled = false;
      await froid(0, 'récepteur suspendu');
      piste.enabled = true;
      piste.outputs = [rtcm(0, 'essai', 7, { enabled: false })];
      await froid(0, 'enregistrement suspendu');
      piste.outputs = [rtcm(0, 'essai', 7)];
      await froid(1, 'RTCM seul');
      piste.outputs = [rinex(0, 'essai', 7)];
      await froid(1, 'RINEX seul');
      await avis.getByRole('button', { name: bouton, exact: true }).click();
      await verifier(0, 'masquage immédiat');
      await froid(0, 'masquage conservé après rechargement');
      eq(s.envois, [], lg + ' · aucune écriture à la Station');
    } finally { await ctx.close(); }
  }
}

async function telephoneEtSsd(nav) {
  for (const lg of ['fr', 'en']) {
    const s = station();
    s.seuil = 95; s.plein = 'pause'; s.disques = [];
    const { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', lg), pr = bloc.page();
    await main.locator('#pleinChoix').waitFor();
    eq(await main.locator('[data-ssd-lire]').count(), 0, lg + ', sans contrôleur : pas de bouton de déplacement');
    ok(!/copie vérifiée|copy checked/.test(await main.innerText()), lg + ', aucune copie promise');
    await pr.setViewportSize({ width: 390, height: 844 });
    const coupes = await main.locator('#pleinChoix').evaluate((x) => {
      const c = getComputedStyle(x), g = document.createElement('canvas').getContext('2d');
      g.font = c.fontWeight + ' ' + c.fontSize + ' ' + c.fontFamily;
      const place = x.clientWidth - parseFloat(c.paddingLeft) - parseFloat(c.paddingRight);
      return [...x.options].filter((o) => g.measureText(o.textContent).width > place).map((o) => o.textContent);
    });
    eq(coupes, [], lg + ', 390 px : choix lisibles en entier');
    s.deplacement = true;
    await pr.reload();
    await main.locator('[data-ssd-lire]').waitFor();
    ok(true, lg + ', contrôleur installé : bouton proposé');
    await ctx.close();
  }
}

async function placeLibre(nav) {
  for (const [lg, textes] of Object.entries({
    fr: { proche: 'seront bientôt effacés', faux: 'Entre 50 et 95', avis: 'sans retour possible', pause: 'La diffusion continue', jours: '3 jours effacés', gardes: 'ils sont gardés', laisses: '2 anciens jours restent', lien: 'est un lien, ou ne s\'ouvre pas', gain: { attendu: 'pas encore revenue', nul: 'ne rend pas de place' }, ailleurs: 'surtout par d\'autres fichiers', absent: 'Rien n\'est écrit à sa place', inconnu: 'Débit pas encore mesuré', depuis: 'En pause depuis le 20 déc. 2026',
      debit: ['675 Mo par jour', '20 jours d\'enregistrements au plus', 'Il reste 5 jours avant d\'effacer', '(200 jours) ne tient pas'] },
    en: { proche: 'will be deleted soon', faux: 'Between 50 and 95', avis: 'cannot be recovered', pause: 'Streaming continues', jours: '3 days deleted', gardes: 'so they are kept', laisses: '2 old days stay', gain: { attendu: 'has not come back yet', nul: 'does not free space' }, lien: 'is a link, or cannot be opened', ailleurs: 'mostly with other files', absent: 'Nothing is written in its place', inconnu: 'Rate not measured yet', depuis: 'Paused since 20 Dec 2026',
      debit: ['675 MB per day', '20 days of recordings at most', '5 days left before the oldest days are deleted', '(200 days) does not fit'] } })) {
    const s = station();
    s.seuil = 95; s.plein = 'effacer';
    s.place = { etat: 'proche', pct: 91.4, seuil: 95, jours_effaces: 0, dernier_jour: null };
    const { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', lg);
    const c = main.locator('#seuilPlace'), b = main.locator('[data-seuil]'), q = bloc.locator(FEN);
    eq(await c.inputValue(), '95', lg + ', place libre : seuil lu');
    const texte = await main.innerText();
    ok(texte.includes(textes.proche) && texte.includes('91'), lg + ', place libre : avertissement avant tout effacement');
    await c.fill('40'); await b.click();
    ok((await resultat(bloc)).includes(textes.faux) && !s.envois.length, lg + ', place libre : valeur hors bornes refusée');
    await c.fill('80'); await b.click();
    await q.locator('[data-ok]').waitFor();
    ok((await q.innerText()).includes(textes.avis) && !s.envois.length, lg + ', place libre : baisse confirmée avant envoi');
    await q.locator('[data-ok]').click();
    await resultat(bloc);
    eq(s.envois, [['/api/vigie/settings', { enregistrements_max_pct: 80 }]], lg + ', place libre : seuil seul envoyé');
    // Disque pris surtout par d'autres fichiers : les anciens jours restent, et c'est dit.
    s.place = { etat: 'rempli', pct: 95.8, seuil: 80, jours_effaces: 0, jours_laisses: 2, dernier_jour: null };
    await bloc.page().reload();
    await main.locator('#seuilPlace').waitFor();
    ok((await main.innerText()).includes(textes.gardes), lg + ', place libre : anciens jours gardés, dit');
    ok((await main.innerText()).includes(textes.laisses), lg + ', place libre : jours avec d\'autres fichiers gardés, dit');
    // Débit mesuré, jours possibles et jours restants, durée qui ne tient pas, début de la pause.
    s.place = { etat: 'proche', pct: 82, seuil: 80, jours_effaces: 0, dernier_jour: null, libre: 5e9, reserve: 1e9, par_jour: 675e6, jours_restants: 5, jours_possibles: 20, jours_demandes: 200, pause_depuis_ms: null };
    await bloc.page().reload();
    await main.locator('#seuilPlace').waitFor();
    const debit = await main.innerText();
    eq(textes.debit.filter((x) => !debit.includes(x)), [], lg + ', jours restants : débit, jours possibles et restants, durée trop longue');
    s.place = { ...s.place, etat: 'pause', par_jour: null, jours_restants: null, jours_possibles: null, jours_demandes: 0, pause_depuis_ms: Date.UTC(2026, 11, 20, 12) };
    await bloc.page().reload();
    await main.locator('#seuilPlace').waitFor();
    const depuis = await main.innerText();
    ok(depuis.includes(textes.inconnu) && depuis.includes(textes.depuis), lg + ', jours restants : débit inconnu dit sans nombre, début de la pause');
    // Disque d'enregistrement absent : dit, et la carte seulement après confirmation.
    s.envois = [];
    s.place = { etat: 'absent', pct: 40, seuil: 80, jours_effaces: 0, dernier_jour: null, disque_absent: '/mnt/usb/rtk' };
    await bloc.page().reload();
    await main.locator('[data-carte]').waitFor();
    ok((await main.innerText()).includes(textes.absent) && (await main.innerText()).includes('/mnt/usb/rtk'), lg + ', disque absent : dit, avec son dossier');
    await main.locator('[data-carte]').click();
    await q.locator('[data-ok]').waitFor();
    ok((await q.innerText()).includes('/mnt/usb/rtk') && !s.envois.length, lg + ', disque absent : confirmation avant tout envoi');
    await q.locator('[data-ok]').click();
    await resultat(bloc);
    eq(s.envois, [['/api/vigie/place/carte', { confirm: true }]], lg + ', disque absent : accord envoyé');
    s.place = { etat: 'rempli', pct: 95.8, seuil: 80, jours_effaces: 0, jours_laisses: 0, dossier_lien: true, dernier_jour: null };
    await bloc.page().reload();
    await main.locator('#seuilPlace').waitFor();
    const lien = await main.innerText();
    ok(lien.includes(textes.lien) && !lien.includes(textes.ailleurs), lg + ', place libre : dossier qui est un lien, vrai motif');
    for (const g of ['attendu', 'nul']) {
      s.place = { etat: 'rempli', pct: 95.8, seuil: 80, jours_effaces: 1, dernier_jour: '20261201', gain: g };
      await bloc.page().reload();
      await main.locator('#seuilPlace').waitFor();
      const vu = await main.innerText();
      ok(vu.includes(textes.gain[g]) && !vu.includes(textes.ailleurs), lg + ', place non rendue (' + g + ') : vrai motif');
    }
    s.place = { etat: 'pause', pct: 99, seuil: 80, jours_effaces: 3, dernier_jour: '20261201' };
    await bloc.page().reload();
    await main.locator('#seuilPlace').waitFor();
    const apres = await main.innerText();
    ok(apres.includes(textes.pause) && apres.includes(textes.jours) && apres.includes('2026-12-01'), lg + ', place libre : pause dite, diffusion maintenue');
    await ctx.close();
  }
}

// Carte presque pleine : les deux choix, le passage de l'un à l'autre, la confirmation avec ce qui serait perdu
// maintenant, et le message de pause.
async function cartePleine(nav) {
  const textes = {
    fr: { titre: 'Quand la carte est presque pleine', choix: ['Mettre en pause', 'Effacer les plus anciens'],
      pause: 'Aucun jour n\'est effacé pour faire de la place', enPause: 'ils reprendront seuls', diffuse: 'La diffusion continue', perdu: ['12 jours de fichiers (1,2 Go)',
        'du 2026-09-01 au 2026-09-12', 'sans retour possible', '24 heures', '2 de ces jours ont des fichiers jamais envoyés au dépôt', 'La journée en cours et la veille restent'],
      sous: 'rempli à 95 %, ou dès qu\'il restera moins de 1,5 Go libres', sousCarte: 'rempli à 95 %, ou dès qu\'il reste moins de 1,5 Go libres', sousInconnu: '1,5 à 3 Go, selon la carte',
      sousSeuil: 'rempli à 90 %, ou dès qu\'il restera moins de 1,5 Go libres', sousBaisse: 'À 90 %, ou dès qu\'il restera moins de 1,5 Go libres',
      fait: 'au plus tôt dans 24 heures', rien: 'aucun jour à effacer maintenant', trop: 'ils restent pour l\'instant', retour: 'Aucun jour ne sera effacé', inconnu: 'pas encore connu',
      refus: 'Choix non enregistré', change: 'Aucun changement' },
    en: { titre: 'When the card is almost full', choix: ['Pause the recordings', 'Delete the oldest days'],
      pause: 'No day is deleted to make room', enPause: 'they will resume on their own', diffuse: 'Streaming continues', perdu: ['12 days of files (1.2 GB)', 'from 2026-09-01 to 2026-09-12',
        'cannot be recovered', '24-hour', '2 of these days have files never uploaded to the repository', 'Today and yesterday always stay'],
      sous: '95% full, or as soon as less than 1.5 GB is free', sousCarte: '95% full, or as soon as less than 1.5 GB is free', sousInconnu: '1.5 to 3 GB, depending on the card',
      sousSeuil: '90% full, or as soon as less than 1.5 GB is free', sousBaisse: 'At 90%, or as soon as less than 1.5 GB is free',
      fait: 'in 24 hours at the earliest', rien: 'no day to delete now', trop: 'they stay for now', retour: 'No day will be deleted', inconnu: 'not known yet',
      refus: 'Choice not saved', change: 'No change' } };
  const prevu = { jours: 12, octets: 1200000000, premier: '20260901', dernier: '20260912', jamais_envoyes: 2 };
  for (const [lg, t] of Object.entries(textes)) {
    const s = station();
    s.seuil = 95; s.plein = 'pause';
    s.place = { etat: 'pause', choix: 'pause', pct: 96.2, seuil: 95, reserve: 1e9, effacer_sous: 1.5e9, jours_effaces: 0, dernier_jour: null, prevu: null };
    const { ctx, bloc, main } = await ouvrir(nav, s, 'systeme-disques.html', lg);
    const c = main.locator('#pleinChoix'), b = main.locator('[data-seuil]'), q = bloc.locator(FEN);
    // Fermer une fenêtre relit la page, et la liste reprend le choix de la Station : la suite attend cette relecture.
    const fermer = async (f) => {
      const b = f.locator('[data-fermer]');
      await b.waitFor();
      const texte = await f.innerText(), avant = await bloc.page().evaluate(() => Vigie.rendus.faits + Vigie.rendus.sautes);
      await b.click();
      await bloc.page().waitForFunction((n) => Vigie.rendus.faits + Vigie.rendus.sautes > n, avant);
      return texte;
    };
    const issue = () => fermer(q.filter({ has: bloc.page().locator('.res') }));
    await c.waitFor();
    eq(await c.locator('option').allInnerTexts(), t.choix, lg + ', carte pleine : deux choix');
    eq([await c.inputValue(), await main.locator('#seuilPlace').count()], ['pause', 0], lg + ', carte pleine : choix de la Station montré, seuil caché');
    const dit = await main.innerText();
    ok([t.titre, t.pause, t.enPause, t.diffuse].every((x) => dit.includes(x)), lg + ', carte pleine : pause dite, rien d\'effacé, diffusion maintenue');
    await b.click();
    ok((await issue()).includes(t.change) && !s.envois.length, lg + ', carte pleine : rien de changé, rien envoyé');
    // Confirmation d'après l'état relu au clic, et non celui de l'affichage.
    s.place.prevu = prevu;
    await c.selectOption('effacer'); await b.click();
    await q.locator('[data-ok]').waitFor();
    const avis = await q.innerText();
    eq(t.perdu.filter((x) => !avis.includes(x)), [], lg + ', carte pleine : jours, taille et délai annoncés');
    ok(avis.includes(t.sous), lg + ', carte pleine : vraie règle dans la fenêtre d\'accord, seuil et place libre');
    await fermer(q);
    await q.waitFor({ state: 'detached' });
    eq(s.envois, [], lg + ', carte pleine : annulé, rien envoyé');
    for (const [pct, quoi] of [[40, 'rien'], [97, 'trop']]) {
      s.place = { ...s.place, pct, prevu: null };
      await c.selectOption('effacer'); await b.click();
      await q.locator('[data-ok]').waitFor();
      ok((await q.innerText()).includes(t[quoi]), lg + ', carte pleine : ' + (quoi === 'rien' ? 'rien à effacer maintenant, dit' : 'jours anciens insuffisants, dit'));
      await fermer(q);
      await q.waitFor({ state: 'detached' });
    }
    const place = s.place;
    s.place = null;
    await c.selectOption('effacer'); await b.click();
    ok((await issue()).includes(t.inconnu) && !s.envois.length, lg + ', carte pleine : état inconnu, rien envoyé');
    s.place = { ...place, prevu };
    s.refuserPlein = true;
    await c.selectOption('effacer'); await b.click();
    await q.locator('[data-ok]').click();
    ok((await issue()).includes(t.refus) && s.plein === 'pause', lg + ', carte pleine : refus de la Station dit');
    s.refuserPlein = false; s.envois = [];
    await c.selectOption('effacer'); await b.click();
    await q.locator('[data-ok]').click();
    const succes = await issue();
    ok(succes.includes(t.fait) && succes.includes(t.sous), lg + ', carte pleine : « effacer » enregistré, avec la vraie règle');
    eq(s.envois, [['/api/vigie/settings', { enregistrements_plein: 'effacer' }]], lg + ', carte pleine : choix seul envoyé');
    await main.locator('#seuilPlace').waitFor();
    eq(await c.inputValue(), 'effacer', lg + ', carte pleine : la page montre le nouveau choix et son seuil');
    ok((await main.innerText()).includes(t.sousCarte), lg + ', carte pleine : vraie règle sur la carte');
    // Seuil baissé : même règle dans la question et dans le message.
    await main.locator('#seuilPlace').fill('90'); await b.click();
    await q.locator('[data-ok]').waitFor();
    ok((await q.innerText()).includes(t.sousBaisse), lg + ', seuil baissé : vraie règle dans la question');
    await q.locator('[data-ok]').click();
    ok((await issue()).includes(t.sousSeuil), lg + ', seuil baissé : vraie règle dans le message');
    s.place = { ...s.place, effacer_sous: undefined };
    await bloc.page().reload(); await main.locator('#seuilPlace').waitFor();
    ok((await main.innerText()).includes(t.sousInconnu), lg + ', place pas encore connue : la règle reste vraie');
    s.seuil = 95;
    // Retour à la pause : rien à perdre, aucune question.
    s.envois = [];
    await c.selectOption('pause'); await b.click();
    ok((await issue()).includes(t.retour), lg + ', carte pleine : retour à la pause');
    eq(s.envois, [['/api/vigie/settings', { enregistrements_plein: 'pause' }]], lg + ', carte pleine : pause envoyée sans question');
    await main.locator('#seuilPlace').waitFor({ state: 'detached' });
    await ctx.close();
  }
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
    for (const f of [disques, lenteur, relectureLente, lectures, suspendu, listeChangee, partiel, placeLibre, conseilDisque, telephoneEtSsd, dureeLongue, cartePleine, clocheEtAccueil, secondDisque, unSeul, recepteur, recepteurPerime]) {
      // Une page qui ne répond plus à l'essai compte pour un échec ; les essais suivants passent quand même.
      try { await f(nav); } catch (e) { n++; echecs++; console.log('ÉCHEC ' + f.name + ' : ' + String(e.message).split('\n')[0]); }
    }
  } finally { await nav.close(); }
  console.log(`${n} vérifications, ${echecs} échec(s)`);
  process.exit(echecs ? 1 : 0);
})().catch((e) => { console.error(e); process.exit(1); });

// SPDX-License-Identifier: AGPL-3.0-or-later
// Arrêt et reprise des enregistrements (pages « Enregistrements », « Récepteur N », « Liaisons » et Accueil),
// dans Chromium, en français et en anglais. Les pages sont lues dans leur dossier et toutes les réponses de la
// Station sont simulées. Vérifie : un interrupteur par enregistrement ; ce qui est dit avant et après le clic ;
// le seul changement envoyé ; les refus ; « arrêté par vous », jamais une panne ; la case de l'ajout d'un
// récepteur. Lancé par « make test-station-reseau ».
// Usage : node scripts/test-station-vigie-arret.cjs --vigie c_port/station-reseau/vigie --pages PAGES.JS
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

// Station simulée : « toit » diffuse et a deux enregistrements (RINEX avec dépôt, RTCM brut), « mat » un seul.
function station() {
  const caster = (index) => ({ kind: 'ntrip', index, enabled: true, host: 'caster.exemple', port: 2101, mountpoint: 'TOIT' + index, version: 2, label: 'ntrip' });
  const rinex = (index, dir, plus) => ({ kind: 'rinex', index, dir, keep_days: 30, enabled: true, version: '3.04', period: 'daily',
    interval_s: 30, gzip: true, hatanaka: false, marker: null, push: null, label: 'rinex ' + dir, ...plus });
  const s = { envois: [], refus: null, apres: null, pipelines: [
    { id: 'toit', inputs: [{ kind: 'serial', device: '/dev/ttyACM0', baud: 115200 }], station: { has_position: true, station_id: 1 },
      outputs: [caster(0), rinex(1, 'rinex-toit', { push: 'archives:toit' }), { kind: 'file', index: 2, dir: 'rtcm-toit', keep_days: 14, enabled: true, label: 'fichiers rtcm-toit' }] },
    { id: 'mat', inputs: [{ kind: 'serial', device: '/dev/ttyACM1', baud: 115200 }], station: { has_position: true, station_id: 2 },
      outputs: [caster(0), rinex(1, 'rinex-mat')] }] };
  s.sortie = (id, index) => s.pipelines.find((q) => q.id === id).outputs.find((o) => o.index === index);
  const etat = (o) => o.enabled === false ? 'disabled' : o.kind === 'ntrip' ? 'connected' : 'writing';
  s.lire = (chemin) => {
    const noms = { toit: 'Toit nord', mat: 'Mât sud' };
    if (s.api && s.api[chemin]) return s.api[chemin];
    if (chemin === '/api/vigie') return { pipelines: s.pipelines.map((q) => ({ id: q.id, label: noms[q.id], mountpoint: 'BASE' })), max_receivers: 4 };
    if (chemin === '/api/status') return { name: 'Essai', now_ms: Date.now(), health: 'ok', pipelines: s.pipelines.map((q) => ({ id: q.id, inputs: [{ kind: 'serial', state: 'receiving', bytes: 9, last_frame_ms: Date.now() }],
      outputs: q.outputs.map((o) => ({ kind: o.kind, index: o.index, label: o.label, state: s.attend && o.enabled === false ? 'writing' : etat(o), bytes_sent: 1, ...(s.attend && o.enabled === false ? { stopping: s.attend } : {}), ...(s.muet && o.dir ? { disk_silent: true, state: 'error', last_error: 'disque des enregistrements qui ne répond plus : les mesures attendent en mémoire' } : {}) })) })) };
    if (chemin === '/api/login') return { configured: true, logged_in: true };
    if (chemin === '/api/settings') return { pipelines: s.pipelines, copies: [], journal: s.journal || [], ports: [] };
    if (chemin === '/api/config') return { pipeline: s.pipelines.map((q) => ({ id: q.id, output: q.outputs })) };
    if (chemin === '/api/monitor') return { host: { disk_total_gb: 64, disk_used_pct: 21 } };
    if (chemin.startsWith('/api/records/push')) return { outputs: s.pipelines.flatMap((q) => q.outputs.filter((o) => o.kind === 'rinex').map((o) => ({ pipeline: q.id, index: o.index, push: o.push, journal: 'absent', report: null }))) };
    if (chemin === '/api/records') {
      const jours = (o) => (s.sansFichier ? [] : [0, 1, 2]).concat(s.vieux || []).map((j) => ({ day: jour(j), size: 6200000, files: [{
        name: o.kind === 'rinex' ? 'TOIT00FRA_R_' + jour(j).slice(0, 4) + '3600000_01D_30S_MO.rnx.gz' : '08.rtcm3', size: 6200000, modified_utc: new Date(Date.now() - j * 86400000).toISOString() }] }));
      return { partial: false, recordings: s.pipelines.flatMap((q) => q.outputs.filter((o) => o.dir).map((o) => ({ pipeline: q.id, index: o.index,
        kind: o.kind === 'rinex' ? 'rinex' : 'rtcm', keep_days: o.keep_days, dir: o.dir, size: 18600000, days: jours(o), unavailable: false }))) };
    }
    return {};
  };
  s.ecrire = (chemin, corps) => {
    s.envois.push([chemin, corps]);
    if (s.refus) return s.refus;
    const l = corps.changes || [corps.change];
    l.forEach((c) => {
      if (c.op === 'output_enable') s.sortie(c.pipeline, c.index).enabled = c.enabled;
      if (c.op === 'recording_set') Object.assign(s.sortie(c.pipeline, c.index), { keep_days: c.keep_days, push: c.push });
    });
    const vif = l.every((c) => c.op === 'output_enable');
    return { statut: vif ? 200 : 202, json: { applied: true, what: 'sortie rinex x de la chaîne toit suspendue', restart_in_s: vif ? 0 : 2 } };
  };
  return s;
}

async function ouvrir(nav, s, page, langue, largeur) {
  const ctx = await nav.newContext({ viewport: { width: largeur || 1280, height: 900 }, locale: langue });
  await ctx.addInitScript((l) => localStorage.setItem('rtkc.lang', l), langue);
  const pr = await ctx.newPage();
  await require('./vigie-ouvrir.cjs')(pr);
  pr.setDefaultTimeout(15000);
  pr.on('pageerror', (e) => eq(e.message, null, page + ' : erreur de script'));
  await ctx.route('**/*', async (r) => {
    const q = r.request(), u = new URL(q.url());
    if (u.origin !== BASE) return r.abort();
    if (u.pathname.startsWith('/api/')) {
      if (s.listeMuette && u.pathname.startsWith('/api/records')) return r.fulfill({ status: 503, json: { code: 'disk_silent', error: 'le disque des enregistrements ne répond plus', retryable: true } });
      if (q.method() === 'GET') return r.fulfill({ json: s.lire(u.pathname) });
      const rep = s.ecrire(u.pathname, q.postDataJSON());
      return r.fulfill({ status: rep.statut, json: rep.json });
    }
    const nom = path.basename(u.pathname), f = nom === 'pages.js' ? PAGES : path.join(VIGIE, nom);
    return fs.existsSync(f) ? r.fulfill({ path: f }) : r.fulfill({ status: 404, body: '' });
  });
  await pr.goto(BASE + '/vigie/' + page);
  const main = pr.locator('[data-lang="' + langue + '"] main');
  await main.locator('h1').first().waitFor();
  return { ctx, pr, main };
}
const deborde = (pr) => pr.evaluate(() => document.documentElement.scrollWidth > innerWidth);
const PANNE = /panne|défaut|erreur|fault|error|failure/i;

async function enregistrements(nav, lg) {
  const fr = lg === 'fr', s = station(), { ctx, pr, main } = await ouvrir(nav, s, 'enregistrements.html', lg);
  const sw = main.locator('#enr-marche [role=switch]'), ligne = (i) => main.locator('#enr-marche [data-etat-enr]').nth(i), dlg = pr.locator('dialog[open]');
  const arrete = fr ? /^Arrêté par vous/ : /^Stopped by you/;
  eq(await sw.count(), 3, lg + ' enregistrements : un interrupteur par enregistrement');
  eq(await sw.evaluateAll((l) => l.map((x) => x.getAttribute('aria-label'))), (fr ? ['Enregistrer les mesures · Toit nord · RINEX', 'Enregistrer les mesures · Toit nord · RTCM brut', 'Enregistrer les mesures · Mât sud · RINEX']
    : ['Record measurements · Toit nord · RINEX', 'Record measurements · Toit nord · raw RTCM', 'Record measurements · Mât sud · RINEX']), lg + ' enregistrements : chacun nommé');
  await sw.nth(0).click();
  ok((fr ? /diffusion des corrections continue, sans redémarrage/ : /Corrections keep being broadcast, with no restart/).test(await dlg.innerText()), lg + ' arrêt : effet dit avant de confirmer');
  ok((fr ? /envoyé au dépôt/ : /uploaded/).test(await dlg.innerText()), lg + ' arrêt : dépôt cité');
  await dlg.locator('[data-non]').click();
  eq([s.envois.length, await sw.nth(0).getAttribute('aria-checked')], [0, 'true'], lg + ' arrêt annulé : rien ne part');
  // Refus et droits.
  s.refus = { statut: 422, json: { code: 'settings_refused', error: 'refus simulé' } };
  await sw.nth(0).click(); await dlg.locator('[data-oui]').click();
  await main.locator('#enr-marche [role=alert]').waitFor();
  ok(/refus simulé/.test(await main.locator('#enr-marche [role=alert]').innerText()), lg + ' refus : raison affichée');
  eq(await sw.nth(0).getAttribute('aria-checked'), 'true', lg + ' refus : toujours en marche');
  s.refus = { statut: 401, json: { code: 'login_required', error: 'x' } };
  await sw.nth(0).click(); await dlg.locator('[data-oui]').click();
  await pr.locator('#sm-dlg #sm-mdp1').waitFor(); // la fenêtre du mot de passe, puis « Échap » : rien n'a changé
  await pr.keyboard.press('Escape');
  await pr.locator('#sm-dlg').waitFor({ state: 'detached' });
  // Deux envois : les deux refus ci-dessus ; fermer la fenêtre n'en ajoute pas.
  eq([s.envois.length, await sw.nth(0).getAttribute('aria-checked')], [2, 'true'], lg + ' sans droit : connexion demandée, enregistrement toujours en marche');
  s.refus = null; s.envois = [];
  // Arrêt au clavier, puis reprise.
  s.attend = 'file';
  await sw.nth(0).focus(); await pr.keyboard.press('Space'); await dlg.locator('[data-oui]').click();
  // Fichier en cours pas encore fermé : arrêt demandé, puis « arrêté » une fois l'état fini.
  const message = main.locator('#enr-marche [role=status]');
  s.attend = 'file';
  await message.filter({ hasText: fr ? 'Arrêt demandé. La diffusion continue.' : 'Stop requested. Broadcasting continues.' }).waitFor();
  await ligne(0).filter({ hasText: fr ? 'Arrêt en cours' : 'Stopping' }).waitFor();
  ok(!/Enregistrement arrêté|Recording stopped/.test(await message.innerText()), lg + ' arrêt : pas dit fini avant l\'heure');
  s.attend = null;
  await message.filter({ hasText: fr ? 'Enregistrement arrêté. La diffusion continue.' : 'Recording stopped. Broadcasting continues.' }).waitFor();
  ok(true, lg + ' arrêt fini : dit');
  eq(s.envois, [['/api/settings/apply', { change: { op: 'output_enable', pipeline: 'toit', index: 1, enabled: false } }]], lg + ' arrêt : ce seul changement');
  await pr.waitForFunction((l) => document.querySelector('[data-lang="' + l + '"] #enr-marche [role=switch]').getAttribute('aria-checked') === 'false', lg);
  ok(arrete.test(await ligne(0).innerText()) && !arrete.test(await ligne(1).innerText()) && !arrete.test(await ligne(2).innerText()), lg + ' arrêt : lui seul est dit arrêté');
  ok((fr ? /Aucun fichier n’est effacé pendant l’arrêt/ : /No file is deleted while stopped/).test(await ligne(0).innerText()), lg + ' arrêt : fichiers gardés, dit');
  ok(await pr.evaluate(() => document.activeElement.matches('[data-marche]')), lg + ' arrêt : le clavier reste sur l\'interrupteur');
  s.envois = [];
  await sw.nth(0).click();
  await pr.waitForFunction((l) => document.querySelector('[data-lang="' + l + '"] #enr-marche [role=switch]').getAttribute('aria-checked') === 'true', lg);
  eq(s.envois, [['/api/settings/apply', { change: { op: 'output_enable', pipeline: 'toit', index: 1, enabled: true } }]], lg + ' reprise : ce seul changement');
  await main.locator('#enr-marche [role=status]', { hasText: fr ? 'La suite de la période va dans un nouveau fichier.' : 'The rest of the period goes into a new file.' }).waitFor();
  ok(true, lg + ' reprise RINEX : nouveau fichier annoncé');
  // RTCM brut : la suite de l'heure s'ajoute au même fichier.
  await sw.nth(1).click(); await dlg.locator('[data-oui]').click();
  await pr.waitForFunction((l) => document.querySelectorAll('[data-lang="' + l + '"] #enr-marche [role=switch]')[1].getAttribute('aria-checked') === 'false', lg);
  await sw.nth(1).click();
  await main.locator('#enr-marche [role=status]', { hasText: fr ? 'Enregistrement repris' : 'Recording resumed' }).waitFor();
  const repris = await main.locator('#enr-marche [role=status]').innerText();
  ok((fr ? /La suite de l’heure va dans le même fichier/ : /The rest of the hour goes into the same file/).test(repris) && !/nouveau|new/.test(repris), lg + ' reprise RTCM brut : même fichier annoncé (' + repris + ')');
  await ctx.close();
}

async function autres(nav, lg) {
  const fr = lg === 'fr', s = station();
  // Tout arrêté, sans fichier : pas de promesse de fichier ni d'essai d'envoi ; reprise après un long arrêt.
  s.pipelines.forEach((q) => q.outputs.forEach((o) => { if (o.dir) o.enabled = false; }));
  s.vieux = [40, 41];
  let v = await ouvrir(nav, s, 'enregistrements-r2.html', lg, 390);
  ok((fr ? /Arrêté par vous/ : /Stopped by you/).test(await v.main.locator('.ph p').innerText()), lg + ' tout arrêté : dit en tête de page');
  ok(!await deborde(v.pr), lg + ' enregistrements : pas de débordement à 390 px');
  await v.main.locator('[data-marche]').click();
  ok((fr ? /30 jours gardés.*2 jours de fichiers plus vieux seront supprimés/ : /30-day retention.*2 older days of files will be deleted/).test(await v.pr.locator('dialog[open]').innerText()), lg + ' reprise : suppression dite avant');
  await v.pr.locator('dialog[open] [data-non]').click();
  eq(s.envois, [], lg + ' reprise annulée : rien ne part');
  s.sansFichier = true; s.vieux = [];
  await v.pr.reload();
  await v.main.locator('.vide', { hasText: fr ? 'Arrêté par vous' : 'Stopped by you' }).waitFor();
  ok(true, lg + ' sans fichier : arrêt dit, pas de fichier promis');
  await v.ctx.close();
  // Changer le dépôt d'un enregistrement arrêté ne le rallume pas.
  v = await ouvrir(nav, s, 'enregistrements-r1.html', lg);
  await v.main.locator('[data-depot] input').fill('archives:autre');
  await v.main.locator('[data-valider-depot]').click();
  await v.pr.locator('dialog[open] [data-oui]').click();
  await v.pr.waitForFunction((l) => document.querySelector('[data-lang="' + l + '"] [data-message-depot]').textContent, lg);
  await v.main.locator('[data-message-depot] [role=status]').waitFor();
  eq(s.sortie('toit', 1).enabled, false, lg + ' dépôt changé pendant l\'arrêt : toujours arrêté');
  await v.ctx.close();
  // État › Liaisons : ni panne ni alerte.
  v = await ouvrir(nav, s, 'etat-liaisons.html', lg);
  const t = await v.main.innerText();
  eq((t.match(fr ? /Arrêté par vous/g : /Stopped by you/g) || []).length, 6, lg + ' liaisons : les trois enregistrements « arrêté par vous », tableau et détail');
  await v.ctx.close();
}

async function reglages(nav, lg) {
  const fr = lg === 'fr', s = station();
  s.journal = [{ at_utc: new Date().toISOString(), what: 'sortie rinex rinex-toit de la chaîne toit suspendue' }];
  const { ctx, pr, main } = await ouvrir(nav, s, 'reglages.html', lg), bloc = main.locator('#enregistrement'), sw = bloc.locator('[role=switch]');
  eq(await sw.count(), 2, lg + ' réglages : un interrupteur par enregistrement');
  ok((await main.locator('.save').innerText()).includes(fr ? 'Enregistrement RINEX du récepteur toit arrêté' : 'RINEX recording of receiver toit stopped'), lg + ' réglages : arrêt lisible dans le journal');
  ok((fr ? /diffusion des corrections continue, sans redémarrage/ : /Corrections keep being broadcast, with no restart/).test(await bloc.innerText()), lg + ' réglages : effet dit avant le clic');
  // Dossier nommé seulement s'il faut distinguer deux enregistrements du même format.
  const titres = () => sw.evaluateAll((l) => l.map((x) => x.getAttribute('aria-label')));
  eq(await titres(), fr ? ['Enregistrer les mesures · RINEX', 'Enregistrer les mesures · RTCM brut'] : ['Record measurements · RINEX', 'Record measurements · Raw RTCM'], lg + ' réglages : formats seuls');
  ok((fr ? /redémarrage de la Station, nécessaire pour la plupart des réglages/ : /needed for most settings/).test(await main.locator('.ph').first().innerText()), lg + ' réglages : redémarrage pour la plupart des réglages');
  // Carte : les enregistrements en marche, puis ceux arrêtés.
  const marche = async () => (await bloc.locator('h2').first().locator('..').innerText()).replace(/\s+/g, ' ');
  ok((await marche()).includes(fr ? 'fichiers RINEX · fichiers RTCM' : 'RINEX files · RTCM files'), lg + ' réglages : les deux en marche (' + await marche() + ')');
  // RTCM brut : la suite de l'heure s'ajoute au même fichier ; RINEX : nouveau fichier.
  await sw.nth(1).click();
  let texte = await bloc.innerText();
  ok((fr ? /la suite de l’heure ira dans le même fichier/ : /the rest of the hour goes into the same file/).test(texte) && !/nouveau fichier|new file/.test(texte), lg + ' réglages : RTCM brut, même fichier annoncé');
  await sw.nth(1).click(); await sw.nth(0).click();
  texte = await bloc.innerText();
  ok((fr ? /la suite ira dans un nouveau fichier/ : /continues in a new file/).test(texte) && !/même fichier|same file/.test(texte), lg + ' réglages : RINEX, nouveau fichier annoncé');
  ok((fr ? /Arrêté par vous/ : /Stopped by you/).test(await bloc.innerText()), lg + ' réglages : arrêté');
  ok((await main.locator('.save').innerText()).includes(fr ? 'sans redémarrage' : 'with no restart'), lg + ' réglages : pas de redémarrage annoncé');
  const jours = main.locator('[data-k="toit:keep_days"]');
  await jours.fill('20'); await jours.press('Tab');
  ok((await main.locator('.save').innerText()).includes(fr ? 'redémarre une fois' : 'restarts once'), lg + ' réglages : redémarrage annoncé avec un autre changement');
  await jours.fill('30'); await jours.press('Tab');
  await main.locator('[data-ra="enregistrer"]').click();
  await main.locator('.save', { hasText: fr ? 'arrêt de l’enregistrement demandé, la diffusion continue' : 'stop of the recording requested, broadcasting continues' }).waitFor();
  eq(s.envois, [['/api/settings/apply', { change: { op: 'output_enable', pipeline: 'toit', index: 1, enabled: false } }]], lg + ' réglages : ce seul changement');
  eq([s.sortie('toit', 0).enabled, s.sortie('toit', 2).enabled], [true, true], lg + ' réglages : caster et RTCM brut intacts');
  await ctx.close();
  s.pipelines[0].outputs.push({ ...s.sortie('toit', 1), index: 3, dir: 'rinex-bis', enabled: true });
  const deux = await ouvrir(nav, s, 'reglages.html', lg);
  eq((await deux.main.locator('#enregistrement [role=switch]').evaluateAll((l) => l.map((x) => x.getAttribute('aria-label').split(' · ').slice(1).join(' · ')))), ['RINEX · rinex-toit', fr ? 'RTCM brut' : 'Raw RTCM', 'RINEX · rinex-bis'], lg + ' réglages : dossier dit pour deux RINEX');
  await deux.ctx.close();
  s.pipelines[0].outputs.pop();
  // RINEX arrêté, RTCM brut en marche : la carte nomme celui qui enregistre.
  let v = await ouvrir(nav, s, 'reglages.html', lg);
  const carte = (await v.main.locator('#enregistrement h2').first().locator('..').innerText()).replace(/\s+/g, ' ');
  ok(carte.includes(fr ? 'fichiers RTCM · RINEX arrêté par vous' : 'RTCM files · RINEX stopped by you') && !/fichiers RINEX|RINEX files/.test(carte), lg + ' réglages : enregistrement en marche nommé (' + carte + ')');
  // Reprise qui supprime de vieux fichiers : même confirmation que dans Enregistrements, avec le nombre de jours.
  s.vieux = [40, 41]; s.envois = [];
  const dlg = v.pr.locator('dialog[open]'), rendre = v.main.locator('[data-ra="enregistrer"]');
  await v.main.locator('#enregistrement [role=switch]').nth(0).click();
  await rendre.click();
  ok((fr ? /30 jours gardés.*2 jours de fichiers plus vieux seront supprimés/ : /30-day retention.*2 older days of files will be deleted/).test(await dlg.innerText()), lg + ' réglages, reprise : suppression dite avant');
  await dlg.locator('[data-non]').click();
  eq(s.envois, [], lg + ' réglages, reprise annulée : rien ne part');
  // Durée changée en même temps : le compte suit la nouvelle durée.
  const duree = v.main.locator('[data-k="toit:keep_days"]');
  await duree.fill('40'); await duree.press('Tab');
  await rendre.click();
  ok((fr ? /40 jours gardés.*1 jour de fichiers plus vieux sera supprimé/ : /40-day retention.*1 older day of files will be deleted/).test(await dlg.innerText()), lg + ' réglages, reprise et durée : compte juste');
  await dlg.locator('[data-non]').click();
  await duree.fill('30'); await duree.press('Tab');
  // Liste des fichiers illisible : la suppression est dite, sans nombre.
  s.api = { '/api/records': { partial: true, recordings: [] } };
  await rendre.click();
  ok((fr ? /fichiers plus vieux seront supprimés/ : /older files will be deleted/).test(await dlg.innerText()), lg + ' réglages, reprise : dite même sans la liste des fichiers');
  await dlg.locator('[data-oui]').click();
  await v.main.locator('.save', { hasText: fr ? 'mesures a repris' : 'recording has resumed' }).waitFor();
  eq(s.envois, [['/api/settings/apply', { change: { op: 'output_enable', pipeline: 'toit', index: 1, enabled: true } }]], lg + ' réglages, reprise confirmée : ce seul changement');
  await v.ctx.close();
  // Rien à supprimer : aucune question.
  s.api = null; s.vieux = []; s.envois = []; s.sortie('toit', 1).enabled = false;
  v = await ouvrir(nav, s, 'reglages.html', lg);
  await v.main.locator('#enregistrement [role=switch]').nth(0).click();
  await v.main.locator('[data-ra="enregistrer"]').click();
  await v.main.locator('.save', { hasText: fr ? 'mesures a repris' : 'recording has resumed' }).waitFor();
  eq(s.envois.length, 1, lg + ' réglages, reprise sans vieux fichier : envoyée sans question');
  await v.ctx.close();
}

// Arrêt pas encore fini : aucune page ne dit le fichier fermé, ni l'enregistrement en marche.
async function fermeture(nav, lg) {
  const fr = lg === 'fr';
  for (const attend of ['file', 'clock', 'space', 'silent', 'error', 'unreadable']) {
    const s = station();
    s.attend = attend; s.sortie('toit', 1).enabled = false;
    const disque = { silent: fr ? /Arrêté par vous\. Le disque des enregistrements ne répond plus : les dernières mesures attendent en mémoire/ : /Stopped by you\. The recordings disk has stopped responding: the latest measurements are waiting in memory/,
      error: fr ? /Arrêté par vous\. Le disque refuse l’écriture : le dernier fichier n’est pas publié\. Ses mesures sont gardées sur le disque/ : /Stopped by you\. The disk refuses to be written: the last file is not published\. Its measurements are kept on the disk/,
      unreadable: fr ? /Arrêté par vous\. Le dernier fichier n’a pas pu être publié et ses mesures ne se lisent plus/ : /Stopped by you\. The last file could not be published and its measurements can no longer be read/ };
    const dit = disque[attend] ? disque[attend] : attend === 'space' ? (fr ? /Arrêté par vous\. Plus de place : les dernières mesures sont gardées, mais pas encore publiées/ : /Stopped by you\. No room left: the latest measurements are kept, but not published yet/) : attend === 'file' ? (fr ? /Arrêt en cours\. Le fichier en cours se ferme/ : /Stopping\. The current file is being closed/)
      : (fr ? /Arrêté par vous\. Les dernières mesures attendent.*heure.*Laissez la Station allumée/ : /Stopped by you\. The latest measurements are waiting.*time.*Leave the Station on/);
    let v = await ouvrir(nav, s, 'enregistrements.html', lg);
    const ligne = await v.main.locator('#enr-marche [data-etat-enr]').nth(0).innerText();
    ok(dit.test(ligne) && !PANNE.test(ligne), lg + ' enregistrements, ' + attend + ' : dit (' + ligne + ')');
    await v.ctx.close();
    v = await ouvrir(nav, s, 'reglages.html', lg);
    ok(dit.test(await v.main.locator('#enregistrement').innerText()), lg + ' réglages, ' + attend + ' : dit');
    const entete = await v.main.locator('#enregistrement h2').first().locator('..').innerText();
    eq((fr ? /RINEX : arrêt en cours/ : /RINEX: stopping/).test(entete), attend === 'file', lg + ' réglages, ' + attend + ' : carte d\'accord avec la ligne (' + entete.replace(/\s+/g, ' ') + ')');
    await v.ctx.close();
    v = await ouvrir(nav, s, 'etat-liaisons.html', lg);
    const t = await v.main.innerText();
    eq((t.match(fr ? /Arrêt en cours/g : /Stopping/g) || []).length, 2, lg + ' liaisons, ' + attend + ' : « arrêt en cours », tableau et détail');
    await v.ctx.close();
  }
}

// Disque des enregistrements qui ne répond plus : dit en clair par chaque page, jamais « en marche ».
async function disqueMuet(nav, lg) {
  const fr = lg === 'fr', dit = fr ? /Le disque des enregistrements ne répond plus : les mesures attendent en mémoire\. La diffusion continue\./ : /The recordings disk has stopped responding: the measurements are waiting in memory\. Broadcasting continues\./;
  const s = station();
  s.muet = true;
  let v = await ouvrir(nav, s, 'reglages.html', lg);
  ok(dit.test(await v.main.locator('#enregistrement').innerText()), lg + ' réglages, disque muet : dit');
  await v.ctx.close();
  v = await ouvrir(nav, s, 'enregistrements.html', lg);
  ok(dit.test(await v.main.locator('#enr-marche [data-etat-enr]').nth(0).innerText()), lg + ' enregistrements, disque muet : dit par l\'interrupteur');
  await v.ctx.close();
  s.listeMuette = true;
  v = await ouvrir(nav, s, 'enregistrements.html', lg);
  ok(dit.test(await v.main.innerText()), lg + ' enregistrements, liste refusée : dit');
  ok(!await deborde(v.pr), lg + ' enregistrements, disque muet : pas de débordement');
  await v.ctx.close();
  // La cloche, d'après la classe du constat.
  s.api = { '/api/agents': { running: true, step_s: 30, agents: [], events: [], diagnoses: [{ class: 'place.muet', key: 'place.muet:toit', family: 'place.muet', level: 'critical',
    title: 'Disque des enregistrements : il ne répond plus', cause: 'la diffusion continue et les mesures attendent en mémoire', actions: ['Vérifier le disque et son câble'], chains: ['toit'], evidence: [], agents: ['archives'], scope: 'chain' }] } };
  for (const page of ['accueil.html', 'diagnostics.html']) {
    v = await ouvrir(nav, s, page, lg);
    await v.main.getByText(fr ? 'Disque des enregistrements : il ne répond plus' : 'Recordings disk not responding').first().waitFor();
    ok(await v.main.getByText(fr ? 'Disques et données' : 'Disks and data', { exact: true }).count() > 0, lg + ', ' + page + ' : disque muet dit, avec un lien vers les disques');
    await v.ctx.close();
  }
}

// Menu au téléphone : chaque mot entier, sur une seule ligne.
async function menu(nav, lg) {
  for (const largeur of [360, 390]) {
    const { ctx, pr } = await ouvrir(nav, station(), 'enregistrements.html', lg, largeur);
    const mots = await pr.locator('[data-lang="' + lg + '"] .tabs a').evaluateAll((l) => l.map((a) => {
      const r = document.createRange(), b = a.getBoundingClientRect(), s = a.querySelector('span');
      r.selectNodeContents(s);
      const c = [...r.getClientRects()];
      return [s.textContent, new Set(c.map((x) => Math.round(x.top))).size, c.every((x) => x.left >= b.left && x.right <= b.right)];
    }));
    eq(mots.filter((m) => m[1] !== 1 || !m[2]), [], lg + ' menu à ' + largeur + ' px : chaque mot entier');
    await ctx.close();
  }
}

async function accueil(nav, lg) {
  const fr = lg === 'fr', port = '/dev/serial/by-id/usb-u-blox_F9P-if00';
  const vide = () => {
    const s = station();
    s.pipelines = [];
    s.api = { '/api/vigie': { pipelines: [], max_receivers: 4, receivers: 0, demarrage: { masque: false }, detectes: [
      { path: port, state: 'to_configure', observations: true, reason: 'several', baud: 115200 }, { path: port + '2', state: 'to_configure', observations: true, reason: 'several', baud: 115200 }] } };
    s.ecrire = (c, corps) => { s.envois.push([c, corps]); return { statut: 202, json: { applied: true, restart_in_s: 2 } }; };
    return s;
  };
  const ajout = { op: 'receiver_add', input: { kind: 'serial', device: port, baud: 115200 }, rinex: true };
  for (const [garder, attendu] of [[true, ['/api/settings/apply', { change: ajout }]], [false, ['/api/vigie/settings/apply',
    { changes: [ajout, { op: 'output_enable', pipeline: 'base', index: 0, enabled: false }] }]]]) {
    const s = vide(), { ctx, pr, main } = await ouvrir(nav, s, 'accueil.html', lg, 390), c = main.locator('[data-mesures]');
    ok(await c.isChecked(), lg + ' accueil : « Enregistrer les mesures » cochée');
    ok(/5 (à|to) 10 M[oB]/.test(await main.innerText()), lg + ' accueil : place par jour dite');
    ok(!await deborde(pr), lg + ' accueil : pas de débordement à 390 px');
    if (!garder) await c.uncheck();
    await main.locator('[data-utiliser="0"]').click();
    for (let k = 0; k < 50 && !s.envois.length; k++) await pr.waitForTimeout(100);
    eq(s.envois, [attendu], lg + ' accueil : ajout ' + (garder ? 'avec' : 'sans') + ' enregistrement');
    await ctx.close();
  }
  // Arrêté exprès, hier incomplet : ni « en cours », ni « pas complète », ni alerte.
  const s = station();
  s.pipelines = [s.pipelines[1]]; s.pipelines[0].outputs[1].enabled = false; s.pipelines[0].outputs[0].kind = 'tcp_server';
  const f = (j, e) => ({ day: jour(j), files: [{ name: 'MAT00FRA_R_20263610000_01D_30S_MO.rnx.gz', size: 1, epochs: e, expected_epochs: 2880 }] });
  s.api = { '/api/vigie': { pipelines: [{ id: 'mat', label: 'Mât sud' }], max_receivers: 4, receivers: 1, demarrage: { masque: false }, detectes: [], recording_days: [] },
    '/api/position': { pipelines: [{ id: 'mat', declared: false }] }, '/api/records': { recordings: [{ pipeline: 'mat', kind: 'rinex', index: 1, days: [f(0, 400), f(1, 1200)] }] } };
  for (const attend of [null, 'clock']) {
    s.attend = attend;
    const { ctx, main } = await ouvrir(nav, s, 'accueil.html', lg);
    const debut = main.locator('.demarrage');
    await debut.waitFor();
    const t = await debut.innerText();
    ok((fr ? /Enregistrement des mesures arrêté par vous/ : /Measurement recording stopped by you/).test(t), lg + ' accueil' + (attend ? ', fermeture en cours' : '') + ' : arrêté par vous');
    ok(!/Enregistrement en cours|Recording for|n’est pas complète|incomplete/.test(t), lg + ' accueil' + (attend ? ', fermeture en cours' : '') + ' : ni « en cours », ni journée incomplète');
    ok(!PANNE.test(await main.innerText()), lg + ' accueil' + (attend ? ', fermeture en cours' : '') + ' : aucune alerte pour un arrêt voulu');
    await ctx.close();
  }
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try {
    for (const lg of ['fr', 'en']) for (const f of [enregistrements, autres, reglages, fermeture, disqueMuet, menu, accueil]) {
      try { await f(nav, lg); } catch (e) { echecs++; console.log('ÉCHEC ' + lg + ' ' + f.name + ' : ' + String(e.stack).split('\n').slice(0, 9).join('\n')); }
    }
  } finally { await nav.close(); }
  console.log(n + ' vérifications, ' + echecs + ' échec(s)');
  process.exit(echecs ? 1 : 0);
})();

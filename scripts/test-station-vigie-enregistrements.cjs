// SPDX-License-Identifier: AGPL-3.0-or-later
// Pages « Enregistrements » de l'interface Vigie de la Station C (/vigie/enregistrements.html et
// /vigie/enregistrements-rN.html), dans Chromium, contre la vraie Station C lancée par
// c_port/station-reseau/tools/essai_vigie_station.py sur 127.0.0.1 (faux récepteurs, flux RTCM
// simulé, une sortie « file » par chaîne) ; toute autre adresse est refusée. Politique de sécurité en
// mode bloquant (en-têtes de la Station) : aucune violation ni erreur de script permise.
//
// Vérifie, chaque valeur comparée aux réponses de l'API de la même Station :
//  - tête, sous-onglets (un par récepteur), stockage (/api/monitor), tuiles,
//    tableau des fichiers (/api/records), recherche, période, choix du récepteur (page rN),
//    téléchargement d'un fichier (/api/records/file) et de la journée ;
//  - dépôt : « Désactivé » sans envoi réglé (état vrai de la Station d'essai) ; puis une sortie RINEX
//    avec dépôt ajoutée par l'API des réglages (POST /api/settings/apply, recording_set ; la Station
//    s'arrête pour redémarrer, l'essai la relance avec --binaire, comme le ferait systemd) :
//    « Vide » tant que le journal d'envoi n'existe pas (état vrai), puis, journal d'envoi écrit dans
//    son dossier (un envoi réussi, un échec, comme les écrit la Station), tuiles, encadré d'échec et
//    bouton « Réessayer » (POST /api/records/push/retry, propre au C : un nouvel essai lancé) ;
//  - fonctions de l'ancien écran (après <!-- vigie:ajouts -->) : jours par sortie, heures manquantes,
//    contrôle RINEX d'un fichier (/api/records/check, fichier RINEX public tlsg-galileo-extrait.rnx
//    compressé), suppression d'un fichier (dialogue : annuler, puis confirmer), d'une sélection de
//    jours, « Faire de la place » (valeur refusée, puis purge réelle d'un jour vieux de 40 jours) ;
//  - « Inconnu » quand /api/records ou /api/records/push répondent en erreur (réponses coupées par
//    l'essai), « Désactivé » quand aucune sortie n'enregistre ;
//  - anglais, téléphone (360 px, sans défilement horizontal).
// Les écritures (mot de passe de la Station d'essai, réglage, fichiers d'essai) ne visent que la
// Station d'essai et son dossier jetable (--dossier).
// Usage : node scripts/test-station-vigie-enregistrements.cjs --station http://127.0.0.1:PORT
//           --dossier DOSSIER_DE_LA_STATION --binaire EXÉCUTABLE_DE_LA_STATION
'use strict';
// Playwright complet, ou « playwright-core » seul avec le Chrome de la machine (CSP_CHROME : CI).
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const assert = require('assert');
const fs = require('fs');
const path = require('path');
const zlib = require('zlib');
const { spawn } = require('child_process');

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1' || !a.dossier ||
      !fs.existsSync(path.join(a.dossier, 'station.toml')) || !a.binaire || !fs.existsSync(a.binaire)) {
    console.error('usage : node scripts/test-station-vigie-enregistrements.cjs --station http://127.0.0.1:PORT --dossier DOSSIER --binaire BIN');
    process.exit(2);
  }
  return a;
}
let n = 0;
function eq(obtenu, attendu, quoi) { n++; assert.strictEqual(obtenu, attendu, quoi + ' : « ' + obtenu + ' »'); console.log('ok    ' + quoi); }
function ok(cond, quoi) { n++; assert(cond, quoi); console.log('ok    ' + quoi); }
const deux = (x) => String(x).padStart(2, '0');
const jourUtc = (ms) => { const d = new Date(ms); return d.getUTCFullYear() + deux(d.getUTCMonth() + 1) + deux(d.getUTCDate()); };
const quantieme = (ms) => { const d = new Date(ms); return String(Math.floor((Date.UTC(d.getUTCFullYear(), d.getUTCMonth(), d.getUTCDate()) - Date.UTC(d.getUTCFullYear(), 0, 1)) / 86400e3) + 1).padStart(3, '0'); };
// Mot de passe factice de la Station d'essai jetable (exception étroite dans .gitleaks.toml).
const MDP = 'essai-vigie-enregistrements-' + process.pid;
const RINEX = path.join(__dirname, '..', 'oracle', 'crates', 'gnss-engine', 'tests', 'data', 'tlsg-galileo-extrait.rnx');

// Période lue dans le nom : les parties suivantes (« -2 ») ont celle de la première.
{
  const page = path.join(__dirname, '..', 'c_port', 'station-reseau', 'vigie', 'enregistrements.js');
  const src = fs.readFileSync(page, 'utf8');
  const f = /function periodeDe\(nom, day\) \{[\s\S]*?\n  \}\n/.exec(src);
  ok(f, 'fonction periodeDe trouvée');
  const periodeDe = new Function(f[0] + 'return periodeDe;')();
  for (const [un, deuxieme] of [
    ['BASE00FRA_R_20263361500_01H_01S_MO.rnx.gz', 'BASE00FRA_R_20263361500_01H-2_01S_MO.rnx.gz'],
    ['BASE00FRA_R_20263360000_01D_MN.rnx', 'BASE00FRA_R_20263360000_01D-12_MN.rnx'], ['15.rtcm3', '15-2.rtcm3']]) {
    const p = periodeDe(un, '20261202');
    ok(p && p.end > p.start, 'période de ' + un);
    eq(JSON.stringify(periodeDe(deuxieme, '20261202')), JSON.stringify(p), 'même période pour ' + deuxieme);
  }
}

(async () => {
  const a = args();
  const base = a.station;
  const lire = async (c) => (await fetch(base + c)).json();
  let relancee = null; // Station relancée par l'essai après le redémarrage demandé par le réglage
  const pause = (ms) => new Promise((r) => setTimeout(r, ms));
  const repond = async () => { try { return (await fetch(base + '/api/status')).ok; } catch (e) { return false; } };
  const navig = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  const ctx = await navig.newContext({ viewport: { width: 1440, height: 900 }, locale: 'fr-FR', timezoneId: 'Europe/Paris', acceptDownloads: true });
  await ctx.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
  const pr = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(pr);
  const fautes = [];
  let coupe = false; // réponses coupées exprès : leurs erreurs de chargement sont attendues
  pr.on('console', (m) => {
    if (coupe && /^Failed to load resource: the server responded with a status of 50\d/.test(m.text())) return;
    if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(m.text());
  });
  pr.on('pageerror', (e) => fautes.push('erreur de script : ' + e.message));
  const fr = pr.locator('[data-lang="fr"]');
  const ecrire = (chemin, corps) => pr.evaluate(async ({ c, b }) => {
    const r = await fetch(c, { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify(b), credentials: 'same-origin' });
    return { s: r.status, j: await r.json().catch(() => null) };
  }, { c: chemin, b: corps });
  const ouvrir = async (page) => {
    await pr.goto(base + '/vigie/' + page);
    await fr.locator('main h1').waitFor();
    await pr.waitForFunction(() => !document.querySelector('[data-lang="fr"] main .chg, [data-lang="fr"] main [aria-busy=true]'), null, { timeout: 10000 }).catch(() => {});
  };
  const section = (titre) => fr.locator('main section.p', { has: pr.locator('h2, h3', { hasText: titre }) }).first();
  const attendre = (f, quoi, t = 20000) => pr.waitForFunction(f, null, { timeout: t }).catch(() => { throw new Error('attente : ' + quoi); });
  try {
    const vg = await lire('/api/vigie');
    ok(!('mode' in vg) && vg.max_receivers === 4, 'une seule Station, tout pro d\'origine : /api/vigie sans « mode », 4 récepteurs au plus');
    const chs = vg.pipelines;
    const nomRx = (k) => chs[k].label || 'Récepteur ' + (k + 1);

    // Mot de passe de la Station d'essai (les écritures le demandent ; même origine, cookie de session).
    await pr.goto(base + '/vigie/enregistrements.html');
    const mdp = await ecrire('/api/login/setup', { password: MDP });
    ok(mdp.s === 200 || mdp.s === 204, 'mot de passe choisi pour la Station d\'essai (' + mdp.s + ')');

    // ---- page « Tous les récepteurs »
    await ouvrir('enregistrements.html');
    eq((await fr.locator('main h1').innerText()).trim(), 'Enregistrements', 'titre');
    const subs = fr.locator('nav.subs a');
    eq(await subs.count(), 1 + chs.length, 'sous-onglets : « Tous » et un par récepteur');
    for (let k = 0; k < chs.length; k++) eq(await subs.nth(k + 1).getAttribute('href'), 'enregistrements-r' + (k + 1) + '.html', `sous-onglet du récepteur ${k + 1}`);

    ok(await fr.locator('main').evaluate(el => {
      const repere = [...el.childNodes].find(n => n.nodeType === Node.COMMENT_NODE && n.data.trim() === 'vigie:ajouts');
      return !!repere && !!(repere.compareDocumentPosition(el.querySelector('#enr-campagne')) & Node.DOCUMENT_POSITION_FOLLOWING);
    }), 'la prévision de campagne se place après la maquette Vigie');
    let rec = await lire('/api/records');
    const mesure = await lire('/api/records?campaign=1');
    ok(!rec.campaign && mesure.campaign && mesure.campaign.storage && mesure.campaign.storage.reserve > 0 &&
      mesure.recordings.length >= 2 && mesure.recordings.every(s => s.storage && s.storage.active &&
        s.storage.volume === mesure.campaign.storage.volume && s.storage.free > 0),
    'campagne : la vraie Station rattache les deux sorties et les journaux au même volume, sur demande');

    // Capacités reproductibles et date de la Station distincte du navigateur.
    const go = 1e9;
    const volume = (id) => ({ volume: id, system: id === 1, free: 10 * go, reserve: go, committed: 0, active: true, push: false });
    const brut = { pipeline: 'toit', index: 0, kind: 'rtcm', storage: volume(1),
      days: [{ day: '20271231', size: 2 * go }, { day: '20280101', size: 8 * go }] };
    const rinex = { pipeline: 'mat', index: 1, kind: 'rinex', storage: { ...volume(1), push: true },
      days: [{ day: '20271231', size: go, files: [{ name: 'en-attente.rnx', size: go }] }] };
    const campagne = { campaign: { now_ms: Date.UTC(2028, 0, 1, 12), storage: volume(1), logs: { bytes: 0, days: 7, available: 3, total: 5 } },
      recordings: [brut, rinex], partial: false };
    const depotCampagne = { outputs: [{ pipeline: 'mat', index: 1, push: true, report: { recent: [] } }] };
    await pr.route('**/api/records?campaign=1', r => r.fulfill({ json: campagne }));
    await pr.route('**/api/records/push?*', r => r.fulfill({ json: depotCampagne }));
    const prevoir = async (fin = '2028-01-05') => {
      await fr.locator('#enr-fin').fill(fin);
      await fr.locator('[data-campagne]').click();
      await fr.locator('[data-prevision] > *').first().waitFor({ timeout: 5000 });
      return fr.locator('[data-prevision]').innerText();
    };
    ok((await prevoir('2028-01-01')).includes('Choisissez une date'), 'campagne : fin passée sur la Station');
    ok((await prevoir('2028-01-02')).includes('Fin le 2 janvier 2028 · 1 jour prévu'),
      'campagne : confirmation de la date UTC en toutes lettres et journée entamée comptée en entier');
    const deficit = await prevoir();
    ok(/Journaux disponibles\s+3\/5/.test(deficit) && deficit.includes('journal absent'), 'campagne : les journaux absents sont signalés');
    ok(deficit.includes('Il manque · 3,0 Go') && /Sans confirmation du dépôt\s+1,0 Go/.test(deficit),
      'campagne : quatre jours à 2 + 1 Go, 9 Go après réserve, le fichier en attente ne compte pas deux fois');
    depotCampagne.outputs[0].journal = 'unreadable';
    const inconnu = await prevoir();
    ok(inconnu.includes('État des transferts incomplet') && inconnu.includes('Il manque · 3,0 Go'),
      'campagne : le journal de transfert illisible ne libère aucune place');
    delete depotCampagne.outputs[0].journal;
    brut.storage.active = false;
    ok((await prevoir()).includes('Marge prévue · 5,0 Go'), 'campagne : arrêt de la sortie RTCM');
    brut.storage.active = true;
    rinex.storage.volume = 2;
    rinex.storage.system = false;
    const deuxVolumes = await prevoir();
    ok(deuxVolumes.includes('Marge prévue · 1,0 Go') && deuxVolumes.includes('Marge prévue · 5,0 Go'),
      'campagne : une marge distincte sur chaque volume');
    campagne.campaign.logs.bytes = 7 * go;
    rinex.storage.committed = go;
    const charges = await prevoir();
    ok(charges.includes('Il manque · 3,0 Go') && charges.includes('Marge prévue · 4,0 Go'),
      'campagne : journaux sur le volume système et place réservée pour terminer le RINEX');
    await pr.setViewportSize({ width: 360, height: 800 });
    ok(await pr.evaluate(() => document.documentElement.scrollWidth <= 360), 'campagne : deux volumes lisibles sur téléphone');
    await pr.setViewportSize({ width: 1440, height: 900 });
    campagne.campaign.logs = null;
    const sansLogs = await prevoir();
    ok(sansLogs.includes('Historique insuffisant pour Journaux de la Station') && sansLogs.includes('Marge prévue · 4,0 Go'),
      'campagne : les journaux absents laissent le second volume mesurable');
    rinex.days = [];
    ok((await prevoir()).includes('Historique insuffisant pour RINEX'), 'campagne : historique absent');
    campagne.partial = true;
    ok((await prevoir()).includes('Liste des fichiers incomplète'), 'campagne : historique tronqué');
    campagne.partial = false;
    rinex.storage.reserve = null;
    ok((await prevoir()).includes('réserve n’a pas pu être mesurée'), 'campagne : réserve inconnue');
    rinex.storage = null;
    const absent = await prevoir();
    ok(absent.includes('table de montages') && !absent.includes('Marge prévue'), 'campagne : volume inconnu sans verdict partiel');
    await pr.unroute('**/api/records?campaign=1');
    await pr.unroute('**/api/records/push?*');
    const ids = chs.map((c) => c.id);
    const auj = jourUtc(Date.now());
    const fichiersDe = (r, filtre) => r.recordings.filter((s) => ids.includes(s.pipeline) && (!filtre || filtre(s)))
      .flatMap((s) => s.days.flatMap((d) => d.files.map((f) => ({ s, d: d.day, f }))));
    let tous = fichiersDe(rec);
    const tuiles = fr.locator('main div.p.c3');
    eq(await tuiles.count(), 4, 'quatre tuiles');
    eq((await tuiles.nth(0).locator('.kpi').innerText()).trim(), String(tous.filter((x) => x.d === auj).length), 'tuile « Fichiers aujourd\'hui » (jour UTC de /api/records)');
    const tTxt = await tuiles.nth(1).innerText();
    ok(tTxt.includes('—') && tTxt.includes('aucun dépôt réglé'), 'tuile « Envoyés » : « — », aucun dépôt réglé');

    // Stockage du boîtier : disque de /api/monitor.
    const mon = await lire('/api/monitor');
    const stock = await fr.locator('main div.p.c12').first().innerText();
    if (mon.host && mon.host.disk_total_gb) ok(/utilisés sur/.test(stock), 'stockage : occupation du disque (/api/monitor)');
    else ok(stock.includes('occupation du disque inconnue'), 'stockage : occupation inconnue, dite');

    // Tableau : fichiers d'aujourd'hui, un par ligne, avec leur récepteur et leur taille.
    const fic = section('Fichiers');
    const lignes = fic.locator('tr[data-ligne]');
    eq(await fr.locator('#enr-periode').inputValue(), '1', 'les sept derniers jours au premier affichage');
    eq(await lignes.count(), Math.min(200, tous.filter(x => x.d >= jourUtc(Date.now() - 6 * 86400e3)).length), 'tableau initial, hier inclus');
    await fr.locator('#enr-periode').selectOption('0');
    const aujF = tous.filter((x) => x.d === auj);
    eq(await lignes.count(), Math.min(200, aujF.length), 'tableau : une ligne par fichier d\'aujourd\'hui');
    ok(aujF.length > 0, 'la Station d\'essai a enregistré des fichiers aujourd\'hui (' + aujF.length + ')');
    const l0 = (await lignes.nth(0).locator('td').allInnerTexts()).map((s) => s.trim());
    const f0 = aujF.find((x) => x.f.name === l0[0]);
    ok(!!f0, 'tableau : le fichier « ' + l0[0] + ' » est dans /api/records');
    eq(l0[1], nomRx(ids.indexOf(f0.s.pipeline)), 'tableau : récepteur du fichier');
    eq(l0[4], 'Pas d\'envoi', 'tableau : envoi « Pas d\'envoi » (sortie sans dépôt)');
    ok((await fic.innerText()).includes(aujF.length + ' aujourd\'hui'), 'tableau : compte d\'aujourd\'hui');

    // Téléchargement d'un fichier : le nom et les octets de la Station.
    const [dl] = await Promise.all([pr.waitForEvent('download'), lignes.nth(0).locator('button[data-fichier]').click()]);
    eq(dl.suggestedFilename(), f0.f.name, 'téléchargement : nom du fichier');
    const octets = fs.readFileSync(await dl.path());
    ok(octets.length > 0 && octets.length >= f0.f.size, 'téléchargement : contenu de /api/records/file (' + octets.length + ' octets)');

    // Recherche, puis période.
    await fr.locator('#enr-cherche').fill('aucun-fichier-ne-porte-ce-nom');
    eq(await fic.locator('tr[data-ligne]:visible').count(), 0, 'recherche : aucun fichier ne correspond');
    ok((await fic.innerText()).includes('0 affiché'), 'recherche : « 0 affiché »');
    await fr.locator('#enr-cherche').fill(f0.f.name);
    ok(await fic.locator('tr[data-ligne]:visible').count() >= 1, 'recherche par nom de fichier');
    await fr.locator('#enr-cherche').fill('');
    await fr.locator('#enr-periode').selectOption('1');
    const depuis = jourUtc(Date.now() - 6 * 86400e3);
    eq(await section('Fichiers').locator('tr[data-ligne]').count(), Math.min(200, tous.filter((x) => x.d >= depuis).length), 'période « 7 derniers jours »');
    await fr.locator('#enr-periode').selectOption('0');

    // Le dépôt se configure sur la sortie RINEX, sans formulaire dans Avancé.
    const dep = section('Dépôt');
    ok((await dep.innerText()).includes('Désactivé : envoi vers le dépôt'), 'dépôt : « Désactivé » (aucun envoi réglé)');

    eq(await dep.locator('a[href="reglages-avance.html"]').count(), 0, 'dépôt : aucun renvoi vers un formulaire absent');
    ok((await dep.innerText()).includes('copie de vos fichiers RINEX') && !/station\.toml|rclone|push/.test(await dep.innerText()), 'dépôt : objectif de la sauvegarde, sans jargon');

    // Choix du récepteur : la page du récepteur.
    const dernier = chs.length;
    await Promise.all([pr.waitForURL('**/enregistrements-r' + dernier + '.html'), fr.locator('#enr-rx').selectOption(String(dernier))]);
    await fr.locator('main h1').waitFor();
    eq((await fr.locator('main h1').innerText()).trim(), 'Enregistrements du récepteur ' + dernier, 'choix du récepteur : page du récepteur ' + dernier);
    const rFichiers = fichiersDe(rec, (s) => s.pipeline === ids[dernier - 1]).filter((x) => x.d === auj);
    eq(await section('Fichiers').locator('tr[data-ligne]').count(), Math.min(200, rFichiers.length), 'page du récepteur : ses fichiers seulement');
    eq(await fr.locator('nav.subs a[aria-current=page]').getAttribute('href'), 'enregistrements-r' + dernier + '.html', 'page du récepteur : sous-onglet actif');
    if (chs.length < 4) {
      await ouvrir('enregistrements-r' + (chs.length + 1) + '.html');
      ok((await fr.locator('main').innerText()).includes('écepteur ' + (chs.length + 1)), 'page d\'un récepteur absent (récepteur ' + (chs.length + 1) + ') : dit');
    }

    // ---- sortie RINEX avec dépôt sur le récepteur 1 (réglage de la Station d'essai)
    const id1 = ids[0], dirR = 'rinex-' + id1;
    const reg = await ecrire('/api/settings/apply', { change: { op: 'recording_set', pipeline: id1, kind: 'rinex', dir: dirR, push: 'depot:essai' } });
    ok(reg.s === 200 || reg.s === 202, 'réglage : sortie RINEX avec dépôt ajoutée au récepteur 1 (' + reg.s + (reg.j && reg.j.error ? ' ' + reg.j.error : '') + ')');
    eq(reg.j && reg.j.restart_in_s, 2, 'réglage : la Station redémarre dans 2 s');
    for (let i = 0; i < 100 && (await repond()); i++) await pause(200);
    ok(!(await repond()), 'la Station s\'est arrêtée pour redémarrer');
    const journal = fs.openSync(path.join(a.dossier, 'station-relance.log'), 'a');
    relancee = spawn(a.binaire, ['--config', path.join(a.dossier, 'station.toml')], { cwd: a.dossier, env: require('./vigie-environnement.cjs')(a.dossier), stdio: ['ignore', journal, journal] });
    for (let i = 0; i < 150 && !(await repond()); i++) await pause(200);
    ok(await repond(), 'Station relancée avec le nouveau réglage');
    await pr.goto(base + '/vigie/enregistrements.html');
    const cx = await ecrire('/api/login', { password: MDP });
    ok(cx.s === 200 || cx.s === 204, 'reconnexion avec le mot de passe de la Station d\'essai (' + cx.s + ')');
    let sortie = null;
    for (let i = 0; i < 100 && !sortie; i++) {
      rec = await lire('/api/records');
      sortie = rec.recordings.find((s) => s.pipeline === id1 && s.kind === 'rinex') || null;
      if (!sortie) await pr.waitForTimeout(200);
    }
    ok(!!sortie, 'la sortie RINEX est listée par /api/records');
    await ouvrir('enregistrements.html');
    ok((await section('Dépôt').innerText()).includes('Les envois vers le dépôt apparaîtront ici au premier envoi.'), 'dépôt : « Vide » tant qu\'aucun envoi n\'est noté (journal absent)');

    ok((await fr.locator('#aide-depot').innerText()).includes('sudo -u rtkc -H rclone config'), 'dépôt : réglage pour le compte du service');

    // Fichiers RINEX d'hier (heures 10 et 11, 12 absente, 13) et journal d'envoi, dans le dossier de la sortie.
    const hier = Date.now() - 86400e3, jh = jourUtc(hier), q = quantieme(hier);
    const mp = id1.toUpperCase().padEnd(4, '0').slice(0, 4);
    const nomH = (h) => `${mp}00FRA_R_${new Date(hier).getUTCFullYear()}${q}${deux(h)}00_01H_01S_MO.rnx.gz`;
    const dossierR = path.resolve(a.dossier, sortie.dir), dj = path.join(dossierR, jh);
    fs.mkdirSync(dj, { recursive: true });
    const gz = zlib.gzipSync(fs.readFileSync(RINEX));
    for (const h of [10, 11, 13]) fs.writeFileSync(path.join(dj, nomH(h)), gz);
    const at = (h) => new Date(Date.UTC(new Date(hier).getUTCFullYear(), new Date(hier).getUTCMonth(), new Date(hier).getUTCDate(), h + 1, 2)).toISOString().replace(/\.\d{3}Z$/, 'Z');
    fs.writeFileSync(path.join(dossierR, 'push.jsonl'),
      JSON.stringify({ at_utc: at(10), file: nomH(10), to: 'depot:essai/' + jh + '/' + nomH(10), ok: true, error: null }) + '\n' +
      JSON.stringify({ at_utc: at(11), file: nomH(11), to: 'depot:essai/' + jh + '/' + nomH(11), ok: false, error: 'rclone copyto : quota dépassé' }) + '\n');
    await ouvrir('enregistrements.html');
    const push = await lire('/api/records/push?limit=500');
    const po = push.outputs.find((p) => p.pipeline === id1 && p.push);
    eq(po.report.sent + '/' + po.report.failed, '1/1', '/api/records/push : un envoi réussi, un échec');
    await fr.locator('#enr-periode').selectOption('1');
    const fic2 = section('Fichiers');
    const etatDe = async (nom) => (await fic2.locator('tr[data-ligne]', { hasText: nom }).locator('td').nth(4).innerText()).trim();
    eq(await etatDe(nomH(10)), 'Envoyé', 'tableau : fichier envoyé (journal d\'envoi)');
    eq(await etatDe(nomH(11)), 'Échec', 'tableau : fichier en échec');
    eq(await etatDe(nomH(13)), 'En attente', 'tableau : fichier plus récent que le dernier envoi : en attente');
    eq((await tuiles.nth(3).locator('.kpi').innerText()).trim(), '1', 'tuile « En échec » : 1');
    const dep2 = await section('Dépôt').innerText();
    ok(dep2.includes('depot:essai') && dep2.includes('rclone, un fichier à la fois'), 'dépôt : destination et méthode (réglage push)');
    ok(dep2.includes('rclone copyto : quota dépassé'), 'dépôt : motif de l\'échec, tel que noté par la Station');
    await section('Dépôt').locator('[data-reessayer]').click();
    await attendre(() => /Nouvel essai lancé\./.test(document.querySelector('[data-lang="fr"] main').innerText), '« Réessayer »');
    ok(true, '« Réessayer » : POST /api/records/push/retry, un nouvel essai lancé');

    // Entrées de l'index depuis une autre page, puis depuis cette même page.
    // Les liens ouvrent le détail sans lancer de contrôle ni de suppression.
    const direct = await ctx.newPage();
    await require("./vigie-ouvrir.cjs")(direct);
    direct.on('pageerror', e => fautes.push('journées : ' + e.message));
    const actions = [];
    await direct.route('**/api/**', r => {
      const req = r.request(), route = new URL(req.url()).pathname;
      if (req.method() !== 'GET' || route === '/api/records/check') {
        actions.push(route);
        return r.abort();
      }
      return r.continue();
    });
    // Fichiers de la veille préparés par l'essai : la Station peut écrire en plus celui de l'heure en cours.
    const qcVeille = '[data-qc*="|' + jh + '/"]';
    const details = direct.locator('main #enr-jours');
    await direct.goto(base + '/vigie/enregistrements-r1.html#enr-jours');
    await details.waitFor();
    eq(await details.locator(qcVeille + ':visible').count(), 3, 'raccourci R1 : contrôle disponible pour chaque fichier de la journée');
    ok(await details.evaluate(s => document.activeElement === s && s.getBoundingClientRect().top < innerHeight),
      'raccourci R1 : focus dans la zone des journées');
    const groupe = details.locator('[data-supprsel="' + id1 + '|' + sortie.index + '"]');
    ok(await groupe.isVisible() && await groupe.isDisabled(), 'raccourci : suppression groupée visible mais inactive sans sélection');
    await details.locator('[data-sel="' + id1 + '|' + sortie.index + '|' + jh + '"]').check();
    ok(await groupe.isEnabled(), 'raccourci : la sélection autorise la demande de suppression');
    await direct.goto(base + '/vigie/enregistrements.html');
    await details.waitFor();
    eq(await details.locator('[data-qc]').count(), 0, 'vue ordinaire : journées repliées');
    await direct.goto(base + '/vigie/enregistrements.html#enr-jours');
    await details.locator(qcVeille).first().waitFor();
    eq(await details.locator(qcVeille + ':visible').count(), 3, 'raccourci sur place : journées ouvertes sans changement de page');
    eq(actions.length, 0, 'accès direct : aucun traitement ou changement automatique');
    await direct.close();

    // ---- fonctions de l'ancien écran
    const jours = fr.locator('#enr-jours');
    const blocR = jours.locator('div', { has: pr.locator('h3', { hasText: 'RINEX' }) }).last();
    const ouvrirJ = blocR.locator('[data-ouvrir$="|' + jh + '"]');
    const jTxt = await ouvrirJ.locator('xpath=..').innerText();
    ok(/1 h manquante/.test(jTxt) && jTxt.includes('12:00–13:00'), 'jours : heure manquante signalée (12:00–13:00 UTC)');
    await ouvrirJ.click();
    await attendre(() => document.querySelectorAll('[data-lang="fr"] [data-qc]').length >= 3, 'fichiers du jour ouverts');
    eq(await jours.locator(qcVeille).count(), 3, 'jour ouvert : trois fichiers RINEX, chacun avec « Contrôler »');
    const idQ = (await jours.locator(qcVeille).first().getAttribute('data-qc'));
    const pq = idQ.split('|');
    const qc = await lire('/api/records/check?' + new URLSearchParams({ pipeline: pq[0], index: pq[1], path: pq.slice(2).join('|') }));
    await jours.locator(qcVeille).first().click();
    await jours.locator('[data-qc-res]').waitFor({ timeout: 30000 });
    const qTxt = await jours.locator('[data-qc-res]').innerText();
    ok(qTxt.startsWith(qc.conform ? 'Conforme au format RINEX ' + qc.version : 'Non conforme au format RINEX ' + qc.version + ' : ' + qc.errors + ' erreur'), 'contrôle RINEX : verdict et version de /api/records/check (« ' + qTxt.split('\n')[0] + ' »)');
    const lien = jours.locator('a[download]').first();
    const sat = jours.locator('[data-qc-res] tbody tr');
    eq(await sat.count(), qc.sats.length, 'bilan RINEX : tous les satellites de la réponse');
    ok(await sat.first().isVisible() && (await sat.first().innerText()).includes(qc.sats[0].sat),
      'bilan RINEX : premier satellite visible sans geste supplémentaire');
    ok((await lien.getAttribute('href')).startsWith('/api/records/file?'), 'jour ouvert : lien « Télécharger » vers /api/records/file');

    // Suppression d'un fichier : annuler, puis confirmer.
    const cible = nomH(13);
    const bSup = jours.locator('[data-suppr$="/' + cible + '"]');
    await bSup.click();
    await fr.locator('.dlg[role=dialog]').waitFor();
    await fr.locator('.dlg [data-non]').click();
    ok(fs.existsSync(path.join(dj, cible)), 'suppression annulée : le fichier reste');
    await bSup.click();
    await fr.locator('.dlg [data-oui]').click();
    await attendre(() => /supprimé \(/.test(document.querySelector('[data-lang="fr"] #enr-jours').innerText), 'suppression');
    ok(!fs.existsSync(path.join(dj, cible)), 'suppression d\'un fichier (POST /api/records/delete) : fichier effacé du disque');

    // Jour en cours (UTC) : ni choix ni bouton, et la Station refuse aussi la demande directe.
    const jc = jourUtc(Date.now());
    const enCours = rec.recordings.find((s) => s.pipeline === id1 && s.kind === 'rtcm' && s.days.some((j) => j.day === jc));
    ok(enCours, 'jour en cours : présent dans la sortie RTCM');
    const cleC = id1 + '|' + enCours.index;
    ok(await jours.locator('[data-suppr="' + cleC + '|' + jc + '"]').isDisabled() && await jours.locator('[data-sel="' + cleC + '|' + jc + '"]').isDisabled(),
      'jour en cours : suppression et choix désactivés');
    ok((await jours.innerText()).includes('suppression impossible avant demain'), 'jour en cours : raison écrite');
    const rs = await ctx.request.post(base + '/api/records/delete', { headers: { Origin: base }, data: { pipeline: id1, index: enCours.index, path: jc } });
    const refus = [rs.status(), (await rs.json()).code];
    eq(refus.join(' '), '409 recording_in_progress', 'jour en cours : suppression refusée par la Station');

    // Sélection de jours : le jour d'hier de la sortie RINEX.
    const cle = idQ.split('|').slice(0, 2).join('|');
    await jours.locator('[data-sel="' + cle + '|' + jh + '"]').check();
    await jours.locator('[data-supprsel="' + cle + '"]').click();
    await fr.locator('.dlg [data-oui]').click();
    await attendre(() => /jour\(s\) supprimé|jours? supprimés?/.test(document.querySelector('[data-lang="fr"] #enr-jours').innerText), 'suppression de la sélection');
    ok(!fs.existsSync(dj), 'suppression de la sélection : le jour est effacé du disque');

    // Faire de la place : valeur refusée, puis purge d'un jour vieux de 40 jours.
    const vieux = jourUtc(Date.now() - 40 * 86400e3);
    const sortieF = rec.recordings.find((s) => s.pipeline === id1 && s.kind === 'rtcm');
    const dv = path.resolve(a.dossier, sortieF.dir, vieux);
    fs.mkdirSync(dv, { recursive: true });
    fs.writeFileSync(path.join(dv, '00.rtcm3'), Buffer.alloc(4096, 0xd3));
    await ouvrir('enregistrements.html');
    await fr.locator('#enr-place').fill('0');
    await fr.locator('[data-place]').click();
    ok((await fr.locator('main').innerText()).includes('Nombre de jours de 1 à 3650.'), 'faire de la place : 0 jour refusé');
    await fr.locator('#enr-place').fill('30');
    await fr.locator('[data-place]').click();
    await fr.locator('.dlg [data-oui]').click();
    await attendre(() => /jour\(s\) supprimé\(s\)/.test(document.querySelector('[data-lang="fr"] main').innerText), 'purge');
    ok(!fs.existsSync(dv), 'faire de la place (POST /api/records/purge) : le jour de plus de 30 jours est effacé');
    ok(fs.readdirSync(path.resolve(a.dossier, sortieF.dir)).includes(auj), 'faire de la place : le jour en cours reste');

    // ---- états sans donnée (réponses de la Station coupées ou vidées par l'essai)
    coupe = true;
    await pr.route('**/api/records?*', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"disque indisponible","code":"internal","retryable":true}' }));
    await pr.route('**/api/records', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"disque indisponible","code":"internal","retryable":true}' }));
    await pr.route('**/api/records/push?*', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"error":"journal illisible","code":"internal","retryable":true}' }));
    await ouvrir('enregistrements.html');
    ok((await section('Fichiers').innerText()).includes('La valeur n\'est pas zéro : elle n\'est pas connue.'), 'fichiers : « Inconnu » quand /api/records ne répond pas');
    ok((await section('Dépôt').innerText()).includes('Le dépôt ne dit pas ce qu\'il a reçu.'), 'dépôt : « Inconnu » quand /api/records/push ne répond pas');
    await pr.unroute('**/api/records?*');
    await pr.unroute('**/api/records');
    await pr.unroute('**/api/records/push?*');
    await pr.route('**/api/records', (r) => r.fulfill({ status: 200, contentType: 'application/json', body: '{"partial":false,"recordings":[]}' }));
    await ouvrir('enregistrements.html');
    ok((await section('Fichiers').innerText()).includes('Désactivé : enregistrement RINEX'), 'fichiers : « Désactivé » quand aucune sortie n\'enregistre');
    ok(/^reglages\.html#enregistrement$/.test(await section('Fichiers').locator('a.va').getAttribute('href')), 'fichiers « Désactivé » : lien vers les réglages du récepteur 1');
    await pr.unroute('**/api/records');
    const vide = { partial: false, recordings: [{ pipeline: id1, index: 0, kind: 'rtcm', label: 'fichiers', dir: './archives', size: 0, days: [], unavailable: false, keep_days: 30 }] };
    await pr.route('**/api/records', (r) => r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(vide) }));
    await ouvrir('enregistrements.html');
    ok((await section('Fichiers').innerText()).includes('Les fichiers enregistrés apparaîtront ici'), 'fichiers : « Vide » quand la sortie n\'a encore rien écrit');
    await pr.unroute('**/api/records');
    const partielle = { partial: true, recordings: [{ pipeline: id1, index: 0, kind: 'rtcm', label: 'fichiers', dir: './archives', size: 0, days: [], unavailable: true, keep_days: 30 }] };
    await pr.route('**/api/records', (r) => r.fulfill({ status: 200, contentType: 'application/json', body: JSON.stringify(partielle) }));
    await ouvrir('enregistrements.html');
    const jp = await fr.locator('#enr-jours').innerText();
    ok(jp.includes('Liste partielle') && jp.includes('Dossier indisponible'), 'liste partielle et dossier indisponible : dits');
    ok((await section('Fichiers').innerText()).includes('La valeur n\'est pas zéro'), 'dossier indisponible : fichiers « Inconnu »');
    await pr.unroute('**/api/records');
    coupe = false;

    // ---- anglais
    await ouvrir('enregistrements.html');
    const en = pr.locator('[data-lang="en"]');
    if (!(await fr.locator('[data-act=en]').first().isVisible())) await fr.locator('[data-act=menu]').first().click();
    await fr.locator('[data-act=en]').first().click();
    await en.locator('main h1').waitFor();
    eq((await en.locator('main h1').innerText()).trim(), 'Recordings', 'anglais : titre');
    ok((await en.locator('#enr-campagne').innerText()).includes('Campaign end'), 'anglais : prévision de stockage');
    ok((await en.locator('main').innerText()).includes('Files'), 'anglais : tableau des fichiers');
    ok((await en.locator('#aide-depot').innerText()).includes('sudo -u rtkc -H rclone config'), 'anglais : réglage pour le compte du service');
    if (!(await en.locator('[data-act=fr]').first().isVisible())) await en.locator('[data-act=menu]').first().click();
    await en.locator('[data-act=fr]').first().click();
    await fr.locator('main h1').waitFor();

    // ---- téléphone
    await pr.setViewportSize({ width: 360, height: 800 });
    for (const p of ['enregistrements.html', 'enregistrements-r1.html']) {
      await ouvrir(p);
      await pr.waitForTimeout(300);
      if (p === 'enregistrements.html') {
        const cmd = fr.locator('#aide-depot code');
        eq(await cmd.innerText(), 'sudo -u rtkc -H rclone config', 'téléphone : commande à copier seule');
        ok(await cmd.evaluate(el => el.scrollWidth <= el.clientWidth && el.offsetHeight < 28), 'téléphone : commande entière sur une ligne');
      }
      ok(await pr.evaluate(() => document.documentElement.scrollWidth <= 360), 'téléphone (360 px), ' + p + ' : pas de défilement horizontal');
    }

    eq(fautes.length, 0, 'aucune erreur de script ni violation de la politique de sécurité' + (fautes.length ? ' : ' + fautes.join(' | ') : ''));
    console.log(`${n} vérifications : tout est bon`);
  } finally {
    await navig.close();
    if (relancee && relancee.exitCode === null) {
      relancee.kill('SIGTERM');
      await new Promise((r) => { const t = setTimeout(() => { relancee.kill('SIGKILL'); r(); }, 10000); relancee.on('exit', () => { clearTimeout(t); r(); }); });
    }
  }
})().catch((e) => { console.error('ÉCHEC ' + e.message); process.exit(1); });

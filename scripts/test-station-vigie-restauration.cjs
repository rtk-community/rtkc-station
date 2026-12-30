// SPDX-License-Identifier: AGPL-3.0-or-later
// « Garder mes réglages » et « Restaurer mes réglages », dans Chromium.
//   --vigie DOSSIER --pages PAGES.JS : réponses de la Station simulées, aucun réseau. Chaque élément de
//     l'aperçu, chaque bouton et ce qu'il envoie, chaque refus en français et en anglais, 1440 et 390 px,
//     clair et sombre (essais 20, 21 et 24). Lancé par « make test-station-reseau ».
//   --station URL [--neuve] --fichiers DOSSIER : vraie Station sur 127.0.0.1, relancée quand elle
//     s'arrête (essais 19, 20 et 22). Lancé par c_port/station-reseau/tools/essai_vigie_restauration.py.
// Données inventées. --captures DOSSIER : garde les images.
'use strict';
const fs = require('node:fs');
const path = require('node:path');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }

const arg = (n) => { const i = process.argv.indexOf('--' + n); return i > 0 ? process.argv[i + 1] : null; };
const VIGIE = arg('vigie'), PAGES = arg('pages'), STATION = arg('station'), CAPTURES = arg('captures');
if (!(VIGIE && PAGES) && !(STATION && new URL(STATION).hostname === '127.0.0.1' && arg('fichiers'))) {
  console.error('usage : --vigie DOSSIER --pages PAGES.JS | --station http://127.0.0.1:PORT --fichiers DOSSIER [--neuve]');
  process.exit(2);
}
const BASE = STATION || 'http://127.0.0.1:9', R = '/api/vigie/restauration';

let n = 0, echecs = 0;
function eq(obtenu, attendu, quoi) {
  const a = JSON.stringify(obtenu), b = JSON.stringify(attendu);
  n++;
  if (a === b) { console.log('ok    ' + quoi); } else { echecs++; console.log('ÉCHEC ' + quoi + ' : ' + a + ' au lieu de ' + b); }
}
const ok = (cond, quoi) => eq(!!cond, true, quoi);
const net = (t) => t.replace(/[\u00a0\u202f]/g, ' ').replace(/\s+/g, ' ').trim();
const FICHIER = { name: 'mes-reglages.json', mimeType: 'application/json', buffer: Buffer.from('{"essai":1}') };
const F64 = FICHIER.buffer.toString('base64');

// ---- Aperçus rendus par la Station simulée
const COMPLET = { kind: 'station', first_setup: false, file: { date_ms: Date.UTC(2026, 11, 20, 12), station_version: '1.0.0' }, apercu: 'e1', envoi: 'choix', ports: [], a_completer: [],
  repris: [{ code: 'base', nom: 'Base du Verger' }, { code: 'position', id: 'base', lat: '46.500000000', lon: '2.500000000' }, { code: 'hauteur', m: '210.0000' }, { code: 'h_antenne', m: '1.2500' },
    { code: 'repere', nom: 'RGF93 v2b' }, { code: 'antenne', nom: 'TRM57971.00 NONE' }, { code: 'recepteur', nom: 'u-blox ZED-F9P', vitesse: 115200 }, { code: 'caster', host: 'caster.exemple.net', mountpoint: 'VERGER1' },
    { code: 'enreg', sorte: 'RINEX', version: '3.04' }, { code: 'place_effacer', seuil: 80, sous: 1.5e9 }, { code: 'alertes', nom: 'courriel' }, { code: 'mdps_fichier' }, { code: 'hub_fichier', host: 'hub.exemple.net' }, { code: 'auto', destination: 'depot:essai', cle_differente: true }],
  non_repris: [{ code: 'nr_page' }, { code: 'nr_cle' }] };
const PORTS = [{ path: '/dev/serial/by-id/essai-a', label: 'u-blox · USB', sur: true }, { path: '/dev/ttyAMA0', label: 'ttyAMA0', sur: false }];
const SANS = { ...COMPLET, apercu: 'e2', ports: PORTS,
  a_completer: [{ code: 'port', id: 'base/0' }, { code: 'port', id: 'deux/0', nom: 'deux' }, { code: 'mdp', id: 's1', host: 'caster.exemple.net', mountpoint: 'VERGER1' }, { code: 'mdp_local', id: 's2', mountpoint: 'LOCAL' },
    { code: 'mdp_alerte', id: 's3', nom: 'courriel' }, { code: 'mdp_snmp', id: 's4' }, { code: 'adresse_alerte', id: 'ntfy', canal: 'ntfy' }],
  non_repris: [{ code: 'nr_page' }, { code: 'nr_hub' }, { code: 'nr_rclone' }, { code: 'nr_sept', raison: 'garde' }] };
const RTKBASE = { kind: 'rtkbase', first_setup: false, file: {}, apercu: 'e3', envoi: 'choix', ports: PORTS,
  repris: [{ code: 'base', nom: 'FERME1' }, { code: 'position', id: 'base', lat: '46.500000000', lon: '2.500000000' }, { code: 'recepteur', nom: 'u-blox ZED-F9P', vitesse: 115200 }, { code: 'mdps_fichier' }],
  a_completer: [{ code: 'meme_antenne' }, { code: 'vitesse', nom: 'base' }, { code: 'caster_port', nom: 'A' }, { code: 'format_rx', nom: 'unicore' }, { code: 'port', id: 'base/0' },
    { code: 'caster_choix', id: 'ntrip_a', host: 'caster.exemple.net', mountpoint: 'FERME1', doublon: false }, { code: 'caster_choix', id: 'ntrip_b', host: 'caster.exemple.net', mountpoint: 'FERME1', doublon: true }],
  non_repris: ['nr_local', 'nr_enr', 'nr_msgs', 'nr_options', 'nr_sept'].map((code) => ({ code })).concat([{ code: 'nr_recepteur', nom: '2' }, { code: 'nr_caster', nom: 'B' }]) };
const SANS_POSITION = { ...RTKBASE, apercu: 'e4', envoi: 'sans', repris: [RTKBASE.repris[0]], a_completer: [{ code: 'position_absente' }, ...RTKBASE.a_completer] };

// Ouvre une page contre la Station simulée ; `s` : état de cette Station (aperçu ou refus à rendre).
async function simuler(nav, { langue = 'fr', ecran = { width: 1440, height: 900 }, theme = 'dark', neuve = false, page } = {}, geste) {
  const ctx = await nav.newContext({ viewport: ecran, locale: langue, timezoneId: 'Europe/Paris' });
  const s = { apercu: COMPLET, refus: {}, envois: [], redemarre: false }, fautes = [];
  const nom = page || 'systeme-sauvegardes.html';
  const quoi = nom + ' (' + langue + ', ' + ecran.width + ' px, ' + theme + ')';
  try {
    await ctx.addInitScript((x) => { localStorage.setItem('rtkc.lang', x[0]); localStorage.setItem('rtkc.theme', x[1]); }, [langue, theme]);
    const pr = await ctx.newPage();
    await require("./vigie-ouvrir.cjs")(pr);
    pr.setDefaultTimeout(5000);
    pr.on('pageerror', (e) => fautes.push(e.message));
    pr.on('console', (m) => { if (m.type() === 'error' && !/Failed to load resource/.test(m.text())) fautes.push(m.text()); });
    const lire = { '/api/login': { configured: true, logged_in: true, origine: false }, '/api/vigie': { demarrage: { masque: false }, pipelines: neuve ? [] : [{ id: 'base', label: 'Base' }], max_receivers: 4 },
      '/api/settings': { station: { name: 'Essai' }, pipelines: [], journal: [], ports: [], copies: [{ name: 'station.toml.20261220-120000', size: 1234 }] },
      '/api/backup': { configured: false }, [R]: { dernier_ms: null } };
    await ctx.route('**/*', async (r) => {
      const q = r.request(), u = new URL(q.url());
      if (u.origin !== BASE) return r.abort();
      if (u.pathname === '/api/status') return r.fulfill({ json: { name: 'Essai', logged_in: true, uptime_s: s.redemarre ? 0 : 9999, pipelines: [] } });
      if (u.pathname.startsWith('/api/')) {
        if (q.method() === 'GET') return r.fulfill({ json: lire[u.pathname] || {} });
        s.envois.push([u.pathname, q.postDataJSON()]);
        if (s.coupe === u.pathname) return r.abort();
        const non = s.refus[u.pathname];
        if (non) return r.fulfill({ status: non.statut || 422, json: { error: 'texte du serveur', ...non } });
        if (u.pathname === R + '/apercu') return r.fulfill({ json: s.apercu });
        if (u.pathname === R + '/appliquer') { s.redemarre = true; return r.fulfill({ status: 202, json: { ok: true, restart: true, outputs_off: false, hub_off: false, ...s.rendu } }); }
        return r.fulfill({ status: 404, json: {} });
      }
      const f = path.basename(u.pathname) === 'pages.js' ? PAGES : path.join(VIGIE, path.basename(u.pathname));
      return fs.existsSync(f) ? r.fulfill({ path: f }) : r.fulfill({ status: 404, body: '' });
    });
    await pr.goto(BASE + '/vigie/' + nom);
    const bloc = pr.locator('[data-lang="' + langue + '"]'), main = bloc.locator('main'), dlg = bloc.locator('.voile [role=dialog]');
    await main.locator('h1').waitFor();
    const donner = async (f) => { await pr.locator('#restoFichier').setInputFiles(f || FICHIER); };
    const ouvrir = async (a) => { s.apercu = a; await donner(); await main.locator('.save').waitFor(); };
    await geste({ pr, bloc, main, dlg, s, donner, ouvrir, quoi, texte: async (l) => net(await l.innerText()) });
  } catch (e) {
    eq(e.message.split('\n')[0], null, quoi + ' : geste impossible');
  } finally {
    eq(fautes, [], quoi + ' : aucune erreur de console');
    await ctx.close();
  }
}

// ---- Droit de mise à jour d'un hub venu du fichier : dit par l'aperçu, coupé d'origine, à cocher
async function droitHub(nav) {
  const CLE = 'ed25519:cFGnW0wlNvEuCRrgKIDY5rl8lkYPewl8DDHeE6zMxyM=';
  const avec = { ...COMPLET, hub_maj: [{ host: 'hub.exemple.net', programme: true, recepteur: true, cle: CLE }],
    non_repris: [{ code: 'nr_cle', page: true }] };
  const dits = { fr: [['Mises à jour par le hub', 'hub.exemple.net · programme de la Station, firmware du récepteur', CLE, 'Droit coupé'],
    'Le hub garde le droit écrit dans le fichier.', 'Clé des mises à jour envoyées depuis la page celle du fichier n\'est pas reprise'],
  en: [['Updates by the hub', 'hub.exemple.net · Station program, receiver firmware', CLE, 'Right off'],
    'The hub keeps the right written in the file.', 'Key for updates sent from the page the one in the file is not included'] };
  for (const [langue, largeur] of [['fr', 390], ['en', 1440]]) {
    await simuler(nav, { langue, ecran: { width: largeur, height: 900 } }, async ({ pr, main, dlg, s, ouvrir, texte }) => {
      await ouvrir(avec);
      const inter = main.locator('#restoMaj'), t = await texte(main);
      for (const x of [...dits[langue][0], dits[langue][2]]) ok(t.includes(x), 'hub, ' + langue + ' : « ' + x + ' »');
      eq(await inter.getAttribute('aria-pressed'), 'false', 'hub, ' + langue + ' : droit coupé d\'origine');
      ok(await pr.evaluate(() => document.documentElement.scrollWidth <= innerWidth), 'hub, ' + langue + ' : rien ne dépasse');
      for (const coche of [false, true]) {
        if (coche) {
          await pr.waitForURL('**/vigie/accueil.html', { timeout: 15000 });
          await pr.goto(BASE + '/vigie/systeme-sauvegardes.html');
          await main.locator('h1').waitFor();
          await ouvrir(avec);
          await inter.click();
          eq(await inter.getAttribute('aria-pressed'), 'true', 'hub, ' + langue + ' : droit coché');
          ok((await texte(main)).includes(dits[langue][1]), 'hub, ' + langue + ' : droit coché, dit en clair');
        }
        s.envois.length = 0; s.redemarre = false;
        await main.locator('#restoEnvoi').click();
        await dlg.waitFor();
        eq(s.envois.at(-1)[1].choix, { ports: {}, secrets: {}, casters: {}, envoyer: true, hub_maj: coche }, 'hub, ' + langue + ' : réponse envoyée, ' + coche);
      }
    });
  }
}

// ---- 20. Aperçu et boutons
async function boutons(nav) {
  await simuler(nav, {}, async ({ pr, main, dlg, s, donner, ouvrir, texte }) => {
    const [choix] = await Promise.all([pr.waitForEvent('filechooser'), main.locator('#choisirFichier').click()]);
    ok(!choix.isMultiple(), '20 « Choisir mon fichier » ouvre le choix du fichier');
    await ouvrir(COMPLET);
    let t = await texte(main);
    for (const x of ['Vérifiez avant de restaurer', 'Fichier de la Station du 20 déc. 2026. Rien n\'a encore changé. Rien à compléter.', 'Base du Verger', '46,500000000° · 2,500000000°', '210,0000 m', '1,2500 m', 'RGF93 v2b', 'TRM57971.00 NONE',
      'u-blox ZED-F9P · port série, 115200 bauds', 'caster.exemple.net · VERGER1', 'RINEX 3.04', 'Carte presque pleine les jours les plus anciens seront effacés à 80 %, ou dès qu\'il restera moins de 1,5 Go libres, après 24 heures d\'avertissement', 'courriel', 'Liaison au hub dans le fichier · hub.exemple.net', 'vers depot:essai · clé différente de celle de ce boîtier', 'Mot de passe de la page celui de ce boîtier est gardé',
      'deux bases sous le même nom faussent les rovers', 'environ 20 s sans diffusion']) ok(t.includes(x), '20 aperçu Station : « ' + x + ' »');
    eq(await main.locator('section.p h2').allInnerTexts(), ['Repris', 'Non repris'], '20 rien à compléter : la carte disparaît');
    ok(await main.locator('section.p').first().evaluate((e) => e.classList.contains('c12')), '20 rien à compléter : « Repris » prend toute la largeur');
    await pr.evaluate(() => window.dispatchEvent(new Event('pagehide')));
    eq(await main.locator('#restoAnnuler').count(), 0, 'page quittée : fichier oublié, aperçu retiré');
    s.envois.length = 0;
    await ouvrir(COMPLET);
    await main.locator('#restoAnnuler').click();
    await main.locator('#avecMdp').waitFor();
    eq(s.envois.map((x) => x[0]), [R + '/apercu'], '20 « Annuler » : rien d\'envoyé après l\'aperçu');
    for (const [id, envoyer, rendu, dit] of [['#restoEnvoi', true, {}, 'La Station redémarre : la page revient toute seule.'],
      ['#restoSans', false, { outputs_off: true, hub_off: true }, 'Quand l\'ancienne base sera éteinte, allumez-les dans Réglages. La liaison au hub est à refaire dans Réglages › Appairage.']]) {
      s.envois.length = 0; s.rendu = rendu; s.redemarre = false;
      await ouvrir(COMPLET);
      await main.locator(id).click();
      await dlg.waitFor();
      ok((await texte(dlg)).includes(dit), '20 ' + id + ' : fenêtre finale');
      eq(s.envois[1], [R + '/appliquer', { file_b64: F64, apercu: 'e1', choix: { ports: {}, secrets: {}, casters: {}, envoyer } }], '20 ' + id + ' : envoyer = ' + envoyer);
      eq(await main.locator('.save').count(), 0, '20 ' + id + ' : aperçu oublié');
      if (!envoyer) {
        await pr.waitForTimeout(5000);
        ok(await dlg.isVisible(), '20 envois arrêtés : la page attend que ce soit lu');
        await dlg.locator('[data-lu]').click();
      }
      await pr.waitForURL('**/vigie/accueil.html', { timeout: 15000 });
      await pr.goto(BASE + '/vigie/systeme-sauvegardes.html');
      await main.locator('h1').waitFor();
    }
    s.envois.length = 0; s.redemarre = false;
    await ouvrir({ ...COMPLET, envoi: 'aucun' });
    eq(await main.locator('.save button').allInnerTexts(), ['Annuler', 'Restaurer'], '20 aucun envoi dans le fichier : « Restaurer » seul');
    await main.locator('#restoSeul').click();
    await dlg.waitFor();
    eq('envoyer' in s.envois[1][1].choix, false, '20 « Restaurer » : pas de valeur envoyer');
  });
  await simuler(nav, {}, async ({ pr, main, dlg, s, ouvrir, texte }) => {
    await ouvrir(SANS);
    const t = await texte(main);
    for (const x of ['Port du récepteur', 'Port du récepteur · deux', 'Vérifiez que c\'est bien votre récepteur.', 'Mot de passe · caster.exemple.net · VERGER1', 'Mot de passe · caster local · LOCAL', 'Mot de passe · alertes courriel',
      'Communauté SNMP', 'Adresse d\'alerte · ntfy', 'Champ laissé vide : cet envoi reste arrêté', 'à refaire dans Réglages › Appairage', 'son accès est à régler de nouveau', 'celui de ce boîtier est gardé']) ok(t.includes(x), '20 à compléter : « ' + x + ' »');
    ok(!t.includes('Rien à compléter'), '20 à compléter : pas de « Rien à compléter »');
    eq(await main.locator('[data-port="base/0"] option').allInnerTexts(), ['u-blox · USB', 'ttyAMA0', 'Plus tard'], '20 ports : liste, port sûr choisi d\'office');
    await main.locator('[data-secret="s1"]').fill('mdp-factice-1');
    // Port double : l'erreur est sous le champ, la saisie reste.
    s.refus[R + '/appliquer'] = { code: 'port_double', champ: 'deux/0' };
    await main.locator('#restoEnvoi').click();
    const mauvais = main.locator('.fd.bad');
    await mauvais.waitFor();
    ok((await texte(mauvais)).startsWith('Port du récepteur · deux') && (await texte(mauvais)).endsWith('Deux récepteurs ne peuvent pas avoir le même port.'), '20 port double : dit sous son champ');
    eq(await pr.evaluate(() => document.activeElement.getAttribute('data-port')), 'deux/0', '20 port double : le champ prend le focus');
    eq(await main.locator('[data-secret="s1"]').inputValue(), 'mdp-factice-1', '20 refus : la saisie reste');
    ok(!(await main.innerHTML()).includes('mdp-factice-1'), '20 mot de passe absent du balisage');
    s.refus = {};
    await main.locator('[data-port="deux/0"]').selectOption('');
    s.envois.length = 0;
    await main.locator('#restoEnvoi').click();
    await dlg.waitFor();
    eq(s.envois[0][1].choix, { ports: { 'base/0': '/dev/serial/by-id/essai-a', 'deux/0': '' }, secrets: { s1: 'mdp-factice-1' }, casters: {}, envoyer: true }, '20 choix envoyés ; les champs vides ne partent pas');
    eq(await pr.evaluate(() => [...document.querySelectorAll('input')].some((x) => x.value === 'mdp-factice-1')), false, '20 mot de passe oublié après le succès');
  });
  // Aucun port sûr : à choisir ; aucun port : « Plus tard », puis « Chercher de nouveau ».
  await simuler(nav, {}, async ({ main, s, ouvrir, texte }) => {
    await ouvrir({ ...SANS, ports: [PORTS[1]], a_completer: [SANS.a_completer[0]] });
    eq(await main.locator('[data-port] option').allInnerTexts(), ['Choisir…', 'ttyAMA0', 'Plus tard'], '20 port incertain : rien de choisi d\'office');
    s.envois.length = 0;
    await main.locator('#restoEnvoi').click();
    await main.locator('.fd.bad').waitFor();
    eq(s.envois, [], '20 port pas choisi : rien d\'envoyé');
    s.apercu = { ...SANS, ports: [], a_completer: [SANS.a_completer[0]] };
    await main.locator('#restoChercher').click();
    await main.locator('.hint', { hasText: 'Aucun récepteur branché' }).waitFor();
    eq(await main.locator('[data-port]').inputValue(), '', '20 aucun port : « Plus tard »');
    s.apercu = { ...SANS, a_completer: [SANS.a_completer[0]] };
    await main.locator('#restoChercher').click();
    await main.locator('.hint', { hasText: 'Vérifiez que' }).waitFor();
    ok((await texte(main)).includes('u-blox · USB'), '20 « Chercher de nouveau » : le récepteur branché apparaît');
  });
  await simuler(nav, {}, async ({ main, dlg, s, ouvrir, texte }) => {
    await ouvrir(RTKBASE);
    const t = await texte(main);
    for (const x of ['Fichier RTKBase reconnu. Rien n\'a encore changé.', 'Tous les récepteurs prennent la position du principal', '115200 mis à la place', 'A : port illisible dans le fichier, 2101', '« unicore »', 'Envois à reprendre',
      'Même caster et même point de montage', 'Caster local et serveur RTCM', 'Choix des messages par caster', 'Options du récepteur par caster', 'Récepteur 2', 'Caster B', 'RTKBase le garde dans un autre fichier']) ok(t.includes(x), '20 aperçu RTKBase : « ' + x + ' »');
    eq(await main.locator('[data-caster]').evaluateAll((l) => l.map((e) => e.getAttribute('aria-pressed'))), ['true', 'false'], '20 casters : allumés, le doublon éteint');
    await main.locator('[data-caster="ntrip_a"]').click();
    s.envois.length = 0;
    await main.locator('#restoSans').click();
    await dlg.waitFor();
    eq([s.envois[0][1].choix.casters, s.envois[0][1].choix.envoyer], [{ ntrip_a: false, ntrip_b: false }, false], '20 casters choisis envoyés');
  });
  await simuler(nav, {}, async ({ main, dlg, s, ouvrir, texte }) => {
    await ouvrir(SANS_POSITION);
    eq(await main.locator('.save button').allInnerTexts(), ['Annuler', 'Restaurer sans envoyer'], '20 RTKBase sans position : « Restaurer et envoyer » absent');
    ok((await texte(main)).includes('Position non reprise'), '20 RTKBase sans position : dit');
    s.envois.length = 0;
    await main.locator('#restoSans').click();
    await dlg.waitFor();
    eq(s.envois[0][1].choix.envoyer, false, '20 RTKBase sans position : envoyer = false');
  });
  await simuler(nav, {}, async ({ main, dlg, s, donner, texte }) => {
    await donner({ ...FICHIER, buffer: Buffer.alloc(160 * 1024 + 1) });
    await dlg.waitFor();
    ok((await texte(dlg)).includes('trop gros'), '16 un octet de trop : refusé dans la page');
    eq(s.envois, [], '16 fichier trop gros : jamais envoyé');
    await dlg.locator('[data-fermer]').click();
    await donner({ ...FICHIER, buffer: Buffer.alloc(160 * 1024, 32) });
    await main.locator('.save').waitFor();
    ok(true, '16 160 Kio : accepté');
  });
}

// ---- 21. Un texte par refus
const RIEN = [' Rien n\'a changé.', ' Nothing has changed.'];
const REFUS = {
  fichier_inconnu: ['Ce n\'est ni un fichier de réglages de la Station, ni un settings.conf de RTKBase.', 'This is neither a Station settings file nor an RTKBase settings.conf.'],
  fichier_trop_gros: ['Ce fichier est trop gros pour être un fichier de réglages (160 Kio au plus).', 'This file is too big to be a settings file (160 KiB at most).'],
  fichier_abime: ['Ce fichier est abîmé ou incomplet. Essayez une autre copie de ce fichier.', 'This file is damaged or incomplete. Try another copy of this file.'],
  fichier_plus_recent: ['Ce fichier vient d\'une Station plus récente (1.4.0). Mettez d\'abord celle-ci à jour (elle est en 1.0.0).', 'This file comes from a newer Station (1.4.0). Update this one first (it runs 1.0.0).'],
  fichier_refuse: ['La Station ne peut pas utiliser ces réglages. Détail : raison d\'essai', 'The Station cannot use these settings. Detail: raison d\'essai'],
  archive_cle: ['C\'est une sauvegarde chiffrée automatique : elle s\'ouvre hors de la Station, avec sa clé privée.', 'This is an automatic encrypted backup: it opens outside the Station, with its private key.'],
  rtkbase_sans_recepteur: ['Ce fichier RTKBase n\'a pas de récepteur réglé : rien à reprendre.', 'This RTKBase file has no receiver set: nothing to include.'],
  apercu_perime: ['Les réglages ont changé pendant la vérification. Choisissez le fichier de nouveau.', 'The settings changed during the check. Choose the file again.'],
  envoi_sans_reponse: ['Choisissez « et envoyer » ou « sans envoyer ».', 'Choose “and send” or “without sending”.'],
  position_manquante: ['Sans position, les envois restent arrêtés : choisissez « sans envoyer ».', 'Without a position, the outputs stay off: choose “without sending”.'],
  port_double: ['Deux récepteurs ne peuvent pas avoir le même port.', 'Two receivers cannot have the same port.'],
  port_absent: ['Ce port n\'est plus branché. Cherchez de nouveau.', 'This port is no longer connected. Search again.'],
  mdp_page_faux: ['Mot de passe de la page faux.', 'Wrong page password.'],
  login_refused: ['Mot de passe de la page faux.', 'Wrong page password.'],
  current_password_refused: ['Mot de passe de la page faux.', 'Wrong page password.'],
  secret_illisible: ['Ces mots de passe n\'ont pas pu être lus sur le boîtier : a, b. Le fichier n\'a pas été fait.', 'These passwords could not be read on the box: a, b. The file was not made.'],
  ecriture: ['Les réglages n\'ont pas pu être écrits. La Station garde ceux d\'avant.', 'The settings could not be written. The Station keeps the previous ones.'],
  existe: ['Cette Station a déjà des réglages. Ouvrez Système › Sauvegardes.', 'This Station already has settings. Open System › Backups.'],
  origine_locale: ['Connexion possible depuis le réseau local de la Station seulement. Connectez-vous de là, puis changez le mot de passe de la page.', 'You can sign in from the Station\'s local network only. Sign in from there, then change the page password.'],
  login_locked: ['Trop d\'essais. Attendez un peu, puis réessayez.', 'Too many attempts. Wait a little, then try again.'],
  login_required: ['Connectez-vous d\'abord.', 'Log in first.'],
  login_setup_required: ['Accès à distance : choisissez d\'abord un mot de passe depuis le réseau local', 'Remote access: choose a password on the local network first'],
  origin_refused: ['Demande refusée. Ouvrez la page par l\'adresse de la Station, puis recommencez.', 'Request refused. Open the page at the Station\'s address, then try again.'],
  restart_pending: ['Un changement vient d\'être enregistré. Attendez le redémarrage, puis recommencez.', 'A change has just been saved. Wait for the restart, then try again.'],
  code_inconnu_essai: ['La Station n\'a pas pu répondre. Rien n\'a changé.', 'The Station could not answer. Nothing has changed.'],
  toString: ['La Station n\'a pas pu répondre. Rien n\'a changé.', 'The Station could not answer. Nothing has changed.']
};
async function refus(nav) {
  for (const [i, langue] of ['fr', 'en'].entries()) {
    await simuler(nav, { langue }, async ({ main, dlg, s, donner, ouvrir, texte }) => {
      for (const code of Object.keys(REFUS)) {
        const attendu = REFUS[code][i] + (/^(fichier|archive|rtkbase)_/.test(code) ? RIEN[i] : '');
        const rep = { code, version: '1.4.0', ici: '1.0.0', detail: 'raison d\'essai', liste: ['a', 'b'] };
        // À l'aperçu, puis en restaurant (statut 422 : la connexion n'est redemandée que pour un 401).
        for (const chemin of ['/apercu', '/appliquer']) {
          s.refus = {};
          if (chemin === '/appliquer') await ouvrir(COMPLET);
          s.refus[R + chemin] = rep;
          if (chemin === '/apercu') await donner(); else await main.locator('#restoEnvoi').click();
          await dlg.waitFor();
          eq(net(await dlg.locator('.res p').innerText()), attendu, '21 ' + code + ' (' + langue + ', ' + chemin + ')');
          if (code === 'fichier_plus_recent') eq(await dlg.locator('a').getAttribute('href'), 'systeme-maj.html', '21 fichier plus récent : lien vers les mises à jour');
          await dlg.locator('[data-fermer]').click();
          if (chemin === '/appliquer') await main.locator('#restoAnnuler').click();
        }
      }
      ok(!(await texte(main)).includes('texte du serveur'), '21 texte du serveur jamais montré (' + langue + ')');
    });
  }
  // Réponse perdue : rien n'a changé à l'aperçu ; en restaurant, la page ne sait pas et le dit.
  for (const [langue, sur, doute] of [['fr', 'La Station n\'a pas pu répondre. Rien n\'a changé.', 'les réglages sont peut-être déjà restaurés'],
    ['en', 'The Station could not answer. Nothing has changed.', 'the settings may already be restored']]) {
    await simuler(nav, { langue }, async ({ main, dlg, s, donner, ouvrir, texte }) => {
      s.coupe = R + '/apercu';
      await donner();
      await dlg.waitFor();
      eq(net(await dlg.locator('.res p').innerText()), sur, '21 aperçu sans réponse (' + langue + ')');
      await dlg.locator('[data-fermer]').click();
      s.coupe = null;
      await ouvrir(COMPLET);
      s.coupe = R + '/appliquer';
      await main.locator('#restoEnvoi').click();
      await dlg.waitFor();
      const t = await texte(dlg);
      ok(t.includes(doute) && !/Rien n'a changé|Nothing has changed|non restauré|not restored/.test(t), '21 restauration sans réponse (' + langue + ') : le doute est dit');
    });
  }
  await simuler(nav, { neuve: true }, async ({ dlg, s, donner }) => {
    s.refus[R + '/apercu'] = { code: 'fichier_plus_recent', version: '2.0', ici: '1.0' };
    await donner();
    await dlg.waitFor();
    eq(await dlg.locator('a').getAttribute('href'), 'systeme-maj.html', '21 Station neuve : mises à jour accessibles dès le départ');
  });
}

// ---- 24. Débordements, langues et thèmes
async function mises(nav) {
  for (const langue of ['fr', 'en']) for (const largeur of [1440, 390]) for (const theme of ['dark', 'light']) for (const neuve of [false, true]) {
    await simuler(nav, { langue, theme, neuve, ecran: { width: largeur, height: 900 } }, async ({ pr, bloc, main, dlg, s, ouvrir, quoi, texte }) => {
      const nom = (neuve ? 'neuve' : 'service') + '-' + langue + '-' + largeur + '-' + theme;
      const voir = async (vue) => {
        eq(await pr.evaluate(() => {
          const l = document.documentElement.clientWidth, r = [];
          if (document.documentElement.scrollWidth > l) r.push('page');
          document.querySelectorAll('[data-lang]:not([hidden]) main *, [data-lang]:not([hidden]) .voile *').forEach((e) => {
            if (e.closest('.tbl') || !e.getClientRects().length) return;
            const b = e.getBoundingClientRect();
            if (b.right > l + 0.5 || b.left < -0.5) r.push(e.tagName + ' ' + (e.id || e.className));
          });
          return r;
        }), [], '24 ' + quoi + ', ' + vue + ' : rien ne déborde');
        if (CAPTURES) await pr.screenshot({ path: path.join(CAPTURES, nom + '-' + vue + '.png'), fullPage: true });
      };
      if (neuve) {
        ok(await main.locator('#garderFichier').isVisible(), '24 ' + quoi + ' : téléchargement proposé');
        ok(await main.locator('#choisirFichier').isVisible(), '24 ' + quoi + ' : restauration proposée');
        ok(!/undefined/.test(await main.innerHTML()), '24 ' + quoi + ' : icônes présentes');
        const [choix] = await Promise.all([pr.waitForEvent('filechooser'), main.locator('#choisirFichier').click()]);
        ok(choix, '24 ' + quoi + ' : choix direct du fichier');
      } else {
        const inter = main.locator('#avecMdp');
        eq(await inter.getAttribute('aria-pressed'), 'true', '19 ' + quoi + ' : mots de passe inclus à l\'ouverture');
        const gras = () => inter.locator('small').evaluate((e) => [Number(getComputedStyle(e).fontWeight) >= 600, getComputedStyle(e).color === getComputedStyle(document.querySelector('[data-lang]:not([hidden]) main h1')).color]);
        eq(await gras(), [true, true], '19 ' + quoi + ' : avertissement en gras, couleur du texte normal');
        ok((await texte(inter)).includes(langue === 'fr' ? 'gardez-le pour vous' : 'keep it to yourself'), '19 ' + quoi + ' : texte avec mots de passe');
        await inter.focus();
        await pr.keyboard.press('Space');
        const t = await texte(inter);
        ok(langue === 'fr' ? /sans aucun secret.*la position de la base et l'adresse de courriel des alertes.*ressaisir/.test(t) : /without any secret.*the position of the base and the email address of the alerts.*typed again/.test(t),
          '19 ' + quoi + ' : sans mots de passe, le texte dit la position et le courriel qui restent');
        eq(await gras(), [false, false], '19 ' + quoi + ' : texte sans mots de passe, discret');
        if (largeur === 1440) {
          const h = await main.locator('section.c6').evaluateAll((l) => l.slice(0, 2).map((e) => Math.round(e.getBoundingClientRect().height)));
          eq(h[0], h[1], '24 ' + quoi + ' : deux cartes de même hauteur');
        }
      }
      await voir('depart');
      for (const [vue, a] of [['complet', COMPLET], ['sans', SANS], ['rtkbase', RTKBASE], ['sans-position', SANS_POSITION]]) { await ouvrir(a); await voir(vue); await main.locator('#restoAnnuler').click(); }
      s.refus[R + '/apercu'] = { code: 'fichier_plus_recent', version: '1.4.0', ici: '1.0.0' };
      await pr.locator('#restoFichier').setInputFiles(FICHIER);
      await dlg.waitFor();
      await voir('refus');
      ok(await bloc.isVisible(), '24 ' + quoi + ' : langue tenue');
    });
  }
}

// ---- 19, 20 et 22 contre la vraie Station
async function reel(nav) {
  const mdp = 'essai-de-restauration-2026', dossier = arg('fichiers'), neuve = process.argv.includes('--neuve');
  const etat = () => {
    const d = arg('dossier'), r = {};
    for (const nom of fs.readdirSync(d, { recursive: true }).sort()) {
      const f = path.join(d, nom);
      if (/^(station\.toml|vigie\.json|osnma\.json|secrets|restauration)/.test(nom) && fs.statSync(f).isFile()) r[nom] = fs.readFileSync(f, 'base64');
    }
    return r;
  };
  const ctx = await nav.newContext({ viewport: { width: 1440, height: 900 }, locale: 'fr-FR', acceptDownloads: true });
  await ctx.route('**/*', (r) => (new URL(r.request().url()).origin === BASE ? r.continue() : r.abort()));
  const pr = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(pr);
  const fautes = [];
  pr.setDefaultTimeout(30000);
  pr.on('pageerror', (e) => fautes.push(e.message));
  pr.on('console', (m) => { if (m.type() === 'error' && !/Failed to load resource|ERR_/.test(m.text())) fautes.push(m.text()); });
  const bloc = pr.locator('[data-lang="fr"]'), main = bloc.locator('main'), dlg = bloc.locator('.voile [role=dialog]');
  const texte = async (l) => net(await l.innerText());
  const entrer = async () => { await bloc.locator('#sm-mdp1').fill(mdp); await bloc.locator('#sm-go').click(); };
  if (neuve) {
    const nom = arg('neuve-fichier'), base = arg('nom');
    await pr.goto(BASE + '/');
    await main.locator('.demarrage a[href^="systeme-sauvegardes.html"]').click();
    await main.locator('#choisirFichier').waitFor();
    eq(await bloc.locator('#sm-dlg').count(), 0, '22 ' + nom + ' : accès direct en local');
    const [choix] = await Promise.all([pr.waitForEvent('filechooser'), main.locator('#choisirFichier').click()]);
    const avant = etat();
    await choix.setFiles(path.join(dossier, nom));
    await main.locator('.save').waitFor();
    eq(etat(), avant, '22 ' + nom + ' : rien d\'écrit avant le bouton');
    eq(await main.locator('input').count(), 0, '22 ' + nom + ' : rien à saisir');
    await main.locator('#restoEnvoi').click();
    // Geste protégé : premier mot de passe choisi, puis la restauration reprend.
    await bloc.locator('#sm-mdp2').waitFor();
    eq(etat(), avant, '22 ' + nom + ' : rien d\'écrit avant le mot de passe');
    await bloc.locator('#sm-mdp2').fill(mdp);
    await entrer();
    await dlg.filter({ hasText: 'Réglages restaurés' }).waitFor();
    ok((await texte(dlg)).includes('Réglages restaurés'), '22 ' + nom + ' : restauré');
    await pr.waitForURL('**/vigie/accueil.html', { timeout: 60000 });
    await main.locator('h1').waitFor();
    eq((await (await ctx.request.get(BASE + '/api/status')).json()).name, base, '22 ' + nom + ' : la page s\'ouvre sur la base restaurée');
  } else {
    await pr.goto(BASE + '/vigie/systeme-sauvegardes.html');
    await main.locator('#garderFichier').waitFor();
    eq(await main.locator('#avecMdp').getAttribute('aria-pressed'), 'true', '19 mots de passe inclus au départ');
    // Avec le mot de passe demandé en local, le téléchargement nécessite une connexion.
    // Un secret est déjà enregistré : le premier mot de passe demande de le retaper.
    eq((await ctx.request.post(BASE + '/api/login/setup', { data: { password: mdp } })).status(), 403, '19 refus sans secret retapé');
    eq((await ctx.request.post(BASE + '/api/login/setup', { data: { password: mdp, proof: arg('secret') } })).status(), 200, '19 connexion en local');
    eq((await ctx.request.post(BASE + '/api/login/local', { data: { required: true } })).status(), 200, '19 mot de passe local requis');
    eq((await ctx.request.post(BASE + '/api/logout', { data: {} })).status(), 200, '19 fin de session');
    await pr.reload();
    await pr.waitForURL('**/vigie/connexion.html?retour=systeme-sauvegardes.html');
    await entrer();
    await pr.waitForURL('**/vigie/systeme-sauvegardes.html');
    const [avec] = await Promise.all([pr.waitForEvent('download'), main.locator('#garderFichier').click()]);
    ok(/\.json$/.test(avec.suggestedFilename()), '19 nom du fichier : ' + avec.suggestedFilename());
    await avec.saveAs(path.join(dossier, 'station.json'));
    const a = fs.readFileSync(path.join(dossier, 'station.json'), 'utf8');
    await main.getByText(/Dernier téléchargement/).waitFor();
    const jour = net(new Date().toLocaleDateString('fr-FR', { day: 'numeric', month: 'short', year: 'numeric' }));
    ok((await texte(main)).includes('Dernier téléchargement : ' + jour), '19 date du dernier téléchargement à jour');
    await main.locator('#avecMdp').click();
    const [sans] = await Promise.all([pr.waitForEvent('download'), main.locator('#garderFichier').click()]);
    await sans.saveAs(path.join(dossier, 'sans.json'));
    const b = fs.readFileSync(path.join(dossier, 'sans.json'), 'utf8'), secret = arg('secret');
    const porte = (t) => t.includes(secret) || t.includes(Buffer.from(secret).toString('base64').replace(/=+$/, ''));
    eq([porte(a), porte(b)], [true, false], '19 le mot de passe du caster est dans le premier fichier, pas dans le second');
    await pr.reload();
    await main.locator('#avecMdp').waitFor();
    eq(await main.locator('#avecMdp').getAttribute('aria-pressed'), 'true', '19 allumé de nouveau à chaque ouverture');
    // 20 : aperçu puis « Annuler » ; rien n'a changé sur le boîtier.
    const avant = etat();
    for (const nom of ['station.json', 'sans.json', 'settings.conf']) {
      await pr.locator('#restoFichier').setInputFiles(path.join(dossier, nom));
      await main.locator('.save').waitFor();
      await main.locator('#restoAnnuler').click();
      await main.locator('#garderFichier').waitFor();
    }
    eq(etat(), avant, '20 trois aperçus puis « Annuler » : rien n\'est écrit sur le boîtier');
    await pr.locator('#restoFichier').setInputFiles({ name: 'photo.jpg', mimeType: 'image/jpeg', buffer: Buffer.from([255, 216, 255, 0, 1]) });
    await dlg.waitFor();
    ok((await texte(dlg)).includes('ni un settings.conf de RTKBase'), '21 fichier sans rapport : refus de la vraie Station, en clair');
    await dlg.locator('[data-fermer]').click();
    // Restaurer sans envoyer, en service.
    await pr.locator('#restoFichier').setInputFiles(path.join(dossier, 'station.json'));
    await main.locator('#restoSans').click();
    await dlg.locator('[data-lu]').click();
    await pr.waitForURL('**/vigie/accueil.html', { timeout: 60000 });
    await main.locator('h1').waitFor();
    ok(/enabled = false/.test(fs.readFileSync(path.join(arg('dossier'), 'station.toml'), 'utf8')), '20 « Restaurer sans envoyer » : envois éteints dans la Station relancée');
  }
  eq(fautes, [], 'aucune erreur de console');
  await ctx.close();
}

(async () => {
  const nav = await chromium.launch(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {});
  try {
    if (STATION) await reel(nav);
    else { await boutons(nav); await droitHub(nav); await refus(nav); await mises(nav); }
  } catch (e) { eq(e.message.split('\n')[0], null, 'essai interrompu'); } finally { await nav.close(); }
  console.log(n + ' vérifications, ' + echecs + ' échec(s)');
  process.exit(echecs ? 1 : 0);
})();

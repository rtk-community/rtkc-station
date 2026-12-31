// SPDX-License-Identifier: AGPL-3.0-or-later
// Page « Accueil » de l'interface Vigie de la Station C (/vigie/accueil.html), dans Chromium, contre la
// vraie Station C lancée par c_port/station-reseau/tools/essai_vigie_station.py sur 127.0.0.1, avec
// des faux récepteurs (flux RTCM simulé) ; toute autre adresse est refusée. Politique de sécurité en
// mode bloquant (en-têtes de la Station) : aucune violation ni erreur de script permise.
// Vérifie, chaque bloc comparé aux réponses de l'API de la même Station : en-tête (nom, code),
// chiffres du bandeau, cartes des récepteurs (et la place « Ajouter un récepteur »), choix du
// récepteur détaillé, ciel et signal, messages RTCM, logiciel,
// dernières 24 heures, anglais, Station injoignable (requêtes coupées, puis retour), téléphone (360 px).
// Usage : node scripts/test-station-vigie-accueil.cjs --station http://127.0.0.1:PORT
'use strict';
const assert = require('assert');
// Playwright complet, ou « playwright-core » seul avec le Chrome de la machine (CSP_CHROME : CI).
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1') {
    console.error('usage : node scripts/test-station-vigie-accueil.cjs --station http://127.0.0.1:PORT');
    process.exit(2);
  }
  return a;
}
let n = 0;
function eq(obtenu, attendu, quoi) { n++; assert.strictEqual(obtenu, attendu, quoi + ' : « ' + obtenu + ' »'); console.log('ok    ' + quoi); }
function ok(cond, quoi) { n++; assert(cond, quoi); console.log('ok    ' + quoi); }

// Horloge et réponses isolées. Les changements de vue réutilisent le relevé courant.
async function verifierDebits(navig, base, fautes) {
  const p = await navig.newPage({ locale: 'fr-FR', serviceWorkers: 'block' });
  await require("./vigie-ouvrir.cjs")(p);
  p.setDefaultTimeout(5000);
  p.on('pageerror', e => fautes.push('débit : ' + e.message));
  p.on('console', m => { if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(m.text()); });
  const debut = Date.UTC(2026, 0, 1, 12);
  await p.clock.install({ time: new Date(debut - 1000) });
  await p.clock.pauseAt(new Date(debut));
  const a = { kind: 'ntrip', label: 'flux-A', name: 'A', state: 'connected', bytes_sent: 10000 };
  const b = { kind: 'file', label: 'archives', state: 'writing', bytes_sent: 5000 };
  const c = { ...a, label: 'flux-C', name: 'C' };
  const pipelines = [[a, b], [c]].map((outputs, i) => ({ id: 'essai' + i, inputs: [{ state: 'receiving' }], outputs }));
  const points = pipelines.map((x, i) => ({ t: debut, chain: x.id, out_bps: 1000 * (i + 1) }));
  const statut = { name: 'Essai', now_ms: debut, uptime_s: 120, pipelines };
  const api = { '/api/status': statut, '/api/vigie': { pipelines }, '/api/agents': { diagnoses: [] },
    '/api/vigie/24h': { points } };
  let lectures = 0;
  await p.route('**/*', r => {
    const req = r.request(), url = new URL(req.url());
    if (url.origin !== base || req.method() !== 'GET') { fautes.push(req.method() + ' ' + url.pathname); return r.abort(); }
    if (url.pathname.startsWith('/vigie/')) return r.continue();
    if (url.pathname === '/api/status') lectures++;
    return r.fulfill({ json: api[url.pathname] || {} });
  });
  await p.goto(base + '/vigie/accueil.html');
  const total = p.locator('main .kpi').nth(2);
  const cartes = p.locator('main [data-rx] span:has-text("kb/s") > b');
  async function verifier(valeurs, raison) {
    const lus = [await total.innerText(), ...await cartes.allInnerTexts()];
    eq(lus.join(' / '), valeurs, 'débit total et par chaîne : ' + raison);
  }
  async function lire(attente = 5000) {
    const avant = await p.evaluate(() => Vigie.rendus.faits);
    statut.now_ms += 5000;
    statut.uptime_s += 5;
    c.bytes_sent += 2500;
    await p.clock.fastForward(attente);
    await p.waitForFunction(n => Vigie.rendus.faits > n, avant);
  }
  await verifier('24,0 / 8,0 / 16,0', 'dernier historique au chargement');
  const clients = p.locator('main .kpi').nth(1);
  eq(await clients.innerText(), '—', 'caster distant seul, nombre de clients inconnu ici');
  ok((await p.locator('main').innerText()).includes('caster extérieur'), 'la portée du compteur est expliquée');
  a.bytes_sent += 5000;
  await lire();
  await verifier('12,0 / 8,0 / 4,0', 'deux relevés distincts');
  await p.clock.fastForward(3000);
  await p.locator('[data-rx="1"]').click();
  eq(lectures, 2, 'changement de récepteur sans nouvelle lecture');
  await verifier('12,0 / 8,0 / 4,0', 'changement de vue sans faux zéro');
  a.bytes_sent += 5000;
  await lire(2000);
  await verifier('12,0 / 8,0 / 4,0', 'aucun pic après le changement de vue');
  for (const [cle, valeur] of [['label', 'flux-B'], ['name', 'B'], ['kind', 'rinex']]) {
    (cle === 'kind' ? b : a)[cle] = valeur;
    a.bytes_sent += 90000;
    await lire();
    await verifier('— / — / 4,0', 'sortie remplacée (' + cle + '), sans réutiliser l’historique');
  }
  a.bytes_sent = 0;
  b.bytes_sent += 500000;
  await lire();
  await verifier('— / — / 4,0', 'recul masqué par un autre compteur');
  a.sessions = 2;
  a.bytes_sent += 5000;
  await lire();
  await verifier('12,0 / 8,0 / 4,0', 'reprise sur la nouvelle référence malgré une reconnexion');
  await lire();
  await verifier('4,0 / 0 / 4,0', 'compteurs stables, zéro mesuré');
  pipelines[0].outputs.pop();
  await lire();
  await verifier('— / — / 4,0', 'retrait d’une sortie');
  statut.uptime_s = 0;
  await lire();
  await verifier('— / — / —', 'redémarrage de la Station');
  {
  const local = { kind: 'ntrip_caster', state: 'listening', label: 'local', clients: 0 };
  pipelines[0].outputs.push(local);
  await lire();
  eq(await clients.innerText(), '0', 'un serveur local sans client permet de mesurer zéro');
  local.clients = 3;
  pipelines[1].outputs.push({ kind: 'tcp_server', state: 'listening', clients: 2, label: 'TCP' });
  await lire();
  eq(await clients.innerText(), '5', 'clients locaux NTRIP et TCP');
  const liaison = p.locator('main section.p.c4').nth(1);
  ok((await liaison.innerText()).includes('caster extérieur'), 'la première sortie est distante, son compteur reste inconnu');
  ok(!(await liaison.innerText()).includes('5 clients'), 'le total local n’est pas attribué à cette sortie');
  delete local.clients;
  await lire();
  eq(await clients.innerText(), '—', 'un compteur local manquant rend le total inconnu');
  const entete = p.locator('main section.p').first();
  ok((await entete.innerText()).includes('non disponible') && (await entete.innerText()).includes('caster extérieur'), 'portée et mesure absente');
  pipelines[1].mountpoint = 'PREMIER';
  c.state = 'retry';
  pipelines[1].outputs[1] = { kind: 'ntrip_caster', state: 'listening', label: 'local/SECOND', clients: 0, bytes_sent: 0 };
  await lire();
  const texte = await liaison.innerText();
  ok(texte.includes('local/SECOND') && !texte.includes('PREMIER'), 'aucun montage hérité de la première sortie');
  ok(!/rovers reçoivent leurs corrections|rovers are getting/.test(await entete.innerText()), 'une écoute ne fait pas dire que des rovers reçoivent');
  }
  {
  // Le port ouvert et la réponse du Hub à une requête ne prouvent pas la présence d'observations.
  const local = {kind:'ntrip_caster', state:'listening', clients:1, bytes_sent:0, label:'nom-secret'};
  const flux = {kind:'ntrip', state:'connected', bytes_sent:0, label:'nom-secret'};
  const fichier = {kind:'file', state:'writing', bytes_sent:0, label:'nom-secret'};
  const rx = pipelines[0];
  const serie = {kind:'serial', state:'connected', bytes_sent:0, label:'nom-secret'};
  const rinex = {kind:'rinex', state:'writing', bytes_sent:0, label:'nom-secret'};
  rx.outputs = [local, fichier, flux, serie, rinex];
  rx.types = {1077:{count:0,last_ms:0}};
  const hub = {pipeline:rx.id, url:'https://confidentiel.invalid', state:'ok', resources:{}};
  statut.hubs = [hub];
  const position = {sent:true, type:1005, age_ms:4000};
  api['/api/vigie/rtcm'] = {known:true, corrections:rx.outputs.map((_,index)=>({chain:rx.id,index,correction_age_ms:100})),
    outputs:[{chain:rx.id,index:2,base_position:position}]};
  const vue = p.locator('main [data-installation]');
  await lire();
  await vue.locator('[data-bilan-debut]').click();
  async function point(mesure, distant, attente) {
    const ms = statut.now_ms + 5000, iso = new Date(ms - 1000).toISOString();
    if (mesure) rx.types[1077] = {count:rx.types[1077].count + 1, last_ms:ms - 300};
    if (distant) hub.resources.status = { fetched_ms:ms, stale_after_s:30, body:{
      observed_at_utc:iso, source:{connected:true}, stream:{epochs:8,last_frame_at_utc:iso}, secret:'interdit' } };
    rx.outputs.forEach(x => { x.bytes_sent += 200; });
    await lire(attente);
    return vue.locator('ul').first().innerText();
  }
  let txt = await point(false,false);
  ok(!txt.includes('observé localement'), 'un port actif sans observations ne valide rien');
  rx.types[1006] = {count:1,last_ms:statut.now_ms};
  txt = await point(true,true);
  ok(txt.includes('Série (sortie 4) · observé localement') && txt.includes('Fichier RINEX (sortie 5) · observé localement') &&
    txt.includes('Position 1005/1006 en entrée · observé localement'), 'écriture série, RINEX et position locale 1006');
  ok(txt.includes('Position 1005/1006 (sortie 3) · observé localement') && txt.includes('Hub · confirmé à distance'), 'position et confirmation par chaîne');
  ok(!(await vue.locator('ul').last().innerText()).includes('confirmé à distance'), 'aucune confirmation héritée par la deuxième chaîne');
  hub.state = 'error';
  txt = await point(true,false);
  ok(txt.includes('Caster local (sortie 1) · observé localement') && txt.includes('Fichier RTCM (sortie 2) · observé localement') &&
    txt.includes('Hub · non vérifié · 6 s'), 'mobile local et fichier actifs pendant la coupure du Hub');
  hub.state = 'ok';
  hub.resources.status.fetched_ms += 10000;
  txt = await point(true,false);
  ok(txt.includes('Hub · non vérifié · 11 s'), 'relire le même bilan ne rétablit pas la confirmation');
  txt = await point(true,true);
  ok(txt.includes('Hub · confirmé à distance'), 'nouvelle observation confirmée');
  hub.resources.status.body.source.connected = false;
  await point(true,false);
  hub.resources.status.body.source.connected = true;
  txt = await point(true,false);
  ok(txt.includes('Hub · non vérifié'), 'une trame non renouvelée après déconnexion reste ancienne');
  await point(true,true);
  const [dl] = await Promise.all([p.waitForEvent('download'),vue.locator('[data-bilan-export]').click()]);
  ok(/dernier relevé : \d\d:\d\d/.test(await vue.innerText()) && !/\d{4}-\d\d-\d\dT/.test(await vue.innerText()), 'heure du relevé écrite comme dans la page');
  const json = await require('node:fs/promises').readFile(await dl.path(),'utf8');
  ok(JSON.parse(json).chaines[0].preuves.some(x=>x.type==='hub' && x.ok) && !/secret|confidentiel|interdit|essai0/.test(json), 'relevé daté sans nom, adresse ou corps de réponse');
  txt = await point(false,false,120000);
  ok(!txt.includes('observé localement') && (await vue.innerText()).includes('Terminé'), 'arrêt du bilan et absence de feu vert hérité');
  }
  await p.close();
}

(async () => {
  const a = args();
  const base = a.station;
  const lire = async (c) => (await fetch(base + c)).json();
  const navig = await chromium.launch({ ...(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {}) });
  const ctx = await navig.newContext({ viewport: { width: 1440, height: 900 }, locale: 'fr-FR', timezoneId: 'Europe/Paris' });
  await ctx.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
  const pr = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(pr);
  const fautes = [];
  let coupe = false; // requêtes coupées exprès (Station injoignable) : leurs échecs de chargement sont attendus
  pr.on('console', (m) => {
    if (coupe && /^Failed to load resource: net::ERR_FAILED$/.test(m.text())) return;
    if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(m.text());
  });
  pr.on('pageerror', (e) => fautes.push('erreur de script : ' + e.message));
  try {
    // Anciennes adresses (recette du 17/12/2026) : la racine, une ancienne ancre « /#… », le lien
    // d'appairage du hub et l’ancienne page de mise en route mènent aux pages Vigie.
    for (const [depart, arrivee] of [['/', '/vigie/accueil.html'], ['/#reglages/station', '/vigie/accueil.html'],
      ['/#agents/bilan', '/vigie/accueil.html'], ['/pairing', '/vigie/reglages-appairage.html'],
      ['/vigie/mise-en-route.html', '/vigie/accueil.html']]) {
      await pr.goto(base + depart);
      await pr.locator('[data-lang="fr"] main h1').first().waitFor();
      eq(new URL(pr.url()).pathname, arrivee, 'ancienne adresse ' + depart + ' : page Vigie ' + arrivee);
      ok((await pr.title()).startsWith((await lire('/api/status')).name), depart + ' : titre de la page Vigie (nom de la Station)');
    }
    await pr.goto(base + '/vigie/accueil.html');
    const fr = pr.locator('[data-lang="fr"]');
    await fr.locator('main h1').waitFor();
    const st = await lire('/api/status'), vg = await lire('/api/vigie'), up = await lire('/api/update'), ag0 = await lire('/api/agents');
    const chs = st.pipelines;
    ok(!('mode' in vg) && vg.max_receivers === 4, 'une seule Station, tout pro d\'origine : /api/vigie sans « mode », 4 récepteurs au plus');

    // En-tête (coquille) : nom et code.
    eq((await fr.locator('header .nm').innerText()).trim(), st.name, 'en-tête : nom de la Station (réglage [station] name)');
    eq((await fr.locator('header .code').textContent()).trim(), vg.code || '—', 'en-tête : code court (/api/vigie)');

    // Bandeau : tout diffuse (entrée qui reçoit, sortie « caster local » qui écoute), mais la Station d'essai ne
    // déclare aucune position : la page demande de la régler, avec le lien, au lieu d'annoncer que tout va bien.
    const bandeau = fr.locator('main section.p').first();
    const titreBandeau = async () => (await bandeau.locator('h1').innerText()).trim();
    const position = await lire('/api/position');
    ok(position.pipelines.length === chs.length && position.pipelines.every((p) => p.declared === false), 'Station d\'essai : aucune position déclarée (/api/position)');
    eq(await titreBandeau(), 'Position à régler', 'bandeau : position non déclarée signalée');
    eq(await bandeau.locator('a.repere-lien[href$="#position"]').first().getAttribute('href'), 'reglages.html#position', 'bandeau : lien vers le réglage de la position');
    // Même Station, positions déclarées (seule réponse remplacée) : le bandeau dit que la Station diffuse.
    // (Les agents de la machine d'essai peuvent signaler l'horloge ou la charge : « À surveiller ».)
    const declarees = (r) => r.fulfill({ json: { ...position, pipelines: position.pipelines.map((p) => ({ ...p, declared: true })) } });
    await pr.route('**/api/position', declarees);
    await pr.reload();
    await fr.locator('main h1').waitFor();
    const h1 = await titreBandeau();
    ok(ag0.diagnoses.length ? h1.startsWith('La station diffuse, ') : h1 === 'La station diffuse.', 'bandeau : la station diffuse (« ' + h1 + ' »)');
    await pr.unroute('**/api/position', declarees);
    await pr.reload();
    await fr.locator('main h1').waitFor();
    eq(await titreBandeau(), 'Position à régler', 'bandeau : vraie réponse de la Station de nouveau lue');
    const kpis = fr.locator('main section.p').first().locator('.kpi');
    eq(await kpis.nth(0).innerText(), String(chs.length), 'bandeau : récepteurs qui diffusent');
    const sousKpi = await fr.locator('main section.p').first().locator('.c5 > div').nth(0).innerText();
    ok(sousKpi.includes('sur ' + chs.length) && sousKpi.includes('4 au maximum'), 'bandeau : « sur N », 4 au maximum');
    const rovers = chs.reduce((s, p) => s + p.outputs.filter((o) => o.kind === 'ntrip_caster' || o.kind === 'tcp_server').reduce((z, o) => z + o.clients, 0), 0);
    eq(await kpis.nth(1).innerText(), String(rovers), 'bandeau : clients des serveurs locaux');
    eq(await fr.locator('main [role=img][aria-label*="quart d\'heure"] > div').count(), 96, 'bandeau : 96 quarts d\'heure');

    // Cartes des récepteurs.
    const cartes = fr.locator('main .rx > a.rxc');
    eq(await cartes.count(), chs.length + 1, 'récepteurs : une carte par chaîne et la place « Ajouter un récepteur »');
    for (let k = 0; k < chs.length; k++) {
      const t = await cartes.nth(k).innerText();
      const id = vg.pipelines[k];
      ok(t.includes(id.label || id.id) && t.includes(id.mountpoint || id.id), `récepteur ${k + 1} : nom et point de montage (${id.label || id.id})`);
      ok(t.includes('Diffuse') || t.includes('À surveiller'), `récepteur ${k + 1} : diffuse`);
      const vus = chs[k].sky.length, util = chs[k].sky.filter((s) => Object.keys(s.cnr || {}).length).length;
      ok(t.includes(util + '/' + vus), `récepteur ${k + 1} : satellites ${util}/${vus} (ciel de /api/status)`);
    }
    {
      ok((await cartes.last().innerText()).includes(chs.length + ' sur 4 branchés'), '« N sur 4 branchés »');
      await cartes.nth(1).click();
      await pr.waitForFunction(() => /Récepteur 2/.test(document.querySelector('[data-lang="fr"] main section[aria-labelledby=rxh]').innerText));
      eq(await cartes.nth(1).getAttribute('aria-current'), 'true', 'choix du récepteur 2 : carte marquée');
      ok((await fr.locator('main section[aria-labelledby=rxh]').innerText()).includes('Récepteur 2 · ' + (vg.pipelines[1].label || vg.pipelines[1].id)), 'choix du récepteur 2 : titre « Détail »');
    }
    const choisi = 1, p = chs[choisi];

    // Ciel et signal du récepteur choisi.
    const ciel = await fr.locator('main section.p.c5').first().innerText();
    const util = p.sky.filter((s) => Object.keys(s.cnr || {}).length).length;
    ok(ciel.includes(util + ' avec signal reçu · ' + p.sky.length + ' vus'), 'carte du ciel : satellites avec signal reçu et vus');
    if (p.sky.every((s) => s.az === null)) ok(ciel.includes('inconnue'), 'carte du ciel : position des satellites inconnue, dite');
    const barres = await fr.locator('main section.p.c4').first().locator('[title*="dB-Hz"]').count();
    eq(barres, p.sky.length, 'force du signal : une barre par satellite');

    // Messages RTCM : types reçus par la chaîne.
    const types = Object.keys(p.types).sort((x, y) => x - y);
    const liaisons = fr.locator('main section.p.c4').nth(1);
    const chips = await liaisons.locator('span[style*="padding:3px 8px"]').allInnerTexts();
    eq(chips.join(','), types.join(','), 'liaisons : messages RTCM de la chaîne');
    const tl = await liaisons.innerText();
    ok(tl.includes('Aucun hub') && tl.includes('Reçoit') && tl.includes('caster local'), 'liaisons : antenne qui reçoit, sans hub, caster local');

    // Logiciel.
    const log = await fr.locator('main section.p.c5').nth(1).innerText();
    ok(log.includes(up.version) && log.includes('Aucun hub réglé'), 'logiciel : version installée (/api/update), sans hub');
    ok(log.includes(vg.host.serial || 'non disponible'), 'logiciel : numéro de série, ou « non disponible »');

    // Dernières 24 heures.
    const h24 = await lire('/api/vigie/24h');
    const c8 = await fr.locator('main section.p.c8').innerText();
    if (!h24.points.some((x) => x.chain === p.id)) ok(c8.includes('Pas encore de relevé'), 'dernières 24 heures : pas encore de relevé, dit');
    else ok(/Bandes colorées/.test(c8), 'dernières 24 heures : courbes');

    // Alertes : celles des agents.
    const ag = await lire('/api/agents');
    const al = await fr.locator('main section.p.c7').innerText();
    ok(al.includes(ag.diagnoses.length + ' en cours'), 'alertes : nombre de diagnostics des agents');

    // « Tester la liaison » : la carte d'alerte d'une famille réseau lance les vraies vérifications du réseau de
    // la Station (GET /api/diagnostics). Seule la liste des agents est remplacée, pour faire paraître la carte.
    const pt = await ctx.newPage();
    await require("./vigie-ouvrir.cjs")(pt);
    pt.on('pageerror', (e) => fautes.push('erreur de script : ' + e.message));
    await pt.route('**/api/agents', (r) => r.fulfill({ contentType: 'application/json', body: JSON.stringify({ agents: ag.agents || [],
      diagnoses: [{ level: 'warning', title: 'Essai : liaison', class: 'diag.internet', cause: 'essai', actions: [], chains: [] }] }) }));
    await pt.goto(base + '/vigie/accueil.html');
    const ft = pt.locator('[data-lang="fr"]');
    await ft.locator('main [data-tester]').waitFor();
    eq((await ft.locator('main [data-tester]').innerText()).trim(), 'Tester la liaison', 'alerte réseau : bouton « Tester la liaison »');
    await ft.locator('main [data-tester]').click();
    await ft.locator('main [data-tester] + span[role=status]').waitFor({ timeout: 30000 });
    const dg = await lire('/api/diagnostics');
    const bons = dg.network.checks.filter((c) => c.level === 'ok').length;
    const res = await ft.locator('main [data-tester] + span[role=status]').innerText();
    ok(res.includes('sur ' + dg.network.checks.length + '.') && res.includes('Réseau : ' + bons + ' '), `tester la liaison : résultat de /api/diagnostics (« ${res} »)`);
    await pt.waitForTimeout(6000);
    ok(await ft.locator('main [data-tester] + span[role=status]').count() === 1, 'tester la liaison : le résultat reste après la relecture de la page');
    await pt.close();

    // Sortie en retard (`freshness.late` de /api/status, propre au C : destination trop lente) : le chemin
    // des corrections dit « En retard » / « Late », pas « Diffuse » (réponse remplacée sur le modèle de ce
    // que rend la Station).
    {
      const pl = await ctx.newPage();
      await require("./vigie-ouvrir.cjs")(pl);
      pl.on('pageerror', (e) => fautes.push('sortie en retard : erreur de script : ' + e.message));
      await pl.route('**/api/status', async (r) => {
        const v = await (await fetch(base + '/api/status')).json();
        for (const q of v.pipelines) for (const o of q.outputs) if (o.kind === 'ntrip_caster') o.freshness = { late: true, pending_age_ms: 6000, max_age_ms: 10000, stale_frames: 0, late_cuts: 0 };
        r.fulfill({ contentType: 'application/json', body: JSON.stringify(v) });
      });
      await pl.goto(base + '/vigie/accueil.html');
      const fl = pl.locator('[data-lang="fr"]');
      await pl.waitForFunction(() => /En retard/.test((document.querySelector('[data-lang="fr"] main') || {}).innerText || ''), null, { timeout: 20000 });
      ok(true, 'sortie en retard : « En retard » dans le chemin des corrections');
      await fl.locator('[data-act=menu]').first().click();
      await fl.locator('[data-act=en]').first().click();
      const el = pl.locator('[data-lang="en"]');
      await pl.waitForFunction(() => /\bLate\b/.test((document.querySelector('[data-lang="en"] main') || {}).innerText || ''), null, { timeout: 20000 });
      ok(true, 'sortie en retard : anglais « Late »');
      // Choix de langue gardé par le navigateur : remis en français.
      if (!(await el.locator('[data-act=fr]').first().isVisible())) await el.locator('[data-act=menu]').first().click();
      await el.locator('[data-act=fr]').first().click();
      if (await fl.locator('[data-act=fr]').first().isVisible()) await fl.locator('[data-act=menu]').first().click();
      await fl.locator('main h1').waitFor();
      await pl.close();
    }

    // Raccourci d'ajout, réglages simulés. L'ouverture ne doit déclencher aucune écriture.
    {
      const pa = await ctx.newPage();
      await require("./vigie-ouvrir.cjs")(pa);
      const ecritures = [];
      pa.on('pageerror', (e) => fautes.push('ajout : ' + e.message));
      await pa.setViewportSize({ width: 390, height: 844 });
      let total = 1;
      await pa.route('**/api/**', (r) => {
        const chemin = new URL(r.request().url()).pathname;
        if (r.request().method() !== 'GET') { ecritures.push(chemin); return r.abort(); }
        const pipelines = Array.from({ length: total }, (_, k) => ({ id: 'essai' + k }));
        if (chemin === '/api/status') return r.fulfill({ json: { ...st, pipelines: pipelines.map((x) => ({ ...chs[0], ...x })) } });
        if (chemin === '/api/vigie') return r.fulfill({ json: { ...vg, pipelines } });
        // Comme la vraie réponse, chaque chaîne porte ses entrées : la page compte les récepteurs branchés.
        if (chemin === '/api/settings') return r.fulfill({ json: { station: {}, pipelines: pipelines.map((x, k) => ({ ...x,
          inputs: [{ index: 0, kind: 'tcp', role: 'receiver', label: '127.0.0.1:' + (10 + k), address: '127.0.0.1:' + (10 + k) }] })) } });
        if (['/api/login', '/api/vigie/settings', '/api/vigie/reglages', '/api/antennes'].includes(chemin)) return r.fulfill({ json: {} });
        return r.fallback();
      });
      await pa.goto(base + '/vigie/accueil.html');
      const ajouter = pa.getByRole('link', { name: /Ajouter un récepteur/ });
      await ajouter.click();
      await pa.locator('main h1').first().waitFor();
      eq(new URL(pa.url()).pathname, '/vigie/reglages-station.html', 'ajout en un clic depuis l’accueil vers Station');
      const zone = pa.locator('main [data-form="rx"]');
      ok(await zone.evaluate((z) => z.contains(document.activeElement) && z.getBoundingClientRect().top >= 0 &&
        z.querySelector('select').getBoundingClientRect().bottom < innerHeight), 'ajout à 390 px : focus et premier champ dans la vue');
      total = 4;
      await pa.reload();
      await pa.getByText(/limite.*atteinte/i).first().waitFor();
      eq(await pa.locator('[data-ra="rxAjout"]').count(), 0, 'à la limite, la zone explique pourquoi l’ajout est impossible');
      await pa.goto(base + '/vigie/accueil.html');
      await pa.locator('main h1').first().waitFor();
      eq(await ajouter.count(), 0, 'à quatre récepteurs, aucun raccourci d’ajout');
      eq(ecritures.length, 0, 'ajout : aucune écriture au simple accès');
      await pa.close();
    }

    // Position déclarée, coordonnées réservées aux sessions ouvertes : /api/position rend alors, pour un
    // visiteur sans session, `declared` vrai et `llh`/`ecef` nuls (réponse remplacée sur ce modèle). La page
    // dit « masquée (connectez-vous) », pas « inconnue » ; en anglais « hidden (sign in) ».
    {
      const pm = await ctx.newPage();
      await require("./vigie-ouvrir.cjs")(pm);
      pm.on('pageerror', (e) => fautes.push('position masquée : erreur de script : ' + e.message));
      await pm.route('**/api/position', async (r) => {
        const v = await (await fetch(base + '/api/position')).json();
        for (const x of v.pipelines || []) { x.declared = true; x.llh = null; x.ecef = null; }
        r.fulfill({ contentType: 'application/json', body: JSON.stringify(v) });
      });
      await pm.goto(base + '/vigie/accueil.html');
      const fm = pm.locator('[data-lang="fr"]');
      await pm.waitForFunction(() => /Latitude/.test((document.querySelector('[data-lang="fr"] main section.p.c3') || {}).innerText || ''), null, { timeout: 20000 });
      const tp = await fm.locator('main section.p.c3').innerText();
      ok((tp.match(/masquée \(connectez-vous\)/g) || []).length === 3 && !/inconnue/.test(tp), 'position masquée : « masquée (connectez-vous) » pour la latitude, la longitude et la hauteur');
      await fm.locator('[data-act=menu]').first().click();
      await fm.locator('[data-act=en]').first().click();
      const em = pm.locator('[data-lang="en"]');
      await pm.waitForFunction(() => /Latitude/.test((document.querySelector('[data-lang="en"] main section.p.c3') || {}).innerText || ''), null, { timeout: 20000 });
      ok((await em.locator('main h1').first().innerText()).trim().startsWith('The station is broadcasting'), 'anglais : bandeau, position déclarée');
      const te = await em.locator('main section.p.c3').innerText();
      ok((te.match(/hidden \(sign in\)/g) || []).length === 3 && !/unknown/.test(te), 'position masquée : anglais « hidden (sign in) »');
      // Choix de langue gardé par le navigateur : remis en français.
      if (!(await em.locator('[data-act=fr]').first().isVisible())) await em.locator('[data-act=menu]').first().click();
      await em.locator('[data-act=fr]').first().click();
      if (await fm.locator('[data-act=fr]').first().isVisible()) await fm.locator('[data-act=menu]').first().click();
      await fm.locator('main h1').waitFor();
      await pm.close();
    }

    // Anglais (menu « Affichage »).
    await fr.locator('[data-act=menu]').first().click();
    await fr.locator('[data-act=en]').first().click();
    const en = pr.locator('[data-lang="en"]');
    await en.locator('main h1').waitFor();
    eq((await en.locator('main h1').first().innerText()).trim(), 'Set the base position', 'anglais : bandeau, position non déclarée signalée');
    if (!(await en.locator('[data-act=fr]').first().isVisible())) await en.locator('[data-act=menu]').first().click();
    await en.locator('[data-act=fr]').first().click();
    if (await fr.locator('[data-act=fr]').first().isVisible()) await fr.locator('[data-act=menu]').first().click();
    await fr.locator('main h1').waitFor();

    // Station injoignable : les requêtes de la page sont coupées, puis rétablies.
    coupe = true;
    await pr.route('**/api/**', (r) => r.abort());
    await fr.locator('main [role=alert] h1').waitFor({ timeout: 20000 });
    eq((await fr.locator('main [role=alert] h1').innerText()).trim(), 'Cette page ne reçoit plus rien de la station.', 'injoignable : bandeau de la maquette');
    ok(await fr.locator('main .stale .stalebar').count() === 1, 'injoignable : dernières valeurs gardées, en gris');
    await pr.unroute('**/api/**');
    await fr.locator('main [data-reessayer]').click().catch(() => {});
    await pr.waitForFunction(() => !document.querySelector('[data-lang="fr"] main .stale'), null, { timeout: 20000 });
    ok(true, 'injoignable : retour à la normale');
    await pr.waitForTimeout(500);
    coupe = false;

    // Téléphone : pas de défilement horizontal.
    await pr.setViewportSize({ width: 360, height: 800 });
    await pr.waitForTimeout(300);
    ok(await pr.evaluate(() => document.documentElement.scrollWidth <= 360), 'téléphone (360 px) : pas de défilement horizontal');

    await verifierDebits(navig, base, fautes);
    eq(fautes.length, 0, 'aucune erreur de script ni violation de la politique de sécurité' + (fautes.length ? ' : ' + fautes.join(' | ') : ''));
    console.log(`${n} vérifications : tout est bon`);
  } finally {
    await navig.close();
  }
})().catch((e) => { console.error('ÉCHEC ' + e.message); process.exit(1); });

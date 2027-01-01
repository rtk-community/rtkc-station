// SPDX-License-Identifier: AGPL-3.0-or-later
// Pages « Flux » de l'interface Vigie de la Station C (/vigie/flux.html, flux-qualite.html,
// flux-dispo.html, flux-detail.html), dans Chromium, contre la vraie Station C lancée par
// c_port/station-reseau/tools/essai_vigie_station.py sur 127.0.0.1, avec des faux récepteurs (flux RTCM
// simulé) ; toute autre adresse est refusée. Politique de sécurité en mode bloquant (en-têtes de la
// Station) : aucune violation ni erreur de script permise.
// Vérifie, chaque bloc comparé aux réponses de l'API de la même Station : chiffres du moment, messages
// RTCM, signal moyen (ou son état sans donnée), choix du récepteur, carte et indicateurs de qualité,
// disponibilité sur 30 jours et coupures (/api/flux/coupures), fiches par récepteur (/api/flux/compteurs),
// parties ajoutées de l'ancien écran ; anglais ; états sans donnée « Désactivé : historiques » (réglage vraiment coupé sur la Station
// d'essai, puis rétabli) et « Donnée inconnue » (réponse en erreur, puis « Réessayer ») ; Station
// injoignable ; téléphone (360 px). Blocs sans donnée au format du catalogue de la maquette
// (flux-etats-vides.html : titre h3, étiquette « Vide », « Désactivé » ou « Inconnu » avec son icône) :
// « inconnu » des messages RTCM et des indicateurs de qualité (réponse en erreur, puis « Réessayer » :
// contre-épreuve), et avec --muette (Station dont le récepteur n'envoie rien, lancée par l'essai) les
// états « vide » de chaque bloc ; contre-épreuve : sur la Station qui reçoit, aucun de ces blocs n'a
// d'étiquette d'état.
// Usage : node scripts/test-station-vigie-flux.cjs --station http://127.0.0.1:PORT
//         [--muette http://127.0.0.1:PORT]
'use strict';
// Playwright complet, ou « playwright-core » seul avec le Chrome de la machine (CSP_CHROME : CI).
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const assert = require('assert');
const crypto = require('crypto');

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1' || (a.muette && new URL(a.muette).hostname !== '127.0.0.1')) {
    console.error('usage : node scripts/test-station-vigie-flux.cjs --station http://127.0.0.1:PORT');
    process.exit(2);
  }
  return a;
}
let n = 0;
function eq(obtenu, attendu, quoi) { n++; assert.strictEqual(obtenu, attendu, quoi + ' : « ' + obtenu + ' » au lieu de « ' + attendu + ' »'); console.log('ok    ' + quoi); }
function ok(cond, quoi) { n++; assert(cond, quoi); console.log('ok    ' + quoi); }
const fr = (x, d) => x.toLocaleString('fr-FR', { minimumFractionDigits: d || 0, maximumFractionDigits: d || 0 }).replace(/ /g, ' ');
const norm = (s) => s.replace(/[  ]/g, ' ').trim();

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
  let coupe = false; // requêtes coupées ou refusées exprès : leurs échecs de chargement sont attendus
  pr.on('console', (m) => {
    if (coupe && /^Failed to load resource/.test(m.text())) return;
    if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(m.text());
  });
  pr.on('pageerror', (e) => fautes.push('erreur de script : ' + e.message));
  const requetes = [];
  pr.on('request', (r) => { const u = new URL(r.url()); if (u.pathname.startsWith('/api/')) requetes.push(u.pathname + u.search); });
  const F = pr.locator('[data-lang="fr"]');
  const ouvrir = async (p, b = base) => { await pr.goto(b + '/vigie/' + p); await F.locator('main h1').waitFor(); await pr.waitForTimeout(400); };
  // Bloc sans donnée au format du catalogue : titre h3 et étiquette de l'état (texte), « » sinon.
  const etatBloc = async (sec) => {
    const e = sec.locator(':scope > div:first-child > span.etq');
    if (!(await e.count())) return '';
    ok(await sec.locator(':scope > div:first-child > h3').count() === 1 && await e.locator('svg').count() === 1, 'bloc sans donnée : en-tête du catalogue (titre h3, étiquette avec icône)');
    return norm(await e.innerText());
  };
  // Partie ajoutée : un seul commentaire vigie:ajouts, enfant direct de main, après les panneaux.
  const marques = () => pr.evaluate(() => {
    const m = document.querySelector('[data-lang="fr"] main');
    const it = document.createNodeIterator(m, NodeFilter.SHOW_COMMENT);
    const c = [];
    for (let x = it.nextNode(); x; x = it.nextNode()) if (x.nodeValue.trim() === 'vigie:ajouts') c.push(x);
    return { n: c.length, direct: c.every((x) => x.parentNode === m), apres: c.every((x) => !x.nextElementSibling || !x.nextElementSibling.querySelector('section.p:not([data-ajout])')) };
  });
  try {
    // Les compteurs de la Station (/api/flux/compteurs) commencent au premier relevé (10 s au plus).
    for (let i = 0; i < 40 && !(await lire('/api/flux/compteurs')).chains.length; i++) await new Promise((r) => setTimeout(r, 500));
    const st = await lire('/api/status'), vg = await lire('/api/vigie');
    ok(!('mode' in vg) && vg.max_receivers === 4, 'une seule Station, tout pro d\'origine : /api/vigie sans « mode », 4 récepteurs au plus');
    const chs = st.pipelines;
    const ident = (id) => vg.pipelines.find((p) => p.id === id) || {};
    const nomRx = (k) => (k + 1) + ' · ' + (ident(chs[k].id).label || chs[k].id);

    // ---- Comparaison (flux.html)
    await ouvrir('flux.html');
    eq(norm(await F.locator('main h1').innerText()), 'Comparaison des récepteurs', 'Comparaison : titre de la maquette');
    // Choix « Afficher les récepteurs débranchés » gardé dans le navigateur sous « rtkc.unplugged » ;
    // l'ancienne clé (A, d'avant le changement de nom) est reprise une fois puis effacée (changement de nom).
    {
      const cle = await pr.evaluate(() => {
        const L = localStorage, A = atob('bWlsbGlwZWRlLnVucGx1Z2dlZA=='), f = VigieFlux.montrerDebranches, r = {};
        L.removeItem('rtkc.unplugged'); L.removeItem(A);
        r.rien = [f(), L.getItem('rtkc.unplugged'), L.getItem(A)];
        L.setItem(A, '1');
        r.reprise = [f(), L.getItem('rtkc.unplugged'), L.getItem(A)];
        r.relue = [f(), L.getItem('rtkc.unplugged'), L.getItem(A)];
        L.setItem(A, '1'); f(false);
        r.ecrite = [f(), L.getItem('rtkc.unplugged'), L.getItem(A)];
        L.setItem(A, '0'); L.removeItem('rtkc.unplugged');
        r.ancienZero = [f(), L.getItem('rtkc.unplugged'), L.getItem(A)];
        L.setItem(A, '1');
        r.priorite = [f(), L.getItem('rtkc.unplugged'), L.getItem(A)];
        f(true);
        r.active = [f(), L.getItem('rtkc.unplugged'), L.getItem(A)];
        L.removeItem('rtkc.unplugged'); L.setItem(A, 'inconnu');
        r.inconnue = [f(), L.getItem('rtkc.unplugged'), L.getItem(A)];
        L.removeItem('rtkc.unplugged'); L.removeItem(A);
        return JSON.stringify(r);
      });
      eq(cle, JSON.stringify({ rien: [false, null, null], reprise: [true, '1', null], relue: [true, '1', null],
        ecrite: [false, '0', null], ancienZero: [false, '0', null],
        priorite: [false, '0', null], active: [true, '1', null], inconnue: [false, null, 'inconnu'] }),
      'récepteurs débranchés : clé « rtkc.unplugged », ancienne clé reprise une fois puis effacée');
    }
    const cpt = await lire('/api/flux/compteurs'), rep = await lire('/api/flux/report?hours=24'), j24 = await lire('/api/vigie/24h');
    const chif = F.locator('main section.p.c7 table');
    eq(await chif.locator('thead th').count(), 1 + chs.length, 'Chiffres du moment : une colonne par récepteur');
    const cel = async (ligne, k) => norm(await chif.locator('tbody tr').nth(ligne).locator('td').nth(k + 1).innerText());
    for (let k = 0; k < chs.length; k++) {
      const p = st.pipelines.find((x) => x.id === chs[k].id);
      eq(norm(await chif.locator('thead th').nth(k + 1).innerText()), nomRx(k), `Chiffres : en-tête du récepteur ${k + 1} (nom de /api/vigie)`);
      const util = p.sky.filter((s) => Object.keys(s.cnr || {}).length).length;
      eq(await cel(0, k), util + ' / ' + p.sky.length, `Chiffres : satellites avec signal reçu du récepteur ${k + 1} (ciel de /api/status)`);
      const c = cpt.chains.find((x) => x.id === p.id);
      ok((await cel(5, k)).startsWith(fr(c.lost_24h)), `Chiffres : trames perdues 24 h du récepteur ${k + 1} = ${c.lost_24h} (/api/flux/compteurs, route ajoutée en C)`);
      const loc = p.outputs.filter((o) => (o.kind === 'ntrip_caster' || o.kind === 'tcp_server') && o.state !== 'disabled').reduce((s, o) => s + o.clients, 0);
      eq(await cel(6, k), fr(loc), `Chiffres : clients locaux du récepteur ${k + 1} (casters et serveurs de la Station)`);
      const r = rep.chains.find((x) => x.id === p.id);
      ok(/ %$/.test(await cel(4, k)) && r && typeof r.availability_pct === 'number', `Chiffres : disponibilité 24 h du récepteur ${k + 1} (/api/flux/report)`);
    }
    const types = new Set(chs.flatMap((p) => Object.keys(p.types || {})));
    eq(await F.locator('main section.p.c5 table tbody tr').count(), types.size, 'Messages RTCM observés : un type par ligne (types de /api/status)');
    const sigVide = !j24.points.some((p) => chs.some((c) => c.id === p.chain));
    eq(await F.locator('main section.p.c12').first().locator('.vide').count(), sigVide ? 1 : 0, sigVide ? 'Signal moyen : « Rien encore enregistré » (pas encore de point de 5 min)' : 'Signal moyen : courbe dessinée');
    const mq = await marques();
    {
      ok(mq.n === 1 && mq.direct && mq.apres, 'un seul commentaire vigie:ajouts, enfant de main, après les panneaux');
      ok(await F.locator('main [data-ajout=comparaison] tbody tr').count() === 8, 'ajout : comparaison détaillée de l\'ancien écran (8 lignes)');
      requetes.length = 0;
      await F.locator('main [data-periode="360"]').click();
      await pr.waitForFunction(() => document.querySelector('[data-lang="fr"] main [data-periode="360"]').getAttribute('aria-pressed') === 'true');
      ok(requetes.includes('/api/flux/history?minutes=360&points=240'), 'ajout : période 6 h (relit /api/flux/history?minutes=360)');
      await F.locator('main [data-periode="60"]').click();
    }

    // ---- Qualité du signal (flux-qualite.html)
    await ouvrir('flux-qualite.html');
    eq(norm(await F.locator('main h1').innerText()), 'Qualité du signal', 'Qualité : titre de la maquette');
    const pick = F.locator('main .ph [role=group] a');
    eq(await pick.count(), chs.length > 1 ? chs.length : 0, chs.length > 1 ? 'Qualité : choix du récepteur affiché (un lien par récepteur)' : 'Qualité : pas de choix du récepteur (un seul)');
    ok(requetes.includes('/api/flux/skymap?chain=' + chs[0].id + '&hours=24'), 'Qualité : carte du premier récepteur (/api/flux/skymap)');
    if (chs.length > 1) {
      requetes.length = 0;
      await pick.nth(1).click();
      await pr.waitForFunction(() => document.querySelector('[data-lang="fr"] main .ph [role=group] a:nth-of-type(2)').getAttribute('aria-current') === 'true');
      ok(requetes.includes('/api/flux/skymap?chain=' + chs[1].id + '&hours=24') && requetes.includes('/api/flux/constellations?chain=' + chs[1].id + '&hours=24'),
        'Qualité : récepteur 2 choisi (#r2), carte et courbes relues pour lui');
      if (!(await F.locator('main section.p.c5 .vide').count())) eq(norm(await F.locator('main section.p.c5 h2 + span').innerText()), 'récepteur 2, 24 heures', 'Qualité : la carte dit quel récepteur elle montre');
    }
    const sky = await lire('/api/flux/skymap?chain=' + chs[0].id + '&hours=24');
    ok(sky.chains.length ? true : await F.locator('main section.p.c5 .vide').count() === 1, 'Qualité : carte vide dite « Rien encore enregistré » quand la Station n\'a aucune direction');
    const repq = await lire('/api/flux/report?hours=24');
    const avecSignal = repq.chains.some((c) => chs.some((x) => x.id === c.id) && c.signal);
    eq(await F.locator('main section.p.c12').first().locator('.vide').count(), avecSignal ? 0 : 1, avecSignal ? 'Qualité : indicateurs de la dernière fenêtre' : 'Qualité : indicateurs « Rien encore enregistré » (première fenêtre en cours)');
    const cq = await lire('/api/flux/compteurs');
    if (avecSignal) {
      ok(norm(await F.locator('main section.p.c12').first().locator('h2 + span').innerText()) === 'dernière fenêtre de ' + Math.round(cq.signal_window_s / 60) + ' min',
        'Qualité : durée de la fenêtre lue dans /api/flux/compteurs');
    } else {
      eq(await etatBloc(F.locator('main section.p.c12').first()), 'Vide', 'Qualité : indicateurs sans fenêtre finie, étiquette « Vide »');
      ok(norm(await F.locator('main section.p.c12').first().locator('.vide').innerText()).includes('fenêtre de ' + Math.round(cq.signal_window_s / 60) + ' min'),
        'Qualité : durée de la fenêtre lue dans /api/flux/compteurs');
    }
    ok(await F.locator('main [data-ajout=qualite] tbody tr').count() === chs.length, 'ajout : tableau « Qualité sur 24 heures » de l\'ancien écran, une ligne par récepteur');

    // Fenêtre terminée avec un résultat local et (si présent) un second récepteur non évalué.
    const qcUrl = '**/api/flux/report?hours=24';
    const signal = {
      last: { igs_ok: true, mp_rms_sys_m: { G: 0.299 }, mp_rms_m: { G1: 0.298 }, slips: 1,
        slips_per_1000: 0.999, completeness: 0.9501 }
    };
    await pr.route(qcUrl, (r) => r.fulfill({ json: { ...repq, chains: repq.chains.map((c) => ({
      ...c, signal: c.id === chs[0].id ? signal : { last: { igs_ok: null } }
    })) } }));
    await ouvrir('flux-qualite.html');
    const indicateurs = F.locator('main section.p.c12').first();
    await indicateurs.getByRole('link', { name: 'Guide IGS CORS, § 5.3', exact: true }).waitFor();
    ok((await indicateurs.innerText()).includes('5°') && (await indicateurs.innerText()).includes('0,299'), 'Qualité : recommandation IGS à 5° et RMS local en mètres');
    const seuils = indicateurs.getByRole('row', { name: /Seuils de la Station/ });
    ok((await seuils.innerText()).includes('seuils respectés'), 'Qualité : résultat local par récepteur');
    if (chs.length > 1) ok((await seuils.innerText()).includes('données insuffisantes'), 'Qualité : données insuffisantes distinctes');
    await pr.unroute(qcUrl);

    // ---- Disponibilité (flux-dispo.html)
    await ouvrir('flux-dispo.html');
    eq(norm(await F.locator('main h1').innerText()), 'Disponibilité', 'Disponibilité : titre de la maquette');
    const dp = await lire('/api/flux/disponibilite?days=30'), cp = await lire('/api/flux/coupures?days=30');
    const v = chs.map((c) => dp.chains.find((x) => x.id === c.id)).filter(Boolean).map((x) => x.availability_pct);
    eq(norm(await F.locator('main .kpi').nth(0).innerText()), v.length ? fr(v.reduce((s, x) => s + x, 0) / v.length, 2) + ' %' : '—', 'Disponibilité sur 30 jours : moyenne de /api/flux/disponibilite');
    const lignes = F.locator('main section.p.c12').first().locator('[style*="grid-template-columns:repeat(30"]');
    eq(await lignes.count(), chs.length, 'calendrier : une ligne par récepteur');
    eq(await lignes.first().locator('> div').count(), 30, 'calendrier : 30 cases');
    const nOut = cp.outages.filter((o) => chs.some((c) => c.id === o.chain)).length;
    ok(nOut ? await F.locator('main section.p.c12').nth(1).locator('tbody tr').count() >= 1 : norm(await F.locator('main section.p.c12').nth(1).locator('tbody').innerText()) === 'Aucune coupure de plus de 30 s sur 30 jours.',
      'Coupures : liste de /api/flux/coupures (route ajoutée en C)' + (nOut ? '' : ' : aucune sur cette Station d\'essai'));
    const nk = Number(norm(await F.locator('main .kpi').nth(1).innerText()).replace(/\s/g, ''));
    ok(nOut ? nk >= 1 && nk <= nOut : nk === 0, 'Coupures : nombre affiché (' + nk + ', coupures regroupées « Tous » quand elles touchent tous les récepteurs)');
    // Les bandes attendent une minute de mesure (avant : ni bande ni « 0,0 % ») : la Station d'essai est
    // trop récente, sa réponse est reprise avec dix minutes de mesure.
    await pr.route('**/api/flux/report?*', async (r) => {
      const j = await (await r.fetch()).json();
      for (const c of j.chains) c.from_ms = c.to_ms - 600000;
      await r.fulfill({ json: j });
    });
    await ouvrir('flux-dispo.html');
    ok(await F.locator('main [data-ajout=bandes] [role=img] > div').count() >= chs.length, 'ajout : bandes des dernières 24 heures de l\'ancien écran');
    await pr.unroute('**/api/flux/report?*');

    // ---- Détail par récepteur (flux-detail.html)
    await ouvrir('flux-detail.html');
    eq(norm(await F.locator('main h1').innerText()), 'Détail par récepteur', 'Détail : titre de la maquette');
    const cartes = F.locator('main > .g').first().locator('section.p.c4');
    eq(await cartes.count(), chs.length, 'Détail : une fiche par récepteur');
    const cd = await lire('/api/flux/compteurs');
    for (let k = 0; k < chs.length; k++) {
      const c = cartes.nth(k), id = ident(chs[k].id);
      eq(norm(await c.locator('h2').innerText()), nomRx(k), `fiche ${k + 1} : nom (/api/vigie)`);
      eq(norm(await c.locator('h2 + span').innerText()), id.mountpoint || '', `fiche ${k + 1} : point de montage (/api/vigie)`);
      const t = norm(await c.innerText());
      ok(t.includes('Modèle') && t.includes(id.receiver && id.receiver.model ? id.receiver.model : 'non annoncé'), `fiche ${k + 1} : modèle annoncé par le récepteur, sinon « non annoncé »`);
      const o = cd.chains.find((x) => x.id === chs[k].id).bytes_today;
      ok(/Octets aujourd'hui\s*[\d\s]+( k)?/.test(t) && o >= 0, `fiche ${k + 1} : octets envoyés depuis minuit (/api/flux/compteurs, ${o} au relevé)`);
    }
    eq(await etatBloc(F.locator('main > .g').first().locator('section.p').first()), '', 'contre-épreuve : Détail, la Station reçoit, pas de bloc « Vide »');
    await ouvrir('flux.html');
    eq(await etatBloc(F.locator('main section.p.c7')), '', 'contre-épreuve : Chiffres du moment, la Station reçoit, pas de bloc « Vide »');
    await ouvrir('flux-dispo.html');
    eq(await etatBloc(F.locator('main section.p.c12').nth(1)), '', 'contre-épreuve : Coupures, des jours sont enregistrés, pas de bloc « Vide » (« aucune coupure » n\'est pas « rien enregistré »)');
    await ouvrir('flux-detail.html');
    const det = F.locator('main [data-ajout=detail]');
    eq(await det.count(), 1, 'ajout : détail d\'un récepteur (courbes, ciel, entrées, sorties, messages de l\'ancien écran)');
    eq(await det.locator('table').first().locator('tbody tr').count(), st.pipelines.find((p) => p.id === chs[0].id).inputs.length, 'ajout : une ligne par entrée du récepteur');

    // ---- Anglais
    await ouvrir('flux.html');
    await F.locator('[data-act=menu]').first().click();
    await F.locator('[data-act=en]').first().click();
    const E = pr.locator('[data-lang="en"]');
    await E.locator('main h1').waitFor();
    eq(norm(await E.locator('main h1').innerText()), 'Receiver comparison', 'anglais : Comparaison');
    for (const [p, t] of [['flux-qualite.html', 'Signal quality'], ['flux-dispo.html', 'Availability'], ['flux-detail.html', 'Per receiver']]) {
      await pr.goto(base + '/vigie/' + p);
      await E.locator('main h1').waitFor();
      eq(norm(await E.locator('main h1').innerText()), t, 'anglais : ' + p);
    }
    if (!(await E.locator('[data-act=fr]').first().isVisible())) await E.locator('[data-act=menu]').first().click();
    await E.locator('[data-act=fr]').first().click();
    if (await F.locator('[data-act=fr]').first().isVisible()) await F.locator('[data-act=menu]').first().click();

    // ---- Donnée inconnue : la Station répond en erreur pour la disponibilité, puis « Réessayer ».
    coupe = true;
    await pr.route('**/api/flux/disponibilite?*', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"code":"internal","message":"essai"}' }));
    await ouvrir('flux-dispo.html');
    const inc = F.locator('main section.p.c12').first().locator('.vide');
    ok((await inc.innerText()).includes('Donnée inconnue') && (await inc.innerText()).includes('pas zéro'), 'état « Donnée inconnue » : dit que la valeur n\'est pas zéro');
    ok(norm(await F.locator('main .kpi').nth(0).innerText()) === '—', 'état « Donnée inconnue » : pas de chiffre inventé (« — »)');
    await pr.unroute('**/api/flux/disponibilite?*');
    await inc.locator('[data-reessayer]').click();
    await pr.waitForFunction(() => !document.querySelector('[data-lang="fr"] main section.p.c12 [data-reessayer]'), null, { timeout: 15000 });
    ok(true, 'état « Donnée inconnue » : « Réessayer » relit la Station');
    coupe = false;

    // ---- Messages RTCM « inconnu » : compteur des messages (/api/flux/history) en erreur ; puis
    // « Réessayer » (contre-épreuve : la liste revient, sans étiquette). Types observés attendus (10 s au plus).
    const avecTypes = async () => { const s2 = await lire('/api/status'); return chs.some((c) => Object.keys((s2.pipelines.find((p) => p.id === c.id) || {}).types || {}).length); };
    for (let i = 0; i < 20 && !(await avecTypes()); i++) await new Promise((r) => setTimeout(r, 500));
    ok(await avecTypes(), 'messages RTCM envoyés par les faux récepteurs (types dans /api/status)');
    coupe = true;
    await pr.route('**/api/flux/history?*', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"code":"internal","message":"essai"}' }));
    await ouvrir('flux.html');
    const msg = F.locator('main section.p.c5');
    eq(await etatBloc(msg), 'Inconnu', 'Messages RTCM : étiquette « Inconnu » quand le compteur des messages ne se lit pas');
    ok(norm(await msg.locator('.vide').innerText()).includes('Le compteur des messages n\'est pas lisible') && await msg.locator('table').count() === 0, 'Messages RTCM inconnu : la raison, pas de tableau de « — »');
    await pr.unroute('**/api/flux/history?*');
    await msg.locator('[data-reessayer]').click();
    await pr.waitForFunction(() => !!document.querySelector('[data-lang="fr"] main section.p.c5 table'), null, { timeout: 15000 });
    eq(await etatBloc(msg), '', 'contre-épreuve : compteur relu, la liste des messages revient sans étiquette');
    // ---- Indicateurs de qualité « inconnu » : rapport (/api/flux/report) en erreur, puis « Réessayer ».
    await pr.route('**/api/flux/report?*', (r) => r.fulfill({ status: 500, contentType: 'application/json', body: '{"code":"internal","message":"essai"}' }));
    await ouvrir('flux-qualite.html');
    const ind = F.locator('main section.p.c12').first();
    eq(await etatBloc(ind), 'Inconnu', 'Indicateurs de qualité : étiquette « Inconnu » quand le rapport ne se lit pas');
    ok(norm(await ind.locator('.vide').innerText()).includes('pas zéro'), 'Indicateurs inconnus : la valeur n\'est pas zéro');
    await pr.unroute('**/api/flux/report?*');
    await ind.locator('[data-reessayer]').click();
    await pr.waitForFunction(() => !document.querySelector('[data-lang="fr"] main section.p.c12 [data-reessayer]'), null, { timeout: 15000 });
    ok(await etatBloc(ind) !== 'Inconnu', 'contre-épreuve : rapport relu, plus d\'étiquette « Inconnu »');
    coupe = false;

    // ---- Station muette (récepteur déclaré, rien reçu) : chaque bloc dit « Vide », aucun chiffre inventé.
    if (a.muette) {
      const vides = [['flux.html', 'main section.p.c12 >> nth=0', 'Signal moyen'], ['flux.html', 'main section.p.c7', 'Chiffres du moment'],
        ['flux.html', 'main section.p.c5', 'Messages RTCM observés par récepteur'], ['flux-qualite.html', 'main section.p.c12 >> nth=0', 'Indicateurs de qualité'],
        ['flux-dispo.html', 'main section.p.principale', '30 derniers jours'], ['flux-dispo.html', 'main section.p.liste-coupures', 'Coupures'],
        ['flux-detail.html', 'main > .g >> nth=0 >> section.p >> nth=0', 'Détail par récepteur']];
      // Après une minute environ, une Station muette note une coupure « en cours » et la carte la montre : son
      // état « Vide » est celui du début. Les deux moments sont donnés à la page, quel que soit l'âge de la Station.
      let coupures = [];
      await pr.route('**/api/flux/coupures?*', async (r) => {
        const j = await (await r.fetch()).json();
        await r.fulfill({ json: Object.assign(j, { outages: coupures, total: coupures.length }) });
      });
      for (const [p, sel, nom] of vides) {
        await ouvrir(p, a.muette);
        eq(await etatBloc(F.locator(sel)), 'Vide', `Station muette, ${p} : « ${nom} » étiquette « Vide »`);
        ok(norm(await F.locator(sel).locator('.vide .vt').innerText()) === 'Rien encore enregistré', `Station muette, ${p} : « ${nom} » dit « Rien encore enregistré »`);
        if (p === 'flux.html' && nom === 'Chiffres du moment') ok(await F.locator(sel).locator('table').count() === 0, 'Station muette : pas de tableau de « 0 » ni de « — » dans les chiffres du moment');
        if (p === 'flux-detail.html') eq(await F.locator('main > .g').first().locator('section.p.c4').count(), 0, 'Station muette : pas de fiche vide par récepteur');
      }
      coupures = [{ cause: 'reception', chain: 'toit', from_ms: Date.now() - 85000, ongoing: true, s: 85 }];
      await ouvrir('flux-dispo.html', a.muette);
      const liste = F.locator('main section.p.liste-coupures');
      eq(await etatBloc(liste), '', 'Station muette, coupure en cours : « Coupures » n\'est plus « Vide »');
      ok((await liste.locator('tbody tr').count()) === 1 && norm(await liste.innerText()).includes('(en cours)'), 'Station muette : la coupure en cours est listée');
      await pr.unroute('**/api/flux/coupures?*');
    }

    // ---- Station injoignable
    coupe = true;
    await ouvrir('flux.html');
    await pr.route('**/api/**', (r) => r.abort());
    await F.locator('main .stale .stalebar').waitFor({ timeout: 20000 });
    ok(norm(await F.locator('main .stale .stalebar').innerText()).startsWith('Dernières valeurs reçues à '), 'injoignable : dernières valeurs gardées, en gris, avec l\'heure du dernier relevé');
    ok(await F.locator('main .stale section.p.c7 table').count() === 1, 'injoignable : les chiffres restent affichés (pas de valeur inventée)');
    await pr.unroute('**/api/**');
    await pr.waitForFunction(() => !document.querySelector('[data-lang="fr"] main .stale'), null, { timeout: 20000 });
    ok(true, 'injoignable : retour à la normale');
    coupe = false;

    // ---- Téléphone : pas de défilement horizontal, sur les quatre pages.
    await pr.setViewportSize({ width: 360, height: 800 });
    for (const p of ['flux.html', 'flux-qualite.html', 'flux-dispo.html', 'flux-detail.html']) {
      await ouvrir(p);
      ok(await pr.evaluate(() => document.documentElement.scrollWidth <= 360), `téléphone (360 px) : ${p} sans défilement horizontal`);
    }
    await pr.setViewportSize({ width: 1440, height: 900 });

    // ---- Désactivé : historiques. Réglage vraiment coupé sur la Station d'essai (mot de passe créé
    // pour l'essai, jamais écrit), puis rétabli.
    const mdp = crypto.randomBytes(18).toString('base64url');
    const cre = await ctx.request.post(base + '/api/login/setup', { data: { password: mdp } });
    if (cre.status() !== 200) {
      console.log('NON ESSAYABLE ICI : « Désactivé : historiques » (un mot de passe existe déjà sur cette Station d\'essai, réponse ' + cre.status() + ')');
    } else {
      const off = await ctx.request.post(base + '/api/vigie/settings', { data: { historiques: false } });
      eq(off.status(), 200, 'historiques coupés sur la Station d\'essai (POST /api/vigie/settings)');
      const vides = [['flux.html', 'main section.p.c12 >> nth=0'], ['flux-qualite.html', 'main section.p.c5'], ['flux-qualite.html', 'main section.p.c7'],
        ['flux-dispo.html', 'main section.p.c12 >> nth=0'], ['flux-dispo.html', 'main section.p.c12 >> nth=1']];
      for (const [p, sel] of vides) {
        await ouvrir(p);
        const b = F.locator(sel).locator('.vide');
        const t = norm(await b.innerText());
        ok(t.startsWith('Désactivé : historiques') && await b.locator('a.va').count() === 1, `${p} : « Désactivé : historiques », avec le lien vers le réglage`);
      }
      eq(norm(await F.locator('main .kpi').nth(1).innerText()), '—', 'Disponibilité, historiques coupés : nombre de coupures inconnu (« — »), pas zéro');
      const on = await ctx.request.post(base + '/api/vigie/settings', { data: { historiques: true } });
      eq(on.status(), 200, 'historiques rétablis sur la Station d\'essai');
    }

    eq(fautes.length, 0, 'aucune erreur de script ni violation de la politique de sécurité' + (fautes.length ? ' : ' + fautes.join(' | ') : ''));
    console.log(`${n} vérifications : tout est bon`);
  } finally {
    await navig.close();
  }
})().catch((e) => { console.error('ÉCHEC ' + e.message); process.exit(1); });

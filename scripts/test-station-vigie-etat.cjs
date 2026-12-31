// SPDX-License-Identifier: AGPL-3.0-or-later
// Pages « État » de l'interface Vigie de la Station C (/vigie/etat-ciel.html, etat-position.html,
// etat-liaisons.html, etat-journal.html, etat-etats-vides.html), dans Chromium, contre la vraie Station C
// lancée par c_port/station-reseau/tools/essai_vigie_station.py sur 127.0.0.1, avec des faux récepteurs
// (flux RTCM simulé) ; toute autre adresse est refusée. Politique de sécurité en mode bloquant (en-têtes
// de la Station) : aucune violation ni erreur de script permise.
// Vérifie, chaque bloc comparé aux réponses de l'API de la même Station :
//   - ciel : un satellite par ligne (14 dans le tableau, les autres dans « Autres satellites »), une barre
//     par satellite, choix du récepteur (mode pro), positions inconnues dites ;
//   - position : position non déclarée, écart et historique vides (états de la maquette) ;
//   - liaisons : une ligne par sortie, chemin des corrections, rover NTRIP branché sur le caster de la
//     Station (vrai client sur 127.0.0.1, avec une phrase GGA) : identifiant masqué, point de montage,
//     solution « fixe RTK » ; relance de la liaison au hub : fenêtre, envoi, refus 401 dit (aucun mot de
//     passe choisi), Échap ferme ;
//   - journal : état vide, relèves après remise à l'heure, filtres, téléchargement ;
//   - états vides : 11 blocs, 3 cartes chacun ;
//   - anglais, téléphone (360 px, sans défilement horizontal) pour chaque page.
// Usage : node scripts/test-station-vigie-etat.cjs --station http://127.0.0.1:PORT
'use strict';
const assert = require('assert');
const net = require('net');
// Playwright complet, ou « playwright-core » seul avec le Chrome de la machine (CSP_CHROME : CI).
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1') {
    console.error('usage : node scripts/test-station-vigie-etat.cjs --station http://127.0.0.1:PORT');
    process.exit(2);
  }
  return a;
}
let n = 0;
function eq(obtenu, attendu, quoi) { n++; assert.strictEqual(obtenu, attendu, quoi + ' : « ' + obtenu + ' »'); console.log('ok    ' + quoi); }
function ok(cond, quoi) { n++; assert(cond, quoi); console.log('ok    ' + quoi); }

// Rover NTRIP d'essai : se branche sur le caster de la Station (127.0.0.1 seulement), envoie une phrase
// GGA (solution fixe RTK, position du jeu de la maquette), puis reste branché jusqu'à close().
function gga() {
  const s = 'GPGGA,092914.00,4713.1018,N,00036.7769,W,4,12,0.8,87.4,M,47.0,M,1.0,0000';
  let x = 0;
  for (const c of s) x ^= c.charCodeAt(0);
  return '$' + s + '*' + x.toString(16).toUpperCase().padStart(2, '0') + '\r\n';
}
function rover(port, mp) {
  return new Promise((ok, ko) => {
    const so = net.connect({ host: '127.0.0.1', port }, () => {
      so.write(`GET /${mp} HTTP/1.1\r\nHost: 127.0.0.1\r\nNtrip-Version: Ntrip/2.0\r\nUser-Agent: NTRIP essai-vigie\r\n\r\n`);
    });
    let rep = '';
    so.on('data', (d) => {
      if (rep === null) return;
      rep += d.toString('latin1');
      if (/\r\n\r\n/.test(rep) || rep.length > 64) {
        const premier = rep.split('\r\n')[0];
        rep = null;
        if (!/ 200 /.test(premier)) { so.destroy(); ko(new Error('caster : ' + premier)); return; }
        so.write(gga());
        ok(so);
      }
    });
    so.on('error', ko);
  });
}

(async () => {
  const a = args();
  const base = a.station;
  const lire = async (c) => (await fetch(base + c)).json();
  const navig = await chromium.launch({ ...(process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME } : {}) });
  const ctx = await navig.newContext({ viewport: { width: 1440, height: 900 }, locale: 'fr-FR', timezoneId: 'Europe/Paris', acceptDownloads: true });
  await ctx.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
  const fautes = [];
  const ouvrir = async (page) => {
    const pr = await ctx.newPage();
    await require("./vigie-ouvrir.cjs")(pr);
    pr.on('console', (m) => { if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(page + ' : ' + m.text()); });
    pr.on('pageerror', (e) => fautes.push(page + ' : erreur de script : ' + e.message));
    await pr.goto(base + '/vigie/' + page);
    await pr.locator('[data-lang="fr"] main h1').waitFor();
    return pr;
  };
  // Anglais (menu « Affichage »), puis retour au français ; téléphone (360 px) sans défilement horizontal.
  const anglaisTelephone = async (pr, page, titreEn, detailEn) => {
    const fr = pr.locator('[data-lang="fr"]'), en = pr.locator('[data-lang="en"]');
    const afficher = fr.locator('header [data-act=menu][aria-controls]');
    const fermer = fr.locator('[data-menu] [data-act=menu]');
    const actif = el => el === document.activeElement;
    await afficher.press('Enter');
    ok(await fermer.evaluate(actif), page + ' : focus dans Affichage');
    await fr.locator('[data-menu] [data-act=still]').press('Escape');
    ok(await afficher.evaluate(actif), page + ' : retour après Échap');
    eq(await afficher.getAttribute('aria-expanded'), 'false', page + ' : menu fermé');
    await afficher.press('Enter');
    await fermer.press('Enter');
    ok(await afficher.evaluate(actif), page + ' : retour après Fermer');
    await afficher.press('Enter');
    await fr.locator('[data-act=en]').first().press('Enter');
    await en.locator('main h1').waitFor();
    ok(await en.locator('[data-act=en]').first().evaluate(actif), page + ' : focus sur la langue choisie');
    eq((await en.locator('main h1').innerText()).trim(), titreEn, page + ' : anglais');
    if (detailEn) ok((await en.locator('main').innerText()).includes(detailEn), page + ' : ' + detailEn);
    if (!(await en.locator('[data-act=fr]').first().isVisible())) await en.locator('[data-act=menu]').first().click();
    await en.locator('[data-act=fr]').first().click();
    if (await fr.locator('[data-act=fr]').first().isVisible()) await fr.locator('[data-act=menu]').first().click();
    await fr.locator('main h1').waitFor();
    await pr.setViewportSize({ width: 360, height: 800 });
    await pr.waitForTimeout(300);
    ok(await pr.evaluate(() => document.documentElement.scrollWidth <= 360), page + ' : téléphone (360 px), pas de défilement horizontal');
    await pr.setViewportSize({ width: 1440, height: 900 });
  };
  let so = null;
  try {
    const st = await lire('/api/status'), vg = await lire('/api/vigie');
    ok(!('mode' in vg) && vg.max_receivers === 4, 'une seule Station, tout pro d\'origine : /api/vigie sans « mode », 4 récepteurs au plus');
    const chs = st.pipelines.slice(0, 4);

    // ---- Ciel et signal
    {
      const pr = await ouvrir('etat-ciel.html');
      const fr = pr.locator('[data-lang="fr"]');
      eq((await fr.locator('main h1').innerText()).trim(), 'Ciel et signal', 'ciel : titre');
      eq(await fr.locator('main [role=group] > a[data-rx]').count(), chs.length, 'ciel : un bouton par récepteur');
      const verifier = async (p, quoi) => {
        const lignes = await fr.locator('main section.p.c12 tbody tr').count();
        eq(lignes, p.sky.length, quoi + ' : une ligne par satellite (14 dans le tableau, les autres plus bas)');
        eq(await fr.locator('main section.p.c7 [title*="dB-Hz"]').count(), p.sky.length, quoi + ' : une barre par satellite');
        const util = p.sky.filter((s) => Object.keys(s.cnr || {}).length).length;
        ok((await fr.locator('main section.p.c5').first().innerText()).includes(util + ' avec signal reçu · ' + p.sky.length + ' vus'), quoi + ' : satellites avec signal reçu et vus');
        if (p.sky.some((s) => s.az === null)) ok((await fr.locator('main').innerText()).includes('inconnue'), quoi + ' : position des satellites inconnue, dite');
      };
      await verifier(chs[0], 'ciel, récepteur 1');
      if (chs.length > 1) {
        await fr.locator('main [role=group] > a[data-rx="1"]').click();
        await pr.waitForFunction(() => document.querySelector('[data-lang="fr"] main [role=group] > a[data-rx="1"]').getAttribute('aria-current') === 'true');
        const st2 = await lire('/api/status');
        await verifier(st2.pipelines[1], 'ciel, récepteur 2');
      }
      await anglaisTelephone(pr, 'ciel', 'Sky and signal');
      await pr.close();
    }

    // ---- Position
    {
      const pos = await lire('/api/position');
      const pr = await ouvrir('etat-position.html');
      const fr = pr.locator('[data-lang="fr"]');
      const t = await fr.locator('main').innerText();
      if (!pos.pipelines[0].declared) ok(t.includes('Position non déclarée'), 'position : non déclarée, dit');
      ok(t.includes('Rien encore enregistré'), 'position : écart et historique vides (états de la maquette)');
      const refs = await lire('/api/vigie/references');
      if (refs.entries.some((e) => e.chain === chs[0].id)) ok(await fr.locator('main section.p.c12 button[data-moyenne][disabled]').count() === 1, 'position : « nouvelle moyenne au hub » éteinte dans l\'historique (aucun hub réglé)');
      else {
        eq(await fr.locator('main section.p.c12 button').count(), 0, 'position : historique vide, sans bouton');
        eq(await fr.locator('main button[data-moyenne][disabled]').count(), 1, 'position : « nouvelle moyenne au hub » éteinte dans la partie ajoutée (aucun hub réglé)');
      }
      ok(t.includes('Contrôle autonome'), 'position : contrôle autonome (ancien écran)');
      // Demande de nouvelle moyenne (contrat 23) : sans hub réglé, la raison est écrite sur la page.
      ok(t.includes('Non disponible : aucun hub n\'est réglé pour ce récepteur'), 'position : nouvelle moyenne au hub non disponible sans hub, raison écrite');
      await anglaisTelephone(pr, 'position', 'Position');
      await pr.close();
    }

    // Retour de connexion. Trois références fictives et une session simulée, sans modifier la Station.
    {
      const pr = await ctx.newPage();
      await require("./vigie-ouvrir.cjs")(pr);
      const pipelines = [1, 2, 3].map((n) => ({ id: 'essai' + n }));
      await require("./vigie-ouvrir.cjs")(pr);
      pr.on('pageerror', (e) => fautes.push('retour Position : ' + e.message));
      let connecte = false, refuser = true;
      await pr.route('**/api/status', (r) => r.fulfill({ json: { ...st, pipelines, logged_in: connecte } }));
      await pr.route('**/api/position', (r) => r.fulfill({ json: { precise: connecte, pipelines:
        pipelines.map((p, k) => ({ ...p, declared: true, llh: connecte ? [40 + k, 1, 100] : null })) } }));
      await pr.route('**/api/login', (r) => {
        if (r.request().method() === 'POST') {
          if (refuser) return r.fulfill({ status: 401, json: { error: 'Refus simulé' } });
          connecte = true;
        }
        return r.fulfill({ json: { configured: true, logged_in: connecte } });
      });
      for (const n of [3, 1]) {
        connecte = false;
        await pr.goto(base + '/vigie/etat-position.html');
        if (n === 3) await pr.locator('main a[data-rx="2"]').click();
        const lien = pr.getByRole('link', { name: 'Se connecter pour voir les coordonnées' });
        await lien.click();
        await pr.locator('main h1').first().waitFor();
        eq(new URL(pr.url()).pathname, '/vigie/connexion.html', 'position : le lien mène à la connexion');
        if (n === 3) {
          await pr.locator('#sm-mdp1').fill('essai-refus');
          await pr.locator('#sm-go').click();
          await pr.locator('#sm-msg').getByText('Refus simulé').waitFor();
          await pr.locator('#sm-plus-tard').click();
          await pr.locator('#cx-entrer').waitFor();
          eq(new URL(pr.url()).pathname, '/vigie/connexion.html', 'position : refus puis annulation, aucune redirection privilégiée');
          await pr.goBack();
          await lien.waitFor();
          ok(!(await pr.locator('main').innerText()).includes('42,000 000 00°'), 'position : coordonnées masquées après le refus');
          await lien.click();
        }
        refuser = false;
        await pr.locator('#sm-mdp1').fill('essai-retour');
        await pr.locator('#sm-go').click();
        await pr.waitForURL(/\/vigie\/etat-position\.html/);
        await pr.locator('main a[data-rx][aria-current=true]').waitFor();
        eq(await pr.locator('main a[data-rx][aria-current=true]').getAttribute('data-rx'), String(n - 1), 'position : retour sur R' + n);
        ok((await pr.locator('main').innerText()).includes((39 + n) + ',000 000 00°'), 'position : latitude de R' + n + ' après connexion');
      }
      await pr.close();
    }

    // ---- Liaisons
    {
      const sortie = chs[0].outputs.find((o) => o.kind === 'ntrip_caster');
      ok(!!sortie, 'liaisons : la chaîne 1 a un caster local');
      const m = /:(\d+)\/(\S+)/.exec(sortie.label);
      so = await rover(Number(m[1]), m[2]);
      const pr = await ouvrir('etat-liaisons.html');
      const fr = pr.locator('[data-lang="fr"]');
      const nsorties = chs.reduce((s, p) => s + p.outputs.length, 0);
      eq(await fr.locator('main section.p.c7 tbody tr').count(), nsorties, 'liaisons : une ligne par sortie');
      ok((await fr.locator('main section.p.c12').first().innerText()).includes('aucun hub'), 'liaisons : chemin, aucun hub réglé');
      await pr.waitForFunction(() => /Rover [0-9A-F]{4}/.test(document.querySelector('[data-lang="fr"] main section.p.c5').innerText), null, { timeout: 20000 });
      const rv = await lire('/api/vigie/rovers');
      eq(rv.rovers.length, 1, 'rovers : un rover branché (/api/vigie/rovers)');
      const tr = await fr.locator('main section.p.c5 tbody tr').first().innerText();
      ok(tr.includes('Rover ' + rv.rovers[0].id.toUpperCase()) && tr.includes(m[2]), 'rovers : identifiant masqué et point de montage');
      eq(rv.rovers[0].differential_age_s, 1, 'rovers : champ 13 de la GGA du témoin');
      ok(tr.includes('Âge différentiel déclaré') && tr.includes('1,0 s'), 'rovers : âge déclaré dans la ligne du témoin');
      ok(tr.includes('fixe RTK'), 'rovers : solution tirée de sa phrase GGA');
      ok(!/127\.0\.0\.1/.test(await fr.locator('main section.p.c5').innerText()), 'rovers : adresse du rover jamais montrée');
      // Relance de la liaison au hub. La Station d'essai n'a pas de hub : la fenêtre le dit et le bouton
      // est désactivé.
      await fr.locator('main [data-relancer]').click();
      await pr.locator('[data-lang="fr"] .dlg[role=dialog]').waitFor();
      ok((await pr.locator('[data-lang="fr"] .dlg[role=dialog] h2').innerText()).includes('Relancer la liaison au hub'), 'relance : fenêtre de confirmation');
      eq(await pr.evaluate(() => location.hash), '#relancer', 'relance : adresse « #relancer »');
      ok((await pr.locator('[data-lang="fr"] .dlg[role=dialog]').innerText()).includes('Aucun hub'), 'relance sans hub : dit dans la fenêtre');
      ok(await pr.locator('[data-lang="fr"] [data-confirmer]').isDisabled(), 'relance sans hub : bouton désactivé');
      await pr.keyboard.press('Escape');
      await pr.waitForFunction(() => !document.querySelector('[data-lang="fr"] .dlg[role=dialog]'));
      ok(true, 'relance : Échap ferme la fenêtre');
      // Avec un hub (seul /api/status de cette page est complété d'un hub, 127.0.0.1) : le vrai POST part
      // vers la Station, qui le refuse sans session (401) ; la page dit le refus.
      const ph = await ctx.newPage();
      await require('./vigie-proteger.cjs').sansSession(ph, base, '**/api/vigie/hub/relancer');
      await require("./vigie-ouvrir.cjs")(ph);
      ph.on('pageerror', (e) => fautes.push('liaisons (hub) : erreur de script : ' + e.message));
      await ph.route('**/api/status', async (r) => {
        const v = await (await fetch(base + '/api/status')).json();
        v.hub = { state: 'error', url: 'https://127.0.0.1:9', metadata_revision: null, last_error: 'essai', next_try_ms: null };
        r.fulfill({ contentType: 'application/json', body: JSON.stringify(v) });
      });
      await ph.goto(base + '/vigie/etat-liaisons.html#relancer');
      const dh = ph.locator('[data-lang="fr"] .dlg[role=dialog]');
      await dh.waitFor();
      // Finitions : le premier bouton de la fenêtre garde le focus (accessibilité), avec le contour de focus du
      // navigateur : aucun style posé par la page (les attributs style viennent tous des maquettes, et la feuille
      // des maquettes n'a pas de règle de focus) ; l'écart avec la maquette, image sans focus, est déclaré (C2).
      await ph.waitForFunction(() => document.activeElement && document.activeElement.matches('[data-lang="fr"] .dlg .pied > button:first-child'));
      const fo = await ph.evaluate(() => {
        const b = document.activeElement, c = getComputedStyle(b);
        return { visible: b.matches(':focus-visible'), contour: c.outlineStyle, largeur: c.outlineWidth, style: b.style.getPropertyValue('outline') };
      });
      eq(JSON.stringify([fo.visible, fo.contour !== 'none' && fo.largeur !== '0px', fo.style]), JSON.stringify([true, true, '']),
        'relance : premier bouton focalisé, contour de focus visible, aucun style posé par la page (' + JSON.stringify(fo) + ')');
      await ph.keyboard.press('Tab');
      const fo2 = await ph.evaluate(() => document.activeElement === document.querySelector('[data-lang="fr"] .dlg .pied > button:first-child'));
      eq(fo2, false, 'relance : focus déplacé (Tab)');
      await ph.keyboard.press('Shift+Tab');
      const [rep] = await Promise.all([ph.waitForResponse((r) => r.url().endsWith('/api/vigie/hub/relancer')), ph.locator('[data-lang="fr"] [data-confirmer]').click()]);
      eq(rep.status(), 401, 'relance : POST /api/vigie/hub/relancer refusé sans session');
      // La fenêtre du mot de passe s'ouvre d'abord ; refermée, celle de la relance est toujours là et dit le refus.
      await ph.locator('#sm-mdp1').waitFor();
      ok(true, 'relance : la fenêtre du mot de passe s\'ouvre');
      await ph.keyboard.press('Escape');
      await ph.locator('#sm-mdp1').waitFor({ state: 'detached' });
      await ph.waitForFunction(() => /refusée/.test((document.querySelector('[data-lang="fr"] .dlg[role=dialog]') || {}).innerText || ''));
      ok(true, 'relance : refus dit dans la fenêtre');
      eq(await ph.evaluate(() => location.hash), '#resultat', 'relance : adresse « #resultat »');
      await ph.locator('[data-lang="fr"] [data-fermer]').first().click();
      await ph.waitForFunction(() => !document.querySelector('[data-lang="fr"] .dlg[role=dialog]'));
      ok(true, 'relance : « Fermer » ferme la fenêtre');
      await ph.close();
      // Hub en cours de connexion et sortie en retard (réponses complétées) : deux textes distincts, dans les
      // deux langues.
      {
        const pc = await ctx.newPage();
        await require("./vigie-ouvrir.cjs")(pc);
        pc.on('pageerror', (e) => fautes.push('liaisons (hub en attente) : erreur de script : ' + e.message));
        await pc.route('**/api/status', async (r) => {
          const v = await (await fetch(base + '/api/status')).json();
          v.hub = { state: 'connecting', url: 'https://127.0.0.1:9', metadata_revision: null, last_error: null, next_try_ms: null };
          v.pipelines[0].outputs = v.pipelines[0].outputs.map((x) => ({ ...x, state: 'connected', freshness: { late: true, pending_age_ms: 3000, max_age_ms: 5000 } }));
          r.fulfill({ contentType: 'application/json', body: JSON.stringify(v) });
        });
        await pc.goto(base + '/vigie/etat-liaisons.html');
        for (const [lg, hub, file] of [['fr', 'en attente', 'En attente 3,0 s'], ['en', 'waiting', 'Queued 3.0 s']]) {
          const vue = pc.locator('[data-lang="' + lg + '"]');
          if (lg === 'en') {
            await pc.locator('[data-lang="fr"] [data-act=menu]').first().click();
            await pc.locator('[data-lang="fr"] [data-act=en]').first().click();
          }
          await vue.locator('main h1').waitFor();
          const etape = vue.locator('main .etape-liaison').filter({ has: pc.getByText('Hub', { exact: true }) });
          eq(await etape.locator('> div').last().textContent(), hub, 'liaisons, ' + lg + ' : étape « Hub » en cours de connexion');
          eq((await vue.locator('main .tableau-liaisons tbody td:last-child small').first().textContent()).trim(), file, 'liaisons, ' + lg + ' : attente de la sortie en retard');
        }
        await pc.locator('[data-lang="en"] [data-act=fr]').first().click();
        await pc.close();
      }
      // Chaque état que la Station donne à une sortie a son texte, jamais le mot interne ; au-delà d'une minute,
      // une durée se lit en minutes puis en heures, au-dessous en secondes. Réponses complétées, dans les deux
      // langues.
      {
        const pe = await ctx.newPage();
        await require("./vigie-ouvrir.cjs")(pe);
        pe.on('pageerror', (e) => fautes.push('liaisons (états et durées) : erreur de script : ' + e.message));
        const lentes = { late: true, pending_age_ms: 754000, max_age_ms: 10000, stale_frames: 0, late_cuts: 0 };
        const cas = [ // état, complément, âge de la dernière écriture, prochain essai ; puis textes attendus
          { state: 'waiting_data', age: null, fr: ['Jamais écrit', 'Attend le récepteur'], en: ['Never written', 'Waiting for the receiver'] },
          { state: 'retry', age: 59900, essai: 40, fr: ['59,9 s', 'Nouvel essai'], en: ['59.9 s', 'Retrying'] },
          { state: 'auth_refused', age: 60000, essai: 600, fr: ['1 min', 'Mot de passe refusé'], en: ['1 min', 'Password refused'] },
          { state: 'not_found', age: 3723000, essai: 300, fr: ['1 h 02', 'Point de montage inconnu'], en: ['1 h 02', 'Unknown mountpoint'] },
          { state: 'connected', age: 259201200, freshness: lentes, fr: ['72 h 00', 'En retardEn attente 12 min'], en: ['72 h 00', 'LateQueued 12 min'] }
        ];
        await pe.route('**/api/status', async (r) => {
          const v = await (await fetch(base + '/api/status')).json();
          const o = v.pipelines[0].outputs.find((x) => x.kind === 'ntrip_caster');
          v.now_ms = Date.now();
          v.pipelines = [{ ...v.pipelines[0], outputs: cas.map((c) => ({ ...o, state: c.state, last_error: null, freshness: c.freshness || null,
            next_retry_ms: c.essai ? v.now_ms + c.essai * 1000 : null })) }];
          r.fulfill({ contentType: 'application/json', body: JSON.stringify(v) });
        });
        await pe.route('**/api/vigie/rtcm', (r) => r.fulfill({ json: { known: true, outputs: [],
          corrections: cas.map((c, index) => ({ chain: chs[0].id, index, correction_age_ms: c.age, rtcm_age_ms: c.age })) } }));
        await pe.goto(base + '/vigie/etat-liaisons.html');
        for (const [lg, details] of [['fr', ['Nouvel essai dans 40 s.', 'Nouvel essai dans 10 min.', 'Nouvel essai dans 5 min.', 'Données en attente depuis 12 min (au plus 10 s)']],
          ['en', ['Next attempt in 40 s.', 'Next attempt in 10 min.', 'Next attempt in 5 min.', 'Data waiting for 12 min (at most 10 s)']]]) {
          const vue = pe.locator('[data-lang="' + lg + '"]');
          if (lg === 'en') {
            await pe.locator('[data-lang="fr"] [data-act=menu]').first().click();
            await pe.locator('[data-lang="fr"] [data-act=en]').first().click();
          }
          await vue.locator('main h1').waitFor();
          const lignes = vue.locator('main section.p.c7 tbody tr');
          eq(await lignes.count(), cas.length, 'liaisons, ' + lg + ' : une ligne par état');
          for (let i = 0; i < cas.length; i++) {
            const valeur = async (k) => (await lignes.nth(i).locator('td').nth(k).locator('> span').last().textContent()).trim();
            eq(await lignes.nth(i).locator('[data-age-rtcm]').textContent(), cas[i][lg][0], 'liaisons, ' + lg + ' : dernière écriture, sortie « ' + cas[i].state + ' »');
            eq(await valeur(5), cas[i][lg][1], 'liaisons, ' + lg + ' : état « ' + cas[i].state + ' »');
          }
          const tout = (await vue.locator('main').innerText()).replace(/\s+/g, ' ');
          for (const x of details) ok(tout.includes(x), 'liaisons, ' + lg + ' : détail « ' + x + ' »');
          ok(!/waiting_data|auth_refused|not_found|— retry/.test(tout), 'liaisons, ' + lg + ' : aucun nom interne à l\'écran');
        }
        await pe.locator('[data-lang="en"] [data-act=fr]').first().click();
        await pe.close();
      }
      // L'état global de la sortie ne prouve aucune écriture de message.
      {
        const pf = await ctx.newPage();
        await require("./vigie-ouvrir.cjs")(pf);
        pf.on('pageerror', e => fautes.push('RTCM : ' + e.message));
        const flux = { chain: chs[0].id, index: 2, mountpoint: 'ESSAI3', types: [
          { type: 1005, produced: true, allowed: false, state: 'excluded', reason: 'keep', sent: 0 },
          { type: 1006, produced: false, allowed: true, state: 'not_produced', sent: 0 },
          { type: 1033, produced: true, allowed: true, state: 'pending', sent: 0 },
          { type: 1077, produced: true, allowed: true, state: 'sent', sent: 194, last_ms: Date.now() },
          { type: 1097, produced: true, allowed: true, state: 'unavailable', sent: 0 }
        ] };
        flux.base_position = { sent: false, reason: 'output_filter', type: 1005, count: 0, last_ms: null };
        let etat = { known: true, since_ms: Date.now() - 15000, outputs: [flux] };
        await pf.route('**/api/vigie/rtcm', r => r.fulfill({ json: etat }));
        await pf.goto(base + '/vigie/etat-liaisons.html');
        const racine = pf.locator('[data-lang="fr"] main');
        await racine.locator('h1').waitFor();
        const zone = racine.locator('[data-rtcm]');
        eq(await zone.count(), 1, 'RTCM : une fiche par sortie NTRIP');
        ok((await zone.innerText()).includes('ESSAI3 · R1'), 'RTCM : montage et récepteur');
        const ligne = n => zone.locator('[data-type="' + n + '"]').innerText();
        ok(/Exclu par la sortie.*sélection/i.test(await ligne(1005)), '1005 exclue par la sélection de cette sortie');
        ok((await ligne(1006)).includes('Non produit'), '1006 non produite');
        ok((await ligne(1033)).includes('En attente'), '1033 encore en attente');
        ok(/Transmis\s+194/.test(await ligne(1077)), '1077 transmise avec compteur');
        ok(!(await ligne(1097)).includes('Transmis'), '1097 sans preuve, aucune transmission annoncée');
        eq(await zone.locator('a.lien-rtcm').last().getAttribute('href'), 'reglages.html#messages-2', 'RTCM : modifier la bonne sortie');
        // Position de la base : le verdict de la Station est dit en clair, avec la raison et le geste.
        const pos = zone.locator('[data-position-base]');
        eq(await pos.getAttribute('data-position-base'), 'output_filter', 'position de la base : raison portée par la fiche');
        const dit = (await pos.innerText()).replace(/\s+/g, ' ');
        ok(/Position de la base : non envoyée/.test(dit) && dit.includes('Le choix des messages de cette sortie ne contient pas la position de la base') &&
          dit.includes('un rover ne peut pas fixer') && dit.includes('Cochez « Position de la base » (message 1005)'), 'position de la base : absente, raison et geste dits (' + dit + ')');
        eq(await pos.locator('a').getAttribute('href'), 'reglages.html#messages-2', 'position de la base : réglage des messages en un clic');
        const cas = async (v, attendu, quoi, lien) => {
          flux.base_position = v;
          await pf.goto(base + '/vigie/etat-liaisons.html');
          await racine.locator('h1').waitFor();
          const p = racine.locator('[data-rtcm] [data-position-base]');
          const txt = (await p.innerText()).replace(/\s+/g, ' ');
          ok(attendu.test(txt), quoi + ' (' + txt + ')');
          if (lien !== undefined) eq(await p.locator('a').count() ? await p.locator('a').getAttribute('href') : null, lien, quoi + ' : lien');
        };
        await cas({ sent: true, reason: null, type: 1006, count: 12, last_ms: Date.now(), age_ms: 252000 }, /Position de la base : envoyée.*Message 1006, dernière écriture \d\d:\d\d:\d\d \(il y a 4 min\)\./, 'position de la base : envoyée, type, heure et âge', null);
        await cas({ sent: true, reason: null, type: 1005, count: 12, last_ms: Date.now() }, /envoyée.*dernière écriture \d\d:\d\d:\d\d\./, 'position de la base : âge inconnu, non inventé', null);
        await cas({ sent: false, reason: 'not_declared', type: 1005, count: 0, last_ms: null }, /non envoyée.*n’est pas réglée dans la Station, et le récepteur ne l’envoie pas.*Réglez la position de la base/, 'position de la base : non réglée', 'reglages.html');
        await cas({ sent: false, reason: 'chain_filter', type: 1005, count: 0, last_ms: null }, /non envoyée.*Le filtre du récepteur retire la position.*\[pipeline\.filter\].*enlevez 1005 et 1006 de drop_types.*liste keep_types, ajoutez-les-y/, 'position de la base : filtre du récepteur', null);
        await cas({ sent: false, reason: 'not_connected', type: 1005, count: 0, last_ms: null }, /non envoyée.*Le récepteur envoie ses messages, mais rien n’est écrit vers ce caster/, 'position de la base : caster non joint', null);
        // Avec une hauteur d'antenne, la Station produit la 1006 : le geste nomme sa case, pas celle de la 1005.
        await cas({ sent: false, reason: 'output_filter', type: 1006, count: 0, last_ms: null }, /non envoyée.*Cochez « Position et hauteur d’antenne » \(message 1006\) pour cette sortie/, 'position de la base : 1006 retirée, bonne case nommée', 'reglages.html#messages-2');
        ok(!(await racine.locator('[data-rtcm] [data-position-base]').innerText()).includes('« Position de la base »'), 'position de la base : 1006 retirée, case de la 1005 non citée');
        await cas({ sent: false, reason: 'output_filter', type: null, count: 0, last_ms: null }, /Cochez « Position de la base » \(message 1005\) ou « Position et hauteur d’antenne » \(message 1006\)/, 'position de la base : type inconnu, les deux cases nommées', 'reglages.html#messages-2');
        await cas({ sent: false, reason: 'receiver_silent', type: 1005, count: 3, last_ms: Date.now(), age_ms: 45000 }, /non envoyée.*ne reçoit plus aucun message RTCM du récepteur.*Dernière écriture : \d\d:\d\d:\d\d \(il y a 45 s\).*Vérifiez l’alimentation, le câble/, 'position de la base : récepteur muet, pas le caster', null);
        ok(!/mot de passe|adresse/.test(await racine.locator('[data-rtcm] [data-position-base]').innerText()), 'position de la base : récepteur muet, aucun renvoi vers les réglages du caster');
        await cas({ sent: false, reason: 'stale', type: 1005, count: 3, last_ms: Date.now() - 300000, age_ms: 300000 }, /non envoyée.*n’a pas été écrite depuis plus de deux minutes, bien plus longtemps que prévu.*\(il y a 5 min\).*toujours la 1005 ou la 1006.*déjà réglée, redémarrez la Station/, 'position de la base : plus écrite depuis deux minutes', 'reglages.html');
        await cas({ sent: false, reason: 'pending', type: 1005, count: 0, last_ms: null }, /Position de la base : en attente.*pas encore écrite vers ce caster.*Rien à faire/, 'position de la base : en attente, sans alarme', null);
        ok(!/ne peut pas fixer|Dernière écriture/.test(await racine.locator('[data-rtcm] [data-position-base]').innerText()), 'position de la base : en attente, ni alarme ni date inventée');
        await cas({ sent: false, reason: 'waiting', type: 1005, count: 0, last_ms: null, age_ms: null }, /Position de la base : en attente.*attend la première position.*Rien à faire/, 'position de la base : démarrage, sans alarme', null);
        ok(!(await racine.locator('[data-rtcm] [data-position-base]').innerText()).includes('ne peut pas fixer'), 'position de la base : démarrage, aucune alarme');
        await cas({ sent: false, reason: 'source_chain', type: 1005, count: 0, last_ms: null, age_ms: null }, /non envoyée.*d’un autre récepteur de la Station, qui ne donne pas la position en ce moment.*autre récepteur n’est pas suspendu.*réglez-y la position/, 'position de la base : prise sur un autre récepteur', null);
        await cas({ sent: false, reason: 'no_observations', type: 1005, count: 0, last_ms: null, age_ms: null }, /non envoyée.*mais pas ses observations au format MSM.*messages MSM/, 'position de la base : observations absentes', null);
        await cas({ sent: false, reason: 'no_data', type: 1005, count: 0, last_ms: null, age_ms: null }, /non envoyée.*n’a encore reçu aucun message RTCM.*Vérifiez le câble/, 'position de la base : rien reçu', null);
        await cas({ sent: false, reason: 'raison_future', type: 1005, count: 0, last_ms: null }, /non envoyée.*La Station ne donne pas la raison/, 'position de la base : raison inconnue dite telle quelle', null);
        delete flux.base_position;
        await pf.goto(base + '/vigie/etat-liaisons.html');
        await racine.locator('h1').waitFor();
        eq(await racine.locator('[data-rtcm]').count(), 1, 'position de la base : fiche gardée sans verdict');
        eq(await racine.locator('[data-position-base]').count(), 0, 'position de la base : rien de déduit sans verdict de la Station');
        await pf.setViewportSize({ width: 360, height: 800 });
        flux.base_position = { sent: false, reason: 'output_filter', type: 1005, count: 0, last_ms: null };
        await pf.goto(base + '/vigie/etat-liaisons.html');
        await racine.locator('h1').waitFor();
        await racine.locator('[data-position-base]').waitFor();
        ok(await pf.evaluate(() => document.documentElement.scrollWidth <= window.innerWidth), 'position de la base : pas de défilement horizontal à 360 px');
        await pf.setViewportSize({ width: 1280, height: 800 });
        {
          const frL = pf.locator('[data-lang="fr"]'), enL = pf.locator('[data-lang="en"]');
          await frL.locator('[data-act=menu]').first().click();
          await frL.locator('[data-act=en]').first().click();
          await enL.locator('main [data-position-base]').waitFor();
          const anglais = (await enL.locator('main [data-position-base]').innerText()).replace(/\s+/g, ' ');
          ok(/Base position: not sent/.test(anglais) && anglais.includes('does not include the base position') &&
            anglais.includes('Tick “Base position” (message 1005)'), 'position de la base : dite en anglais (' + anglais + ')');
          // Chaque raison de la Station a son texte dans les deux langues (la page est relue, langue gardée).
          const enCas = async (v, attendu, quoi) => {
            flux.base_position = v;
            await pf.reload();
            await enL.locator('main [data-position-base="' + (v.sent ? 'sent' : v.reason) + '"]').waitFor();
            const txt = (await enL.locator('main [data-position-base]').innerText()).replace(/\s+/g, ' ');
            ok(attendu.test(txt), quoi + ' (' + txt + ')');
          };
          const v0 = { sent: false, type: 1005, count: 0, last_ms: null, age_ms: null };
          await enCas({ ...v0, reason: 'chain_filter' }, /not sent.*drop_types.*keep_types list, add them/, 'anglais : filtre du récepteur');
          await enCas({ ...v0, reason: 'waiting' }, /Base position: pending.*waiting for the first position.*Nothing to do/, 'anglais : démarrage');
          await enCas({ ...v0, reason: 'pending' }, /Base position: pending.*not written to this caster yet/, 'anglais : en attente');
          await enCas({ ...v0, reason: 'source_chain' }, /not sent.*another receiver of the Station, which is not giving the position right now.*not paused/, 'anglais : autre récepteur');
          await enCas({ ...v0, reason: 'no_observations' }, /not sent.*not its observations in MSM format/, 'anglais : observations absentes');
          await enCas({ ...v0, reason: 'no_data' }, /not sent.*not received any RTCM message.*Check the cable/, 'anglais : rien reçu');
          await enCas({ ...v0, reason: 'receiver_silent' }, /not sent.*no longer receives any RTCM message/, 'anglais : récepteur muet');
          await enCas({ ...v0, reason: 'stale', count: 3, last_ms: Date.now(), age_ms: 300000 }, /not sent.*over two minutes, much longer than expected.*Last written: \d\d:\d\d:\d\d \(5 min ago\).*1005 or 1006.*restart the Station/, 'anglais : plus écrite, âge dit');
          await enCas({ sent: true, reason: null, type: 1005, count: 3, last_ms: Date.now(), age_ms: 30000 }, /Base position: sent.*last written \d\d:\d\d:\d\d \(30 s ago\)/, 'anglais : envoyée, âge dit');
          if (!(await enL.locator('[data-act=fr]').first().isVisible())) await enL.locator('[data-act=menu]').first().click();
          await enL.locator('[data-act=fr]').first().click();
          if (await frL.locator('[data-act=fr]').first().isVisible()) await frL.locator('[data-act=menu]').first().click();
          await frL.locator('main h1').waitFor();
        }
        await pf.goto(base + '/vigie/accueil.html');
        await racine.locator('h1').waitFor();
        eq(await racine.getByRole('link', { name: /Messages RTCM.*ESSAI3 · R1/ }).getAttribute('href'), 'reglages.html#messages-2', 'accueil : messages en un clic');
        etat = { known: false, outputs: [] };
        await pf.goto(base + '/vigie/etat-liaisons.html');
        await racine.locator('h1').waitFor();
        ok((await racine.innerText()).includes('Suivi RTCM indisponible'), 'aucune déduction si le suivi est indisponible');
        await pf.close();
      }
      // Destination trop lente (correctif du retard, propre au C) : /api/status porte `freshness` sur la
      // sortie (seul /api/status de cette page est complété, sur le modèle de ce que rend la Station
      // quand une destination prend du retard) ; la ligne dit « En retard » et non « Diffuse », le détail
      // donne l'âge des données en attente, les trames écartées et les coupures ; en anglais « Late ».
      {
        const pl = await ctx.newPage();
        await require("./vigie-ouvrir.cjs")(pl);
        pl.on('pageerror', (e) => fautes.push('liaisons (retard) : erreur de script : ' + e.message));
        const fresh = { late: true, pending_age_ms: 7400, max_age_ms: 10000, stale_frames: 3, late_cuts: 1 };
        const marquer = async (r) => {
          const v = await (await fetch(base + '/api/status')).json();
          const o = v.pipelines[0].outputs.find((x) => x.kind === 'ntrip_caster');
          o.freshness = fresh;
          r.fulfill({ contentType: 'application/json', body: JSON.stringify(v) });
        };
        // L'entrée continue de recevoir pendant le blocage de la sortie.
        // La durée de la file (7,4 s) reste indépendante du dernier envoi.
        let ageEcrit = null;
        const etat = await (await fetch(base + '/api/status')).json();
        const chaine = etat.pipelines[0];
        const rang = chaine.outputs.findIndex(x => x.kind === 'ntrip_caster');
        await pl.route('**/api/vigie/rtcm', r => r.fulfill({ json: { known: true, outputs: [],
          corrections: [{chain: chaine.id, index: rang, correction_age_ms: ageEcrit, rtcm_age_ms: ageEcrit}] } }));
        await pl.route('**/api/status', marquer);
        await pl.goto(base + '/vigie/etat-liaisons.html');
        const lf = pl.locator('[data-lang="fr"]');
        await lf.locator('main h1').waitFor();
        await pl.waitForFunction(() => /En retard/.test(document.querySelector('[data-lang="fr"] main section.p.c7').innerText), null, { timeout: 20000 });
        const ligne = (await lf.locator('main section.p.c7 tbody tr').allInnerTexts()).find((t) => t.includes('En retard')) || '';
        const chemin = (bloc) => bloc.locator('main section').filter({ has: pl.locator('.chemin-liaisons') }).innerText();
        ok((await chemin(lf)).includes('En retard') && (await chemin(lf)).includes('à vérifier'), 'le résumé signale la sortie en retard');
        ok(ligne.includes('7,4 s') && !ligne.includes('Diffuse'), 'liaisons (retard) : « En retard », âge des données en attente (' + ligne.replace(/\s+/g, ' ') + ')');
        const tout = await lf.locator('main').innerText();
        ok(tout.includes('Données en attente depuis 7,4 s (au plus 10 s)') && tout.includes('trames écartées car trop vieilles : 3') &&
          tout.includes('coupures pour retard : 1'), 'liaisons (retard) : détail de la sortie');
        const ageLigne = () => pl.locator('[data-lang="fr"] main section.p.c7 tbody tr')
          .filter({ hasText: 'En retard' }).first().locator('td').nth(3).innerText();
        ok((await ageLigne()).includes('Jamais écrit'), 'aucune correction écrite malgré l’entrée active');
        for (const ms of [3200, 11500]) {
          ageEcrit = ms;
          await pl.reload();
          const age = await ageLigne();
          ok(age.includes(ms === 3200 ? '3,2 s' : '11,5 s'), 'sortie bloquée, le temps depuis la dernière écriture augmente');
        }
        // Sans retard, le caster local reste en écoute.
        fresh.late = false;
        await pl.reload();
        await lf.locator('main h1').waitFor();
        const reprise = lf.locator('main section.p.c7 tbody tr').nth(rang);
        await reprise.getByText('En écoute', { exact: true }).waitFor({ timeout: 20000 });
        ok((await reprise.innerText()).includes(m[2]), 'reprise sur le point de montage testé');
        ok(!(await chemin(lf)).includes('En retard'), 'le résumé suit la reprise');
        ok(!(await lf.locator('main section.p.c7').innerText()).includes('En retard'), 'liaisons (retard) : plus en retard, plus dit');
        // Anglais (choix gardé par le navigateur : remis en français ensuite, comme anglaisTelephone).
        fresh.late = true;
        await pl.reload();
        await lf.locator('main h1').waitFor();
        await lf.locator('[data-act=menu]').first().click();
        await lf.locator('[data-act=en]').first().click();
        const le = pl.locator('[data-lang="en"]');
        await pl.waitForFunction(() => /\bLate\b/.test((document.querySelector('[data-lang="en"] main section.p.c7') || {}).innerText || ''), null, { timeout: 20000 });
        ok((await chemin(le)).includes('Late') && (await chemin(le)).includes('to check'), 'summary flags the late output');
        ok((await le.locator('main section.p.c7').innerText()).includes('11.5 s'), 'last local write, blocked output');
        ok((await le.locator('main').innerText()).includes('Data waiting for 7.4 s (at most 10 s)'), 'liaisons (retard) : anglais, « Late » et détail');
        if (!(await le.locator('[data-act=fr]').first().isVisible())) await le.locator('[data-act=menu]').first().click();
        await le.locator('[data-act=fr]').first().click();
        if (await lf.locator('[data-act=fr]').first().isVisible()) await lf.locator('[data-act=menu]').first().click();
        await lf.locator('main h1').waitFor();
        await pl.close();
      }
      await anglaisTelephone(pr, 'liaisons', 'Links');
      await pr.close();
      so.destroy();
      so = null;
    }

    // ---- Journal
    {
      const j = await lire('/api/journal/etats');
      const pr = await ouvrir('etat-journal.html');
      const fr = pr.locator('[data-lang="fr"]');
      eq((await lire('/api/vigie/releves')).length, 0, 'journal : aucune chaîne configurée avec secours');
      ok(!(await fr.locator('main').innerText()).includes('Relèves des récepteurs'), 'journal : aucun panneau de relèves vide');
      for (const id of ['f-niveau', 'f-rx', 'f-periode']) ok(await fr.locator('main #' + id).count() === 1, 'journal : filtre ' + id);
      eq(await fr.locator('main #f-rx option').count(), chs.length + 1, 'journal : « Tous » et un choix par récepteur');
      if (!j.entries.length) ok((await fr.locator('main').innerText()).includes('Rien encore enregistré'), 'journal : vide, dit');
      await fr.locator('main #f-periode').selectOption('30');
      await pr.waitForTimeout(200);
      eq(await fr.locator('main #f-periode').inputValue(), '30', 'journal : période changée');
      const [dl] = await Promise.all([pr.waitForEvent('download'), fr.locator('main [data-telecharger]').click()]);
      ok(/journal-station/.test(dl.suggestedFilename()), 'journal : téléchargement (' + dl.suggestedFilename() + ')');
      await anglaisTelephone(pr, 'journal', 'Log');
      await pr.close();
    }
    if (chs.length > 1) {
      // L'entrée 1 est réservée aux éphémérides. Le premier récepteur est donc en entrée 2.
      // Le retour a lieu après le recul de l'horloge, et deux événements ont le même âge.
      const toit = chs[0].id, mat = chs[1].id, now = Date.now();
      const silence = { chain: toit, sequence: 3, at_ms: now + 3600000, age_ms: 8000, duration_ms: 7000,
        current: false, from: 1, to: 2, available: 1, reason: 'silence',
        inputs: [{ index: 1, age_ms: 5000, available: false }, { index: 2, source: 'voisine', age_ms: 0, available: true }],
        outputs: [{ index: 0, gap: false, writes: 7, max_gap_ms: 1000 }] };
      const retour = { ...silence, sequence: 4, at_ms: now - 1000, age_ms: 1000, duration_ms: 0,
        from: 2, to: 2, available: 2, reason: 'restored', inputs: [{ index: 1, age_ms: 0, available: true }, silence.inputs[1]],
        outputs: [{ index: 0, gap: false, writes: 0, max_gap_ms: 0 }] };
      const huitJours = 8 * 86400000;
      const exemples = [silence, retour, { ...retour, sequence: 5, to: 1, reason: 'priority', current: true, duration_ms: 1000 },
        { ...silence, chain: mat, at_ms: now - huitJours, current: true, age_ms: huitJours, duration_ms: huitJours,
          outputs: [{ index: 0, gap: true, writes: 1, max_gap_ms: huitJours }] }];
      await ctx.route('**/api/vigie/releves', (r) => r.fulfill({ json: exemples }));
      const pr = await ouvrir('etat-journal.html');
      const fr = pr.locator('[data-lang="fr"] main');
      const lignes = fr.locator('[data-releve]');
      eq(await lignes.count(), 4, 'journal : deux chaînes dont une période en cours depuis plus de sept jours');
      ok((await fr.innerText()).includes('Interruption constatée'), 'journal : interruption sur la seconde chaîne');
      await fr.locator('#f-rx').selectOption(toit);
      eq(await lignes.evaluateAll((els) => els.map((e) => e.dataset.sequence).join(',')), '5,4,3',
        'journal : ordre monotone et départage par séquence après filtrage');
      const texte = await lignes.last().innerText();
      ok(texte.includes('Principal (Entrée 2) → Secours 1 (Entrée 3 · Chaîne voisine)') && texte.includes('5 s'),
        'journal : entrées et dernière observation identifiées');
      ok(texte.includes('Sans secours') && texte.includes('pendant 7 s') && texte.includes('Observations écrites') &&
        !(await fr.innerText()).includes('Interruption constatée'), 'journal : perte de secours sans arrêt des corrections');
      const [dl] = await Promise.all([pr.waitForEvent('download'), fr.locator('[data-telecharger]').click()]);
      const fichier = await require('node:fs/promises').readFile(await dl.path(), 'utf8');
      ok(fichier.includes('Chaîne ' + toit) && !fichier.includes('Chaîne ' + mat) &&
        fichier.indexOf('\t5\t') < fichier.indexOf('\t3\t') && fichier.includes('pendant 7 s'), 'journal : export ordonné et filtré');
      await fr.locator('#f-niveau').selectOption('alertes');
      eq(await lignes.count(), 1, 'journal : perte de secours classée en alerte');
      await anglaisTelephone(pr, 'journal des relèves', 'Log', 'No backup');
      await pr.close();
      await ctx.unroute('**/api/vigie/releves');
    }

    // ---- États vides
    {
      const pr = await ouvrir('etat-etats-vides.html');
      const fr = pr.locator('[data-lang="fr"]');
      eq(await fr.locator('main .cath').count(), 11, 'états vides : 11 blocs');
      eq(await fr.locator('main .cat > *').count(), 33, 'états vides : vide, désactivé, inconnu pour chacun');
      await anglaisTelephone(pr, 'états vides', 'Status: no-data states');
      await pr.close();
    }

    eq(fautes.length, 0, 'aucune erreur de script ni violation de la politique de sécurité' + (fautes.length ? ' : ' + fautes.join(' | ') : ''));
    console.log(`${n} vérifications : tout est bon`);
  } finally {
    if (so) so.destroy();
    await navig.close();
  }
})().catch((e) => { console.error('ÉCHEC ' + e.message); process.exit(1); });

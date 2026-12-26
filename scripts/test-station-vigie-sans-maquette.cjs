// SPDX-License-Identifier: AGPL-3.0-or-later
// Pages SANS MAQUETTE de l'interface Vigie de la Station C, dans Chromium, contre la vraie Station C
// lancée par c_port/station-reseau/tools/essai_vigie_sans_maquette.py sur 127.0.0.1 (récepteurs
// SIMULÉS LOCAUX seulement ; toute autre adresse est refusée). Politique de sécurité en mode bloquant
// (en-têtes de la Station) : aucune violation ni erreur de script permise.
//   --page mise-en-route : l'assistant (mode assistant de la Station), chaque étape et chaque fonction,
//     jusqu'au fichier station.toml écrit ;
//   --page connexion : la fenêtre du mot de passe (première visite, connexion, oubli, lien du courriel,
//     déconnexion, retour à la page demandée, limite d'essais de la Station) ;
//   --page mots-de-passe : Station encore au mot de passe d'origine (« admin ») : rappel de l'Accueil et de
//     Système › Machine, rien de bloqué, changement depuis la carte « Mots de passe », rappel parti ;
//   --page systeme-entretien : entretien et micrologiciel des récepteurs (maintenance, écoute,
//     configuration, micrologiciel sur la doublure Septentrio, mesure et enregistrement de la position).
// À chaque état : contrôle de style (chaque classe existe dans les feuilles de style de Vigie ; chaque attribut style est
// recopié tel quel d'une maquette, catalogue station-reseau/tests/styles-maquettes-vigie.json ; couleurs
// en var(--…), currentColor, transparent ou none seulement) et contrôle d'accessibilité (étiquettes,
// noms des boutons, identifiants uniques, fenêtres nommées, contraste du texte, foyer visible au
// clavier). Avec --captures DOSSIER : captures bureau (1440 px) et téléphone (360 px), français et
// anglais, thèmes sombre, clair et daltonien.
'use strict';
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const assert = require('assert');
const fs = require('fs');
const path = require('path');

const RACINE = path.resolve(__dirname, '..');
const SR = path.join(RACINE, 'c_port', 'station-reseau');
const CLASSES = [...new Set([...['vigie.css', 'presentation.css']
  .map(f => fs.readFileSync(path.join(SR, 'vigie', f), 'utf8')).join('\n').replace(/\/\*[\s\S]*?\*\//g, '')
  .matchAll(/\.(-?[A-Za-z_][\w-]*)/g)].map((m) => m[1]))];
const STYLES = JSON.parse(fs.readFileSync(path.join(SR, 'tests', 'styles-maquettes-vigie.json'), 'utf8')).styles;

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  const pages = ['mise-en-route', 'connexion', 'mots-de-passe', 'systeme-entretien'];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1' || !pages.includes(a.page)) {
    console.error('usage : node scripts/test-station-vigie-sans-maquette.cjs --page ' + pages.join('|') + ' --station http://127.0.0.1:PORT …');
    process.exit(2);
  }
  return a;
}
let n = 0;
const diagnostics = [];
function ok(cond, quoi) { n++; assert(cond, quoi); console.log('ok    ' + quoi); }
function eq(obtenu, attendu, quoi) { n++; assert.deepStrictEqual(obtenu, attendu, quoi + ' : « ' + JSON.stringify(obtenu) + ' »'); console.log('ok    ' + quoi); }
const dormir = (ms) => new Promise((r) => setTimeout(r, ms));
async function attendre(f, quoi, delai = 60000) {
  const fin = Date.now() + delai;
  for (;;) {
    const v = await f();
    if (v) return v;
    if (Date.now() > fin) throw new Error('délai dépassé : ' + quoi);
    await dormir(250);
  }
}

// ---- Contrôles dans la page (contenu de la page et fenêtres ; l'en-tête et le menu viennent des
// gabarits des maquettes, contrôlés par les autres essais).
function controleDansPage({ classes, styles }) {
  const C = new Set(classes), S = new Set(styles), fautes = [];
  // Même déclaration réécrite par le navigateur (il resérialise l'attribut quand il touche au style
  // d'un champ) : comparée sous la forme normalisée du navigateur.
  const tmp = document.createElement('div');
  const norme = (x) => { tmp.setAttribute('style', x); return tmp.style.cssText; };
  const SN = new Set(styles.map(norme));
  const vis = document.querySelector('[data-lang]:not([hidden])');
  if (!vis) return ['aucun bloc de langue visible'];
  const zones = [...vis.querySelectorAll('main, .voile')];
  const els = zones.flatMap((z) => [z, ...z.querySelectorAll('*')]);
  const nom = (e) => '<' + e.tagName.toLowerCase() + (e.id ? '#' + e.id : '') + '>';
  for (const e of els) {
    for (const c of e.classList) if (!C.has(c)) fautes.push('style : classe absente des feuilles de Vigie « ' + c + ' » ' + nom(e));
    const st = e.getAttribute('style');
    // (un attribut vide, posé par le navigateur lors des captures, n'applique rien)
    if (st !== null && st.trim() !== '' && !S.has(st) && !SN.has(norme(st))) fautes.push('style : attribut style absent des maquettes « ' + st + ' » ' + nom(e));
    for (const at of ['fill', 'stroke', 'color', 'stop-color', 'bgcolor']) {
      const v = e.getAttribute(at);
      if (v !== null && !/^(none|currentColor|transparent|var\(--[\w-]+\))$/.test(v)) fautes.push('style : couleur en dur ' + at + '="' + v + '" ' + nom(e));
    }
    if (/^(script|style)$/i.test(e.tagName)) fautes.push('style : élément ' + e.tagName + ' dans la page');
  }
  // Accessibilité.
  const ids = new Map();
  for (const e of vis.querySelectorAll('[id]')) ids.set(e.id, (ids.get(e.id) || 0) + 1);
  for (const [i, k] of ids) if (k > 1) fautes.push('accessibilité : identifiant en double « ' + i + ' »');
  for (const e of els) {
    if (/^(input|select|textarea)$/i.test(e.tagName) && e.type !== 'hidden') {
      const lab = (e.labels && e.labels.length && [...e.labels].some((l) => l.textContent.trim())) || e.getAttribute('aria-label') || e.getAttribute('aria-labelledby');
      if (!lab) fautes.push('accessibilité : champ sans étiquette ' + nom(e));
    }
    if (e.tagName === 'BUTTON' || e.getAttribute('role') === 'button') {
      const t = (e.getAttribute('aria-label') || e.textContent || e.title || '').trim();
      if (!t) fautes.push('accessibilité : bouton sans nom ' + nom(e));
    }
    if (e.getAttribute('role') === 'dialog' || e.getAttribute('role') === 'alertdialog') {
      if (!e.getAttribute('aria-labelledby') && !e.getAttribute('aria-label')) fautes.push('accessibilité : fenêtre sans nom ' + nom(e));
      if (e.getAttribute('aria-modal') !== 'true') fautes.push('accessibilité : fenêtre sans aria-modal ' + nom(e));
    }
    if (e.getAttribute('role') === 'radio' && !e.closest('[role=radiogroup]')) fautes.push('accessibilité : choix hors groupe ' + nom(e));
  }
  // Contraste du texte (WCAG 2.1 AA : 4,5:1 ; 3:1 pour le grand texte ; composants inactifs exclus).
  const cv = document.createElement('canvas'); cv.width = cv.height = 1;
  const cx = cv.getContext('2d', { willReadFrequently: true });
  const rgba = (c) => { cx.clearRect(0, 0, 1, 1); cx.fillStyle = 'rgba(0,0,0,0)'; cx.fillStyle = c; cx.fillRect(0, 0, 1, 1); const d = cx.getImageData(0, 0, 1, 1).data; return [d[0], d[1], d[2], d[3] / 255]; };
  const sur = (h, b) => [0, 1, 2].map((i) => h[i] * h[3] + b[i] * (1 - h[3])).concat(1);
  const lum = (c) => { const f = (v) => { v /= 255; return v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4); }; return 0.2126 * f(c[0]) + 0.7152 * f(c[1]) + 0.0722 * f(c[2]); };
  for (const e of els) {
    if (![...e.childNodes].some((t) => t.nodeType === 3 && t.nodeValue.trim())) continue;
    if (!e.getClientRects().length || e.closest('[aria-hidden=true]') || e.closest('button:disabled,[disabled],select:disabled')) continue;
    const cs = getComputedStyle(e);
    if (cs.visibility === 'hidden') continue;
    let fond = null, couches = [], op = 1, x = e, image = false;
    for (; x && x.nodeType === 1; x = x.parentElement) {
      const s = getComputedStyle(x);
      op *= Number(s.opacity);
      if (s.backgroundImage && s.backgroundImage !== 'none') { image = true; break; }
      const b = rgba(s.backgroundColor);
      if (b[3] > 0) couches.push(b);
      if (b[3] >= 1) break;
    }
    if (image) continue;
    fond = [255, 255, 255, 1];
    for (const b of couches.reverse()) fond = sur(b, fond);
    const t = rgba(cs.color); t[3] *= op;
    const tc = sur(t, fond);
    const l1 = lum(tc), l2 = lum(fond), r = (Math.max(l1, l2) + 0.05) / (Math.min(l1, l2) + 0.05);
    const px = parseFloat(cs.fontSize), gras = Number(cs.fontWeight) >= 700;
    const seuil = px >= 24 || (px >= 18.66 && gras) ? 3 : 4.5;
    if (r < seuil) fautes.push('accessibilité : contraste ' + r.toFixed(2) + ':1 < ' + seuil + ' « ' + e.textContent.trim().slice(0, 40) + ' » ' + nom(e));
  }
  return fautes;
}

(async () => {
  const a = args();
  const base = a.station;
  const options = { };
  if (process.env.CSP_CHROME) options.executablePath = process.env.CSP_CHROME;
  const navig = await chromium.launch(options);
  const ctx = await navig.newContext({ viewport: { width: 1440, height: 900 }, locale: 'fr-FR', timezoneId: 'Europe/Paris' });
  await ctx.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
  const pr = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(pr);
  const fautes = [];
  let refus = 0, redemarrage = false, coupures = 0;
  pr.on('console', (m) => {
    // Refus attendus de la Station (mauvais code, mauvais mot de passe, connexion demandée…) : comptés.
    if (/^Failed to load resource: the server responded with a status of 4\d\d/.test(m.text())) { refus++; return; }
    // Station qui redémarre après « Enregistrer la position » : connexions refusées le temps du redémarrage.
    if (redemarrage && /^Failed to load resource: net::ERR_(CONNECTION_REFUSED|EMPTY_RESPONSE|CONNECTION_RESET)$/.test(m.text())) { coupures++; return; }
    if (m.type() === 'error' || /Content Security Policy/i.test(m.text())) fautes.push(m.text());
  });
  pr.on('pageerror', (e) => fautes.push('erreur de script : ' + e.message));
  const vis = () => pr.locator('[data-lang]:not([hidden])');
  const $ = (sel) => vis().locator(sel);
  const texte = async (sel) => ((await $(sel).count()) ? (await $(sel).first().innerText()).trim() : '');
  const actif = async (sel) => (await $(sel).count()) > 0 && (await $(sel).first().isEnabled());
  async function controle(quoi) {
    // Fin des animations d'apparition (« rise » des panneaux, 0,5 s) avant de mesurer le contraste.
    // La page peut se redessiner juste après (réponse de la Station
    // arrivée pendant la mesure, ex. « Prolonger ») et relancer ces animations : on attend qu'aucune ne
    // tourne pendant 400 ms de suite (au plus 10 s), sinon le contraste se mesurait à opacité 0.
    const enCours = () => pr.evaluate(() => {
      const a = document.getAnimations().filter((x) => x.playState !== 'finished' && x.playState !== 'idle' &&
        x.effect && x.effect.getComputedTiming().endTime !== Infinity);
      return Promise.all(a.map((x) => x.finished.catch(() => null))).then(() => a.length);
    });
    for (let i = 0; i < 25; i++) {
      if (await enCours()) continue;
      await dormir(400);
      if (!(await enCours())) break;
    }
    const f = await pr.evaluate(controleDansPage, { classes: CLASSES, styles: STYLES });
    for (const x of f) diagnostics.push(quoi + ' : ' + x);
    ok(!f.length, 'style et accessibilité : ' + quoi + (f.length ? ' — ' + f.join(' | ') : ''));
  }
  async function foyerVisible(quoi, max = 40) {
    // Au clavier, chaque élément qui prend le foyer dans la page ou la fenêtre est marqué.
    await pr.evaluate(() => { if (document.activeElement) document.activeElement.blur(); });
    let vus = 0;
    const deja = new Set();
    for (let i = 0; i < max; i++) {
      await pr.keyboard.press('Tab');
      const r = await pr.evaluate(() => {
        const e = document.activeElement;
        if (!e || e === document.body) return null;
        const dans = !!e.closest('main, .voile');
        const s = getComputedStyle(e);
        const k = [...document.querySelectorAll('*')].indexOf(e);
        return { dans, marque: s.outlineStyle !== 'none' && parseFloat(s.outlineWidth) > 0 || s.boxShadow !== 'none', nom: e.tagName + '#' + (e.id || k) };
      });
      if (!r || !r.dans) continue;
      if (deja.has(r.nom)) break;
      deja.add(r.nom);
      vus++;
      if (!r.marque) diagnostics.push(quoi + ' : foyer invisible ' + r.nom);
      ok(r.marque, 'foyer visible au clavier (' + quoi + ') : ' + r.nom);
    }
    ok(vus > 0, 'clavier : la page prend le foyer (' + quoi + ')');
  }
  const affichage = (act) => pr.evaluate((x) => { const b = document.querySelector('[data-lang]:not([hidden]) [data-act=' + x + ']'); b.click(); }, act);
  async function theme(t) {
    const st = await pr.evaluate(() => { const e = document.querySelector('[data-lang]:not([hidden]) .app'); return { light: e.classList.contains('light'), cb: e.classList.contains('cb') }; });
    if (t === 'clair' && !st.light) await affichage('light');
    if (t !== 'clair' && st.light) await affichage('dark');
    if ((t === 'daltonien') !== st.cb) await affichage('cb');
    await dormir(400); // fin des transitions de couleur (0,15 s dans vigie.css)
  }
  async function langue(lg) {
    const en = await pr.evaluate(() => document.documentElement.lang === 'en');
    if ((lg === 'en') !== en) { await affichage(lg); await $('main h1').first().waitFor(); }
  }
  let ncap = 0;
  async function capturer(nom) {
    if (!a.captures) return;
    fs.mkdirSync(a.captures, { recursive: true });
    for (const [l, vp] of [['bureau', { width: 1440, height: 900 }], ['telephone', { width: 360, height: 780 }]]) {
      await pr.setViewportSize(vp);
      await dormir(150);
      await pr.screenshot({ path: path.join(a.captures, a.page + '-' + nom + '-' + l + '.png'), fullPage: true });
      ncap++;
    }
    await pr.setViewportSize({ width: 1440, height: 900 });
  }
  // Toutes les langues et tous les thèmes : contrôle à chaque fois, captures si demandé.
  async function matrice(nom) {
    for (const lg of ['fr', 'en']) {
      await langue(lg);
      for (const t of ['sombre', 'clair', 'daltonien']) {
        await theme(t);
        await controle(nom + ' (' + lg + ', ' + t + ')');
        await capturer(nom + '-' + lg + '-' + t);
      }
    }
    await theme('sombre');
    await langue('fr');
  }
  const api = async (chemin, o = {}) => {
    const r = await pr.request.fetch(base + chemin, { method: o.methode || 'GET', data: o.corps, headers: Object.assign({ origin: base }, o.entetes || {}) });
    let j = null;
    try { j = await r.json(); } catch { j = null; }
    return { statut: r.status(), corps: j };
  };

  try {
    if (a.page === 'mise-en-route') await miseEnRoute();
    else if (a.page === 'connexion') await connexion();
    else if (a.page === 'mots-de-passe') await motsDePasse();
    else await entretien();
    eq(fautes, [], 'aucune violation de la politique de sécurité ni erreur de script');
  } catch (e) {
    console.error('ÉCHEC ' + (e && e.message ? e.message : e));
    if (fautes.length) console.error('console : ' + fautes.join(' | '));
    try { if (a.captures) await pr.screenshot({ path: path.join(a.captures, a.page + '-ECHEC.png'), fullPage: true }); } catch { /* rien */ }
    await navig.close();
    console.log('diagnostics : ' + diagnostics.length);
    process.exitCode = 1;
    return;
  }
  await navig.close();
  console.log(a.page + ' : ' + n + ' vérifications ; ' + refus + ' refus attendus de la Station ; ' + coupures + ' connexions refusées pendant le redémarrage ; ' + ncap + ' captures ; diagnostics : ' + diagnostics.length);
  process.exitCode = diagnostics.length ? 1 : 0;

  // ======================================================================== Assistant de mise en route
  async function miseEnRoute() {
    // La racine ne sert plus l'ancienne page de l'assistant : elle mène à l'assistant Vigie.
    const rr = await pr.goto(base + '/');
    ok(new URL(pr.url()).pathname === '/vigie/mise-en-route.html' && rr.status() === 200 && (await pr.title()).startsWith('RTKC Station'),
      '/ mène à l\'assistant Vigie (plus l\'ancienne page)');
    const r0 = await pr.goto(base + '/vigie/');
    ok(new URL(pr.url()).pathname === '/vigie/mise-en-route.html' && r0.status() === 200, '/vigie/ mène à l\'assistant Vigie');
    await $('#sm-dlg').waitFor();
    eq(await pr.title(), 'RTKC Station — Mise en route', 'titre de la page');
    ok(/Station neuve.*admin/.test(await texte('#sm-dlg')), 'Station neuve : la fenêtre dit le mot de passe d\'origine');
    eq(await $('#sm-plus-tard').count() + await $('#sm-oubli').count() + await $('#pe').count(), 0, 'rien d\'autre avant la connexion');
    await controle('connexion');
    await matrice('connexion');
    await foyerVisible('connexion');
    await pr.keyboard.press('Escape');
    eq(await $('#sm-dlg').count(), 1, 'Échap ne ferme pas la connexion');
    // Mauvais mot de passe : refusé par la Station.
    await $('#sm-mdp1').fill('pas-le-bon');
    await $('#sm-go').click();
    await attendre(async () => (await texte('#sm-msg')).length > 0, 'refus du mot de passe');
    ok(/refus/i.test(await texte('#sm-msg')), 'mauvais mot de passe : refus affiché (« ' + (await texte('#sm-msg')).replace(/\s+/g, ' ') + ' »)');
    await $('#sm-mdp1').fill('admin');
    await $('#sm-go').click();
    await $('#neuf').waitFor({ timeout: 30000 });
    eq(await $('.voile').count(), 0, 'connecté : fenêtre fermée');
    await controle('départ');
    await matrice('depart');
    await foyerVisible('départ');
    await $('#neuf').click();
    await $('#p1').waitFor({ timeout: 30000 });
    ok(true, '« Commencer à neuf » : étape 1 (récepteur)');
    const ports = (await api('/api/setup/ports')).corps;
    eq(await $('[data-port]').count(), (ports.ports || []).length, 'ports série listés : ceux de la Station (/api/setup/ports)');
    if (!(ports.ports || []).length) ok((await texte('#p1')).includes('Aucun port série'), 'aucun port série : la page le dit');
    await $('#rescan').click();
    await dormir(500);
    eq(await $('[data-port]').count(), (ports.ports || []).length, '« Actualiser la liste »');
    ok(!(await actif('#next1')), '« Suivant » inactif tant que rien n\'est reconnu');
    // Écoute d'un récepteur muet (doublure u-blox pas encore configurée) : configuration proposée.
    await $('#src-tcp').click();
    eq(await $('#src-tcp').getAttribute('aria-checked'), 'true', 'choix « Récepteur en réseau (TCP) »');
    await $('#tcpaddr').fill('127.0.0.1:' + a.ubx);
    await $('#detect').click();
    await attendre(async () => (await actif('#detect')) && /Aucun flux reconnu/.test(await texte('#m1')), 'écoute du récepteur muet', 90000);
    ok(true, 'récepteur muet : « ' + (await texte('#m1')).replace(/\s+/g, ' ').slice(0, 80) + ' »');
    ok(await $('#p1c').count() === 1 && (await $('#cfg-ouvrir').getAttribute('aria-expanded')) === 'true', 'récepteur muet : « Configurer mon récepteur » ouvert');
    await configRx('assistant', true);
    await $('#cfg-ouvrir').click();
    eq(await $('#p1c').count(), 0, '« Configurer mon récepteur » se referme');
    // Écoute du faux récepteur RTCM : reconnu.
    await $('#tcpaddr').fill('127.0.0.1:' + a.rtcm);
    await $('#detect').click();
    await attendre(async () => (await actif('#detect')) && /Récepteur reconnu/.test(await texte('#m1')), 'écoute RTCM', 90000);
    ok((await texte('#m1')).includes('RTCM 3'), 'faux récepteur RTCM reconnu (« ' + (await texte('#m1')).replace(/\s+/g, ' ').slice(0, 90) + ' »)');
    ok(await actif('#next1'), '« Suivant » actif');
    await controle('étape 1 (récepteur reconnu)');
    await matrice('recepteur');
    // Récepteur qui donne sa position (faux GGA) : la mesure est possible.
    await $('#tcpaddr').fill('127.0.0.1:' + a.gga);
    await $('#detect').click();
    await attendre(async () => (await actif('#detect')) && (await actif('#next1')), 'écoute GGA', 90000);
    await $('#next1').click();
    await $('#p2').waitFor();
    eq(await $('#pos-survey').getAttribute('aria-checked'), 'true', 'étape 2 : position mesurée par le récepteur proposée (il donne sa position)');
    // Mesure.
    await $('#dur').selectOption({ index: 0 });
    await $('#survey').click();
    await attendre(async () => /Échantillons/.test(await texte('#sres')), 'premiers échantillons', 60000);
    ok(true, 'mesure en cours : « ' + (await texte('#sres')).replace(/\s+/g, ' ').slice(0, 80) + ' »');
    const sv = (await api('/api/setup/survey')).corps;
    ok(sv.running && sv.from === 'gga' && Math.abs(sv.mean.lat - 46.5) < 1e-6, 'mesure : celle de la Station (/api/setup/survey)');
    await controle('étape 2 (mesure)');
    // « Plus tard », puis position connue : rapport collé, saisie à la main.
    await $('#pos-later').click();
    ok(/plus tard|later/i.test(await texte('#m2')) || (await texte('#m2')).length > 0, '« Plus tard » : la note s\'affiche');
    await $('#pos-manual').click();
    await $('#p2r').waitFor();
    await $('#next2').click();
    ok((await texte('#m2')).length > 0, 'position à la main vide : demande des trois nombres');
    await $('#pf-text').fill('rien d\'utile ici');
    await $('#pf-read').click();
    await attendre(async () => (await texte('#m5')).length > 0, 'rapport illisible');
    ok(true, 'rapport illisible : « ' + (await texte('#m5')).replace(/\s+/g, ' ').slice(0, 80) + ' »');
    await $('#pf-text').fill('Coordonnées ITRF2020\nX: 4201000.512 m\nY: 177000.204 m\nZ: 4779000.733 m\n');
    await $('#pf-read').click();
    await $('#pf-use').waitFor();
    eq(await $('#pf-frame').inputValue(), 'ITRF2020', 'rapport compris : repère lu par la Station');
    ok((await texte('#p2r')).includes('4201000.5120'), 'rapport compris : ECEF affichées');
    await controle('étape 2 (rapport compris)');
    await matrice('position');
    await $('#pf-cancel').click();
    eq(await $('#pf-use').count(), 0, 'rapport : « Annuler »');
    await $('#pf-read').click();
    await $('#pf-use').waitFor();
    await $('#pf-origin').fill('rapport d\'essai');
    await $('#pf-use').click();
    ok((await $('#lat').inputValue()).startsWith('48.848375'), 'rapport repris : latitude remplie');
    ok((await $('#lon').inputValue()).startsWith('2.412608'), 'rapport repris : longitude remplie');
    eq(await $('#repere').inputValue(), 'ITRF2020', 'rapport repris : repère');
    eq(await $('#origine').inputValue(), 'rapport d\'essai', 'rapport repris : origine');
    await $('#h').fill('150.25');
    // Quitter l'étape pendant la mesure demande confirmation.
    await $('#pos-survey').click();
    await $('#next2').click();
    await $('.voile .dlg').waitFor();
    await controle('étape 2 (confirmation, mesure pas finie)');
    await $('.voile .pied button').first().click();
    eq(await $('.voile').count(), 0, 'confirmation : « Continuer la mesure » ferme la fenêtre');
    eq((await api('/api/setup/survey')).corps.running, true, 'la mesure continue');
    await $('#pos-manual').click();
    eq(await $('#lat').inputValue() !== '', true, 'les valeurs à la main sont gardées');
    await $('#next2').click();
    await $('#p3').waitFor();
    await attendre(async () => (await api('/api/setup/survey')).corps.running === false, 'mesure arrêtée en quittant l\'étape', 15000);
    ok(true, 'en quittant l\'étape, la mesure est arrêtée (/api/setup/survey)');
    // Caster.
    await $('#next3').click();
    ok((await texte('#m3')).length > 0, 'caster vide : champs nécessaires demandés');
    await $('#host').fill('127.0.0.1');
    await $('#port').fill(String(a.caster));
    await $('#mount').fill('ESSAI');
    await $('#user').fill('essai');
    await $('#pw').fill('faux-essai');
    await $('#test').click();
    await attendre(async () => (await actif('#test')) && /Connexion refusée/.test(await texte('#m3')), 'caster refusé', 60000);
    ok(true, 'mauvais mot de passe : « ' + (await texte('#m3')).replace(/\s+/g, ' ').slice(0, 90) + ' »');
    await $('#pw').fill(a['mdp-source']);
    await $('#test').click();
    await attendre(async () => (await actif('#test')) && /Connexion réussie/.test(await texte('#m3')), 'caster accepté', 60000);
    ok(true, 'bon mot de passe : « ' + (await texte('#m3')).replace(/\s+/g, ' ').slice(0, 90) + ' »');
    for (const v of ['1', '2tls', '2']) await $('#ver').selectOption(v);
    await $('#name').fill('Base essai');
    await $('#sid').fill('5000');
    await $('#next3').click();
    ok((await texte('#m3')).length > 0, 'identifiant RTCM hors bornes refusé');
    await $('#sid').fill('12');
    await langue('en');
    eq(await $('#host').inputValue(), '127.0.0.1', 'anglais : les champs sont gardés');
    await controle('étape 3 (caster, anglais)');
    await langue('fr');
    await matrice('caster');
    await $('#next3').click();
    await $('#p4').waitFor();
    const recap = await texte('#p4');
    ok(recap.includes('127.0.0.1:' + a.caster + ' / ESSAI (NTRIP 2)') && recap.includes('Base essai') && recap.includes('48.8483759'), 'récapitulatif');
    await $('#back4').click();
    eq(await $('#mount').inputValue(), 'ESSAI', '« Retour » garde le caster');
    await $('#next3').click();
    await controle('étape 4 (récapitulatif)');
    await matrice('fin');
    await $('#save').click();
    await attendre(async () => /Enregistr|Saved/.test(await texte('#m4')), 'enregistrement', 60000);
    ok(!(await actif('#save')), '« Enregistrer et démarrer » fait, bouton inactif');
    const toml = await attendre(() => (fs.existsSync(a.config) ? fs.readFileSync(a.config, 'utf8') : ''), 'station.toml écrit', 30000);
    ok(/mountpoint\s*=\s*"ESSAI"/.test(toml) && toml.includes('"127.0.0.1"') && toml.includes(String(a.caster)), 'station.toml : caster');
    ok(!toml.includes(a['mdp-source']), 'station.toml : le mot de passe du caster n\'y est pas (fichier secrets/caster à part)');
    const sec = path.join(path.dirname(a.config), 'secrets', 'caster');
    ok(fs.existsSync(sec) && fs.readFileSync(sec, 'utf8').trim() === a['mdp-source'], 'secrets/caster : mot de passe de la source');
    ok(toml.includes('Base essai'), 'station.toml : nom de la base');
    ok(toml.includes('48.848375949') && toml.includes('2.412608641') && toml.includes('150.25'), 'station.toml : position reprise du rapport');
    ok(toml.includes('ITRF2020') && toml.includes('rapport d\'essai'), 'station.toml : repère et origine');
    ok(toml.includes('127.0.0.1:' + a.gga), 'station.toml : récepteur choisi');
    ok(/station_id\s*=\s*12/.test(toml), 'station.toml : identifiant RTCM');
  }

  // « Configurer mon récepteur » sur la doublure u-blox : aperçu, confirmation, envoi, retour arrière.
  async function configRx(quoi, assistant) {
    eq(await $('#rx-modele').inputValue(), 'ublox_brut', quoi + ' : modèle conseillé proposé');
    await $('#rx-grave').click();
    eq(await $('#rx-grave').getAttribute('aria-pressed'), 'true', quoi + ' : « Graver » se coche');
    await $('#rx-grave').click();
    await $('#rx-apercu').click();
    await attendre(async () => (await $('#rx-sortie').count()) > 0 || /rr|impossible/i.test(await texte('#rx-msg')), quoi + ' : aperçu', 60000);
    ok((await $('#rx-sortie').count()) === 1, quoi + ' : aperçu affiché (« ' + (await texte('#rx-sortie')).replace(/\s+/g, ' ').slice(0, 80) + ' »)');
    ok(/commande/.test(await texte('#rx-sortie')), quoi + ' : liste des commandes');
    await controle(quoi + ' : aperçu');
    if (!(await $('#rx-envoyer').count())) { ok(true, quoi + ' : rien à envoyer'); return; }
    ok(!(await actif('#rx-envoyer')), quoi + ' : « Envoyer » inactif sans la case');
    await $('#rx-ok').click();
    ok(await actif('#rx-envoyer'), quoi + ' : « Envoyer » actif après la case');
    await $('#rx-envoyer').click();
    await attendre(async () => (await actif('#rx-apercu')) && (await $('#rx-msg .pill, #rx-msg [role=status], #rx-msg *').count()) > 0 && !/Envoi au récepteur/.test(await texte('#rx-msg')), quoi + ' : envoi', 120000);
    ok(true, quoi + ' : envoi : « ' + (await texte('#rx-msg')).replace(/\s+/g, ' ').slice(0, 120) + ' »');
    await controle(quoi + ' : après envoi');
    if (assistant) ok((await $('#rx-reecouter').count()) === 1, quoi + ' : « Écouter de nouveau » proposé');
    if (await $('#rx-restaurer').count()) {
      await $('#rx-restaurer').click();
      await $('.voile .dlg').waitFor();
      await controle(quoi + ' : confirmation du retour arrière');
      await $('.voile .pied button').first().click();
      eq(await $('.voile').count(), 0, quoi + ' : « Annuler » ferme la confirmation');
      await $('#rx-restaurer').click();
      await $('.voile .pied button').last().click();
      await attendre(async () => (await actif('#rx-apercu')) && /avant|previous/i.test(await texte('#rx-msg')), quoi + ' : retour arrière', 120000);
      ok(true, quoi + ' : retour arrière : « ' + (await texte('#rx-msg')).replace(/\s+/g, ' ').slice(0, 100) + ' »');
    }
    if (assistant) {
      await $('#rx-reecouter').click();
      await attendre(async () => actif('#detect'), quoi + ' : nouvelle écoute', 90000);
      ok((await texte('#m1')).length > 0, quoi + ' : nouvelle écoute faite');
    }
  }

  // ======================================================================== Fenêtre du mot de passe
  async function connexion() {
    const mdp = a.mdp;
    await pr.goto(base + '/vigie/connexion.html');
    await $('#sm-dlg').waitFor();
    ok(/Choisir le mot de passe/.test(await texte('#sm-dlg')), 'première visite : la fenêtre propose de choisir le mot de passe');
    eq(await pr.evaluate(() => document.activeElement && document.activeElement.id), 'sm-mdp1', 'le foyer est dans le premier champ');
    await controle('première visite');
    await matrice('premiere-visite');
    await foyerVisible('fenêtre de première visite', 8);
    eq(await pr.evaluate(() => !!document.activeElement.closest('.voile')), true, 'le foyer reste dans la fenêtre (Tab)');
    await pr.keyboard.press('Escape');
    eq(await $('#sm-dlg').count(), 0, 'Échap : « Plus tard »');
    eq((await api('/api/login')).corps.configured, false, 'rien n\'est choisi');
    await controle('page, pas de mot de passe');
    await $('#cx-choisir').click();
    await $('#sm-mdp1').fill('abcdefgh');
    await $('#sm-mdp2').fill('abcdefgx');
    await $('#sm-go').click();
    ok(/diffèrent/.test(await texte('#sm-msg')), 'deux mots de passe différents : refusé par la page');
    await $('#sm-mdp1').fill('court');
    await $('#sm-mdp2').fill('court');
    await $('#sm-go').click();
    await attendre(async () => (await texte('#sm-msg')).length > 0 && (await actif('#sm-go')), 'mot de passe trop court');
    ok(true, 'trop court : refusé par la Station (« ' + (await texte('#sm-msg')).replace(/\s+/g, ' ') + ' »)');
    await controle('fenêtre, refus');
    await $('#sm-mdp1').fill(mdp);
    await $('#sm-mdp2').fill(mdp);
    await $('#sm-go').click();
    await attendre(async () => (await $('#sm-dlg').count()) === 0, 'création du mot de passe');
    let l = (await api('/api/login')).corps;
    ok(l.configured && l.logged_in, 'mot de passe choisi et connecté (/api/login)');
    await attendre(async () => (await $('#cx-sortir').count()) > 0, 'page connectée');
    ok((await texte('#cx-etat')).includes('connecté'), 'la page dit « connecté »');
    // Hachage de la Station : le mot de passe n'est écrit en clair nulle part.
    if (a.dossier) {
      const clair = [];
      const lire = (d) => { for (const f of fs.readdirSync(d, { withFileTypes: true })) { const p = path.join(d, f.name); if (f.isDirectory()) lire(p); else if (fs.statSync(p).size < 4e6 && fs.readFileSync(p).includes(mdp)) clair.push(p); } };
      lire(a.dossier);
      eq(clair, [], 'le mot de passe n\'est écrit en clair dans aucun fichier de la Station');
    }
    await controle('page connectée');
    await matrice('connecte');
    // Se déconnecter.
    await $('#cx-sortir').click();
    await attendre(async () => (await $('#cx-entrer').count()) > 0, 'déconnexion');
    eq((await api('/api/login')).corps.logged_in, false, 'déconnecté (/api/login)');
    eq(await pr.evaluate(() => document.activeElement && document.activeElement.id), 'cx-entrer', 'le foyer passe à « Se connecter »');
    // Se connecter : refus, oubli, connexion.
    await $('#cx-entrer').click();
    await $('#sm-dlg').waitFor();
    await $('#sm-mdp1').fill('pas-le-bon');
    await $('#sm-go').click();
    await attendre(async () => /refus/i.test(await texte('#sm-msg')), 'refus');
    ok(true, 'mauvais mot de passe : « ' + (await texte('#sm-msg')).replace(/\s+/g, ' ') + ' »');
    await $('#sm-oubli').click();
    eq(await $('#sm-oubli').getAttribute('aria-expanded'), 'true', '« Mot de passe oublié ? » s\'ouvre');
    ok((await texte('#sm-oubli-z')).includes('--reset-password'), 'oubli : la commande de la machine');
    ok((await texte('#sm-oubli-z')).includes('pas réglé'), 'oubli : sans courriel des alertes, la page le dit');
    await controle('fenêtre de connexion, oubli');
    await langue('en');
    ok(/Sign in to the station/.test(await texte('#sm-dlg')), 'anglais : la fenêtre se redessine en anglais');
    await controle('fenêtre de connexion (anglais)');
    await langue('fr');
    await $('#sm-mdp1').fill(mdp);
    await $('#sm-go').click();
    await attendre(async () => (await $('#sm-dlg').count()) === 0, 'connexion');
    eq((await api('/api/login')).corps.logged_in, true, 'connecté (/api/login)');
    // Courriel des alertes réglé (réponse de /api/login retouchée dans le navigateur) : le bouton
    // « Recevoir le lien par courriel » appelle la vraie route de la Station.
    await api('/api/logout', { methode: 'POST', corps: {} });
    await pr.route('**/api/login', async (r) => {
      if (r.request().method() !== 'GET') return r.continue();
      const rep = await r.fetch(); const j = await rep.json(); j.forgot_email = true;
      return r.fulfill({ response: rep, json: j });
    });
    await pr.goto(base + '/vigie/connexion.html');
    await $('#sm-dlg').waitFor();
    await $('#sm-oubli').click();
    await $('#sm-courriel').click();
    await attendre(async () => (await texte('#sm-msg')).length > 0, 'courriel');
    ok(true, 'courriel : réponse de la Station affichée (« ' + (await texte('#sm-msg')).replace(/\s+/g, ' ') + ' »)');
    await controle('fenêtre, courriel');
    await pr.unroute('**/api/login');
    // Première visite depuis un autre réseau (réponse retouchée) : la page explique.
    await pr.route('**/api/login', async (r) => {
      const rep = await r.fetch(); const j = await rep.json(); j.configured = false; j.setup_allowed = false; j.logged_in = false;
      return r.fulfill({ response: rep, json: j });
    });
    await pr.goto(base + '/vigie/connexion.html');
    await attendre(async () => (await texte('#cx-etat')).includes('Aucun mot de passe'), 'accès distant');
    eq(await $('#sm-dlg').count(), 0, 'accès distant sans mot de passe : aucune fenêtre, explication');
    await controle('accès distant sans mot de passe');
    await pr.unroute('**/api/login');
    // Lien du courriel : jeton faux refusé par la Station, la fenêtre ne se ferme pas à Échap.
    await pr.goto('about:blank');
    await pr.goto(base + '/vigie/connexion.html#reinitialiser=' + '0123456789abcdef'.repeat(4));
    await $('#sm-dlg').waitFor();
    ok(/Nouveau mot de passe/.test(await texte('#sm-dlg')), 'lien du courriel : fenêtre du nouveau mot de passe');
    await $('#sm-mdp1').fill(mdp + '-2');
    await $('#sm-mdp2').fill(mdp + '-2');
    await $('#sm-go').click();
    await attendre(async () => /Refusé/.test(await texte('#sm-msg')), 'jeton refusé');
    ok(true, 'jeton inconnu : refusé par la Station (« ' + (await texte('#sm-msg')).replace(/\s+/g, ' ') + ' »)');
    await pr.keyboard.press('Escape');
    eq(await $('#sm-dlg').count(), 1, 'lien du courriel : Échap ne ferme pas');
    await controle('lien du courriel, refus');
    await matrice('reinitialiser');
    const lr = await api('/api/login', { methode: 'POST', corps: { password: mdp } });
    eq(lr.statut, 200, 'l\'ancien mot de passe reste valable (jeton refusé)');
    await api('/api/logout', { methode: 'POST', corps: {} });
    // Retour à la page demandée.
    await pr.goto(base + '/vigie/connexion.html?retour=systeme-entretien.html');
    await $('#sm-dlg').waitFor();
    await $('#sm-mdp1').fill(mdp);
    await $('#sm-go').click();
    await pr.waitForURL('**/vigie/systeme-entretien.html');
    ok(true, '?retour= : retour à la page demandée une fois connecté');
    await pr.goto(base + '/vigie/connexion.html?retour=https://exemple.invalid/x.html');
    await $('#cx-retour').click();
    await pr.waitForURL('**/vigie/accueil.html');
    ok(true, '?retour= hors de /vigie/ ignoré (accueil)');
    // Limite d'essais de la Station.
    await api('/api/logout', { methode: 'POST', corps: {} });
    await pr.goto(base + '/vigie/connexion.html');
    await $('#sm-dlg').waitFor();
    let bloque = false;
    for (let i = 0; i < 12 && !bloque; i++) {
      await $('#sm-mdp1').fill('pas-le-bon-' + i);
      await $('#sm-go').click();
      await attendre(async () => (await actif('#sm-go')) && (await texte('#sm-msg')).length > 0, 'refus ' + i);
      bloque = /trop d'essais/i.test(await texte('#sm-msg'));
    }
    ok(bloque, 'limite d\'essais de la Station : la fenêtre dit « ' + (await texte('#sm-msg')).replace(/\s+/g, ' ') + ' »');
    eq((await api('/api/login', { methode: 'POST', corps: { password: 'encore-un-autre' } })).statut, 429, 'limite d\'essais : la Station refuse (429)');
    await controle('fenêtre, essais bloqués');
  }

  // ======================================================================== Mot de passe d'origine
  async function motsDePasse() {
    const mdp = a.mdp, RAPPEL = 'main [data-rappel-mdp]', CARTE = '#mots-de-passe';
    const ouvrir = async (p, sel) => { await pr.goto('about:blank'); await pr.goto(base + '/vigie/' + p); await $(sel).first().waitFor({ timeout: 30000 }); };
    const accueilPret = async () => { await ouvrir('accueil.html', 'main h1, main h2'); await pr.waitForLoadState('networkidle'); };
    // Visiteur sans session : ni rappel ni état (la Station ne le dit qu'à une personne connectée).
    await accueilPret();
    eq(await $(RAPPEL).count(), 0, 'sans session : aucun rappel à l\'accueil');
    eq((await api('/api/vigie/mots-de-passe')).statut, 401, 'sans session : la Station ne dit pas l\'état');
    await ouvrir('systeme.html', CARTE);
    eq(await $(CARTE + ' .chip, ' + CARTE + ' [data-rappel-mdp]').count(), 0, 'sans session : la carte ne dit pas l\'état');
    await $('#mdp-page').click();
    await $('#sm-dlg').waitFor();
    await attendre(async () => /Station neuve/.test(await texte('#sm-dlg')), 'phrase de la Station neuve', 10000);
    ok(/Station neuve.*admin/.test(await texte('#sm-dlg')), 'la connexion dit le mot de passe d\'origine');
    await $('#sm-mdp1').fill('admin');
    await $('#sm-go').click();
    await pr.waitForURL('**/vigie/systeme.html#mots-de-passe');
    await $(CARTE + ' [data-rappel-mdp]').waitFor();
    ok(true, 'connecté avec « admin » : retour à la carte « Mots de passe », rappel affiché');
    eq(await pr.evaluate(() => document.activeElement && document.activeElement.id), 'mdp-page', 'le foyer est sur « Changer »');
    ok((await texte(CARTE)).includes('Mot de passe d\'origine'), 'état de la page web : « Mot de passe d\'origine »');
    ok(!/ssh/i.test(await texte(CARTE)), 'aucune ligne SSH : cette Station ne le propose pas');
    eq(await $(CARTE + ' [data-rappel-mdp] a').count(), 0, 'Système : le rappel est sans lien (la carte est là)');
    await capturer('systeme-rappel');
    await langue('en');
    ok(/Original password still in use/.test(await texte(CARTE)), 'anglais : rappel traduit');
    await langue('fr');
    // Accueil : rappel avec son lien ; ni fenêtre ni blocage.
    await accueilPret();
    await $(RAPPEL).waitFor();
    eq(await $(RAPPEL).count(), 1, 'accueil : un rappel, un seul');
    ok(/la base fonctionne normalement/.test(await texte(RAPPEL)), 'accueil : le rappel le dit, la base fonctionne');
    eq(await $('.voile').count(), 0, 'accueil : aucune fenêtre ne force le changement');
    await capturer('accueil-rappel');
    await pr.setViewportSize({ width: 390, height: 844 });
    eq(await pr.evaluate(() => document.documentElement.scrollWidth <= innerWidth), true, 'accueil à 390 px : le rappel tient');
    ok((await $(RAPPEL + ' a').boundingBox()).height >= 44, 'accueil à 390 px : lien de 44 px');
    await pr.setViewportSize({ width: 1440, height: 900 });
    eq((await api('/api/vigie/settings', { methode: 'POST', corps: { commune: 'Saint-Essai' } })).statut, 200, 'rien de bloqué : un réglage s\'enregistre avec « admin »');
    eq((await api('/api/maintenance/open', { methode: 'POST', corps: { pipeline: 'ubx' } })).statut, 200, 'rien de bloqué : la maintenance s\'ouvre avec « admin »');
    await $(RAPPEL + ' a').click();
    await pr.waitForURL('**/vigie/systeme.html#mots-de-passe');
    await $('#mdp-page').waitFor();
    // Changement : refus de la page, refus de la Station, puis le bon.
    const essai = async (x, y, z) => {
      await $('#mdp-actuel').fill(x); await $('#mdp-nouveau').fill(y); await $('#mdp-encore').fill(z);
      await $('.voile [data-ok]').click();
    };
    await $('#mdp-page').click();
    await $('#mdp-actuel').waitFor();
    eq(await $('.voile input[type=password]').count(), 3, 'fenêtre : trois champs masqués');
    await capturer('changer');
    await essai('admin', 'court', 'court');
    ok(/8 caractères au moins/.test(await texte('#mdp-msg')), 'trop court : dit par la page');
    await essai('admin', mdp, mdp + 'x');
    ok(/ne sont pas les mêmes/.test(await texte('#mdp-msg')), 'différents : dit par la page');
    await essai('pas-le-bon', mdp, mdp);
    await attendre(async () => /page faux/.test(await texte('#mdp-msg')), 'mot de passe actuel faux');
    ok(true, 'mot de passe actuel faux : « ' + (await texte('#mdp-msg')) + ' »');
    ok((await $(CARTE + ' [data-rappel-mdp]').count()) === 1, 'refusé : le rappel reste');
    await essai('admin', mdp, mdp);
    await attendre(async () => (await $('.voile').count()) === 0, 'fenêtre fermée');
    await attendre(async () => (await $(RAPPEL).count()) === 0, 'rappel parti');
    ok(/Mot de passe de la page web changé/.test(await texte('#mdp-fait')), 'changé : la carte le dit');
    await attendre(async () => /Changé/.test(await texte(CARTE)), 'état « Changé »');
    ok(true, 'Système : rappel parti, état « Changé »');
    eq((await api('/api/login')).corps.logged_in, true, 'cet appareil reste connecté');
    await capturer('systeme-change');
    await accueilPret();
    await attendre(async () => (await pr.evaluate(() => document.querySelectorAll('[data-lang]:not([hidden]) main section').length)) > 0, 'accueil dessiné');
    eq(await $(RAPPEL).count(), 0, 'accueil : rappel parti');
    // Ancienne adresse de la carte.
    await pr.goto(base + '/vigie/reglages-station.html#mot-de-passe');
    await pr.waitForURL('**/vigie/systeme.html#mots-de-passe');
    ok(true, 'l\'ancien lien (Réglages › Station) mène à la carte');
    await api('/api/logout', { methode: 'POST', corps: {} });
    eq((await api('/api/login', { methode: 'POST', corps: { password: 'admin' } })).statut, 403, '« admin » n\'ouvre plus');
    eq((await api('/api/login', { methode: 'POST', corps: { password: mdp } })).statut, 200, 'le nouveau mot de passe ouvre');
  }

  // ======================================================================== Entretien et micrologiciel
  async function entretien() {
    const mdp = a.mdp;
    await pr.goto(base + '/vigie/systeme-entretien.html');
    await $('#sm-dlg').waitFor();
    ok(/Choisir le mot de passe/.test(await texte('#sm-dlg')), 'première visite : la fenêtre propose de choisir le mot de passe');
    await controle('première visite');
    await $('#sm-mdp1').fill(mdp);
    await $('#sm-mdp2').fill(mdp);
    await $('#sm-go').click();
    await attendre(async () => (await $('#sm-dlg').count()) === 0, 'mot de passe choisi');
    eq((await api('/api/login')).corps.logged_in, true, 'connecté');
    const reglages = (await api('/api/settings')).corps;
    const ids = reglages.pipelines.map((p) => p.id);
    eq(await $('#mpipe option').evaluateAll((o) => o.map((x) => x.value)), ids, 'récepteurs proposés : ceux de la Station');
    await controle('maintenance fermée');
    await matrice('fermee');
    await foyerVisible('maintenance fermée', 80);
    {
      // Sans session (déconnecté entre-temps) : la fenêtre de connexion vient, puis l'action reprend.
      await api('/api/logout', { methode: 'POST', corps: {} });
      await $('#mpipe').selectOption('ubx');
      await $('#mopen').click();
      ok((await texte('dialog[open]')).includes('ubx'), 'la confirmation précise le récepteur ubx');
      await $('dialog[open] [data-oui]').click();
      await $('#sm-dlg').waitFor();
      ok(/Se connecter/.test(await texte('#sm-dlg')), 'ouverture sans session : la fenêtre de connexion vient');
      await $('#sm-mdp1').fill(mdp);
      await $('#sm-go').click();
      await $('#mclose').waitFor({ timeout: 60000 });
      let m = (await api('/api/maintenance')).corps;
      ok(m.open && m.pipeline === 'ubx', 'maintenance ouverte sur « ubx » après connexion (/api/maintenance)');
      await attendre(async () => /\d+ min/.test(await texte('#mleft')), 'compte à rebours');
      ok(true, 'compte à rebours : « ' + (await texte('#mleft')) + ' »');
      const r0 = m.remaining_s;
      await dormir(2000);
      await $('#mext').click();
      await attendre(async () => (await api('/api/maintenance')).corps.remaining_s >= r0, 'prolongation');
      ok(true, '« Prolonger » : durée restante reprise par la Station');
      await controle('maintenance ouverte');
      await matrice('ouverte');
      await $('#mdetect').click();
      await attendre(async () => (await actif('#mdetect')) && (await texte('#ndet')).length > 0 && !/coute/.test(await texte('#ndet')), 'écoute', 90000);
      ok(true, 'écoute du récepteur en maintenance : « ' + (await texte('#ndet')).replace(/\s+/g, ' ').slice(0, 90) + ' »');
      await configRx('entretien', false);
      await $('#mclose').click();
      await $('#mopen').waitFor();
      eq((await api('/api/maintenance')).corps.open, false, '« Terminer » : maintenance fermée (/api/maintenance)');
      // Ouverte ailleurs : la page le dit et n'ouvre pas.
      const ail = await api('/api/maintenance/open', { methode: 'POST', corps: { pipeline: 'toit' } });
      eq(ail.statut, 200, 'maintenance ouverte ailleurs (autre onglet)');
      await pr.reload();
      await $('#mopen').waitFor();
      ok(!(await actif('#mopen')) && /toit/.test(await texte('#mnote')), 'ouverte ailleurs : « Ouvrir » inactif et la page le dit');
      await controle('maintenance ouverte ailleurs');
      await api('/api/maintenance/close', { methode: 'POST', corps: { token: ail.corps.token } });
      await pr.reload();
      await $('#mopen').waitFor();
      // Micrologiciel sur la doublure Septentrio (fichier fictif attendu par la doublure).
      await $('#mpipe').selectOption('sept');
      await $('#mopen').click();
      ok((await texte('dialog[open]')).includes('sept'), 'la confirmation précise le récepteur sept');
      await $('dialog[open] [data-oui]').click();
      await $('#fwfile').waitFor({ timeout: 60000 });
      ok(!(await actif('#fwgo')), '« Mettre à jour » inactif sans fichier ni confirmation');
      await $('#fwfile').setInputFiles({ name: 'essai.suf', mimeType: 'application/octet-stream', buffer: fs.readFileSync(path.join(a.dossier, 'essai.suf')) });
      await $('#fwver').fill('4.15.1');
      ok(!(await actif('#fwgo')), '« Mettre à jour » inactif sans la confirmation');
      await $('#fwok').click();
      ok(await actif('#fwgo'), '« Mettre à jour » actif après la confirmation');
      await controle('micrologiciel prêt');
      await $('#fwgo').click();
      const f = await attendre(async () => { const x = (await api('/api/maintenance')).corps; return x.flash && x.flash.state !== 'running' ? x.flash : null; }, 'mise à jour du micrologiciel', 180000);
      eq([f.state, f.result && f.result.before_version, f.result && f.result.after_version], ['installed', '4.14.4', '4.15.1'], 'micrologiciel installé sur la doublure, versions relues (/api/maintenance)');
      await attendre(async () => /installé|installed/i.test(await texte('#nfw')), 'message installé', 30000);
      ok((await texte('#nfw')).includes('4.15.1'), 'la page dit « installé » avec les versions');
      await controle('micrologiciel installé');
      await matrice('micrologiciel');
      await $('#mclose').click();
      await $('#mopen').waitFor();
    }
    // Mesure de la position (faux GGA) et enregistrement.
    await $('#mpipe').selectOption('pos');
    await $('#mopen').click();
    ok((await texte('dialog[open]')).includes('pos'), 'la confirmation précise le récepteur pos');
    await $('dialog[open] [data-oui]').click();
    await $('#sgo').waitFor({ timeout: 60000 });
    await $('#mdetect').click();
    await attendre(async () => /reconnu|NMEA|nmea/i.test(await texte('#ndet')), 'écoute GGA', 90000);
    ok((await texte('#ndet')).length > 0, 'écoute : « ' + (await texte('#ndet')).replace(/\s+/g, ' ').slice(0, 90) + ' »');
    await $('#sdur').selectOption({ index: 0 });
    await $('#sgo').click();
    await $('#sant').waitFor({ timeout: 60000 });
    ok(/46\.5000/.test(await texte('#sres')), 'mesure : position moyenne affichée');
    await $('#sstop').click();
    await attendre(async () => (await $('#sstop').count()) === 0, 'mesure arrêtée');
    ok(true, '« Arrêter » : mesure arrêtée');
    await controle('mesure faite');
    await matrice('mesure');
    await $('#sant').fill('1.234');
    redemarrage = true;
    await $('#ssavebtn').click();
    await attendre(async () => /redémarr|restart/i.test(await texte('#mnote')), 'enregistrement', 60000);
    ok(true, 'position enregistrée : « ' + (await texte('#mnote')).replace(/\s+/g, ' ').slice(0, 90) + ' »');
    const st = await attendre(async () => {
      try { const r = await api('/api/settings'); const p = r.corps && r.corps.pipelines.find((x) => x.id === 'pos'); return p && p.station.has_position ? p.station : null; } catch { return null; }
    }, 'position relue', 90000);
    await dormir(8000); // la page relit la Station redémarrée
    redemarrage = false;
    ok(await $('#mopen').count() === 1, 'après le redémarrage, la page revient à « Ouvrir la maintenance »');
    eq(st.antenna_height_m, 1.234, 'position enregistrée par la Station, hauteur d\'antenne relue (/api/settings)');
    ok(/46\.5/.test(fs.readFileSync(path.join(a.dossier, 'station.toml'), 'utf8')), 'station.toml : position mesurée');
  }
})();

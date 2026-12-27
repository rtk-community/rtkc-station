// SPDX-License-Identifier: AGPL-3.0-or-later
// Rendu partiel de la Vigie de la Station C (c_port/docs/station-vigie-rendu-partiel.md), dans Chromium,
// contre la vraie Station C lancée par c_port/station-reseau/tools/essai_vigie_station.py sur 127.0.0.1,
// avec des faux récepteurs ; toute autre adresse est refusée. Vérifie, sur État › Vue d'ensemble
// (accueil.html, relue toutes les 5 s) et État › Ciel et signal :
//   - plusieurs relectures sans redessin complet : <main> et ses blocs restent les mêmes éléments, peu de
//     nœuds remplacés, défilement et focus gardés ;
//   - la carte du ciel n'est pas redessinée plus d'une fois par minute par les relectures ;
//   - un rendu demandé (choix du récepteur détaillé) se fait une seule fois par clic (pas d'écouteur en
//     double sur les éléments gardés) et redessine tout de suite ;
//   - onglet caché : aucune relecture ; elle repart quand l'onglet revient.
// Aucune erreur de script permise.
// Usage : node scripts/test-station-vigie-rendu-partiel.cjs --station http://127.0.0.1:PORT
'use strict';
const assert = require('assert');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const OPTIONS_NAVIGATEUR = process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME, args: ['--no-sandbox'] } : {};

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i + 1 < v.length; i += 2) a[v[i].replace(/^--/, '')] = v[i + 1];
  if (!a.station || new URL(a.station).hostname !== '127.0.0.1') {
    console.error('usage : node scripts/test-station-vigie-rendu-partiel.cjs --station http://127.0.0.1:PORT');
    process.exit(2);
  }
  return a;
}
let n = 0;
function ok(cond, quoi) { n++; assert(cond, quoi); console.log('ok    ' + quoi); }
const attendre = (ms) => new Promise((r) => setTimeout(r, ms));

(async () => {
  const a = args();
  const ST = a.station.replace(/\/$/, '');
  const nav = await chromium.launch(OPTIONS_NAVIGATEUR);
  const ctx = await nav.newContext({ viewport: { width: 1440, height: 900 }, locale: 'fr-FR', timezoneId: 'Europe/Paris' });
  await ctx.route('**/*', (r) => (new URL(r.request().url()).hostname === '127.0.0.1' ? r.continue() : r.abort()));
  const pr = await ctx.newPage();
  await require("./vigie-ouvrir.cjs")(pr);
  const fautes = [];
  pr.on('pageerror', (e) => fautes.push(e.message));
  pr.on('console', (m) => { if (m.type() === 'error') { fautes.push(m.text()); } });
  let lectures = 0;
  pr.on('request', (r) => { if (new URL(r.url()).pathname === '/api/status') { lectures++; } });
  const main = '[data-lang]:not([hidden]) main';

  // ---- Vue d'ensemble : relectures sans redessin complet.
  await pr.goto(ST + '/vigie/accueil.html');
  await pr.locator(main + ' h1').first().waitFor();
  await pr.waitForFunction(() => window.Vigie && Vigie.rendus && Vigie.rendus.faits + Vigie.rendus.sautes >= 2, null, { timeout: 30000 });
  const depart = await pr.evaluate((sel) => {
    const m = document.querySelector(sel);
    window.__t = { main: m, enfants: Array.from(m.children), retires: 0, n0: m.getElementsByTagName('*').length,
      r0: Vigie.rendus.faits + Vigie.rendus.sautes, ciel: m.querySelector('svg[aria-label*="ciel"], svg[aria-label*="Ciel"]') };
    const obs = new MutationObserver((recs) => recs.forEach((r) => r.removedNodes.forEach((x) => {
      if (x.nodeType === 1) { window.__t.retires += 1 + x.getElementsByTagName('*').length; }
    })));
    obs.observe(m, { childList: true, subtree: true });
    window.scrollTo(0, 300);
    const f = m.querySelector('[data-rx]') || m.querySelector('a[href], button:not([disabled])');
    f.focus({ preventScroll: true });
    window.__t.focus = f;
    return { y: window.scrollY, focus: !!f, noeuds: window.__t.n0, ciel: !!window.__t.ciel };
  }, main);
  ok(depart.focus && depart.y === 300, 'accueil : page défilée de 300 px, focus sur une carte de récepteur');
  ok(depart.ciel, 'accueil : carte du ciel présente');
  await pr.waitForFunction(() => Vigie.rendus.faits + Vigie.rendus.sautes >= window.__t.r0 + 5, null, { timeout: 60000 });
  const apres = await pr.evaluate((sel) => {
    const t = window.__t, m = document.querySelector(sel);
    return { meme: m === t.main, enfants: t.enfants.filter((x) => x.isConnected).length, total: t.enfants.length, retires: t.retires,
      y: window.scrollY, focus: document.activeElement === t.focus, ciel: !!t.ciel && t.ciel.isConnected,
      rendus: Object.assign({}, Vigie.rendus) };
  }, main);
  console.log('      relectures : ' + JSON.stringify(apres.rendus) + ', nœuds retirés : ' + apres.retires + ' sur ' + depart.noeuds);
  ok(apres.meme, 'accueil : 5 relectures, <main> reste le même élément (aucun redessin complet)');
  ok(apres.enfants === apres.total, 'accueil : tous les blocs du contenu restent les mêmes éléments (' + apres.enfants + '/' + apres.total + ')');
  ok(apres.retires < depart.noeuds / 4, 'accueil : moins du quart des nœuds remplacés en 5 relectures (' + apres.retires + ' sur ' + depart.noeuds + ')');
  ok(apres.y === 300, 'accueil : défilement gardé (' + apres.y + ' px)');
  ok(apres.focus, 'accueil : focus gardé sur la même carte');
  ok(apres.ciel, 'accueil : carte du ciel gardée (pas refaite à chaque relecture)');

  // ---- Rendu demandé : choix du récepteur détaillé, un seul rendu par clic, tout de suite.
  const avantClic = await pr.evaluate(() => Vigie.rendus.faits);
  await pr.locator(main + ' [data-rx="1"]').first().click();
  await attendre(300);
  const clic = await pr.evaluate((sel) => ({ faits: Vigie.rendus.faits, choisi: (document.querySelector(sel + ' [data-rx="1"]') || {}).getAttribute('aria-pressed') ||
    (document.querySelector(sel + ' [data-rx="1"]') || {}).getAttribute('aria-current') }), main);
  ok(clic.faits - avantClic === 1, 'accueil : un clic sur le récepteur 2 donne un seul rendu (aucun écouteur en double), ' + (clic.faits - avantClic));
  const detail = await pr.locator(main).innerText();
  ok(/Récepteur 2/.test(detail), 'accueil : le détail montre le récepteur 2 tout de suite');

  // ---- Onglet caché : aucune relecture ; reprise au retour.
  await pr.evaluate(() => {
    Object.defineProperty(document, 'hidden', { configurable: true, get: () => true });
    Object.defineProperty(document, 'visibilityState', { configurable: true, get: () => 'hidden' });
    document.dispatchEvent(new Event('visibilitychange'));
  });
  await attendre(6000); // une relecture déjà partie peut finir
  const l0 = lectures;
  await attendre(12000);
  ok(lectures === l0, 'onglet caché : aucune relecture en 12 s (' + (lectures - l0) + ')');
  await pr.evaluate(() => {
    Object.defineProperty(document, 'hidden', { configurable: true, get: () => false });
    Object.defineProperty(document, 'visibilityState', { configurable: true, get: () => 'visible' });
    document.dispatchEvent(new Event('visibilitychange'));
  });
  await attendre(2000);
  ok(lectures > l0, 'onglet revenu : relecture aussitôt');

  // ---- Ciel et signal : la carte du ciel n'est pas refaite plus d'une fois par minute.
  await pr.goto(ST + '/vigie/etat-ciel.html');
  await pr.locator(main + ' h1, ' + main + ' h2').first().waitFor();
  await pr.waitForFunction(() => window.Vigie && Vigie.rendus && Vigie.rendus.faits >= 1, null, { timeout: 30000 });
  await pr.evaluate((sel) => {
    const m = document.querySelector(sel);
    window.__c = { t: [], main: m };
    const graphe = (x) => x && x.nodeType === 1 && (x.nodeName === 'svg' ? x.getAttribute('viewBox') !== '0 0 24 24' : !!x.ownerSVGElement && x.ownerSVGElement.getAttribute('viewBox') !== '0 0 24 24');
    new MutationObserver((recs) => {
      if (recs.some((r) => graphe(r.target.nodeType === 1 ? r.target : r.target.parentElement) ||
        Array.from(r.removedNodes).concat(Array.from(r.addedNodes)).some((x) => x.nodeType === 1 && (graphe(x) || Array.from(x.querySelectorAll ? x.querySelectorAll('svg') : []).some(graphe))))) {
        window.__c.t.push(Date.now());
      }
    }).observe(m, { childList: true, subtree: true, attributes: true, characterData: true });
  }, main);
  await attendre(65000);
  const ciel = await pr.evaluate((sel) => {
    const t = window.__c.t;
    let salves = 0, der = -Infinity;
    t.forEach((x) => { if (x - der > 2000) { salves++; } der = x; });
    return { salves, meme: document.querySelector(sel) === window.__c.main, rendus: Object.assign({}, Vigie.rendus) };
  }, main);
  console.log('      ciel et signal, 65 s : ' + JSON.stringify(ciel));
  ok(ciel.meme, 'ciel et signal : <main> reste le même élément');
  ok(ciel.salves <= 2, 'ciel et signal : graphiques redessinés au plus 2 fois en 65 s (' + ciel.salves + ')');

  ok(fautes.length === 0, 'aucune erreur de script (' + fautes.join(' | ') + ')');
  await nav.close();
  console.log(n + ' vérifications, rendu partiel : tout est bon');
})().catch((e) => { console.error('ÉCHEC ' + (e && e.message ? e.message : e)); process.exit(1); });

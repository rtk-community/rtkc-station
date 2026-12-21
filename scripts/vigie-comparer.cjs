// SPDX-License-Identifier: AGPL-3.0-or-later
// Banc de comparaison d'une page Vigie à sa maquette (docs/maquettes/PROTOCOLE-COMPARAISON-VIGIE.md) :
// même HTML (bloc de la langue choisie, après la normalisation du protocole) et même image (Chromium,
// échelle 1, animations arrêtées), dans 2 largeurs × 4 thèmes × 2 langues. Seuils gelés par le
// protocole : aucune différence HTML ; au plus 0,1 % de pixels différents (écart > 16 sur 255) ;
// hauteurs égales à 1 px près. La pire combinaison décide ; aucune moyenne. Ces seuils sont ceux de la
// version 1 (option --v1) ; par défaut, l'outil applique la version 2 et rend la version 1 pour information.
//
// Usage : node scripts/vigie-comparer.cjs --maquette FICHIER.html --page URL [--telephone FICHIER.html]
//           [--donnees JEU.json] [--sortie RAPPORT.json] [--captures DOSSIER]
//   --maquette   maquette ordinateur (fichier local) ; --telephone : maquette 360 px, sinon la même.
//   --page       vraie page servie par le hub C (http://127.0.0.1:…).
//   --donnees    jeu de démonstration : {"api": {"/api/v1/…": réponse JSON, …}, "noms_propres":
//                {"texte de la maquette anglaise": "valeur saisie", …}} ; « api » est donné à la page à
//                la place du hub (chemin exact, requête comprise), tout autre appel /api/ reçoit 404 ;
//                « noms_propres » est appliqué à la maquette (langue mesurée, textes et attributs
//                aria-label, title, alt) avant les mesures (protocole, amendé le 16/12/2026).
//   (défaut)     version 2 du protocole (décision du 16/12/2026, outil relu, six amendements) ; --v1 : version 1
//                seule ; --v2 est encore accepté (sans effet) : C1 structure, C2 styles calculés,
//                C3 mise en page, C4 écarts listés (champ « ecarts » du jeu : [{"selecteur": sélecteur CSS de
//                la maquette, "critere": "C1"|"C2"|"C3", "raison": …, "decision": …}]), C5 partie ajoutée
//                après <!-- vigie:ajouts --> ; les mesures de la version 1 sont rendues pour information.
//                Quatrième amendement : sur alertes.html et rapports.html (nom de fichier de --page), un
//                bloc <!-- vigie:ajouts-haut --> … <!-- /vigie:ajouts-haut --> avant les panneaux de la
//                maquette est retiré avant C1 à C3 et contrôlé comme la partie ajoutée (C5).
//   --maquettes  (v2) dossier de référence des maquettes, pour les classes permises en C5 ; par défaut
//                celui de --maquette.
//   --publiques  (huitième amendement du hub, pages publiques, docs/maquettes/publiques/) : --maquette est la
//                maquette française <page>.html, l'anglaise est <page>.en.html ; la vraie page est
//                ouverte avec lang=fr ou lang=en ; thèmes clair et sombre réglés par la préférence de
//                l'appareil (pas de menu, pas de daltonien : 8 combinaisons) ; .app sert de bloc de
//                langue ; seul le <span> « Maquette : » du pied est retiré ; publiques.css au lieu de
//                hub.css en C5 (« --feuille » par défaut). --telephone est refusé (même maquette aux deux largeurs). Une page en
//                fichier local (essais de l'outil) a sa version anglaise dans <page>.en.html.
//   --feuille    (v2) nom de la feuille de référence contrôlée en C5 (troisième amendement) et dont les
//                classes sont permises : « hub.css » par défaut (hub C), « vigie.css » pour les pages de la
//                Station (septième amendement du 16/12/2026).
//   Jeu, champ « muet » (septième amendement) : N millisecondes. La page est ouverte avec les réponses du
//                jeu, puis toute requête /api/ reçoit 503 sans corps et l'horloge figée avance de N ms
//                (état « injoignable ») avant les mesures. Sans ce champ, rien ne change.
//   Jeu, champs « statuts » et « cibles » (amendement de l'outil, 16/12 soir : ceux de l'outil du hub,
//                branche travail/vigie-hub-etats-vides, commit 4c657be39, repris tels quels) :
//     « statuts » {chemin: code HTTP} : code de la réponse « api » de ce chemin (200 par défaut) ;
//     « cibles » [{"nom": n, "maquette": sélecteur, "page": sélecteur}] : la version 2 est mesurée sur
//       ces éléments appariés (un état d'un bloc dans le catalogue d'états de la maquette, et ce bloc
//       dans la page) au lieu du bloc de langue entier ; classes de colonne c1…c12 de la racine ignorées ;
//       pour C2, la cible de la page prend la largeur de celle de la maquette (rétablie ensuite) ; pas de
//       mesure C3 de position ni de largeur dedans (le défilement de côté à 360 px reste mesuré).
//   Jeu, champ « actions » (amendement de l'outil, 17/12 : celui de l'outil du hub, même branche, repris
//                tel quel) : [{"remplir": sélecteur, "texte": t} | {"cliquer": sélecteur} | {"touche": nom} |
//                {"attendre": sélecteur}], faites sur la page (bloc de langue visible) après le réglage de
//                l'affichage et avant toute mesure (et avant « muet »), dans chaque combinaison, comme un
//                utilisateur ; la maquette n'est pas touchée.
//   Huitième amendement de la Station (17/12) : dans une répétition fusionnée qui contient un interrupteur, le nombre de
//                lignes compte (différence C1 rattachée au premier élément de la répétition de la maquette).
//   Affichage (amendement de l'outil, 16/12 soir) : thème et langue écrits dans le navigateur avant le
//                chargement, sous les noms que garde le menu « Affichage », puis contrôlés (pas de clic dans
//                le menu : le voile d'une fenêtre ouverte le recouvre).
//   Sortie 0 si la page est conforme, 1 sinon, 2 si l'usage (ou, en v2, la liste des écarts) est faux,
//   3 si l'outil n'a pas pu mesurer (erreur interne, ou maquette ou page qui ne montre pas l'affichage
//   demandé) : une erreur n'est jamais lue comme « non conforme ».
//   Rien ne sort de la machine : toute requête vers une autre adresse que 127.0.0.1 ou un fichier
//   local est refusée.
'use strict';
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
// CI : « playwright-core » seul, avec le Chrome de la machine (CSP_CHROME), comme scripts/test-hub-csp.cjs.
const OPTIONS_NAVIGATEUR = process.env.CSP_CHROME ? { executablePath: process.env.CSP_CHROME, args: ['--no-sandbox'] } : {};
const fs = require('fs');
const path = require('path');

const SEUIL_PIXELS = 0.001; // 0,1 %
const ECART_COULEUR = 16;
const ECART_HAUTEUR = 1;
const HEURE = new Date('2026-12-06T10:29:00+01:00');
const THEMES = [
  { n: 'sombre', light: false, cb: false },
  { n: 'clair', light: true, cb: false },
  { n: 'daltonien-sombre', light: false, cb: true },
  { n: 'daltonien-clair', light: true, cb: true },
];
const LANGUES = ['fr', 'en'];
// Huitième amendement : pages publiques, thème réglé par la préférence de l'appareil, sans daltonien.
const THEMES_PUBLIQUES = [
  { n: 'clair', light: true, cb: false, schema: 'light' },
  { n: 'sombre', light: false, cb: false, schema: 'dark' },
];
const PIED_MAQUETTE = /Maquette :|Mock-up:|Mockup:/;
const LARGEURS = [{ n: 'ordinateur', w: 1440 }, { n: 'telephone', w: 360 }];

// Version 2 (option --v2 ; protocole, version 2 gelée par le commit eaae603b3), mêmes seuils qu'au protocole.
// C1 : attributs comptés (en plus de la balise et des classes triées) ; tous les autres sont ignorés.
const V2_ATTRIBUTS = ['role', 'type', 'name', 'lang', 'disabled', 'checked', 'aria-hidden', 'aria-current', 'aria-selected'];
// C1 : propriétés de position et de taille de « style » (et svg non-icônes) dont la valeur devient « N » ;
// les propriétés « --… » aussi. Toutes les autres sont comparées telles quelles.
const V2_TAILLES = ['width', 'height', 'min-width', 'max-width', 'left', 'top', 'right', 'bottom', 'flex-basis', 'transform'];
// C1 : une icône est un svg aria-hidden="true" d'au plus 24 de large (comparée en entier).
const V2_ICONE_LARGEUR = 24;
// C2 : styles calculés comparés (« border-*-… », « padding-* », « margin-* », « outline-* » développés).
const COTES = ['top', 'right', 'bottom', 'left'];
const V2_STYLES = ['font-family', 'font-size', 'font-weight', 'font-style', 'line-height', 'letter-spacing',
  'text-transform', 'color', 'background-color',
  ...COTES.map((c) => `border-${c}-width`), ...COTES.map((c) => `border-${c}-style`), ...COTES.map((c) => `border-${c}-color`),
  'border-top-left-radius', 'border-top-right-radius', 'border-bottom-right-radius', 'border-bottom-left-radius',
  ...COTES.map((c) => `padding-${c}`), ...COTES.map((c) => `margin-${c}`), 'gap', 'display', 'flex-direction',
  'flex-wrap', 'align-items', 'justify-content', 'grid-template-columns', 'box-shadow', 'opacity',
  'outline-width', 'outline-style', 'outline-color', 'outline-offset',
  // deuxième amendement du 16/12/2026
  'text-align', 'vertical-align', 'white-space', 'text-decoration-line', 'text-decoration-color', 'visibility',
  'position', 'overflow-x', 'overflow-y', 'background-image', 'cursor', 'fill', 'stroke', 'stroke-width'];
// C2, pseudo-éléments ::before et ::after des éléments appariés (deuxième amendement).
const V2_PSEUDOS = ['::before', '::after'];
const V2_STYLES_PSEUDO = ['content', 'display', 'color', 'background-color', 'background-image',
  ...COTES.map((c) => `border-${c}-color`), ...COTES.map((c) => `border-${c}-width`)];
// C2, largeur calculée des commandes et des icônes appariées, à 1 px près (deuxième amendement).
const V2_ECART_LARGEUR_COMMANDE = 1;
// C5 : attributs de couleur des svg de la partie ajoutée (deuxième amendement) ; permis : var(--…),
// currentColor, transparent, none.
const V2_ATTRIBUTS_COULEUR = ['fill', 'stroke', 'stop-color', 'flood-color', 'lighting-color'];
// C3 : position horizontale et largeur des panneaux (.p) et des enfants directs de main, à 1 px près ;
// à 360 px, aucun défilement horizontal.
const V2_ECART_POSITION = 1;
const V2_LARGEUR_SANS_DEFILEMENT = 360;
// C1, C2, C3 : aucune différence hors écarts listés (C4) ; C5 : aucune exception.
const V2_CRITERES_ECARTS = ['C1', 'C2', 'C3'];
const V2_MARQUE = 'vigie:ajouts';
// Quatrième amendement du 16/12/2026 : bloc de filtres placé en haut, entre ces deux commentaires, sur
// ces pages seulement ; retiré avant C1, C2 et C3, contrôlé comme la partie ajoutée (C5, défilement).
const V2_MARQUE_HAUT = 'vigie:ajouts-haut';
const V2_MARQUE_HAUT_FIN = '/vigie:ajouts-haut';
const V2_PAGES_HAUT = ['alertes.html', 'rapports.html'];

function args() {
  const a = {};
  const v = process.argv.slice(2);
  for (let i = 0; i < v.length; i += 2) {
    if (v[i] === '--v1') { a.v1 = true; i--; continue; } // options sans valeur
    if (v[i] === '--v2') { a.v2 = true; i--; continue; }
    if (v[i] === '--publiques') { a.publiques = true; i--; continue; }
    if (!v[i].startsWith('--') || v[i + 1] === undefined) return null;
    a[v[i].slice(2)] = v[i + 1];
  }
  if (a.v1 && a.v2) return null;
  if (a.publiques && a.telephone) return null; // une seule maquette aux deux largeurs
  a.v2 = !a.v1; // version 2 par défaut depuis la relecture de l'outil (16/12/2026)
  return a.maquette && a.page ? a : null;
}

// Dans la page : bloc visible de la langue, sérialisé selon la normalisation du protocole.
function extraire() {
  const IGNORES = new Set(['aria-pressed', 'aria-expanded', 'hidden']);
  const CLASSES = new Set(['sc', 'sc-l', 'sc-r', 'cb', 'light', 'still']);
  const bloc = [...document.querySelectorAll('[data-lang]')].find((e) => !e.hidden);
  if (!bloc) return null;
  const pied = (el) => el.tagName === 'FOOTER' && /Maquette :|Mock-up:|Mockup:/.test(el.textContent);
  const ser = (n) => {
    if (n.nodeType === 3) {
      const t = n.nodeValue.replace(/\s+/g, ' ');
      return t.trim() === '' ? null : t;
    }
    if (n.nodeType !== 1 || pied(n)) return null;
    const at = [];
    for (const x of n.attributes) {
      if (IGNORES.has(x.name)) continue;
      let val = x.value;
      if (x.name === 'class') val = val.split(/\s+/).filter((c) => c && !CLASSES.has(c)).sort().join(' ');
      if (x.name === 'class' && val === '') continue;
      if (x.name === 'tabindex' || x.name === 'role' || x.name === 'aria-label') {
        // ajoutés par le script aux tableaux qui défilent : ignorés sur les .tbl seulement
        if (n.classList.contains('tbl')) continue;
      }
      at.push(x.name + '=' + val);
    }
    at.sort();
    const enf = [];
    for (const c of n.childNodes) {
      const s = ser(c);
      if (s !== null) enf.push(s);
    }
    return [n.tagName.toLowerCase(), at, enf];
  };
  return ser(bloc);
}

function differences(a, b, chemin, out) {
  if (out.length >= 10) return;
  if (typeof a === 'string' || typeof b === 'string') {
    if (a !== b) out.push(`${chemin} : texte « ${String(a).slice(0, 80)} » ≠ « ${String(b).slice(0, 80)} »`);
    return;
  }
  if (!a || !b) {
    if (a !== b) out.push(`${chemin} : présent d'un côté seulement`);
    return;
  }
  if (a[0] !== b[0]) { out.push(`${chemin} : <${a[0]}> ≠ <${b[0]}>`); return; }
  const aa = a[1].join(' '), ab = b[1].join(' ');
  if (aa !== ab) out.push(`${chemin}/${a[0]} : attributs « ${aa.slice(0, 160)} » ≠ « ${ab.slice(0, 160)} »`);
  const n = Math.max(a[2].length, b[2].length);
  for (let i = 0; i < n && out.length < 10; i++) differences(a[2][i], b[2][i], `${chemin}/${a[0]}[${i}]`, out);
}

function compter(x) {
  if (typeof x === 'string') return 0;
  return 1 + x[2].reduce((s, c) => s + compter(c), 0);
}

// Huitième amendement du hub (pages publiques) : pas de menu ; le thème est la préférence de l'appareil
// (réglée sur le contexte), la langue est celle de l'adresse ; .app joue le rôle du bloc de langue. Ni
// réglage avant le chargement ni contrôle des classes du thème (ces pages n'en ont pas).
async function reglerPubliques(page, langue) {
  await page.evaluate((l) => { const app = document.querySelector('body > .app'); if (app) app.setAttribute('data-lang', l); }, langue);
  await page.evaluate(() => document.fonts.ready);
  await page.waitForTimeout(150);
}

// Affichage choisi (amendement de l'outil, 16/12 soir) : écrit dans le navigateur avant le chargement de
// chaque document, sous les noms où le menu « Affichage » le garde lui-même : « vigie-affichage »
// (maquettes de la Station, et ancien nom relu par les pages), « rtkc.* » (maquettes du hub),
// « rtkc.* » (pages du hub C et de la Station C). Rien n'est cliqué : le voile d'une fenêtre ouverte
// recouvre le menu de l'en-tête. Animations : non arrêtées, comme avant (le navigateur demande déjà
// « mouvement réduit »).
async function reglerAvant(ctx, theme, langue) {
  await ctx.addInitScript(({ en, light, cb }) => {
    try {
      localStorage.setItem('vigie-affichage', JSON.stringify({ en, light, cb, still: false }));
      for (const p of ['rtkc', 'rtkc']) {
        localStorage.setItem(p + '.lang', en ? 'en' : 'fr');
        localStorage.setItem(p + '.theme', light ? 'light' : 'dark');
        localStorage.setItem(p + '.daltonien', cb ? '1' : '0');
        localStorage.setItem(p + '.animations', 'on');
      }
    } catch (e) { /* document sans stockage (about:blank) : rien à régler */ }
  }, { en: langue === 'en', light: theme.light, cb: theme.cb });
}

// Contrôle, après le chargement : la page montre la langue et le thème demandés. Sinon l'outil s'arrête
// sans rien mesurer (code 3) plutôt que de comparer un autre état.
async function verifierAffichage(page, theme, langue, quoi) {
  const e = await page.evaluate(() => {
    const vus = [...document.querySelectorAll('[data-lang]')].filter((x) => !x.hidden).map((x) => x.getAttribute('data-lang'));
    const apps = [...document.querySelectorAll('.app')].map((x) => ({ light: x.classList.contains('light'), cb: x.classList.contains('cb') }));
    return { lang: document.documentElement.lang, vus, apps };
  });
  const faux = [];
  if (e.lang !== langue) faux.push(`langue « ${e.lang} » au lieu de « ${langue} »`);
  if (e.vus.length !== 1 || e.vus[0] !== langue) faux.push(`bloc de langue visible : ${e.vus.join(', ') || 'aucun'}`);
  if (!e.apps.length) faux.push('aucun élément .app');
  if (e.apps.some((x) => x.light !== theme.light || x.cb !== theme.cb)) faux.push(`thème « ${theme.n} » non appliqué`);
  if (faux.length) {
    const err = new Error(`${quoi} : l'affichage demandé (${theme.n}, ${langue}) n'est pas celui montré : ${faux.join(' ; ')}`);
    err.codeSortie = 3;
    throw err;
  }
  await page.evaluate(() => document.fonts.ready);
  await page.waitForTimeout(150);
}

// Amendement de l'outil (17/12) : actions faites sur la page, dans le bloc de langue visible (fonction de
// l'outil du hub, septième amendement, reprise telle quelle). Un sélecteur introuvable lève une erreur
// (code 3, aucune mesure).
async function agir(page, actions) {
  const dans = (sel) => page.locator('[data-lang]:not([hidden]) ' + sel).first();
  for (const x of actions) {
    if (x.remplir !== undefined) await dans(x.remplir).fill(String(x.texte));
    else if (x.cliquer !== undefined) await dans(x.cliquer).click();
    else if (x.touche !== undefined) await page.keyboard.press(x.touche);
    else if (x.attendre !== undefined) await dans(x.attendre).waitFor();
    await page.waitForLoadState('networkidle');
  }
  await page.waitForTimeout(150);
}

// Horloge figée à HEURE : installée et arrêtée une seule fois par contexte, avant toute page. Chaque
// document ouvert ensuite rejoue ces deux ordres et commence arrêté à HEURE exactement. (Installée page
// par page, l'horloge courait déjà dans la page vierge entre install() et pauseAt() : sous charge,
// pauseAt(HEURE) tombait dans le passé, « Cannot fast-forward to the past » ; et la seconde
// installation remettait aussi en arrière l'horloge de la maquette déjà ouverte.)
async function figerHorloge(ctx) {
  // Installée 5 s avant HEURE (correctif de main) : l'horloge simulée avance entre install() et pauseAt().
  await ctx.clock.install({ time: new Date(HEURE.getTime() - 5000) });
  await ctx.clock.pauseAt(HEURE);
}

async function ouvrir(ctx, url, donnees, etat = { muet: false }) {
  const page = await ctx.newPage();
  await page.route('**/*', (r) => {
    const u = new URL(r.request().url());
    if (u.protocol === 'file:') return r.continue();
    if (u.hostname !== '127.0.0.1') return r.abort();
    if (u.pathname.startsWith('/api/')) {
      // État « injoignable » (septième amendement) : 503 sans corps, comme un frontal sans Station.
      if (etat.muet) return r.fulfill({ status: 503, contentType: 'text/plain', body: '' });
      const cle = u.pathname + u.search;
      if (donnees && Object.prototype.hasOwnProperty.call(donnees, cle)) {
        // « statuts » du jeu : code de la réponse donnée (200 par défaut).
        const st = Object.prototype.hasOwnProperty.call(etat.statuts || {}, cle) ? etat.statuts[cle] : 200;
        return r.fulfill({ status: st, contentType: 'application/json', body: JSON.stringify(donnees[cle]) });
      }
      return r.fulfill({ status: 404, contentType: 'application/json', body: '{"error":"not_found"}' });
    }
    return r.continue();
  });
  await page.goto(url, { waitUntil: 'networkidle' });
  return page;
}

// Comparaison de deux images PNG dans le navigateur (canvas), sans bibliothèque.
async function comparerImages(page, a, b) {
  return page.evaluate(async ({ a, b, ecart }) => {
    const charger = (b64) => new Promise((ok, ko) => { const i = new Image(); i.onload = () => ok(i); i.onerror = ko; i.src = 'data:image/png;base64,' + b64; });
    const [ia, ib] = await Promise.all([charger(a), charger(b)]);
    const w = Math.max(ia.width, ib.width), h = Math.max(ia.height, ib.height);
    const lire = (img) => { const c = new OffscreenCanvas(w, h); const x = c.getContext('2d'); x.drawImage(img, 0, 0); return x.getImageData(0, 0, w, h).data; };
    const da = lire(ia), db = lire(ib);
    let diff = 0;
    for (let i = 0; i < da.length; i += 4) {
      if (Math.abs(da[i] - db[i]) > ecart || Math.abs(da[i + 1] - db[i + 1]) > ecart || Math.abs(da[i + 2] - db[i + 2]) > ecart) diff++;
    }
    return { diff, total: w * h, ha: ia.height, hb: ib.height };
  }, { a: a.toString('base64'), b: b.toString('base64'), ecart: ECART_COULEUR });
}

// ---------------------------------------------------------------------------------------------
// Version 2 du protocole (option --v2) : design mesuré (C1 structure, C2 styles calculés, C3 mise
// en page), écarts de données listés page par page (C4), partie ajoutée après <!-- vigie:ajouts -->
// (C5). Les mesures de la version 1 restent rendues, pour information, sans seuil.


// Dans la page (ou la maquette) : arbre des descriptions C1 de la partie maquette du bloc visible ; les
// éléments décrits sont gardés dans window.__vigieV2 pour les mesures suivantes (rien n'est écrit
// dans la page).
function decrireV2({ ATTRIBUTS, TAILLES, ICONE, MARQUE, MARQUE_HAUT, MARQUE_HAUT_FIN, HAUT_PERMIS, CIBLE }) {
  const ETAT = new Set(['sc', 'sc-l', 'sc-r', 'cb', 'light', 'still']); // normalisation de la version 1
  const IGNORES = new Set(['aria-pressed', 'aria-expanded', 'hidden']);
  const TAILLE = new Set(TAILLES);
  const langue = [...document.querySelectorAll('[data-lang]')].find((e) => !e.hidden);
  if (!langue) return null;
  // « cibles » : une cible (sélecteur dans le bloc de langue) remplace le bloc entier.
  let bloc = langue;
  if (CIBLE) {
    try { bloc = langue.querySelector(CIBLE); } catch (e) { bloc = null; }
    if (!bloc) return { absente: true };
  }
  const colonne = /^c([1-9]|1[0-2])$/;
  const pied = (el) => el.tagName === 'FOOTER' && /Maquette :|Mock-up:|Mockup:/.test(el.textContent);
  // Déclarations d'un attribut style, coupées aux « ; » hors guillemets et parenthèses.
  const declarations = (s) => {
    const out = [];
    let prof = 0, q = '', cur = '';
    for (const ch of s) {
      if (q) { if (ch === q) q = ''; cur += ch; continue; }
      if (ch === '"' || ch === "'") { q = ch; cur += ch; continue; }
      if (ch === '(') prof++;
      if (ch === ')') prof--;
      if (ch === ';' && prof === 0) { out.push(cur); cur = ''; continue; }
      cur += ch;
    }
    out.push(cur);
    return out.map((d) => d.trim()).filter((d) => d !== '').map((d) => {
      const k = d.indexOf(':');
      return k < 0 ? [d.toLowerCase(), ''] : [d.slice(0, k).trim().toLowerCase(), valeur(d.slice(k + 1))];
    });
  };
  // Cinquième amendement du 16/12/2026 : valeur d'une déclaration, espaces et guillemets normalisés (la
  // capture pleine page de Chromium réécrit le texte de « style ») ; rien d'autre ne change. Hors des
  // chaînes : suites d'espaces réduites à une, espaces retirées après « ( », avant « ) », autour de
  // « , » et « / » (sans effet sur le sens d'une valeur CSS). Chaînes : écrites entre « " ».
  const valeur = (v) => {
    // Morceaux : texte hors chaînes (normalisé) et chaînes (contenu exact, sans échappement des guillemets).
    const morceaux = [];
    let q = '', cur = '';
    const t = [...v.trim()];
    for (let i = 0; i < t.length; i++) {
      const c = t[i];
      if (q) {
        if (c === '\\' && i + 1 < t.length) { cur += (t[i + 1] === '"' || t[i + 1] === "'") ? t[i + 1] : c + t[i + 1]; i++; continue; }
        if (c === q) { morceaux.push({ s: cur }); q = ''; cur = ''; continue; }
        cur += c;
        continue;
      }
      if (c === '"' || c === "'") { morceaux.push({ t: cur }); q = c; cur = ''; continue; }
      cur += c;
    }
    if (q) morceaux.push({ s: cur, ouverte: true }); else morceaux.push({ t: cur });
    return morceaux.map((m) => (m.t !== undefined
      ? m.t.replace(/\s+/g, ' ').replace(/\( /g, '(').replace(/ \)/g, ')').replace(/ ?([,/]) ?/g, '$1').replace(/! ?important/gi, '!important')
      : '"' + m.s.replace(/["\\]/g, '\\$&') + (m.ouverte ? '' : '"'))).join('')
      .replace(/ !important$/i, '!important');
  };
  const style = (s) => declarations(s).map(([p, v]) => p + ':' + (TAILLE.has(p) || p.startsWith('--') ? 'N' : v)).join(';');
  const classes = (el) => (el.getAttribute('class') || '').split(/\s+/).filter((c) => c && !ETAT.has(c) && !(CIBLE && el === bloc && colonne.test(c))).sort();
  const icone = (el) => {
    if (el.getAttribute('aria-hidden') !== 'true' || !el.hasAttribute('width')) return false;
    const w = el.getAttribute('width').trim();
    return /^[0-9]+(\.[0-9]+)?(px)?$/.test(w) && parseFloat(w) <= ICONE;
  };
  // Partie ajoutée : ce qui suit l'unique commentaire <!-- vigie:ajouts -->, enfant direct de main.
  const main = langue.querySelector('main');
  const marques = [], debuts = [], fins = [];
  const w = document.createTreeWalker(bloc, NodeFilter.SHOW_COMMENT);
  for (let n = w.nextNode(); n; n = w.nextNode()) {
    const t = n.nodeValue.trim();
    if (t === MARQUE) marques.push(n);
    else if (t === MARQUE_HAUT) debuts.push(n);
    else if (t === MARQUE_HAUT_FIN) fins.push(n);
  }
  const marque = !CIBLE && marques.length === 1 && main && marques[0].parentNode === main ? marques[0] : null;
  // Racines de la partie ajoutée (en bas, après la marque ; en haut, entre les deux marques du bloc haut).
  const racines = [];
  if (marque) for (let n = marque.nextSibling; n; n = n.nextSibling) if (n.nodeType === 1) racines.push(n);
  // Bloc haut (quatrième amendement) : un seul, sur les pages permises ; ses deux commentaires frères,
  // enfants directs de main ou d'un enfant de main (grille de la maquette), le début avant la fin, et
  // avant tous les panneaux (.p) de la maquette de ce parent. Sinon, il n'est pas retiré (C1 le voit)
  // et la page est non conforme (C5).
  const haut = [];
  if (!CIBLE && (debuts.length || fins.length)) {
    const d0 = debuts[0], f0 = fins[0];
    const parent = d0 && d0.parentNode;
    if (!HAUT_PERMIS) haut.push(`commentaire <!-- ${MARQUE_HAUT} --> sur une page qui n'y a pas droit (alertes.html et rapports.html seulement)`);
    else if (debuts.length !== 1 || fins.length !== 1) haut.push(`${debuts.length} début(s) et ${fins.length} fin(s) de bloc <!-- ${MARQUE_HAUT} --> (un seul bloc par page)`);
    else if (!main || f0.parentNode !== parent || !(parent === main || parent.parentElement === main)) haut.push(`bloc <!-- ${MARQUE_HAUT} --> : ses deux commentaires doivent être frères, enfants directs de main ou de la grille de la maquette`);
    else if (d0.compareDocumentPosition(f0) & Node.DOCUMENT_POSITION_PRECEDING) haut.push(`bloc <!-- ${MARQUE_HAUT} --> : fin avant le début`);
    else {
      let avantPanneau = false;
      for (let n = parent.firstChild; n && n !== d0; n = n.nextSibling) {
        if (n.nodeType === 1 && (n.classList.contains('p') || n.querySelector('.p'))) avantPanneau = true;
      }
      if (avantPanneau) haut.push(`bloc <!-- ${MARQUE_HAUT} --> : placé après un panneau de la maquette (il doit les précéder)`);
      else for (let n = d0.nextSibling; n && n !== f0; n = n.nextSibling) if (n.nodeType === 1) racines.push(n);
    }
  }
  const ajoutsSet = new Set(racines);
  const els = [];
  const decrire = (el, entier) => {
    const i = els.push(el) - 1;
    const t = el.tagName.toLowerCase();
    if (!entier && t === 'svg' && !icone(el)) {
      // Graphique ou carte : seuls width, height (« N ») et viewBox ; le contenu est une donnée.
      const a = ['width', 'height', 'viewBox'].filter((x) => el.hasAttribute(x))
        .map((x) => x + '=' + (x === 'viewBox' ? el.getAttribute(x) : 'N'));
      return { i, d: 'svg[' + a.join(' | ') + ']', k: [], e: false };
    }
    if (t === 'svg') entier = true; // icône : comparée en entier (tous les attributs, tout le contenu)
    let d = t;
    const c = classes(el);
    if (c.length) d += '.' + c.join('.');
    const a = [];
    if (entier) {
      for (const x of [...el.attributes].map((x) => x.name).sort()) {
        if (IGNORES.has(x) || x === 'class') continue;
        // style analysé (cinquième amendement) ; ici, aucune valeur remplacée par « N »
        a.push(x + '=' + (x === 'style' ? declarations(el.getAttribute(x)).map(([p, v]) => p + ':' + v).join(';') : el.getAttribute(x)));
      }
      const txt = [...el.childNodes].filter((n) => n.nodeType === 3).map((n) => n.nodeValue.replace(/\s+/g, ' ').trim()).join('');
      if (txt) a.push('#texte=' + txt);
    } else {
      for (const x of ATTRIBUTS) {
        if (!el.hasAttribute(x)) continue;
        if (x === 'role' && el.classList.contains('tbl')) continue; // posé par le script (version 1)
        a.push(x + '=' + el.getAttribute(x));
      }
      if (el.hasAttribute('style')) a.push('style=' + style(el.getAttribute('style')));
    }
    if (a.length) d += '[' + a.join(' | ') + ']';
    const k = [];
    for (const e of el.children) {
      if (pied(e) || ajoutsSet.has(e)) continue;
      k.push(decrire(e, entier));
    }
    return { i, d, k, e: entier };
  };
  const arbre = decrire(bloc, false);
  const ajouts = [];
  for (const h of racines) { ajouts.push(h); ajouts.push(...h.querySelectorAll('*')); }
  window.__vigieV2 = { els, racines, ajouts, main, cible: !!CIBLE };
  // Éléments affichés hors de tout bloc de langue (bandeau, fenêtre posés sur body) : ni partie maquette,
  // ni partie ajoutée ; ils doivent être les mêmes que ceux de la maquette (les maquettes du hub n'en ont pas).
  const NON_AFFICHES = new Set(['SCRIPT', 'STYLE', 'LINK', 'META', 'TEMPLATE', 'NOSCRIPT', 'TITLE']);
  const hors = [...document.body.querySelectorAll('*')]
    .filter((e) => !e.closest('[data-lang]') && !NON_AFFICHES.has(e.tagName) && e.getClientRects().length > 0)
    .map((e) => e.tagName.toLowerCase() + classes(e).map((c) => '.' + c).join(''));
  return { arbre, hors, marques: CIBLE ? 0 : marques.length, marquePlacee: !!CIBLE || !!marque || marques.length === 0, ajouts: ajouts.length, haut };
}

// Fusion des répétitions : une suite de frères de même description (sous-arbre compris) compte pour un.
function cleV2(n) {
  if (n.cle === undefined) n.cle = n.d + '(' + n.k.map(cleV2).join(',') + ')';
  return n.cle;
}
function fusionnerV2(enfants, entier) {
  const g = [];
  for (const n of enfants) {
    const der = g[g.length - 1];
    if (!entier && der && cleV2(der.membres[0]) === cleV2(n)) der.membres.push(n);
    else g.push({ membres: [n] });
  }
  return g;
}
// C1 : compare deux arbres ; rend les différences (rattachées à un élément de la maquette) et les paires
// d'éléments appariés (pour C2 et C3). Enfants appariés par alignerV2 (sixième amendement). Dans une répétition fusionnée, chaque élément d'un côté est
// apparié à un élément de l'autre côté : le premier au premier, le dernier au dernier (styles
// :first-child et :last-child), les autres à celui de même rang, ou à l'avant-dernier s'il y en a moins.
// Les éléments de la page sans correspondant dans la maquette (en plus, ou de balise différente) sont
// gardés dans « plus » : un écart ne couvre que l'élément nommé, ce qui est en plus dessous est examiné
// avec les règles de C5 (deuxième amendement).
// Sixième amendement du 16/12/2026 : appariement des groupes d'enfants (maquette gm, page gp) par la plus
// longue suite commune, et non par le rang (un frère absent ne décale plus les suivants). Rend la suite
// des paires [jm, jp] dans l'ordre, -1 d'un côté pour un groupe sans correspondant (« absent » ou « en
// plus »). Trois passes, de la plus stricte à la plus large, chacune seulement entre les points déjà
// appariés : plus longue suite commune des sous-arbres entiers (clé de cleV2), puis des descriptions de
// l'élément lui-même (balise, classes, attributs comptés, style), puis, dans chaque intervalle restant,
// le rang (comme avant l'amendement, mais sans dépasser l'intervalle) : un frère dont un attribut change
// reste apparié et sa différence est signalée ; les groupes en trop de l'un ou l'autre côté sont
// « absent » ou « en plus ».
function plsV2(a, b) {
  // Plus longue suite commune de deux listes de clés : paires d'indices, dans l'ordre.
  const n = a.length, m = b.length;
  const t = Array.from({ length: n + 1 }, () => new Int32Array(m + 1));
  for (let i = n - 1; i >= 0; i--) for (let j = m - 1; j >= 0; j--) t[i][j] = a[i] === b[j] ? t[i + 1][j + 1] + 1 : Math.max(t[i + 1][j], t[i][j + 1]);
  const out = [];
  for (let i = 0, j = 0; i < n && j < m;) {
    if (a[i] === b[j]) { out.push([i, j]); i++; j++; } else if (t[i + 1][j] >= t[i][j + 1]) i++; else j++;
  }
  return out;
}
function alignerV2(gm, gp) {
  const cles = [(g) => cleV2(g.membres[0]), (g) => g.membres[0].d];
  const out = [];
  const passe = (i0, i1, j0, j1, niveau) => {
    if (i0 >= i1 && j0 >= j1) return;
    if (niveau === cles.length) {
      // Dernière passe : par rang dans l'intervalle, le reste sans correspondant.
      const k = Math.min(i1 - i0, j1 - j0);
      for (let r = 0; r < k; r++) out.push([i0 + r, j0 + r]);
      for (let i = i0 + k; i < i1; i++) out.push([i, -1]);
      for (let j = j0 + k; j < j1; j++) out.push([-1, j]);
      return;
    }
    const f = cles[niveau];
    const ancres = plsV2(gm.slice(i0, i1).map(f), gp.slice(j0, j1).map(f)).map(([i, j]) => [i0 + i, j0 + j]);
    let pi = i0, pj = j0;
    for (const [i, j] of ancres) { passe(pi, i, pj, j, niveau + 1); out.push([i, j]); pi = i + 1; pj = j + 1; }
    passe(pi, i1, pj, j1, niveau + 1);
  };
  passe(0, gm.length, 0, gp.length, 0);
  return out;
}
// Huitième amendement du 17/12/2026 (défaut de l'outil relevé sur Réglages › Avancé : une ligne
// d'interrupteur de la maquette absente de la page n'était pas vue, ses voisines identiques comptant
// pour une seule) : quand une répétition fusionnée contient un interrupteur (span à role="img" du dessin
// ou role="switch" de la page, piste à border-radius:11px, un seul enfant, le bouton à border-radius:50%),
// chaque ligne est une fonction de la Station et non une donnée : un nombre de lignes différent entre la
// maquette et la page est une différence C1, rattachée au premier élément de la répétition de la
// maquette. Les autres répétitions (lignes de tableau, points de liste) ne changent pas.
function interrupteurV2(n) {
  return /^span\[(?:[^\]]* \| )?role=(?:img|switch)(?: \||\])/.test(n.d) && /(?:^|[\[;])border-radius:11px(?:;|\])/.test(n.d)
    && n.k.length === 1 && /^span\[(?:.*[\[;| ])?border-radius:50%(?:;|\])/.test(n.k[0].d);
}
function contientInterrupteurV2(n) { return interrupteurV2(n) || n.k.some(contientInterrupteurV2); }
function comparerArbresV2(m, p, diffs, paires, plus = []) {
  if (m.d !== p.d) {
    diffs.push({ c: 'C1', m: m.i, texte: `description « ${m.d.slice(0, 200)} » ≠ « ${p.d.slice(0, 200)} »` });
    if (m.d.split(/[.[]/)[0] !== p.d.split(/[.[]/)[0]) { plus.push(p.i); return; } // balises différentes : rien à apparier dessous
  }
  paires.push([m.i, p.i]);
  const gm = fusionnerV2(m.k, m.e), gp = fusionnerV2(p.k, p.e);
  for (const [jm, jp] of alignerV2(gm, gp)) {
    if (jp < 0) { diffs.push({ c: 'C1', m: gm[jm].membres[0].i, texte: `absent de la page : « ${gm[jm].membres[0].d.slice(0, 200)} »` }); continue; }
    if (jm < 0) {
      diffs.push({ c: 'C1', m: m.i, texte: `en plus dans la page, sous cet élément : « ${gp[jp].membres[0].d.slice(0, 200)} »` });
      for (const x of gp[jp].membres) plus.push(x.i);
      continue;
    }
    const a = gm[jm].membres, b = gp[jp].membres;
    if (a.length !== b.length && (contientInterrupteurV2(a[0]) || contientInterrupteurV2(b[0]))) {
      diffs.push({ c: 'C1', m: a[0].i, texte: `lignes d'interrupteur répétées : ${a.length} dans la maquette, ${b.length} dans la page (« ${a[0].d.slice(0, 120)} »)` });
    }
    if (cleV2(a[0]) !== cleV2(b[0])) { comparerArbresV2(a[0], b[0], diffs, paires, plus); continue; }
    const max = Math.max(a.length, b.length);
    const rang = (r, n) => (r === max - 1 ? n - 1 : Math.min(r, Math.max(n - 2, 0)));
    for (let r = 0; r < max; r++) comparerArbresV2(a[rang(r, a.length)], b[rang(r, b.length)], [], paires, plus);
  }
}

// C2 : styles calculés des éléments donnés (indices de window.__vigieV2.els).
function stylesV2({ idx, props, pseudos, propsPseudo }) {
  const els = window.__vigieV2.els;
  return idx.map((i) => {
    const cs = getComputedStyle(els[i]);
    const v = props.map((p) => cs.getPropertyValue(p));
    for (const ps of pseudos) { const c = getComputedStyle(els[i], ps); for (const p of propsPseudo) v.push(c.getPropertyValue(p)); }
    return v;
  });
}
// C2 : largeur calculée des commandes (button, input, select, textarea) et des icônes ; null pour les autres.
function largeursCommandesV2(idx) {
  const els = window.__vigieV2.els;
  return idx.map((i) => {
    const e = els[i];
    const icone = e.tagName.toLowerCase() === 'svg' && e.getAttribute('aria-hidden') === 'true' && /^[0-9.]+(px)?$/.test((e.getAttribute('width') || '').trim()) && parseFloat(e.getAttribute('width')) <= 24;
    return ['BUTTON', 'INPUT', 'SELECT', 'TEXTAREA'].includes(e.tagName) || icone ? e.getBoundingClientRect().width : null;
  });
}
// C5 : feuilles de style de la page (nom des fichiers liés, texte des éléments <style>).
function feuillesV2() {
  return {
    liens: [...document.querySelectorAll('link[rel~=stylesheet]')].map((l) => { try { return new URL(l.href).pathname.split('/').pop(); } catch (e) { return l.getAttribute('href'); } }),
    styles: [...document.querySelectorAll('style')].map((x) => x.textContent.trim()),
  };
}
// C3 : éléments mesurés de la maquette (.p et enfants directs de main), et boîtes.
function mesuresC3V2() {
  const { els, main, cible } = window.__vigieV2;
  if (cible) return []; // « cibles » : pas de position ni de largeur dans une cible
  return els.map((e, i) => ((e.classList && e.classList.contains('p')) || (main && e.parentElement === main) ? i : -1)).filter((i) => i >= 0);
}
function boitesV2(idx) {
  const els = window.__vigieV2.els;
  return idx.map((i) => { const r = els[i].getBoundingClientRect(); return [r.x, r.width]; });
}
// Défilement horizontal de la page, avec la partie ajoutée puis sans elle (rétablie ensuite).
function defilementV2() {
  const d = document.documentElement;
  const avec = d.scrollWidth > d.clientWidth;
  const h = window.__vigieV2.racines;
  const avant = h.map((e) => e.style.display);
  h.forEach((e) => { e.style.display = 'none'; });
  const sans = d.scrollWidth > d.clientWidth;
  h.forEach((e, k) => { e.style.display = avant[k]; });
  return { avec, sans, largeur: d.scrollWidth, fenetre: d.clientWidth };
}
// Chemin lisible d'un élément (pour écrire un écart) ; écarts (sélecteurs CSS de la maquette) qui
// couvrent chaque différence : l'élément de la différence correspond au sélecteur.
function rattacherV2({ diffs, ecarts }) {
  const els = window.__vigieV2.els;
  const chemin = (el) => {
    const p = [];
    for (let e = el; e && e.nodeType === 1; e = e.parentElement) {
      let s = e.tagName.toLowerCase();
      if (e.hasAttribute('data-lang')) { p.unshift('[data-lang]'); break; }
      const c = (e.getAttribute('class') || '').split(/\s+/).filter(Boolean).map((x) => '.' + CSS.escape(x)).join('');
      s += c;
      if (e.parentElement) s += `:nth-child(${[...e.parentElement.children].indexOf(e) + 1})`;
      p.unshift(s);
    }
    return p.join(' > ');
  };
  const invalides = [];
  const tropLarges = [];
  // Un écart désigne « l'élément » (protocole, C4) : un élément de la maquette ou ses répétitions. Un
  // sélecteur qui prend la page, le bloc de langue ou main (dont les différences « en plus » couvriraient
  // toute partie ajoutée hors du commentaire vigie:ajouts), ou à la fois un élément et un de ses
  // descendants (« main * », « div »…), couvrirait des parties entières de la page : refusé.
  const bloc = els[0];
  const main = window.__vigieV2.main;
  const correspond = ecarts.map((x, k) => {
    let pris;
    try { pris = [...document.querySelectorAll(x.selecteur)]; } catch (e) { invalides.push(k); return false; }
    const large = pris.some((e) => e.contains(bloc) || e === main || pris.some((f) => f !== e && e.contains(f)));
    if (large) { tropLarges.push(k); return false; }
    return true;
  });
  return {
    invalides,
    tropLarges,
    diffs: diffs.map((d) => {
      const el = d.m >= 0 ? els[d.m] : null;
      const couverts = el ? ecarts.map((x, k) => (correspond[k] && x.critere === d.c && el.matches(x.selecteur) ? k : -1)).filter((k) => k >= 0) : [];
      return { chemin: el ? chemin(el) : '(page entière)', couverts };
    }),
  };
}
// C5 : classes, attributs style et emplacement de la partie ajoutée.
function ajoutsV2({ plus, attributsCouleur }) {
  const { ajouts: ajoutes, els } = window.__vigieV2;
  const vus = new Set(ajoutes);
  const ajouts = ajoutes.map((e) => [e, 'ajout']);
  for (const i of plus) for (const e of [els[i], ...els[i].querySelectorAll('*')]) if (!vus.has(e)) { vus.add(e); ajouts.push([e, 'plus']); }
  const ETAT = new Set(['sc', 'sc-l', 'sc-r', 'cb', 'light', 'still']);
  const chemin = (e) => {
    const p = [];
    for (; e && e.tagName !== 'MAIN'; e = e.parentElement) p.unshift(e.tagName.toLowerCase() + (e.getAttribute('class') ? '.' + e.getAttribute('class').trim().split(/\s+/).join('.') : ''));
    return 'main > … > ' + p.join(' > ');
  };
  // Un élément <style> de la partie ajoutée : ses couleurs sont « écrites dans style » elles aussi.
  return ajouts.map(([e, sorte]) => ({ sorte, chemin: chemin(e), classes: (e.getAttribute('class') || '').split(/\s+/).filter((c) => c && !ETAT.has(c)),
    style: [e.getAttribute('style'), e.tagName === 'STYLE' ? e.textContent : null].filter((x) => x).join(';'),
    couleurs: attributsCouleur.filter((a) => e.hasAttribute(a)).map((a) => [a, e.getAttribute(a)]) }));
}

// Classes d'une feuille de style (noms de classe des sélecteurs, y compris dans @media et @container).
function classesCss(css) {
  const t = css.replace(/\/\*[\s\S]*?\*\//g, '').replace(/"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'/g, '""');
  const out = new Set();
  for (const m of t.matchAll(/([^{};]+)\{/g)) {
    for (const c of m[1].matchAll(/\.(-?[_a-zA-Z][_a-zA-Z0-9-]*)/g)) out.add(c[1]);
  }
  return out;
}
// Classes écrites dans les maquettes d'un dossier (attributs class des fichiers .html).
function classesMaquettes(dossier) {
  const out = new Set();
  for (const f of fs.readdirSync(dossier)) {
    if (!f.endsWith('.html')) continue;
    const t = fs.readFileSync(path.join(dossier, f), 'utf8');
    for (const m of t.matchAll(/\sclass\s*=\s*(?:"([^"]*)"|'([^']*)')/g)) for (const c of (m[1] ?? m[2]).split(/\s+/)) if (c) out.add(c);
  }
  return out;
}
// C5 : couleur écrite en dur dans un attribut style. Après avoir retiré les var(--…), il ne reste ni
// code (#…), ni fonction de couleur (rgb, hsl…), ni nom de couleur. « transparent » et
// « currentColor » sont permis (amendement du 16/12/2026), seuls ou dans color-mix() de variables.
const NOMS_COULEURS = new Set(('aliceblue antiquewhite aqua aquamarine azure beige bisque black blanchedalmond blue blueviolet brown burlywood '
  + 'cadetblue chartreuse chocolate coral cornflowerblue cornsilk crimson cyan darkblue darkcyan darkgoldenrod darkgray darkgreen darkgrey '
  + 'darkkhaki darkmagenta darkolivegreen darkorange darkorchid darkred darksalmon darkseagreen darkslateblue darkslategray darkslategrey '
  + 'darkturquoise darkviolet deeppink deepskyblue dimgray dimgrey dodgerblue firebrick floralwhite forestgreen fuchsia gainsboro ghostwhite '
  + 'gold goldenrod gray green greenyellow grey honeydew hotpink indianred indigo ivory khaki lavender lavenderblush lawngreen lemonchiffon '
  + 'lightblue lightcoral lightcyan lightgoldenrodyellow lightgray lightgreen lightgrey lightpink lightsalmon lightseagreen lightskyblue '
  + 'lightslategray lightslategrey lightsteelblue lightyellow lime limegreen linen magenta maroon mediumaquamarine mediumblue mediumorchid '
  + 'mediumpurple mediumseagreen mediumslateblue mediumspringgreen mediumturquoise mediumvioletred midnightblue mintcream mistyrose moccasin '
  + 'navajowhite navy oldlace olive olivedrab orange orangered orchid palegoldenrod palegreen paleturquoise palevioletred papayawhip '
  + 'peachpuff peru pink plum powderblue purple rebeccapurple red rosybrown royalblue saddlebrown salmon sandybrown seagreen seashell sienna '
  + 'silver skyblue slateblue slategray slategrey snow springgreen steelblue tan teal thistle tomato turquoise violet wheat white whitesmoke '
  + 'yellow yellowgreen '
  // couleurs système (CSS Color 4) : des noms de couleur aussi
  + 'accentcolor accentcolortext activetext buttonborder buttonface buttontext canvas canvastext field fieldtext graytext '
  + 'highlight highlighttext linktext mark marktext selecteditem selecteditemtext visitedtext').split(' '));
function couleursEnDur(style) {
  if (!style) return [];
  let s = style.replace(/"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'/g, '""');
  // remplace chaque var(--nom) par rien, et var(--nom, repli) par son repli, qui est examiné à son tour
  // (une couleur en dur cachée dans le repli reste une couleur en dur)
  for (let k = s.search(/\bvar\(/i); k >= 0; k = s.search(/\bvar\(/i)) {
    let prof = 0, j = k + 3, virgule = -1;
    for (; j < s.length; j++) {
      if (s[j] === '(') prof++;
      else if (s[j] === ')' && --prof === 0) break;
      else if (s[j] === ',' && prof === 1 && virgule < 0) virgule = j;
    }
    s = s.slice(0, k) + ' ' + (virgule >= 0 ? s.slice(virgule + 1, j) : '') + ' ' + s.slice(j + 1);
  }
  const out = [];
  for (const m of s.matchAll(/#[0-9a-fA-F]{3,8}\b/g)) out.push(m[0]);
  for (const m of s.matchAll(/\b(rgba?|hsla?|hwb|lab|lch|oklab|oklch|color|device-cmyk)\s*\(/gi)) out.push(m[0]);
  for (const m of s.matchAll(/[A-Za-z][A-Za-z-]*/g)) if (NOMS_COULEURS.has(m[0].toLowerCase())) out.push(m[0]);
  return out;
}
// C5 : valeur d'un attribut de couleur d'un svg (fill, stroke…) : seulement none, transparent,
// currentColor ou var(--nom[, repli]) dont le repli suit la même règle (deuxième amendement, lu au plus
// strict : ni color-mix(), ni url(#dégradé)).
function attributCouleurPermis(v) {
  const t = String(v).trim();
  if (/^(none|transparent|currentcolor)$/i.test(t)) return true;
  const m = /^var\(\s*--[A-Za-z0-9_-]+\s*(?:,([\s\S]*))?\)$/i.exec(t);
  if (!m) return false;
  return m[1] === undefined || attributCouleurPermis(m[1]);
}
// Écarts du jeu (C4) : {selecteur, critere, raison, decision}, tous écrits.
function lireEcarts(liste) {
  if (liste === undefined) return { ecarts: [], erreurs: [] };
  const erreurs = [];
  if (!Array.isArray(liste)) return { ecarts: [], erreurs: ['« ecarts » doit être une liste'] };
  liste.forEach((x, k) => {
    for (const ch of ['selecteur', 'critere', 'raison', 'decision']) {
      if (!x || typeof x[ch] !== 'string' || x[ch].trim() === '') erreurs.push(`écart ${k + 1} : champ « ${ch} » absent ou vide`);
    }
    if (x && !V2_CRITERES_ECARTS.includes(x.critere)) erreurs.push(`écart ${k + 1} : critère « ${x.critere} » (C1, C2 ou C3 seulement)`);
  });
  return { ecarts: liste, erreurs };
}

// Mesure de la version 2 d'une combinaison : maquette pm, page pr, déjà réglées et mesurées en version 1.
// « statuts » et « cibles » du jeu (amendement de l'outil, 16/12 soir), vérifiés comme dans l'outil du hub.
function lireEtat(jeu) {
  const erreurs = [];
  const statuts = jeu.statuts === undefined ? {} : jeu.statuts;
  if (!statuts || typeof statuts !== 'object' || Array.isArray(statuts)) erreurs.push('« statuts » doit être un objet {chemin: code}');
  else for (const [k, v] of Object.entries(statuts)) {
    if (!Number.isInteger(v) || v < 100 || v > 599) erreurs.push(`statut de « ${k} » : code HTTP attendu`);
    if (!jeu.api || !Object.prototype.hasOwnProperty.call(jeu.api, k)) erreurs.push(`statut de « ${k} » : chemin absent de « api »`);
  }
  // « actions » (amendement de l'outil, 17/12), vérifiées comme dans l'outil du hub.
  const actions = jeu.actions === undefined ? [] : jeu.actions;
  if (!Array.isArray(actions)) erreurs.push('« actions » doit être une liste');
  else actions.forEach((x, k) => {
    const cles = x && typeof x === 'object' ? Object.keys(x) : [];
    const sorte = cles.filter((c) => ['remplir', 'cliquer', 'touche', 'attendre'].includes(c));
    if (sorte.length !== 1 || cles.some((c) => !['remplir', 'cliquer', 'touche', 'attendre', 'texte'].includes(c))
      || typeof x[sorte[0]] !== 'string' || (sorte[0] === 'remplir') !== (typeof x.texte === 'string')) erreurs.push(`action ${k + 1} : une seule de remplir (avec texte), cliquer, touche, attendre`);
  });
  let cibles = jeu.cibles === undefined ? null : jeu.cibles;
  if (cibles !== null) {
    if (!Array.isArray(cibles) || !cibles.length) { erreurs.push('« cibles » : liste non vide'); cibles = null; }
    else cibles.forEach((x, k) => {
      for (const ch of ['nom', 'maquette', 'page']) if (!x || typeof x[ch] !== 'string' || !x[ch].trim()) erreurs.push(`cible ${k + 1} : champ « ${ch} » absent ou vide`);
    });
  }
  return { statuts: statuts && typeof statuts === 'object' && !Array.isArray(statuts) ? statuts : {}, actions: Array.isArray(actions) ? actions : [], cibles, erreurs };
}

// « cibles » : version 2 mesurée cible par cible ; différences réunies (chemin préfixé du nom de la cible),
// manquements C5 de la page (feuille de style, défilement) comptés une fois.
async function mesurerCibles(pm, pr, L, ecarts, css, cssMaq, maqClasses, feuille, cibles) {
  const tout = { diffs: [], c5: [], invalides: [], tropLarges: [], elements_maquette: 0 };
  for (let k = 0; k < cibles.length; k++) {
    const m = await mesurerV2(pm, pr, L, ecarts, css, cssMaq, maqClasses, false, feuille, cibles[k], k === 0);
    for (const d of m.diffs) { d.chemin = `[cible ${cibles[k].nom}] ${d.chemin}`; tout.diffs.push(d); }
    for (const t of m.c5) if (!tout.c5.includes(t)) tout.c5.push(t);
    for (const i of m.invalides) if (!tout.invalides.includes(i)) tout.invalides.push(i);
    for (const i of m.tropLarges) if (!tout.tropLarges.includes(i)) tout.tropLarges.push(i);
    tout.elements_maquette += m.elements_maquette;
  }
  // Une différence de page entière (défilement, éléments hors du bloc de langue) n'est rendue qu'une fois.
  const vues = new Set();
  tout.diffs = tout.diffs.filter((d) => { if (d.m >= 0) return true; const c = d.c + d.texte; if (vues.has(c)) return false; vues.add(c); return true; });
  return tout;
}

async function mesurerV2(pm, pr, L, ecarts, cssTexte, cssMaquette, maqClasses, hautPermis, feuille, cible = null, hors = true) {
  const cssPage = cssTexte === null ? null : classesCss(cssTexte);
  const opts = { ATTRIBUTS: V2_ATTRIBUTS, TAILLES: V2_TAILLES, ICONE: V2_ICONE_LARGEUR, MARQUE: V2_MARQUE,
    MARQUE_HAUT: V2_MARQUE_HAUT, MARQUE_HAUT_FIN: V2_MARQUE_HAUT_FIN };
  let dm = await pm.evaluate(decrireV2, { ...opts, HAUT_PERMIS: false, CIBLE: cible ? cible.maquette : null });
  let dp = await pr.evaluate(decrireV2, { ...opts, HAUT_PERMIS: hautPermis, CIBLE: cible ? cible.page : null });
  const diffs = [];
  const c5 = [];
  const paires = [];
  const plus = [];
  if (dm && dm.absente) { diffs.push({ c: 'C1', m: -1, texte: `cible « ${cible.nom || cible.maquette} » introuvable dans la maquette (${cible.maquette})` }); dm = null; }
  if (dp && dp.absente) { diffs.push({ c: 'C1', m: -1, texte: `cible « ${cible.nom || cible.page} » introuvable dans la page (${cible.page})` }); dp = null; }
  if (!dm || !dp) { if (!diffs.length) diffs.push({ c: 'C1', m: -1, texte: 'bloc de langue introuvable' }); }
  else {
    comparerArbresV2(dm.arbre, dp.arbre, diffs, paires, plus);
    if (hors && dm.hors.join(' ') !== dp.hors.join(' ')) {
      diffs.push({ c: 'C1', m: -1, texte: `éléments affichés hors du bloc de langue : « ${dm.hors.join(' ').slice(0, 120)} » ≠ « ${dp.hors.join(' ').slice(0, 120)} »` });
    }
  }
  if (dm && dp) {
    // « cibles » : le temps de C2, la cible de la page prend la largeur de celle de la maquette (la colonne
    // où la page range le bloc n'est pas son design ; marges « auto » et pistes de grille sont calculées en
    // px d'après cette largeur). Rétablie juste après.
    if (cible) {
      const w = await pm.evaluate(() => window.__vigieV2.els[0].getBoundingClientRect().width);
      await pr.evaluate((l) => {
        const e = window.__vigieV2.els[0];
        e.__vigieStyle = e.getAttribute('style');
        for (const [k, v] of [['box-sizing', 'border-box'], ['width', l + 'px'], ['min-width', '0'], ['max-width', 'none']]) e.style.setProperty(k, v, 'important');
      }, w);
    }
    // C2
    const opt = { props: V2_STYLES, pseudos: V2_PSEUDOS, propsPseudo: V2_STYLES_PSEUDO };
    const sm = await pm.evaluate(stylesV2, { idx: paires.map((x) => x[0]), ...opt });
    const sp = await pr.evaluate(stylesV2, { idx: paires.map((x) => x[1]), ...opt });
    const noms = [...V2_STYLES, ...V2_PSEUDOS.flatMap((ps) => V2_STYLES_PSEUDO.map((p) => ps + ' ' + p))];
    const vus = new Set();
    paires.forEach(([mi], k) => {
      noms.forEach((prop, j) => {
        if (sm[k][j] === sp[k][j]) return;
        const cle = mi + ' ' + prop + ' ' + sp[k][j];
        if (vus.has(cle)) return; // même écart d'un élément répété de la page
        vus.add(cle);
        diffs.push({ c: 'C2', m: mi, texte: `${prop} : « ${sm[k][j]} » ≠ « ${sp[k][j]} »` });
      });
    });
    const lm = await pm.evaluate(largeursCommandesV2, paires.map((x) => x[0]));
    const lp = await pr.evaluate(largeursCommandesV2, paires.map((x) => x[1]));
    const vusL = new Set();
    paires.forEach(([mi], k) => {
      if (lm[k] === null || lp[k] === null || Math.abs(lm[k] - lp[k]) <= V2_ECART_LARGEUR_COMMANDE) return;
      const cle = mi + ' ' + lp[k].toFixed(1);
      if (vusL.has(cle)) return;
      vusL.add(cle);
      diffs.push({ c: 'C2', m: mi, texte: `largeur de la commande : « ${lm[k].toFixed(1)} px » ≠ « ${lp[k].toFixed(1)} px »` });
    });
    if (cible) {
      await pr.evaluate(() => {
        const e = window.__vigieV2.els[0];
        if (e.__vigieStyle === null) e.removeAttribute('style'); else e.setAttribute('style', e.__vigieStyle);
      });
    }
    // C3
    const mesures = new Set(await pm.evaluate(mesuresC3V2));
    const p3 = paires.filter(([mi]) => mesures.has(mi));
    const bm = await pm.evaluate(boitesV2, p3.map((x) => x[0]));
    const bp = await pr.evaluate(boitesV2, p3.map((x) => x[1]));
    p3.forEach(([mi], k) => {
      const dx = Math.abs(bm[k][0] - bp[k][0]), dw = Math.abs(bm[k][1] - bp[k][1]);
      if (dx > V2_ECART_POSITION || dw > V2_ECART_POSITION) {
        diffs.push({ c: 'C3', m: mi, texte: `x ${bm[k][0].toFixed(1)} ≠ ${bp[k][0].toFixed(1)}, largeur ${bm[k][1].toFixed(1)} ≠ ${bp[k][1].toFixed(1)}` });
      }
    });
    // C5 (partie ajoutée)
    if (dp.marques > 1) c5.push(`${dp.marques} commentaires <!-- ${V2_MARQUE} --> (un seul par page)`);
    if (!dp.marquePlacee) c5.push(`commentaire <!-- ${V2_MARQUE} --> hors de main ou pas enfant direct de main`);
    c5.push(...dp.haut);
    // Feuilles de style : aucune autre que celles de la maquette (fichiers liés comparés par leur nom,
    // éléments <style> par leur texte), partie ajoutée comprise (deuxième amendement).
    const fm = await pm.evaluate(feuillesV2), fp = await pr.evaluate(feuillesV2);
    for (const l of fp.liens) if (!fm.liens.includes(l)) c5.push(`feuille de style « ${l} » absente de la maquette`);
    for (const t of fp.styles) if (!fm.styles.includes(t)) c5.push(`élément <style> absent de la maquette (« ${t.slice(0, 60)} »)`);
    // Contenu de hub.css (troisième amendement).
    c5.push(...controlerHubCss(cssTexte, cssMaquette).map((x) => x.replace(/hub\.css/g, feuille)));
    // Partie ajoutée, et ce qui est en plus sous un élément de la maquette (C4, deuxième amendement).
    if (dp.ajouts || plus.length) {
      if (!cssPage) c5.push(`feuille ${feuille} introuvable dans la page`);
      for (const x of await pr.evaluate(ajoutsV2, { plus, attributsCouleur: V2_ATTRIBUTS_COULEUR })) {
        const ch = (x.sorte === 'plus' ? '(en plus sous un élément de la maquette) ' : '') + x.chemin;
        for (const c of x.classes) {
          if (!cssPage || !cssPage.has(c)) c5.push(`${ch} : classe « ${c} » absente de ${feuille}`);
          if (!maqClasses.has(c)) c5.push(`${ch} : classe « ${c} » absente des maquettes`);
        }
        for (const v of couleursEnDur(x.style)) c5.push(`${ch} : couleur en dur « ${v} » dans style (var(--…) seulement)`);
        for (const [at, v] of x.couleurs) if (!attributCouleurPermis(v)) c5.push(`${ch} : couleur en dur « ${at}="${v}" » (var(--…), currentColor, transparent ou none seulement)`);
      }
    }
    // Défilement horizontal à 360 px : C3 pour la partie maquette (sans la partie ajoutée), C5 avec elle.
    if (L.w === V2_LARGEUR_SANS_DEFILEMENT) {
      const df = await pr.evaluate(defilementV2);
      if (df.sans) diffs.push({ c: 'C3', m: -1, texte: `défilement horizontal de la page (${df.largeur} px pour ${df.fenetre} px)` });
      if (dp.ajouts && df.avec) c5.push(`défilement horizontal de la page avec la partie ajoutée (${df.largeur} px pour ${df.fenetre} px)`);
    }
  }
  // C4 : rattachement des différences aux écarts listés.
  let invalides = [];
  let tropLarges = [];
  if (dm) {
    const r = await pm.evaluate(rattacherV2, { diffs: diffs.map((d) => ({ c: d.c, m: d.m })), ecarts });
    invalides = r.invalides;
    tropLarges = r.tropLarges;
    r.diffs.forEach((x, k) => { diffs[k].chemin = x.chemin; diffs[k].couverts = x.couverts; });
  } else diffs.forEach((d) => { d.chemin = '(page entière)'; d.couverts = []; });
  return { diffs, c5, invalides, tropLarges, elements_maquette: dm ? paires.length : 0 };
}

// C5 : texte de la feuille hub.css liée par une page (lue à son adresse : 127.0.0.1 ou fichier local).
async function lireHubCss(ctx, pr, feuille) {
  const href = await pr.evaluate((nom) => { const l = [...document.querySelectorAll('link[rel=stylesheet]')].find((x) => new URL(x.href).pathname.endsWith('/' + nom)); return l ? l.href : null; }, feuille);
  if (!href) return null;
  const u = new URL(href);
  if (u.protocol === 'file:') return fs.readFileSync(decodeURIComponent(u.pathname), 'utf8');
  if (u.hostname !== '127.0.0.1') return null;
  const rep = await ctx.request.get(href);
  return rep.ok() ? rep.text() : null;
}

// C5, contenu de la feuille (troisième amendement du 16/12/2026) : le hub.css de la page est celui des
// maquettes à trois choses près : adresses url(…) des @font-face, commentaire d'en-tête, bloc final qui
// commence par la ligne « /* vigie:ajouts */ » et ne contient que des règles dont chaque déclaration est
// « cursor » (aucun @, rien d'autre). Rend la liste des manquements (vide si la feuille est permise).
const V2_MARQUE_CSS = '/* vigie:ajouts */';
function normaliserHubCss(t) {
  const lignes = t.replace(/\r\n/g, '\n').split('\n');
  // Commentaire d'en-tête : lignes du début faites seulement de commentaires (voir le compte rendu :
  // la feuille du hub C garde la ligne SPDX et change la ligne suivante, qui décrit le fichier).
  let k = 0;
  while (k < lignes.length && /^\s*(\/\*[\s\S]*?\*\/\s*)+$/.test(lignes[k])) k++;
  return lignes.slice(k).join('\n')
    .replace(/@font-face\s*\{[^{}]*\}/g, (f) => f.replace(/url\((?:"[^"]*"|'[^']*'|[^)]*)\)/g, 'url()'))
    .replace(/\s+$/, '');
}
function controlerHubCss(page, maquette) {
  if (page === null) return ['feuille hub.css de la page introuvable'];
  if (maquette === null) return ['feuille hub.css de la maquette introuvable'];
  const lignes = page.replace(/\r\n/g, '\n').split('\n');
  const k = lignes.findIndex((l) => l.trim() === V2_MARQUE_CSS);
  const avant = k < 0 ? page : lignes.slice(0, k).join('\n');
  const bloc = k < 0 ? '' : lignes.slice(k + 1).join('\n');
  const out = [];
  if (normaliserHubCss(avant) !== normaliserHubCss(maquette)) {
    const a = normaliserHubCss(avant), b = normaliserHubCss(maquette);
    let i = 0;
    while (i < a.length && a[i] === b[i]) i++;
    out.push(`hub.css différente de celle des maquettes hors du bloc ${V2_MARQUE_CSS} (au caractère ${i} : « ${a.slice(i, i + 60)} » ≠ « ${b.slice(i, i + 60)} »)`);
  }
  // Bloc final : commentaires retirés, puis seulement « sélecteur { cursor: … ; … } ».
  let reste = bloc.replace(/\/\*[\s\S]*?\*\//g, ' ');
  if (/@/.test(reste)) out.push(`bloc ${V2_MARQUE_CSS} de hub.css : « @ » interdit (média, import, police…)`);
  reste = reste.replace(/([^{}]+)\{([^{}]*)\}/g, (r, sel, decl) => {
    for (const d of decl.split(';').map((x) => x.trim()).filter((x) => x)) {
      const prop = d.slice(0, d.indexOf(':') < 0 ? d.length : d.indexOf(':')).trim().toLowerCase();
      if (prop !== 'cursor') out.push(`bloc ${V2_MARQUE_CSS} de hub.css : déclaration « ${d.slice(0, 60)} » (cursor seulement)`);
    }
    return ' ';
  });
  if (reste.trim() !== '') out.push(`bloc ${V2_MARQUE_CSS} de hub.css : texte qui n'est pas une règle « ${reste.trim().slice(0, 60)} »`);
  return out;
}

(async () => {
  const a = args();
  if (!a) {
    console.error('usage : node scripts/vigie-comparer.cjs --maquette F.html --page URL [--telephone F.html] [--donnees J.json] [--sortie R.json] [--captures DOSSIER] [--maquettes DOSSIER] [--feuille NOM.css] [--publiques] [--v1]');
    process.exit(2);
  }
  const jeu = a.donnees ? JSON.parse(fs.readFileSync(a.donnees, 'utf8')) : {};
  // Feuille contrôlée en C5 : « publiques.css » pour les pages publiques (huitième amendement du hub),
  // « hub.css » sinon, sauf --feuille (septième amendement, pages de la Station).
  const feuille = a.feuille || (a.publiques ? 'publiques.css' : 'hub.css');
  if (a.publiques && feuille !== 'publiques.css') { console.error('--publiques : la feuille est publiques.css'); process.exit(2); }
  if (!/^[A-Za-z0-9_-]+\.css$/.test(feuille)) { console.error('--feuille : nom de fichier .css attendu'); process.exit(2); }
  const muet = jeu.muet === undefined ? null : jeu.muet;
  if (muet !== null && !(Number.isInteger(muet) && muet > 0 && muet <= 600000)) { console.error('jeu : « muet » doit être un nombre entier de millisecondes (1 à 600000)'); process.exit(2); }
  const donnees = jeu.api || null;
  const nomsPropres = jeu.noms_propres || {};
  // Version 2 : écarts listés du jeu (C4), classes des maquettes du dossier de référence (C5).
  const { ecarts, erreurs: erreursEcarts } = lireEcarts(jeu.ecarts);
  // « statuts » et « cibles » (amendement de l'outil, 16/12 soir).
  const { statuts, actions, cibles, erreurs: erreursEtat } = lireEtat(jeu);
  if (erreursEtat.length) {
    for (const e of erreursEtat) console.error('jeu : ' + e);
    process.exit(2);
  }
  if (a.v2 && erreursEcarts.length) {
    for (const e of erreursEcarts) console.error('jeu : ' + e);
    process.exit(2);
  }
  // Bloc haut permis selon le nom de fichier de la vraie page (quatrième amendement).
  const hautPermis = !a.publiques && V2_PAGES_HAUT.includes(new URL(a.page).pathname.split('/').pop());
  const combinaisons = LARGEURS.length * (a.publiques ? THEMES_PUBLIQUES : THEMES).length * LANGUES.length;
  const maqClasses = a.v2 ? classesMaquettes(a.maquettes || path.dirname(path.resolve(a.maquette))) : null;
  const ecartsProduits = ecarts.map(() => 0);
  let conformeV1 = true;
  const maqUrl = (f) => 'file://' + path.resolve(f);
  const navigateur = await chromium.launch(OPTIONS_NAVIGATEUR);
  const resultats = [];
  let conforme = true;
  try {
    for (const L of LARGEURS) {
      const maquetteFr = L.n === 'telephone' && a.telephone ? a.telephone : a.maquette;
      for (const theme of (a.publiques ? THEMES_PUBLIQUES : THEMES)) {
        for (const langue of LANGUES) {
          // Pages publiques (huitième amendement) : une maquette par langue, la langue dans l'adresse.
          const maquette = a.publiques && langue === 'en' ? maquetteFr.replace(/\.html$/, '.en.html') : maquetteFr;
          // (Page en fichier local, pour les essais de l'outil : l'anglaise est <page>.en.html, comme la maquette.)
          const adresse = !a.publiques ? a.page : (() => {
            const u = new URL(a.page);
            if (u.protocol === 'file:') { if (langue === 'en') u.pathname = u.pathname.replace(/\.html$/, '.en.html'); return u.href; }
            u.searchParams.set('lang', langue);
            return u.href;
          })();
          const ctx = await navigateur.newContext({ viewport: { width: L.w, height: 900 }, deviceScaleFactor: 1, reducedMotion: 'reduce', locale: 'fr-FR', timezoneId: 'Europe/Paris',
            ...(a.publiques ? { colorScheme: theme.schema } : {}) });
          try {
            await figerHorloge(ctx);
            await reglerAvant(ctx, theme, langue);
            const pm = await ouvrir(ctx, maqUrl(maquette), null);
            if (a.publiques) {
              // Seul le <span> « Maquette : … » du pied est retiré (le reste du pied est une vraie partie).
              await pm.evaluate((re) => { const r = new RegExp(re); document.querySelectorAll('footer.pf > span').forEach((s) => { if (r.test(s.textContent)) s.remove(); }); }, PIED_MAQUETTE.source);
              await reglerPubliques(pm, langue);
            } else {
              await verifierAffichage(pm, theme, langue, 'maquette');
            }
            // Noms propres et données de personnes fictives (protocole, amendement du 16/12/2026) : dans la
            // langue mesurée, textes et attributs aria-label, title, alt.
            if (Object.keys(nomsPropres).length) {
              await pm.evaluate(({ noms, langue }) => {
                const bloc = document.querySelector('[data-lang=' + langue + ']');
                const echap = (s) => s.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
                const remp = (s) => {
                  for (const [de, vers] of Object.entries(noms)) {
                    s = s.replace(new RegExp('(^|[^\\p{L}\\p{N}])' + echap(de) + '(?=$|[^\\p{L}\\p{N}])', 'gu'), (m, p1) => p1 + vers);
                  }
                  return s;
                };
                const w = document.createTreeWalker(bloc, NodeFilter.SHOW_TEXT);
                for (let n = w.nextNode(); n; n = w.nextNode()) n.nodeValue = remp(n.nodeValue);
                for (const el of bloc.querySelectorAll('[aria-label],[title],[alt]')) {
                  for (const at of ['aria-label', 'title', 'alt']) if (el.hasAttribute(at)) el.setAttribute(at, remp(el.getAttribute(at)));
                }
              }, { noms: nomsPropres, langue });
            }
            // Maquette téléphone : onglets reliés aux autres maquettes téléphone (protocole, 2e amendement
            // du 16/12/2026) ; la vraie page n'a qu'une adresse par page.
            if (L.n === 'telephone') {
              await pm.evaluate(() => document.querySelectorAll('[href^="telephone-"]').forEach((a) => a.setAttribute('href', a.getAttribute('href').slice(10))));
            }
            // Pied « Maquette : toutes les valeurs sont fictives » : absent de la vraie page, masqué ici.
            await pm.evaluate(() => document.querySelectorAll('footer').forEach((f) => { if (/Maquette :|Mock-up:|Mockup:/.test(f.textContent)) f.style.display = 'none'; }));
            const hm = await pm.evaluate(extraire);
            // caret « initial » : par défaut, Playwright cache le curseur des champs en posant un style en ligne
            // (« caret-color: transparent »), puis le retire en laissant un attribut style vide sur chaque
            // <input> : la description d'un champ dépendait alors de l'instant où la page refait son rendu
            // (essai « capture sans toucher au balisage »). Aucun champ n'a le focus : rien ne change à l'image.
            const im = await pm.screenshot({ fullPage: true, caret: 'initial' });
            const etatPage = { muet: false, statuts };
            const pr = await ouvrir(ctx, adresse, donnees, etatPage);
            // « actions » (amendement de l'outil, 17/12) : sur la page seulement, avant « muet ».
            if (actions.length) await agir(pr, actions);
            if (muet !== null) {
              // État « injoignable » : la Station ne répond plus ; les relectures de la page se font.
              etatPage.muet = true;
              await pr.clock.runFor(muet);
              await pr.waitForTimeout(300);
            }
            if (a.publiques) await reglerPubliques(pr, langue);
            else await verifierAffichage(pr, theme, langue, 'page');
            const hr = await pr.evaluate(extraire);
            const ir = await pr.screenshot({ fullPage: true, caret: 'initial' });
            const diffs = [];
            if (!hm || !hr) diffs.push('bloc de langue introuvable');
            else differences(hm, hr, '', diffs);
            // Comparaison dans une page vide : la vraie page peut refuser les images « data: » (politique).
            const neutre = await ctx.newPage();
            const img = await comparerImages(neutre, im, ir);
            await neutre.close();
            const part = img.total ? img.diff / img.total : 1;
            const ok = diffs.length === 0 && part <= SEUIL_PIXELS && Math.abs(img.ha - img.hb) <= ECART_HAUTEUR;
            if (!ok) conformeV1 = false;
            const r = { largeur: L.n, theme: theme.n, langue, conforme: ok, elements_maquette: hm ? compter(hm) : 0,
              differences_html: diffs, pixels_differents: img.diff, part_pixels: part, hauteur_maquette: img.ha, hauteur_page: img.hb };
            resultats.push(r);
            const v1 = `HTML ${diffs.length ? diffs.length + ' différence(s)' : 'identique'} (${r.elements_maquette} éléments), pixels ${(part * 100).toFixed(3)} %, hauteurs ${img.ha}/${img.hb}`;
            if (!a.v2) {
              if (!ok) conforme = false;
              console.log(`${ok ? 'ok   ' : 'ÉCART'} ${L.n} ${theme.n} ${langue} : ${v1}`);
              for (const d of diffs.slice(0, 3)) console.log('        ' + d);
            } else {
              // Version 2 : la version 1 ci-dessus est rendue pour information seulement.
              // Pointeur hors du contenu : un survol (:hover) n'est pas du design, et il tomberait sur des
              // lignes différentes des deux côtés.
              for (const x of [pm, pr]) await x.mouse.move(0, 0);
              await pr.waitForTimeout(300);
              const css = await lireHubCss(ctx, pr, feuille);
              const cssMaq = await lireHubCss(ctx, pm, feuille);
              const m2 = cibles ? await mesurerCibles(pm, pr, L, ecarts, css, cssMaq, maqClasses, feuille, cibles)
                : await mesurerV2(pm, pr, L, ecarts, css, cssMaq, maqClasses, hautPermis, feuille);
              const listes = m2.diffs.filter((d) => d.couverts.length);
              const nonListes = m2.diffs.filter((d) => !d.couverts.length);
              for (const d of listes) for (const k of d.couverts) ecartsProduits[k]++;
              const invalides = [...m2.invalides.map((k) => `écart ${k + 1} : sélecteur invalide « ${ecarts[k].selecteur} »`),
                ...m2.tropLarges.map((k) => `écart ${k + 1} : sélecteur trop large « ${ecarts[k].selecteur} » (page, bloc de langue, main, ou un élément avec ses descendants)`)];
              const ok2 = nonListes.length === 0 && m2.c5.length === 0 && invalides.length === 0;
              if (!ok2) conforme = false;
              const compte = (c, t) => t.filter((d) => d.c === c).length;
              const garder = (t) => t.slice(0, 200).map((d) => ({ critere: d.c, element: d.chemin, difference: d.texte, ecarts: d.couverts.map((k) => k + 1) }));
              r.v2 = { conforme: ok2, paires: m2.elements_maquette,
                C1: { non_listees: compte('C1', nonListes), listees: compte('C1', listes) },
                C2: { non_listees: compte('C2', nonListes), listees: compte('C2', listes) },
                C3: { non_listees: compte('C3', nonListes), listees: compte('C3', listes) },
                C5: m2.c5, selecteurs_invalides: invalides,
                differences_non_listees: garder(nonListes), differences_listees: garder(listes) };
              r.conforme_v1 = ok;
              delete r.conforme;
              const n = (c) => `${c} ${r.v2[c].non_listees}${r.v2[c].listees ? ' (+' + r.v2[c].listees + ' listée(s))' : ''}`;
              console.log(`${ok2 ? 'ok   ' : 'ÉCART'} ${L.n} ${theme.n} ${langue} : ${n('C1')}, ${n('C2')}, ${n('C3')}, C5 ${m2.c5.length} ; pour information (v1) : ${v1}`);
              for (const d of nonListes.slice(0, 4)) console.log(`        ${d.c} ${d.chemin} : ${d.texte}`);
              for (const d of listes.slice(0, 2)) console.log(`        (listé, écart ${d.couverts.map((k) => k + 1).join(', ')}) ${d.c} ${d.chemin} : ${d.texte}`);
              for (const t of [...m2.c5, ...invalides].slice(0, 4)) console.log('        C5 ' + t);
            }
            if (a.captures) {
              fs.mkdirSync(a.captures, { recursive: true });
              fs.writeFileSync(path.join(a.captures, `${L.n}-${theme.n}-${langue}-maquette.png`), im);
              fs.writeFileSync(path.join(a.captures, `${L.n}-${theme.n}-${langue}-page.png`), ir);
            }
          } finally {
            await ctx.close();
          }
        }
      }
    }
  } finally {
    await navigateur.close();
  }
  if (a.v2) {
    // C4 : un écart listé qui ne se produit dans aucune combinaison est signalé, pour être retiré.
    const aRetirer = ecarts.map((x, k) => ({ ecart: k + 1, ...x })).filter((x, k) => ecartsProduits[k] === 0);
    for (const x of aRetirer) console.log(`écart listé qui ne se produit plus (à retirer) : ${x.ecart} ${x.critere} « ${x.selecteur} »`);
    if (a.sortie) {
      fs.writeFileSync(a.sortie, JSON.stringify({ version: 2, conforme, conforme_v1: conformeV1,
        ecarts: ecarts.map((x, k) => ({ ecart: k + 1, ...x, differences_couvertes: ecartsProduits[k] })),
        ecarts_a_retirer: aRetirer, resultats }, null, 1) + '\n');
    }
    console.log((conforme ? `page conforme à sa maquette, version 2 (${combinaisons} combinaisons)` : 'page NON conforme à sa maquette, version 2')
      + (conformeV1 ? ' ; conforme aussi à la version 1' : ''));
    process.exit(conforme ? 0 : 1);
  }
  if (a.sortie) fs.writeFileSync(a.sortie, JSON.stringify({ conforme, resultats }, null, 1) + '\n');
  console.log(conforme ? `page conforme à sa maquette (${combinaisons} combinaisons)` : 'page NON conforme à sa maquette');
  process.exit(conforme ? 0 : 1);
})().catch((e) => {
  // Erreur de l'outil (navigateur, horloge, affichage non montré) : code 3, jamais lue comme « non conforme ».
  console.error(e && e.codeSortie ? e.message : e);
  process.exit(3);
});

// SPDX-License-Identifier: AGPL-3.0-or-later
// Carte « position de la base » : la limite de PRIDE à côté de son accord, et les écarts mesurés par le hub
// (contrat 24, « measured ») sans jamais dire « d'accord ». Page servie par la Station du banc ; seule la
// réponse de /api/position/calcul est retouchée dans Chromium, rien n'est écrit.
'use strict';
const assert = require('node:assert/strict');
let chromium;
try { ({ chromium } = require('playwright')); } catch { ({ chromium } = require('playwright-core')); }
const base = process.argv[process.argv.indexOf('--station') + 1];
assert.match(base, /^http:\/\/127\.0\.0\.1:\d+$/);

const XYZ = [4231162.779, -332746.923, 4745130.681];
const LLH = [48.380409, -4.496586, 65.821];
const resultat = { id: 'essai-1', jour: '2026-12-30', antenne: 'TRM57971.00', radome: '', hauteur_m: 2.043, point: 'arp',
  verdict: 'ok', raisons: [], mesures_n: {}, repere: 'ETRF2000 (RGF93 v2b)', epoch_year: 2026.99, systems: 'GPS + Galileo',
  itrf2020: { arp: XYZ, arp_llh: LLH }, etrf2000: { arp: XYZ, arp_llh: LLH } };
const ACCORD = { etat: 'accord', plat_m: 0.004, haut_m: 0.006 }, ABSENT = { etat: 'absent', plat_m: null, haut_m: null };
const MESURE = { computation_id: 'essai-1', check: 'measured', reason: null, neighbours_used: 2, horizontal_m: 0.006, up_m: -0.011 };
const fiche = (o) => Object.assign({ gere: true, niveau: 2, indisponible: '', etape: 'pret', id: 'essai-1', pipeline: 'toit',
  jour: '2026-12-30', resultat, resultat_final: null, controle: ACCORD, controle_final: ABSENT, raison: '', raison_texte: null,
  jugement: null, applique: null, envoi: null, surveillance: null, hub: false }, o);
const envoyee = (controle) => fiche({ applique: { id: 'essai-1', final: false, date_ms: 1798700000000, avant: false }, hub: true,
  envoi: { hub_ancien: false, applique: { etat: 'envoye', code: '', id: 'essai-1' }, suivi: null, controle } });

const TEXTE = {
  fr: { limite: "PRIDE ne voit pas une erreur de modèle ou de hauteur d'antenne : vérifiez-les avant d'appliquer.",
    appliquer: 'Appliquer cette position', verifiee: 'Vérifiée par PRIDE', voisines: /Comparaison avec les bases voisines.*0,6 cm.*1,1 cm.*\(2 bases voisines\)/, comparaison: 'bases voisines,', accord: /d'accord/i },
  en: { limite: 'PRIDE cannot detect a wrong antenna model or height: check them before applying.',
    appliquer: 'Apply this position', verifiee: 'Checked by PRIDE', voisines: /Comparison with neighbouring bases.*0\.6 cm.*1\.1 cm.*\(2 neighbouring bases\)/, comparaison: 'neighbouring bases,', accord: /agree/i },
};

async function verifier(nav, lg, largeur) {
  const ctx = await nav.newContext({ viewport: { width: largeur, height: 900 }, locale: lg });
  await ctx.addInitScript((l) => { try { localStorage.setItem('rtkc.lang', l); } catch {} }, lg);
  const p = await ctx.newPage(), erreurs = [], t = TEXTE[lg];
  p.setDefaultTimeout(8000);
  p.on('pageerror', (e) => erreurs.push(e.message));
  let voulu = null;
  await p.route('**/api/position/calcul', async (route) => {
    const r = await route.fetch(), j = await r.json();
    await route.fulfill({ response: r, json: Object.assign(j, voulu) });
  });
  const montrer = async (x) => {
    voulu = x;
    await p.goto(base + '/vigie/reglages.html');
    const titre = p.locator(`[data-lang="${lg}"] main`).getByText(x.applique && x.applique.id === x.id ? /Position appliquée le|Position applied on/ : t.appliquer).first();
    await titre.waitFor();
    assert.ok(await p.evaluate(() => document.documentElement.scrollWidth <= innerWidth + 1), 'aucun débordement');
    return (await p.locator(`[data-lang="${lg}"] main`).innerText()).replace(/[\u00a0\u202f]/g, ' ');
  };

  let texte = await montrer(fiche({}));
  assert.ok(texte.includes(t.limite), `${lg} : la limite de PRIDE à côté de son accord`);
  assert.ok(texte.indexOf(t.limite) < texte.indexOf(t.appliquer), `${lg} : dite avant « ${t.appliquer} »`);
  texte = await montrer(fiche({ applique: { id: 'essai-0', final: false, date_ms: 1798600000000, avant: true } }));
  assert.ok(texte.includes(t.limite), `${lg} : un calcul précédent appliqué ne retire pas la phrase du nouveau`);
  texte = await montrer(fiche({ controle: ABSENT }));
  assert.ok(!texte.includes(t.limite), `${lg} : sans accord, pas de phrase sur PRIDE`);

  // « Vérifiée par PRIDE » : seulement notre « ok » et l'accord, jamais « à confirmer », et toujours avec la limite.
  texte = await montrer(fiche({}));
  assert.ok(texte.includes(t.verifiee) && texte.includes(t.limite), `${lg} : vérifiée, avec la limite`);
  texte = await montrer(fiche({ resultat: { ...resultat, verdict: 'confirm' }, jugement: { fr: 'session courte.', en: 'short session.' } }));
  assert.ok(!texte.includes(t.verifiee), `${lg} : « à confirmer » n'est jamais « vérifiée »`);
  assert.match(texte, t.accord, `${lg} : l'accord de PRIDE reste dit`);
  assert.ok(texte.includes(t.limite), `${lg} : avec sa limite`);
  for (const x of [fiche({ controle: ABSENT }), fiche({ controle: { etat: 'ecart', plat_m: 0.02, haut_m: 0.06 } }), fiche({ niveau: 3 })]) {
    voulu = x;
    await p.goto(base + '/vigie/reglages.html');
    await p.locator(`[data-lang="${lg}"] main`).getByText(/PRIDE/).first().waitFor();
    assert.ok(!(await p.locator(`[data-lang="${lg}"] main`).innerText()).includes(t.verifiee), `${lg} : pas de « vérifiée »`);
  }

  // Niveau 3 (celui qu'on publie) : « d'accord » avec la limite, sans bouton.
  voulu = fiche({ niveau: 3 });
  await p.goto(base + '/vigie/reglages.html');
  await p.locator(`[data-lang="${lg}"] main`).getByText(t.limite).first().waitFor();
  texte = (await p.locator(`[data-lang="${lg}"] main`).innerText()).replace(/[\u00a0\u202f]/g, ' ');
  assert.match(texte, t.accord, `${lg} : niveau 3, PRIDE d'accord`);
  assert.ok(!texte.includes(t.appliquer), `${lg} : niveau 3, aucun bouton « appliquer »`);

  texte = await montrer(envoyee(MESURE));
  assert.ok(!texte.includes(t.verifiee), `${lg} : jamais « vérifiée » sans la limite à côté`);
  const ligne = texte.split('\n').filter((l) => l.includes(t.comparaison));
  assert.ok(!texte.includes(t.limite), `${lg} : position appliquée, plus de « avant d'appliquer »`);
  assert.equal(ligne.length, 1, `${lg} : les écarts mesurés sont affichés une fois`);
  assert.match(ligne[0], t.voisines);
  assert.doesNotMatch(ligne[0], t.accord, `${lg} : aucun verdict`);
  for (const [nom, controle] of [['valeur inconnue', { ...MESURE, check: 'zzz' }], ['autre calcul', { ...MESURE, computation_id: 'essai-0' }],
    ['en attente', { computation_id: 'essai-1', check: 'pending' }], ['sans nombre', { ...MESURE, horizontal_m: null }], ['rien reçu', null]]) {
    texte = await montrer(envoyee(controle));
    assert.ok(!texte.includes(t.comparaison), `${lg} : ${nom} : rien, sans erreur`);
  }
  assert.deepEqual(erreurs, [], `${lg} ${largeur} : aucune erreur de page`);
  console.log(`ok    calcul de position ${lg} ${largeur} : limite de PRIDE et écarts mesurés`);
  await ctx.close();
}

(async () => {
  const nav = await chromium.launch();
  try { for (const lg of ['fr', 'en']) for (const largeur of [1440, 390]) await verifier(nav, lg, largeur); }
  finally { await nav.close(); }
})().catch((e) => { console.error(e); process.exit(1); });
